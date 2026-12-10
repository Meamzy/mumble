#!/bin/sh
set -eu

config=/etc/mumble/mumble-server.ini
if [ ! -f "$config" ] || [ ! -r "$config" ]; then
    printf 'Mount a readable mumble-server.ini at %s.\n' "$config" >&2
    exit 1
fi

: "${MUMBLE_SCREEN_SHARE_ADVERTISE_ADDRESS:?Set the IPv4 address reachable by clients}"
port=${MUMBLE_SCREEN_SHARE_PORT:-64740}
case "$port" in
    ''|*[!0-9]*) echo "Set a numeric screen-share UDP port." >&2; exit 1 ;;
esac
if [ "$port" -lt 1024 ] || [ "$port" -gt 65535 ] || [ "$port" -eq 64739 ]; then
    echo "Choose a screen-share port in 1024-65535 distinct from the internal voice port 64739." >&2
    exit 1
fi

bind=$(getent ahostsv4 "$(hostname)" | awk 'NR == 1 { print $1 }')
if [ -z "$bind" ]; then
    echo "Unable to resolve the container IPv4 address." >&2
    exit 1
fi
printf 'Screen-share relay: %s:%s, advertising %s:%s\n' "$bind" "$port" "$MUMBLE_SCREEN_SHARE_ADVERTISE_ADDRESS" "$port"
export MUMBLE_SCREEN_SHARE_BIND_ADDRESS="$bind"
export MUMBLE_SCREEN_SHARE_PORT="$port"
exec /opt/mumble/mumble-server -fg -ini "$config"
