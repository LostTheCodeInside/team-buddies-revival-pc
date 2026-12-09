# Credits

| What | Used for | Licence |
|---|---|---|
| [SDL3](https://libsdl.org) 3.4 | controllers, rumble, hot-plugging (`third_party/SDL3`, `SDL3.dll`); on Linux and macOS also the window, sound and the Vulkan renderer (SDL GPU, `libSDL3.so.0`, `libSDL3.0.dylib`) | zlib, `licenses/SDL3.txt` |
| [MoltenVK](https://github.com/KhronosGroup/MoltenVK) | Vulkan on macOS (`libMoltenVK.dylib`) | Apache 2.0, `licenses/MoltenVK.txt` |
| [Roboto](https://github.com/googlefonts/roboto-classic) | the launcher's text, the letters in the README's pictures | OFL 1.1, `licenses/Roboto-OFL.txt` |
| [Material Symbols](https://github.com/google/material-design-icons) | the launcher's icons | Apache 2.0, `licenses/MaterialSymbols-Apache-2.0.txt` |
| [stb_truetype](https://github.com/nothings/stb) (Sean Barrett) | drawing text in the Linux and Mac launcher (`third_party/stb`) | MIT or public domain, `licenses/stb.txt` |
| [dr_mp3](https://github.com/mackron/dr_libs) (David Reid, after minimp3 by lieff) | a custom level's own music (`music.mp3`; `third_party/dr_libs`, commit `dfbebc3`) | public domain or MIT-0, `licenses/dr_mp3.txt` |
| Hyllian's xBR-lv2 | the `xbr` texture filter, ported to HLSL in `runtime/shaders/gpu.hlsl` | MIT, `licenses/xBR-lv2.txt` |
| [AMD FidelityFX Super Resolution 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) (EASU, RCAS) | the `fmv_filter = sharp` movie scaling, ported to HLSL in `runtime/shaders/present.hlsl` | MIT, `licenses/AMD-FidelityFX-FSR1.txt` |
| FXAA, after Timothy Lottes | the `fxaa` anti-aliasing (written from the published algorithm) | — |
| psx-spx (Martin Korth, nocash) and the PlayStation emulation community's documentation | how the PlayStation hardware behaves | — |

*Team Buddies* and its data, names and trademarks belong to their owners. This project is not affiliated
with them.
