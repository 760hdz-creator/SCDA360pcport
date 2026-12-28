# tools/linux/package.sh (inside WSL): builds scda + setup tools and writes
# tools/linux/dist/SCDA-Recomp-<version>-Linux-x64.tar.gz (no game files).
set -e
bash /mnt/c/SCDA-Recomp/tools/linux/build.sh scda
bash /mnt/c/SCDA-Recomp/tools/linux/build_tools.sh > /dev/null
ver=$(grep -m1 -o "project(SCDARecomp VERSION [0-9.]*" /mnt/c/SCDA-Recomp/runtime/CMakeLists.txt | awk '{print $3}')
name=SCDA-Recomp-$ver-Linux-x64
stage=~/SCDA-Recomp/dist/$name; P=~/deps/prefix/lib
rm -rf ~/SCDA-Recomp/dist && mkdir -p $stage/lib $stage/licenses
cp ~/SCDA-Recomp/build-linux/scda ~/SCDA-Recomp/build-tools/scda-setup ~/SCDA-Recomp/build-tools/scda-xex-dump $stage/
strip $stage/scda $stage/scda-setup $stage/scda-xex-dump
cp -L $P/libSDL3.so.0 $P/libvkd3d-shader.so.1 $P/x86_64-linux-gnu/libdxvk_d3d11.so.0 $P/x86_64-linux-gnu/libdxvk_dxgi.so.0 $stage/lib/
cp /mnt/c/SCDA-Recomp/tools/linux/scda.sh /mnt/c/SCDA-Recomp/tools/linux/README-Linux.txt $stage/
cp /mnt/c/SCDA-Recomp/recomplauncher.json $stage/ # RecompLauncher reads it from every download
chmod +x $stage/scda.sh
cp /mnt/c/SCDA-Recomp/LICENSE $stage/LICENSE
cp ~/deps/prefix/share/licenses/SDL3/LICENSE.txt $stage/licenses/SDL3.txt
cp ~/deps/dxvk/LICENSE $stage/licenses/DXVK.txt
cp ~/deps/vkd3d/COPYING $stage/licenses/vkd3d-COPYING.txt; cp ~/deps/vkd3d/LICENSE $stage/licenses/vkd3d-LICENSE.txt
cp /mnt/c/SCDA-Recomp/runtime/fonts/OFL-*.txt $stage/licenses/
mkdir -p /mnt/c/SCDA-Recomp/tools/linux/dist
tar -C ~/SCDA-Recomp/dist -czf /mnt/c/SCDA-Recomp/tools/linux/dist/$name.tar.gz $name
ls -la /mnt/c/SCDA-Recomp/tools/linux/dist/$name.tar.gz
