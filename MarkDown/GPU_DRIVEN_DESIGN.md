# GPU-Driven 设计（arena 场景）

> 2026-12-11。记录今天定下的设计、buffer 划分、5 个改动块。
> 参考：`日志/12.11GPU-Driven开始/12.11.txt`、`12.11具体的设计实现过程.txt`。
> 场景已收敛为 `LayerArena`（10,014 实例 / 52 个 mesh），其余场景 layer 和资产已删。
> 这份是设计记录，不是最终实现；开放项在第七节。

---

## 一、范围

**做：**

- 主 pass 的 GPU 剔除 + 间接绘制。
- 静态实例注册一次；每实例世界 AABB 预计算。
- 按 mesh 分段的可见列表；每个 mesh 一条间接命令。

**不做（这一轮）：**

- 阴影 pass 的 GPU 剔除（继续 CPU `CullShadowCasters` + 逐实例 UBO）。**2026-12-20 已补做，见 Block 5。**
- HZB、两阶段遮挡。
- 动态实例（增删、移动）。
- indirect dispatch。
- meshlet / mesh shader。
- 材质排序、warp 聚合、buffer compaction。

---

## 二、已定决策

| 项 | 决定 |
|---|---|
| 实例登记 | 静态实例注册一次，不再每帧 `Submit` |
| AABB | 每实例世界 AABB，注册时预计算 |
| 绘制 | `multiDrawIndirect` + `drawIndirectFirstInstance`；一个 mesh 一条命令 |
| 可见列表 | 每个 mesh 预留的槽位数 = 该 mesh 的**总实例数**，不是上一帧可见数 |
| `base` | `total` 的前缀和，静态 |
| `visibleIds` | 大小 = 总实例数；每个 mesh 区间前 `count[m]` 个是可见的，后面是空洞 |
| Buffer | SSBO + device-local |
| 每帧 buffer | `counts` / `visibleIds` / `commands` 各 2 份（2 帧在飞） |
| 阴影 pass | 继续 CPU 剔除 + 逐实例 UBO |

> 为什么不用“上一帧可见数 + slack”：收益只是让 `visibleIds` 小几 KB；代价是溢出风险（写进下一个 mesh 的区间，验证层不报）和每帧重建 `base`。方法 1 的 `base` 静态，总内存等于实例表大小，够用。

---

## 三、数据流

### 3.1 剔除 shader

```slang
id = SV_DispatchThreadID.x
mn = boundsMin[id]
mx = boundsMax[id]
meshId = instanceMesh[id]
plane[0..5] = frustumPlanes
base = meshCullInfo[meshId].base

visible = 6 平面测试
if (!visible) return;

slot = InterlockedAdd(meshCounts[meshId], 1)
visibleIds[base + slot] = id
```

`slot < total[meshId]` 是保证的：可见数 ≤ 总实例数。

### 3.2 finalize shader

```slang
m = SV_DispatchThreadID.x
count = meshCounts[m]
base  = meshCullInfo[m].base
geo   = meshCullInfo[m]

commands[m] = { geo.indexCount, count, geo.firstIndex, geo.vertexOffset, base }
```

### 3.3 顶点 shader

```slang
slot = SV_InstanceID + SV_StartInstanceLocation   // = gl_InstanceIndex
id   = visibleIds[slot]
inst = instanceData[id]
```

---

## 四、Buffer

### 4.1 静态（注册时上传一次）

| Buffer | 大小（arena） | usage | 内存 | 谁写 / 谁读 |
|---|---|---|---|---|
| `instanceData` | 10,014 × 176B = 1.76MB | `STORAGE_BUFFER` | device-local | CPU 一次 / VS |
| `boundsMin` | 10,014 × 16B = 160KB | `STORAGE_BUFFER` | device-local | CPU 一次 / cull |
| `boundsMax` | 10,014 × 16B = 160KB | `STORAGE_BUFFER` | device-local | CPU 一次 / cull |
| `instanceMesh` | 10,014 × 4B = 40KB | `STORAGE_BUFFER` | device-local | CPU 一次 / cull |
| `meshCullInfo` | 52 × 16B = 832B | `STORAGE_BUFFER` | device-local | CPU 一次 / cull + finalize |

`meshCullInfo`：

```cpp
struct MeshCullInfo
{
    uint32_t base;          // visibleIds 里的起点
    uint32_t indexCount;
    uint32_t firstIndex;
    int32_t  vertexOffset;
};
```

