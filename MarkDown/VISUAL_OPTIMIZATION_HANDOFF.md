# 画面优化 — 剩余项交接

> 2026-12-14 建立，给明天继续做。
> 工作区状态：第 1–3 项已改（`lit.slang` + `lit.spv`，未提交）；第 4–8 项和点光源未动。
> 协作规则：`CLAUDE.md` 第二节——每项先确认改动内容（文件、行为、参数、预期变化），确认后再动代码。

## 一、已完成（工作区，未提交）

| # | 项 | 位置 | 最终值 |
|---|---|---|---|
| 1 | 环境光方向化 | `lit.slang:237-241` | `hemi = saturate(N.y * 0.5 + 0.5)`；权重 `lerp(0.25, 1.0, hemi)` |
| 2 | 环境镜面项 | `lit.slang:242-243` | `envSpecular = F0 * ambientColor` |
| 3 | 距离雾 | `lit.slang:244-249` | 灰白 `0.8`；终点 250 m；三次方 `fog * fog * fog` |

- 第 2 项在当前场景几乎不可见：两张材质 `metallic = 0`（`LayerArena.cpp:43`、`:52`），电介质 `F0 = 0.04`，只加 `0.004`。
- 第 3 项的雾终点已和阴影 far 解耦：`SetShadowSplits` 仍是 `0.1 / 16 / 48 / 220`（`LayerArena.cpp:62`）。
- `LayerArena.cpp:278` 的清屏色已恢复 `(0.10, 0.11, 0.14)`，与 HEAD 无差异。
- 验证：构建通过；窗口正常关闭 exit 0；stderr 0 字节。

## 二、剩余项总表

| # | 项 | 工作量 | 主要坐标 | 需要先定 |
|---|---|---|---|---|
| 4 | 曝光/EV | 小 | `post_tonemap.slang`、`VulkanFrameData.h`、`VulkanRendererAPI.cpp` | EV 还是线性系数；初始值；值从哪来 |
| 5 | 阴影核 | 小 | `lit.slang:70-121` | 近档核的覆盖范围和偏移 |
| 6 | 各向异性过滤 | 已完成 | `VulkanTexture.cpp:96-97` | 只差目视 A/B |
| 7 | Bloom | 大 | 后处理链 | 阈值、强度、级数、是否半分辨率 |
| 8 | MSAA 4x | 大 | 主 pass 附件和管线 | 采样数；FXAA 去留 |
| — | 点光源 + cube 阴影 | 大 | `POINT_LIGHT_HANDOFF.md` | 5 个未定项，见第八节 |

## 三、第 4 项：曝光/EV

### 现状

`post_tonemap.slang` 直接对 HDR 做固定 ACES：

```hlsl
return float4(LinearToSrgb(ACESFilm(hdr)), 1.0);
```

没有曝光系数，整体亮度只能靠改光源、环境色或雾色。

### 要改的坐标

| 位置 | 现状 | 改动 |
|---|---|---|
| `VulkanFrameData.h:78-84` | `PostPushConstants { frameSlot, invWidth, invHeight }`，`static_assert == 12` | 加 `float exposure = 1.0f;`，断言改 16 |
| `post_tonemap.slang:7-12` | 同名结构，12 B | 加 `float exposure;` |
| `post_tonemap.slang:43-47` | `ACESFilm(hdr)` | 改成 `ACESFilm(hdr * pc.exposure)` |
| `VulkanRendererAPI.cpp:719-725` | range size 用 `sizeof(PostPushConstants)` | 自动变 16，不用手改 |
| `VulkanRendererAPI.cpp:1412-1417` | 填 `postPush` | 加 `.exposure = ...` |
| `post_fxaa.slang:4-9` | 同一结构的 12 B 副本 | 加字段保持同步，或留 12 B（range 16 B 可以大于 shader 块） |

### 数字

ACES 是非线性的。以当前场景的三个典型值算：

| 输入线性值 | EV 0（x1） | EV +1（x2） | EV -1（x0.5） |
|---|---|---|---|
| 雾色 0.8 | 225/255 | 242/255 | 194/255 |
| 纯白 1.0 | 231/255 | 245/255 | 206/255 |
| 背景 0.10 | 99/255 | 149/255 | 59/255 |

曝光乘在整个 HDR 图上，雾、天空、几何一起变。它不能修雾和背景的色差，只能整体平移亮度。

### 要先定

