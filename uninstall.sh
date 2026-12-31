#!/bin/bash
# Remove the opacity shim from the system and user session.
set -euo pipefail

LIB_DIR="/usr/local/lib/dde-wl-opacity"
BIN_PATH="/usr/local/bin/dde-wl-opacity-sync"
CC_WRAPPER="/usr/libexec/deepin/dde-control-center-opacity"
CC_BIN="/usr/local/bin/dde-wl-opacity-control-center"
ENV_FILE="$HOME/.config/environment.d/80-dde-wl-opacity.conf"
UNIT_FILE="$HOME/.config/systemd/user/dde-wl-opacity-sync.service"
CC_DROPIN_DIR="$HOME/.config/systemd/user/org.deepin.dde.control-center.service.d"

systemctl --user disable --now dde-wl-opacity-sync.service 2>/dev/null || true
systemctl --user unset-environment LD_PRELOAD 2>/dev/null || true
rm -f "$UNIT_FILE" "$ENV_FILE" "$CC_DROPIN_DIR/10-opacity.conf"
rmdir "$CC_DROPIN_DIR" 2>/dev/null || true
systemctl --user daemon-reload 2>/dev/null || true
sudo rm -rf "$LIB_DIR" "$CC_WRAPPER"
sudo rm -f "$BIN_PATH" "$CC_BIN"
rm -f "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/dde-wl-opacity"
systemctl --user try-restart org.deepin.dde.control-center.service 2>/dev/null || true

echo "Uninstalled. Restart applications or log out and back in to drop the preload."
