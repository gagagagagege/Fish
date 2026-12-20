// 阴影 pass:只写深度,不产生颜色。
//
// 顶点输入只有位置。Per-instance model 从 set 3 的 instances SSBO 读(元素布局和
// lit.slang 逐字节一致,192B,这里只用 model);实例下标经 visibleIds[slot] 间接取,
// slot = SV_InstanceID + SV_StartInstanceLocation,和主 pass 同一套取法。
// 级联/点光面的 VP 从 set 2 的 light UBO 读,用 push constant 里的 matrixIndex 选
// —— 27 个 view 渲染时各推一次。

struct InstanceData {
    float4x4 model;           // 0
    float4   color;           // 64
    uint     texId;           // 80
    uint     samplerId;       // 84
    uint     normalTexId;     // 88
    uint     normalSamplerId; // 92
    float    roughness;       // 96
    float    metallic;        // 100
    float    pad0;            // 104
    float    pad1;            // 108
    float4x4 normalMatrix;    // 112
    float3   emissive;        // 176
    float    pad2;            // 188
};
[[vk::binding(0, 3)]] StructuredBuffer<InstanceData> instances;
[[vk::binding(5, 3)]] StructuredBuffer<uint> visibleIds;

struct PushConstants {
    uint cascadeIndex;
};
[[vk::push_constant]] ConstantBuffer<PushConstants> pc;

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
[[vk::binding(1, 2)]] ConstantBuffer<LightCascadeUbo> lightCascade;

float4x4 getShadowVP(uint index) {
    if (index < 3)
        return lightCascade.cascadeVP[index];
    return lightCascade.pointFaceVP[index - 3];
}

[shader("vertex")]
float4 vertMain(float3 inPosition : POSITION,
                uint instanceId : SV_InstanceID,
                uint startInstance : SV_StartInstanceLocation) : SV_Position {
    const uint slot = instanceId + startInstance;
    const uint id = visibleIds[slot];
    const InstanceData inst = instances[id];
    const float4 world = mul(inst.model, float4(inPosition, 1.0));
    return mul(getShadowVP(pc.cascadeIndex), world);
}

[shader("fragment")]
void fragMain() {}