### 4.2 每帧（每个 frame slot 一份，2 份）

| Buffer | 大小 | usage | 内存 | 谁写 / 谁读 |
|---|---|---|---|---|
| `meshCounts` | 52 × 4B = 208B | `STORAGE_BUFFER | TRANSFER_DST` | device-local | cull 写 / finalize 读；帧首 `vkCmdFillBuffer` 清零 |
| `visibleIds` | 10,014 × 4B = 40KB | `STORAGE_BUFFER` | device-local | cull 写 / VS 读 |
| `commands` | 52 × 20B = 1,040B | `STORAGE_BUFFER | INDIRECT_BUFFER` | device-local | finalize 写 / draw 读 |

### 4.3 每帧很小的一份

| Buffer | 大小 | 说明 |
|---|---|---|
| `frustumPlanes` | 6 × 16B = 96B | CPU 每帧算好上传，或 cull shader 从 `viewProj` 现推 |

### 4.4 共享的旧东西

- set 1：bindless 贴图表，不动。
- set 2：相机 / 光照 UBO，不动。
- set 0：逐物体 dynamic UBO，**阴影 pass 继续用**；主 pass 不再用。
- `ObjectUbo` 的 176B 和 `static_assert` 不动，阴影 shader 还靠它。

---

## 五、布局

| Buffer | 排布 | 理由 |
|---|---|---|
| `boundsMin/Max` | 32B 的 AoS 或两个 `float4` 数组 | 剔除读整行；关键是 32B，不是 176B |
| `instanceMesh` | uint 数组 | 单列，SoA |
| `meshCullInfo` | 16B AoS | 31 行；finalize 读整行 |
| `meshCounts` | uint 数组 | 单列 |
| `visibleIds` | uint 数组 | 单列 |
| `commands` | `VkDrawIndexedIndirectCommand` 20B | Vulkan 固定 |
| `instanceData` | 176B AoS | VS 一个 warp 通常是同一个实例，广播 |
| `frustumPlanes` | 6 × float4 | 所有线程读同一份 |

`std430` 的坑：

- `vec3` 对齐 16B；`struct { float3 min; float3 max; }` 是 **32B**，不是 24B。
- `VkDrawIndexedIndirectCommand` 是 **20B**，`drawIndexedIndirect` 的 stride 用 20。
- `instanceData` 每个字段 offset 用 `static_assert` 钉住。

---

## 六、5 个改动块

| 块 | 目标 | 画面 | 主要改动 | 验收 |
|---|---|---|---|---|
| **0** | 基础设施：SSBO + compute + indirect | 不变 | 描述符、compute 管线、feature | 最小 compute 测试通过；验证层 0 |
| **1** | 实例只注册一次 | 不变 | CPU 注册表、`Renderer` 接口 | 画面/draw 数不变；`Submit` 循环消失 |
| **2** | 按 mesh 实例化 | 不变 | 静态 SSBO、52 条命令 | draw 从 10,014 → 52 |
| **3** | GPU 剔除 | 视锥外不画 | 剔除 compute、可见列表、finalize | 剔除比例正确；画面不丢可见物 |
| **4** | 收尾 | 不变 | 删旧路径、诊断、baseline、文档 | 验证层 0；baseline 记录 |

每块结束都能编译、能跑、能截图、验证层 0。

### Block 0：基础设施

- `VulkanDescriptorAllocator`：加 `writeStorageBuffer`；`AsDynamic` 只对 UBO 生效；支持 set 3。
- `VulkanShader`：解析 compute 入口。
- `PipelineCache`：建 compute 管线。
- `VulkanContext`：开 `multiDrawIndirect` + `drawIndirectFirstInstance`，`isDeviceSuitable` 里查。
- buffer barrier helper。
- 最小 compute 测试：写 SSBO，读回断言。

### Block 1：CPU 注册表

- `RegisterInstance`、`BuildInstanceTable`；持久表、mesh 分桶、`base/total`、世界 AABB、normalMatrix。
- `Renderer::DrawFrame`：阴影剔除改用注册表；主 pass 还走旧的逐实例 UBO 路径。
- `LayerArena`：构造期注册；`OnUpdate` 不再 `Submit`。
- `EnsureUboCapacity`：阴影 push 数按 `shadowLists` 算。

### Block 2：按 mesh 实例化

