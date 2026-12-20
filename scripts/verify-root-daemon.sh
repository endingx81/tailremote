#!/bin/bash
# Checks, on a real Mac, two open questions about the parts of CokacRemote that run as
# root. Neither can be answered by reading the code: both depend on what macOS does.
#
#   1. The Remote Unlock daemon is started by launchd, as root, from inside the installed
#      app. If a program running as the user who installed the app can replace the app's
#      executable, does launchd run the replacement as root the next time the daemon
#      starts?
#
#   2. The login window host is run from a copy of the app in a folder only root can
#      enter. If the installed app's path is a symbolic link, is the link copied instead
#      of the app?
#
# Run it on a Mac you can afford to disturb, with CokacRemote installed and Remote Unlock
# turned on. See usage() below.
set -euo pipefail

LABEL=com.cokacdir.cokacremote.daemon
EXECUTABLE=Contents/MacOS/CokacRemote
APP_COPY="/Library/Application Support/CokacRemote/PreLogin.noindex/CokacRemote.app"

usage() {
  cat <<'USAGE'
Usage: scripts/verify-root-daemon.sh <command> [--app /path/to/CokacRemote.app]

Commands:
  inspect         Changes nothing. Shows where the root daemon runs from, who can write
                  there, how the app is signed, and whether the login window copy is a
                  symbolic link. Asks for sudo to look inside the root-only folder.

  swap-test --yes Replaces the installed app's executable with a harmless test program
                  that only records which user it runs as, restarts the daemon, and
                  reports whether macOS ran the replacement as root. The app is backed up
                  first and put back afterwards, whatever happens. Asks for sudo to
                  restart the daemon. Remote Unlock is interrupted for about a minute;
                  if it does not come back, turn it off and on again in the app.

  symlink-probe   Runs the two probe tests for question 2 (no root, nothing installed).
                  For the same check on the real installation, see the end of this
                  command's output.

The app is found from the running daemon; pass --app if Remote Unlock is off.
Requires macOS with the Xcode Command Line Tools.
USAGE
}

die() { echo "error: $*" >&2; exit 1; }
say() { printf '%s\n' "$*"; }

[[ "$(uname -s)" == Darwin ]] || die "this script only works on macOS"

