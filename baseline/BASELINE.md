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
