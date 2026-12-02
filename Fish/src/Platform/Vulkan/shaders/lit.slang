// 3D 光照管线:位置 + 法线 + 贴图,片元做一个方向光 + 环境光 + 三档级联阴影。
//
// 相机和阴影数据从 set 2 的 UBO 读;逐物体的 model/颜色/贴图槽位从 set 0 的 dynamic UBO 读。
// 颜色是线性值(交换链和贴图都是 sRGB,采样/写回由硬件转换)。

struct ObjectUbo {
    float4x4 model;
    float4   color;
    uint     texId;
    uint     samplerId;
    float4x4 normalMatrix;
};
[[vk::binding(0, 0)]] ConstantBuffer<ObjectUbo> ubo;

struct MainCameraUbo {
    float4x4 viewProj;
};
[[vk::binding(0, 2)]] ConstantBuffer<MainCameraUbo> mainCamera;

struct LightCascadeUbo {
    float4x4 cascadeVP[3];
    float4   splits;         // near, split0, split1, far
    float4   texelSizes;     // 三档纹素的世界尺寸
    float4   invResolutions; // 1 / 分辨率,PCF 的 uv 偏移用
    float4   lightDirection; // xyz = 世界空间光传播方向
    float4   lightColor;
    float4   ambientColor;
};
[[vk::binding(1, 2)]] ConstantBuffer<LightCascadeUbo> lightCascade;

[[vk::binding(0, 1)]] Texture2D<float4>       textures[];
[[vk::binding(1, 1)]] SamplerState            samplers[];
[[vk::binding(2, 1)]] Texture2D<float>        shadowMaps[3];
[[vk::binding(3, 1)]] SamplerComparisonState  shadowSamplerNearest;
[[vk::binding(4, 1)]] SamplerComparisonState  shadowSamplerLinear;

struct VSInput {
    float3 inPosition;
    float2 inTexCoord;
    float3 inNormal;
};

struct VSOutput {
    float4 pos : SV_Position;
    float2 fragTexCoord;
    float3 fragNormal;    // 世界空间,插值后要归一化
    float3 fragWorldPos;
    float  viewDepth;     // 透视下等于 clip.w
};

[shader("vertex")]
VSOutput vertMain(VSInput input) {
    VSOutput output;
    const float4 world = mul(ubo.model, float4(input.inPosition, 1.0));
    const float4 clip  = mul(mainCamera.viewProj, world);
    output.pos          = clip;
    output.viewDepth    = clip.w;
    output.fragTexCoord = input.inTexCoord;
    output.fragNormal   = mul((float3x3)ubo.normalMatrix, input.inNormal);
    output.fragWorldPos = world.xyz;
    return output;
}

// 近档:nearest 5×5,25 次比较。
float PCF_Nearest5x5(int index, float2 uv, float ref, float2 texelUv) {
    Texture2D<float> map = shadowMaps[NonUniformResourceIndex(index)];
    float sum = 0.0;
    [unroll]
    for (int y = -2; y <= 2; ++y) {
        [unroll]
        for (int x = -2; x <= 2; ++x) {
            sum += map.SampleCmpLevelZero(shadowSamplerNearest,
                uv + float2(x, y) * texelUv, ref);
        }
    }
    return sum / 25.0;
}

// 中档:linear 3×3,4 次 tap。
float PCF_Linear3x3(int index, float2 uv, float ref, float2 texelUv) {
    Texture2D<float> map = shadowMaps[NonUniformResourceIndex(index)];
    const float2 o = texelUv * 0.5;
    float sum = 0.0;
    sum += map.SampleCmpLevelZero(shadowSamplerLinear, uv + float2( o.x,  o.y), ref);
    sum += map.SampleCmpLevelZero(shadowSamplerLinear, uv + float2(-o.x,  o.y), ref);
    sum += map.SampleCmpLevelZero(shadowSamplerLinear, uv + float2( o.x, -o.y), ref);
    sum += map.SampleCmpLevelZero(shadowSamplerLinear, uv + float2(-o.x, -o.y), ref);
    return sum * 0.25;
}