- 上传 `instanceData`、`meshCullInfo`。
- CPU 建 52 条命令：`instanceCount = total[m]`、`firstInstance = base[m]`。
- `lit.slang` 改 `StructuredBuffer<InstanceData>`；`id = gl_InstanceIndex`。
- 绘制：`vkCmdDrawIndexedIndirect(commands, 0, 52, 20)`。
- 阴影 pass 不变。

### Block 3：GPU 剔除

- 上传 `boundsMin/Max`、`instanceMesh`。
- 每帧 `meshCounts`、`visibleIds`、`commands`（2 份）；清零。
- `cull.slang` + `finalize.slang`。
- `lit.slang` VS：`id = visibleIds[slot]`。
- barrier：fill→cull、cull→finalize、finalize→draw、cull→VS。
- 描述符 set 3。

### Block 4：收尾

- 删主 pass 旧的逐实例 UBO/绑定/draw 循环。
- 诊断：submitted / visible / culled / 每 mesh 计数。
- 边界：resize、最小化/还原、`WM_CLOSE`。
- baseline：arena 一份 Release 数字。
- 文档：`3D_REFACTOR_TODO.md`、`PLAN.md`、本文件。

---

## 七、开放项（已全部关闭，2026-12-21）

1. **视锥平面来源**：已定 —— CPU 每帧从 `viewProj` 按 Gribb-Hartmann 算平面，写进本帧槽 `frameUbo`（112B，同时放 `instanceCount` / `meshCount`）。阴影的 27 个 view 是 3 级联平面 + 24 个点光面 `pointFaceVP` 的平面，CPU 一起填进 `views[28]`（2,704B）。
2. **Descriptor set**：已定 —— 新开 set 3，同一布局分配两个描述符集，主 set 和阴影 set 只差 binding 4~7 指向各自的 per-frame buffer，binding 0~3 共享静态缓冲；验证层 0。
3. **SSBO dynamic**：已改 —— `AsDynamic` 只对 UBO 生效，普通 SSBO 不走 `eStorageBufferDynamic`。
4. **Compute 管线形状**：已定 —— `VulkanShader` 支持 compute 入口解析，`PipelineCache` 建 compute 管线；cull / finalize 统一带 view 维，主 pass 和阴影共用同一份 shader / 管线。
5. **Feature fallback**：没有 fallback —— `VulkanContext.cpp:122-123` 在 `isDeviceSuitable` 里把 `multiDrawIndirect` / `drawIndirectFirstInstance` 当硬性要求，不支持就判设备不合适，不存在退回 53 次调用的路径。
6. **`instanceData` 字段**：实际 **192B**（12-15 加了 4B 对齐的 `emissive`，不是 176B）；`normalMatrix` 注册时算；shader 侧显式 `pad0/pad1/pad2` 钉住填充。
7. **场景调整**：已定 —— arena 是主场景，现为 53 mesh / 10,016 实例（12-15 加点光球 `sphere`，旧值 52 / 10,014 作废）；后续只按 GPU-driven 需要调内容，不再换场景。

---

## 八、场景数据（arena）

| 项 | 值 |
|---|---|
| 实例数 | 10,014（10,000 棋子 + 9 内墙 + 4 外墙 + 1 地面） |
| mesh 数 | 52（50 种棋子 + `cube` + 地面 quad） |
| Material 数 | 2（白墙/棋子共用 `White.png`，靠实例 color 分红黑；棋盘格地面） |
| 贴图 | 2 张：`Checkerboard.png` 64×64、`White.png` 1×1 |
| 顶点总数 | 89,439（棋子 89,427 + cube 8 + 地面 4） |
| 三角形总数 | 57,982（棋子 57,964 + cube 12 + 地面 6） |
| 顶点+索引 | 约 3.5MB（32B 顶点 + 32 位索引） |
| 贴图工作集（含 mip） | 约 22KB，远小于 L2 |
| 逐实例数据 | 10,014 × 176B = 1.76MB |
| 每帧提交三角形 | 约 1,160 万（棋子平均 1,159 三角形/个 × 10,000） |
| 阴影分界 | 0.1 / 16 / 48 / 220 |

排序结论：这个场景的排序收益主要落在**顶点数据局部性**和 **draw 合批**，不是贴图——贴图工作集只有 22KB，全部常驻缓存。
10,000 个棋子平均每个 1,788 顶点 / 1,159 三角形；主 pass 每帧三角形约 1,160 万。
若不做任何顶点复用，每帧要取的顶点约 1,788 × 10,000 × 32B ≈ 572MB，索引约 1,159 × 3 × 4B × 10,000 ≈ 139MB。
按 mesh 聚在一起画，才能让同一份顶点/索引在 post-transform cache 里被连续实例复用。

