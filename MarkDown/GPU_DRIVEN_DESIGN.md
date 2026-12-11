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

- 阴影 pass 的 GPU 剔除（继续 CPU `CullShadowCasters` + 逐实例 UBO）。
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

## 七、开放项

1. **视锥平面来源**：CPU 每帧算 6 个平面上传 96B，还是 cull shader 从 `viewProj` 现推。
2. **Descriptor set**：新开 set 3；阴影 pass 的 set 3 绑定要用验证层确认。
3. **SSBO dynamic**：plain SSBO 不走 `eStorageBufferDynamic`；`AsDynamic` 要改。
4. **Compute 管线形状**：`VulkanShader` 怎么表达 compute 入口；`PipelineCache` 怎么建 compute。
5. **Feature fallback**：`multiDrawIndirect` / `drawIndirectFirstInstance` 不支持时，断言还是退回 31 次调用。
6. **`instanceData` 字段**：和 `ObjectUbo` 一样 176B；normalMatrix 注册时算。
7. **场景调整**：arena 已是主场景；后续只按 GPU-driven 需要调内容，不再换场景。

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
