# Fledge Bridge for Atlas Fallen (Vulkan)

**DLSS, XeSS and FSR 2.2 / 3.1 / 4 for the Vulkan version of Atlas Fallen**, plus SMAA, a sharpening slider, a jitter strength slider,
a live render scale and fixes for hair, foliage, texture sharpness, particles and motion blur.

Unofficial, single player only. Works with `AtlasFallen (VK).exe` only (the DX12 version is not touched).

> **Built on [OptiScaler](https://github.com/optiscaler/OptiScaler)**, licensed under the
> [GNU GPL v3.0](https://github.com/optiscaler/OptiScaler/blob/master/LICENSE). This repository is a fork of OptiScaler (upstream tag
> v0.9.5, commit `90d9568d576d93ebb2d6c1c207596d21e9900651`) and is released under the same licence. Many thanks to the OptiScaler
> authors and contributors; this project would not exist without their work.

## Download and install
1. Download the zip from the [Releases](../../releases) page.
2. Unzip it into the game's `bin` folder, next to `AtlasFallen (VK).exe` (Steam: `...\steamapps\common\Atlas Fallen\bin`). Overwrite when asked.
3. Optional: pick your FSR DLL (see `INSTALL.txt` and `FILES.txt` in the zip). Only one `amd_fidelityfx_upscaler_vk.dll` may be next to the exe.
4. Start the Vulkan version and turn on dynamic resolution / FSR2 in the game's graphics settings (it can be turned on in gameplay too).
5. Press **INSERT** to open the menu. The first section, "Atlas Fallen - Fledge Bridge", is ours.

All other settings live in `OptiScaler.ini`; every key is explained there.

## Features
- **RTX GPUs:** DLSS (preset E) at Native AA (100%) by default. Render scale, preset, sharpening and jitter strength are live in the overlay.
- **AMD, Intel, GTX:** the mod notices that DLSS is not available and switches to the OptiScaler path with FSR 2.2 (built in). FSR 3.1, FSR 4 INT8 and XeSS are one click away in the OptiScaler menu.
- **Anti-aliasing:** DLSS, No AA, SMAA (based on the SMAA 1x reference shaders) or the game's own FSR2. Jitter strength and sharpening work in the same modes.
- **Fixes:** hair ghosting, foliage and texture sharpness, particle motion blur; optional film grain removal and LOD distance override.

## Known limits
- Not tested on non-NVIDIA GPUs (written without one). Please report problems.
- The FSR 4 INT8 DLL from the [fsr4vk](https://github.com/dvj5411/fsr4vk) project is not included. FSR 4 INT8 is not widely tested on different hardware, so it is not the default.
- Windows only. Antivirus may warn about a proxy `winmm.dll` (same as upstream OptiScaler).

## Support
Open an [issue](../../issues) and attach `FledgeBridge.log` and `OptiScaler.log` (both are next to the game exe), your GPU, driver version and which upscaler path / FSR DLL you used.

## Build
Visual Studio 2022 or the VS Build Tools, Release x64, `OptiScaler.sln`, same requirements as upstream (submodules, see upstream README). The mod's code is in `OptiScaler/FledgeDiagnostic/`; changes to upstream files are small (see the commit list on the `atlas-fallen` branch). Put the repository in a path without spaces.

## Tips
These come from my own testing on one PC (RTX 4070 Ti Super, 4K). Your results may differ.

- **Resizable BAR:** forcing Resizable BAR on gave a small gain, about 102 to 105 fps. If your GPU and BIOS support it, it costs nothing to try.
- **Frame pacing:** of everything I tried (NVIDIA Control Panel limiter, RTSS, OptiScaler's limiter, an in-mod limiter), the [Special K](https://github.com/SpecialKO/SpecialK) frame limiter was the only one that gave low latency and smooth frame pacing with no hitches and no tearing in this game. Keep VRR off and in-game vsync off, and set the limit yourself.
  The game does not expose NVIDIA Reflex to Special K (it reports Reflex as unavailable), so the limiter does the work. The settings I used are in the screenshot below.

<details>
<summary>Special K settings screenshot</summary>

![Special K settings used for frame pacing](docs/images/specialk-settings.jpg)

Visible in the screenshot: Framerate Limit on at 60 fps, Graph Measurement "Frame Pace" with "Limiter Delay-to-Limiter Delay", Mode Normal, Drop Late Frames ticked, Auto VRR Mode off, Render Priority "Above Normal", Upgrade Low-Res Timers ticked.

</details>

## AI usage disclosure
This mod was developed with the help of AI assistants used in chat mode: GPT 6.2 (OpenAI) and Claude Opus 5.5 / Sonnet 5.5 (Anthropic). Every change was tested in game by the author, but expect rough edges and please report them.

## Credits and licences
- [OptiScaler](https://github.com/optiscaler/OptiScaler): the base of this project, GPL-3.0
- [AMD FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK): FSR 2.2 / 3.1 (MIT)
- [fsr4vk](https://github.com/dvj5411/fsr4vk): FSR 4 INT8 for Vulkan (not bundled)
- [Intel XeSS](https://github.com/intel/xess)
- [NVIDIA DLSS](https://github.com/NVIDIA/DLSS): the DLSS DLL comes from NVIDIA, not bundled
- [SMAA](https://github.com/iryoku/smaa) by Jimenez et al. (MIT)
- [Special K](https://github.com/SpecialKO/SpecialK): recommended frame limiter, not part of this mod

OptiScaler's own dependencies (Dear ImGui, spdlog, Detours, FreeType and others) are listed in the upstream README. Licence texts and details are in `NOTICES.md`.
"Atlas Fallen" and "Fledge" belong to their owners; this project is unofficial and not endorsed by them.
