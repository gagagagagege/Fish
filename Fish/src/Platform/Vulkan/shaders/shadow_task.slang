// 阴影 pass task shader:每个 task 工作组对应一个槽位(gid.x),按 push constant 的 view
// 查阴影剔除得到的 per-view 实例列表;可见实例选主相机同一份 LOD(lodState),把该级
// 的全部簇发给 mesh 组(阴影不做簇级剔除,先保证阴影 caster 几何与主 pass 接收面一致)。
// 需要按 -emit-spirv-via-glsl 分 stage 编译(独立 task/mesh 模块)。

struct MeshCullInfo {
    uint base;
    uint indexCount;
    uint firstIndex;
    int  vertexOffset;
};

struct ViewPlanes {
    float4 planes[6];
};

static const uint k_MaxCullViews = 28;

struct GpuFrameCullUbo {
    ViewPlanes views[k_MaxCullViews];
    uint   instanceCount;
    uint   meshCount;
    uint   viewCount;
    uint   castersOnly;
};

struct MeshClusterInfo {
    uint firstCluster;
    uint clusterCount;
    uint firstLod;
    uint lodCount;
};

struct LodInfo {
    uint  firstCluster;
    uint  clusterCount;
    uint  triangleCount;
    float geometricError;
};

struct ShadowPayload {
    uint instanceId;
    uint firstCluster;
    uint clusterCount;
};

struct ShadowPush {
    uint view;
};
[[vk::push_constant]] ConstantBuffer<ShadowPush> pc;

// set 3:阴影剔除集(每 view 的 visibleIds/meshCounts 布局)
[[vk::binding(3, 3)]] StructuredBuffer<MeshCullInfo> meshCullInfo;
[[vk::binding(4, 3)]] StructuredBuffer<uint> meshCounts;
[[vk::binding(5, 3)]] StructuredBuffer<uint> visibleIds;
[[vk::binding(7, 3)]] ConstantBuffer<GpuFrameCullUbo> frameUbo;

// set 5:cluster 静态数据
[[vk::binding(2, 5)]] StructuredBuffer<LodInfo> lodInfo;
[[vk::binding(5, 5)]] StructuredBuffer<MeshClusterInfo> meshClusterInfo;

// set 6:主相机同款 LOD 状态 + slotMesh
[[vk::binding(0, 6)]] StructuredBuffer<uint> lodState;
[[vk::binding(1, 6)]] StructuredBuffer<uint> slotMesh;

[shader("amplification")]
[numthreads(1, 1, 1)]
void taskMain(in uint3 gid : SV_GroupID) {
    const uint view = pc.view;
    const uint slot = gid.x;
    ShadowPayload payload;
    payload.instanceId = 0;
    payload.firstCluster = 0;
    payload.clusterCount = 0;

    if (slot < frameUbo.instanceCount) {
        const uint meshId = slotMesh[slot];
        const uint base = meshCullInfo[meshId].base;
        const uint local = slot - base;
        const uint count = meshCounts[view * frameUbo.meshCount + meshId];
        if (slot >= base && local < count) {
            const uint id = visibleIds[view * frameUbo.instanceCount + base + local];
            const MeshClusterInfo mc = meshClusterInfo[meshId];
            const uint lod = min(lodState[id], mc.lodCount - 1);
            const LodInfo li = lodInfo[mc.firstLod + lod];
            payload.instanceId = id;
            payload.firstCluster = li.firstCluster;
            payload.clusterCount = li.clusterCount;
        }
    }
    DispatchMesh(payload.clusterCount, 1, 1, payload);
}
