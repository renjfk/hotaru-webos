#!/usr/bin/env bash
# Builds and runs the host behaviour tests on macOS or Linux (needs SDL2: `brew install sdl2`
# or `dnf install SDL2-devel`). Reuses LVGL from third_party/lvgl (or the main git worktree's,
# fetching v8.3.11 if absent). Safe to run in parallel across temp worktrees or within the same
# checkout: builds lock per build dir, and each pass runs in its own isolated temp directory.
# Screenshots of each step land in out/host-tests/shots/*.ppm (or HOTARU_SHOTS_DIR).
# Exit status = number of failures.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD="${HOTARU_TEST_BUILD_DIR:-$ROOT/out/host-tests}"
SHOTS="${HOTARU_SHOTS_DIR:-$BUILD/shots}"

resolve_lvgl() {
    if [ -n "${HOTARU_LVGL_DIR:-}" ] && [ -f "$HOTARU_LVGL_DIR/lvgl.h" ]; then
        printf '%s\n' "$HOTARU_LVGL_DIR"
        return 0
    fi
    if [ -f "$ROOT/third_party/lvgl/lvgl.h" ]; then
        printf '%s\n' "$ROOT/third_party/lvgl"
        return 0
    fi
    local common_git main_root
    common_git="$(git -C "$ROOT" rev-parse --git-common-dir 2>/dev/null || true)"
    if [ -n "$common_git" ]; then
        case "$common_git" in
            /*) ;;
            *) common_git="$ROOT/$common_git" ;;
        esac
        main_root="$(cd "$common_git/.." 2>/dev/null && pwd || true)"
        if [ -n "$main_root" ] && [ -f "$main_root/third_party/lvgl/lvgl.h" ]; then
            printf '%s\n' "$main_root/third_party/lvgl"
            return 0
        fi
    fi
    # Neither this checkout nor the main worktree has LVGL: clone into a temp dir and move into place.
    mkdir -p "$ROOT/third_party"
    local tmp
    tmp="$(mktemp -d "$ROOT/third_party/.lvgl.XXXXXX")"
    if git clone --depth 1 --branch v8.3.11 https://github.com/lvgl/lvgl.git "$tmp" >&2; then
        if mv "$tmp" "$ROOT/third_party/lvgl" 2>/dev/null; then
            printf '%s\n' "$ROOT/third_party/lvgl"
            return 0
        fi
        # Another concurrent run moved LVGL into place first.
        rm -rf "$tmp"
        if [ -f "$ROOT/third_party/lvgl/lvgl.h" ]; then
            printf '%s\n' "$ROOT/third_party/lvgl"
            return 0
        fi
    else
        rm -rf "$tmp"
    fi
    echo "Failed to locate or fetch LVGL v8.3.11" >&2
    return 1
}

LVGL_DIR="$(resolve_lvgl)"

TMP_BASE="${TMPDIR:-/tmp}"
RUN_DIR="$(mktemp -d "${TMP_BASE%/}/hotaru-host-tests.XXXXXX")"
LOCK_DIR="$BUILD.lock"
LOCK_HELD=0
v1_pid=""

# shellcheck disable=SC2329 # invoked via trap
cleanup() {
    if [ -n "$v1_pid" ]; then
        kill "$v1_pid" 2>/dev/null || true
        wait "$v1_pid" 2>/dev/null || true
    fi
    if [ "$LOCK_HELD" = 1 ]; then
        rm -rf "$LOCK_DIR"
        LOCK_HELD=0
    fi
    rm -rf "$RUN_DIR"
}
trap cleanup EXIT

acquire_build_lock() {
    mkdir -p "$(dirname "$BUILD")"
    while ! mkdir "$LOCK_DIR" 2>/dev/null; do
        if [ -f "$LOCK_DIR/pid" ]; then
            local owner
            owner="$(cat "$LOCK_DIR/pid" 2>/dev/null || true)"
            if [ -n "$owner" ] && ! kill -0 "$owner" 2>/dev/null; then
                rm -rf "$LOCK_DIR"
                continue
            fi
        fi
        sleep 0.1
    done
    printf '%s\n' "$$" >"$LOCK_DIR/pid"
    LOCK_HELD=1
}

release_build_lock() {
    if [ "$LOCK_HELD" = 1 ]; then
        rm -rf "$LOCK_DIR"
        LOCK_HELD=0
    fi
}

# Serialize configure/build only within the same $BUILD directory so concurrent runs in
# different worktrees build in parallel, while concurrent runs in one checkout do not collide.
acquire_build_lock
cmake -S "$ROOT/tests/host" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DLVGL_DIR="$LVGL_DIR" -Wno-dev >/dev/null
cmake --build "$BUILD" -j"$(sysctl -n hw.ncpu 2>/dev/null || nproc)"
# Copy the binary into RUN_DIR so a concurrent rebuild in $BUILD cannot overwrite our executable.
cp "$BUILD/host-tests" "$RUN_DIR/host-tests"
release_build_lock

mkdir -p "$RUN_DIR/shots" "$RUN_DIR/v1-shots" "$SHOTS"

# Run both passes concurrently in isolated runtime directories, keeping output ordered.
HOTARU_TEST_DIR="$RUN_DIR/v1" HOTARU_SHOTS_DIR="$RUN_DIR/v1-shots" \
    "$RUN_DIR/host-tests" v1-settings >"$RUN_DIR/v1.log" 2>&1 &
v1_pid=$!

main_rc=0
HOTARU_TEST_DIR="$RUN_DIR/main" HOTARU_SHOTS_DIR="$RUN_DIR/shots" \
    "$RUN_DIR/host-tests" || main_rc=$?

v1_rc=0
wait "$v1_pid" || v1_rc=$?
v1_pid=""
cat "$RUN_DIR/v1.log"

for f in "$RUN_DIR/shots/"*; do
    [ -e "$f" ] || continue
    base="$(basename "$f")"
    cp "$f" "$SHOTS/.$base.$$" && mv -f "$SHOTS/.$base.$$" "$SHOTS/$base"
done

exit $((main_rc + v1_rc))