---

## 九、下一步

1. 场景已收敛到 `LayerArena`（10,014 实例 / 52 mesh）。
2. 从 Block 0 开始；每块结束记录改动和验收。
3. 每做完一块，更新本文件的“已完成/实际偏差”。

---

## 十、已完成 / 实际偏差

### Block 0（已完成）

- compute 管线、SSBO 描述符、`multiDrawIndirect` + `drawIndirectFirstInstance`、只对 UBO 生效的 `AsDynamic`、buffer barrier、最小 compute 冒烟测试（`FS_COMPUTE_SMOKE_TEST`）。

### Block 1（已完成）

- `InstanceRegistry`：`SubmitStatic` 注册一次，`BuildInstanceTable()` 按 meshId 稳定分桶，`meshBase` 前缀和，注册时算世界 AABB 和法线矩阵。
- 阴影剔除改用构建表；`LayerArena` 构造期注册，`OnUpdate` 不再 Submit。

### Block 2（已完成，2026-12-17）

- 实际规模：**53 个 mesh / 10,016 个实例**（12.15 加了点光球 `sphere`，设计文档里的 52 / 10,014 是旧值）。
- `InstanceData` 复用 `ObjectUbo` 布局，**192B**（不是设计文档写的 176B；12.15 加了 4B 对齐的 `emissive`）。shader 侧用显式 `pad0/pad1/pad2` 钉住填充。
- set 3 binding 0 = `StructuredBuffer<InstanceData>`；`VulkanRendererAPI::EnsureStaticGpuData()` 在首帧懒上传实例 SSBO（1,923,072B）和 53 条命令（53×20B，device-local，`INDIRECT_BUFFER | STORAGE_BUFFER`），只传一次。
- 主 pass：所有实例共用 `lit` shader 一次绑定，`bindDescriptorSets(set3)` 一次，`drawIndexedIndirect(commands, 0, 53, 20)` 一次；逐实例 set 0 `PushObjectUbo` 已删，`EnsureUboCapacity` 不再计主 pass 的实例数。
- `lit.slang` VS 用 `SV_InstanceID + SV_StartInstanceLocation` 得实例表下标，经 `VSOutput.instanceId` 传给片元；VS/FS 的逐实例数据全从 SSBO 读。
- 诊断新增 `mainDraws` / `mainInstances`（`drawnMain` 保持“主 pass draw 调用总数(静态间接 + batch)”）。

验收（2026-12-17）：

- Debug：验证层 0 error；截图与 Block 1 一致（同场景同相机）；`mainDraws=53`、`mainInstances=10016`、`drawnMain=53`、`indexedDraws=23055`（阴影 23002 + 主 pass 53）、`drawnShadow=23002`；VS 调用约 1.15 亿/帧不变。
- Release 25 秒（同硬件同场景）：`record` p50 **2.27 ms**（原 3.855 ms），CPU 忙碌 **44.7%**（原 73.5%），`gpuTotal` p50 **5.11 ms**（原 5.291 ms），hitch 1，验证层 0。

### Block 3（已完成，2026-12-17）

- 主 pass 视锥剔除:两个 compute shader(`cull.slang` / `finalize.slang`),`lit.slang` VS 改为 `id = visibleIds[slot]`。
- set 3 扩展为 8 个 binding(按帧槽两份描述符集):
  - 静态(`instanceData` / `bounds` 32B AoS / `instanceMesh` / `meshCullInfo` 16B)一次上传;
  - 每帧每槽:`meshCounts` 212B(`STORAGE|TRANSFER_DST|TRANSFER_SRC`)、`visibleIds` 40,064B、`commands` 1,060B(`STORAGE|INDIRECT|TRANSFER_SRC`)、`frameUbo` 112B(6 个视锥平面 + `instanceCount` + `meshCount`,host-visible UBO,AsDynamic 下为 dynamic UBO,binding 时传偏移 0)。
