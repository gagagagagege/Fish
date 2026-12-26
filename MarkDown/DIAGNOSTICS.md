# Diagnostics 采集层

> 2026-11-05 建立。对应 PLAN 里“最小仪表”之后的数据采集部分。
> 2026-11-09 接进真实帧循环:`Playground` 每次运行都会在 `out/diagnostics/<runId>/` 落一份完整采集。

## 位置

`Fish/src/Diagnostics/`,编进 `Fish` 静态库,不需要单独列源文件
(CMakeLists.txt:91 的 `GLOB_RECURSE`;新增文件后必须重跑 `cmake -S . -B build`)。

自检目标:`build/bin/DEBUG/DiagnosticsSmokeTest.exe`,源码 `Tests/DiagnosticsSmokeTest.cpp`,
工作目录必须是仓库根。它只验证采集层能落盘,不是测试运行器。

## 输出

默认根目录 `out/diagnostics/`(已被 `.gitignore` 的 `out/` 排除)。
每次 `Session::Begin` 建一个 `<runId>/`:

```
<runId>/
  manifest.json      运行身份:build / device / run / scene / startup
  frames.csv         每帧原始样本:时间 + CPU 语义计数 + GPU 计数槽
  summary.json       分布统计:p50/p90/p95/p99、长帧、CPU busy 比
  memory.json        begin/end 两份内存快照
  coverage.json      全部覆盖点,含未命中的
  validation.json    验证层消息按 VUID 聚合
  startup.json       管线缓存命中/新建、管线创建耗时
  events.json        状态转换事件
  captures.json      RenderDoc 抓帧记录(帧号 + .rdc 路径)
  tests.jsonl        每个测试结果一行(JSONL)
  cull_meshes.txt    GPU-driven 每 mesh 可见数(异步回读,分布变化时重写;含 source_frame/visible/culled/mismatches)
  shadow_cull_views.txt  阴影 GPU-driven 每 view 可见数(异步回读;含 source_frame/view_count/caster_instances/visible_pairs/culled_pairs/mismatches 和 27 行 view 明细)
  artifacts/         截图、diff 图、.rdc 抓帧
```

`frames.csv` 的时间单位都是 ns;0 表示这项没测(不是测出来是 0)。GPU-driven 之后多了 `cull_visible`/`cull_culled`（GPU 异步回读,滞后 2 帧;`main_instances` 是 GPU 实际可见数,`input_items` 是提交上限）。
阴影 GPU-driven 之后多了 `shadow_views`（本帧阴影 view 数 = 3 级联 + 点光数×6）、`shadow_cull_visible`/`shadow_cull_culled`（每 view 可见数之和 / 剔除的实例-view 对，异步回读滞后 2 帧）；`drawn_shadow` 口径改为阴影间接命令数（`shadow_views × 53`）。
`gpu_shadow_ns` / `gpu_main_compute_ns` / `gpu_main_pass_ns` / `gpu_post_ns` 是帧内 GPU 时间戳的差值，用来补 `gpu_total_ns` 没有分 pass 的空白（只在 `gpu_valid=1` 时有意义）。阴影段内部还有 8 列细分：`gpu_shadow_compute_ns`（帧首到阴影剔除 compute 结束）+ `gpu_shadow_cascade0/1/2_ns`（3 个级联各自耗时）+ `gpu_shadow_point0/1/2/3_ns`（4 盏点光各自 6 面的耗时），都含各自的 transition；没走阴影路径或点光不足 4 盏时对应列记 0。它们之和约等于 `gpu_shadow_ns`。

## 怎么用

```bash
# 1. 构建(新增源码文件后必须重跑 configure)
cmake -S . -B build
cmake --build build --config Debug

# 2. 只验采集层能落盘
./build/bin/DEBUG/DiagnosticsSmokeTest.exe

# 3. 跑真实场景,正常关窗口(不要 taskkill)
./build/bin/DEBUG/Playground.exe
```

工作目录必须是仓库根。跑完看最新一次:

