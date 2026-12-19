// 主 pass 视锥剔除:一线程一实例。
//
// 读实例的世界 AABB(32B)和 meshId,对 6 个视锥平面做保守测试;
// 可见实例把"实例表下标"写进按 mesh 分区的 visibleIds,并用 warp 聚合原子加
// 维护每个 mesh 的可见计数。实例表本身按 meshId 排好序,所以大多一个 warp
// 全落在同一个 mesh 里;跨 mesh 边界或可见性不一致时回退到逐线程原子加。

struct InstanceBounds {
    float4 min;
    float4 max;
};

struct MeshCullInfo {
    uint base;
    uint indexCount;
    uint firstIndex;
    int  vertexOffset;
};

struct GpuFrameCullUbo {
    float4 planes[6];       // 朝向视锥内部的单位法线 + 偏移:inside: dot(n, p) + w >= 0
    uint   instanceCount;   // 本帧实例总数
    uint   meshCount;       // mesh 总数
    uint   pad0;
    uint   pad1;
};

[[vk::binding(1, 3)]] StructuredBuffer<InstanceBounds> bounds;
[[vk::binding(2, 3)]] StructuredBuffer<uint> instanceMesh;
[[vk::binding(3, 3)]] StructuredBuffer<MeshCullInfo> meshCullInfo;
[[vk::binding(4, 3)]] RWStructuredBuffer<uint> meshCounts;
[[vk::binding(5, 3)]] RWStructuredBuffer<uint> visibleIds;
[[vk::binding(7, 3)]] ConstantBuffer<GpuFrameCullUbo> frameUbo;

bool IsVisible(uint id) {
    const InstanceBounds b = bounds[id];
    const float3 center = (b.min.xyz + b.max.xyz) * 0.5;
    const float3 extent = (b.max.xyz - b.min.xyz) * 0.5;

    for (int p = 0; p < 6; ++p) {
        const float4 pl = frameUbo.planes[p];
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
    if (id >= frameUbo.instanceCount)
        return;

    const uint meshId = instanceMesh[id];
    const bool visible = IsVisible(id);

    // 跨 mesh 的边界 warp:逐线程原子加,槽位顺序不确定但无妨。
    if (!WaveActiveAllEqual(meshId)) {
        if (!visible)
            return;
        uint slot;
        InterlockedAdd(meshCounts[meshId], 1u, slot);
        visibleIds[meshCullInfo[meshId].base + slot] = id;
        return;
    }

    // 整条活跃 warp 同一个 mesh:聚合后再发一次原子加。
    const uint visibleCount = WaveActiveSum(visible ? 1u : 0u);
    if (visibleCount == 0)
        return;

    uint warpBase = 0;
    if (WaveGetLaneIndex() == 0)
        InterlockedAdd(meshCounts[meshId], visibleCount, warpBase);
    warpBase = WaveReadLaneAt(warpBase, 0);

    if (visible) {
        const uint localSlot = WavePrefixSum(visible ? 1u : 0u);
        visibleIds[meshCullInfo[meshId].base + warpBase + localSlot] = id;
    }
}
