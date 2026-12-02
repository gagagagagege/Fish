# GPU 理论学习路线

> 2026-12-02 建立。目标:给 Fish 的画面优化、GPU-driven 和主机性能方向提供判据。
> 不是课程目录,是"动手前查什么"的索引 + 课时笔记。

## 使用规则

1. 每做一个新模块前,查下面的「任务 → 模块」表,把对应模块的「必须掌握」过一遍。
2. 学完做该模块的自测题;答不上来的条目回去补,不带着空白动手。
3. 课时笔记只记判据和数字,不抄教程。
4. 模块状态在模块表里更新:⬜ 未学 / 🟡 学过 / ✅ 能讲清。

## 一、任务 → 模块

| 接下来要做的事 | 先学 |
|---|---|
| 阴影:CSM、PCF、法线偏移 | M1 + M2 + M3 + M5.2 |
| GPU-driven:instance buffer、compute 剔除、indirect draw | M1 + M2 + M6 |
| HZB 两阶段遮挡 | M2 + M3 + M7 |
| meshlet / cluster | M1 + M8 |
| 后处理、AA、色调映射 | M2 + M5.3 |
| 性能对比、简历数字 | M4 |
| 面试、主机方向 | M9 |
| 引擎结构调整(render graph / pass 管理) | M10 |

## 二、模块表

| 模块 | 核心问题 | 必须掌握 | 过关标准 | 状态 |
|---|---|---|---|---|
| **M0 数学与颜色** | 变换在哪个空间、颜色什么时候线性、精度够不够 | 矩阵与法线矩阵、sRGB/linear、tonemap、浮点与深度精度 | 能讲清一个顶点从模型空间到像素的每一步 | ⬜ |
| **M1 GPU 执行模型** | GPU 怎么并行、warp 怎么调度、为什么会等 | SM/warp/lane、SIMT、divergence、occupancy、延迟隐藏、寄存器压力、wave 量化 | 能估计一个 draw 的 warp 数,解释 occupancy 低和 divergence 的代价 | ⬜ |
| **M2 内存层级** | 数据在哪、一次访问多少字节、带宽够不够 | 层级/延迟、cache line/sector、coalescing、Vulkan 内存类型、对齐、roofline | 能算一个 pass 的带宽,判断 compute-bound 还是 bandwidth-bound | ⬜ |
| **M3 图形管线** | 每个阶段做什么、瓶颈在哪 | IA/VS/PA/光栅/FS/ROP、early-Z、overdraw、culling、draw 开销、同步 | 能对一个帧的每个 pass 说出可能的 bottleneck | ⬜ |
| **M4 性能分析** | 怎么知道慢在哪 | CPU/GPU bound、Nsight/RGP/RenderDoc、指标、A/B、统计 | 能拿一个帧说出 top 3 bottleneck 和证据 | ⬜ |
| **M5 渲染技术** | 阴影/PBR/AA/后处理的原理和代价 | shadow map/PCF/CSM/VSM、GGX、MSAA/FXAA/TAA、tonemap、mip/各向异性、normal map | 能解释每个技术的采样数、带宽、伪影 | ⬜ |
| **M6 GPU-driven** | 把 draw 决策搬到 GPU | instancing、indirect draw/dispatch、compute culling、persistent threads、bindless、multi-draw indirect | 能画出 CPU→GPU 的提交链路和同步点 | ⬜ |
| **M7 遮挡剔除与 HZB** | 用深度金字塔筛掉被挡住的物体 | Hi-Z build、two-phase occlusion、conditional rendering、深度布局 | 能解释两阶段为什么要用上一帧的 HZB | ⬜ |
| **M8 meshlet** | cluster 剔除和 LOD | mesh shader/task shader、meshlet、cluster culling、LOD | 能解释 meshlet 和普通 index draw 的差别 | ⬜ |
| **M9 主机平台** | 固定硬件、统一内存、带宽预算 | PS5/XSX 架构、async compute、Razor/PIX | 能对比 PC 和主机的优化约束 | ⬜ |
| **M10 引擎架构** | pass 怎么组织、资源怎么管 | render graph、barrier、资源生命周期、命令缓冲 | 能画出 Fish 的帧结构和同步点 | ⬜ |

## 三、课时 1:GPU 架构、内存层级、图形管线

### 3.1 执行模型

**总模型**

```
帧时间 ≈ max(CPU 提交, GPU 执行) + 同步等待
GPU 执行 ≈ max(计算, 带宽, 固定功能单元)
```

优化前先判断在哪一项上,不要优化自己熟悉的那一项。

**CPU 和 GPU 的设计目标不同**

- CPU:单线程延迟低,靠分支预测、乱序执行、大 cache
- GPU:吞吐高,靠大量 warp 轮流发射,用并行隐藏延迟

**层级**

```
芯片 → SM(NVIDIA) / CU(AMD) → warp(32 lane) → lane
```

