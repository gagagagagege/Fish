// post pass 1:16F 线性 HDR -> ACES -> 手动 sRGB 编码,写 UNORM RT。
//
// 编码在这里做,是因为目标 RT 是 UNORM:下一个 pass 直接拿编码值做 FXAA 的
// 亮度比较。如果目标换成 sRGB attachment,硬件会再编码一次。

struct PostPushConstants {
    uint  frameSlot;   // 选 postColor[] 里属于当前帧槽的那张
    float invWidth;
    float invHeight;
};
[[vk::push_constant]] ConstantBuffer<PostPushConstants> pc;

[[vk::binding(5, 1)]] Texture2D<float4> postColor[2];
[[vk::binding(7, 1)]] SamplerState      postSampler;

struct VSOutput {
    float4 pos : SV_Position;
    float2 uv;
};

// 3 个顶点覆盖全屏。uv(0,0) 对应 NDC(-1,-1),也就是图像左上角。
[shader("vertex")]
VSOutput vertMain(uint id : SV_VertexID) {
    VSOutput o;
    const float2 uv = float2((id << 1) & 2, id & 2);
    o.uv  = uv;
    o.pos = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

// Narkowicz 的 ACES 拟合。输入线性 HDR,输出 [0,1]。
float3 ACESFilm(float3 x) {
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float3 LinearToSrgb(float3 c) {
    const float3 lo = c * 12.92;
    const float3 hi = 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055;
    return lerp(hi, lo, step(c, 0.0031308));
}

[shader("fragment")]
float4 fragMain(VSOutput i) : SV_TARGET {
    const float3 hdr = postColor[NonUniformResourceIndex(pc.frameSlot)]
        .Sample(postSampler, i.uv).rgb;
    return float4(LinearToSrgb(ACESFilm(hdr)), 1.0);
}