```bash
d=$(ls -dt out/diagnostics/*/ | head -1)
cat "$d/manifest.json"     # 这次跑的身份:commit、GPU、分辨率、present mode、场景规模
cat "$d/summary.json"      # p50/p90/p95/p99、长帧数、CPU busy 比
cat "$d/startup.json"      # 管线命中/新建、shader 加载耗时
cat "$d/validation.json"   # 按 VUID 聚合;正常应该是 0 条
cat "$d/coverage.json"     # 24 个覆盖点,含没跑到的
cat "$d/events.json"       # resize / swapchain 重建 / 最小化 / 退出
head -5 "$d/frames.csv"    # 每帧原始样本
```

**读的先后**:`validation.json` 先看 —— 有 error 时其它数字都不可信。然后 `summary.json`
判断这一轮是 CPU 卡还是 GPU 卡:

- `cpuBusyRatio` 高、`wallInterval` 跟着 `record+submit` 走 → CPU 提交侧
- `waitFence` 占 `wallInterval` 的大头 → CPU 在等 GPU(或等 present)
- `present` 很大、GPU 很短 → 多半被呈现模式/窗口状态限制,不是在算

`frames.csv` 的 GPU 列在 `gpu_valid=1` 时才有意义。可以拿它核对:
`input_vertices` 应该等于两条 pass 实际送进 IA 的 index/vertex 总数,
`input_primitives` 是它的三分之一(三角形列表)。对不上说明 draw 计数或提交路径有问题。

`frames.csv` 用于 A/B:同场景、同构建、同分辨率的两次运行,直接比同一列。
截图是单帧的视觉基准,不是分布样本;截过图的那次运行不要拿来算 p50。

### 环境变量

| 变量 | 作用 |
|---|---|
| `FS_DIAG_CAPTURE_FRAME=<n>` | 第 n 帧(从 1 开始)请求 RenderDoc 抓帧。没注入进程时记一条 `capture.unavailable` 事件 |
| `FS_DIAG_SCREENSHOT_FRAME=<n>` | 第 n 帧截一张 BMP 到 `<runId>/artifacts/screenshot_frameNNN.bmp` |
| `FS_DIAG_SAMPLE_FRAMES=<n>` | 最多保留多少帧原始样本,默认 60000;0 = 不设上限 |
| `FS_CULL_READBACK_FRAME=<n>` | 第 n 帧做一次同步回读(`waitIdle`),逐 mesh 比对 GPU 与 CPU 参考并把该帧 `main_instances` 改成 GPU 可见数;同时逐 view 逐 mesh 校验阴影剔除(命令字段、visibleIds 合法性/唯一性、castsShadow 过滤) |
| `FS_ARENA_POSE="x,y,z,yaw,pitch"` | 覆盖 `LayerArena` 默认相机位姿(诊断视角验收用) |

### 外部工具

`Tools/` 下是可重复安装的脚本,二进制本身被 `.gitignore` 排除:

```bash
powershell.exe -ExecutionPolicy Bypass -File Tools\install_tools.ps1
```

装上的是:

| 工具 | 版本 | 路径 |
|---|---|---|
| Tracy Profiler | 0.14.1(必须和 `Fish/vendor/tracy` 的客户端一致) | `Tools/tracy/` |
| RenderDoc | 1.47,portable zip | `Tools/renderdoc/` |
| Nsight Graphics | 2026.4.0(MSI,`msiexec /a` 解压) | `Tools/nsight-graphics/host/windows-desktop-nomad-x64/ngfx-ui.exe`、`ngfx.exe` |
| Nsight Systems | 2026.6.1(MSI,`msiexec /a` 解压) | `Tools/nsight-systems/host-windows-x64/nsys-ui.exe`、`target-windows-x64/nsys.exe` |

Nsight 用于补引擎自研诊断没有的部分:Nsight Graphics 的 GPU Trace 看分 pass 的 GPU 耗时
(按 debug label 区分 `ShadowPass0/1/2`、`PointShadow_Lx_Fy`、`MainPass`),Nsight Systems 的
`--trace=vulkan` 时间线看 CPU 录制落在哪些 Vulkan 调用上。

