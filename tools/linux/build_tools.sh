# tools/linux/build_tools.sh (inside WSL): Linux builds of the setup tools -> ~/SCDA-Recomp/build-tools/
#   scda-xex-dump (tools/xex_dump: SC4_Offline.xex -> SC4_Offline.img + .xexhdr)
#   scda-setup    (tools/linux/setup.cpp: Xbox 360 ISO -> game/, then scda-xex-dump)
set -e
ver=$(grep -m1 -o "project(SCDARecomp VERSION [0-9.]*" /mnt/c/SCDA-Recomp/runtime/CMakeLists.txt | awk '{print $3}')
X=/mnt/c/SCDA-Recomp/external/XenonRecomp
T=$X/thirdparty
out=~/SCDA-Recomp/build-tools; mkdir -p $out/obj
cd $out/obj
clang -O2 -c $T/libmspack/libmspack/mspack/lzxd.c -I$T/libmspack/libmspack/mspack -o lzxd.o
clang -O2 -c $T/tiny-AES-c/aes.c -I$T/tiny-AES-c -o aes.o
for f in xex image xex_patcher memory_mapped_file; do
  clang++ -std=c++20 -O2 -DNOMINMAX -c $X/XenonUtils/$f.cpp -I$X/XenonUtils -I$T/simde -I$T/libmspack/libmspack/mspack -I$T/tiny-AES-c -I$T/TinySHA1 -I$T/disasm -o $f.o
done
clang++ -std=c++20 -O2 /mnt/c/SCDA-Recomp/tools/xex_dump/main.cpp -I$X/XenonUtils -I$T/simde -I$T/disasm *.o -o $out/scda-xex-dump
[ -f /mnt/c/SCDA-Recomp/tools/linux/setup.cpp ] && clang++ -std=c++20 -O2 -DSCDA_VERSION=\"$ver\" /mnt/c/SCDA-Recomp/tools/linux/setup.cpp -I/mnt/c/SCDA-Recomp/runtime/src -I/mnt/c/SCDA-Recomp/config -o $out/scda-setup
ls -la $out
