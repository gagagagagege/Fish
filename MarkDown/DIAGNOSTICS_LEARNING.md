# 优化工具层 · 进度与学习记录

> 建立于 2026-11-09。每次学完更新。
> 层本身的实现细节在 `DIAGNOSTICS.md`;这份只记“做到哪、学到哪、明天从哪继续”。

## 今天完成的事

1. **Tracy / RenderDoc 装好**
   - `Tools/tracy/`：Tracy 0.14.1
   - `Tools/renderdoc/`：RenderDoc 1.47 portable
   - `Tools/install_tools.ps1` 可重复执行；二进制被 `.gitignore` 排除
   - `Tools/capture_tracy.ps1`：抓 trace + 导出 CSV
   - `Tools/run_with_renderdoc.ps1`：带 Vulkan layer 启动，可选 `-CaptureFrame` / `-ScreenshotFrame`

2. **层内缺口的补齐**
   - GPU pipeline statistics：`gpu_valid=1`，IA 顶点/图元、VS/FS/CS invocation
   - 真实帧截图：`FS_DIAG_SCREENSHOT_FRAME=<n>`，BMP 写到 `<runId>/artifacts/`
   - 采样上限：默认 60000 帧，`FS_DIAG_SAMPLE_FRAMES` 覆盖
   - 文档同步：`MarkDown/DIAGNOSTICS.md`

3. **验证结果**

| 场景 | 结果 |
|---|---|
| 构建 | 0 错误 0 警告 |
| 自检 | `diagnostics smoke test passed` |
| 普通运行 | 验证层 0 条，`gpu_valid=1`，显存结束为 0 |
| resize / 最小化 / 还原 | 10 条事件，验证层 0 条 |
| RenderDoc | Vulkan `.rdc`，7 次 `vkCmdDrawIndexed`，3 个 debug label |
| Tracy | 16142 帧、209,821 zone，CSV 正常 |
| 截图 | 1600×900 BMP，方向和颜色正确 |

4. **教学进度**

| 课 | 状态 |
|---|---|
| 第 0 课 三条数据路径 | 已讲 |
| 第 1 课 读一轮采集 | 已完成，六问已判 |
| 第 2 课 噪声与 A/B | 已完成，噪声下限已修正 |
| 第 3 课 Tracy | 已完成，8 问已判 |
| 第 4 课 RenderDoc | 已完成，7 问已判 |
| 第 5 课 边界与覆盖 | 未开始 |
| 第 6 课 扩展这一层 | 未开始 |

## 关键环境

```bash
cmake -S . -B build
cmake --build build --config Debug
./build/bin/DEBUG/Playground.exe        # 工作目录必须是仓库根
```

- 构建：Debug，MSVC 19.52，RTX 4060 Laptop
- 工作区有未提交改动；今天没有 commit
- 分支：`stage4-mesh-import`

## 第 1 课的结论（已过）

判分要点：

- `validation.json` 0/0 + 普通运行 → 统计可用；RenderDoc 运行下 0 条不算数
- `totalFrames = warmup + measured` 只在这一轮成立，不是定义
- `warmupFrames = 59` 是帧号从 1 开始，不是少记
- **`cpuBusyRatio` 低不等于 GPU 瓶颈**：这轮 GPU 只占 wall 的 14.5%，不是 GPU 慢
- `end.currentBytes = 0` 只证明被记账的 Buffer/Image 释放了
- `coverage.json` 里 `render.batch_path` 是 `hits: 0, exercised: false`

## 第 2 课的结论（已修正）

三轮完整运行，都是 `measuredFrames = 60000`：

| 指标 | C `034849` | A `034939` | B `035231` | 范围 / 最小值 |
|---|---:|---:|---:|---:|
| wall p50 (ns) | 455,800 | 443,800 | 446,500 | **2.70%** |
| wall p95 | 575,100 | 571,000 | 569,600 | 0.97% |
| wall p99 | 690,200 | 675,000 | 672,100 | **2.69%** |
| gpuTotal p50 | 56,448 | 56,000 | 56,960 | 1.71% |
| record p50 | 168,700 | 163,400 | 164,800 | 3.24% |
| submit p50 | 48,500 | 47,300 | 47,800 | 2.54% |
| present p50 | 125,900 | 125,200 | 125,700 | 0.56% |
| cpuBusyRatio | 0.462164 | 0.463725 | 0.466616 | 0.96% |
| longestNs | 7,212,100 | 8,980,000 | 8,485,700 | 24.5% |
| hitchCount | 0 | 0 | 0 | — |

