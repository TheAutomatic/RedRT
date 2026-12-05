#!/bin/sh
set -eu

MODE="implicit"
for arg in "$@"; do
    case "$arg" in
        --explicit)
            MODE="explicit"
            ;;
        -h|--help)
            cat <<'EOF'
Usage: install_user_layer.sh [--explicit]

Installs RedRT (redrt_layer.so + profiles) to ${XDG_DATA_HOME:-$HOME/.local/share}/redrt
and registers VK_LAYER_REDRT_unlock.json in user Vulkan layer directories (no sudo needed).

Options:
  --explicit   Register under explicit_layer.d (enable with
               VK_LOADER_LAYERS_ENABLE=VK_LAYER_REDRT_unlock per game)
               instead of auto-loading from implicit_layer.d.
EOF
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            exit 2
            ;;
    esac
done

SCRIPT_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
SO_SRC="$SCRIPT_DIR/redrt_layer.so"
if [ ! -f "$SO_SRC" ]; then
    echo "ERROR: redrt_layer.so not found next to install_user_layer.sh ($SCRIPT_DIR)" >&2
    exit 1
fi

if [ "$MODE" = "explicit" ]; then
    MANIFEST_SRC="$SCRIPT_DIR/VK_LAYER_REDRT_unlock.json"
    [ -f "$MANIFEST_SRC" ] || MANIFEST_SRC="$SCRIPT_DIR/VK_LAYER_REDRT_unlock_linux.json"
else
    MANIFEST_SRC="$SCRIPT_DIR/VK_LAYER_REDRT_unlock_autostart.json"
    [ -f "$MANIFEST_SRC" ] || MANIFEST_SRC="$SCRIPT_DIR/VK_LAYER_REDRT_unlock_linux_autostart.json"
fi

if [ ! -f "$MANIFEST_SRC" ]; then
    echo "ERROR: RedRT Vulkan layer JSON manifest not found in $SCRIPT_DIR" >&2
    exit 1
fi

DATA_HOME=${XDG_DATA_HOME:-"$HOME/.local/share"}
INSTALL_DIR="$DATA_HOME/redrt"
VULKAN_USER_DIR="$DATA_HOME/vulkan"
IMPLICIT_DIR="$VULKAN_USER_DIR/implicit_layer.d"
EXPLICIT_DIR="$VULKAN_USER_DIR/explicit_layer.d"

mkdir -p "$INSTALL_DIR/profiles" "$IMPLICIT_DIR" "$EXPLICIT_DIR"

TMP_SO="$INSTALL_DIR/.redrt_layer.so.tmp.$$"
cp -f "$SO_SRC" "$TMP_SO"
chmod 0755 "$TMP_SO"
mv -f "$TMP_SO" "$INSTALL_DIR/redrt_layer.so"

if [ -d "$SCRIPT_DIR/profiles" ]; then
    for toml in "$SCRIPT_DIR/profiles"/*.toml; do
        [ -f "$toml" ] && cp -f "$toml" "$INSTALL_DIR/profiles/"
    done
fi

for aux in LICENSE NOTICE compat.json redrt_triage.py; do
    if [ -f "$SCRIPT_DIR/$aux" ]; then
        cp -f "$SCRIPT_DIR/$aux" "$INSTALL_DIR/$aux"
    fi
done

TARGET_SO="$INSTALL_DIR/redrt_layer.so"
if [ "$MODE" = "explicit" ]; then
    DEST_JSON="$EXPLICIT_DIR/VK_LAYER_REDRT_unlock.json"
    OTHER_JSON="$IMPLICIT_DIR/VK_LAYER_REDRT_unlock.json"
else
    DEST_JSON="$IMPLICIT_DIR/VK_LAYER_REDRT_unlock.json"
    OTHER_JSON="$EXPLICIT_DIR/VK_LAYER_REDRT_unlock.json"
fi

if command -v python3 >/dev/null 2>&1; then
    python3 - "$MANIFEST_SRC" "$DEST_JSON" "$TARGET_SO" <<'PY'
import json, pathlib, sys
src, dst, so_path = sys.argv[1], sys.argv[2], sys.argv[3]
data = json.loads(pathlib.Path(src).read_text(encoding="utf-8"))
data["layer"]["library_path"] = so_path
tmp = dst + ".tmp"
pathlib.Path(tmp).write_text(json.dumps(data, indent=4) + "\n", encoding="utf-8")
pathlib.Path(tmp).replace(dst)
PY
else
    LC_ALL=C REDRT_INSTALL_SO="$TARGET_SO" awk '
        BEGIN {
            path = ENVIRON["REDRT_INSTALL_SO"]
            for (i = 1; i < 32; i++)
                control[sprintf("%c", i)] = sprintf("\\u%04x", i)
            for (i = 1; i <= length(path); i++) {
                c = substr(path, i, 1)
                if (c == "\\" || c == "\"") escaped = escaped "\\" c
                else if (c in control) escaped = escaped control[c]
                else escaped = escaped c
            }
            old = "\"./redrt_layer.so\""
        }
        {
            pos = index($0, old)
            if (pos) print substr($0, 1, pos - 1) "\"" escaped "\"" substr($0, pos + length(old))
            else print
        }
    ' "$MANIFEST_SRC" > "$DEST_JSON.tmp"
    mv -f "$DEST_JSON.tmp" "$DEST_JSON"
fi

rm -f "$OTHER_JSON"

echo "[RedRT] Installed user-level Vulkan layer ($MODE mode):"
echo "  Binary  : $TARGET_SO"
echo "  Manifest: $DEST_JSON"
if [ "$MODE" = "implicit" ]; then
    echo "  Bypass  : REDRT_DISABLE=1 <command>"
else
    echo "  Enable  : VK_LOADER_LAYERS_ENABLE=VK_LAYER_REDRT_unlock <command>"
fi
