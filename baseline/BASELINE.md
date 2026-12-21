# 10k 实例场景 baseline

> 测量场景:`LayerField`,一半 cube、一半球体,6 面遮挡墙 + 200×200 地面。
> 球体各带一张法线贴图,500 张里每 10 个球共用一张。
> 这个文件记"优化前"的数字;GPU-driven 和 HZB 做完后各加一节对比。
> 测量日期:2026-12-09

---

# 当前 baseline（2026-12-15，LayerArena + 点光源 + 画面优化）

> 这一天起作为 GPU-driven / HZB 的对照基线,之后不再改画面。
> 运行 id:`out/diagnostics/20261215-050356-3f20`(25 秒,`WM_CLOSE` 正常退出,exit=0)。

## 场景参数

| 项 | 值 |
|---|---|
| 提交实例数 | 10,016(10,000 棋子 + 地面 + 9 面墙:4 外围 + 3 隔断 + 2 中央十字墙 + 2 顶 + 4 发光球) |
| mesh / 贴图 | 53 / 2 张(棋盘 + 白) |
| 几何合计 | 52,398 顶点 / 176,814 索引 / 58,938 三角形 |
| 方向光 | 颜色 0.35,环境光默认 0.10 |
| 级联阴影 | 0.1 / 30 / 110 / 320 m,分辨率 2048 / 4096 / 2048,PCF 近 4-tap / 中 4-tap / 远 1-tap |
| 点光源 | 4 盏,淡黄色 (900, 840, 675),半径 70 m,512² cube 阴影(全部投影) |
| 后处理 | 离屏 16F + 曝光(EV 0)+ ACES + 2 级 Bloom(阈值 1.0 / 强度 0.2)+ FXAA |
| 画面开关 | 窗口 1600×900,Mailbox,present 无节流,相机固定 (40, 26, 44) |
| 阴影投射剔除 | 方向光 3 级 + 点光每盏球-AABB,6 面复用逐物体 UBO offset |

## 环境

| 项 | 值 |
|---|---|
| 设备 | NVIDIA GeForce RTX 4060 Laptop GPU |
| 驱动 | 610.352.0 / NVIDIA,Vulkan 1.4.341 |
| 构建 | Release,验证层关闭 |
| 样本 | 总 4,371 帧,计入 4,312 帧,0 hitch |
| 验证层消息 | 0 |

## 结果(p50)

| 指标 | 数值 |
|---|---|
| 帧时 `wallInterval` | **5.333 ms**(约 187 FPS) |
| CPU 录制 `record` | **3.855 ms** |
| CPU 等待 fence `waitFence` | 0.131 ms |
| CPU 提交 `submit` | 0.040 ms |
| present | 0.200 ms |
| GPU `gpuTotal` | **5.291 ms** |
| CPU 忙碌占比 | 73.5% |
| 提交实例 `inputItems` | 10,016 |
| 主 pass `drawnMain` | 10,016 |
| 阴影 pass `drawnShadow` | 23,002 |
| `indexedDraws` | 33,018 |
| `descriptorSetBinds` | 33,024 |
| `pipelineBinds` / `pipelineSwitches` | 6 / 1 |
| `pushConstantCalls` | 31 |
| `barriers` | 25 |
| 顶点输入(每帧) | 114,957,330 |
| 三角形输入(每帧) | 38,319,110 |
| VS / FS 调用(每帧) | 40,384,479 / 5,811,504 |
| 显存峰值 | 206,259,200 B(约 196.7 MB),结束时 current=0,pending=0 |

## 结论

