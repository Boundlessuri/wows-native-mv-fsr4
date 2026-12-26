# wows-native-mv-fsr4 (TAA-Slot Bridge)

在《战舰世界》（纯 DX11）中，**不走 ReShade、不走 DLSS5-Feeder**，直接接管游戏原生时间性抗锯齿管线（WG TSS）的解析 Pass `TSS_RESOLVE`，把场景颜色、原生运动矢量和深度喂给 **OptiScaler 原生 NGX D3D12 特性（FSR4 / FSR3.X）**，再把结果写回引擎 TAA 的颜色输出纹理。

## 实测效果与指标（NVIDIA P104-100, 2560x1440）
- 连续 **9000+ 桥接批次零错误**运行，FSR4 持续实时执行（约 27 fps）。
- **3D 画面明显比原生 WG TAA 更锐更清晰**（实测反馈）；**HUD 文字完全稳定清晰、零抖动**（因为 HUD 是在 TAA 之后由引擎画上去的，从未进入 FSR 时间性重投影）。
- 支持 OptiScaler 原生面板（**Insert 键**）：特性由 OptiScaler 自己创建并绑定到 `currentFeature`。
- 无 DLSS5-Feeder 黑盒开销，无 backbuffer 中间态争抢。

## 工作原理
```text
游戏 TAA 管线 (aaMode="HIGH"): TSS_RESOLVE (CS Dispatch)
  t1 = 当前帧线性颜色 (R16G16B16A16_FLOAT, 未做历史混合, 无 HUD)
  t2 = 膨胀深度 (R32_FLOAT)
  t3 = 原生膨胀运动矢量 (R16G16_FLOAT, UV 单位 prev_uv = uv + mv)
  u0 = g_outColor (引擎下游 tonemap/UI 读取的颜色纹理)
         │
         ▼  (原版 Dispatch 先正常执行，保留 TAA 内部历史和所有附属缓冲不缺失)
TaaFsrBridge.asi (vtable 定位函数入口内联钩子，加载于 OptiScaler LoadAsiPlugins)
  ├─ 1. 在 deferred/immediate ctx 上运行小 CS 把 t1 转 sRGB 写入共享传输纹理 (跨 API 共享槽位 x4)，CopyResource 拷贝 t3/t2
  ├─ 2. 跨设备 GPU 时间线栅栏同步 (ID3D11Fence ↔ ID3D12Fence，CPU 零阻塞、零 Map 等待):
  │      D3D11 Signal → D3D12 Queue Wait → Copy 到纯 D3D12 原生 FSR 纹理 → fnNgxEval (OptiScaler 原生 FSR4) → Copy 回传输纹理 → D3D12 Signal
  └─ 3. D3D11 immediate 队列 GPU 端 Wait D3D12 完成后，小 CS 做可逆 sRGB 转线性 (pow 2.2) 写入 u0
         │
         ▼
引擎后续 tonemap / backbuffer / 原生 2D HUD 合成 → Present
```

## 为什么必须保持游戏内抗锯齿为 WG TSS (`aaMode="HIGH"`)
本桥接挂钩的是 WG TSS 的 `cs_5_0` `Dispatch` 解析 Pass（特征：`u0` `g_outColor`、`u1` `g_outHistoryCtx`、`t3` 为全分辨率 `R16G16_FLOAT` MV、`cb0` 16 字节、`cb1` 688 字节）。
游戏设置里**另一档经典 `TAA` 使用像素着色器（`ps_5_0`）通过 `Draw` 渲染**，不走 `Dispatch`，一旦切到那一档（或 FXAA）桥接就不会触发（画面退回原版）。
**因此游戏内抗锯齿请固定选 WG TSS（`user_preferences.xml` 中 `aaMode="HIGH"`），不要选经典 TAA 或 FXAA。**

## 前置依赖（仓库不分发任何第三方二进制）
1. **OptiScaler**（支持 P104 INT8 Lite FSR4 的构建，如 11-22 Juij 特殊构建或等价版本），以 `dxgi.dll` 形式放在游戏 `bin64`，并带有它自己的 `OptiScaler\` 资源目录和 `nvngx_dlss.dll` 等文件。
2. **MSVC**（Visual Studio C++ 工作负载，仅本地编译 `.asi` 需要）。
3. 不需要 ReShade、不需要 DLSS5-Feeder、不需要 `nvngx` 桥接 DLL。

## 编译与安装
1. 编译（不需要任何外部 SDK 头文件，仓库自带精简 ABI 声明 `src/ngx_abi.h`）：
   - 双击 `tools\Build.cmd`，或运行 `powershell -ExecutionPolicy Bypass -File scripts\build.ps1`。
2. 安装：
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\install.ps1 -OptiScalerDll "D:\path\to\OptiScaler.dll" -CleanPlugins
   ```
   - `-CleanPlugins` 会清理 `OptiScaler\plugins` 里的其它 `.asi`（避免别的插件同时钩 `Dispatch`）。
   - 脚本自动备份原有 `dxgi.dll` / `OptiScaler.ini` 到 `bin64\_taa_bridge_backup_<时间戳>`，自动设置 `LoadReShade=false`、`LoadAsiPlugins=true`。
3. 确认游戏内抗锯齿为 WG TSS，从 Steam 正常启动游戏，按 **Insert** 打开 OptiScaler 面板（可调锐度、关 FSR4 水印）。
4. 卸载并还原备份：运行 `tools\Uninstall.cmd` 或 `scripts\uninstall.ps1`。

## 已知限制
- **帧率不会比原生 TAA 更高**：原版 WG TAA 解析仍会执行（保证历史/上下文缓冲有效），FSR4 以 1:1 DLAA 在其后替换输出。P104 上 2560×1440 实测约 25–27 fps（开销主要是原版 TAA + FSR4 DLAA 叠加，价值在于画质而非帧率）。
- **游戏窗口失去焦点/切后台**时，WoWs 自身会暂停或放慢 TAA 渲染，桥接随之暂停；当画面停在原生 TAA 输出时不会黑屏。切回前台 TAA 恢复后桥接自动继续。面板若在游戏切后台时打开，因帧计数暂停可能短暂显示 `Upscaler is not active`。
- 若某帧环分配器暂时繁忙，该帧安全跳过桥接（保留当帧原生 TAA 结果），下一帧自动继续。
