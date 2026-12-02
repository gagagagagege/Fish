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

struct LightCascadeUbo {
    float4x4 cascadeVP[3];
    float4   splits;
    float4   texelSizes;
    float4   invResolutions;
    float4   lightDirection;
    float4   lightColor;
    float4   ambientColor;
};
[[vk::binding(1, 2)]] ConstantBuffer<LightCascadeUbo> lightCascade;

[shader("vertex")]
float4 vertMain(float3 inPosition : POSITION) : SV_Position {
    const float4 world = mul(ubo.model, float4(inPosition, 1.0));
    return mul(lightCascade.cascadeVP[pc.cascadeIndex], world);
}

[shader("fragment")]
void fragMain() {}
