#!/bin/bash
# Mirror the Treeland global window opacity setting into a tiny runtime file
# read by libdde-wl-opacity.so. Runs as a systemd user service.

APP=org.deepin.dde.treeland
RES=org.deepin.dde.treeland.user
KEY=windowOpacity
RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
OUT="$RUNTIME_DIR/dde-wl-opacity"

write_value() {
    local raw v tmp
    raw=$(dde-dconfig get -a "$APP" -r "$RES" -k "$KEY" 2>/dev/null | tr -d '"\n')
    v=$(printf '%s' "$raw" | tr -cd '0-9.')
    [ -n "$v" ] || return 1
    tmp="$OUT.tmp.$$"
    printf '%s\n' "$v" > "$tmp" && mv -f "$tmp" "$OUT"
}

trap 'exit 0' TERM INT

# Wait until the config daemon is ready and a valid value is available.
until write_value; do
    sleep 1
done

while true; do
    # dde-dconfig watch prints the key name whenever the value changes.
    dde-dconfig watch -a "$APP" -r "$RES" -k "$KEY" 2>/dev/null | while read -r _; do
        write_value || true
    done
    sleep 2
done
