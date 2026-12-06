# tools/linux/deps.sh (run in WSL as dev): builds SDL3 (external/SDL), DXVK v2.7.1 native (SDL3 WSI) and vkd3d 1.19
# (+ tools/linux/vkd3d-1.19-scda.patch: SV_ClipDistance/SV_CullDistance in HLSL->TPF; visit budget in
# evaluate_conditionals_recurse, exponential on the translator's select chains) into ~/deps/prefix.
# Sources: git clone --branch v2.7.1 --recursive https://github.com/doitsujin/dxvk ~/deps/dxvk;
# git clone --branch vkd3d-1.19 https://gitlab.winehq.org/wine/vkd3d.git ~/deps/vkd3d. apt: meson ninja-build
# glslang-tools bison flex mingw-w64-tools libvulkan-dev spirv-headers clang (and the SDL3 X11/Wayland dev packages).
set -e
P=$HOME/deps/prefix; mkdir -p $P
export PKG_CONFIG_PATH=$P/lib/pkgconfig:$P/lib/x86_64-linux-gnu/pkgconfig
echo "== SDL3"; cd ~/SCDA-Recomp/external/SDL
cmake -S . -B ~/deps/build-sdl -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$P -DSDL_SHARED=ON -DSDL_STATIC=ON -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF > ~/deps/sdl.log 2>&1
ninja -C ~/deps/build-sdl install >> ~/deps/sdl.log 2>&1; tail -1 ~/deps/sdl.log
echo "== dxvk"; cd ~/deps/dxvk; ls include/vulkan/include include/spirv/include | head -4
rm -rf build-native
meson setup build-native --buildtype release --prefix $P -Dnative_sdl3=enabled -Dnative_sdl2=disabled -Dnative_glfw=disabled > ~/deps/dxvk.log 2>&1 || { tail -30 ~/deps/dxvk.log; exit 1; }
ninja -C build-native install >> ~/deps/dxvk.log 2>&1 || { tail -30 ~/deps/dxvk.log; exit 1; }; tail -1 ~/deps/dxvk.log
echo "== vkd3d"; cd ~/deps/vkd3d
git checkout -q libs/vkd3d-shader/tpf.c libs/vkd3d-shader/hlsl_codegen.c && git apply /mnt/c/SCDA-Recomp/tools/linux/vkd3d-1.19-scda.patch
[ -f configure ] || ./autogen.sh > ~/deps/vkd3d.log 2>&1
mkdir -p build && cd build
../configure --prefix=$P WIDL=x86_64-w64-mingw32-widl --disable-tests --disable-doxygen-doc >> ~/deps/vkd3d.log 2>&1 || { tail -30 ~/deps/vkd3d.log; exit 1; }
make -j32 >> ~/deps/vkd3d.log 2>&1 || { grep -m5 -i error ~/deps/vkd3d.log; tail -20 ~/deps/vkd3d.log; exit 1; }
make install >> ~/deps/vkd3d.log 2>&1
ls $P/lib $P/bin
