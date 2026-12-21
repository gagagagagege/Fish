// 阶段 1 剔除(配对 B 的保守宽剔除):一线程一实例。
// 视锥测试 +(可用时)上一帧 HZB 遮挡测试,已合并到一次遍历;输出名单 A。
// 仅当相机眼点与上一帧相同(纯旋转/静止)、分辨率未变、上一帧 HZB 有效时才测 HZB;
// 否则退化为只做视锥,绝不误剔。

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
    float4x4 prevViewProj;      // 上一帧的 viewProj(生成上一帧 HZB 的那套投影)
    float4x4 currentViewProj;
    float4   prevEye;           // xyz = 上一帧相机位置
    float4   currentEye;
    float4   params;            // x=hzbBaseW, y=hzbBaseH, z=mipCount, w=1 表示启用上一帧 HZB 测试
    float4   params2;           // x=instanceCount, y=meshCount, z=screenW, w=screenH
};

[[vk::binding(1, 3)]] StructuredBuffer<InstanceBounds> bounds;
[[vk::binding(2, 3)]] StructuredBuffer<uint> instanceMesh;
[[vk::binding(3, 3)]] StructuredBuffer<MeshCullInfo> meshCullInfo;
[[vk::binding(4, 3)]] RWStructuredBuffer<uint> meshCountsA;
[[vk::binding(5, 3)]] RWStructuredBuffer<uint> visibleIdsA;
[[vk::binding(7, 3)]] ConstantBuffer<GpuFrameCullUbo> frameUbo;

[[vk::binding(0, 4)]] Texture2D<float> hzb;
[[vk::binding(7, 4)]] ConstantBuffer<HzbParams> hzbParams;

bool InFrustum(uint id, uint view) {
    const InstanceBounds b = bounds[id];
    const float3 center = (b.min.xyz + b.max.xyz) * 0.5;
    const float3 extent = (b.max.xyz - b.min.xyz) * 0.5;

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

// 返回 true 表示可保守判定为被遮挡。
bool OccludedByPrevHzb(uint id) {
    const HzbParams hp = hzbParams;
    if (hp.params.w < 0.5)
        return false;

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
        const float4 clip = mul(hp.prevViewProj, float4(p, 1.0));
        if (clip.w <= 1e-4)
            return false;
        const float3 ndc = clip.xyz / clip.w;
        if (ndc.z < 0.0 || ndc.z > 1.0)
            return false;
        const float px = (ndc.x * 0.5 + 0.5) * screenW;
        const float py = (ndc.y * 0.5 + 0.5) * screenH;
        // 上一帧屏幕外/贴边没有完整深度信息,保守不剔。
        if (px < 0.0 || py < 0.0 || px > screenW || py > screenH)
            return false;
        minX = min(minX, px);
        maxX = max(maxX, px);
        minY = min(minY, py);
        maxY = max(maxY, py);
        nearDepth = min(nearDepth, ndc.z);
    }

    const float maxExtent = max(maxX - minX, maxY - minY);
    // HZB mip k 一个纹素覆盖屏幕 2^(k+1) 像素;选块大小 >= 矩形长边的级。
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

    // [0,1] 深度越小越近;hzb 存块内最远深度。最远遮挡深度仍比物体最近点近 -> 全被挡。
    return farthest + 1e-5 < nearDepth;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void compMain(uint3 id3 : SV_DispatchThreadID) {
    const uint id = id3.x;
    if (id >= frameUbo.instanceCount)
        return;
    if (frameUbo.castersOnly != 0 && bounds[id].min.w < 0.5)
        return;

    const uint meshId = instanceMesh[id];
    const bool visible = InFrustum(id, 0) && !OccludedByPrevHzb(id);

    if (!WaveActiveAllEqual(meshId)) {
        if (!visible)
            return;
        uint slot;
        InterlockedAdd(meshCountsA[meshId], 1u, slot);
        visibleIdsA[meshCullInfo[meshId].base + slot] = id;
        return;
    }

    const uint visibleCount = WaveActiveSum(visible ? 1u : 0u);
    if (visibleCount == 0)
        return;

    uint warpBase = 0;
    if (WaveGetLaneIndex() == 0)
        InterlockedAdd(meshCountsA[meshId], visibleCount, warpBase);
    warpBase = WaveReadLaneAt(warpBase, 0);

    if (visible) {
        const uint localSlot = WavePrefixSum(visible ? 1u : 0u);
        visibleIdsA[meshCullInfo[meshId].base + warpBase + localSlot] = id;
    }
}