- 现在 **GPU 也更忙了**:`gpuTotal` 5.29 ms 与帧时 5.33 ms 基本贴住;CPU 录制 3.85 ms 仍是大头之一。两类工作叠加在同一个帧周期里。
- draw 数从旧 LayerField 的 17,092 涨到 **33,018**(主 pass 10,016 + 方向光级联 + 4 盏点光 × 6 面 cube);描述符绑定 33,024 次,`pushConstantCalls` 31 次(3 级联 + 24 个 cube 面 + 4 个后处理/主 pass 之外)。
- 逐物体 UBO 环:点光 cube 每个实例每盏只推一次、6 面复用;方向光级联和主 pass 仍是逐实例推 + 动态绑定。
- 阴影 pass 已经超过主 pass 的 draw 数(23,002 vs 10,016);这是 GPU-driven 要优先处理的列表(reduce draw call + 用实例/间接 draw)。
- GPU `inputVertices` 1.15 亿/帧,主要来自阴影 pass 重复画 10k 棋子;后续 GPU-driven 应同时关注阴影列表的重复提交。
- 与 2026-12-09 的 LayerField 数字**不可直接对比**(场景、光源、后处理、阴影策略都变了)。

## 已知边界

- 画面验收只做真人开窗目视,"发光球、顶、点光阴影、Bloom" 没有逐像素比对。
- 点光阴影像素级 bias/法线偏移调过一轮,极近接触处仍可能有轻微悬空。
- `out/diagnostics` 目录里同时有旧场景的运行;对比时以 `runId` 为准。

---

# 历史 baseline：LayerField（2026-12-09）

## 场景参数

| 项 | 值 |
|---|---|
| 提交实例数 | 9,900(4,947 cube + 4,946 球 + 6 墙 + 1 地面) |
| 网格 | 100 × 100,间距 2,抖动 ±0.5;与墙相交的 107 个跳过 |
| cube / 球 | `(ix + iz)` 奇偶交替 |
| 缩放 | 0.3 – 0.8,随机 yaw |
| 球体网格 | `sphere.obj`,32 × 16 分段,561 顶点,带 UV 和法线 |
| 法线贴图 | 500 张 128×128 RGBA8_UNORM,每 10 个球一张;实际球数 4,946,用到 0–494 号 |
| 遮挡墙 | 6 面,最大 60 × 12 × 1 |
| 地面 | 200 × 200,棋盘格 + 法线贴图 |
| 机位 | `LayerField.cpp` 的 `k_ActiveView = 0`(占位机位,待定);相机可控,测量时不输入 |
| 窗口 | 1600 × 900 |
| 阴影 | 全部实例投影,不限制;级联默认 0.1 / 8 / 24 / 60 |

## 环境

| 项 | 值 |
|---|---|
| 设备 | NVIDIA GeForce RTX 4060 Laptop GPU |
| 驱动 | 610.352.0 / NVIDIA,Vulkan 1.4.341 |
| 构建 | Release,验证层关闭 |
| commit | `68cd22e`(工作区有未提交改动) |
| 运行 | 25 秒,7,920 帧计入统计,0 hitch |
| 启动 | 500 张贴图加载约 1–2 秒(每张一次 `waitIdle` 上传) |

## 结果(p50)

| 指标 | 数值 |
|---|---|
| 帧时 `wallInterval` | **2.99 ms**(约 334 FPS) |
| CPU 录制 `record` | **2.44 ms** |
| CPU 提交 `submit` | 0.029 ms |
| present | 0.13 ms |
| GPU `gpuTotal` | **1.26 ms** |
| CPU 忙碌占比 | 80.2% |
| `drawnMain` | 9,900 |
| `drawnShadow` | 7,192 |
| `indexedDraws` | 17,092 |
| `descriptorSetBinds` | 17,096 |
| 验证层消息 | 0 |

## 结论

- 仍然是 **CPU 绑定**:录制 2.44 ms,GPU 1.26 ms。17,092 次 draw + 17,096 次描述符绑定由 CPU 逐项发出。
- 换球后 GPU 从 0.72 ms 涨到 1.26 ms(球体 960 三角形,cube 12 个);CPU 录制基本不变。
- 阴影投手从 6,732 涨到 7,192,因为球体的 AABB 比同缩放 cube 大。
- 这就是 GPU-driven 要替换的部分:逐实例 UBO 写入、描述符绑定、`drawIndexed`。
- Debug 构建 `record` 约 58 ms/帧,验证层拖慢约 24 倍;**不要用 Debug 数字做 A/B**。