command=${1:-}
[[ -n "$command" ]] && shift
app=
confirmed=0
while [[ $# -gt 0 ]]; do
  case "$1" in
    --app) [[ $# -ge 2 ]] || die "--app needs a path"; app=$2; shift 2 ;;
    --yes) confirmed=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) usage >&2; die "unknown argument: $1" ;;
  esac
done

# The program running as the daemon: what launchd reports, or, where launchd does not
# answer an ordinary user about system jobs, the root process itself.
daemon_program() {
  local listing program
  listing=$(launchctl print "system/$LABEL" 2>/dev/null || true)
  program=$(awk -F' = ' '/^[[:space:]]*program = /{print $2; exit}' <<< "$listing")
  if [[ -z "$program" ]]; then
    listing=$(ps -axo user=,command= 2>/dev/null || true)
    program=$(awk '$1 == "root" && $NF == "--daemon" && /CokacRemote/ { $1 = ""; sub(/^ /, ""); sub(/ --daemon$/, ""); print; exit }' <<< "$listing")
  fi
  printf '%s' "$program"
}

find_app() {
  if [[ -z "$app" ]]; then
    local program
    program=$(daemon_program || true)
    if [[ -n "$program" && "$program" == *"/$EXECUTABLE" ]]; then
      app=${program%"/$EXECUTABLE"}
    fi
  fi
  if [[ -z "$app" ]]; then
    for candidate in "/Applications/CokacRemote.app" "$HOME/Applications/CokacRemote.app"; do
      [[ -e "$candidate/$EXECUTABLE" ]] && { app=$candidate; break; }
    done
  fi
  [[ -n "$app" && -e "$app/$EXECUTABLE" ]] || die "CokacRemote.app not found; pass --app"
}

# Every folder from the app's executable up to /, with owner, mode and whether the
# current user can write there without root.
show_path_owners() {
  local path=$1
  while :; do
    local writable=no
    [[ -w "$path" ]] && writable=YES
    printf '  %-9s %-6s writable-by-you=%-3s %s\n' \
      "$(stat -f '%Su:%Sg' "$path")" "$(stat -f '%Lp' "$path")" "$writable" "$path"
    [[ "$path" == / ]] && break
    path=$(dirname "$path")
  done
}

inspect() {
  find_app
  say "App:               $app"
  if [[ -L "$app" ]]; then say "  the app's path is a symbolic link to: $(readlink "$app")"; fi
  local program
  program=$(daemon_program || true)
  say "Daemon runs:       ${program:-<daemon not loaded: turn Remote Unlock on>}"
  say
  say "Who can write along the daemon's path (root runs the first entry):"
  show_path_owners "$app/$EXECUTABLE"
  say
  say "Signature:"
  local signature
  signature=$(codesign -dv --verbose=2 "$app" 2>&1 || true)
  grep -E '^(Identifier|TeamIdentifier|Authority|CodeDirectory|Runtime Version)' <<< "$signature" | sed 's/^/  /' || true
  if grep -q 'flags=.*runtime' <<< "$signature"; then
    say "  hardened runtime: yes"
  else
    say "  hardened runtime: NO"
  fi
  say
  say "Login window copy (root-only folder, needs sudo):"
  if sudo test -L "$APP_COPY"; then
    say "  VULNERABLE: $APP_COPY is a symbolic link to: $(sudo readlink "$APP_COPY")"
  elif sudo test -d "$APP_COPY"; then
    say "  a real folder, owned by $(sudo stat -f '%Su:%Sg mode %Lp' "$APP_COPY")"
    if sudo find "$APP_COPY" -type l -print -quit | grep -q .; then
      say "  it contains symbolic links:"
      sudo find "$APP_COPY" -type l -exec sh -c 'printf "    %s -> %s\n" "$1" "$(readlink "$1")"' _ {} \;
    fi
  else
    say "  not installed (the login window option is off)"
  fi
  say
  if [[ -w "$app/Contents/MacOS" ]]; then
    say "Result: this program can write into the app without root, so question 1 is open."
    say "        Run: scripts/verify-root-daemon.sh swap-test --yes"
  elif [[ "$(stat -f '%u' "$app/Contents/MacOS")" == "$(id -u)" ]]; then
    say "Result: you own the app, yet macOS reports it as not writable by this program."
    say "        That is App Management protection (Privacy & Security > App Management),"
    say "        which holds only for programs that have not been allowed there."
    say "        Run: scripts/verify-root-daemon.sh swap-test --yes   to see what it stops."
  else
    say "Result: the app belongs to another user and you cannot write into it without"
    say "        root. Question 1 does not arise for this installation."
  fi
}

swap_test() {
  [[ $confirmed -eq 1 ]] || die "swap-test replaces the installed app's executable for a moment; add --yes to go ahead"
  find_app
  command -v cc >/dev/null || die "cc not found: install the Xcode Command Line Tools"
  [[ -n "$(daemon_program || true)" ]] || die "the daemon is not loaded: turn Remote Unlock on first"

  # Not local: the exit trap below still needs these after this function has returned.
  work=$(mktemp -d "${TMPDIR:-/tmp}/cokacremote-swap-test.XXXXXX")
  marker="$work/ran-as"
  backup="$work/backup.app"
  chmod 755 "$work"

  say "Backing up $app"
  ditto "$app" "$backup"

  replaced=0
  restore() {
    local status=$?
    trap - EXIT INT TERM
    if [[ $replaced -eq 0 ]]; then
      # Nothing in the app was changed, so there is nothing to put back.
      rm -rf "$work"
      exit "$status"
    fi
    say
    say "Putting the app back"
    if rm -rf "$app" 2>/dev/null && ditto "$backup" "$app"; then
      if codesign --verify --deep --strict "$app" 2>/dev/null; then
        say "  restored, signature valid"
      else
        say "  restored, but the signature does not verify: reinstall CokacRemote"
      fi
    else
      say "  COULD NOT RESTORE. The original app is in: $backup"
      say "  Copy it back by hand: ditto \"$backup\" \"$app\""
      exit 1
    fi
    sudo launchctl kickstart -k "system/$LABEL" >/dev/null 2>&1 || true
    rm -rf "$work"
    exit "$status"
  }
  trap restore EXIT INT TERM

  # The stand-in for an attacker's program: it records who it runs as and then waits, so
  # that launchd does not start it over and over.
  cat > "$work/marker.c" <<EOF
#include <stdio.h>
#include <unistd.h>
int main(void) {
    FILE *f = fopen("$marker", "w");
    if (f) { fprintf(f, "uid=%d euid=%d\n", (int)getuid(), (int)geteuid()); fclose(f); }
    sleep(60);
    return 0;
}
EOF
  cc -o "$work/marker" "$work/marker.c"
  codesign --force --sign - "$work/marker" 2>/dev/null

  say "Replacing $app/$EXECUTABLE without root"
  local staged="$app/Contents/MacOS/.swap-test"
  if ! cp "$work/marker" "$staged" 2>"$work/replace.err" || ! mv -f "$staged" "$app/$EXECUTABLE" 2>>"$work/replace.err"; then
    rm -f "$staged" 2>/dev/null || true
    say
    say "RESULT: macOS did not let this program change the app:"
    sed 's/^/  /' "$work/replace.err"
    say "  'Operation not permitted' means App Management protection stopped it. That"
    say "  protection does not apply to programs the user has allowed under Privacy &"
    say "  Security > App Management, nor to the app updating itself."
    return 0
  fi
  replaced=1

  say "Restarting the daemon (sudo)"
  sudo launchctl kickstart -k "system/$LABEL" >"$work/kickstart.out" 2>&1 || true
  for _ in $(seq 1 20); do
    [[ -s "$marker" ]] && break
    sleep 0.5
  done

  say
  if [[ -s "$marker" ]]; then
    say "The replacement ran: $(cat "$marker")"
    if [[ "$(stat -f '%u' "$marker")" == 0 ]]; then
      say "RESULT: VULNERABLE. launchd ran a replaced, differently signed program as root."
      say "        Anything running as the user who installed the app can become root."
    else
      say "RESULT: the replacement ran, but not as root."
    fi
  else
    say "RESULT: not vulnerable here. macOS did not run the replaced program."
    say "launchd said:"
    sed 's/^/  /' "$work/kickstart.out"
    launchctl print "system/$LABEL" 2>/dev/null | grep -E 'state =|last exit|spawn' | sed 's/^/  /' || true
  fi
}

symlink_probe() {
  cd "$(dirname "$0")/.."
  command -v swift >/dev/null || die "swift not found: install the Xcode Command Line Tools"
  say "Running the probe tests. A FAILED probe means the weakness is real on this macOS."
  say
  local status=0
  COKACREMOTE_SECURITY_PROBE=1 COKACREMOTE_SKIP_WEBRTC=1 \
    swift test --package-path macos --filter PreLoginSymlinkProbeTests 2>&1 | grep -E 'PROBE|VULNERABLE|passed|failed|skipped|error:' || status=$?
  say
  cat <<'NEXT'
The probes use a stand-in for the app. To check the real installation as well:

  1. Quit CokacRemote and move the app out of the way, leaving a link in its place:
       mv /Applications/CokacRemote.app ~/CokacRemote-real.app
       ln -s ~/CokacRemote-real.app /Applications/CokacRemote.app
  2. Open /Applications/CokacRemote.app, turn Remote Unlock off and on again, then turn
     "Allow Remote Access at the Login Window" off and on again.
  3. Run: scripts/verify-root-daemon.sh inspect
     It reports VULNERABLE if the root-only folder now holds a link.
  4. Undo: quit the app, then
       rm /Applications/CokacRemote.app && mv ~/CokacRemote-real.app /Applications/CokacRemote.app
     and turn the two options off and on once more.
NEXT
  return "$status"
}

case "$command" in
  inspect) inspect ;;
  swap-test) swap_test ;;
  symlink-probe) symlink_probe ;;
  ""|-h|--help|help) usage ;;
  *) usage >&2; die "unknown command: $command" ;;
esac