1. EV 还是线性系数。建议 EV，CPU 端 `exp2(ev)` 后 push 线性值。
2. 初始值。建议 EV 0，保持当前画面。
3. 值从哪来：
   - 写死常量：改值要重编 C++；
   - `Renderer::SetExposure(float ev)` + `SceneData` 字段：运行期可改；
   - ImGui 滑块：现在还没有 ImGui。

代价：每像素一次乘法，push constant 多 4 B，无纹理采样。

## 四、第 5 项：阴影核

### 现状（`lit.slang`）

| 档 | 函数 | 采样 |
|---|---|---|
| 近 | `PCF_Nearest5x5`（`:70`） | nearest 5×5，25 次比较 |
| 中 | `PCF_Linear3x3`（`:85`） | linear 3×3，4 次 tap |
| 远 | `PCF_Linear2x2`（`:97`） | linear 1 次 tap |

`EvaluateCascade`（`:103`）按级联选函数。

### 建议改法

近档从 25 次 nearest 降到 4 次 linear tap，采样数约降到 1/6。4 次 bilinear 的实际覆盖范围由偏移决定，先在 4×4 到 6×6 之间试。

### 要先定

- 近档覆盖范围：4×4 还是 6×6。
- 4 个 tap 的偏移量。
- 中档、远档是否一起改。当前中档已经是 4 次 linear，远档 1 次，先不动。

### 验证

A/B 截图看三样：阴影边缘的软硬、acne、接触阴影是否变淡。近档采样数下降可能让细阴影变软。

## 五、第 6 项：各向异性过滤（已实现）

代码已经是开的，不需要改：

- `VulkanTexture.cpp:96-97`：`anisotropyEnable = vk::True`，`maxAnisotropy = properties.limits.maxSamplerAnisotropy`。
- `VulkanContext.cpp:117`：设备选择时检查 `samplerAnisotropy`。
- `VulkanContext.cpp:170`：创建 device 时打开 `samplerAnisotropy`。

剩下只有验证：

- 地面 UV 乘 100 平铺（`LayerArena.cpp` 的棋盘格），看掠射角是否比关掉时清楚。
- 当前每张纹理各带一个 sampler（`VulkanTexture.cpp:81`），500 张法线贴图就是 500 个 sampler。若要省槽位，可以让同参数纹理共享 sampler，但这是接口改动，原清单标注为「只在槽快满时才有意义」。
- 这一项不用动代码；要做 A/B 的话，临时把 `anisotropyEnable` 改成 `vk::False` 跑一次，再改回来。

## 六、第 7 项：Bloom

### 现状

主 pass 写 16F：`m_PostImages[frameSlot]`（`VulkanRendererAPI.cpp:1211-1249`）。
后处理顺序：

1. `PostTonemap`：采样 16F（binding 5），ACES + sRGB，写 `m_PostLdrImages`（UNORM，binding 6）。
2. `PostFxaa`：采样 UNORM（binding 6），写交换链。

没有 Bloom。

### 插入点

Bloom 要放在 tonemap 之前，输入是主 pass 的 16F 图：

```
主 pass (16F) -> bright pass -> downsample/blur 链 -> composite -> tonemap -> FXAA
```

关键坐标：

| 位置 | 内容 |
|---|---|
| `VulkanRendererAPI.cpp:334-375` | `CreatePostImages`：16F 主图和 UNORM LDR 图 |
| `VulkanRendererAPI.cpp:377-408` | `WritePostDescriptors`：post 图的描述符写入 |
| `VulkanRendererAPI.cpp:1355-1428` | tonemap pass：transition、attachment、pipeline、draw |
| `VulkanRendererAPI.cpp:1397-1405` | tonemap 的 `PipelineDesc` |
| `VulkanRendererAPI.cpp:1428-1485` | FXAA pass |

### 需要新增

- 一张 16F 的 bloom 链（降采样到 1/2、1/4、1/8、1/16、1/32），每个帧槽一份；或者半分辨率起步。
- bright pass、downsample/blur、composite 三个（或合并成两个）shader。
- 新的描述符 binding（bloom 链的读写）和 pipeline。
- composite 需要一个输出 16F 图，不能直接原地读写主图；可以是第二张 16F，或者把 composite 合并进 tonemap 的输入。

### 要先定

- 阈值和 knee。**雾色现在是 0.8，阈值必须高于 0.8，否则整个远景都会发光。建议 1.0。**
- 强度（composite 时乘多少）。
- 级数：5 级（1/2 到 1/32）还是更少。
- 模糊核：分离式高斯，还是 4 次 dual-filter 降采样。
- 是否半分辨率起步。

