# wows-native-mv-fsr4 — Dual-Mode FSR4 TAA/Upscaling Bridge

在纯 DX11 的《战舰世界》里，用 OptiScaler 作为 `dxgi.dll` 加载本 `.asi` 插件，通过 OptiScaler 导出的原生 NGX D3D12 接口（`NVSDK_NGX_D3D12_*`）驱动 FSR4，并把结果写回游戏原生管线中 HUD 之前的颜色输出。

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

## 编译与安装
1. 本地有 MSVC（VS C++ 工作负载）即可，**无需任何外部 SDK 头文件**（`src/ngx_abi.h` 为精简 ABI 声明，`src/dev_hooks.h` 为自研内联钩子封装）：双击 `tools\Build.cmd` 或运行 `scripts\build.ps1`。
2. 安装（OptiScaler 需以 `dxgi.dll` 形式位于游戏 `bin64` 并带其 `OptiScaler\` 运行库）：
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\install.ps1 -OptiScalerDll "D:\path\to\OptiScaler.dll" -CleanPlugins
   ```
   安装脚本自动备份 `dxgi.dll`、`OptiScaler.ini`、`upscale_bridge.ini` 到 `bin64\_taa_bridge_backup_<时间戳>`，设置 `LoadReShade=false`、`LoadAsiPlugins=true`。
3. 卸载还原：运行 `scripts\uninstall.ps1`（恢复备份并移除 `TaaFsrBridge.asi`）。