// 远档:linear 2×2,1 次 tap。
float PCF_Linear2x2(int index, float2 uv, float ref) {
    Texture2D<float> map = shadowMaps[NonUniformResourceIndex(index)];
    return map.SampleCmpLevelZero(shadowSamplerLinear, uv, ref);
}

// 法线偏移后投到指定级联,再按该档的核做 PCF。
float EvaluateCascade(int index, float3 worldPos, float3 N, float c) {
    const float worldTexel = lightCascade.texelSizes[index];
    // 封闭几何靠阴影 pass 的背面深度压 acne,法线偏移先设为 0。
    // 以后遇到薄片/开放网格再从这里加回来。
    const float offset = 0.0 * worldTexel * sqrt(1.0 - c * c) / c;
    const float3 shadowWorld = worldPos + N * offset;

    const float4 clip = mul(lightCascade.cascadeVP[index], float4(shadowWorld, 1.0));
    const float2 uv   = clip.xy / clip.w * 0.5 + 0.5;
    const float  ref  = clip.z / clip.w - 1e-5;

    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ref > 1.0)
        return 1.0;

    const float2 texelUv = lightCascade.invResolutions[index];
    if (index == 0)
        return PCF_Nearest5x5(index, uv, ref, texelUv);
    if (index == 1)
        return PCF_Linear3x3(index, uv, ref, texelUv);
    return PCF_Linear2x2(index, uv, ref);
}

[shader("fragment")]
float4 fragMain(VSOutput vertIn) : SV_TARGET {
    float3 N = normalize(vertIn.fragNormal);
    float3 L = normalize(-lightCascade.lightDirection.xyz);

    float4 albedo = textures[NonUniformResourceIndex(ubo.texId)]
        .Sample(samplers[NonUniformResourceIndex(ubo.samplerId)], vertIn.fragTexCoord)
        * ubo.color;

    // cube 的顶点法线是 Assimp 平滑出来的角法线,平面上会插值出明暗渐变。
    // ddx/ddy 得到当前面的真实法线,光照和偏移都用它;N 只用来定朝向。
    const float3 flatNormal = normalize(cross(ddx(vertIn.fragWorldPos), ddy(vertIn.fragWorldPos)));
    const float3 offsetNormal = dot(flatNormal, N) < 0.0 ? -flatNormal : flatNormal;
    const float ndotl = max(dot(offsetNormal, L), 0.0);
    const float c = clamp(dot(offsetNormal, L), 0.2, 1.0);

    const float viewDepth = vertIn.viewDepth;
    const int cascade = viewDepth < lightCascade.splits.y ? 0
                      : (viewDepth < lightCascade.splits.z ? 1 : 2);

    float shadow = EvaluateCascade(cascade, vertIn.fragWorldPos, offsetNormal, c);

    // 每档最后 10% 视深和下一档混合,消掉纹素尺寸/核形状突变的接缝。
    if (cascade == 0) {
        const float band = 0.1 * (lightCascade.splits.y - lightCascade.splits.x);
        const float t = smoothstep(lightCascade.splits.y - band, lightCascade.splits.y, viewDepth);
        if (t > 0.0)
            shadow = lerp(shadow, EvaluateCascade(1, vertIn.fragWorldPos, offsetNormal, c), t);
    }
    else if (cascade == 1) {
        const float band = 0.1 * (lightCascade.splits.z - lightCascade.splits.y);
        const float t = smoothstep(lightCascade.splits.z - band, lightCascade.splits.z, viewDepth);
        if (t > 0.0)
            shadow = lerp(shadow, EvaluateCascade(2, vertIn.fragWorldPos, offsetNormal, c), t);
    }

    float3 lit = albedo.rgb * (lightCascade.ambientColor.rgb
        + lightCascade.lightColor.rgb * ndotl * shadow);
    return float4(lit, albedo.a);
}
