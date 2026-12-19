#!/bin/bash
# Builds CokacRemote.app for macOS, packages it as a signed and notarized DMG, and
# prepares the release: checksums, release notes and a git tag.
#
#   scripts/make-dmg.sh
#   SKIP_TESTS=1 scripts/make-dmg.sh           # without running the tests first
#   ALLOW_SAME_VERSION=1 scripts/make-dmg.sh   # rebuild a version that is already tagged
#   ALLOW_DIRTY=1 scripts/make-dmg.sh          # build with uncommitted changes (not for a real release)
#   NO_TAG=1 scripts/make-dmg.sh               # do not create the git tag
#
# Steps:
#   1. checks, before the long build: the working tree is committed, and the version in
#      macos/Packaging/Info.plist is newer than every released one (tags cokacremote-v*);
#   2. finds the Developer ID certificate and the notarization profile (scripts/ensure-signing.sh);
#   3. runs the tests;
#   4. builds, signs, notarizes and staples the app and the DMG (macos/release.sh);
#   5. checks the result: version, and the license files inside the app;
#   6. writes SHA256SUMS.txt and the release notes next to the DMG in macos/dist/;
#   7. tags the commit as cokacremote-v<version>.
# Nothing is pushed or published: the script ends by printing the commands for that.
#
# The app is distributed under AGPL-3.0, so a release is always built from a commit and
# tagged: that tag is the corresponding source of the binary.
set -euo pipefail

usage() {
  cat <<'USAGE'
Usage: scripts/make-dmg.sh

Builds the macOS app, signs and notarizes it, and prepares a release in macos/dist/:
the DMG, a ZIP, SHA256SUMS.txt, release notes, and a git tag cokacremote-v<version>.
Nothing is pushed or published; the commands for that are printed at the end.

The version comes from macos/Packaging/Info.plist and must be newer than the last
release. Everything must be committed first.

Options are environment variables:
  NOTARY_PROFILE=<name>   notarytool keychain profile to use (found automatically if stored)
  SIGN_IDENTITY=<name>    "Developer ID Application: ..." certificate (found automatically)
  SKIP_TESTS=1            do not run the tests first
  ALLOW_SAME_VERSION=1    rebuild a version that is already tagged, from its commit
  ALLOW_DIRTY=1           trial build with uncommitted changes; never tagged
  NO_TAG=1                do not create the git tag

Example:
  NOTARY_PROFILE=my-notary scripts/make-dmg.sh
USAGE
}

case "${1:-}" in
  "") ;;
  -h|--help|help) usage; exit 0 ;;
  *) echo "error: unknown argument: $1" >&2; usage >&2; exit 2 ;;
esac

cd "$(dirname "$0")/.."

PLIST=macos/Packaging/Info.plist
DIST=macos/dist
TAG_PREFIX=cokacremote-v
REPO_URL=https://github.com/kstost/cokactail

fail() { echo "error: $*" >&2; exit 1; }

# SwiftPM may rewrite its lock file while building without the optional WebRTC test
# dependency. That is not a source change, so put the committed file back.
restore_lockfile() {
  if [[ -n "$(git status --porcelain -- macos/Package.resolved)" ]]; then
    git checkout -q -- macos/Package.resolved
  fi
}

# ---- 1. Checks, before anything slow ----
[[ "$(uname -s)" == "Darwin" ]] || fail "this script builds the macOS app and must run on a Mac"
git rev-parse --is-inside-work-tree >/dev/null 2>&1 || fail "not inside a git repository"
[[ ! -e "$(git rev-parse --git-dir)/MERGE_HEAD" ]] || fail "a merge is in progress; finish it first"

if [[ "${ALLOW_DIRTY:-0}" != "1" ]] && [[ -n "$(git status --porcelain)" ]]; then
  git status --short >&2
  fail "there are uncommitted changes. A release must match a commit, so commit them first (or set ALLOW_DIRTY=1 for a trial build)"
fi

VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$PLIST")"
BUILD="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$PLIST")"
[[ "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || fail "the version in $PLIST must look like 1.2.3 (got: $VERSION)"
[[ "$BUILD" == "$VERSION" ]] ||
  fail "CFBundleVersion ($BUILD) and CFBundleShortVersionString ($VERSION) in $PLIST differ; make them the same"

TAG="$TAG_PREFIX$VERSION"
COMMIT="$(git rev-parse HEAD)"
ARCH="${ARCH:-$(uname -m)}"

git fetch --quiet --tags origin 2>/dev/null || echo "note: could not fetch tags from origin; checking local tags only"
RELEASED="$(git tag --list "$TAG_PREFIX*" | sed "s/^$TAG_PREFIX//" | sort -V | tail -n 1)"
TAG_EXISTS=0
if git rev-parse -q --verify "refs/tags/$TAG" >/dev/null; then TAG_EXISTS=1; fi

if [[ "${ALLOW_SAME_VERSION:-0}" != "1" ]]; then
  [[ "$TAG_EXISTS" == "0" ]] ||
    fail "$VERSION is already released (tag $TAG). Raise the version in $PLIST (or set ALLOW_SAME_VERSION=1)"
  if [[ -n "$RELEASED" ]]; then
    NEWEST="$(printf '%s\n%s\n' "$RELEASED" "$VERSION" | sort -V | tail -n 1)"
    [[ "$NEWEST" == "$VERSION" ]] || fail "$VERSION is older than the released $RELEASED"
  fi
elif [[ "$TAG_EXISTS" == "1" ]] && [[ "$(git rev-parse "$TAG^{commit}")" != "$COMMIT" ]]; then
  fail "tag $TAG points at another commit; a rebuilt release must come from the tagged commit"
fi
echo "Releasing $VERSION from commit ${COMMIT:0:7}; the last release was ${RELEASED:-none}"

# ---- 2. Signing ----
source scripts/ensure-signing.sh
echo "Signing with: $SIGN_IDENTITY"
echo "Notarizing with the profile: $NOTARY_PROFILE"

# ---- 3. Tests ----
if [[ "${SKIP_TESTS:-0}" != "1" ]]; then
  ./tailrtc/scripts/build_mbedtls_min.sh
  COKACREMOTE_SKIP_WEBRTC=1 swift test --package-path macos --filter HostHTTPServerTests
  restore_lockfile
fi

# ---- 4. Build, sign, notarize, DMG ----
ARCH="$ARCH" SIGN_IDENTITY="$SIGN_IDENTITY" NOTARY_PROFILE="$NOTARY_PROFILE" APPLE_TEAM_ID="$APPLE_TEAM_ID" \
  ./macos/release.sh

# ---- 5. Check what was built ----
APP=macos/.build/CokacRemote.app
DMG="$DIST/CokacRemote-$VERSION-$ARCH.dmg"
ZIP="$DIST/CokacRemote-$VERSION-$ARCH.zip"
[[ -f "$DMG" ]] || fail "the DMG was not created: $DMG"

BUILT_VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$APP/Contents/Info.plist")"
[[ "$BUILT_VERSION" == "$VERSION" ]] || fail "the built app is $BUILT_VERSION, expected $VERSION"
for doc in LICENSE NOTICE.md THIRD_PARTY_LICENSES.md; do
  [[ -s "$APP/Contents/Resources/$doc" ]] ||
    fail "$doc is missing from the app bundle; every copy must carry its license and notices"
done
# A release build must be the one this commit describes.
restore_lockfile
if [[ "${ALLOW_DIRTY:-0}" != "1" ]] && [[ -n "$(git status --porcelain)" ]]; then
  git status --short >&2
  fail "the build changed tracked files; the release would not match commit ${COMMIT:0:7}"
fi

# ---- 6. Checksums and release notes ----
SUMS="$DIST/SHA256SUMS.txt"
ASSETS=("$DMG")
[[ -f "$ZIP" ]] && ASSETS+=("$ZIP")
: > "$SUMS.tmp"
for asset in "${ASSETS[@]}"; do
  printf '%s  %s\n' "$(shasum -a 256 "$asset" | cut -d ' ' -f 1)" "$(basename "$asset")" >> "$SUMS.tmp"
done
mv -f "$SUMS.tmp" "$SUMS"

NOTES="$DIST/RELEASE_NOTES-$VERSION.md"
cat > "$NOTES" <<NOTES_EOF
# CokacRemote $VERSION

A password-protected remote desktop host for macOS, used over Tailscale. CokacRemote is a
modified version of [TailRemote](https://github.com/LewisOrton/tailremote) by Lewis Orton
(AGPL-3.0). It is not the official TailRemote.

## Install

1. Open \`$(basename "$DMG")\` and drag CokacRemote to Applications.
2. Start it, grant Screen Recording and Accessibility when asked, and set the remote
   password in the footer of the hub window. Remote access is refused until one is set.
3. On another device signed in to the same Tailscale network, open the address shown in
   the hub window in a browser and enter the password.

Requires macOS 13 or later on Apple Silicon ($ARCH), and Tailscale. The app is signed
with a Developer ID certificate and notarized by Apple.

## Platform support

Only the macOS build is checked and released. The Windows and Linux sources are in the
repository but are not verified and come with no guarantee that they work.

## Checksums (SHA-256)

\`\`\`
$(cat "$SUMS")
\`\`\`

## Source code

This release was built from tag [\`$TAG\`]($REPO_URL/tree/$TAG) (commit \`$COMMIT\`).
That tag is the complete corresponding source of these binaries, under the GNU Affero
General Public License v3.0. The license, notices and third-party notices are also
inside the app, in \`CokacRemote.app/Contents/Resources\`.
NOTES_EOF

# ---- 7. Tag ----
if [[ "${NO_TAG:-0}" == "1" ]]; then
  echo "Not tagging (NO_TAG=1)."
elif [[ "${ALLOW_DIRTY:-0}" == "1" ]] && [[ -n "$(git status --porcelain)" ]]; then
  echo "Not tagging: the working tree has uncommitted changes, so this is a trial build."
elif [[ "$TAG_EXISTS" == "1" ]]; then
  echo "Tag $TAG already exists on this commit."
else
  git var GIT_COMMITTER_IDENT >/dev/null 2>&1 ||
    fail "git does not know who you are. Set user.name and user.email, then run: git tag -a $TAG -m \"CokacRemote $VERSION\""
  git tag -a "$TAG" -m "CokacRemote $VERSION"
  echo "Tagged ${COMMIT:0:7} as $TAG"
fi

echo
echo "Release $VERSION is ready in $DIST:"
for asset in "${ASSETS[@]}" "$SUMS" "$NOTES"; do
  printf '  %s (%s bytes)\n' "$asset" "$(stat -f %z "$asset")"
done
echo
echo "Nothing has been pushed or published. Next:"
echo "  git push origin HEAD $TAG"
if command -v gh >/dev/null 2>&1; then
  printf '  gh release create %s --repo kstost/cokactail --title "CokacRemote %s" --notes-file %s' "$TAG" "$VERSION" "$NOTES"
  for asset in "${ASSETS[@]}" "$SUMS"; do printf ' %s' "$asset"; done
  echo
else
  echo "  then create the release at $REPO_URL/releases/new?tag=$TAG"
  echo "  with the notes from $NOTES and these files attached:"
  for asset in "${ASSETS[@]}" "$SUMS"; do echo "    $asset"; done
fi
