// 深度预 pass:task + mesh(depth-only)。
// task 工作组 = 一个实例(gid.x = 实例号):做与 hzb_phase1 相同的"视锥 + 上一帧 HZB"
// 保守剔除,可见则把实例写进按 mesh 分段的名单 A;并对所选 LOD 的每个簇做
// 簇级剔除(视锥 + 上一帧 HZB + 法线锥),只把可见簇发给 mesh 工作组。
// mesh 工作组 = 一个簇(gid.x = 簇局部编号):从 cluster 顶点/索引 buffer 解码、用实例
// model 与主相机 viewProj 变换,输出到光栅化(无片元阶段,只写深度)。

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
    float4   params;            // x=hzbBaseW, y=hzbBaseH, z=mipCount, w=1 表示启用上一帧 HZB 测试
    float4   params2;           // x=instanceCount, y=meshCount, z=screenW, w=screenH
    float4   params3;           // x=上一帧像素焦距, y=当前焦距, z=LOD 阈值(<=0 强制), w=最大 LOD 误差
};

struct MainCameraUbo {
    float4x4 viewProj;
    float4   cameraPosition;
};

struct ClusterDraw {
    uint vertexOffset;
    uint vertexCount;
    uint indexOffset;
    uint indexCount;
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

struct PrepassPayload {
    uint instanceId;
    uint visibleCount;       // 0xFFFFFFFF = payload 装不下,退化为整级全部簇
    uint firstCluster;
    uint clusterIds[k_MaxPayloadClusters];
};

struct VOut {
    float4 pos : SV_Position;
};

// set 2:主相机
[[vk::binding(0, 2)]] ConstantBuffer<MainCameraUbo> mainCamera;

// set 3:实例/剔除静态与每帧数据(A 段)
[[vk::binding(0, 3)]] StructuredBuffer<InstanceData> instances;
[[vk::binding(1, 3)]] StructuredBuffer<InstanceBounds> bounds;
[[vk::binding(2, 3)]] StructuredBuffer<uint> instanceMesh;
[[vk::binding(3, 3)]] StructuredBuffer<MeshCullInfo> meshCullInfo;
[[vk::binding(4, 3)]] RWStructuredBuffer<uint> meshCountsA;
[[vk::binding(5, 3)]] RWStructuredBuffer<uint> visibleIdsA;
[[vk::binding(7, 3)]] ConstantBuffer<GpuFrameCullUbo> frameUbo;

// set 4:上一帧 HZB + 参数
[[vk::binding(0, 4)]] Texture2D<float> hzb;
[[vk::binding(8, 4)]] Texture2D<float> hzbMin;
[[vk::binding(7, 4)]] ConstantBuffer<HzbParams> hzbParams;

// set 5:cluster 静态数据(顶点按 float4 词读:每顶点 32B = 2 个 float4)
[[vk::binding(0, 5)]] StructuredBuffer<ClusterCull> clusterCull;
[[vk::binding(1, 5)]] StructuredBuffer<ClusterDraw> clusterDraw;
[[vk::binding(3, 5)]] StructuredBuffer<float4> clusterVertexWords;
[[vk::binding(4, 5)]] StructuredBuffer<uint> clusterIndices;
[[vk::binding(5, 5)]] StructuredBuffer<MeshClusterInfo> meshClusterInfo;
[[vk::binding(2, 5)]] StructuredBuffer<LodInfo> lodInfo;
[[vk::binding(11, 4)]] RWStructuredBuffer<uint> lodState;

static const float k_TransMarginSafety = 2.0;
static const float k_TransPadPx        = 2.0;
static const float k_TransDepthFactor  = 2.0;
static const int   k_TransMaxIter      = 4;

bool InFrustumAabb(float3 mn, float3 mx, uint view) {
    const float3 center = (mn + mx) * 0.5;
    const float3 extent = (mx - mn) * 0.5;
    for (int p = 0; p < 6; ++p) {
        const float4 pl = frameUbo.views[view].planes[p];
        const float dist = dot(pl.xyz, center) + pl.w;
        const float radius = abs(pl.x) * extent.x
                           + abs(pl.y) * extent.y
                           + abs(pl.z) * extent.z;
        if (dist + radius < 0.0)
            return false;
    }
    return true;
}

bool InFrustum(uint id, uint view) {
    const InstanceBounds b = bounds[id];
    return InFrustumAabb(b.min.xyz, b.max.xyz, view);
}

// 世界空间 AABB 对上一帧 HZB 的保守遮挡判定(返回 true 才可剔)。
bool OccludedByPrevHzbAabb(float3 mn, float3 mx) {
    const HzbParams hp = hzbParams;
    if (hp.params.w < 0.5)
        return false;

    const float screenW = hp.params2.z;
    const float screenH = hp.params2.w;
    const float hzbBaseW = hp.params.x;
    const float hzbBaseH = hp.params.y;
    const int   mipCount = int(hp.params.z);

    const float4 clipEye = mul(hp.prevViewProj, float4(hp.prevEye.xyz, 1.0));
    const float projB = clipEye.z;

    float minX = 1e30, minY = 1e30, maxX = -1e30, maxY = -1e30;
    float nearDepth = 1e30;
    float nearView = 1e30;
    float farView  = 0.0;
    float projA = 0.0;

    for (int i = 0; i < 8; ++i) {
        const float3 p = float3((i & 1) ? mx.x : mn.x,
                                (i & 2) ? mx.y : mn.y,
                                (i & 4) ? mx.z : mn.z);
        const float4 clip = mul(hp.prevViewProj, float4(p, 1.0));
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
        nearView = min(nearView, clip.w);
        farView = max(farView, clip.w);
        if (i == 0)
            projA = ndc.z - projB / clip.w;
    }

    const float3 deltaVec = hp.currentEye.xyz - hp.prevEye.xyz;
    const float delta = length(deltaVec);

    if (delta <= 1e-4) {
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

    if (abs(projB) < 1e-6 || hp.params3.x <= 0.0)
        return false;

    const float emax = hp.params3.w;
    const float dTarget = nearView - k_TransDepthFactor * delta - 2.0 * emax;
    if (dTarget <= 0.0)
        return false;
    const float ndcThreshold = projA + projB / dTarget;
    if (ndcThreshold <= 0.0 || ndcThreshold > nearDepth)
        return false;

    const float focal = hp.params3.x;
    const float invFar = 1.0 / max(farView, 1e-3);

    float margin = 0.0;
    for (int iter = 0; iter < k_TransMaxIter; ++iter) {
        const float qMinX = minX - margin;
        const float qMaxX = maxX + margin;
        const float qMinY = minY - margin;
        const float qMaxY = maxY + margin;
        if (qMinX < 0.0 || qMinY < 0.0 || qMaxX > screenW || qMaxY > screenH)
            return false;

        const float maxExtent = max(qMaxX - qMinX, qMaxY - qMinY);
        int level = 0;
        if (maxExtent > 2.0)
            level = int(ceil(log2(maxExtent))) - 1;
        level = clamp(level, 0, mipCount - 1);
        const int block = 1 << (level + 1);

        const int mipW = int(max(1.0, floor(hzbBaseW / float(1 << level))));
        const int mipH = int(max(1.0, floor(hzbBaseH / float(1 << level))));

        const int x0 = clamp(int(floor(qMinX / float(block))), 0, mipW - 1);
        const int x1 = clamp(int(floor(qMaxX / float(block))), 0, mipW - 1);
        const int y0 = clamp(int(floor(qMinY / float(block))), 0, mipH - 1);
        const int y1 = clamp(int(floor(qMaxY / float(block))), 0, mipH - 1);

        float farthest = 0.0;
        float nearest = 1.0;
        for (int ty = y0; ty <= y1; ++ty) {
            for (int tx = x0; tx <= x1; ++tx) {
                farthest = max(farthest, hzb.Load(int3(tx, ty, level)));
                nearest = min(nearest, hzbMin.Load(int3(tx, ty, level)));
            }
        }

        const float denom = nearest - projA;
        float dMin = 1e30;
        if (abs(denom) > 1e-6)
            dMin = projB / denom;
        if (!(dMin > 0.0) || dMin > 1e30)
            dMin = 1e30;

        float invDiff = 1.0 / dMin - invFar;
        if (invDiff < 0.0)
            invDiff = 0.0;
        // 平移相对视差 + 前后帧 LOD 误差带来的轮廓偏移(emax/dMin)。
        const float newMargin = focal * (delta * invDiff + emax / dMin) * k_TransMarginSafety + k_TransPadPx;

        if (newMargin <= margin + 0.25)
            return farthest + 1e-5 < ndcThreshold;
        margin = newMargin;
    }
    return false;
}

bool OccludedByPrevHzb(uint id) {
    const InstanceBounds b = bounds[id];
    return OccludedByPrevHzbAabb(b.min.xyz, b.max.xyz);
}

// 预 pass 的簇级剔除:世界 AABB 视锥 + 上一帧 HZB(含平移保守路径)+ 法线锥背面剔。
// 保守:任何"确定看不见"的簇才剔;被剔簇不会影响深度图。
bool ClusterVisiblePrepass(uint clusterId, uint instanceId) {
    const ClusterCull c = clusterCull[clusterId];
    const InstanceData inst = instances[instanceId];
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
    if (!InFrustumAabb(wmn, wmx, 0))
        return false;
    if (OccludedByPrevHzbAabb(wmn, wmx))
        return false;
    if (c.cone.w < 0.9999) {
        const float3 axis = normalize(mul((float3x3)inst.normalMatrix, c.cone.xyz));
        const float3 center = (wmn + wmx) * 0.5;
        const float3 toCam = normalize(hzbParams.currentEye.xyz - center);
        if (dot(axis, toCam) < -c.cone.w)
            return false;
    }
    return true;
}

// 选 LOD(带滞回):按眼点到实例世界 AABB 中心的欧氏距离与各级误差;
// 阈值 T = params3.z,滞回带 ±20%:
//   - 变细:当前级误差 > 1.2T 才往细一级走(直到误差 <= 1.2T);
//   - 变粗:下一级误差 <= 0.8T 才往粗一级走(直到下一级 > 0.8T)。
// 误差在 (0.8T, 1.2T) 之间时保持上一帧选择,抑制边界抖动。
// prevLod 来自每帧槽的 lodState(双缓冲,由本函数写回)。
uint SelectLod(uint meshId, uint instanceId, uint prevLod) {
    const MeshClusterInfo mc = meshClusterInfo[meshId];
    if (hzbParams.params3.z <= -1.5)
        return min(uint(-hzbParams.params3.z - 2.0), mc.lodCount - 1);
    if (mc.lodCount <= 1 || hzbParams.params3.z <= 0.0)
        return 0;
    const InstanceBounds b = bounds[instanceId];
    const float3 centerW = (b.min.xyz + b.max.xyz) * 0.5;
    const float d = max(length(centerW - hzbParams.currentEye.xyz), 1e-3);
    const InstanceData inst = instances[instanceId];
    const float sx = length(mul(inst.model, float4(1.0, 0.0, 0.0, 0.0)).xyz);
    const float sy = length(mul(inst.model, float4(0.0, 1.0, 0.0, 0.0)).xyz);
    const float sz = length(mul(inst.model, float4(0.0, 0.0, 1.0, 0.0)).xyz);
    const float scale = max(sx, max(sy, sz));
    const float focal = hzbParams.params3.y;
    const float threshold = hzbParams.params3.z;
    const float refineThreshold = threshold * 1.2;
    const float coarsenThreshold = threshold * 0.8;

    uint lod = min(prevLod, mc.lodCount - 1);
    // 误差太大 -> 变细
    while (lod > 0) {
        const LodInfo li = lodInfo[mc.firstLod + lod];
        const float errPx = li.geometricError * scale * focal / d;
        if (errPx > refineThreshold)
            --lod;
        else
            break;
    }
    // 下一级误差足够小 -> 变粗
    while (lod + 1 < mc.lodCount) {
        const LodInfo next = lodInfo[mc.firstLod + lod + 1];
        const float errPx = next.geometricError * scale * focal / d;
        if (errPx <= coarsenThreshold)
            ++lod;
        else
            break;
    }
    return lod;
}

groupshared PrepassPayload sPayload;
groupshared uint sActive;
groupshared uint sFirstCluster;
groupshared uint sClusterCount;

[shader("amplification")]
[numthreads(32, 1, 1)]
void taskMain(in uint3 gid : SV_GroupID, in uint tid : SV_GroupThreadID) {
    const uint id = gid.x;
    if (tid == 0) {
        sActive = 0;
        sFirstCluster = 0;
        sClusterCount = 0;
        sPayload.instanceId = id;
        sPayload.visibleCount = 0;
        sPayload.firstCluster = 0;
        if (id < frameUbo.instanceCount) {
            const uint meshId = instanceMesh[id];
            const MeshClusterInfo mc = meshClusterInfo[meshId];
            // 选级对全部实例每帧都算并写回:阴影 pass 的 caster 里很多不在主相机名单 A
            // 里,只给可见实例写会让它们一直停在初始 0(LOD0)。主 pass 仍只读名单 A
            // 实例的 lodState,可见实例的选级结果不变。
            const uint prevLod = lodState[id];
            const uint lod = SelectLod(meshId, id, prevLod);
            lodState[id] = lod;
            const bool visible = InFrustum(id, 0) && !OccludedByPrevHzb(id);
            if (visible) {
                // 名单 A 语义不变:仍是实例级可见性(视锥 + 上一帧 HZB 实例测试)。
                uint slot;
                InterlockedAdd(meshCountsA[meshId], 1u, slot);
                visibleIdsA[meshCullInfo[meshId].base + slot] = id;
                const LodInfo li = lodInfo[mc.firstLod + lod];
                sFirstCluster = li.firstCluster;
                sClusterCount = li.clusterCount;
                sPayload.firstCluster = li.firstCluster;
                sActive = 1;
            }
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (sActive == 0) {
        DispatchMesh(0, 1, 1, sPayload);
        return;
    }

    const uint total = sClusterCount;
    if (total > k_MaxPayloadClusters) {
        // 单级簇数超过 payload 容量:预 pass 保守画整级。
        if (tid == 0)
            sPayload.visibleCount = 0xFFFFFFFFu;
        GroupMemoryBarrierWithGroupSync();
        DispatchMesh(total, 1, 1, sPayload);
        return;
    }

    const uint instanceId = sPayload.instanceId;
    for (uint c = tid; c < total; c += 32) {
        if (ClusterVisiblePrepass(sFirstCluster + c, instanceId)) {
            uint outSlot;
            InterlockedAdd(sPayload.visibleCount, 1u, outSlot);
            if (outSlot < k_MaxPayloadClusters)
                sPayload.clusterIds[outSlot] = sFirstCluster + c;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    DispatchMesh(min(sPayload.visibleCount, k_MaxPayloadClusters), 1, 1, sPayload);
}

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void meshMain(
    in uint3 gid : SV_GroupID,
    in uint tid : SV_GroupThreadID,
    in payload PrepassPayload payload,
    out vertices VOut verts[256],
    out indices uint3 tris[128])
{
    uint clusterId;
    if (payload.visibleCount == 0xFFFFFFFFu) {
        clusterId = payload.firstCluster + gid.x;
    }
    else {
        if (gid.x >= payload.visibleCount || gid.x >= k_MaxPayloadClusters) {
            SetMeshOutputCounts(0, 0);
            return;
        }
        clusterId = payload.clusterIds[gid.x];
    }
    const ClusterDraw d = clusterDraw[clusterId];
    const uint V = min(d.vertexCount, 256u);
    const uint T = min(d.indexCount / 3u, 128u);
    SetMeshOutputCounts(V, T);

    const InstanceData inst = instances[payload.instanceId];
    for (uint i = tid; i < V; i += 64) {
        const uint gv = d.vertexOffset + i;
        const float4 w0 = clusterVertexWords[gv * 2 + 0];
        const float4 w1 = clusterVertexWords[gv * 2 + 1];
        const float3 pos = w0.xyz;
        const float4 world = mul(inst.model, float4(pos, 1.0));
        verts[i].pos = mul(mainCamera.viewProj, world);
    }
    for (uint t = tid; t < T; t += 64) {
        const uint base = d.indexOffset + t * 3;
        uint idx[3];
        for (uint k = 0; k < 3; ++k) {
            const uint idxVal = base + k;
            const uint word = clusterIndices[idxVal >> 1];
            idx[k] = (word >> ((idxVal & 1u) * 16u)) & 0xFFFFu;
        }
        tris[t] = uint3(idx[0], idx[1], idx[2]);
    }
}

