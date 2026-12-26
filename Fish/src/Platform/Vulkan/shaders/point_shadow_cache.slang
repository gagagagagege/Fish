// 点光静态缓存的 LOD 统计/快照:
//   对每盏点光,遍历光球内(castsShadow 且 AABB 与灯球相交)的实例:
//   - redrawMask 里置位的灯:把当前 lodState 写进 cacheLod(作为本次重画使用的 c_i);
//   - 没置位的灯:算 max |当前 lodState - cacheLod| 写进 stats[l]。
// 一帧一次 dispatch;stats 拷回 CPU 后决定下一帧是否整盏灯重画。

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
};

struct PointCachePush {
    uint redrawMask;
    uint instanceCount;
    uint stride;
    uint pad;
};
[[vk::push_constant]] ConstantBuffer<PointCachePush> pc;

[[vk::binding(1, 2)]] ConstantBuffer<LightCascadeUbo> lightCascade;
[[vk::binding(1, 3)]] StructuredBuffer<InstanceBounds> bounds;
[[vk::binding(0, 6)]] StructuredBuffer<uint> lodState;
[[vk::binding(2, 6)]] RWStructuredBuffer<uint> cacheLod;
[[vk::binding(3, 6)]] RWStructuredBuffer<uint> stats;

[shader("compute")]
[numthreads(64, 1, 1)]
void compMain(uint3 id3 : SV_DispatchThreadID) {
    const uint id = id3.x;
    if (id >= pc.instanceCount)
        return;
    const InstanceBounds b = bounds[id];
    if (b.min.w < 0.5)
        return;
    const float3 bmin = b.min.xyz;
    const float3 bmax = b.max.xyz;
    const uint cur = lodState[id];
    for (uint l = 0; l < lightCascade.pointLightCount; ++l) {
        const float4 pr = lightCascade.pointLights[l].positionRadius;
        const float3 closest = clamp(pr.xyz, bmin, bmax);
        const float3 d = pr.xyz - closest;
        if (dot(d, d) > pr.w * pr.w)
            continue;
        const uint idx = l * pc.stride + id;
        if ((pc.redrawMask & (1u << l)) != 0) {
            cacheLod[idx] = cur;
        } else {
            const uint cached = cacheLod[idx];
            const uint diff = cur > cached ? cur - cached : cached - cur;
            if (diff >= 2u) {
                uint oldValue;
                InterlockedMax(stats[l], diff, oldValue);
            }
        }
    }
}
