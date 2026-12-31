#!/bin/bash
# Build, install and enable the Wayland window opacity shim.
set -euo pipefail

SRC_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$SRC_DIR/build"
LIB_DIR="/usr/local/lib/dde-wl-opacity"
BIN_PATH="/usr/local/bin/dde-wl-opacity-sync"
CC_WRAPPER="/usr/libexec/deepin/dde-control-center-opacity"
CC_BIN="/usr/local/bin/dde-wl-opacity-control-center"
ENV_DIR="$HOME/.config/environment.d"
UNIT_DIR="$HOME/.config/systemd/user"
CC_DROPIN_DIR="$UNIT_DIR/org.deepin.dde.control-center.service.d"
ALPHA_XML="/usr/share/wayland-protocols/staging/alpha-modifier/alpha-modifier-v1.xml"

mkdir -p "$BUILD_DIR"
if [ ! -f "$SRC_DIR/src/alpha-modifier-v1-client-protocol.h" ] || [ "$ALPHA_XML" -nt "$SRC_DIR/src/alpha-modifier-v1-client-protocol.h" ]; then
    wayland-scanner client-header "$ALPHA_XML" "$SRC_DIR/src/alpha-modifier-v1-client-protocol.h"
    wayland-scanner private-code "$ALPHA_XML" "$SRC_DIR/src/alpha-modifier-v1-protocol.c"
fi

gcc -shared -fPIC -O2 -Wall -Wextra \
    -o "$BUILD_DIR/libdde-wl-opacity.so" \
    "$SRC_DIR/src/dde-wl-opacity.c" \
    "$SRC_DIR/src/alpha-modifier-v1-protocol.c" \
    $(pkg-config --cflags --libs wayland-client) -ldl -lpthread

gcc -O2 -Wall -Wextra \
    -DDDE_WL_OPACITY_LIB="\"$LIB_DIR/libdde-wl-opacity.so\"" \
    -o "$BUILD_DIR/dde-control-center-opacity" \
    "$SRC_DIR/src/dde-control-center-opacity.c"

if [ "${1:-}" = "--no-install" ]; then
    echo "Built $BUILD_DIR/libdde-wl-opacity.so and $BUILD_DIR/dde-control-center-opacity"
    exit 0
fi

sudo install -d -m 0755 "$LIB_DIR"
sudo install -m 0755 "$BUILD_DIR/libdde-wl-opacity.so" "$LIB_DIR/libdde-wl-opacity.so"
sudo install -m 0755 "$SRC_DIR/scripts/dde-wl-opacity-sync.sh" "$BIN_PATH"
sudo install -m 0755 "$BUILD_DIR/dde-control-center-opacity" "$CC_WRAPPER"
sudo install -m 0755 "$SRC_DIR/scripts/dde-wl-opacity-control-center.sh" "$CC_BIN"

mkdir -p "$ENV_DIR" "$UNIT_DIR" "$CC_DROPIN_DIR"
printf 'LD_PRELOAD=%s/libdde-wl-opacity.so\n' "$LIB_DIR" > "$ENV_DIR/80-dde-wl-opacity.conf"
install -m 0644 "$SRC_DIR/scripts/dde-wl-opacity-sync.service" "$UNIT_DIR/dde-wl-opacity-sync.service"
install -m 0644 "$SRC_DIR/scripts/dde-control-center-opacity.conf" "$CC_DROPIN_DIR/10-opacity.conf"

systemctl --user daemon-reload
systemctl --user enable --now dde-wl-opacity-sync.service
systemctl --user set-environment "LD_PRELOAD=$LIB_DIR/libdde-wl-opacity.so"
systemctl --user try-restart org.deepin.dde.control-center.service 2>/dev/null || true

echo "Installed. Restart applications (or log out and back in) to pick up the opacity shim."
echo "Disable with: $SRC_DIR/uninstall.sh"