- 视锥平面:CPU 每帧从主相机 `viewProj` 算 6 个平面(Gribb-Hartmann,按 Vulkan [0,1] 近平面 row2 / 远平面 row3-row2,和 `ShadowCascadeCamera::Fit` 同式),在帧槽 fence 等过之后 memcpy 进本槽 `frameUbo`。
- 每帧 GPU-driven 段(阴影 pass 后、主 pass 前):
  1. `vkCmdFillBuffer` 清零 `meshCounts`;屏障 `Transfer/TransferWrite → ComputeShader/ShaderRead|ShaderWrite`
  2. `cull` dispatch(157 组 × 64 线程):6 平面 AABB 测试;整 warp 同 mesh 时 `WaveActiveAllEqual` + `WaveActiveSum` + lane 0 一次 `InterlockedAdd` + `WavePrefixSum` 写 `visibleIds`,跨 mesh 边界 warp 回退逐线程原子加。SPIR-V 确认 `OpAtomicIAdd` 为 Device scope(1)、Relaxed(0)。
  3. 屏障 `ComputeShader/ShaderRead|ShaderWrite → ComputeShader/ShaderRead`(`meshCounts`)
  4. `finalize` dispatch(1 组 × 64 线程,53 个有效):写 53 条 `commands`,屏障 `ComputeShader/ShaderWrite → DrawIndirect/IndirectCommandRead`(`commands`)、`ComputeShader/ShaderWrite → VertexShader/ShaderRead`(`visibleIds`)
  5. 主 pass 绑本帧槽的 set 3(1 个动态偏移 0),`drawIndexedIndirect(commands, 0, 53, 20)`。
- 诊断回读:`FS_CULL_READBACK_FRAME=<帧>` 在该帧 present 后 waitIdle,把 `commands/meshCounts/visibleIds` 拷回 host,和 CPU 用同一组平面的 AABB 参考逐 mesh 比对;该帧 `mainInstances` 写 GPU 实际可见数。`FS_ARENA_POSE="x,y,z,yaw,pitch"` 可覆盖相机位姿做多视角验收。

验收(2026-12-17):

- Debug:验证层 0 error;默认相机截图与 Block 2 逐字节一致;`mainDraws=53`、`drawnShadow=23002`、`indexedDraws=23055`、`descriptorSetBinds=23010`、`barriers=29`、`pipelineBinds=8`、`computeShaderInvocations=10,112`。
- 4 个视角回读全部 `mismatches=0, invalidIds=0, duplicates=0`:
  - 默认视角:3,516 / 10,016 可见(剔除 6,500);
  - `(-220,30,-220, yaw135, pitch-15)`:9,952 可见;
  - `(40,26,44, yaw180, pitch15)`:1,129 可见;
  - `(40,4,44, yaw0, pitch-10)`:3,541 可见;
  - 仰望视角 `(0,100,0, yaw0, pitch80)`:0 可见,验证层仍为 0。
- Release 25 秒(两次,同硬件同场景):`gpuTotal` p50 **4.22 ms**(Block 2 5.11 ms,-17%),`record` p50 **2.36 / 2.53 ms**(Block 2 2.27 ms,+2 次 dispatch + fill + 4 屏障的录制开销),CPU 忙碌 57–61%,hitch 0,验证层 0。
- 阴影 pass 仍为 CPU 剔除 + 逐实例 set 0 UBO(不在本块范围)。

### Block 4（收尾，2026-12-17；诊断异步回读 2026-12-19 完成）

- 清理阶段性注释/断言文案(`Renderer`/`Renderer.h`/`VulkanRendererAPI.cpp` 里的 “Block 1/2/3 暂不支持…” 与过时 TODO);`Renderer::Submit`/`s_DrawQueue`、`ObjectUbo` 阴影路径、`FS_COMPUTE_SMOKE_TEST`/`FS_CULL_READBACK_FRAME`/`FS_ARENA_POSE` 保留。
- 边界验证(debug 验证层开):resize 1600×900→1280×720→1600×900、最小化/还原、`WM_CLOSE` exit=0;验证层 0;诊断内存 `currentBytes=0`。运行 `out/diagnostics/20261217-081148-8e7d`。
- baseline:3 次 25 秒 Release 中位数写入 `baseline/BASELINE.md` 的 “GPU-driven 后（2026-12-17）” 一节;Block 3 `wall 4.262ms / record 2.360ms / gpuTotal 4.223ms / CPU 忙碌 57.3%`,默认相机可见 3,516 / 剔除 6,500。
- 诊断异步回读(2026-12-19 完成):只凭帧槽 fence 的复用时机,不 stall。
  - 每个 `GpuDrivenFrame` 加一块 host-visible|coherent 回读缓冲(1,272B = `meshCounts` 212B + `commands` 1,060B),`EnsureStaticGpuData`/`UploadStaticGpuData` 里建好并常驻 map。
  - 录制在 GPU-driven 段 finalize 之后、主 pass 之前:对 `meshCounts`/`commands` 各做一道 `ComputeShader/ShaderWrite → Transfer/TransferRead` barrier,再各录一条 `vkCmdCopyBuffer`。每帧 `barriers` 29 → 31,新增 GPU 流量 1,272B。
  - 帧首等过本槽 fence 之后 `ConsumeCullReadback`(滞后 `k_MaxFramesInFlight` = 2 帧)读回:`visible = Σ meshCounts`,`culled = 实例总数 − visible`,并逐 mesh 核对 `commands[m].instanceCount == meshCounts[m]`。
  - 诊断层:`FrameCounters` 加 `cullVisible`/`cullCulled`,`frames.csv` 加 `cull_visible`/`cull_culled` 两列,`main_instances` 改为 GPU 实际可见数(前两帧无回读值,记 0=没测;提交上限看 `input_items`),Tracy 加 `Draw/CullVisible`/`Draw/CullCulled`。
  - 每 mesh 可见数写 `<runId>/cull_meshes.txt`(分布变化时重写,内容是 source_frame / total / visible / culled / command_instance_sum / command_count_mismatches + 53 行 `mesh_id count`)。
