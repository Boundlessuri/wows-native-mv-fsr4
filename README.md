# wows-native-mv-fsr4 — Dual-Mode FSR4 TAA/Upscaling Bridge

在纯 DX11 的《战舰世界》里，**不走 ReShade、不走 DLSS5-Feeder**，用 OptiScaler 作为 `dxgi.dll` 加载本 `.asi` 插件，通过 OptiScaler 导出的原生 NGX D3D12 接口（`NVSDK_NGX_D3D12_*`）驱动 FSR4，并把结果写回游戏原生管线中 HUD 之前的颜色输出。

## 双模式自动绑定游戏内 `FSR 1.0` 开关（实测免重启热切换）
| 游戏内设置 | 引擎内部渲染尺寸 | 桥接自动执行模式 | 默认 FSR4 档位 | 写入位置 |
|---|---|---|---|---|
| `FSR 1.0` **关闭** | 全分辨率（2560×1440，等于屏幕尺寸） | **FSR4 AA（DLAA）** | `PerfQualityAA = 5`（DLAA） | 写回 TAA 输出 `u0`（线性色） |
| `FSR 1.0` **开启** | 缩小分辨率（原生 FSR1 固定 75%，即 1920×1080） | **FSR4 Upscaling** | `PerfQualityUp = 2`（Quality） | 跳过原生 EASU，写入 EASU 输出 `u0`（sRGB） |

- 绑定识别依据是**引擎 TAA 内部渲染目标的实际尺寸**（每帧观测），不是死读配置文件。你在游戏设置里切换 `FSR 1.0` 并点“应用”后，引擎内部尺寸在约 0.6 秒内变化，桥接自动释放旧特性并重建对应模式的 FSR4 特性（实测运行中切换 `fb=0, err=0`）。
- **前置硬规则**：游戏内抗锯齿（Antialiasing）必须保持 **WG TSS（`aaMode="HIGH"`）**！另一档经典 `TAA` 走 `ps_5_0` 像素绘制 `Draw` 而非 `Dispatch`，桥接不会触发。
- **HUD 与画质**：两条模式都在引擎画 2D HUD 之前完成写入，HUD 完全不进入 FSR4 时间性重建，文字稳定清晰。
  - AA 模式：喂 TAA 前原片 `t1`（`pow 1/2.2` 转 sRGB），FSR4 输出做 `pow 2.2` 还原为线性写进 `u0`（与引擎下游线性空间匹配，亮度正常、实测比原版 WG TAA 更清晰）。
  - Upscaling 模式：默认直接用引擎色调映射好的原生 sRGB 颜色（`ColorSource = 0`），MV 为原生渲染尺寸 UV 矢量（`MV.Scale` 设为内部渲染宽高转成像素单位），FSR4 结果 `CopyResource` 进 sRGB 输出纹理，亮度与原生一致。

## OptiScaler 面板（Insert 键）联动
- 所有 FSR4 特性均通过 OptiScaler 自身 `CreateFeature` 创建（`currentFeature` 原生绑定），按 **Insert** 打开面板：
  - **`Models` 下拉框**：OptiScaler 原生模型热切换（Model 0 Native AA / Model 1 Quality / Model 2 Balanced / Model 3 Performance / Model 5 Ultra Performance），选完立即生效，无需 Save INI。
  - **`Upscale Ratio Override` 滑块 + 面板底部 `Save INI` 按钮**：插件每 300ms 由后台线程读取 `OptiScaler.ini` 的 `[UpscaleRatio]` 值，作为**真实场景内部渲染百分比目标**交给渲染目标缩放钩子。因为引擎只在内部重建渲染目标时更换尺寸，保存后**在游戏设置里切换一次 FSR1 并点应用（约 0.6 秒原生重建，无需重启）**即按新比例真实渲染内部场景。
- 面板无法在不触发引擎重建的情况下原地缩小已缓存的场景纹理——插件不会用重采样伪造倍率。

## 自定义倍率模块（`upscale_bridge.ini`）
插件内联钩住了 `ID3D11Device::CreateTexture2D`（vtable 槽 5）和 `ID3D11DeviceContext::RSSetViewports`（vtable 槽 44），能把原生 FSR1 内部尺寸（1920×1080）的场景渲染纹理和视口统一缩成指定比例，而 2560×1440 的 UI/HUD 纹理不动。参数位于游戏 `bin64\upscale_bridge.ini`：

| 键 | 说明 |
|---|---|
| `RenderScaleEnabled` | `0`（默认关闭自定义倍率，原生 FSR1 开关绑定最顺畅）；`1` 开启固定自定义内部渲染比例 |
| `Percent` | 自定义内部渲染占屏幕百分比（如 `50` → 1280×720，`67` → 约 1712×960，自动 8 对齐）。修改后需重启游戏或触发内部重建 |
| `LinkOptiPanel` | `1` 时启用 OptiScaler 面板 `Upscale Ratio Override` 联动 |
| `PerfQualityAA` / `PerfQualityUp` | FSR4 档位：`5`=DLAA，`2`=Quality，`1`=Balanced，`0`=Performance（热生效） |
| `FlagsAA` / `FlagsUp` | NGX Create Flags：`72`（AA：DepthInverted+AutoExposure）、`74`（超分：含 MVLowRes） |
| `ColorSource` | 保留参数位（当前 Upscaling 固定使用原生色调映射色保证亮度正常） |

**建议日常保持 `RenderScaleEnabled = 0`**，直接用游戏内 FSR1 开关在两个原生倍率间切换；需要固定非标准比例（如 50% = 1280×720 渲染）再设 `RenderScaleEnabled=1` 和 `Percent`。

## P104（INT8 Lite FSR4）2560×1440 实测参考
- FSR4 AA（DLAA 1:1）：端口约 **27～28 fps**，抗锯齿观感比原版 WG TAA 更清晰，HUD 稳定。
- FSR4 Upscaling（原生 1.33x 超分，1920×1080→2560×1440）：端口约 **29～31 fps**（原生 FSR1 基准约 35～40 fps）。
- 原因：FSR4 的模型按**输出分辨率（2560×1440）**计算推理开销，降低内部渲染比例省下的场景开销大部分被模型自身成本抵消——这是画质替换方案，不要当作大幅提帧方案预期。

## 编译与安装
1. 本地有 MSVC（VS C++ 工作负载）即可，**无需任何外部 SDK 头文件**（`src/ngx_abi.h` 为精简 ABI 声明，`src/dev_hooks.h` 为自研内联钩子封装）：双击 `tools\Build.cmd` 或运行 `scripts\build.ps1`。
2. 安装（OptiScaler 需以 `dxgi.dll` 形式位于游戏 `bin64` 并带其 `OptiScaler\` 运行库）：
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\install.ps1 -OptiScalerDll "D:\path\to\OptiScaler.dll" -CleanPlugins
   ```
   安装脚本自动备份 `dxgi.dll`、`OptiScaler.ini`、`upscale_bridge.ini` 到 `bin64\_taa_bridge_backup_<时间戳>`，设置 `LoadReShade=false`、`LoadAsiPlugins=true`。
3. 卸载还原：运行 `scripts\uninstall.ps1`（恢复备份并移除 `TaaFsrBridge.asi`）。