## 为接 500 张贴图改的引擎设置

- `k_MaxBindlessSamplers` 从 256 提到 4096(`VulkanDescriptorAllocator.h`)。503 张纹理要 503 个采样器槽位,原上限会抛"采样器表满了"。
- 贴图仍是一张一个 sampler;要省描述符可以让同参数纹理共享 sampler,但那是接口改动,这轮没做。

## 已知边界

- 500 个球是 4,946 个,墙相交跳过了 54 个球,所以只用到 495 张法线贴图(0–494)。要严格用满 500 张需要先分配贴图再跳过,或按实际球数重排。
- 法线贴图在正常光照下比较细微;放大到近处能看到纹理。用临时调试输出验证过采样通路是通的。
- 相机初始位姿是占位值,待定。
- 诊断会话名仍是 `Application.cpp` 里写死的 `"Layer3D"`。
- 每个实例每帧都从 `m_Instances` 重新 `Submit`,没有裁剪、没有实例复用。
- 球体的 UV 接缝和两极处,像素导数的 cotangent frame 会退化;目前没有特殊处理,靠 `1e-8` 的退化分支兜底。

## 资产生成

```bash
python tools/gen_sphere.py       # Playground/assets/models/sphere.obj
python tools/gen_normal_maps.py  # Playground/assets/textures/normal_maps/000..499.png
```

## 复现

```bash
cmake -S . -B build
cmake --build build --config Release
./build/bin/RELEASE/Playground.exe
# 25 秒后:
powershell.exe -ExecutionPolicy Bypass -File tools/close_window.ps1
# 数字在 out/diagnostics/<runId>/frames.csv 和 summary.json
```

---

# GPU-driven 后（2026-12-17，LayerArena，同场景同硬件）

> 同 12-15 的场景/相机/分辨率/Release 构建/驱动。
> Block 3 取 3 次 25 秒 Release 运行的**中位数**：
> `out/diagnostics/20261217-055636-789b`、`20261217-055712-c55b`、`20261217-081228-d557`。
> 三次的 `gpuTotal` p50 在 4.21–4.55 ms、`record` 在 2.16–2.53 ms 之间波动。
> Block 2 为单次 25 秒 Release 运行:`20261217-032859-08e2`。

## 结果对比（p50）

| 指标 | 12-15 baseline（CPU 逐实例） | Block 2（按 mesh 实例化） | Block 3（GPU 剔除） |
|---|---|---|---|
| 帧时 `wallInterval` | 5.333 ms | 5.123 ms | **4.262 ms** |
| CPU 录制 `record` | 3.855 ms | 2.271 ms | **2.360 ms** |
| CPU 等待 `waitFence` | 0.131 ms | — | **1.155 ms** |
| CPU 提交 `submit` | 0.040 ms | — | — |
| present | 0.200 ms | — | — |
| GPU `gpuTotal` | 5.291 ms | 5.108 ms | **4.223 ms** |
| CPU 忙碌占比 | 73.5% | 44.7% | 57.3% |
| `mainDraws` | —（逐实例） | 53 | 53 |
| 主 pass `drawnMain` | 10,016 | 53 | **53** |
| 主 pass 实例数 | 10,016 | 10,016 | 提交上限 10,016；默认相机实测可见 **3,516**，剔除 **6,500** |
| 阴影 pass `drawnShadow` | 23,002 | 23,002 | 23,002 |
| `indexedDraws` | 33,018 | 23,055 | 23,055 |
| `descriptorSetBinds` | 33,024 | 23,009 | 23,010 |
| `pipelineBinds` / `pipelineSwitches` | 6 / 1 | 6 / 1 | 8 / 1 |
| `pushConstantCalls` | 31 | 31 | 31 |
| `barriers` | 25 | 25 | 29 |
| GPU 计算调用 `cs_invocations` | 0 | 0 | 10,112（cull 10,048 + finalize 64） |
| 顶点输入（每帧） | 114,957,330 | 114,957,330 | 92,260,938 |
| 三角形输入（每帧） | 38,319,110 | 38,319,110 | 30,753,646 |
| VS / FS 调用（每帧） | 40,384,479 / 5,811,504 | 40,424,066 / 5,053,052 | 32,423,899 / 5,053,052 |
| hitch | 0 | 1 | 0 |
| 验证层消息 | 0 | 0 | 0 |