- 验收(2026-12-19):
  - Debug 5 个视角回读与 12-17 同步校验完全一致,全部 `command_count_mismatches=0`,验证层 0:默认 3,516;`(-220,30,-220,135,-15)` 9,952;`(40,26,44,180,15)` 1,129;`(40,4,44,0,-10)` 3,541;仰望 `(0,100,0,0,80)` 0。
  - Debug 默认相机 `screenshot_frame90.bmp` 与 12-17 Block 2/3 截图 MD5 一致(`214c4e2b8d446e7612a32c72690ba1f7`)。
  - Release 25 秒 ×3(`20261219-023757-aabf` / `20261219-023823-3742` / `20261219-023848-5f07`):`wall` 4.602ms、`record` 2.172ms、`gpuTotal` 4.566ms、CPU 忙碌 48.0%,hitch 0,验证层 0;稳态每行 `main_instances=3516`、`cull_visible=3516`、`cull_culled=6500`、`barriers=31`、`main_draws=53`、`input_items=10016`。数值落在 Block 3 三次运行自身的波动范围内(见 `baseline/BASELINE.md`)。

### Block 5：阴影 pass GPU-driven（2026-12-20）

> 范围一节里"不做"的"阴影 pass 的 GPU 剔除"在这一天补做。点光改为**按面**剔除：
> 27 个 view = 3 级联 + 4 灯 × 6 面，全部走 6 平面 AABB 测试。

- 数据组织（每帧槽 ×2，`GpuShadowDrivenFrame`，按最大 27 view 分配）：
  - `meshCounts` 5,724B（27×53×4）、`visibleIds` 1,081,728B（27×10,016×4）、`commands` 28,620B（27×53×20）、`frameUbo` 2,704B、`readback` 34,344B；静态缓冲（`instances`/`bounds`/`instanceMesh`/`meshCullInfo`）和主 pass 共享。
  - `bounds.min.w` 存 `castsShadow ? 1 : 0`（原恒 0 未用），阴影剔除据此过滤；地面等不投影实例不再进阴影列表。
  - set 3 同一布局分配**两个描述符集**：主 set（binding 4~7 指向主 per-frame）和阴影 set（binding 4~7 指向阴影 per-frame，binding 0~3 同一份静态缓冲）；binding 号含义不变。
- shader：
  - `cull.slang` / `finalize.slang` 带 view 维：`GpuFrameCullUbo` 扩成 `views[28]`（27 阴影 + 1 主）2704B，`views[0..26]` = 3 级联 `GetFrustumPlanes()` + 24 个 `pointFaceVP` 现提平面；`castersOnly` 阴影=1、主 pass=0。
  - 二维 dispatch：cull `(157, viewCount, 1)`（x=实例组，y=view），finalize `(1, viewCount, 1)`；主 pass `viewCount=1`，结果与 Block 3 逐字节一致。
  - `shadow.slang` VS 改为 `visibleIds[SV_InstanceID + SV_StartInstanceLocation] → instances[id].model`（只读 192B `InstanceData` 的 `model`），set 0 `ObjectUbo` 绑定删除；VP 仍由 push constant `matrixIndex` 从 set 2 选。
  - 一个 view 一个 `drawIndexedIndirect(commands, view×meshCount×20, meshCount, 20)`，级联 `ShadowPass0/1/2`、点光面 label `PointShadow_Lx_Fy`。
