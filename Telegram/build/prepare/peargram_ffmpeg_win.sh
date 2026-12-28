#!/usr/bin/env bash
# Use the MSYS2 UCRT pkgconf executable with Windows-native search paths.
# FFmpeg itself still uses the upstream MSVC build script and its codec list.
set -euo pipefail

prefix="$(cd ../local && pwd)"
pc_dir="$(cygpath -am "$prefix/lib/pkgconfig")"
pkgconf="$(cygpath -au "$THIRDPARTY_DIR")/msys64/ucrt64/bin/pkgconf.exe"
test -x "$pkgconf"
test -d "$prefix/lib/pkgconfig"

export PEARGRAM_PKGCONF="$pkgconf"
export PEARGRAM_PKG_CONFIG_DIR="$pc_dir"

tools_dir="$PWD/.peargram-tools"
mkdir -p "$tools_dir"
cat > "$tools_dir/pkg-config" <<'WRAPPER'
#!/usr/bin/env bash
set -euo pipefail
export PKG_CONFIG_PATH="$PEARGRAM_PKG_CONFIG_DIR"
export PKG_CONFIG_LIBDIR="$PEARGRAM_PKG_CONFIG_DIR"
# The native UCRT executable expects a Windows path list, not an MSYS path.
export MSYS2_ENV_CONV_EXCL="PKG_CONFIG_PATH;PKG_CONFIG_LIBDIR;${MSYS2_ENV_CONV_EXCL:-}"
exec "$PEARGRAM_PKGCONF" "$@"
WRAPPER
chmod +x "$tools_dir/pkg-config"
export PATH="$tools_dir:$PATH"

echo "PearGram: pkg-config directory: $pc_dir"
echo "PearGram: pkg-config executable: $pkgconf"
ls -l "$prefix/lib/pkgconfig"
pkg-config --version
for package in dav1d openh264 opus vpx; do
    pkg-config --print-errors --exists "$package"
    pkg-config --modversion "$package"
    pkg-config --cflags --libs "$package"
done
pkg-config --print-errors --exists 'dav1d >= 1.0.0'

# Preserve the configuration log for diagnosing compiler/linker failures, not
# just pkg-config failures, without disabling any of the upstream codecs.
if bash ../patches/build_ffmpeg_win.sh; then
    exit 0
else
    status=$?
    if test -f ffbuild/config.log; then
        echo '=== FFmpeg configure log (last 160 lines) ==='
        tail -n 160 ffbuild/config.log
    fi
    exit "$status"
fi
