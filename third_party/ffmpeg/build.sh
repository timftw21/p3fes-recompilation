#!/bin/sh
# The configure line and the build of FFmpeg 8.1.3 (third_party/ffmpeg/build.cmd runs this under the msys2 shell that vcpkg keeps, with the MSVC environment and clang-cl,
# lld-link, llvm-lib, llvm-nm and nasm on PATH). Usage: build.sh <work dir as a Windows path>; it expects <work>/src (the extracted tarball) and writes <work>/build and <work>/install.
set -e
# ar-lib (automake's wrapper, in the msys2 tree) turns the archiver call of the makefiles (ar rc out objs) into llvm-lib's: configure only knows Microsoft's lib.exe by its banner.
PATH=/usr/share/automake-1.17:$PATH
work=$(cygpath -u "$1")
jobs=2
rm -rf "$work/build" "$work/install"
mkdir -p "$work/build" "$work/install"
cd "$work/build"
# LGPL 2.1 or later only: no --enable-gpl, --enable-version3 or --enable-nonfree. Nothing is built that the movie player does not use: the game's
# movies are Sofdec SFD files, an MPEG program stream with MPEG-1 video and ADX audio (knowledge/movies.tsv); the bytes come from a custom
# AVIOContext, so there are no protocols and no network. swscale is left out (the player converts the planes itself).
# --enable-w32threads: slice threads. -MD: the dynamic C runtime, which the project's own CMake build (Release, clang-cl) uses.
../src/configure \
    --prefix="$work/install" \
    --toolchain=msvc --arch=x86_64 --target-os=win32 \
    --cc=clang-cl --host-cc=clang-cl --cxx=clang-cl --ld=lld-link --nm=llvm-nm --windres=rc.exe --ar="ar-lib llvm-lib" --ranlib=: \
    --disable-everything --disable-programs --disable-doc --disable-network --disable-autodetect --disable-debug \
    --enable-static --disable-shared \
    --disable-avdevice --disable-avfilter --disable-swscale \
    --enable-avcodec --enable-avformat --enable-avutil --enable-swresample \
    --enable-w32threads --extra-cflags=-MD \
    --enable-decoder=mpeg1video --enable-decoder=mpeg2video --enable-decoder=adpcm_adx \
    --enable-demuxer=mpegps \
    --enable-parser=mpegvideo --enable-parser=adx
echo "=== CONFIGURED ==="
make -j"$jobs"
echo "=== BUILT ==="
make install
echo "=== INSTALLED ==="