## 剔除正确性（Debug 回读 + 截图）

- 默认相机截图与 Block 2 的 `screenshot_frame90.bmp` **逐字节一致**。
- `FS_CULL_READBACK_FRAME` 回读 `commands/meshCounts/visibleIds`，与 CPU 用同一组 6 平面的 AABB 参考逐 mesh 比对，全部 `mismatches=0, invalidIds=0, duplicates=0`：
  - 默认 `(40,26,44, yaw0, pitch-28)`：3,516 / 10,016 可见；
  - `(-220,30,-220, yaw135, pitch-15)`：9,952 可见；
  - `(40,26,44, yaw180, pitch15)`：1,129 可见；
  - `(40,4,44, yaw0, pitch-10)`：3,541 可见；
  - 仰望 `(0,100,0, yaw0, pitch80)`：0 可见，验证层仍为 0。

## 边界验证（Debug,验证层开）

运行 `out/diagnostics/20261217-081148-8e7d`：
- 窗口 1600×900 → 1280×720 → 1600×900（GLFW 事件 1264×681 / 1584×861）各触发 swapchain 重建，验证层 0；
- 最小化 → 还原，`window.minimized` / `window.restored` 命中，验证层 0；
- `WM_CLOSE` 正常退出，exit=0，诊断 `currentBytes=0 / pendingDestroyBytes=0`，验证层 0。

## 说明

- 2026-12-19 起 `frames.csv` 的 `cull_visible` / `cull_culled` 和 `main_instances` 都是 GPU 异步回读值（滞后 2 帧，前两帧记 0 = 没测）；`input_items` 是提交上限 10,016。每 mesh 可见数写在 `<runId>/cull_meshes.txt`。`FS_CULL_READBACK_FRAME` 单帧同步校验保留。
- 阴影 pass 仍是 CPU 剔除 + 逐实例 set 0 UBO（23,002 次 draw），是剩余 GPU/CPU 开销的大头。

# 异步回读接入后复测（2026-12-19，Release，同场景同硬件）

> 每帧异步回读剔除结果（相对 Block 3 每帧 +2 barrier、+2 copy、1,272B；`barriers` 29 → 31）接入后的 3 次 25 秒 Release 运行：
> `out/diagnostics/20261219-023757-aabf`、`20261219-023823-3742`、`20261219-023848-5f07`。

| 指标（p50） | Block 3 三次中位数 | 12-19 三次中位数 | 12-19 三次范围 |
|---|---|---|---|
| 帧时 `wallInterval` | 4.262 ms | 4.602 ms | 4.592–4.604 |
| CPU 录制 `record` | 2.360 ms | 2.172 ms | 2.158–2.195 |
| GPU `gpuTotal` | 4.223 ms | 4.566 ms | 4.551–4.566 |
| CPU 忙碌占比 | 57.3% | 48.0% | 47.7–48.6% |
| `barriers`（每帧） | 29 | 31 | 31 |
| hitches / 验证层消息 | 0 / 0 | 0 / 0 | 0 / 0 |

