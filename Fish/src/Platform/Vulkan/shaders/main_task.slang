// 主 pass task shader:一线程组对应名单 B 的一个槽位(group = 该槽位)。
// 读 slotMesh/meshCountsB/visibleIdsB 得到候选实例;对该实例 LOD0 的每个簇做
// 视锥 + 本帧 HZB 遮挡 + 法线锥背面剔除,可见簇号压进 payload,发 mesh 工作组。
// 注意:task/mesh 需按 -emit-spirv-via-glsl 分模块编译(Slang direct 后端多入口模块
// 的 task payload 不生效)。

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
    float4 min;
    float4 max;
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

struct HzbParams {
    float4x4 prevViewProj;
    float4x4 currentViewProj;
    float4   prevEye;
    float4   currentEye;
    float4   params;   // x=hzbBaseW, y=hzbBaseH, z=mipCount
    float4   params2;  // x=instanceCount, y=meshCount, z=screenW, w=screenH
    float4   params3;
};

struct MainCameraUbo {
    float4x4 viewProj;
    float4   cameraPosition;
};

struct ClusterCull {
    float4 aabbMin;
    float4 aabbMax;
    float4 cone;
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

static const uint k_MaxPayloadClusters = 128;

struct MainPayload {
    uint instanceId;
    uint visibleCount;       // 0xFFFFFFFF = payload 装不下,退化为整级全部簇都发
    uint firstCluster;
    uint clusterIds[k_MaxPayloadClusters];
};

// set 2
[[vk::binding(0, 2)]] ConstantBuffer<MainCameraUbo> mainCamera;

// set 3(主 pass 用 finalDescriptorSet = B 段:写名单 B + 静态数据)
[[vk::binding(0, 3)]] StructuredBuffer<InstanceData> instances;
[[vk::binding(1, 3)]] StructuredBuffer<InstanceBounds> bounds;
[[vk::binding(3, 3)]] StructuredBuffer<MeshCullInfo> meshCullInfo;
[[vk::binding(4, 3)]] RWStructuredBuffer<uint> meshCountsB;
[[vk::binding(5, 3)]] RWStructuredBuffer<uint> visibleIdsB;
[[vk::binding(7, 3)]] ConstantBuffer<GpuFrameCullUbo> frameUbo;

// set 4(HZB 剔除描述符集:当前 HZB + 参数 + slotMesh + 名单 A)
[[vk::binding(0, 4)]] Texture2D<float> hzb;
[[vk::binding(4, 4)]] StructuredBuffer<uint> visibleIdsA;
[[vk::binding(5, 4)]] StructuredBuffer<uint> meshCountsA;
[[vk::binding(6, 4)]] StructuredBuffer<uint> slotMesh;
[[vk::binding(7, 4)]] ConstantBuffer<HzbParams> hzbParams;
[[vk::binding(11, 4)]] StructuredBuffer<uint> lodState;

// set 5(cluster 静态数据)
[[vk::binding(0, 5)]] StructuredBuffer<ClusterCull> clusterCull;
[[vk::binding(5, 5)]] StructuredBuffer<MeshClusterInfo> meshClusterInfo;
[[vk::binding(2, 5)]] StructuredBuffer<LodInfo> lodInfo;

groupshared MainPayload sPayload;
groupshared uint sActive;

bool FrustumVisible(float3 mn, float3 mx) {
    const float3 center = (mn + mx) * 0.5;
    const float3 extent = (mx - mn) * 0.5;
    for (int p = 0; p < 6; ++p) {
        const float4 pl = frameUbo.views[0].planes[p];
        const float dist = dot(pl.xyz, center) + pl.w;
        const float radius = abs(pl.x) * extent.x
                           + abs(pl.y) * extent.y
                           + abs(pl.z) * extent.z;
        if (dist + radius < 0.0)
            return false;
    }
    return true;
}

// 与 hzb_phase2.slang 的 OccludedByCurrentHzb 相同逻辑(世界空间 AABB + 当前 VP)。
bool OccludedByCurrentHzb(float3 mn, float3 mx) {
    const HzbParams hp = hzbParams;
    const float screenW = hp.params2.z;
    const float screenH = hp.params2.w;
    const float hzbBaseW = hp.params.x;
    const float hzbBaseH = hp.params.y;
    const int   mipCount = int(hp.params.z);

    float minX = 1e30, minY = 1e30, maxX = -1e30, maxY = -1e30;
    float nearDepth = 1e30;
    for (int i = 0; i < 8; ++i) {
        const float3 p = float3((i & 1) ? mx.x : mn.x,
                                (i & 2) ? mx.y : mn.y,
                                (i & 4) ? mx.z : mn.z);
        const float4 clip = mul(mainCamera.viewProj, float4(p, 1.0));
        if (clip.w <= 1e-4)
            return false;
        const float3 ndc = clip.xyz / clip.w;
        if (ndc.z < 0.0 || ndc.z > 1.0)
            return false;
        const float px = (ndc.x * 0.5 + 0.5) * screenW;
        const float py = (ndc.y * 0.5 + 0.5) * screenH;
        if (px < 0.0 || py < 0.0 || px > screenW || py > screenH)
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

    const int mipW = int(max(1.0, floor(hzbBaseW / float(1 << level))));
    const int mipH = int(max(1.0, floor(hzbBaseH / float(1 << level))));

    const int x0 = clamp(int(floor(minX / float(block))), 0, mipW - 1);
    const int x1 = clamp(int(floor(maxX / float(block))), 0, mipW - 1);
    const int y0 = clamp(int(floor(minY / float(block))), 0, mipH - 1);
    const int y1 = clamp(int(floor(maxY / float(block))), 0, mipH - 1);

    float farthest = 0.0;
    for (int ty = y0; ty <= y1; ++ty)
        for (int tx = x0; tx <= x1; ++tx)
            farthest = max(farthest, hzb.Load(int3(tx, ty, level)));

    return farthest + 1e-5 < nearDepth;
}

bool ClusterVisible(uint clusterId, uint instanceId) {
    const ClusterCull c = clusterCull[clusterId];
    const InstanceData inst = instances[instanceId];

    // 局部 AABB 8 角点变换到世界求 AABB(非均匀缩放也正确)。
    const float3 lmn = c.aabbMin.xyz;
    const float3 lmx = c.aabbMax.xyz;
    float3 wmn = float3(1e30, 1e30, 1e30);
    float3 wmx = float3(-1e30, -1e30, -1e30);
    for (int i = 0; i < 8; ++i) {
        const float3 lp = float3((i & 1) ? lmx.x : lmn.x,
                                 (i & 2) ? lmx.y : lmn.y,
                                 (i & 4) ? lmx.z : lmn.z);
        const float3 wp = mul(inst.model, float4(lp, 1.0)).xyz;
        wmn = min(wmn, wp);
        wmx = max(wmx, wp);
    }

    if (!FrustumVisible(wmn, wmx))
        return false;
    if (OccludedByCurrentHzb(wmn, wmx))
        return false;

    // 法线锥背面剔除:整个锥都背对相机才剔(sinAlpha=1 时永不触发)。
    if (c.cone.w < 0.9999) {
        const float3 axis = normalize(mul((float3x3)inst.normalMatrix, c.cone.xyz));
        const float3 center = (wmn + wmx) * 0.5;
        const float3 toCam = normalize(mainCamera.cameraPosition.xyz - center);
        if (dot(axis, toCam) < -c.cone.w)
            return false;
    }
    return true;
}

[shader("amplification")]
[numthreads(32, 1, 1)]
void taskMain(in uint3 gid : SV_GroupID, in uint tid : SV_GroupThreadID) {
    const uint slot = gid.x;
    if (tid == 0) {
        sActive = 0;
        sPayload.instanceId = 0;
        sPayload.visibleCount = 0;
        sPayload.firstCluster = 0;
        if (slot < frameUbo.instanceCount) {
            const uint meshId = slotMesh[slot];
            const uint base = meshCullInfo[meshId].base;
            const uint local = slot - base;
            if (slot >= base && local < meshCountsA[meshId]) {
                const uint instanceId = visibleIdsA[slot];
                const InstanceBounds ib = bounds[instanceId];
                // 本帧 HZB 实例级收紧(原阶段 2 compute 的工作并入主 pass task)。
                if (!OccludedByCurrentHzb(ib.min.xyz, ib.max.xyz)) {
                    uint outSlot;
                    InterlockedAdd(meshCountsB[meshId], 1u, outSlot);
                    visibleIdsB[base + outSlot] = instanceId;
                    sPayload.instanceId = instanceId;
                    sActive = 1;
                }
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (sActive == 0) {
        DispatchMesh(0, 1, 1, sPayload);
        return;
    }

    const uint instanceId = sPayload.instanceId;
    const uint meshId = slotMesh[slot];
    const MeshClusterInfo mc = meshClusterInfo[meshId];
    // 直接用预 pass task 本帧写好的选级结果,保证两段选同一级。
    const uint lod = min(lodState[instanceId], mc.lodCount - 1);
    const LodInfo li = lodInfo[mc.firstLod + lod];
    if (li.clusterCount > k_MaxPayloadClusters) {
        // 单级簇数超过 payload 容量:不做簇级剔除,发整级(保守,不丢几何)。
        if (tid == 0) {
            sPayload.visibleCount = 0xFFFFFFFFu;
            sPayload.firstCluster = li.firstCluster;
        }
        GroupMemoryBarrierWithGroupSync();
        DispatchMesh(li.clusterCount, 1, 1, sPayload);
        return;
    }
    const uint count = li.clusterCount;
    for (uint c = tid; c < count; c += 32) {
        if (ClusterVisible(li.firstCluster + c, instanceId)) {
            uint outSlot;
            InterlockedAdd(sPayload.visibleCount, 1u, outSlot);
            if (outSlot < k_MaxPayloadClusters)
                sPayload.clusterIds[outSlot] = li.firstCluster + c;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const uint visibleCount = min(sPayload.visibleCount, k_MaxPayloadClusters);
    DispatchMesh(visibleCount, 1, 1, sPayload);
}
