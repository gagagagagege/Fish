# 点光源 + cube 阴影 —— 交接

> 2026-12-11 建立,同日场景收敛后更新。基于分支 `stage4-mesh-import`,
> 当前 `c2c2026`(场景收敛为 1 万棋子的 `LayerArena`)。
> 这份文档记:已确认的决定、代码现状坐标、实现顺序、会撞的坑、验证要求、还没定的事。
> 协作规则以 `CLAUDE.md` 为准。**建立时没有改任何代码**,下面全是分析和坐标。

---

## 一、目标

把 N 盏点光接进 `LayerArena` 场景:按 `1/d²` 衰减、参与 GGX、**带 cube 阴影**。
`LayerField` 已随场景收敛删除;摆灯的位置改到 `LayerArena.cpp` 的构造里。

用户 2026-12-11 明确确认:**这一轮包含 cube 阴影**,不是只做「灯能亮、穿墙」的第一版。

用户的工作方式是「一个一个改动来定」:每提一条改动,先给事实和代价,等他决定,再实现。
接口形状(函数签名、结构体字段)由用户定,实现由你填;实现完再指出这个设计在哪有问题。

---

## 二、已定 / 未定

| 项 | 状态 | 内容 |
|---|---|---|
| 范围 | **已定** | 含 cube 阴影 |
| 方向光 | 已定 | 保留,不动 |
| 数据落点 | 提出、未否决 | 追加到 `LightCascadeUbo` 尾部,不开 SSBO、不加 binding |
| `PointLight` 字段 | 提出、未否决 | `position` / `color` / `radius`;`far = radius` |
| 强度单位 | 提出、未否决 | 1 m 处 = 同色方向光;场景颜色值 6–20 |
| 点光上限 | **未定** | 32(UBO 1,328 B)还是 8 / 4 |
| 投影范围 | **未定** | 全部灯投影,还是加 `shadowSlot` 只让前 N 盏 |
| cube 分辨率 | **未定** | 512 / 1024 |
| 深度存法 | **未定** | 线性距离写 `SV_Depth`,还是存投影 z 在采样时自己投影 |
| 场景灯数与摆位 | **未定** | 位置、颜色、半径 |

开工前先把「未定」里前两条问掉,它们决定 `PointLight` 结构体和 UBO 的最终形状。

---

## 三、现状坐标

### 3.1 光照链路(方向光)

| 环节 | 位置 | 现状 |
|---|---|---|
| 光源结构 | `Fish/src/Renderer/Light.h:8-13` | `direction` / `color`(强度已乘进)/ `ambient` |
| CPU 存放 | `Fish/src/Renderer/Renderer.h:80` | `SceneData::CurrentLight`,跨帧保留 |
| 设置 | `Renderer.cpp:69-72` | `SetLight(const Light&)`,整份替换 |
| 级联拟合用方向 | `Renderer.cpp:118-120` | `CurrentLight.direction` |
| 传后端 | `Renderer.cpp:123-124` | `RendererAPI::DrawFrame(..., const Light& light, ...)` |
| 参数声明 | `RendererAPI.h:96-110`、`VulkanRendererAPI.h:39-44` | 基类有空实现 |
| 每帧填 UBO | `VulkanRendererAPI.cpp:1061-1074` | 写 `lightDirection`(w=0)、`lightColor`(w=1)、`ambientColor`(w=1) |
| UBO 定义 | `VulkanFrameData.h:57-67` | `LightCascadeUbo`,288 B |
| 每帧 memcpy | `VulkanFrameData.cpp:116-119` | host-visible + coherent(`:37-40`) |
| 着色 | `lit.slang:25-34` 声明,`:173` 取 L,`:235` radiance,`:237` ambient | 单方向光 |

`LightCascadeUbo` 偏移表:0 `cascadeVP[3]`(192 B)、192 `splits`、208 `texelSizes`、224 `invResolutions`、240 `lightDirection`、256 `lightColor`、272 `ambientColor`,共 288 B。

### 3.2 阴影链路(方向光,三档级联)

| 环节 | 位置 | 现状 |
|---|---|---|
| 资源 | `VulkanRendererAPI.cpp:258-303` | 三张 `Image`,D32_SFLOAT,2048²/2048²/1024²(`ShadowCascadeCamera.h:13`) |
| 采样器 | `VulkanRendererAPI.cpp:270-302` | 两个比较采样器,`ClampToBorder` + 白色边界 + `LessOrEqual` |
| 描述符 | `VulkanDescriptorAllocator.h:27-29` | set 1 binding 2 = `shadowMaps[3]`,3/4 = 两个比较采样器 |
| CPU 剔除 | `RendererAPI.cpp:39-87` | 世界 AABB 对三档光锥,产出 3 个下标列表 |
| 阴影 pass | `VulkanRendererAPI.cpp:1087-1190` | 三档各一次 `beginRendering`,逐实例 push UBO + `drawIndexed`,正面剔除(`:1108`) |
| 采样 | `lit.slang:70-121` | 近档 nearest 5×5、中档 linear 3×3、远档 1 次 |
| 阴影 shader | `shadow.slang` | 34 行,只读 `cascadeVP[pc.cascadeIndex]`,空片元 |

