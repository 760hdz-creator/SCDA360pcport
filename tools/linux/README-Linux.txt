Splinter Cell: Double Agent (Recomp) - Linux x86-64

Needs: a Vulkan 1.3 driver (Mesa RADV/ANV/NVK or the NVIDIA driver), and your own copy of the
Xbox 360 game (disc image, or the files of the disc in a folder). No game files are included.

1. Unpack this archive anywhere you can write (for example ~/Games/SCDA-Recomp).
2. Build the game folder from your disc:
       ./scda-setup /path/to/your/disc.iso
   (or ./scda-setup /path/to/extracted/disc/folder). It checks SC4_Offline.xex (V1, Title 555307D7).
3. Start the game:
       ./scda.sh

F1 opens the settings menu. Settings, saves and the shader cache are in
$XDG_DATA_HOME/SCDARecomp (default ~/.local/share/SCDARecomp). The logs (scda.log, DXVK scda_d3d11.log/scda_dxgi.log) are next to scda.

Included libraries (lib/, each under its own license in licenses/): SDL3 (zlib),
DXVK native (zlib), vkd3d-shader (LGPL-2.1, source: https://gitlab.winehq.org/wine/vkd3d plus
tools/linux/vkd3d-1.19-scda.patch in this project's repository).
