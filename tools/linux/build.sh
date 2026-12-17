# tools/linux/build.sh [target...] (run inside WSL): sync runtime/ and generated/ from C:\SCDA-Recomp into the WSL clone, build there (Release, clang 18).
set -e
rsync -a --delete --exclude build /mnt/c/SCDA-Recomp/runtime/ ~/SCDA-Recomp/runtime/
rsync -a /mnt/c/SCDA-Recomp/config/ ~/SCDA-Recomp/config/
rsync -a --delete /mnt/c/SCDA-Recomp/generated/ ~/SCDA-Recomp/generated/
[ -d ~/SCDA-Recomp/external/XenonRecomp/thirdparty/fmt ] || rsync -a /mnt/c/SCDA-Recomp/external/XenonRecomp/thirdparty/fmt ~/SCDA-Recomp/external/XenonRecomp/thirdparty/
cd ~/SCDA-Recomp
[ -f build-linux/build.ninja ] || cmake -S runtime -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ "-DCMAKE_CXX_FLAGS_RELEASE=-O2 -DNDEBUG" "-DCMAKE_C_FLAGS_RELEASE=-O2 -DNDEBUG" > /dev/null
ninja -C build-linux -k 0 "$@"