### 3.3 描述符与对齐

- layout 从 SPIR-V 反射生成:`VulkanDescriptorAllocator.cpp:23-75`(收集 binding)+ `:77-127`(建 layout)。新加 binding 不用手写 layout。
- `AsDynamic`(`VulkanDescriptorAllocator.cpp:12-18`)把**所有** `StorageBuffer` 改成 `eStorageBufferDynamic`。走 SSBO 的话,set 2 的绑定 offset 数组要从 2 个变 3 个(`VulkanRendererAPI.cpp:1081`),而且 `DescriptorAllocator` 现在没有写 SSBO 的接口(只有 `writeUniformBuffer` / `writeSampledImages` / `writeSamplers`,`VulkanDescriptorAllocator.h:70-75`)。
- `AddShaderBindings` 只比 set/binding/type 和数组长度,**不比 block 大小**(`VulkanDescriptorAllocator.cpp:23-75`)。host 和 shader 结构体错开是查不出来的,靠 `VulkanFrameData.h:38-46` 的 `static_assert(offsetof...)`。
- `LightCascadeUbo` 是 std140:C++ 侧 `glm::vec3` 12 B / 对齐 4,shader 侧 16 B / 对齐 16;数组元素步长要向上取整到 16 的倍数。点光用两个 `vec4`(32 B)最稳。
- push constant range 只有 **12 B**(`VulkanRendererAPI.cpp:718-727`,按 `PostPushConstants` 登记)。每面一个 mat4(64 B)塞不下,要么扩 range,要么把面 VP 放进 UBO 用索引选。
- `compile.bat` **没有** `shadow.slang` 那一行。改 `shadow.slang` 要手动编 spv,或者先把这行补进 bat。

### 3.4 cube 相关缺口

- `ShadowMapDesc` 已有 `layerCount`(`VulkanImageDesc.h:37-42`),但没有 cube 标志。
- `Image::create`(`VulkanImage.cpp:88-116`)不设 `VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT`。
- `Image::createView`(`VulkanImage.cpp:140-151`)固定 `e2D`,参数只有 `levelCount/layerCount`,**没有 `baseArrayLayer`**。`VulkanImage.h:30` 的 TODO 已经写了「按层指定 base/levelCount,等阴影 pass 接进来再做」。
- `Image` 只存一个 `m_view`。cube 需要「采样用的 cube view + 6 个渲染用的面 view」,要么在 `VulkanRendererAPI` 另存 6 个 view,要么扩展 `Image`。
- `Image` 的移动构造是手写成员列表(`VulkanImage.h:58-80`),给 `Image` 加成员必须同步改这里。

### 3.5 场景数字与 baseline

原来的 baseline 是在 `LayerField`(9,900 实例)上量的,场景已删。`LayerArena` 的现状:

| 项 | 值 |
|---|---|
| 提交实例 | 10,014(10,000 棋子 + 9 内墙 + 4 外墙 + 1 地面) |
| mesh / 贴图 | 52 / 2 张(64² + 1×1) |
| 棋子几何 | 平均 1,788 顶点 / 1,159 三角形 |
| 主 pass 三角形 | 约 1,160 万/帧 |
| 阴影分界 | 0.1 / 16 / 48 / 220 |

**Arena 的 Release baseline 还没量。** 做点光之前先按现有 `baseline/BASELINE.md` 的格式量一份
(draw、描述符绑定、CPU 录制、GPU、帧时、阴影 draw),否则第 4 步没有可比的起点。

cube 阴影的估算(按 arena 的 3.9 m 格子重算):

| 项 | 数字 |
|---|---|
| 1024² cube 深度纹素 | 629 万/盏(现有三档合计 944 万) |
| 1024² cube 显存 | 25.2 MB/盏(32 位深度) |
| 512² cube 显存 | 6.3 MB/盏 |
| 15 m 半径内实例 | 约 36 个(3.9 m 网格,非墙格占 76.9%) |
| 每盏 draw | 约 36 × 6 ≈ 216 |
| 6 盏额外 draw | 约 1,300;绝对量比 field 少,但每盏 6 次 pass 的 CPU 录制仍是主要代价 |

---

## 四、实现顺序

每一步都能单独编译、单独验证。**接口签名等用户给**,下面只写要动的位置和验收标准。

