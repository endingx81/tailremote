#!/bin/bash
set -eu
cd "$(dirname "$0")"
./build.sh
app="$HOME/Applications/CokacRemote.app"
mkdir -p "$HOME/Applications"
if [[ -e "$app" ]] && [[ "$(defaults read "$app/Contents/Info" CFBundleIdentifier)" != com.cokacdir.cokacremote ]]; then
    echo "Another app occupies $app." >&2
    exit 1
fi
rsync -a --delete .build/CokacRemote.app/ "$app/"
codesign --verify --deep --strict "$app"

cli_target="$app/Contents/MacOS/CokacRemote"
if [[ -d /opt/homebrew/bin && -w /opt/homebrew/bin ]]; then
    ln -sf "$cli_target" /opt/homebrew/bin/cokacremote
    printf 'Installed %s (CLI: /opt/homebrew/bin/cokacremote)\n' "$app"
else
    mkdir -p "$HOME/.local/bin"
    ln -sf "$cli_target" "$HOME/.local/bin/cokacremote"
    printf 'Installed %s (CLI: %s/.local/bin/cokacremote)\n' "$app" "$HOME"
fi
