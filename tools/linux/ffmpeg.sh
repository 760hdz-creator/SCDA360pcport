# tools/linux/ffmpeg.sh (run in WSL as dev): configure FFmpeg n7.1 for the XMA decoder only (same options as
# tools/ffmpeg/configure.bat, native clang toolchain) into ~/SCDA-Recomp/external/ffmpeg/build, then list its sources
# (tools/ffmpeg/gen_sources.py -> sources.cmake). runtime/CMakeLists.txt builds scda_xma from them. Without this
# the Linux build had no XMA decoder: music, voices and most effects were silent (GitHub #3).
# Source: external/ffmpeg/FFmpeg-n7.1 (github.com/FFmpeg/FFmpeg/archive/refs/tags/n7.1.tar.gz,
# sha256 7ddad2d992bd250a6c56053c26029f7e728bebf0f37f80cf3f8a0e6ec706431a), copied from C:\SCDA-Recomp if missing.
set -e
R=~/SCDA-Recomp
[ -f $R/external/ffmpeg/FFmpeg-n7.1/configure ] || { mkdir -p $R/external/ffmpeg; rsync -a /mnt/c/SCDA-Recomp/external/ffmpeg/FFmpeg-n7.1 $R/external/ffmpeg/; }
rsync -a /mnt/c/SCDA-Recomp/tools/ffmpeg/ $R/tools/ffmpeg/
mkdir -p $R/external/ffmpeg/build && cd $R/external/ffmpeg/build
../FFmpeg-n7.1/configure --cc=clang --disable-everything --disable-programs --disable-doc --disable-avdevice \
  --disable-avformat --disable-swresample --disable-swscale --disable-postproc --disable-avfilter --disable-network \
  --disable-asm --disable-debug --disable-autodetect --enable-decoder=xma2,wmapro > configure.log 2>&1 || { tail -20 configure.log; exit 1; }
# configure leaves libavutil/ffversion.h to make; runtime/ffmpeg_xma.cmake writes it.
python3 -I $R/tools/ffmpeg/gen_sources.py