### 第 0 步:量 arena baseline

- Release 构建;按 `baseline/BASELINE.md` 的格式记录 draw、描述符绑定、CPU 录制、GPU、帧时、阴影 draw。
- 验收:有一组点光改动前可比的数字;没有数字就不做 A/B。

### 第 1 步:`PointLight` 类型 + 登记接口

- `Fish/src/Renderer/Light.h`:加 `PointLight`(字段以上面「未否决」的版本为准)。
- `Fish/src/Renderer/Renderer.h`:加 `static void SetPointLights(...)`;`SceneData` 加容器。
- `Fish/src/Renderer/Renderer.cpp`:实现,截断到上限并 `FS_CORE_WARN` 一次。
- 验收:构建通过;场景还没有灯。

### 第 2 步:参数透传

- `RendererAPI.h:96-110`、`VulkanRendererAPI.h:39-44`、`VulkanRendererAPI.cpp:883` 的 `DrawFrame` 加参数。
- `Renderer.cpp:123` 传入。
- 验收:构建通过,行为不变。

### 第 3 步:UBO 尾部 + 每帧填

- `VulkanFrameData.h`:加 `k_MaxPointLights`、`PointLightUbo`、`LightCascadeUbo` 尾部字段;改 `static_assert(sizeof...)`,加 `offsetof` 断言。
- `VulkanRendererAPI.cpp:1057-1070`:填 count 和每盏。
- **只追加在末尾**:`shadow.slang` 里那份 288 B 的声明只读前 192 B `cascadeVP`,追加不影响它;一旦改顺序,这个前提就没了。
- 验收:构建通过,画面不变(灯还没进 shader)。

### 第 4 步:lit.slang 循环 + 场景放灯(无阴影版先通)

- `lit.slang`:结构体尾部对齐;方向光之后加逐盏循环。衰减用 `(1 - (d²/r²)²)² / d²`,半径处平滑归零。
- `Playground/src/LayerArena.cpp`:构造里放灯。
- 重编 `lit.spv`。
- 验收:构建通过;灯在墙两面都亮、距离衰减正确;验证层 0;记录新的 `gpuTotal`,和 baseline 对比。

### 第 5 步:`Image` 支持 cube

- `VulkanImageDesc.h` / `VulkanImage.cpp`:cube 标志、`baseArrayLayer` 参数、面 view。
- 同步修改 `VulkanImage.h` 的手写移动构造。
- 验收:构建通过。

### 第 6 步:cube 阴影资源 + 逐灯剔除 + 6 面 pass

- 每盏一盏 cube 图(6 层,D32)、6 个面 view、一个 cube 采样 view。
- 新比较采样器:`ClampToEdge`。**现有两个是 `ClampToBorder`,Vulkan 不允许 cube 采样用它。**
- cube 图约束:宽 == 高,层数是 6 的倍数,建图带 `CUBE_COMPATIBLE`。
- 面 VP:6 个 90° 透视,`near = 0.1`,`far = radius`。面朝向用 GL cube 约定(Vulkan 与 GL 的 cube 采样约定一致):
  +X `up(0,-1,0)`、-X `up(0,-1,0)`、+Y `up(0,0,1)`、-Y `up(0,0,-1)`、+Z `up(0,-1,0)`、-Z `up(0,-1,0)`。
- 每面 VP 的落点:push constant 只有 12 B,放不下 mat4。要么扩 range(设备保证 ≥128 B),要么进 UBO 用索引选。
- 深度语义(待用户定):
  - 写 `SV_Depth = length(worldPos - lightPos) / far`。采样时 `ref = 距离/far`。代价是关掉 early-Z。
  - 或存投影 z,采样时在 shader 里选面、自己投影出参考值。
- 逐灯剔除:球-AABB,复用 `RendererAPI.cpp:38-87` 里世界 AABB 的计算。
- 6 面各一次 `beginRendering`;沿用正面剔除。
- 验收:验证层 0;深度图确实被写(临时转一张出来看,或 RenderDoc)。

### 第 7 步:lit.slang 采样 cube

- set 1 新 binding:`TextureCube<float> pointShadowMaps[N]` + 新比较采样器。layout 反射自动生成;`writeSampledImages` 传 cube view 即可。
- 按面内 PCF 起步(1 次或 4 次比较),跨面接缝单独处理。
- 验收:墙背面不再被照亮;接缝和 acne 有截图记录。

### 第 8 步:验证与收尾

- 完整跑 `CLAUDE.md` 第三节「验证要到什么程度」的 1–5 条。
- 更新 `baseline/BASELINE.md` 或另起一节,记新数字。
- 画面部分明确告诉用户「没亲眼看过」,列出没测的路径(见 `CLAUDE.md`)。

