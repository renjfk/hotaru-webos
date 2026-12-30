#!/usr/bin/env bash
# Build the static libraries once, using the same ARM target as the final executable.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
deps=${HOTARU_DEPS:-$root/out/core-deps}
build=${DEPS_BUILD_DIR:-$root/out/deps-build}
jobs=${JOBS:-4}
mkdir -p "$build"/{bin,downloads,src} "$deps/licenses"
build=$(cd "$build" && pwd)
deps=$(cd "$deps" && pwd)
# shellcheck source=scripts/core-toolchain.sh
source "$root/scripts/core-toolchain.sh"
cd "$build"
fetch() {
    local name=$1 hash=$2 url=$3 file=downloads/$1.tar.gz
    if [ ! -f "$file" ]; then
        curl --proto '=https' --proto-redir '=https' -fLsS --retry 3 "$url" -o "$file"
    fi
    echo "$hash  $file" | shasum -a 256 -c -
    mkdir -p "src/$name"
    tar -xf "$file" -C "src/$name" --strip-components=1
}
fetch openssl-3.5.10 809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03 \
    https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz
fetch curl-8.24.0 879678355aba249bff88332d297dae28c606dbd435720faa52d166c2abf15ef4 \
    https://curl.se/download/curl-8.24.0.tar.gz
fetch opus-1.4 c9b32b4253be5ae63d1ff16eea06b94b5f0f2951b7a02aceef58e3a3ce49c51f \
    https://github.com/xiph/opus/releases/download/v1.4/opus-1.4.tar.gz
fetch json-c-0.17-20230812 024d302a3aadcbf9f78735320a6d5aedf8b77876c8ac8bbb95081ca55054c7eb \
    https://github.com/json-c/json-c/archive/json-c-0.17-20230812.tar.gz
export CC="$build/bin/zig-cc" AR="$build/bin/zig-ar" RANLIB="$build/bin/zig-ranlib"
mkdir -p openssl
(
    cd openssl
    perl ../src/openssl-3.5.10/Configure linux-armv4 --prefix="$deps" --libdir=lib --openssldir=/etc/ssl \
        no-shared no-module no-async no-tests no-docs no-asm -fPIC -O2
    make -j"$jobs" build_libs
    make install_dev
)
library() {
    local name=$1
    shift
    cmake -S "src/$name" -B "$name" -DCMAKE_C_COMPILER="$CC" -DCMAKE_AR="$AR" -DCMAKE_RANLIB="$RANLIB" \
        -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=arm -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DCMAKE_INSTALL_PREFIX="$deps" -DCMAKE_INSTALL_LIBDIR=lib \
        -DBUILD_SHARED_LIBS=OFF -DBUILD_STATIC_LIBS=ON -DBUILD_TESTING=OFF "$@"
    cmake --build "$name" --parallel "$jobs" --target install
}
library opus-1.4
library json-c-0.17-20230812 -DBUILD_APPS=OFF -DDISABLE_WERROR=ON
library curl-8.24.0 -DBUILD_CURL_EXE=OFF -DHTTP_ONLY=ON -DCURL_DISABLE_WEBSOCKETS=OFF \
    -DCURL_USE_OPENSSL=ON -DOPENSSL_ROOT_DIR="$deps" -DOPENSSL_USE_STATIC_LIBS=TRUE \
    -DOPENSSL_INCLUDE_DIR="$deps/include" -DOPENSSL_CRYPTO_LIBRARY="$deps/lib/libcrypto.a" \
    -DOPENSSL_SSL_LIBRARY="$deps/lib/libssl.a" -DCURL_ZLIB=OFF -DCURL_BROTLI=OFF -DCURL_ZSTD=OFF \
    -DUSE_NGHTTP2=OFF -DUSE_LIBIDN2=OFF -DCURL_USE_LIBPSL=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_USE_LIBSSH=OFF \
    -DCURL_USE_GSSAPI=OFF -DENABLE_ARES=OFF -DCURL_DISABLE_LDAP=ON -DCURL_USE_PKGCONFIG=OFF \
    -DCURL_CA_BUNDLE=/etc/ssl/certs/ca-certificates.crt -DCURL_CA_PATH=/etc/ssl/certs -DCURL_CA_FALLBACK=ON \
    -DBUILD_LIBCURL_DOCS=OFF -DBUILD_MISC_DOCS=OFF -DENABLE_CURL_MANUAL=OFF -DPICKY_COMPILER=OFF
cp src/openssl-3.5.10/LICENSE.txt "$deps/licenses/openssl.txt"
cp src/curl-8.24.0/COPYING "$deps/licenses/curl.txt"
cp src/opus-1.4/COPYING "$deps/licenses/opus.txt"
cp src/json-c-0.17-20230812/COPYING "$deps/licenses/json-c.txt"
