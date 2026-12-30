#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
: "${ZIG_DIR:?Set ZIG_DIR to an unpacked Zig 0.17.1 distribution}"
sdk=${TOOLCHAIN_DIR:-${WEBOS_SDK:-$HOME/webos-sdk}/arm-webos-linux-gnueabi_sdk-buildroot}
sysroot=${WEBOS_SYSROOT:-$sdk/arm-webos-linux-gnueabi/sysroot}
deps=${HOTARU_DEPS:-$root/out/core-deps}
build=${CORE_BUILD_DIR:-$root/out/core-webos}
mkdir -p "$build/bin"
build=$(cd "$build" && pwd)
# shellcheck source=scripts/core-toolchain.sh
source "$root/scripts/core-toolchain.sh"
prefix=$sdk/bin/arm-webos-linux-gnueabi-
notices="$zig/LICENSE;$zig/lib/libcxx/LICENSE.TXT;$zig/lib/libcxxabi/LICENSE.TXT;$zig/lib/libunwind/LICENSE.TXT"
# Include the distribution's glibc notices as well as the static C++ runtime.
notices="$notices;$zig/lib/libc/glibc/LICENSES"
lgpl=${LGPL_LICENSE_FILE:-/usr/share/common-licenses/LGPL-2.1}
if [ -f "$lgpl" ]; then
    notices="$notices;$lgpl"
fi
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING="${BUILD_TESTING:-OFF}" \
    -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" \
    -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=armv7l \
    -DCMAKE_C_COMPILER="$build/bin/zig-cc" -DCMAKE_CXX_COMPILER="$build/bin/zig-c++" \
    -DCMAKE_AR="$build/bin/zig-ar" -DCMAKE_RANLIB="$build/bin/zig-ranlib" \
    -DCMAKE_READELF="${READELF:-${prefix}readelf}" \
    -DCMAKE_FIND_ROOT_PATH="$deps" -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER \
    -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY \
    -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY -DWEBOS_SYSROOT="$sysroot" \
    -DCHIAKI_CORE_SOURCE="${CHIAKI_CORE_SOURCE:-$root/chiaki-ng-core}" -DHOTARU_DEPS="$deps" \
    -DLIBCHIAKING_COMMIT="${LIBCHIAKING_COMMIT:-$(git -C "$root/chiaki-ng-core" rev-parse --short=12 HEAD)}" \
    -DCORE_OPENSSL_LICENSE="$deps/licenses/openssl.txt" -DCORE_CURL_LICENSE="$deps/licenses/curl.txt" \
    -DCORE_RUNTIME_LICENSES="$notices" -DCMAKE_INSTALL_PREFIX="$build/staging"
cmake --build "$build" --parallel "${JOBS:-4}"
cmake --install "$build"
if [ "${PACKAGE:-1}" = 1 ]; then
    cmake --build "$build" --target hotaru-package
fi
