// 阶段 2 收紧剔除(同帧精确):遍历阶段 1 名单 A 的槽位,用本帧 HZB 再测一次,写名单 B。
// 一线程一槽位(槽位按 mesh 分段连续),slotMesh[slot] 给出所属 mesh。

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
    float4   params;   // x=hzbBaseW, y=hzbBaseH, z=mipCount, w 未用
    float4   params2;  // x=instanceCount, y=meshCount, z=screenW, w=screenH
    float4   params3;  // 阶段 1 平移路径用(像素焦距);阶段 2 未用,保持结构对齐
};

[[vk::binding(1, 3)]] StructuredBuffer<InstanceBounds> bounds;
[[vk::binding(3, 3)]] StructuredBuffer<MeshCullInfo> meshCullInfo;
[[vk::binding(4, 3)]] RWStructuredBuffer<uint> meshCountsB;
[[vk::binding(5, 3)]] RWStructuredBuffer<uint> visibleIdsB;
[[vk::binding(7, 3)]] ConstantBuffer<GpuFrameCullUbo> frameUbo;

[[vk::binding(0, 4)]] Texture2D<float> hzb;
[[vk::binding(4, 4)]] StructuredBuffer<uint> visibleIdsA;
[[vk::binding(5, 4)]] StructuredBuffer<uint> meshCountsA;
[[vk::binding(6, 4)]] StructuredBuffer<uint> slotMesh;
[[vk::binding(7, 4)]] ConstantBuffer<HzbParams> hzbParams;

bool OccludedByCurrentHzb(uint id) {
    const HzbParams hp = hzbParams;

    const InstanceBounds b = bounds[id];
    const float3 mn = b.min.xyz;
    const float3 mx = b.max.xyz;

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
        const float4 clip = mul(hp.currentViewProj, float4(p, 1.0));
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
    if (maxExtent > 2.0) {
        level = int(ceil(log2(maxExtent))) - 1;
    }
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

[shader("compute")]
[numthreads(64, 1, 1)]
void compMain(uint3 id3 : SV_DispatchThreadID) {
    const uint slot = id3.x;
    if (slot >= hzbParams.params2.x)
        return;

    const uint meshId = slotMesh[slot];
    const MeshCullInfo geo = meshCullInfo[meshId];
    const uint local = slot - geo.base;
    if (local >= meshCountsA[meshId])
        return;

    const uint id = visibleIdsA[slot];
    // 这里不按 warp 聚合:前缀里的空洞让部分 lane 提前 return,lane 0 可能不活跃,
    // 聚合分支会漏掉整个 warp。逐线程原子加,量级很小。
    if (OccludedByCurrentHzb(id))
        return;
    uint outSlot;
    InterlockedAdd(meshCountsB[meshId], 1u, outSlot);
    visibleIdsB[geo.base + outSlot] = id;
}