---

## 五、会撞的坑

1. **std140 数组步长**:灯结构体必须 32 B 整(两个 `vec4`)。写成 `vec3 position; float radius; vec3 color;` 时 C++ `sizeof` 是 28、std140 步长是 32,第二盏开始全错。
2. **`shadow.slang` 前缀**:只允许在 `LightCascadeUbo` 末尾追加。它声明 288 B 但 descriptor range 会变成 1,328 B,这是合法的(range 可以大于 shader 块)。
3. **`static_assert` 要同步改**:`VulkanFrameData.h:67` 的 288 和新增的 `offsetof`。否则 host 和 shader 错开不报错。
4. **cube 采样器 addressMode**:必须是 `ClampToEdge`;现有 `ClampToBorder` 的 2D 比较采样器不能复用。
5. **push constant range 12 B**:`VulkanRendererAPI.cpp:720-726`。要塞 mat4 必须改这里,而 pipeline layout 是全管线共用的。
6. **`Image` 没有 `baseArrayLayer`**:6 个面 view 要加参数;`Image` 的移动构造要同步。
7. **`AsDynamic`**:如果中途改主意用 SSBO,记住它会自动变成 dynamic,offset 数组和写入接口都要跟着改。
8. **`SV_Depth` 关 early-Z**:深度 pass 的填充率会涨,测的时候拿 shadow pass 的 GPU 时间和现有级联比。
9. **FOV 90° 的面**:`glm::perspective(radians(90), 1, near, far)`。`GLM_FORCE_DEPTH_ZERO_TO_ONE` 已全局开着,和现有阴影相机一致。
10. **`compile.bat` 没有 `shadow.slang`**:改了要手动编,或先补进去。
11. **`FrameData::EnsureUboCapacity(objectPushes)`**(`VulkanRendererAPI.cpp:991-994`):点光 shadow pass 的逐实例数据也在同一个环形缓冲里。现在的 `objectPushes` 是 `items.size() + 三档 shadowLists 之和`;加 cube 阴影后要把每盏投影灯、每个面剔除出的列表也加进去,每个实例一份 ObjectUbo(256 B 对齐)。按 10,014 个实例算,漏算一档就是 MB 级的环缓冲缺口。
12. **验证层**:cube 图的 `layerCount`、view 的 `baseArrayLayer`、采样器 addressMode 都会报具体 VUID,第一次跑就开验证层。

---

## 六、验证清单

按 `CLAUDE.md` 第三节:

1. 构建 0 错误 0 警告。
2. Release 跑十几秒,验证层 0 输出。
3. 证明在干活:8 秒墙钟烧的 CPU 时间 > 墙钟(不是卡在 fence)。
4. 边界事件单独跑:resize、最小化/还原、**`WM_CLOSE` 正常退出**(禁止 `taskkill /F`)。用 `Tools/close_window.ps1`。
5. 验证手段本身要断言:resize 后客户端尺寸确实变了;进程确实是被 `WM_CLOSE` 结束的。
6. 画面不能目视确认时,明确列出哪条路径没看:点光直接光、cube 阴影、接缝、acne 分开列。
7. Debug 构建的数字不能做 A/B(录制约慢 24 倍)。
8. 诊断产物在 `out/diagnostics/<runId>/frames.csv` 和 `summary.json`。

---

## 七、红线(照 `CLAUDE.md`)

- 不用 `git stash` / `stash pop`。
- 不删 `Fish/src/Platform/OpenGL/` 下的东西。
- 不动 `CMakeLists.txt` 里「Vulkan 后端」那段编译定义。
- 不用 `taskkill /F` 验退出。
- 不改 `Fish/vendor/` 下的第三方源码。
- 构建产物在 `build/bin/DEBUG/`,`Playground.exe`,工作目录必须是仓库根。
- 增删 `Fish/src/` 下的文件后必须重跑 `cmake -S . -B build`(`GLOB_RECURSE` 没有 `CONFIGURE_DEPENDS`)。

---

## 八、开工前的两个环境事实

1. **工作树要从 HEAD 建**。`EnterWorktree` 默认从 `origin/main` 拉,而 `origin/main` 停在 `fd67ef4`(3D 最小实现),比当前分支落后很多,里面没有 GGX / 10k 场景 / 阴影。正确做法:
   ```bash
   git worktree add -b <branch> .claude/worktrees/<name> HEAD
   ```
   然后 `EnterWorktree({ path: ... })`。
2. **shader 手动编**:
   ```bash
   D:/Vulkan_SDK/Bin/slangc.exe lit.slang -target spirv -profile spirv_1_4 -emit-spirv-directly -o lit.spv
   ```
   `compile.bat` 末尾有 `pause`,不要直接跑。