- 12-19 三次的数值与 Block 3 第三次运行 `20261217-081228-d557`（wall 4.593 / record 2.158 / gpu 4.552 / busy 47.7%）几乎一致；Block 3 三次自身就跨了约 4.26↔4.59 ms 两档，因此回读增加的 2 条 barrier + 2 条 copy 在同日波动内看不出来，不构成可测退化。
- 稳态每行：`main_instances=3516`、`cull_visible=3516`、`cull_culled=6500`、`main_draws=53`、`input_items=10016`；前两帧三列为 0。
- Debug 5 视角回读 + `cull_meshes.txt` 与 12-17 同步校验数字全部一致（3,516 / 9,952 / 1,129 / 3,541 / 0），`command_instance_sum == visible`、`command_count_mismatches=0`，验证层 0；默认相机 `screenshot_frame90.bmp` 与 12-17 截图 MD5 一致。

# 阴影 GPU-driven 后（2026-12-20，Release，同场景同硬件）

> 阴影 pass 改为 27 个 view 的 GPU 剔除 + 间接绘制（点光按面），并接入分 pass GPU 时间戳。
> 改前基线（加时间戳、代码未改）3 次 25 秒：`20261220-031923-bf9d`、`20261220-031948-e9d4`、`20261220-032014-0670`；
> 改后 3 次：`20261220-032447-cdda`、`20261220-032512-93fa`、`20261220-032537-3b5e`。

| 指标（p50） | 改前 3 次中位数 | 改后 3 次中位数 | 改后范围 |
|---|---|---|---|
| 帧时 `wallInterval` | 4.619 ms | 4.486 ms | 4.465–4.511 |
| CPU 录制 `record` | 2.196 ms | **0.105 ms** | 0.104–0.110 |
| GPU `gpuTotal` | 4.585 ms | 4.468 ms | 4.439–4.495 |
| ├ 阴影段 `gpu_shadow` | 3.753 ms | 3.641 ms | 3.612–3.665 |
| ├ 主 pass 剔除 `gpu_main_compute` | 0.011 ms | 0.011 ms | 0.011 |
| ├ 主 pass `gpu_main_pass` | 0.726 ms | 0.725 ms | 0.725–0.729 |
| └ 后处理 `gpu_post` | 0.092 ms | 0.089 ms | 0.088–0.089 |
| CPU 忙碌占比 | 48.5% | **3.2%** | 3.2–3.3% |
| `drawn_shadow` | 23,002 | 1,431（27×53 间接命令） | 1,431 |
| `descriptor_binds` | 23,010 | 10 | 10 |
| `barriers` | 31 | 37 | 37 |
| hitches / 验证层消息 | 0 / 0 | 0 / 0 | 0 / 0 |

- 主要收益在 CPU 录制：阴影 23,002 次逐实例 push+bind+draw 变成 2 个 dispatch + 27 次 `drawIndexedIndirect`，`record` 降 95%。
- GPU 侧阴影仍约 3.6 ms：3 级联可见实例 15,628 + 点光面 2,000（按面剔除后实例-view 对 17,628 / 270,297），顶点量约为主 pass 的 4.5 倍，是下一步阴影/HZB 优化的对象；`gpu_shadow` 比改前低约 0.11 ms（点光按面剔除减少了面内实例）。
- 诊断每 view 可见数见改后各 run 的 `shadow_cull_views.txt`（默认视角 cascade0/1/2 = 276 / 5,359 / 9,993，点光 24 面合计 2,000）。
- 分 pass 时间戳边界用 `vkCmdWriteTimestamp(BottomOfPipe)`：帧首、阴影段结束、主 pass 剔除 compute 结束、主 pass 结束、帧尾。

# HZB 场景 baseline（2026-12-21，LayerArenaPacked）

> 新场景 `LayerArenaPacked`（`Playground/src/LayerArenaPacked.{h,cpp}`，从 `LayerArena` 复制），
> **默认运行**；`FS_SCENE=arena` 回到原 `LayerArena`（上面各节仍然有效）。
> 目的：给 HZB 遮挡剔除准备一个棋子大小不一、铺满非墙格的场景。
> 运行：`20261221-031747-ba38`、`20261221-031817-0833`、`20261221-031843-20e0`（Release，25 秒 ×3，`WM_CLOSE` exit=0）。

