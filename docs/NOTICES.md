# Third-party notices

This package is a modified build of **OptiScaler** (https://github.com/optiscaler/OptiScaler), licensed under the
**GNU General Public License v3.0**. The modified source (the "Atlas Fallen Fledge Bridge" changes) is published in the GitHub
repository this release belongs to; GPL-3.0 requires that the source of the shipped `winmm.dll` is available under the same
licence. Keep `LICENSE` (GPL-3.0) in the repository root and link it from the release page. The upstream commit this release is
based on is named in the release notes.

Bundled / referenced components
- **AMD FidelityFX SDK** (amd_fidelityfx_vk.dll, original FSR 3.1 DLL): MIT licence, texts in `Licenses/`.
- **Intel XeSS** (libxess.dll): Intel XeSS licence, text in `Licenses/XeSS_LICENSE.txt`.
- **fsr4vk** (FSR 4 INT8 for Vulkan, https://github.com/dvj5411/fsr4vk): "mixed-source" repository. Per its README, original
  code (OptiScaler fork and native Vulkan provider) is GPLv3, AMD-derived headers and model/shader payloads keep AMD's MIT
  licence, Zstandard is BSD. The README had no statement about redistributing its built DLLs and its releases page was empty
  when checked, so this package does **not** include that DLL: INSTALL.txt links to the project. Ask the author before bundling it.
- **NVIDIA DLSS** (nvngx_dlss.dll, optional): not bundled; use NVIDIA's own download and licence.
- OptiScaler's other dependencies (ImGui, FreeType (FTL), spdlog, Detours, ...) are built into winmm.dll under their own licences,
  listed in the upstream README.

"Atlas Fallen" and "Fledge" belong to their owners; this project is unofficial and not endorsed by them.
