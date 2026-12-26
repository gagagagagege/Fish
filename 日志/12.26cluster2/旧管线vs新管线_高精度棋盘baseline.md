# 旧管线 vs 新管线：高精度棋盘场景 baseline（2026-12-26）

## 配置

| 项 | 旧管线 baseline | 新管线 |
|---|---|---|
| commit | `7259c0c`（cluster 之前，HZB 两阶段 + 阴影 GPU-driven） | `570ef9a`（cluster 剔除 + LOD + task/mesh shader） |
| 目录 | `D:\Fish-baseline`（worktree，仅这次测试用） | `D:\Fish` |
| 场景 | `LayerArena` + `chess_hq`，10,016 实例 / 50 个棋子 mesh | 同左 |
| 网格 | 高精度棋子 11,376–29,696 三角形/个；无 cluster/LOD | 24,930 簇 / 206 LOD（meshoptimizer 离线烘焙） |
| 相机 | `FS_ARENA_MOTION=1` 现有相机巡游脚本（速度 15 m/s，无固定帧步长补丁） | 同左 |
| 其他 | 1600×900，Release，验证层关，无 VSync，4 盏点光全画 | 同左 |
| 构建 | `cmake -S . -B build` + `cmake --build build --config Release` | 已有 Release |

旧管线场景搬运：把当前的 `Playground/src/LayerArena.{h,cpp}` 覆盖到 worktree，把本地
`Playground/assets/models/chess_hq/`（50 个 obj，162 MB）复制进 worktree；旧管线直接走
obj 导入，不需要 `ClusterCook` / `cooked` / 新 shader。旧的 `Playground.cpp` 需要
`FS_SCENE=arena` 才会跑 `LayerArena`（默认是 `LayerArenaPacked`）。

## 采样

每个版本 60 秒 × 3 次，Release，`WM_CLOSE` 正常退出，Release 跑完诊断落在各自
`out/diagnostics/<runId>/`。全程无其他 GPU 进程。

- 旧管线：`20261226-012609-99cd`、`20261226-012711-71da`、`20261226-012813-8738`
  （计入帧数 617 / 590 / 585）
- 新管线：`20261226-013253-3ce9`、`20261226-013355-787c`、`20261226-013457-eb3d`
  （计入帧数 2,145 / 2,097 / 2,119）

作废数据：`20261226-012915-c9df`、`20261226-013017-f3bc`、`20261226-013119-c049`
（另一个会话同时跑 Playground 占用 GPU，`gpu_shadow` 出现 55–101 ms 尖峰；重跑后
>40 ms 帧数 = 0）。

旧管线帧时约 88 ms（~11 FPS），新管线约 26 ms（~38 FPS）；60 秒内两边都按 15 m/s
走了约 900 m 的同一条巡游路径，但新管线采样帧数约为旧管线的 3.5 倍，分位数按帧加权。

## 结果（3 次运行各自 p50 再取中位数）

| 指标（ms） | 旧管线 `7259c0c` | 新管线 `570ef9a` | 变化 |
|---|---:|---:|---:|
| 帧时 `wallInterval` | 87.872 | 26.128 | -61.744（-70.3%） |
| GPU `gpuTotal` | **87.853** | **25.947** | **-61.906（-70.5%）** |
| ├ 阴影段 `gpu_shadow` | **53.161** | **15.248** | **-37.912（-71.3%）** |
| ├ 主 pass 预 pass `gpu_main_prepass` | 22.051 | 3.758 | -18.293（-83.0%） |
| ├ HZB build `gpu_hzb_build` | 0.033 | 0.037 | +0.004 |
| ├ HZB 阶段 2 `gpu_main_phase2` | 0.011 | 0.002 | -0.009 |
| ├ 主 pass `gpu_main_pass` | 12.392 | 4.705 | -7.687（-62.0%） |
| └ 后处理 `gpu_post` | 0.091 | 0.098 | +0.007 |
| CPU 录制 `record` | 0.282 | 0.202 | -0.080（-28.4%） |

p95（3 次运行的 p95 中位数）：

| 指标（ms） | 旧管线 | 新管线 |
|---|---:|---:|
| `wallInterval` | 93.761 | 34.657 |
| `gpuTotal` | 93.580 | 34.579 |
| `gpu_shadow` | 55.564 | 29.070 |
| `gpu_main_prepass` | 25.866 | 4.325 |
| `gpu_main_pass` | 16.142 | 6.000 |
| `record` | 0.355 | 0.335 |

计数（p50；两条管线的硬件计数器口径不同，只作参考）：

