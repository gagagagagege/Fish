# 10k 实例场景 baseline

> 测量场景:`LayerField`,一半 cube、一半球体,6 面遮挡墙 + 200×200 地面。
> 球体各带一张法线贴图,500 张里每 10 个球共用一张。
> 这个文件记"优化前"的数字;GPU-driven 和 HZB 做完后各加一节对比。
> 测量日期:2026-12-09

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