修正后的噪声下限：

- wall p50 和 p99 都要 **3% 以上**才算真实变化；p99 的 1% 门槛方向错了
- present 这类稳定的量可以放到 ~1%
- `longestNs` 是单样本，范围 24.5%，不作为判据
- `hitchCount` 三轮全 0，估计不出来；要先把阈值降到能触发的水平
- A/B 要交替跑（A B A B），比中位数；不要先跑三次 A 再跑三次 B

之前两次短运行 `034445` / `034459` 只有约 1.6 万帧，不能用于噪声估计。

## 第 2 课的补充：抖动判据

`p99 / p50` 可以看尾部相对典型帧有多长：

| p99 / p50 | 读法 |
|---|---|
| < 1.2 | 平稳 |
| 1.2 – 1.5 | 有可见尾部，但不算严重 |
| 1.5 – 2.0 | 抖动明显，需要定位 |
| > 2.0 | 抖动剧烈，通常有周期性卡顿或调度问题 |

但这个比值**必须和绝对预算一起看**。60 fps 的预算是 16.7 ms；p99 是 0.7 ms 还是 20 ms，
同一个比值含义完全不同。

三轮的实际值：

| 指标 | C | A | B |
|---|---:|---:|---:|
| p95 / p50 | 1.262 | 1.287 | 1.276 |
| **p99 / p50** | **1.514** | **1.521** | **1.505** |
| gpuTotal p99 / p50 | 1.075 | 1.080 | 1.065 |
| present p99 / p50 | 1.856 | 1.863 | 1.842 |
| record p99 / p50 | 1.479 | 1.476 | 1.444 |
| p99 绝对值 | 0.690 ms | 0.675 ms | 0.672 ms |

读法：wall 的尾部比值 1.51，按表属于“抖动明显”；但 p99 只有 0.675 ms，远低于 16.7 ms 的
60 fps 预算，所以这个“明显”在当前目标下没有实际危害。尾部主要来自 present 和 record，
不是 GPU——GPU 的 p99/p50 只有 1.08。

## 怎么从数字读出问题

固定顺序，不要跳：

1. `validation.json`：`error > 0` 就停；RenderDoc 运行的 0 条不算数。
2. `gpuTotal.p50 / wall.p50`：接近 1 → GPU 可能是瓶颈；远小于 1 → 先看 CPU 侧。
3. `waitFence`：大 → CPU 在等 GPU，和上一条互相印证。
4. `record + submit` 占比：大 → CPU 提交侧。
5. `present` 占比：大但 GPU 小 → 呈现路径/驱动/节流，不是 GPU 计算。
6. 五列之和 vs wall：差额是 `OnUpdate`、`EndFrame` 落盘、截图、帧间空闲、上一帧的收尾。
7. p50 / p95 / p99 / max 一起看：p50 是典型，p99 是尾部，max 是单次事件。
8. 用 Tracy 找最宽的 zone；用 RenderDoc 看 draw 数和 pass 结构。
9. 用 `frames.csv` 的计数核对场景：`input_vertices`、`drawn_main`、`drawn_shadow` 是否符合预期。
10. 用 `events.json` 排除 resize / 最小化 / 截图 / 抓帧对样本的污染。
11. 结论要落成“改一个变量”的 A/B，门槛按第 2 课量出的噪声下限。

常见误读：

- `cpuBusyRatio` 低 ≠ GPU 瓶颈；它只说明 CPU 没在 record+submit。
- `present_ns` 大 ≠ GPU 慢；它是 CPU 在 `vkQueuePresentKHR` 里阻塞。
- `gpu_total_ns` 和同一行的 `record_ns` 不是同一帧（GPU 晚 2 帧）。
- `measuredFrames` 到采样上限后，覆盖计数和 Tracy 仍会继续涨。
- `longestNs` 是单样本，重复性很差。

## 可视化（待做）

表的下一步是生成对比报告，计划加 `Tools/report_runs.py`：

