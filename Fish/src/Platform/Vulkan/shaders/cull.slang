// 视锥剔除:一线程一 (view, 实例)。
//
// dispatch 是二维的:x = 实例表 / 64,y = view 编号。一个 64 线程组属于同一个 view,
// 组内 warp 沿实例表连续,实例表按 meshId 排好序,所以大多一个 warp 全落在同一个
// mesh 里;跨 mesh 边界或可见性不一致时回退到逐线程原子加。
//
// 每个 view 的输出按 view 分区:
//   meshCounts[view * meshCount + meshId]
//   visibleIds [view * instanceCount + meshCullInfo[meshId].base + slot]
// 主 pass 用 viewCount = 1(只有 view 0);阴影用 3 + 6 * 点光数 个 view。

struct InstanceBounds {
    float4 min;   // w = castsShadow ? 1.0 : 0.0
    float4 max;
};

struct MeshCullInfo {
    uint base;
    uint indexCount;
    uint firstIndex;
    int  vertexOffset;
};

struct ViewPlanes {
    float4 planes[6];       // 朝向视锥内部的单位法线 + 偏移:inside: dot(n, p) + w >= 0
};

// 27 个阴影 view(3 级联 + 4 灯 x 6 面)+ 主 pass 的 1 个。
static const uint k_MaxCullViews = 28;

struct GpuFrameCullUbo {
    ViewPlanes views[k_MaxCullViews];   // 2688
    uint   instanceCount;               // 2688:本帧实例总数
    uint   meshCount;                   // 2692:mesh 总数
    uint   viewCount;                   // 2696:本帧有效 view 数
    uint   castersOnly;                 // 2700:非 0 时只放行 castsShadow 实例
};

[[vk::binding(1, 3)]] StructuredBuffer<InstanceBounds> bounds;
[[vk::binding(2, 3)]] StructuredBuffer<uint> instanceMesh;
[[vk::binding(3, 3)]] StructuredBuffer<MeshCullInfo> meshCullInfo;
[[vk::binding(4, 3)]] RWStructuredBuffer<uint> meshCounts;
[[vk::binding(5, 3)]] RWStructuredBuffer<uint> visibleIds;
[[vk::binding(7, 3)]] ConstantBuffer<GpuFrameCullUbo> frameUbo;

bool IsVisible(uint id, uint view) {
    const InstanceBounds b = bounds[id];
    const float3 center = (b.min.xyz + b.max.xyz) * 0.5;
    const float3 extent = (b.max.xyz - b.min.xyz) * 0.5;

    for (int p = 0; p < 6; ++p) {
        const float4 pl = frameUbo.views[view].planes[p];
        const float dist = dot(pl.xyz, center) + pl.w;
        const float radius = abs(pl.x) * extent.x
                           + abs(pl.y) * extent.y
                           + abs(pl.z) * extent.z;
        // 中心距离 + 半长投影仍小于 0:整个盒子在该平面外侧。
        if (dist + radius < 0.0)
            return false;
    }
    return true;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void compMain(uint3 id3 : SV_DispatchThreadID) {
    const uint id = id3.x;
    const uint view = id3.y;
    if (id >= frameUbo.instanceCount || view >= frameUbo.viewCount)
        return;

    if (frameUbo.castersOnly != 0 && bounds[id].min.w < 0.5)
        return;

    const uint meshId = instanceMesh[id];
    const bool visible = IsVisible(id, view);
    const uint countBase = view * frameUbo.meshCount;
    const uint listBase = view * frameUbo.instanceCount;

    // 跨 mesh 的边界 warp:逐线程原子加,槽位顺序不确定但无妨。
    if (!WaveActiveAllEqual(meshId)) {
        if (!visible)
            return;
        uint slot;
        InterlockedAdd(meshCounts[countBase + meshId], 1u, slot);
        visibleIds[listBase + meshCullInfo[meshId].base + slot] = id;
        return;
    }

    // 整条活跃 warp 同一个 mesh:聚合后再发一次原子加。
    const uint visibleCount = WaveActiveSum(visible ? 1u : 0u);
    if (visibleCount == 0)
        return;

    uint warpBase = 0;
    if (WaveGetLaneIndex() == 0)
        InterlockedAdd(meshCounts[countBase + meshId], visibleCount, warpBase);
    warpBase = WaveReadLaneAt(warpBase, 0);

    if (visible) {
        const uint localSlot = WavePrefixSum(visible ? 1u : 0u);
        visibleIds[listBase + meshCullInfo[meshId].base + warpBase + localSlot] = id;
    }
}
