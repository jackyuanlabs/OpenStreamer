#!/usr/bin/env bash
# Called by build-ffmpeg.ps1 inside MSYS2 bash with the MSVC environment already imported.
# Expects: OS_REPO, OS_VCPKG_PREFIX, OS_JOBS, OS_CLEAN (Windows paths are fine).
set -euo pipefail

repo=$(cygpath -u "$OS_REPO")
src="$repo/third_party/ffmpeg/src"
build="$repo/third_party/ffmpeg/build"
install_m=$(cygpath -m "$repo/third_party/ffmpeg/install")
vcpkg_m=$(cygpath -m "$OS_VCPKG_PREFIX")

# MSYS2 ships coreutils' /usr/bin/link.exe; make sure MSVC's link.exe wins.
msvc_bin=$(cygpath -u "$VCToolsInstallDir")bin/Hostx64/x64
export PATH="$msvc_bin:$PATH"
[[ "$(command -v link)" == "$msvc_bin/link" ]] || { echo "MSVC link.exe not first in PATH" >&2; exit 1; }

# Native (mingw) pkgconf: understands Windows paths and emits D:/... paths that cl.exe accepts.
# PKG_CONFIG_LIBDIR (not _PATH) so only the vcpkg packages are visible.
export PKG_CONFIG_LIBDIR="$vcpkg_m/lib/pkgconfig"
unset PKG_CONFIG_PATH

if [[ "$OS_CLEAN" == "1" ]]; then rm -rf "$build"; fi
mkdir -p "$build"
cd "$build"

# Out-of-tree build keeps third_party/ffmpeg/src pristine.
# -MD: the vcpkg triplet (x64-windows-static-md) links the DLL CRT; cl's default /MT would leave
# libcrypto/srt's __imp_* CRT references unresolved and configure would report "srt not found".
if [[ ! -f ffbuild/config.mak || "$src/configure" -nt ffbuild/config.mak || "$0" -nt ffbuild/config.mak ]]; then
  "$src/configure" \
    --toolchain=msvc \
    --arch=x86_64 \
    --target-os=win64 \
    --prefix="$install_m" \
    --pkg-config=/mingw64/bin/pkgconf.exe \
    --pkg-config-flags=--static \
    --extra-cflags="-MD -I$vcpkg_m/include" \
    --extra-ldflags="-LIBPATH:$vcpkg_m/lib" \
    --enable-shared \
    --disable-static \
    --enable-gpl \
    --enable-version3 \
    --enable-libsrt \
    --enable-libx264 \
    --enable-mediafoundation \
    --disable-doc \
    --disable-ffplay \
    --enable-ffmpeg \
    --enable-ffprobe \
    --disable-debug
fi

make -j"$OS_JOBS"
make install

# Runtime: everything vcpkg provides is linked statically (x64-windows-static-md), so the
# ffmpeg DLLs only depend on the MSVC runtime.
echo
echo "ffmpeg installed to $install_m"
ls "$install_m/bin"