- 命令流顺序：阴影 GPU-driven 段（fill→cull→finalize→屏障→异步回读 copy）→ 27 个阴影 pass → 主 pass GPU-driven 段 → 主 pass → 后处理。两段 compute 分开，各自 4 道屏障（+诊断回读 2 道）。
- 清理：删 `RendererAPI::CullShadowCasters` / `CullPointShadowCasters`、`PointShadowFrameData::casterLists`、`FrameData` 的 set 0 逐物体 UBO 环（`PushObjectUbo`/`EnsureUboCapacity`/`ResetObjects`）。
- 诊断（每 view 收集）：
  - 异步回读（滞后 2 帧）`shadow_cull_views.txt`（每 view 可见数 + caster 总数、visible_pairs/culled_pairs/command_count_mismatches）；`frames.csv` 新列 `shadow_views` / `shadow_cull_visible` / `shadow_cull_culled`；Tracy `Draw/ShadowViews` 等。
  - `FS_CULL_READBACK_FRAME` 同步校验扩展：`ValidateShadowCullReadback` 逐 view 逐 mesh 比对 GPU 命令与 CPU 参考（同一组平面 + `castsShadow` 过滤 + visibleIds 合法性/唯一性）。
  - `drawn_shadow` 口径改为阴影间接命令数（`shadow_views × meshCount`）；Debug 默认 27×53=1,431，`descriptor_binds` 23,010 → 10。
- 分 pass GPU 时间戳：`FrameData` 查询池 2→5 个，列 `gpu_shadow_ns` / `gpu_main_compute_ns` / `gpu_main_pass_ns` / `gpu_post_ns`（帧首、阴影段结束、主 compute 结束、主 pass 结束、帧尾）。

验收（2026-12-20，Debug/Render Release 同硬件同场景）：

- Debug 验证层 0 error；默认相机 `screenshot_frame90.bmp` MD5 与 Block 2/3/4 一致（`214c4e2b8d446e7612a32c72690ba1f7`）。
- 5 个视角（默认 + 4 个 `FS_ARENA_POSE`）回读：主 pass 结果不变（3516 / 9952 / 1129 / 3541 / 0），阴影 27 view 全部 `mismatches=0, invalidIds=0, duplicates=0`；默认视角可见实例-view 对 17,628 / 270,297（剔除 252,669），`command_count_mismatches=0`。
- 边界：resize 1600×900→1384×761、最小化/还原、`WM_CLOSE` exit=0，验证层 0，内存 `currentBytes=0 / pendingDestroyBytes=0`，descriptorPool 7/129。
- Release 25s ×3（`20261220-032447-cdda` / `20261220-032512-93fa` / `20261220-032537-3b5e`）：`record` p50 **0.105 ms**（改前 2.172 ms，-95%）、CPU 忙碌 **3.2%**（48.0%）、`gpu_total` 4.468 ms（4.566）、`gpu_shadow` 3.641 ms（改前 3.704 ms）、`gpu_main_pass` 0.725 ms（不变）、`gpu_post` 0.089 ms、`barriers` 37、hitch 0、验证层 0。
- 结论：CPU 录制是这次的主要收益；GPU 侧阴影仍占约 3.6 ms（3 级联可见实例 15,628 个 + 点光面 2,000 个，顶点处理量约主 pass 的 4.5 倍），是下一步阴影/HZB 优化的对象。

### HZB 同帧两阶段遮挡剔除（2026-12-21）

**范围**：主 pass 屏幕空间遮挡剔除；`FS_HZB` 默认 ON，`FS_HZB=0` 走原路径对照；
`FS_HZB_DISABLE_PREV=1` 关闭阶段 1 的上一帧 HZB 测试（只剩阶段 2）。不做动态实例、meshlet、indirect dispatch。

**流程（ON）**：阴影 27 pass 之后：
1. `hzb_phase1.slang`：一线程一实例，视锥 + 上一帧 HZB 保守遮挡（合并一次 dispatch）→ 名单 A；`finalize.slang` 生成命令 A。
   - 上一帧 HZB 仅在「上一帧 HZB 有效 + 分辨率一致 + 相机眼点位移 ≤ 1e-4 m（静止/纯旋转）」时启用；
     平移/首帧/resize 自动退回只做视锥（保守，不误剔）。用上一帧 VP 投影 AABB 8 角点；跨近平面/出屏/贴边保守不剔。