- 输入：若干个 run 目录
- 输出：一个自包含 HTML，内嵌 SVG，不依赖第三方库、不联网
- 内容：
  - manifest 身份对照
  - p50 / p95 / p99 的柱状图
  - wall 的阶段堆叠图（wait / acquire / record / submit / present / 残差）
  - A/B 差值图，画上第 2 课量出的噪声带
  - `frames.csv` 的 wall 时间线，下采样后画折线，标出长帧
  - validation / coverage / memory 摘要

## present 提交慢能不能优化（待讲）

先把 `present_ns` 定性：它是 **CPU 在 `vkQueuePresentKHR` 里阻塞的时间**，不是 GPU 渲染，
也不是上屏。当前约 125 µs，在约 2200 fps 下占 wall 的 26%；但 60 fps 的预算里只占 0.75%。

引擎代码能改的是“什么时候调、调几次、队列里压几张图”，不能直接让 `vkQueuePresentKHR`
本身变快。候选变量：

| 变量 | 可能的效果 | 代价 |
|---|---|---|
| present mode（Mailbox / FIFO / Immediate） | FIFO 钉在刷新率，减少空转 present | 帧率被限制，延迟模型变化 |
| 交换链 image 数量 | 多一张图可能减少 present/acquire 阻塞 | 显存 + 输入延迟 |
| 限制帧率 | present 调用频率下降，CPU 占用下降 | 上限帧率 |
| 独占全屏 / 无边框窗口 | 影响 DWM 合成路径 | 平台相关，切换复杂 |
| 独立 present 线程 | 把 present 阻塞移出主线程 | 同步和生命周期复杂 |
| 驱动/控制面板设置 | 可能改变提交行为 | 不可移植，不能作为引擎方案 |

A/B 计划：Mailbox vs FIFO、image 数量 +1、限帧到 60/120，分别看 `present.p50/p99`、
`wall.p50/p99`、`cpuBusyRatio`。RenderDoc 抓帧期间的数据不能用于这个对比。

## 待讲的问题（2026-11-09 提出）

1. p99 和 p50 差多少算抖动剧烈？
2. 信息背后反映的问题怎么读出来？
3. 表能不能做成可视化？
4. 呈现路径的提交慢能优化吗，看起来像是 Vulkan 呈现引擎的事？

## 第 3 课：Tracy（已完成）

已抓好的 trace：

```text
out/tracy_lesson3.tracy
out/tracy_lesson3.csv
```

自己重抓：

```bash
powershell.exe -ExecutionPolicy Bypass -File Tools\capture_tracy.ps1 -Seconds 10
```

打开 UI：

```bash
.\Tools\tracy\tracy-profiler.exe out\tracy_lesson3.tracy
```

zone 层级：

```text
Application::Frame
  ├─ Layer3D::OnUpdate
  └─ Renderer::DrawFrame
       └─ VulkanRendererAPI::DrawFrame
            ├─ Frame::WaitFence
            ├─ Frame::Acquire
            ├─ （record，没有 zone）
            ├─ Frame::Submit
            └─ Frame::Present
```

8 问（已判）：

1. `Application::Frame`、`Renderer::DrawFrame`、`VulkanRendererAPI::DrawFrame` 的 mean 各是多少？为什么不能把它们的 `total_ns` 相加？
2. 五个阶段里哪几个有同名 zone？哪个没有？为什么？
3. `Frame::Present` 的 mean 和 `summary.json` 的 `present.p50` 差多少？mean 和 p50 为什么不同？
4. `Application::Frame` 减 `Renderer::DrawFrame` 的 mean 是多少？这段时间在 `frames.csv` 哪一列里？
5. `PipelineCache::GetOrCreate` 的 `counts` 除以帧数是多少？对应每帧几次查找？
6. `ImportScene` 的 counts 和 total 是多少？为什么只出现一次？
7. `-e` 导出的 self CSV 里，`Renderer::DrawFrame` 的 self 比 inclusive 小多少？差额被谁占了？
8. 为什么 Tracy 上没有两条 pass 的 GPU 区间？现有 GPU 数据以什么形式出现？

self CSV 命令：

```bash
Tools\tracy\tracy-csvexport.exe -e out\tracy_lesson3.tracy > out\tracy_lesson3_self.csv
```

这一课要产出一段话：

```text
这一帧的 CPU 时间主要花在 ____，
Tracy 里对应 zone ____，
frames.csv 里对应列 ____。
```

## 第 4 课：RenderDoc（已完成）

已有的 capture：

