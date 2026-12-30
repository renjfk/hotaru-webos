#!/usr/bin/env bash
# Builds and runs the webOS TV simulator on this Mac or Linux PC: the real app in a window,
# driven by the keyboard (TV remote keys: arrows = D-pad, Enter = select,
# Esc = back/quit; typing goes into fields and digit boxes) and the mouse wheel
# (the right stick: scrolls the log). Set
# HOTARU_NO_SPLASH=1 to skip the startup overlay while iterating on the UI.
# Settings and registered consoles persist in out/sim/config (override with
# HOTARU_CONFIG_DIR; delete the folder for a fresh start).
#
# Needs SDL2 (`brew install sdl2`, or `dnf install SDL2-devel`); LVGL is fetched into
# third_party/ by ./build.sh.
#
# Set HOTARU_NATIVE_CORE=ON to build with the same Core bridge as the TV.
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="$ROOT/out/sim"
export HOTARU_CONFIG_DIR="${HOTARU_CONFIG_DIR:-$BUILD/config}"

cmake -S "$ROOT/sim" -B "$BUILD" -DHOTARU_NATIVE_CORE="${HOTARU_NATIVE_CORE:-OFF}" -DCMAKE_BUILD_TYPE=Release -Wno-dev >/dev/null
cmake --build "$BUILD" -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
exec "$BUILD/hotaru-sim" "$@"
