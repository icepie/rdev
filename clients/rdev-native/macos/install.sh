#!/bin/bash
set -eu
cd "$(dirname "$0")"
./build.sh
app="$HOME/Applications/NX.app"
mkdir -p "$HOME/Applications"
if [[ -e "$app" ]] && [[ "$(defaults read "$app/Contents/Info" CFBundleIdentifier)" != cn.rdev.nx ]]; then
    echo "Another app occupies $app." >&2
    exit 1
fi
rsync -a --delete .build/NX.app/ "$app/"
codesign --verify --deep --strict "$app"

cli_target="$app/Contents/MacOS/NX"
if [[ -d /opt/homebrew/bin && -w /opt/homebrew/bin ]]; then
    ln -sf "$cli_target" /opt/homebrew/bin/nx
    printf 'Installed %s (CLI: /opt/homebrew/bin/nx)\n' "$app"
else
    mkdir -p "$HOME/.local/bin"
    ln -sf "$cli_target" "$HOME/.local/bin/nx"
    printf 'Installed %s (CLI: %s/.local/bin/nx)\n' "$app" "$HOME"
fi