## 场景参数（与旧 arena 的差异）

| 项 | 值 |
|---|---|
| 提交实例数 | **4,668**（4,652 棋子 + 16 其他：地面 1 + 墙/顶 11 + 发光球 4） |
| 棋子尺寸 | 三种：占 1×1 格，物理 ×1：**3,104 颗**；占 2×2 格，物理 ×3：**774 颗**；占 3×3 格，物理 ×4.5：**774 颗**；个数比 4.01 : 1 : 1 |
| 占格 | 13,166 个非墙格全部铺满（棋盘 115×116 = 13,340 格，墙格 174），0 空格、互不重叠 |
| 网格/贴图 | 53 mesh / 2 张贴图（未变） |
| 场景其他部分 | 棋盘 3.9 m 步长、墙/顶、地面棋盘贴图 tiling、4 盏点光（半径 70 m）、相机 (40, 26, 44) yaw 0 pitch −28、级联 splits、后处理全部与旧 arena 相同 |
| 随机种子 | 排布种子 20261221 + 原棋子随机种子 20261211（确定性） |

## 结果（p50，3 次中位数）

| 指标 | 数值 |
|---|---|
| 帧时 `wallInterval` | **2.289 ms** |
| CPU 录制 `record` | **0.101 ms** |
| CPU 等待 fence `waitFence` | 1.819 ms |
| present | 0.122 ms |
| GPU `gpuTotal` | **2.336 ms** |
| ├ 阴影段 `gpu_shadow` | **1.582 ms** |
| ├ 主 pass 剔除 `gpu_main_compute` | 0.010 ms |
| ├ 主 pass `gpu_main_pass` | **0.358 ms** |
| └ 后处理 `gpu_post` | 0.089 ms |
| CPU 忙碌占比 | 6.2% |
| 提交实例 `input_items` | 4,668 |
| 主 pass 视锥可见 `main_instances` | **1,557**（剔除 3,111） |
| 阴影 27 view 可见实例-view 对 | 8,431 / 125,901（剔除 117,470） |
| `main_draws` / `drawn_shadow` / `indexed_draws` | 53 / 1,431 / 1,484 |
| `barriers` / `descriptor_binds` / `pipeline_binds` | 37 / 10 / 10 |
| 样本帧 / hitches / 验证层消息 | 10,474 / 0 / 0（三次 10,450–10,475） |

- 场景棋子颗数从 10,000 降到 4,652（大棋子占多格），三角形/VS 输入随之减少，所以 `gpuTotal`、
  `gpu_shadow`、`gpu_main_pass` 比旧 arena（12-20：4.468 / 3.641 / 0.725 ms）都低；这是场景变化带来的，
  不是优化结果。
- Debug 验收（`20261221-031916-dafe`，验证层开）：验证层消息 0，`WM_CLOSE` exit=0；
  默认相机 `artifacts/screenshot_frame90.bmp` MD5 = **`83b6d908cf16087319d350ba95117035`**（新场景基准，旧场景 MD5 作废）。

# HZB 两阶段遮挡剔除 A/B（2026-12-21）

> 实现：全局单份 HZB（半分辨率向上取 2 的幂，1600×900 → 1024×512，11 级 R32_SFLOAT），
> 同帧两阶段：阶段 1 视锥 + 上一帧 HZB 保守宽剔除 → 深度预 pass → 逐 mip build HZB →
> 阶段 2 本帧 HZB 收紧 → 主 pass（深度 `loadOp=Load` 复用预 pass 深度）。
> 开关：`FS_HZB=0` 走原路径；`FS_HZB_DISABLE_PREV=1` 关掉阶段 1 的上一帧 HZB 测试（只剩阶段 2）。
> 环境：RTX 4060 Laptop，Release，验证层关，25 秒 ×3，同硬件同场景；全部 `WM_CLOSE` exit=0、hitch 0。

## 1. 场景 `LayerArenaPacked` 默认相机（6,000+ 次/秒，静止相机）

