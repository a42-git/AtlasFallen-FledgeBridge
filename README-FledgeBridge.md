# Atlas Fallen - Fledge Bridge (OptiScaler fork)

DLSS, FSR 2.2 / 3.1 / 4 and XeSS for the **Vulkan** version of Atlas Fallen, plus SMAA, a sharpening slider and fixes for hair,
foliage, texture sharpness, particles and motion blur. A fork of [OptiScaler](https://github.com/optiscaler/OptiScaler), GPL-3.0.
Unofficial, single player only.

## Features
- Replaces the game's FSR2 slot with NVIDIA DLSS (preset E by default, Native AA = 100% scale), or with OptiScaler's XeSS / FSR 2.2 /
  FSR 3.1 / FSR 4 on any GPU. Without DLSS support the mod switches to the OptiScaler path with FSR 2.2 by itself.
- Live render scale, output scaling, sharpening, jitter strength, SMAA / No AA / Native in-engine FSR2, LOD distance override.
- Hair previous-frame positions, hair reactive mask, foliage mip bias, material sampler bias, optional film grain removal,
  motion blur that no longer smears particles.
- FSR 3.1 or FSR 4 INT8: swap `amd_fidelityfx_upscaler_vk.dll` (the FSR 4 DLL comes from the fsr4vk project).

## Install
Download the zip from Releases, read `INSTALL.txt` inside. Settings are documented in `OptiScaler.ini` (section `[FledgeBridge]`).

## Build
Visual Studio 2022, Release x64, `OptiScaler.sln`; same requirements as upstream OptiScaler (see its README for submodules and
build steps). The mod's own code is in `OptiScaler/FledgeDiagnostic/`; the changes to upstream files are small (see the commit list).

## Support
Open an issue with `FledgeBridge.log` and `OptiScaler.log` (both are next to the game exe), your GPU, driver version and which
upscaler path / FSR DLL you used.

## Credits and licences
OptiScaler by the OptiScaler contributors; AMD FidelityFX; Intel XeSS; fsr4vk by dvj5411; see `NOTICES.md`.