2. 深度预 pass：`lit` 顶点着色器 + 无片元阶段管线（`PipelineDesc.fragmentModule = nullptr`），只写深度（Clear 1.0 / Store），画名单 A。
3. `hzb_build.slang`：逐 mip dispatch（8×8 线程/组）；mip0 读深度图 `Texture2D.Load` 2×2 取 max（屏幕外补 1.0）；
   更高 mip 用 storage view `imageLoad` 读上一级 2×2 取 max、`imageStore` 写当前级；级间 `GENERAL→GENERAL` 内存 barrier。
4. `hzb_phase2.slang`：一线程一名单 A 槽位（`slotMesh` 映射 mesh），用本帧 HZB 收紧 → 名单 B；`finalize` 生成命令 B。
   （这里不用 warp 聚合：前缀空洞会让 lane 0 不活跃导致整 warp 丢失；逐线程原子加。）
5. 主 pass：深度 `loadOp=Load` 复用预 pass 深度，绑 set 3 的 B 描述符集，`drawIndexedIndirect` 从 commands B 段画。

**图像与描述符**：
- 全局单份 HZB（未做每帧槽）：extent = 半分辨率向上取 2 的幂（1600×900 → 1024×512），mip 级数 = floor(log2(maxDim))+1 = 11，
  格式 `R32_SFLOAT`，`SAMPLED | STORAGE | TRANSFER_SRC`；一个全链 sampled view + 每级一个 storage view（`baseMipLevel=k, levelCount=1`）。
  不存深度 level 0（HZB mip k 一个纹素覆盖屏幕 `2^(k+1)` 像素，查询最小升到 mip0）。
- set 4（HZB 专用）：b0 sampled HZB、b1 sampled 深度图（当前 imageIndex 的 depth aspect view）、b2/b3 storage src/dst、
  b4 名单 A `visibleIds`、b5 计数 A、b6 `slotMesh`、b7 `HzbParams` dynamic UBO。build 描述符集按 `(imageIndex, mip)` 分配，
  剔除描述符集按帧槽分配。set 3 的 `meshCounts`/`visibleIds`/`commands` 扩成 A/B 两段（偏移按 256B 对齐），
  配 `descriptorSet`(A) 与 `finalDescriptorSet`(B)；shadow set 3 不动。
- HZB 关键 layout/barrier：深度 `Attachment → ShaderReadOnly（build 读）→ Attachment（主 pass）`；
  HZB `UNDEFINED/ShaderReadOnly → GENERAL（build 前）→ 级间 GENERAL→GENERAL（mip 范围）→ ShaderReadOnly（剔除读）`。
  barrier 全部精确 stage/access，未用 `ALL_COMMANDS`。
- 诊断：时间戳 5→8，`frames.csv` 增 `gpu_main_prepass_ns` / `gpu_hzb_build_ns` / `gpu_main_phase2_ns` /
  `hzb_enabled` / `hzb_phase1_visible` / `hzb_phase1_culled` / `hzb_phase2_culled`；
  异步回读布局 `[最终 counts][最终 commands][名单 A counts]`；`FS_CULL_READBACK_FRAME` 扩展为回读 HZB 全链、
  校验各级 max 归约一致，并用 GPU HZB + 当前 VP 做 CPU 参考逐实例比对（static 相机下与配对 B 等价）。

**验收（2026-12-21）**：Debug 验证层 0；5 个位姿 + 旧场景 ON/OFF 截图 MD5 全一致；CPU 参考 `mismatches=0` / `hzbBuildMismatches=0`；
resize/最小化/还原/`WM_CLOSE` 验证层 0、内存 `currentBytes=0`；Release A/B 见 `baseline/BASELINE.md`「HZB 两阶段遮挡剔除 A/B」：
- packed 默认：gpuTotal 2.368 → 2.218 ms（-0.150），主 pass 0.361 → 0.139，预 pass 0.063 + build 0.029 + 阶段2 0.008；
  仅阶段 2 时预 pass 0.267 → 净亏 0.084；说明阶段 1 的上一帧 HZB 宽剔除是转正关键。
- packed poseA：2.658 → 1.757 ms（-0.901）；arena 默认：4.497 → 3.946 ms（-0.551）。

**未做/后续**：每帧槽 HZB 与跨帧等待量化（需先有上一帧 HZB 的等待时间戳数据）；平移相机 margin（当前平移时阶段 1 直接退回视锥）；
HZB 压缩/更高精度格式选型；阴影段（仍 1.58 / 3.64 ms）的遮挡优化另议。