- ON：`20261221-051350-efdd` / `20261221-051416-d193` / `20261221-051442-d7d0`
- OFF：`20261221-051508-1dd8` / `20261221-051534-5558` / `20261221-051600-a28f`
- 仅阶段 2（DISABLE_PREV）：`20261221-051923-0ad3` / `20261221-051949-4c1a` / `20261221-052015-0164`

| 指标（p50 中位数） | OFF | ON | ON vs OFF |
|---|---|---|---|
| 主 pass 视锥可见 → 最终可见 | 1,557 → 1,557 | 1,557 → **399**（阶段 1 剔 4,269，阶段 2 剔 0） | 被挡 1,158（视锥可见的 74.4%） |
| `wallInterval` | 2.313 ms | 2.149 ms | -0.164 ms |
| CPU 录制 `record` | 0.098 ms | 0.116 ms | +0.018 ms |
| GPU `gpuTotal` | **2.368 ms** | **2.218 ms** | **-0.150 ms（-6.3%）** |
| ├ 阴影段 `gpu_shadow` | 1.579 | 1.580 | — |
| ├ 阶段 1 剔除 `gpu_main_compute` | 0.010（视锥） | 0.011 | +0.001 |
| ├ 深度预 pass `gpu_main_prepass` | — | 0.063 | +0.063 |
| ├ HZB build `gpu_hzb_build` | — | 0.029 | +0.029 |
| ├ 阶段 2 收紧 `gpu_main_phase2` | — | 0.008 | +0.008 |
| ├ 主 pass `gpu_main_pass` | 0.361 | **0.139** | **-0.222** |
| └ 后处理 `gpu_post` | 0.090 | 0.093 | — |
| CPU 忙碌占比 | 6.0% | 7.3% | +1.3pp |
| `barriers` / `pipeline_binds` | 37 / 10 | 56 / 14 | +19 / +4 |
| hitch / 验证层消息 | 0 / 0 | 0 / 0 | — |

- 仅阶段 2（DISABLE_PREV）：`A=1557 → B=399`（阶段 2 剔 1,158），`prepass 0.267 ms`，
  `gpuTotal 2.452 ms`（比 OFF **+0.084 ms，净亏**）。阶段 1 用上一帧 HZB 把预 pass 名单从
  1,557 压到 399，`prepass 0.267 → 0.063 ms`，才让两阶段整体从亏 0.084 变成赚 0.150 ms。

## 2. 场景 `LayerArenaPacked` 视角 `(-220,30,-220, yaw135, pitch-15)`

- ON：`20261221-052051-359f` / `20261221-052117-ff20` / `20261221-052144-8fc6`
- OFF：`20261221-052210-06c4` / `20261221-052236-8dfc` / `20261221-052302-0f84`

| 指标（p50 中位数） | OFF | ON | ON vs OFF |
|---|---|---|---|
| 可见数 | 4,636 → 4,636 | 4,636 → **699** | 被挡 3,937（84.9%） |
| `wallInterval` | 2.636 ms | 1.906 ms | -0.730 ms |
| `gpuTotal` | **2.658 ms** | **1.757 ms** | **-0.901 ms（-33.9%）** |
| ├ `gpu_shadow` | 1.289 | 1.287 | — |
| ├ 阶段 1 / 预 pass / build / 阶段 2 | 0.011 / — / — / — | 0.012 / 0.120 / 0.029 / 0.008 | +0.158 |
| ├ 主 pass | 0.951 | **0.204** | **-0.747** |
| └ 后处理 | 0.090 | 0.089 | — |
| `record` | 0.103 ms | 0.117 ms | +0.014 ms |

## 3. 旧场景 `LayerArena`（`FS_SCENE=arena`）默认相机

- ON：`20261221-051637-537e` / `20261221-051703-58ba` / `20261221-051729-a5a6`
- OFF：`20261221-051755-1a7e` / `20261221-051821-8d5b` / `20261221-051847-0772`

