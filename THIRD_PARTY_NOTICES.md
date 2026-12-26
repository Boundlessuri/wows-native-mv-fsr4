# Third-Party Notices

This repository contains only original source code, scripts, configuration templates and ReShade SDK headers. **It does not redistribute OptiScaler, ReShade binaries, NVIDIA DLSS DLLs, DLSS5-Feeder binaries, or any World of Warships game files.**

## Dependencies users must supply themselves
- **OptiScaler** (placed as `dxgi.dll` in the game's `bin64`, or loaded via its normal installation): provides the FSR4 upscaler and loads both ReShade (`LoadReShade`) and our MV source `.asi` plugin (`LoadAsiPlugins`). Subject to OptiScaler's own license.
- **ReShade 6.9.1** (`ReShade64.dll` with add-on support): rendering and add-on API host. Copyright (c) 2014 Patrick Mours. Licensed under BSD-3-Clause (see `LICENSES/ReShade-LICENSE.md`). The 8 header files in `third_party/reshade/` are unmodified from the official `crosire/reshade` tag `v6.9.1`.
- **DLSS5-Feeder** (`dlss5-feed.addon64` by Jean-Laurent ROUZIES): creates the synthetic DLSS (NGX D3D12) DLAA calls that OptiScaler intercepts. Copyright (c) 2026 Jean-Laurent ROUZIES, MIT License (see `LICENSES/DLSS5-Feeder-LICENSE.txt`, upstream: https://github.com/jlrouzies-fr/DLSS5-Feeder).
  - `src/shader/DLSS5_Feed.fx` is a minimal custom guide shader; its `RawDepth(uv)` helper formula is derived from upstream `DLSS5_Feed.fx` under the MIT license above.
- **NVIDIA `nvngx_dlss.dll`**: present in your OptiScaler/game directory; used by OptiScaler/DLSS5-Feeder runtime negotiation. Not distributed here.
