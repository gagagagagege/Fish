// bloom pass 1:从 16F 主图取 4 个 tap 降采样(1/2 分辨率),按亮度做软阈值。
//
// 阈值 1.0 必须高于雾色 0.8,否则整个远景都会发光。knee 0.1 让 1.0~1.1 平滑过渡。

struct PostPushConstants {
    uint  frameSlot;
    float invWidth;
    float invHeight;
    float exposure;    // 与 tonemap 的 push constant 布局保持一致,本 pass 不使用
};
[[vk::push_constant]] ConstantBuffer<PostPushConstants> pc;

[[vk::binding(5, 1)]] Texture2D<float4> postColor[2];
[[vk::binding(7, 1)]] SamplerState      postSampler;

static const float k_Threshold = 1.0;
static const float k_Knee      = 0.1;

struct VSOutput {
    float4 pos : SV_Position;
    float2 uv;
};

[shader("vertex")]
VSOutput vertMain(uint id : SV_VertexID) {
    VSOutput o;
    const float2 uv = float2((id << 1) & 2, id & 2);
    o.uv  = uv;
    o.pos = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

[shader("fragment")]
float4 fragMain(VSOutput i) : SV_TARGET {
    Texture2D<float4> src = postColor[NonUniformResourceIndex(pc.frameSlot)];
    // 目标像素是 1/2 分辨率,对应的源图 2×2 块中心各取一次(偏移 ±0.5 源 texel)。
    const float2 halfTexel = float2(pc.invWidth, pc.invHeight) * 0.5;
    float3 c = 0.25 * (
        src.Sample(postSampler, i.uv + float2( halfTexel.x,  halfTexel.y)).rgb +
        src.Sample(postSampler, i.uv + float2(-halfTexel.x,  halfTexel.y)).rgb +
        src.Sample(postSampler, i.uv + float2( halfTexel.x, -halfTexel.y)).rgb +
        src.Sample(postSampler, i.uv + float2(-halfTexel.x, -halfTexel.y)).rgb);

    const float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    const float w    = saturate((luma - k_Threshold) / k_Knee);
    return float4(c * w, 1.0);
}