| 指标（p50 中位数） | OFF | ON | ON vs OFF |
|---|---|---|---|
| 可见数 | 3,516 → 3,516 | 3,516 → **229** | 被挡 3,287（93.5%） |
| `wallInterval` | 4.515 ms | 3.971 ms | -0.544 ms |
| `gpuTotal` | **4.497 ms** | **3.946 ms** | **-0.551 ms（-12.3%）** |
| ├ `gpu_shadow` | 3.662 | 3.642 | — |
| ├ 阶段 1 / 预 pass / build / 阶段 2 | 0.011 / — / — / — | 0.014 / 0.037 / 0.029 / 0.009 | +0.078 |
| ├ 主 pass | 0.728 | **0.115** | **-0.613** |
| └ 后处理 | 0.090 | 0.090 | — |
| `record` | 0.112 ms | 0.134 ms | +0.022 ms |

## 4. 结论（场景复杂度 ↔ 值不值）

净收益 ≈ 被遮挡剔除实例省下的主 pass 几何（VS+光栅+FS）− 预 pass 对名单 A 重复跑的几何
− HZB 构建与两次剔除/barrier 的固定开销（本机约 0.04~0.05 ms）。

- 固定开销（build 0.029 + 阶段2 0.008 + 阶段1 增量 + 额外 barrier 等）约 0.04 ms，很小；
  主导项是**预 pass 画多少**和**主 pass 省多少**。
- `LayerArenaPacked` 默认相机：阶段 2 单独用（A=1557）预 pass 0.267 ms > 主 pass 省 0.222 ms → 净亏
  0.084 ms；加上上一帧 HZB 的阶段 1（A=399）后预 pass 降到 0.063 ms → 净赚 0.150 ms。说明
  **上一帧 HZB 宽剔除是两阶段在中等遮挡场景里转为正收益的关键**，不是可选装饰。
- 遮挡率越高（Arena 93.5%、poseA 84.9%）、主 pass 几何量越大，净赚越大：Arena -0.55 ms、poseA -0.90 ms。
  若场景几乎全可见（遮挡率低）或主 pass 本身很便宜，预 pass 重复 VS 会让两阶段净亏；
  这类场景应关掉 HZB 或只用视锥路径。

## 5. 正确性验证（Debug，验证层开）

- 默认相机 `screenshot_frame30.bmp` MD5：ON = OFF = `83b6d908cf16087319d350ba95117035`；
  旧场景 `FS_SCENE=arena`：ON = OFF = `214c4e2b8d446e7612a32c72690ba1f7`。
- 5 个相机位姿 ON/OFF 截图逐字节一致（`LayerArenaPacked`）：
  - 默认 `83b6d908…`；`(-220,30,-220,135,-15)` `2ba6cd45…`；`(40,26,44,180,15)` `c42e41d7…`；
  - `(40,4,44,0,-10)` `d0c945b6…`；`(0,100,0,0,80)` `cec55fc6…`。
- `FS_CULL_READBACK_FRAME=30`（CPU 参考 = 视锥 + 回读的 GPU HZB 按同式遮挡测试）：
  - packed 默认 ON：`mismatches=0 invalidIds=0 duplicates=0`，HZB 各级 max 归约 `hzbBuildMismatches=0`；
  - packed DISABLE_PREV：同上 `mismatches=0`；
  - OFF：`visible 1557/4668 mismatches=0`；arena ON：`visible 229/10016 mismatches=0`。
- 边界：Debug resize 1600×900→1280×720→最小化→还原→1600×900→`WM_CLOSE` exit=0，验证层 0，
  内存 `currentBytes=0 / pendingDestroyBytes=0`（`20261221-052550-43b2`）。
- 未自动化覆盖：真实鼠标/键盘拖动下的平移与纯旋转帧序列（平移时阶段 1 自动退回只做视锥，
  阶段 2 路径已用 DISABLE_PREV 等价验证；纯旋转依赖上一帧 VP/HZB，眼点不变、遮挡关系不变）。
