#!/bin/sh
set -eu

PURGE=0
for arg in "$@"; do
    case "$arg" in
        --purge)
            PURGE=1
            ;;
        -h|--help)
            cat <<'EOF'
Usage: uninstall_user_layer.sh [--purge]

Removes VK_LAYER_REDRT_unlock.json from user Vulkan layer directories and deletes
installed RedRT binaries/profiles under ${XDG_DATA_HOME:-$HOME/.local/share}/redrt.

Options:
  --purge   Also delete ${XDG_CONFIG_HOME:-$HOME/.config}/redrt (diag.toml & logs).
EOF
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

DATA_HOME=${XDG_DATA_HOME:-"$HOME/.local/share"}
CONFIG_HOME=${XDG_CONFIG_HOME:-"$HOME/.config"}
INSTALL_DIR="$DATA_HOME/redrt"
VULKAN_USER_DIR="$DATA_HOME/vulkan"

rm -f \
    "$VULKAN_USER_DIR/implicit_layer.d/VK_LAYER_REDRT_unlock.json" \
    "$VULKAN_USER_DIR/explicit_layer.d/VK_LAYER_REDRT_unlock.json"

if [ -d "$INSTALL_DIR" ]; then
    rm -f \
        "$INSTALL_DIR/redrt_layer.so" \
        "$INSTALL_DIR/LICENSE" \
        "$INSTALL_DIR/NOTICE" \
        "$INSTALL_DIR/compat.json" \
        "$INSTALL_DIR/redrt_triage.py"
    rm -rf "$INSTALL_DIR/profiles"
    rmdir "$INSTALL_DIR" 2>/dev/null || true
fi

if [ "$PURGE" -eq 1 ] && [ -d "$CONFIG_HOME/redrt" ]; then
    rm -rf "$CONFIG_HOME/redrt"
fi

echo "[RedRT] Uninstalled user-level Vulkan layer from $VULKAN_USER_DIR"
