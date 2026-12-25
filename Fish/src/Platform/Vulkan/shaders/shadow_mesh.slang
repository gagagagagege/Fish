// 阴影 pass mesh shader:一 mesh 工作组 = 一个簇;用与 shadow.slang 相同的阴影 VP
// (push constant view 选 cascadeVP / pointFaceVP)输出深度。不产生颜色。
// 按 -emit-spirv-via-glsl -stage mesh 独立编译。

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

struct ClusterDraw {
    uint vertexOffset;
    uint vertexCount;
    uint indexOffset;
    uint indexCount;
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

struct VOut {
    float4 pos : SV_Position;
};

[[vk::binding(1, 2)]] ConstantBuffer<LightCascadeUbo> lightCascade;
[[vk::binding(0, 3)]] StructuredBuffer<InstanceData> instances;
[[vk::binding(1, 5)]] StructuredBuffer<ClusterDraw> clusterDraw;
[[vk::binding(3, 5)]] StructuredBuffer<float4> clusterVertexWords;
[[vk::binding(4, 5)]] StructuredBuffer<uint> clusterIndices;

float4x4 getShadowVP(uint index) {
    if (index < 3)
        return lightCascade.cascadeVP[index];
    return lightCascade.pointFaceVP[index - 3];
}

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void meshMain(
    in uint3 gid : SV_GroupID,
    in uint tid : SV_GroupThreadID,
    in payload ShadowPayload payload,
    out vertices VOut verts[256],
    out indices uint3 tris[128])
{
    if (gid.x >= payload.clusterCount) {
        SetMeshOutputCounts(0, 0);
        return;
    }
    const uint clusterId = payload.firstCluster + gid.x;
    const ClusterDraw d = clusterDraw[clusterId];
    const uint V = min(d.vertexCount, 256u);
    const uint T = min(d.indexCount / 3u, 128u);
    SetMeshOutputCounts(V, T);

    const InstanceData inst = instances[payload.instanceId];
    const float4x4 vp = getShadowVP(pc.view);
    for (uint i = tid; i < V; i += 64) {
        const uint gv = d.vertexOffset + i;
        const float4 w0 = clusterVertexWords[gv * 2 + 0];
        const float4 world = mul(inst.model, float4(w0.xyz, 1.0));
        verts[i].pos = mul(vp, world);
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