两者是 MSI 管理安装解压的,没有写注册表:Nsight 的 Vulkan 注入 layer 要注册成 implicit layer
(管理员运行安装目录 host 下的 `LAYER_NGFX_INSTALL.bat` / Nsight Systems 的 Vulkan 扩展注册)
才能注入 `Playground.exe`。当前未注册,分 pass GPU 耗时暂用引擎内 `gpu_*_ns` 时间戳。

### Tracy

```bash
# 图形界面:先开 profiler,再自己启动 Playground
.\Tools\tracy\tracy-profiler.exe

# 或者自动抓一段并导出 CSV
powershell.exe -ExecutionPolicy Bypass -File Tools\capture_tracy.ps1 -Seconds 5
```

顺序不能反:客户端用 `TRACY_ON_DEMAND`,服务器没连时一条都不记录。
`capture_tracy.ps1` 产出 `out/tracy.tracy` 和 `out/tracy.csv`,后者每个 zone 一行
(total/mean/min/max/count)。

现在能看到的:每帧一个 `FrameMark`、`Frame/*` 和 `Draw/*` plot、`session.begin` 等消息,
以及命名 zone:`Application::Frame`、`Renderer::DrawFrame`、`VulkanRendererAPI::DrawFrame`、
`Frame::WaitFence/Acquire/Submit/Present`、`Layer3D::OnUpdate`、`PipelineCache::GetOrCreate`、
`ImportScene`。

### RenderDoc

portable zip 不会注册 Vulkan layer,所以直接双击 `Playground.exe` 时 in-app API 是 no-op。
用仓库里的启动脚本:

```bash
# 正常跑,层已加载
powershell.exe -ExecutionPolicy Bypass -File Tools\run_with_renderdoc.ps1

# 第 100 帧抓 .rdc,第 200 帧截图
powershell.exe -ExecutionPolicy Bypass -File Tools\run_with_renderdoc.ps1 -CaptureFrame 100 -ScreenshotFrame 200
```

脚本做的事:设 `ENABLE_VULKAN_RENDERDOC_CAPTURE=1`、`VK_INSTANCE_LAYERS=VK_LAYER_RENDERDOC_Capture`,
并把 `VK_LAYER_PATH` 同时指向 `Tools/renderdoc` 和 Vulkan SDK 的 `Bin`。
**第二段不能少** —— 一旦设了 `VK_LAYER_PATH`,loader 就只在这两个目录里找验证层;
漏掉 SDK 目录时 `VK_LAYER_KHRONOS_validation` 会消失,程序在 `checkValidationLayerSupport` 里直接抛异常。

`.rdc` 落在 `<runId>/artifacts/`,路径同时写进 `captures.json`。用 `qrenderdoc.exe` 打开看。
抓帧里的 pass 有 `Frame` / `ShadowPass` / `MainPass` 标签。已实测:Vulkan 抓帧、
7 次 `vkCmdDrawIndexed`(3 阴影 + 4 主 pass)、3 个 debug label、1600×900 缩略图。

**RenderDoc 抓帧时验证层的 debug 输出会被它静音。** 要检查 VUID,用不带层的普通运行。

## 文件与职责

| 文件 | 内容 |
|---|---|
| `DiagnosticsTypes.h` | manifest、帧样本、计数器、GPU 计数、测试结果的数据结构 |
| `Session.{h,cpp}` | 一次运行的开始/结束、落盘、CSV/JSON/JSONL 写入 |
| `FrameStats.{h,cpp}` | 原始样本 → 分布摘要;nearest-rank 百分位 |
| `ScopedTimer.h` | `steady_clock` 区间计时,累加到 `uint64_t&` |
| `MemoryTracker.{h,cpp}` | 进程级显存账本:当前/峰值/按 kind/按 memory type |
| `Coverage.{h,cpp}`, `CoveragePoints.*` | 场景级覆盖点;未命中也会输出 |
| `ValidationLog.{h,cpp}` | 按 VUID 聚合验证层消息 |
| `LifecycleLog.{h,cpp}` | resize / swapchain 重建 / 退出等事件 |
| `Profiler.{h,cpp}` | Tracy 包装:CPU zone 宏、plot、message、frame mark;Tracy 没编进来时 no-op |
| `Capture.{h,cpp}` | RenderDoc in-app API:初始化、抓帧开始/结束、.rdc 路径;未注入时 no-op |
| `ImageDiff.{h,cpp}` | 参考图 hash、diff 像素数、最大/平均通道差;BMP 写出 |
| `JsonWriter.{h,cpp}` | 无第三方依赖的 JSON writer;支持紧凑模式给 JSONL |
| `BuildInfo.{h,cpp}` + `cmake/FishBuildInfo.h.in` | git commit / dirty / 编译器 / configure 时间 |

