#!/usr/bin/env bash
# Lightweight Waybar custom module for TailRemote (Omarchy / Hyprland).
# Waybar config snippet:
#   "custom/tailremote": {
#     "exec": "/usr/share/tailremote/waybar-tailremote.sh",
#     "return-type": "json",
#     "interval": 5,
#     "tooltip": true
#   }

set -euo pipefail

API_URL="${TAILREMOTE_API_URL:-http://127.0.0.1:7443/api/status}"
CONFIG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/tailremote"
LOCAL_KEY_FILE="${CONFIG_DIR}/local.key"
LOCAL_KEY=""
if [[ -f "$LOCAL_KEY_FILE" && ! -L "$LOCAL_KEY_FILE" ]]; then
    CANDIDATE="$(tr -d '\r\n' < "$LOCAL_KEY_FILE" 2>/dev/null || true)"
    if [[ "$CANDIDATE" =~ ^[0-9a-f]{64}$ ]]; then
        LOCAL_KEY="$CANDIDATE"
    fi
fi

json_escape() {
    local s="$1"
    s="${s//\\/\\\\}"
    s="${s//\"/\\\"}"
    s="${s//$'\n'/\\n}"
    s="${s//$'\r'/}"
    s="${s//$'\t'/\\t}"
    printf '%s' "$s"
}

if [[ -n "$LOCAL_KEY" ]]; then
    if ! payload="$(printf 'header = "X-TailRemote-Local: %s"\n' "$LOCAL_KEY" | curl -fsS --max-time 1 --config - "$API_URL" 2>/dev/null)"; then
        printf '{"text":"","tooltip":"TailRemote offline","class":"offline","alt":"offline"}\n'
        exit 0
    fi
else
    if ! payload="$(curl -fsS --max-time 1 "$API_URL" 2>/dev/null)"; then
        printf '{"text":"","tooltip":"TailRemote offline","class":"offline","alt":"offline"}\n'
        exit 0
    fi
fi

connections=0
url=""
name=""

if command -v jq >/dev/null 2>&1; then
    connections="$(printf '%s' "$payload" | jq -r '.connections // 0' 2>/dev/null || echo 0)"
    url="$(printf '%s' "$payload" | jq -r '.url // ""' 2>/dev/null || true)"
    name="$(printf '%s' "$payload" | jq -r '.name // ""' 2>/dev/null || true)"
else
    connections="$(printf '%s' "$payload" | sed -n 's/.*"connections"[[:space:]]*:[[:space:]]*\([0-9][0-9]*\).*/\1/p' | head -n1)"
    connections="${connections:-0}"
    url="$(printf '%s' "$payload" | sed -n 's/.*"url"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' | head -n1)"
    name="$(printf '%s' "$payload" | sed -n 's/.*"name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' | head -n1)"
fi

if ! [[ "$connections" =~ ^[0-9]+$ ]]; then
    connections=0
fi

header="TailRemote"
if [[ -n "$name" ]]; then
    header="TailRemote (${name})"
fi

if (( connections > 0 )); then
    text="󰢹 ${connections}"
    tooltip="${header} — ${connections} active viewer(s)"
    cls="connected"
else
    text="󰢹"
    tooltip="${header} — ready"
    cls="idle"
fi

if [[ -n "$url" ]]; then
    tooltip="${tooltip}"$'\n'"${url}"
fi

printf '{"text":"%s","tooltip":"%s","class":"%s","alt":"%s"}\n' \
    "$(json_escape "$text")" \
    "$(json_escape "$tooltip")" \
    "$cls" \
    "$cls"
