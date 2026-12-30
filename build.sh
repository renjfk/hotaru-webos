#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TOOLCHAIN_DIR="${TOOLCHAIN_DIR:-$HOME/webos-sdk/arm-webos-linux-gnueabi_sdk-buildroot}"
if [ -z "${ARES_BIN:-}" ]; then
    case "$(uname -s)-$(uname -m)" in
        Darwin-arm64)  ARES_BIN="$HOME/webos-sdk/bin/ares-cli-rs-v0.7.0-macos-aarch64" ;;
        Darwin-x86_64) ARES_BIN="$HOME/webos-sdk/bin/ares-cli-rs-v0.7.0-macos-x86_64" ;;
        Linux-aarch64) ARES_BIN="$HOME/webos-sdk/bin/ares-cli-rs-v0.7.0-linux-aarch64" ;;
        Linux-x86_64)  ARES_BIN="$HOME/webos-sdk/bin/ares-cli-rs-v0.7.0-linux-x86_64" ;;
        *)             ARES_BIN="$HOME/webos-sdk/bin/ares-cli-rs-v0.7.0-macos-aarch64" ;;
    esac
fi

[ -d "$TOOLCHAIN_DIR" ] || { echo "Toolchain not found at $TOOLCHAIN_DIR" >&2; exit 1; }
[ -x "$ARES_BIN/ares-package" ] || { echo "ares-package not found at $ARES_BIN" >&2; exit 1; }

# LVGL is not vendored in git; reuse the main worktree's copy or fetch the pinned tag on first build.
if [ ! -f "$SCRIPT_DIR/third_party/lvgl/lvgl.h" ] && [ ! -f "${HOTARU_LVGL_DIR:-}/lvgl.h" ]; then
    COMMON_GIT="$(git -C "$SCRIPT_DIR" rev-parse --git-common-dir 2>/dev/null || true)"
    MAIN_LVGL=""
    if [ -n "$COMMON_GIT" ]; then
        case "$COMMON_GIT" in
            /*) ;;
            *) COMMON_GIT="$SCRIPT_DIR/$COMMON_GIT" ;;
        esac
        MAIN_ROOT="$(cd "$COMMON_GIT/.." 2>/dev/null && pwd || true)"
        [ -n "$MAIN_ROOT" ] && MAIN_LVGL="$MAIN_ROOT/third_party/lvgl"
    fi
    if [ -z "$MAIN_LVGL" ] || [ ! -f "$MAIN_LVGL/lvgl.h" ]; then
        echo "Fetching LVGL v8.3.11..."
        git clone --depth 1 --branch v8.3.11 https://github.com/lvgl/lvgl.git "$SCRIPT_DIR/third_party/lvgl"
    fi
fi

export PATH="$ARES_BIN:$PATH"
export TOOLCHAIN_DIR
exec "$SCRIPT_DIR/scripts/core-build.sh"
