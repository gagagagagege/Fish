// 阶段 1 剔除(配对 B 的保守宽剔除):一线程一实例。
// 视锥测试 +(可用时)上一帧 HZB 遮挡测试,已合并到一次遍历;输出名单 A。
// 分辨率未变、上一帧 HZB 有效时测上一帧 HZB:
//   - 眼点静止/纯旋转(|Δ|<=1e-4):与旧逻辑完全一致,直接用上一帧 VP 投影 AABB 查 max HZB。
//   - 相机平移(|Δ|>1e-4):保守平移路径。相机平移会让上一帧遮挡物在屏幕上产生相对视差,
//     用 min-HZB 查查询区域里最近的遮挡深度 d_min,按
//        偏移像素 ≈ f·|Δ|·(1/d_min - 1/d_far)
//     迭代扩张查询矩形(安全系数 + 固定像素余量),并按 2|Δ| 收紧纵向深度阈值;
//     不收敛/出屏/参数异常一律返回"不遮挡",绝不误剔。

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
    float4   params3;           // x=上一帧投影的像素焦距 f(像素/单位正切);其余保留
};

[[vk::binding(1, 3)]] StructuredBuffer<InstanceBounds> bounds;
[[vk::binding(2, 3)]] StructuredBuffer<uint> instanceMesh;
[[vk::binding(3, 3)]] StructuredBuffer<MeshCullInfo> meshCullInfo;
[[vk::binding(4, 3)]] RWStructuredBuffer<uint> meshCountsA;
[[vk::binding(5, 3)]] RWStructuredBuffer<uint> visibleIdsA;
[[vk::binding(7, 3)]] ConstantBuffer<GpuFrameCullUbo> frameUbo;

[[vk::binding(0, 4)]] Texture2D<float> hzb;
[[vk::binding(8, 4)]] Texture2D<float> hzbMin;
[[vk::binding(7, 4)]] ConstantBuffer<HzbParams> hzbParams;

// 平移路径的保守常量。
static const float k_TransMarginSafety = 2.0;  // 屏幕偏移安全系数
static const float k_TransPadPx        = 2.0;  // 额外像素余量(tile 对齐/取整)
static const float k_TransDepthFactor  = 2.0;  // 纵向深度余量 = 该系数 × |Δ|
static const int   k_TransMaxIter      = 4;    // 屏幕矩形扩张迭代上限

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

    // 上一帧投影在眼点处的 clip(用于透视深度换算:clip.w=0, clip.z=投影矩阵平移项 B)。
    const float4 clipEye = mul(hp.prevViewProj, float4(hp.prevEye.xyz, 1.0));
    const float projB = clipEye.z;

    float minX = 1e30, minY = 1e30, maxX = -1e30, maxY = -1e30;
    float nearDepth = 1e30;
    float nearView = 1e30;   // 最近角点的视图深度(clip.w)
    float farView  = 0.0;    // 最远角点的视图深度(clip.w)
    float projA = 0.0;       // ndc.z = projA + projB / viewDepth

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
        nearView = min(nearView, clip.w);
        farView = max(farView, clip.w);
        if (i == 0)
            projA = ndc.z - projB / clip.w;
    }

    const float3 deltaVec = hp.currentEye.xyz - hp.prevEye.xyz;
    const float delta = length(deltaVec);

    // 静止/纯旋转:保持原逻辑,结果与改动前逐位一致。
    if (delta <= 1e-4) {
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

    // ---- 相机平移:保守路径 ----
    // 需要透视投影(projB<0)才做深度换算;异常时保守不剔。
    if (abs(projB) < 1e-6 || hp.params3.x <= 0.0)
        return false;

    // 纵向:物体最近点与遮挡物各可能因平移靠近/远离 |Δ|,要求遮挡物至少近 2|Δ|。
    const float dTarget = nearView - k_TransDepthFactor * delta;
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
        // 扩张后超出屏幕(没有完整深度信息) -> 放弃剔除。
        if (qMinX < 0.0 || qMinY < 0.0 || qMaxX > screenW || qMaxY > screenH)
            return false;

        const float maxExtent = max(qMaxX - qMinX, qMaxY - qMinY);
        int level = 0;
        if (maxExtent > 2.0) {
            level = int(ceil(log2(maxExtent))) - 1;
        }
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

        // min-HZB 的 NDC 深度换算回视图深度 d_min(最近遮挡物)。
        const float denom = nearest - projA;
        float dMin = 1e30;
        if (abs(denom) > 1e-6)
            dMin = projB / denom;
        if (!(dMin > 0.0) || dMin > 1e30)
            dMin = 1e30;

        // 相对视差:偏移像素 ≈ f·|Δ|·(1/d_遮挡 - 1/d_物体);
        // d_遮挡 >= d_min、d_物体 <= farView -> 取 1/d_min - 1/farView 为上界。
        float invDiff = 1.0 / dMin - invFar;
        if (invDiff < 0.0)
            invDiff = 0.0;
        const float newMargin = focal * delta * invDiff * k_TransMarginSafety + k_TransPadPx;

        if (newMargin <= margin + 0.25) {
            // 矩形已覆盖本次 margin 所需的视差;farthest 已按扩张后的矩形查过。
            return farthest + 1e-5 < ndcThreshold;
        }
        margin = newMargin;
    }

    // 迭代不收敛:保守不剔。
    return false;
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
