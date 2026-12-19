# Sourced by scripts/make-dmg.sh. Finds the "Developer ID Application" certificate and a
# working notarization profile, asks for whatever is missing, and remembers both in
# scripts/signing.env (git-ignored). Values given on the command line win.
#
# Sets and exports SIGN_IDENTITY, NOTARY_PROFILE and APPLE_TEAM_ID.

_signing_env=scripts/signing.env
_cli_identity="${SIGN_IDENTITY-}"
_cli_profile="${NOTARY_PROFILE-}"
_saved_identity=""
_saved_profile=""
if [[ -f "$_signing_env" ]]; then
  SIGN_IDENTITY=""
  NOTARY_PROFILE=""
  # shellcheck disable=SC1090
  source "$_signing_env"
  _saved_identity="${SIGN_IDENTITY-}"
  _saved_profile="${NOTARY_PROFILE-}"
fi
SIGN_IDENTITY="${_cli_identity:-$_saved_identity}"
NOTARY_PROFILE="${_cli_profile:-$_saved_profile}"

_signing_fail() { echo "error: $*" >&2; exit 1; }

# ---- Developer ID certificate ----
_identities="$(security find-identity -v -p codesigning 2>/dev/null || true)"
_developer_ids="$(printf '%s\n' "$_identities" | sed -n 's/.*"\(Developer ID Application: [^"]*\)".*/\1/p' | sort -u)"

if [[ -z "$SIGN_IDENTITY" ]]; then
  _count="$(printf '%s\n' "$_developer_ids" | grep -c . || true)"
  if [[ "$_count" == "0" ]]; then
    _signing_fail "no 'Developer ID Application' certificate in the keychain. Create one at developer.apple.com (Certificates, Identifiers & Profiles) and install it, or set SIGN_IDENTITY."
  elif [[ "$_count" == "1" ]]; then
    SIGN_IDENTITY="$_developer_ids"
  elif [[ -t 0 ]]; then
    echo "More than one Developer ID certificate was found:"
    printf '%s\n' "$_developer_ids" | nl -w2 -s') '
    read -r -p "Number to sign with: " _pick
    SIGN_IDENTITY="$(printf '%s\n' "$_developer_ids" | sed -n "${_pick}p")"
    [[ -n "$SIGN_IDENTITY" ]] || _signing_fail "no certificate chosen"
  else
    _signing_fail "more than one Developer ID certificate found; set SIGN_IDENTITY in $_signing_env"
  fi
fi
[[ "$SIGN_IDENTITY" == "Developer ID Application: "* ]] ||
  _signing_fail "SIGN_IDENTITY must be a 'Developer ID Application: ...' certificate (got: $SIGN_IDENTITY). Other kinds, such as 'Apple Development' or 'iPhone Distribution', cannot be notarized."
printf '%s\n' "$_developer_ids" | grep -Fxq "$SIGN_IDENTITY" ||
  _signing_fail "the certificate '$SIGN_IDENTITY' is not in the keychain"

APPLE_TEAM_ID="$(printf '%s\n' "$SIGN_IDENTITY" | sed -n 's/.*(\([A-Z0-9]\{10\}\))$/\1/p')"
[[ -n "$APPLE_TEAM_ID" ]] || _signing_fail "could not read the team ID from '$SIGN_IDENTITY'"

# ---- Notarization profile ----
_profile_works() { xcrun notarytool history --keychain-profile "$1" >/dev/null 2>&1; }

# Profiles that notarytool has stored in the keychain. It keeps each one as a generic
# password whose account ends in the profile name; listing them shows no secrets.
_stored_profiles() {
  security dump-keychain 2>/dev/null |
    sed -n 's/.*"acct"<blob>="com\.apple\.gke\.notary\.tool\.saved-creds\.\(.*\)"$/\1/p' | sort -u
}

if [[ -z "$NOTARY_PROFILE" ]] || ! _profile_works "$NOTARY_PROFILE"; then
  if [[ -n "$NOTARY_PROFILE" ]]; then
    echo "The notarization profile '$NOTARY_PROFILE' did not work."
  fi
  NOTARY_PROFILE=""
  # Use credentials that are already there, without asking: the profile named for this
  # app first, then any other stored profile that works (for example one created for
  # another app with the same Apple ID).
  while IFS= read -r _candidate; do
    [[ -n "$_candidate" ]] || continue
    if _profile_works "$_candidate"; then
      NOTARY_PROFILE="$_candidate"
      echo "Using the stored notarization profile '$NOTARY_PROFILE'."
      break
    fi
  done < <(printf '%s\n' cokacremote-notary; _stored_profiles | grep -Fxv cokacremote-notary || true)
fi

if [[ -z "$NOTARY_PROFILE" ]]; then
  [[ -t 0 ]] || _signing_fail "no working notarization profile. Run scripts/make-dmg.sh in a terminal once so it can set one up, or set NOTARY_PROFILE."
  NOTARY_PROFILE=cokacremote-notary
  echo "No stored notarization credentials were found; creating the profile '$NOTARY_PROFILE' for team $APPLE_TEAM_ID."
  echo "The password asked for next is an app-specific password from account.apple.com,"
  echo "not your Apple ID password."
  read -r -p "Apple ID (email): " _apple_id
  [[ -n "$_apple_id" ]] || _signing_fail "no Apple ID given"
  xcrun notarytool store-credentials "$NOTARY_PROFILE" --apple-id "$_apple_id" --team-id "$APPLE_TEAM_ID"
  _profile_works "$NOTARY_PROFILE" || _signing_fail "the profile '$NOTARY_PROFILE' still does not work"
fi

# ---- Remember ----
if [[ "$SIGN_IDENTITY" != "$_saved_identity" || "$NOTARY_PROFILE" != "$_saved_profile" ]]; then
  {
    echo "# Written by scripts/ensure-signing.sh. Not committed (see .gitignore)."
    printf 'SIGN_IDENTITY=%q\n' "$SIGN_IDENTITY"
    printf 'NOTARY_PROFILE=%q\n' "$NOTARY_PROFILE"
  } > "$_signing_env"
  echo "Saved the signing settings to $_signing_env"
fi

export SIGN_IDENTITY NOTARY_PROFILE APPLE_TEAM_ID
unset _signing_env _cli_identity _cli_profile _saved_identity _saved_profile _identities _developer_ids _count _pick _candidate _apple_id
