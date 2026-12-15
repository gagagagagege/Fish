// bloom pass 2:bloomHalf(1/2) -> bloomQuarter(1/4),4 个 tap 盒式降采样。

struct PostPushConstants {
    uint  frameSlot;
    float invWidth;
    float invHeight;
    float exposure;    // 与 tonemap 的 push constant 布局保持一致,本 pass 不使用
};
[[vk::push_constant]] ConstantBuffer<PostPushConstants> pc;

[[vk::binding(8, 1)]] Texture2D<float4> bloomHalf[2];
[[vk::binding(7, 1)]] SamplerState      postSampler;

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
    Texture2D<float4> src = bloomHalf[NonUniformResourceIndex(pc.frameSlot)];
    // 源图是半分辨率:它的一个 texel 在 uv 里是 2/fullWidth。
    // 取 2×2 块中心,偏移 ±0.5 个半分辨率 texel = ±1/fullWidth。
    const float2 tap = float2(pc.invWidth, pc.invHeight);
    float3 c = 0.25 * (
        src.Sample(postSampler, i.uv + float2( tap.x,  tap.y)).rgb +
        src.Sample(postSampler, i.uv + float2(-tap.x,  tap.y)).rgb +
        src.Sample(postSampler, i.uv + float2( tap.x, -tap.y)).rgb +
        src.Sample(postSampler, i.uv + float2(-tap.x, -tap.y)).rgb);
    return float4(c, 1.0);
}
