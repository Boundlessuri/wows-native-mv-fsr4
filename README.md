# wows-native-mv-fsr4

《战舰世界》(World of Warships) 原生运动矢量（WG TSS `g_dilatedMotion`）喂给 FSR4 的方案 —— 保留原版 **ReShade + DLSS5-Feeder + OptiScaler** 原生 NGX 链路，所以 **OptiScaler 面板（`Insert` 键）和 ReShade 面板（`Home` 键）都正常可用**。

## 为什么这样做
- 《战舰世界》是纯 DX11 游戏，本身没有 DX12 也没有原生 NGX/DLSS 调用。
- **DLSS5-Feeder** 的作用是在 ReShade 效果链里伪造 DLAA 契约，自己调用 `NVSDK_NGX_D3D12_Init/CreateFeature/EvaluateFeature`；**OptiScaler** 在 `nvngx` 加载钩子上截住这些调用，用 FSR4 替代 DLSS。
- 之前直接调 OptiScaler 导出的 `NVSDK_NGX_D3D11_*` 会绕开 OptiScaler 的 NGX 特性管理，导致 OptiScaler 面板管不到对应特性。本方案把运动矢量直接喂进 DLSS5-Feeder 的 `DLSS5_MV` 纹理，整条 NGX 和面板链完全交给 OptiScaler 自己管。

## 架构
```text
WG TSS: TSS_RESOLVE Dispatch (t3 = g_dilatedMotion, R16G16_FLOAT, UV 单位)
   │  由 AsiMvSource.asi 用函数入口钩子捕获（vtable slot 41 动态解析，不写死偏移）
   ▼  小计算着色器做 UV→像素换算后写入永久稳定的原生 MV 纹理
AsiMvSource.asi (OptiScaler LoadAsiPlugins 加载，不卸载，通过共享内存发布纹理指针)
   │
   ▼  在官方 reshade_render_technique 回调里 copy_resource（每帧重新取句柄+校验尺寸/格式）
DLSS5_Feed.fx (精简 1-pass 指南着色器，~0.007 秒编译，无光流金字塔编译等待) 输出 DLSS5_MV / DLSS5_Depth
   │
   ▼  dlss5-feed.addon64 原样调用 NVSDK_NGX_D3D12_* (DLAA)
OptiScaler (bin64\dxgi.dll) 截住 NGX → 跑 FSR4 → 自己的菜单 (Insert) 可直接控制该特性
```

## 包含内容
- `src/AsiMvSource.cpp` → 编译为 `AsiMvSource.asi`（放到 `bin64\OptiScaler\plugins\`）。
- `src/NativeMvFeeder.cpp` → 编译为 `aaa_native_mv.addon64`（放到游戏 `bin64\`）。
- `src/shader/DLSS5_Feed.fx` → 精简版指南着色器（放到 `bin64\reshade-shaders\Shaders\DLSS5_Feed.fx`，会替换原版同名文件，安装脚本会自动备份）。
- `scripts/`：自动查找 MSVC 的构建脚本、自动识别 Steam 库路径的安装与卸载脚本（安装前自动备份原文件）。

## 依赖（需自行准备，仓库不分发二进制）
1. **OptiScaler**（支持 Pascal FSR4 INT8 Lite 的 11-22 Juij 特殊构建或等价构建），其 `OptiScaler.dll` 作为 `bin64\dxgi.dll`，并带有 `Optiscaler\` 和 `D3D12_Optiscaler\` 文件夹，以及 `nvngx_dlss.dll`。
2. **ReShade 6.9.1**（带 add-on 支持），`ReShade64.dll` 放到游戏 `bin64\`。
3. **DLSS5-Feeder**（`dlss5-feed.addon64`，上游 https://github.com/jlrouzies-fr/DLSS5-Feeder），放到游戏 `bin64\`。
4. 游戏内反锯齿保持 WG TSS：`user_preferences.xml` 中 `postFX` 的 `aaMode="HIGH"`（因为原生膨胀 MV `g_dilatedMotion` 由 WG TSS 管线产出）。

## 编译与安装
1. 编译：`tools\Build.cmd` 或 `powershell -ExecutionPolicy Bypass -File scripts\build.ps1`。
2. 安装（脚本会自动找 Steam 库路径，也可以手动传参）：
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\install.ps1 `
     -OptiScalerDll "D:\path\to\OptiScaler.dll" -ReShadeDll "D:\path\to\ReShade64.dll"
   ```
   `dlss5-feed.addon64` 如果不在 `bin64`，请手动放入游戏 `bin64`（或在运行游戏前先放好）。
3. 从 Steam 正常启动游戏。画面角落出现 FSR4 水印即表示 FSR4 在工作（可在 OptiScaler 面板关闭水印）。
4. 卸载/恢复原文件：`tools\Uninstall.cmd`（从安装时的 `_native_mv_backup_<时间戳>` 目录恢复原文件并移除新增插件）。

## 调节参数 (`bin64\native_feed.ini`)
- `[Feed] ScaleX` / `ScaleY`：把 WG TSS 的 UV 运动矢量换算成像素矢量的倍率，默认 `2560.0` / `1440.0`（对应输出分辨率宽高）。每次 `TSS` 计算都会实时读取，不用重启游戏。
- 如果镜头移动时发现重投影方向反了（拖影/涂抹方向相反），把对应轴的 `ScaleX` 或 `ScaleY` 改为负数（例如 `-2560.0`）测试。
- `ScaleX`/`ScaleY` 按像素量级匹配即可；若自定义输出分辨率不同，改成对应的宽高值。

## 已知限制与说明
- 由于 `g_dilatedMotion` 来自 WG TSS 的 `TSS_RESOLVE`，WG TSS (`aaMode="HIGH"`) 本身保持开启；DLSS5-Feeder 以画面 backbuffer 作为颜色输入做 DLAA，属于时间性抗锯齿叠加而非完全替代引擎 TSS 管线。
- `Dispatch` 使用临时 WARP 设备 vtable 解析 `d3d11.dll` 内部函数地址，若未来 Windows 更新改变了其序言字节，程序会安全拒绝写入并在 `AsiMvSource.log` 中记录，不会强写崩溃。
- 仅针对个人学习与研究用途。在多人游戏环境中使用第三方注入工具前请自行评估账号风险。