```text
out/diagnostics/20261109-015133-3478/artifacts/capture_capture.rdc
out/diagnostics/20261109-015133-3478/captures.json      ← 记录抓的是第几帧
out/capture3.xml                                        ← 同一帧的 XML 导出，可 grep
```

打开：

```bash
.\Tools\renderdoc\qrenderdoc.exe out\diagnostics\20261109-015133-3478\artifacts\capture_capture.rdc
```

重新抓：

```bash
powershell.exe -ExecutionPolicy Bypass -File Tools\run_with_renderdoc.ps1 -CaptureFrame 120
```

分工：

| 工具 | 回答 | 不回答 |
|---|---|---|
| Tracy | 多帧的 CPU 时间、zone、plot | 一帧里提交了什么、资源状态对不对 |
| `frames.csv` / `summary.json` | 固定格式的每帧数字 | 单帧的 API 调用细节 |
| RenderDoc | 一帧的 API 调用、管线状态、资源内容、像素来源 | 耗时（抓帧本身会拖慢程序） |

**抓帧那帧的时间数据不能用**：第 120 帧的 `record_ns`、`submit_ns`、`present_ns`
和第 119 帧差一个量级，第 121 帧的 `wall_ns` 是正常帧的几百倍。RenderDoc 抓帧会同步整个队列。

7 问（已判）：

1. 这份 capture 属于哪次运行、第几帧？从哪两个文件核对？
2. Event Browser 里三条 debug label 各是什么？ShadowPass 和 MainPass 各有多少个 `vkCmdDrawIndexed`？和 `frames.csv` 第 120 行的 `drawn_shadow`、`drawn_main`、`indexed_draws` 对得上吗？
3. 两条 pass 的渲染目标分别是什么：分辨率、颜色附件（有/无、格式）、深度格式？阴影 map 为什么可以没有颜色附件？
4. 两条 pass 用的是 `vkCmdBeginRenderPass` 还是 `vkCmdBeginRendering` / `vkCmdEndRendering`？代码里对应哪一段？
5. 主 pass 和阴影 pass 各绑定了几个描述符集？阴影 pass 为什么不绑 set 1？bindless 的图像表和采样器表在 Pipeline State 的哪个位置？
6. 第 120 帧的 `record_ns` / `submit_ns` / `present_ns` 和 119、121 比差多少？第 121 帧的 `wall_ns` 是多少？这说明 RenderDoc 的数据能用来做什么、不能用来做什么？
7. RenderDoc 抓帧时验证层消息被静音：能不能用 `.rdc` 判断有没有 VUID？要查 VUID 应该怎么跑？

这一课要产出一段话：

```text
这一帧有两条 pass：ShadowPass 渲染到 ____，MainPass 渲染到 ____；
共 __ 个 draw，和 frames.csv 的 ____ 对得上；
RenderDoc 能回答 ____，不能回答 ____。
```

### 结论

- ShadowPass 渲染到 **2048×2048 D32 深度图**，没有颜色附件；它只产出深度，后面由主 pass 采样。
- MainPass 渲染到 **1600×900 颜色附件（交换链 B8G8R8A8_SRGB）+ 自己的 1600×900 深度附件（D24S8）**。阴影图是它的**采样输入**，不是渲染目标。
- 7 个 draw = `drawn_shadow` 3 + `drawn_main` 4 = `indexed_draws`。
- RenderDoc 能回答：一帧内的 API 调用、管线状态、资源内容、pass 结构；
  不能回答：耗时/性能变化、VUID（抓帧时验证层被静音）。
- 抓帧同一帧的时间数据不能用：第 120 帧的 record/submit/present 被拖慢，
  第 121 帧的 `wall_ns` 被同步开销拖到约 158 ms。

## 还没接的点

- `memory.json` 的 `pendingDestroyBytes`、`uboRingHighWaterBytes` 没有调用者，恒为 0；要接就接到延迟销毁队列和 `FrameData::CreateUbo`
- `gpu.occlusion_query`、`shadow.layer_gt_1`、`gpu.pipeline_stats_unavailable` 三个覆盖点没有 `Hit()`
- `tests.jsonl` 的写入接口在，驱动场景的测试运行器还没有
- RenderDoc 的 Vulkan layer 没系统注册；`run_with_renderdoc.ps1` 用进程级环境变量加载，不注册不影响脚本流程
