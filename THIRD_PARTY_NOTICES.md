# Third-party notices

SCDA Recomp is licensed under GPL-3.0 (see `LICENSE`). It builds on or adapts:

| Project | License | Use | URL |
|-|-|-|-|
| XenonRecomp / XenonAnalyse / XenonUtils | MIT | PPC recompiler, XEX loader (patched: `tools/patches/xenonrecomp_scda.patch`) | https://github.com/hedge-dev/XenonRecomp |
| XenosRecomp | MIT | Shader microcode translator, forked into `runtime/src/gpu/xenos/` (modified) | https://github.com/hedge-dev/XenosRecomp |
| UnleashedRecomp | GPL-3.0 | Reference runtime; kernel/XAM HLE patterns adapted | https://github.com/hedge-dev/UnleashedRecomp |
| Xenia | BSD-3-Clause | XEX patching code inside XenonUtils (`xex_patcher`); format reference | https://github.com/xenia-project/xenia |
| simde | MIT | SIMD intrinsics used by recompiled code | https://github.com/simd-everywhere/simde |
| libmspack | LGPL-2.1 | LZX decompression inside XenonUtils | https://www.cabextract.org.uk/libmspack/ |
| tiny-AES-c | Unlicense | XEX decryption inside XenonUtils | https://github.com/kokke/tiny-AES-c |
| fmt | MIT | Formatting in XenonRecomp | https://github.com/fmtlib/fmt |
| toml++ | MIT | Config parsing in XenonRecomp | https://github.com/marzer/tomlplusplus |
| FFmpeg (n7.1) | LGPL-2.1+ | XMA audio decoding: libavutil + WMA Pro/XMA2 decoder subset, built unmodified from `external/ffmpeg` (`tools/ffmpeg/`, `runtime/ffmpeg_xma.cmake`) | https://ffmpeg.org |
| Dear ImGui (v1.91.9) | MIT | Extra Settings menu (F1 / L3+R3), vendored unmodified in `runtime/thirdparty/imgui/` | https://github.com/ocornut/imgui |
| AMD FidelityFX CAS | MIT | Sharpening filter math, reimplemented in `kPostPs` (`runtime/src/gpu/d3d11_renderer.cpp`) | https://github.com/GPUOpen-Effects/FidelityFX-CAS |
| Russo One (Jovanny Lemonad) | SIL OFL 1.1 | Cyrillic glyphs for the Title menu fonts (Russian text), subset in `runtime/fonts/` (`OFL-RussoOne.txt`) | https://github.com/google/fonts/tree/main/ofl/russoone |
| Roboto Condensed (Google) | SIL OFL 1.1 | Cyrillic glyphs for the Text/lcd menu fonts (Russian text), weight 500 instance, subset in `runtime/fonts/` (`OFL-RobotoCondensed.txt`) | https://github.com/google/fonts/tree/main/ofl/robotocondensed |

The Tekken Tag Tournament 2 PC port (https://github.com/shihabal3amri/tekken-tag-tournament-2-pc)
is used as a design reference only. No code from it is included: it has no license.

Splinter Cell: Double Agent is the property of Ubisoft. This project contains no game data.

## AMD FidelityFX SDK 1.1.4

Frame generation (`runtime/src/gpu/fg/ffx/`, headers) and AMD's signed `amd_fidelityfx_vk.dll`, which the Windows
`scda.exe` contains. https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK, copyright Advanced Micro Devices, Inc.,
MIT license: `runtime/src/gpu/fg/ffx/LICENSE.txt`.

## Vulkan headers

`runtime/thirdparty/vulkan/` and `runtime/thirdparty/vk_video/`. https://github.com/KhronosGroup/Vulkan-Headers,
copyright The Khronos Group Inc., Apache License 2.0.