代价：原清单估算 5 档链读写约 30 MB/帧，是这几项里最大的。先做最小版（阈值 + 2 级 + 一个 composite），确认画面再加级数。

## 七、第 8 项：MSAA

### 现状

- `PipelineDesc::samples` 默认 `e1`（`VulkanPipelineCache.h:53`），管线创建时使用（`VulkanPipelineCache.cpp:153`）。
- 主 pass 的 `PipelineDesc`（`VulkanRendererAPI.cpp:1304-1311`）没有设 `samples`，即 1x。
- 主 pass 颜色附件是 `m_PostImages` 的 16F（`:1230-1249`），深度附件是交换链深度，都是 1x。
- 阴影 pass 也是 1x（`:1091`）。
- 后处理两个 pass 都是全屏 1x。

### 改法

只让主 pass 走 MSAA：

1. 建 4x 的颜色和深度图（每帧槽一份，或每交换链图一份）。
2. 主 pass 的 `PipelineDesc` 设 `samples = e4`，附件指向 4x 图。
3. 用 dynamic rendering 的 resolve：`RenderingAttachmentInfo` 设 `resolveImageView = postHdr`，`resolveMode = eAverage`。
4. 阴影 pass 保持 1x；后处理保持 1x。
5. 4x 深度不参与后处理；HZB 以后要的是 1x 深度，如果要深度 resolve，另开一张 1x 深度。

### 要先定

- 采样数：4x 最稳；2x 省内存，8x 收益小。
- FXAA 去留：MSAA 4x 后再 FXAA 可能过度平滑；可以做成开关 A/B。
- 4x 深度的用途：只做 resolve，还是留给以后 HZB。

### 代价

- 颜色：1600x900 x 8 B x 4 ≈ 46 MB。
- 深度：D32 x 4 ≈ 23 MB。
- 一次 resolve。
- `samples` 进 `PipelineDesc` 的相等比较，主 pass 管线会重建一次。

## 八、点光源 + cube 阴影（暂缓）

完整设计在 `MarkDown/POINT_LIGHT_HANDOFF.md`（2026-12-11，234 行）。这里只列还没定的部分：

| 项 | 状态 | 选项 |
|---|---|---|
| 点光上限 | 未定 | 32（UBO 1,328 B）/ 8 / 4 |
| 投影范围 | 未定 | 全部灯投影，还是 `shadowSlot` 只让前 N 盏 |
| cube 分辨率 | 未定 | 512 / 1024 |
| 深度存法 | 未定 | 线性距离写 `SV_Depth`（关 early-Z），还是存投影 z 自己投影 |
| 场景灯数与摆位 | 未定 | 位置、颜色、半径 |

已定的部分：数据追加到 `LightCascadeUbo` 尾部；`PointLight` 字段 `position / color / radius`；强度单位 1 m 处等于同色方向光；含 cube 阴影；方向光保留。

实现顺序是那份文档第四节的第 0–8 步。第 0 步（量 arena 的 Release baseline）还没做，动手前先补。

## 九、建议顺序

1. 第 4 项曝光：小，做完后面调 Bloom/雾的亮度有旋钮。
2. 第 5 项阴影核：shader-only，A/B 直接。
3. 第 6 项各向异性：只做目视 A/B，不改代码。
4. 第 7 项 Bloom：先最小版（阈值 + 2 级 + composite），再决定加不加级数。
5. 第 8 项 MSAA：改动最大，放在最后。
6. 点光源：等前面收完或单独排。

## 十、验证与命令

构建与运行：

```bash
cmake --build build --config Debug
./build/bin/DEBUG/Playground.exe      # 工作目录必须是仓库根
```

shader 重编：

```bash
cd Fish/src/Platform/Vulkan/shaders
D:/Vulkan_SDK/Bin/slangc.exe post_tonemap.slang -target spirv -profile spirv_1_4 -emit-spirv-directly -o post_tonemap.spv
```

`compile.bat` 里有 `lit / post_tonemap / post_fxaa / batch / texture / flat_color`，**没有 `shadow.slang`**；改阴影 shader 要手动编。

验证要求：

1. 构建 0 错误 0 警告。
2. 跑十几秒，验证层 0 输出。
3. 退出用 `WM_CLOSE`，不能用 `taskkill /F`。
4. 画面必须真人开窗确认；没看的路径要单独列出来。
5. Debug 数字不能做 A/B。