RTX 4060 Laptop(以 GPU-Z / 白皮书为准):

| 项 | 值 |
|---|---|
| SM 数 | 24 |
| 每 SM FP32 lane | 128(4 个 scheduler × 32) |
| 每 SM 常驻 warp | 约 48(1536 线程) |
| 每 SM 寄存器 | 64K × 32bit |
| L1/shared | 约 128KB 共用 |
| L2 | 约 24MB |
| 显存带宽 | 约 256 GB/s(128bit × 16Gbps) |

**SIMT 与 divergence**

- 一个 warp 的 32 条 lane 同一时刻执行同一条指令,数据不同
- 分支条件不同 → 两条路径串行执行,不走的 lane 被 mask,叫 divergence
- 代价按 warp 算,不按像素算
- 分界线、材质分支、提前 return、循环次数不同都会造成 divergence

**Occupancy 与延迟隐藏**

- occupancy = 常驻 warp 数 / 硬件上限
- 限制:每线程寄存器、每 block 共享内存、每 SM 线程/warp 上限
- 显存延迟约 400–800 cycle;SM 靠切换 warp 掩盖
- occupancy 不是越高越好:寄存器多但计算密集的 shader,低 occupancy 也可能跑满

**执行单元**

| 单元 | 做什么 | 备注 |
|---|---|---|
| FP32/INT32 ALU | 算术 | 吞吐最高 |
| TMU | 纹理采样/比较 | PCF 的瓶颈通常在这里 |
| LSU | load/store | 合并访问影响大 |
| SFU | 特殊函数 | 吞吐低 |
| ROP | 混合、写回 | 受分辨率和 overdraw 影响 |

**wave 量化**

- 1000 个线程 / 32 = 31.25 → 32 个 warp,最后一个只用了 8 条 lane
- compute 的 grid 要覆盖 SM 数;太小会只用部分 SM

**对 Fish 的意义**

- 当前 3 个 cube:顶点和 draw 很少,片元数受屏幕覆盖限制
- 阴影 pass:片元是 2048² 的纹素,不是屏幕像素
- 1 万实例:draw 提交、顶点调用、primitive 数量先成为问题,不是 ALU
- PCF 25 tap:TMU 吞吐,不是 ALU

### 3.2 内存层级

**层级与量级**

| 层级 | 典型大小 | 延迟(cycle) | 作用域 |
|---|---|---|---|
| 寄存器 | 255/线程 | 0 | 线程 |
| shared / L1 | 32–128KB / SM | 20–30 | block / SM |
| L2 | 几 MB–几十 MB | 约 200 | 全 GPU |
| 显存 | 8–24GB | 400–800 | 全 GPU |
| 系统内存 | — | 微秒级(PCIe) | CPU↔GPU |

**cache line 与合并访问**

- NVIDIA:128B line,32B sector
- 一个 warp 32 lane × 4B 连续 = 128B = 1 次 line 访问
- 32 lane × 16B(float4)连续 = 512B = 4 条 line
- 32 lane 访问 32 个分散地址 → 最多 32 次事务
- 顶点缓冲的 stride、bindless 的随机纹理、PCF 的相邻 tap 都要按这个判据看

**Vulkan 内存模型**

- device-local:显存,GPU 访问快,CPU 不能直接映射
- host-visible:CPU 可写,可能是系统内存或 BAR
- 上传用 staging buffer,再 `vkCmdCopyBuffer`
- 对齐:`minUniformBufferOffsetAlignment`(本机运行时查),`minStorageBufferOffsetAlignment`
- 非一致内存要 flush/invalidate;`HOST_COHERENT` 可省
- Fish 的 per-object UBO 环形缓冲按这个对齐(`VulkanFrameData.cpp:26-28`)

**带宽预算**

```
每 pass 字节 = 像素数 × 每像素字节 × (读 + 写)
```

| 场景 | 每帧字节 | 60fps 带宽 |
|---|---|---|
| 1600×900 RGBA8,读+写 | 11.5MB | 0.69GB/s |
| 3840×2160 RGBA8,读+写 | 66.4MB | 3.98GB/s |
| 2048² D32 阴影图,写一次 | 16.8MB | 1.0GB/s |
| 三档阴影图总计 | 22.0MB | 1.32GB/s |

参考:4060 Laptop 约 256GB/s;PS5 448GB/s;Xbox Series X 560GB/s(10GB 快区)+ 336GB/s(6GB 慢区)。

**Roofline**

- 算术强度 AI = FLOP / 访问字节
- 峰值算力 / 带宽 = 拐点(4060 约 15TFLOP/s / 256GB/s ≈ 58 FLOP/B)
- AI < 拐点 → 带宽受限;AI > 拐点 → 计算受限
- 简单全屏 pass 的 AI 通常只有个位数 → 带宽受限

### 3.3 图形管线

