// 阴影 pass:只写深度,不产生颜色。
//
// 顶点输入只有位置。级联 VP 从 set 2 的 light UBO 读,用 push constant 里的
// cascadeIndex 选 —— 三个级联渲染时各推一次。

struct PushConstants {
    uint cascadeIndex;
};
[[vk::push_constant]] ConstantBuffer<PushConstants> pc;

struct ObjectUbo {
    float4x4 model;
};
[[vk::binding(0, 0)]] ConstantBuffer<ObjectUbo> ubo;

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
float4 vertMain(float3 inPosition : POSITION) : SV_Position {
    const float4 world = mul(ubo.model, float4(inPosition, 1.0));
    return mul(getShadowVP(pc.cascadeIndex), world);
}

[shader("fragment")]
void fragMain() {}
