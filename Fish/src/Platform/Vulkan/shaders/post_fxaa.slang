// post pass 2:在编码空间做 FXAA,写 sRGB 交换链。
//
// 输入是 UNORM RT 里的编码值,阈值按常见的 FXAA 参数。输出前转回线性,
// 因为 sRGB attachment 会把片元输出当作线性再编码一次。

struct PostPushConstants {
    uint  frameSlot;
    float invWidth;
    float invHeight;
    float exposure;    // 与 tonemap 的 push constant 布局保持一致,本 pass 不使用
};
[[vk::push_constant]] ConstantBuffer<PostPushConstants> pc;

[[vk::binding(6, 1)]] Texture2D<float4> postLdr[2];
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

float Luma(float3 c) {
    return dot(c, float3(0.299, 0.587, 0.114));
}

float3 SrgbToLinear(float3 c) {
    const float3 lo = c / 12.92;
    const float3 hi = pow(max((c + 0.055) / 1.055, 0.0), 2.4);
    return lerp(hi, lo, step(c, 0.04045));
}

// FXAA 3.11 console 版本。9 次采样,阈值按编码空间调过。
float3 FxaaConsole(Texture2D<float4> src, float2 uv, float2 texel) {
    const float3 nw = src.Sample(postSampler, uv + float2(-1.0, -1.0) * texel).rgb;
    const float3 ne = src.Sample(postSampler, uv + float2( 1.0, -1.0) * texel).rgb;
    const float3 sw = src.Sample(postSampler, uv + float2(-1.0,  1.0) * texel).rgb;
    const float3 se = src.Sample(postSampler, uv + float2( 1.0,  1.0) * texel).rgb;
    const float3 m  = src.Sample(postSampler, uv).rgb;

    const float lnw = Luma(nw), lne = Luma(ne), lsw = Luma(sw), lse = Luma(se), lm = Luma(m);
    const float lumaMin = min(lm, min(min(lnw, lne), min(lsw, lse)));
    const float lumaMax = max(lm, max(max(lnw, lne), max(lsw, lse)));

    float2 dir;
    dir.x = -((lnw + lne) - (lsw + lse));
    dir.y =  ((lnw + lsw) - (lne + lse));

    const float dirReduce = max((lnw + lne + lsw + lse) * (0.25 * 0.125), 1.0 / 128.0);
    const float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * texel;

    const float3 a = 0.5 * (src.Sample(postSampler, uv + dir * (1.0 / 3.0 - 0.5)).rgb
                          + src.Sample(postSampler, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    const float3 b = a * 0.5 + 0.25 * (src.Sample(postSampler, uv - dir * 0.5).rgb
                                     + src.Sample(postSampler, uv + dir * 0.5).rgb);

    const float lb = Luma(b);
    // b 超出邻域亮度范围说明插值过头,退回 a。
    if (lb < lumaMin || lb > lumaMax)
        return a;
    return b;
}

[shader("fragment")]
float4 fragMain(VSOutput i) : SV_TARGET {
    Texture2D<float4> src = postLdr[NonUniformResourceIndex(pc.frameSlot)];
    const float3 encoded = FxaaConsole(src, i.uv, float2(pc.invWidth, pc.invHeight));
    return float4(SrgbToLinear(encoded), 1.0);
}