**阶段**

| 阶段 | 可编程 | 成本来源 |
|---|---|---|
| 命令处理 | 否 | draw 数、状态切换、描述符绑定(CPU) |
| 输入装配 IA | 否 | 索引/顶点读取 |
| 顶点 shader | 是 | 顶点数、属性带宽 |
| 图元装配/裁剪 | 否 | 三角形数、裁剪 |
| 光栅化 | 否 | 覆盖的片元数、2×2 quad |
| 片元 shader | 是 | 片元数、纹理/ALU、divergence |
| ROP | 否 | 混合、写回、MSAA resolve |
| compute | 是 | 线程数、occupancy、带宽 |

**early-Z**

- 深度测试在片元 shader 之前,挡住的片元不跑 shader
- 失效条件:shader 里 `discard`、写深度、部分驱动下写 UAV;alpha test 会削弱
- 不透明物体从近到远画,能提高 early-Z 命中

**overdraw**

- 同一像素被多个三角形覆盖;混合是读-改-写,成本更高
- 判断:ROP/带宽受限,片元数远大于像素数

**draw 开销**

- 每次 draw:API 验证、命令录制、状态/描述符设置
- 1 万次 draw 的 CPU 成本会超过 GPU 实际画的时间
- 解决:批处理、instancing、indirect draw、GPU-driven

**同步**

- barrier:同一队列内,指定 stage/access 的依赖
- semaphore:队列之间/呈现
- fence:CPU 等 GPU
- 每帧 `vkQueueWaitIdle` 会让 CPU/GPU 串行,应该用 fence + 多帧飞行

**瓶颈判据**

| 现象 | 可能瓶颈 |
|---|---|
| CPU 帧时间高,GPU 空闲 | draw 数、状态切换、提交 |
| 顶点/图元计数高 | 顶点 shader、裁剪、三角形太小 |
| 片元数远大于像素数 | overdraw、透明、粒子 |
| TMU 利用率高 | 纹理采样、PCF、各向异性 |
| 带宽高 | 全屏 pass、大纹理、混合 |
| occupancy 低 | 寄存器/共享内存限制、block 太小 |

## 四、课时 1 自测题

1. 一个 draw 有 1000 个顶点,至少需要多少个 warp?最后一个 warp 有几条 lane 空闲?
2. 为什么 occupancy 低会慢?什么情况下 occupancy 低但不慢?
3. 一个 warp 的 32 条 lane 连续读 `float4`,产生几次 128B line 访问?
4. 1600×900 RGBA8 全屏 pass,读+写,60fps,带宽是多少?
5. 三张 D32 阴影图(2048/1024/512)一共多少显存?每帧全写一次多少带宽?
6. early-Z 在什么情况下失效?
7. 为什么 1 万次 draw 比 1 次 indirect draw 慢?差在 CPU 还是 GPU?
8. divergence 的成本按像素还是按 warp 算?举一个会产生 divergence 的例子。
9. Roofline 的拐点怎么算?一个简单全屏 pass 通常落在哪一侧?
10. `vkQueueWaitIdle` 放在每帧末尾会破坏什么?

## 五、资料清单

| 模块 | 资料 | 形式 |
|---|---|---|
| M1 | A Trip Through the Graphics Pipeline(Fabian Giesen) | 长文 |
| M1 | General-Purpose Graphics Processor Architectures(Aamodt 等) | 书 |
| M1 | NVIDIA Ampere/Ada、AMD RDNA 白皮书 | PDF |
| M2 | Roofline: An Insightful Visual Performance Model | 论文 |
| M2 | Nsight Compute Memory Workload Analysis 文档 | 文档 |
| M3 | A Trip Through the Graphics Pipeline 后半段 | 长文 |
| M3 | Real-Time Rendering(第 4 版) | 书 |
| M4 | Nsight Graphics / Nsight Compute / RGP / RenderDoc 文档 | 文档 |
| M5 | GAMES202(闫令琪) | 视频 |
| M5 | SIGGRAPH / GDC 阴影、AA、PBR 讲座 | 视频 |
| M6 | Optimizing the Graphics Pipeline with Compute(Wihlidal, GDC 2016) | 视频 |
| M6 | GPU-Driven Rendering Pipelines(Haar/Aaltonen, SIGGRAPH 2015) | 视频/幻灯片 |
| M7 | Hi-Z / two-phase occlusion culling 相关 GDC、SIGGRAPH 讲座 | 视频 |
| M8 | A Deep Dive into Nanite Virtualized Geometry(Karis, SIGGRAPH 2021) | 视频 |
| M8 | meshoptimizer 文档(Arseny Kapoulkine) | 文档 |
| M9 | The Road to PS5(Mark Cerny)、Xbox Series X Hot Chips 2020 | 视频 |
| M10 | GAMES104(王希)、FrameGraph 相关讲座 | 视频 |
