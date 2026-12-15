// post pass 1:16F 线性 HDR -> ACES -> 手动 sRGB 编码,写 UNORM RT。
//
// 编码在这里做,是因为目标 RT 是 UNORM:下一个 pass 直接拿编码值做 FXAA 的
// 亮度比较。如果目标换成 sRGB attachment,硬件会再编码一次。

struct PostPushConstants {
    uint  frameSlot;   // 选 postColor[] 里属于当前帧槽的那张
    float invWidth;
    float invHeight;
    float exposure;    // 线性曝光系数,tonemap 前乘到 HDR 上
};
[[vk::push_constant]] ConstantBuffer<PostPushConstants> pc;

[[vk::binding(5, 1)]] Texture2D<float4> postColor[2];
[[vk::binding(8, 1)]] Texture2D<float4> bloomHalf[2];
[[vk::binding(9, 1)]] Texture2D<float4> bloomQuarter[2];
[[vk::binding(7, 1)]] SamplerState      postSampler;

static const float k_BloomIntensity = 0.2;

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
    const uint slot = NonUniformResourceIndex(pc.frameSlot);
    const float3 hdr = postColor[slot].Sample(postSampler, i.uv).rgb;
    // composite 折在这里:两级 bloom 各取一次线性采样,相加后按强度叠回 HDR。
    const float3 bloom = 0.5 * (
        bloomHalf[slot].Sample(postSampler, i.uv).rgb +
        bloomQuarter[slot].Sample(postSampler, i.uv).rgb);
    const float3 lit = hdr + bloom * k_BloomIntensity;
    return float4(LinearToSrgb(ACESFilm(lit * pc.exposure)), 1.0);
}