| 指标 | 旧管线 | 新管线 |
|---|---:|---:|
| `drawn_shadow` | 1,431 | 1,431 |
| `drawn_main` | 53 | 1 |
| `shadow_cull_visible / culled`（27 view） | 16,396 / 253,900 | 16,379 / 253,918 |
| `hzb_phase1_visible / phase1_culled / phase2_culled` | 7,094 / 2,922 / 3,154 | 7,083 / 2,933 / 3,144 |
| `barriers` | 56 | 63 |
| `pipeline_binds` / `descriptor_binds` | 14 / 25 | 10 / 27 |
| `cs_invocations` | 992,512 | 972,288 |

- 新管线 `input_vertices` / `vs_invocations` 的 CSV 列为 0，是 mesh shader 路径不填旧的
  输入装配计数器，不代表没画几何，不能和旧管线直接比。
- `drawn_main` 53 → 1 是间接绘制/批处理口径变化，同样不能当几何量减少。
- 新管线 `hitchCount` 173–336（阈值 33 ms，p95 34.7 ms，没有 >40 ms 的帧），旧管线
  hitchCount 617/590/584（三轮帧数 617/590/585，第三轮 1 帧 ≤33 ms）；要降 hitch 还需要继续压阴影或降低分辨率。

## 结论

- 高精度 10k 实例巡游场景下，新管线整体 GPU 从 87.85 ms 降到 25.95 ms（-70.5%）。
- 收益大头在阴影 pass：53.16 → 15.25 ms（-37.9 ms），来自 cluster/LOD 与 task/mesh
  剔除减少提交的几何；主 pass 预 pass 从 22.05 → 3.76 ms，主 pass 12.39 → 4.71 ms。
- 对照基线时注意旧管线没有 LOD，会把每颗棋子的 1–3 万三角形在 27 个阴影 view 里反复画；
  这就是旧管线 1.6B 顶点/帧、54 ms 阴影的来源。
- 旧管线 worktree 保留在 `D:\Fish-baseline`；确认不需要复测后可用
  `git worktree remove D:\Fish-baseline --force` 删除。

## 采样口径提醒（与另一个会话对齐发现）

- 上面的 15.25 ms `gpu_shadow` 是**相机巡游**（`FS_ARENA_MOTION=1`）下的中位数。
  同一份当前管线代码在**静态默认机位**下，`gpu_shadow` 约 61.4 ms（级联 1/2 分别
  18.1 / 34.9 ms，4 盏点光约 7.6 ms），整帧 62.1 ms；此时 `main_instances` 恒为 233
  （HZB 遮挡后），而阴影可见 instance-view 对 17,630 个，绝大多数不在主相机可见列表里。
- 怀疑原因：`shadow_task.slang` 用 `lodState[id]` 选 LOD，但主相机不可见实例的
  `lodState` 可能停在初始 0（LOD0 最精细），导致固定机位/遮挡重时阴影画最高精度。
  同一巡游 run 内也吻合：第 60 帧 main 198 时 shadow 27.8 ms，后段 main ≈4000 时降到
  10–15 ms。后续阴影选级修复后需要复测本表的新管线列。

## 12-26 后续阴影优化更新（在 `570ef9a` 之后）

本表新管线列是 `570ef9a` 的巡游数据；之后当天又合入 4 个提交：

- `a516257` 阴影段 GPU 时间戳细分（新增 `gpu_shadow_compute_ns`、`gpu_shadow_cascade0..2_ns`、`gpu_shadow_point0..3_ns`）
- `63e8509` 修 LOD0 选级：全部实例每帧选级写 `lodState`
- `611f0a2` 点光静态阴影缓存（LOD 偏差 ≥2 整灯重画）
- `0749337` 级联阴影 HZB 遮挡剔除（实例级，相机移动时关闭）

新数据（Release，25 秒 ×3，p50 中位数）：

| 指标（ms） | 固定默认机位 改前 | 固定默认机位 最终 | 巡游 改前(单次) | 巡游 最终(单次) |
|---|---:|---:|---:|---:|
| `gpuTotal` | 62.058 | **8.176** | 33.368 | **15.308** |
| `gpu_shadow` | 61.381 | **7.496** | 27.467 | **8.831** |
| 级联 1 | 18.110 | 2.882 | 6.907 | 2.545 |
| 级联 2 | 34.835 | 4.126 | 12.499 | 5.964 |
| 点光 0–3 合计 | 7.545 | 0.000 | 6.913 | 0.000 |

- 阴影 pass 簇剔除（第 ② 步）试过多种变体，固定机位和巡游都是净变慢，没有合入；阴影剔除仍是 instance 粒度。
- 5 个机位截图 MD5 与优化前逐字节一致，Debug 验证层 0 条。
