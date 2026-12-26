// 阴影 pass task shader:每个 task 工作组对应一个槽位(gid.x),按 push constant 的 view
// 查阴影剔除得到的 per-view 实例列表;可见实例选主相机同一份 LOD(lodState),把该级的
// 全部簇发给 mesh 组。
// 级联 view(0..2)先用上一帧同级联的阴影 HZB 做一次实例级遮挡测试:整个实例被别的
// caster 挡住时不发 mesh 组。相机移动(级联 VP 变了)时 CPU 关掉这个测试,退回只做视锥。
// 需要按 -emit-spirv-via-glsl 分 stage 编译(独立 task/mesh 模块)。

struct InstanceData {
    float4x4 model;
    float4   color;
    uint     texId;
    uint     samplerId;
    uint     normalTexId;
    uint     normalSamplerId;
    float    roughness;
    float    metallic;
    float    pad0;
    float    pad1;
    float4x4 normalMatrix;
    float3   emissive;
    float    pad2;
};

struct InstanceBounds {
    float4 min;   // w = castsShadow ? 1 : 0
    float4 max;
};

struct PointLightUbo {
    float4 positionRadius;
    float4 color;
};

struct LightCascadeUbo {
    float4x4 cascadeVP[3];
    float4   splits;
    float4   texelSizes;
    float4   invResolutions;
    float4   lightDirection;
    float4   lightColor;
    float4   ambientColor;
    uint     pointLightCount;
    PointLightUbo pointLights[4];
    float4x4 pointFaceVP[24];
    float4x4 prevCascadeVP[3];
    float4   shadowHzbInfo[3]; // x=baseW,y=baseH,z=mipCount,w=valid
};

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

// set 2:光/级联 UBO(阴影 VP、上一帧级联 VP、HZB 参数)
[[vk::binding(1, 2)]] ConstantBuffer<LightCascadeUbo> lightCascade;
// set 3:阴影剔除集(每 view 的 visibleIds/meshCounts 布局)+ 实例包围盒 + 上一帧级联 HZB
[[vk::binding(1, 3)]] StructuredBuffer<InstanceBounds> bounds;
[[vk::binding(3, 3)]] StructuredBuffer<MeshCullInfo> meshCullInfo;
[[vk::binding(4, 3)]] StructuredBuffer<uint> meshCounts;
[[vk::binding(5, 3)]] StructuredBuffer<uint> visibleIds;
[[vk::binding(7, 3)]] ConstantBuffer<GpuFrameCullUbo> frameUbo;
[[vk::binding(8, 3)]] Texture2D<float> shadowHzb[3];

// set 5:cluster 静态数据
[[vk::binding(2, 5)]] StructuredBuffer<LodInfo> lodInfo;
[[vk::binding(5, 5)]] StructuredBuffer<MeshClusterInfo> meshClusterInfo;

// set 6:主相机同款 LOD 状态 + slotMesh
[[vk::binding(0, 6)]] StructuredBuffer<uint> lodState;
[[vk::binding(1, 6)]] StructuredBuffer<uint> slotMesh;

// 和主 pass 的 OccludedByCurrentHzb 同一套保守测试,只是用上一帧级联 VP 投影到上一帧
// 的级联 HZB(max 链):AABB 8 角投影矩形内取最远遮挡深度,仍近于 AABB 最近深度才剔。
// 任一角落出界(w<=0 / 深度越界 / UV 出界)都保守放行。
bool OccludedByPrevShadowHzb(uint instanceId, uint view) {
    if (view >= 3)
        return false;
    const float4 info = lightCascade.shadowHzbInfo[view];
    if (info.w < 0.5)
        return false;
    const float baseW = info.x;
    const float baseH = info.y;
    const int mipCount = int(info.z);
    const float fullW = baseW * 2.0;
    const float fullH = baseH * 2.0;
    const InstanceBounds ib = bounds[instanceId];
    const float3 mn = ib.min.xyz;
    const float3 mx = ib.max.xyz;
    const float4x4 vp = lightCascade.prevCascadeVP[view];
    float minX = 1e30, minY = 1e30, maxX = -1e30, maxY = -1e30, nearDepth = 1e30;
    for (int i = 0; i < 8; ++i) {
        const float3 p = float3((i & 1) ? mx.x : mn.x,
                                (i & 2) ? mx.y : mn.y,
                                (i & 4) ? mx.z : mn.z);
        const float4 clip = mul(vp, float4(p, 1.0));
        if (clip.w <= 1e-4)
            return false;
        const float3 ndc = clip.xyz / clip.w;
        if (ndc.z < 0.0 || ndc.z > 1.0)
            return false;
        const float px = (ndc.x * 0.5 + 0.5) * fullW;
        const float py = (ndc.y * 0.5 + 0.5) * fullH;
        if (px < 0.0 || py < 0.0 || px > fullW || py > fullH)
            return false;
        minX = min(minX, px);
        maxX = max(maxX, px);
        minY = min(minY, py);
        maxY = max(maxY, py);
        nearDepth = min(nearDepth, ndc.z);
    }
    const float maxExtent = max(maxX - minX, maxY - minY);
    int level = 0;
    if (maxExtent > 2.0)
        level = int(ceil(log2(maxExtent))) - 1;
    level = clamp(level, 0, mipCount - 1);
    const int block = 1 << (level + 1);
    const int mipW = max(1, int(floor(baseW / float(1 << level))));
    const int mipH = max(1, int(floor(baseH / float(1 << level))));
    const int x0 = clamp(int(floor(minX / float(block))), 0, mipW - 1);
    const int x1 = clamp(int(floor(maxX / float(block))), 0, mipW - 1);
    const int y0 = clamp(int(floor(minY / float(block))), 0, mipH - 1);
    const int y1 = clamp(int(floor(maxY / float(block))), 0, mipH - 1);
    const Texture2D<float> hzb = shadowHzb[NonUniformResourceIndex(view)];
    float farthest = 0.0;
    for (int ty = y0; ty <= y1; ++ty)
        for (int tx = x0; tx <= x1; ++tx)
            farthest = max(farthest, hzb.Load(int3(tx, ty, level)));
    return farthest + 1e-5 < nearDepth;
}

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
            if (!OccludedByPrevShadowHzb(id, view)) {
                const MeshClusterInfo mc = meshClusterInfo[meshId];
                const uint lod = min(lodState[id], mc.lodCount - 1);
                const LodInfo li = lodInfo[mc.firstLod + lod];
                payload.instanceId = id;
                payload.firstCluster = li.firstCluster;
                payload.clusterCount = li.clusterCount;
            }
        }
    }
    DispatchMesh(payload.clusterCount, 1, 1, payload);
}
