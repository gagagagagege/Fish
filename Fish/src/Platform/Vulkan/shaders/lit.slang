// 3D 光照管线:位置 + 法线 + 贴图,片元做一个方向光 + 环境光 + 三档级联阴影。
//
// 相机和阴影数据从 set 2 的 UBO 读;逐物体的 model/颜色/贴图槽位从 set 0 的 dynamic UBO 读。
// 颜色是线性值(交换链和贴图都是 sRGB,采样/写回由硬件转换)。

struct ObjectUbo {
    float4x4 model;
    float4   color;
    uint     texId;
    uint     samplerId;
    uint     normalTexId;    // 88,~0u 表示没有法线贴图
    uint     normalSamplerId;// 92
    float    roughness;      // 96
    float    metallic;       // 100
    float4x4 normalMatrix;   // 112,std140 的 16B 对齐
};
[[vk::binding(0, 0)]] ConstantBuffer<ObjectUbo> ubo;

struct MainCameraUbo {
    float4x4 viewProj;
    float4   cameraPosition; // xyz = 世界空间相机位置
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

// ---- GGX / Cook-Torrance ----

static const float k_Pi = 3.14159265359;

// 法线分布。alpha = roughness^2。
float DistributionGGX(float3 N, float3 H, float alpha) {
    const float a2 = alpha * alpha;
    const float ndoth = saturate(dot(N, H));
    const float d = ndoth * ndoth * (a2 - 1.0) + 1.0;
    return a2 / (k_Pi * d * d);
}

// 高度相关 Smith 的可见性项,已经含 1 / (4 * NdotL * NdotV)。
float VisibilitySmithGGXCorrelated(float NdotV, float NdotL, float alpha) {
    const float a2 = alpha * alpha;
    const float gv = NdotL * sqrt(NdotV * NdotV * (1.0 - a2) + a2);
    const float gl = NdotV * sqrt(NdotL * NdotL * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-6);
}

float3 FresnelSchlick(float cosTheta, float3 F0) {
    return F0 + (1.0 - F0) * pow(saturate(1.0 - cosTheta), 5.0);
}

// 由屏幕空间的位置/UV 导数构造切线基。平面三角形上精确;
// UV 接缝那一圈像素的导数会跳变。B 的符号带上 UV 行列式,镜像 UV 也对。
void CotangentFrame(float3 N, float3 worldPos, float2 uv, out float3 T, out float3 B) {
    const float3 dp1 = ddx(worldPos);
    const float3 dp2 = ddy(worldPos);
    const float2 du1 = ddx(uv);
    const float2 du2 = ddy(uv);
    const float det = du1.x * du2.y - du2.x * du1.y;

    if (abs(det) < 1e-8) {
        // UV 退化时没有唯一解,取任意一组和 N 正交的基。
        const float3 axis = abs(N.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        T = normalize(cross(axis, N));
        B = cross(N, T);
        return;
    }

    const float r = 1.0 / det;
    T = normalize((dp1 * du2.y - dp2 * du1.y) * r);
    B = normalize((dp2 * du1.x - dp1 * du2.x) * r);
}

[shader("fragment")]
float4 fragMain(VSOutput vertIn) : SV_TARGET {
    const float3 Ng = normalize(vertIn.fragNormal);
    const float3 L  = normalize(-lightCascade.lightDirection.xyz);
    const float3 V  = normalize(mainCamera.cameraPosition.xyz - vertIn.fragWorldPos);

    float4 albedo = textures[NonUniformResourceIndex(ubo.texId)]
        .Sample(samplers[NonUniformResourceIndex(ubo.samplerId)], vertIn.fragTexCoord)
        * ubo.color;

    // cube 的顶点法线是 Assimp 平滑出来的角法线,平面上会插值出明暗渐变,
    // 所以平面几何用 ddx/ddy 重建的面法线。球体这类光滑几何要用插值法线,
    // 否则一个三角面一个亮度。有法线贴图的一律按光滑表面处理(地面两者一致)。
    const float3 flatNormal = normalize(cross(ddx(vertIn.fragWorldPos), ddy(vertIn.fragWorldPos)));
    float3 N = (ubo.normalTexId != 0xFFFFFFFFu)
        ? Ng
        : (dot(flatNormal, Ng) < 0.0 ? -flatNormal : flatNormal);

    // 切线空间法线:把贴图里的方向转到世界空间。没有法线贴图时 N 保持几何法线。
    if (ubo.normalTexId != 0xFFFFFFFFu) {
        const float3 nTs = textures[NonUniformResourceIndex(ubo.normalTexId)]
            .Sample(samplers[NonUniformResourceIndex(ubo.normalSamplerId)], vertIn.fragTexCoord)
            .xyz * 2.0 - 1.0;
        float3 T, B;
        CotangentFrame(N, vertIn.fragWorldPos, vertIn.fragTexCoord, T, B);
        N = normalize(T * nTs.x + B * nTs.y + N * nTs.z);
    }
    const float NdotL = saturate(dot(N, L));
    const float c = clamp(dot(N, L), 0.2, 1.0);

    const float viewDepth = vertIn.viewDepth;
    const int cascade = viewDepth < lightCascade.splits.y ? 0
                      : (viewDepth < lightCascade.splits.z ? 1 : 2);

    float shadow = EvaluateCascade(cascade, vertIn.fragWorldPos, N, c);

    // 每档最后 10% 视深和下一档混合,消掉纹素尺寸/核形状突变的接缝。
    if (cascade == 0) {
        const float band = 0.1 * (lightCascade.splits.y - lightCascade.splits.x);
        const float t = smoothstep(lightCascade.splits.y - band, lightCascade.splits.y, viewDepth);
        if (t > 0.0)
            shadow = lerp(shadow, EvaluateCascade(1, vertIn.fragWorldPos, N, c), t);
    }
    else if (cascade == 1) {
        const float band = 0.1 * (lightCascade.splits.z - lightCascade.splits.y);
        const float t = smoothstep(lightCascade.splits.z - band, lightCascade.splits.z, viewDepth);
        if (t > 0.0)
            shadow = lerp(shadow, EvaluateCascade(2, vertIn.fragWorldPos, N, c), t);
    }

    // roughness 下限 0.045:alpha 到 0 时 D 在 H = N 处除零。
    const float roughness = clamp(ubo.roughness, 0.045, 1.0);
    const float alpha = roughness * roughness;
    const float metallic = saturate(ubo.metallic);
    const float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo.rgb, metallic);

    const float3 H = normalize(V + L);
    const float NdotV = max(dot(N, V), 1e-4);
    const float3 F = FresnelSchlick(saturate(dot(H, V)), F0);
    // 金属没有漫反射;电介质的漫反射按 (1 - F) 让出能量给镜面。
    const float3 kD = (1.0 - F) * (1.0 - metallic);
    const float3 specular = DistributionGGX(N, H, alpha)
        * VisibilitySmithGGXCorrelated(NdotV, NdotL, alpha) * F;

    // 旧公式的漫反射没有 1/PI,这里把光强乘 PI 保持同样的曝光。
    const float3 radiance = lightCascade.lightColor.rgb * k_Pi;
    const float3 direct = (kD * albedo.rgb / k_Pi + specular) * radiance * NdotL * shadow;
    const float3 ambient = kD * albedo.rgb * lightCascade.ambientColor.rgb;

    return float4(direct + ambient, albedo.a);
}