## 已经接上的点

- **会话生命周期**:`Application` 构造时在 `Renderer::Init` 之后调
  `Renderer::BeginDiagnosticsSession("Layer3D")`;析构时在 `Renderer::Shutdown` 之后调
  `Session::End()`。前者能填设备和交换链信息,后者拿到的显存快照才是"资源已释放"。
- **帧采样**:`VulkanRendererAPI::DrawFrame` 里 `BeginFrame` 在 acquire 成功之后,
  `EndFrame` 在 present 之后。`wallIntervalNs` 是两次进 `DrawFrame` 的间隔,
  `waitFence/acquire/record/submit/present` 是各自区间的实测值。
- **CPU 计数**:每帧 input items、两条 pass 的 draw 数、indexed/non-indexed、
  pipeline bind/switch、描述符绑定、push constant、barrier。`drawnShadow`/`drawnMain`
  的语义是 **draw call 数**,不是物体数。
- **GPU 时间**:`FrameData` 每帧槽两个 timestamp 查询,帧首 TopOfPipe、帧尾 BottomOfPipe。
  等过该槽 fence 后读上一轮结果,`gpuTotalNs = (t1-t0) * timestampPeriod`。
  GPU 比 CPU 晚一两帧,这是查询回读的固有延迟。
- **GPU 计数**:pipeline statistics 查询,一个 query 带回五个计数:
  IA 顶点/图元、VS/FS/CS invocation。**两条 pass 合计**,不是单独某一条 pass。
  设备不支持 `pipelineStatisticsQuery` 时池不建,`gpu_valid` 保持 0。
- **截图**:`FS_DIAG_SCREENSHOT_FRAME` 指定的帧在 present 前多录一次
  `copyImageToBuffer`(交换链 image 带 `eTransferSrc`),present 后 `waitIdle` 读回、
  BGRA→RGBA 转一次,写 BMP。这一次帧循环会被 `waitIdle` 拖长,不要拿它当性能样本。
- **manifest**:设备名/厂商/驱动/API 版本/timestamp 信息、分辨率、present mode、
  交换链格式、颜色空间、场景 mesh/顶点/索引/三角形/实例/相机数、主相机 VP
  (world→clip,列主序,和 shader 里的 viewProj 同一份)。
- **启动统计**:`PipelineCache::GetOrCreate` 记命中/新建/创建耗时;
  `VulkanShader` 构造记 shader 加载耗时。`pipelineCacheHits` 是**每次查找命中**,
  包含每帧对这些管线的重复查询,不是"省下的编译次数"。
- `Buffer` 构造/析构、移动语义:`Diagnostics::MemoryTracker` 记账。
  记录 `vk::MemoryRequirements::size`,不是 heap 实际提交量。
- `Image` 构造/析构、移动语义:同上。
- `VulkanValidationLayers.cpp` 的 `debugCallback`:消息交给 `ValidationLog`,stderr 照旧打印。
- `VulkanDescriptorAllocator.cpp`:描述符 set 分配数写进 `MemoryTracker`。
- **覆盖点**:24 个初始覆盖点已在真实路径上 `Hit()`:导入格式、缺 UV、去重、buffer 扩容/
  延迟销毁、mip 生成、布局转换、两条渲染路径、swapchain 重建/延后、present 状态、
  最小化/还原、pass 相机回退、透视相机输入。没实现的路径(蒙皮、遮挡查询、多层阴影,
  以及"pipeline statistics 不可用"那个分支)保持 0,这是事实,不是漏接。
