#!/bin/bash
# Launch dde-control-center with the opacity shim while keeping the
# deepin-security-loader authorization handshake intact.

REAL_BINARY="/usr/libexec/deepin/dde-control-center"
WRAPPER="/usr/libexec/deepin/dde-control-center-opacity"
LOADER="/usr/bin/deepin-security-loader"
LOADER_EXEC="/usr/bin/deepin-security-loader-exec"
SHIM="/usr/local/lib/dde-wl-opacity/libdde-wl-opacity.so"

if [ -x "$WRAPPER" ] && [ -x "$LOADER" ] && [ -x "$LOADER_EXEC" ] &&
    getcap "$LOADER_EXEC" 2>/dev/null | grep -q cap_setgid; then
    exec "$LOADER" --group deepin-daemon -- "$WRAPPER" "$@"
fi

LD_PRELOAD="$SHIM" exec "$REAL_BINARY" "$@"
