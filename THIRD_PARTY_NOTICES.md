# Third-Party Notices

- This repository contains only original C++ source code and scripts. It contains **no prebuilt binaries, no ReShade headers/binaries, no DLSS5-Feeder code or binaries, and no NVIDIA proprietary SDK headers**.
- `src/ngx_abi.h` contains minimal clean-room interface declarations matching the `NVSDK_NGX_Parameter` virtual method layout required to call OptiScaler's exported NGX API functions (`NVSDK_NGX_D3D12_*`).
- **OptiScaler** (https://github.com/optiscaler/OptiScaler) must be obtained separately by the user and is used as `bin64\dxgi.dll`. All licensing terms of OptiScaler apply to your own OptiScaler installation.