- Tracy:每帧 plot + `FrameMark` + 命名 zone;消息来自 session/validation/lifecycle。
- RenderDoc:in-app API 初始化、抓帧请求、`.rdc` 路径记录;`ShadowPass`/`MainPass` 标签。
  `FS_DIAG_CAPTURE_FRAME` 可以指定帧号触发。

## 还没接上的点

- **遮挡查询**:`gpu.occlusion_query` 覆盖点保持 0。渲染路径本身没有遮挡剔除,
  诊断层不为它假造调用。
- **测试运行器**:`tests.jsonl` 由外部调度器写,仓库里还没有这个调度器。
  采集层只负责按行追加 `TestResult`。
- **Vulkan layer 未系统注册**:`Tools/run_with_renderdoc.ps1` 用进程级环境变量加载,
  不写注册表。想让 `qrenderdoc` 的 "Launch Application" 也能直接抓,
  需要用管理员权限跑一次
  `Tools\renderdoc\renderdoccmd.exe vulkanlayer --register --system`。
  不注册不影响本仓库的脚本流程。

## 接线位置

| 调用 | 在哪 |
|---|---|
| `BeginDiagnosticsSession` | `Application()` 里 `Renderer::Init` 之后 |
| `Session::BeginFrame` | `VulkanRendererAPI::DrawFrame`,acquire 成功之后 |
| `Session::EndFrame` | 同上,present 之后 |
| `Session::End` | `Application::~Application`,`Renderer::Shutdown` 之后 |

帧号从 1 开始(`m_FrameNumber` 等过 fence 后自增),所以配置 60 帧预热时
`warmupFrames` 统计出来是 59。这是 1-based 计数,不是丢了一帧。

新增别的后端或别的场景时,照上表四个点接即可;`Session` 的 API 在 `Session.h`,
数据结构和输出格式在 `Session.cpp`。

`FS_PROFILE_SCOPE("名字")` 是 Tracy 的 CPU zone 宏,名字必须是字符串字面量;
Tracy 没编进来时展开成 no-op。`FS_PROFILE_FRAME()` 由 `Session::EndFrame` 自动发,
手工用 `FS_PROFILE_SCOPE` 时不要再自己发 frame mark。

构建开关:

- `-DFS_ENABLE_TRACY=OFF` 关闭 Tracy 客户端;`ProfilerCompiledIn()` 返回 false,
  所有 profile 调用退化成 no-op。
- Tracy 服务器是独立程序,不在这个仓库里。客户端用 `TRACY_ON_DEMAND`,
  没有服务器连接时不采集。

`Session` 不重置 `ValidationLog` / `LifecycleLog` / `CoverageRegistry`。
一个进程里跑多个用例时,用例之间由测试运行器显式调用它们的 `Reset()` /
`ResetAllHits()`,否则数据会跨用例累加。

## 统计口径

- 百分位:nearest-rank,`ceil(p/100 × N)`,1-based,结果写进 summary。
- 只统计非预热且 `wallIntervalNs > 0` 的帧。
- `cpuBusyRatio` = Σ(record + submit) / Σ(wall);present 和 fence/acquire 不在 busy 里。
- 长帧阈值:manifest/config 给 0 时取 `2 × wall p50`,summary 记录实际用的值。
- GPU 时间分布只统计 `gpuTotalNs > 0` 的帧;GPU 计数用 `GpuStats.valid` 区分。
  这两项都来自帧槽查询,读的是这个槽上一轮的数据,比 CPU 帧号晚 1–2 帧。
- GPU 计数包含阴影 pass 和主 pass;想知道单条 pass 的量,看 CPU 侧的
  `drawn_shadow` / `drawn_main` 和 draw 数,GPU 侧只给合计。
- `sampleFrames` 到上限后停止记录并写一条 `diagnostics.sample_cap` 事件;
  渲染继续,summary 只覆盖已经记下的帧。
- 最小化期间 `SwapChain::recreate` 会在 `glfwWaitEvents` 里阻塞,恢复后第一帧的
  `wallInterval` 会把这段等待算进去,通常表现为一条长帧。这是真实停顿时长,不是统计误差。
