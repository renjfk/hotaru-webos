#!/usr/bin/env bash
: "${build:?Missing build directory}" "${deps:?Missing dependency directory}" "${root:?Missing project root}"
: "${ZIG_DIR:?Set ZIG_DIR to an unpacked Zig 0.17.1 distribution}"
zig=$(cd "$ZIG_DIR" && pwd)

# Keep CMake's compiler probes and the actual build on the same soft-float ABI.
for tool in cc c++ ar ranlib; do
    {
        printf '#!/usr/bin/env bash\nexec %q %s' "$zig/zig" "$tool"
        case "$tool" in
            cc|c++) printf ' -target arm-linux-gnueabi.2.12 -mcpu=cortex_a7' ;;
        esac
        printf ' "$@"\n'
    } > "$build/bin/zig-$tool"
    chmod +x "$build/bin/zig-$tool"
done

export ZIG_GLOBAL_CACHE_DIR="${ZIG_GLOBAL_CACHE_DIR:-$root/out/zig-global}" ZIG_LOCAL_CACHE_DIR="${ZIG_LOCAL_CACHE_DIR:-$build/zig-local}"
export PKG_CONFIG_LIBDIR="$deps/lib/pkgconfig"
unset PKG_CONFIG_PATH
