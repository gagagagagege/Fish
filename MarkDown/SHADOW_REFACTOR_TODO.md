# 阴影重构 —— 设计定稿与实现记录

> 2026-12-02 定稿并实现。对应 PLAN 画面 7 天清单的阴影项。
> 状态：已实现，构建通过，验证层 0 条。

## 一、锁定的决定

| 项 | 决定 |
|---|---|
| 覆盖方式 | CSM 跟随主相机，渲染器内部拟合 |
| 分界距离 | 近 0.1–8 / 中 8–24 / 远 24–60 m；**应用层可配** |
| 分辨率 | 2048² / 2048² / 1024²；**写死在渲染器**（比初版 2048/1024/512 高，接缝才消掉） |
| 阴影图 | 三张独立 `Image`，D32_SFLOAT |
| 采样器 | 两个比较采样器：nearest、linear；都 ClampToBorder、白色边界、LessOrEqual |
| PCF 近 | nearest 5×5，25 次 tap |
| PCF 中 | linear 3×3，4 次 tap |
| PCF 远 | linear 2×2，1 次 tap |
| 级联选择 | 片元视深 `clipPos.w`，分界 8 / 24 |
| 级联边界 | 每档最后 10% 做过渡带，`smoothstep`，两档各做一次完整 PCF |
| 法线偏移 | 公式保留，**当前 k=0 不启用**；`c = clamp(dot(N,L), 0.2, 1.0)`，epsilon `1e-5`。封闭几何靠背面深度压 acne，偏移只会造成接触间隙 |
| 法线来源 | Lambert 和法线偏移都用 `ddx/ddy` 得到的几何面法线；平滑法线只用来给面法线定朝向 |
| 剔除 | 渲染器内部；世界 AABB 对三档光锥；开关暂未做 |
| 2D 路径 | 遇到就删，不迁移 |

## 二、描述符布局

### Set 0（不变）

binding 0：`ObjectUbo`，`eUniformBufferDynamic`，逐物体，160B。

### Set 1（全局表，update-after-bind）

| binding | 类型 | 内容 |
|---|---|---|
| 0 | sampled image 数组 | `textures[]` |
| 1 | sampler 数组 | `samplers[]` |
| 2 | sampled image 数组，count = 3 | `shadowMaps[3]` |
| 3 | comparison sampler | `shadowSamplerNearest` |
| 4 | comparison sampler | `shadowSamplerLinear` |

### Set 2（新增，每帧一个，dynamic）

| binding | 内容 | 大小 |
|---|---|---|
| 0 | `MainCameraUbo { mat4 viewProj; }` | 64B |
| 1 | `LightCascadeUbo` | 288B |

`LightCascadeUbo`：

```
mat4  cascadeVP[3];     // 192
vec4  splits;           // near, split0, split1, far
vec4  texelSizes;       // 三档纹素世界尺寸
vec4  invResolutions;   // 1 / 分辨率,PCF 的 uv 偏移用
vec4  lightDirection;   // xyz = 传播方向
vec4  lightColor;
vec4  ambientColor;
```

两个 UBO 都是 `eUniformBufferDynamic`（`AsDynamic` 不改），绑定时传 `{0, 0}`。

### Push constant

只剩阴影 pass 的 4B：

```hlsl
struct PushConstants { uint cascadeIndex; };
```

主 pass 不推。

## 三、每帧流程

1. `Renderer::DrawFrame` 取主相机对象、光参数
2. 渲染器内部用 `mainVP` 求逆，拟合三档：
   - 视锥切片 8 角点
   - 球拟合：球心在切片中轴，半径到最远角点
   - 光相机：`eye = center - L*(radius + 0.1)`，看 `center`
   - 正交：半宽 `radius`，near 0.1，far `2*radius + 0.1`
   - 纹素吸附
   - 输出 3 个 `lightVP` + `radius` + `texelSize` + 6 个平面
3. 写 set 2 的两个 UBO
4. 剔除：每个投影实例的世界 AABB 对三档光锥，产出 3 个下标列表
5. 三个阴影 pass：
   - 各自 transition → 渲染 → ShaderReadOnly
   - 各推 4B `cascadeIndex`
   - 绑 set 2，offset `{0,0}`
   - 遍历该档列表
6. 主 pass：
   - 绑 set 1（三图两采样器）和 set 2
   - 片元选级联、法线偏移、PCF、过渡带混合

## 四、Shader 结构

`lit.slang`：

- VS 从 set 2 binding 0 读主相机 VP
- FS 从 set 2 binding 1 读级联 VP、分界、纹素尺寸、光参数
- `shadowMaps[NonUniformResourceIndex(cascade)]`
- 近/中/远三个 PCF 函数
- 过渡带：`smoothstep` + 两次 PCF

`shadow.slang`：

- 从 set 2 binding 1 读 `cascadeVP[pc.cascadeIndex]`
- 只写深度

## 五、实现顺序

1. set 2 的 descriptor/UBO 脚手架（layout、每帧 buffer、写入）
2. `CreateShadowResources`：三张图 + 两个采样器
3. 级联拟合 + UBO 更新
4. 剔除
5. 三个阴影 pass
6. `shadow.slang`
7. `lit.slang`
8. 2D 路径清理（单独提交）

## 六、实现结果与待办

已落地：

- 级联拟合和剔除在 `RendererAPI` 基类；`ShadowCascadeCamera` 在 `Fish/src/Renderer/`
- 分界由 `Renderer::SetShadowSplits` 写进 `SceneData`
- 三张阴影图 + 两个采样器；set 2 两个 dynamic UBO，`FrameData` 每帧一份
- 阴影 pass 三个 scope；主 pass 从 UBO 读相机/光照/级联
- cube 按缩放坐在地面（场景摆放修正，不是阴影算法）

待办：

1. **每档剔除计数进诊断层**：`culledShadow[3]` / `drawnShadow` 按档拆，做剔除 A/B
2. 2D 死代码清理：`RecordBatches`、`batch.slang`、`DrawBatch`、`CreateVertexBuffer/IndexBuffer`
3. 级联分界处的 warp 割裂未优化：分界线上的 warp 会执行两条路径
4. 法线偏移当前 k=0；遇到薄片/开放网格再启用，并恢复偏移上限
5. 过渡带和分辨率对接缝的贡献没有分开 A/B；接缝是视觉确认通过
