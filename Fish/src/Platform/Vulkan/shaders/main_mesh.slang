// 主 pass mesh shader:一个 mesh 工作组 = 一个可见 cluster。
// 解码 cluster 顶点/索引,做与 lit.slang VS 完全相同的顶点变换与输出属性,
// 之后走固定功能光栅化 + 现有 lit 的 fragMain 片元着色器(跨模块,按 Location 对齐)。
// 必须与 main_task.slang / lit.slang 的 VSOutput 字段顺序一致(location 0..4)。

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

static const uint k_MaxPayloadClusters = 128;

struct MainPayload {
    uint instanceId;
    uint visibleCount;       // 0xFFFFFFFF = 整级全部簇模式
    uint firstCluster;
    uint clusterIds[k_MaxPayloadClusters];
};

struct VSOutput {
    float4 pos : SV_Position;
    float2 fragTexCoord;
    float3 fragNormal;
    float3 fragWorldPos;
    float  viewDepth;
    nointerpolation uint instanceId;
};

[[vk::binding(0, 2)]] ConstantBuffer<MainCameraUbo> mainCamera;
[[vk::binding(0, 3)]] StructuredBuffer<InstanceData> instances;
[[vk::binding(1, 5)]] StructuredBuffer<ClusterDraw> clusterDraw;
[[vk::binding(3, 5)]] StructuredBuffer<float4> clusterVertexWords;
[[vk::binding(4, 5)]] StructuredBuffer<uint> clusterIndices;

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void meshMain(
    in uint3 gid : SV_GroupID,
    in uint tid : SV_GroupThreadID,
    in payload MainPayload payload,
    out vertices VSOutput verts[256],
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
        const float3 position = w0.xyz;
        const float2 uv = float2(w0.w, w1.x);
        const float3 normal = w1.yzw;

        const float4 world = mul(inst.model, float4(position, 1.0));
        const float4 clip = mul(mainCamera.viewProj, world);
        verts[i].pos = clip;
        verts[i].fragTexCoord = uv;
        verts[i].fragNormal = mul((float3x3)inst.normalMatrix, normal);
        verts[i].fragWorldPos = world.xyz;
        verts[i].viewDepth = clip.w;
        verts[i].instanceId = payload.instanceId;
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
