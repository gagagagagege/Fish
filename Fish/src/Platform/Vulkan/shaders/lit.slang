// 3D 光照管线:位置 + 法线 + 贴图,片元做一个方向光 + 环境光 + 三档级联阴影。
//
// 相机和阴影数据从 set 2 的 UBO 读;逐物体的 model/颜色/贴图槽位从 set 3 的
// StructuredBuffer 读。元素布局和 C++ ObjectUbo 逐字节一致(192B),用显式填充
// 钉住 104~112 和 188~192 两段空洞,不依赖编译器对 float3 的对齐规则。
// 颜色是线性值(交换链和贴图都是 sRGB,采样/写回由硬件转换)。

struct InstanceData {
    float4x4 model;           // 0
    float4   color;           // 64
    uint     texId;           // 80
    uint     samplerId;       // 84
    uint     normalTexId;     // 88,~0u 表示没有法线贴图
    uint     normalSamplerId; // 92
    float    roughness;       // 96
    float    metallic;        // 100
    float    pad0;            // 104
    float    pad1;            // 108
    float4x4 normalMatrix;    // 112
    float3   emissive;        // 176,自发光
    float    pad2;            // 188,补到 192
};
[[vk::binding(0, 3)]] StructuredBuffer<InstanceData> instances;
// 剔除后的可见列表:每 mesh 预留 total 个槽位,前 count 个有效,存实例表下标。
[[vk::binding(5, 3)]] StructuredBuffer<uint> visibleIds;

struct MainCameraUbo {
    float4x4 viewProj;
    float4   cameraPosition; // xyz = 世界空间相机位置
};
[[vk::binding(0, 2)]] ConstantBuffer<MainCameraUbo> mainCamera;

struct PointLightUbo {
    float4 positionRadius;    // xyz = 世界空间位置,w = 半径
    float4 color;             // rgb = 颜色(强度已乘进来),w = 1
};

struct LightCascadeUbo {
    float4x4 cascadeVP[3];
    float4   splits;         // near, split0, split1, far
    float4   texelSizes;     // 三档纹素的世界尺寸
    float4   invResolutions; // 1 / 分辨率,PCF 的 uv 偏移用
    float4   lightDirection; // xyz = 世界空间光传播方向
    float4   lightColor;
    float4   ambientColor;
    uint     pointLightCount;
    PointLightUbo pointLights[4];
    float4x4 pointFaceVP[24];
};
[[vk::binding(1, 2)]] ConstantBuffer<LightCascadeUbo> lightCascade;

[[vk::binding(0, 1)]] Texture2D<float4>       textures[];
[[vk::binding(1, 1)]] SamplerState            samplers[];
[[vk::binding(2, 1)]] Texture2D<float>        shadowMaps[3];
[[vk::binding(4, 1)]] SamplerComparisonState  shadowSamplerLinear;
[[vk::binding(10, 1)]] TextureCube<float>     pointShadowMaps[4];
[[vk::binding(11, 1)]] SamplerComparisonState pointShadowSampler;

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
    uint   instanceId;    // 实例表下标,整数输出按 flat 插值传给片元
};

[shader("vertex")]
VSOutput vertMain(VSInput input, uint instanceId : SV_InstanceID,
                  uint startInstance : SV_StartInstanceLocation) {
    VSOutput output;
    // 间接绘制里 firstInstance = 该 mesh 的 base;槽位先查可见列表得到实例表下标。
    const uint slot = instanceId + startInstance;
    const uint id = visibleIds[slot];
    const InstanceData inst = instances[id];
    const float4 world = mul(inst.model, float4(input.inPosition, 1.0));
    const float4 clip  = mul(mainCamera.viewProj, world);
    output.pos          = clip;
    output.viewDepth    = clip.w;
    output.fragTexCoord = input.inTexCoord;
    output.fragNormal   = mul((float3x3)inst.normalMatrix, input.inNormal);
    output.fragWorldPos = world.xyz;
    output.instanceId   = id;
    return output;
}

// 近档:linear 4 次 tap,偏移 ±1 texel,有效覆盖约 4×4~5×5。
float PCF_LinearNear(int index, float2 uv, float ref, float2 texelUv) {
    Texture2D<float> map = shadowMaps[NonUniformResourceIndex(index)];
    const float2 o = texelUv;
    float sum = 0.0;
    sum += map.SampleCmpLevelZero(shadowSamplerLinear, uv + float2( o.x,  o.y), ref);
    sum += map.SampleCmpLevelZero(shadowSamplerLinear, uv + float2(-o.x,  o.y), ref);
    sum += map.SampleCmpLevelZero(shadowSamplerLinear, uv + float2( o.x, -o.y), ref);
    sum += map.SampleCmpLevelZero(shadowSamplerLinear, uv + float2(-o.x, -o.y), ref);
    return sum * 0.25;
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
    // 阴影 pass 写正面深度;自阴影靠法线偏移压:把接收点沿法线推出表面。
    const float offset = 1.0 * worldTexel * sqrt(1.0 - c * c) / c;
    const float3 shadowWorld = worldPos + N * offset;

    const float4 clip = mul(lightCascade.cascadeVP[index], float4(shadowWorld, 1.0));
    const float2 uv   = clip.xy / clip.w * 0.5 + 0.5;
    const float  ref  = clip.z / clip.w - 1e-5;

    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ref > 1.0)
        return 1.0;

    const float2 texelUv = lightCascade.invResolutions[index];
    if (index == 0)
        return PCF_LinearNear(index, uv, ref, texelUv);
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
    const InstanceData inst = instances[vertIn.instanceId];
    const float3 Ng = normalize(vertIn.fragNormal);
    const float3 L  = normalize(-lightCascade.lightDirection.xyz);
    const float3 V  = normalize(mainCamera.cameraPosition.xyz - vertIn.fragWorldPos);

    float4 albedo = textures[NonUniformResourceIndex(inst.texId)]
        .Sample(samplers[NonUniformResourceIndex(inst.samplerId)], vertIn.fragTexCoord)
        * inst.color;

    // cube 的顶点法线是 Assimp 平滑出来的角法线,平面上会插值出明暗渐变,
    // 所以平面几何用 ddx/ddy 重建的面法线。球体这类光滑几何要用插值法线,
    // 否则一个三角面一个亮度。有法线贴图的一律按光滑表面处理(地面两者一致)。
    const float3 flatNormal = normalize(cross(ddx(vertIn.fragWorldPos), ddy(vertIn.fragWorldPos)));
    float3 N = (inst.normalTexId != 0xFFFFFFFFu)
        ? Ng
        : (dot(flatNormal, Ng) < 0.0 ? -flatNormal : flatNormal);

    // 切线空间法线:把贴图里的方向转到世界空间。没有法线贴图时 N 保持几何法线。
    if (inst.normalTexId != 0xFFFFFFFFu) {
        const float3 nTs = textures[NonUniformResourceIndex(inst.normalTexId)]
            .Sample(samplers[NonUniformResourceIndex(inst.normalSamplerId)], vertIn.fragTexCoord)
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
    const float roughness = clamp(inst.roughness, 0.045, 1.0);
    const float alpha = roughness * roughness;
    const float metallic = saturate(inst.metallic);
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
    float3 direct = (kD * albedo.rgb / k_Pi + specular) * radiance * NdotL * shadow;

    // ---- 逐盏点光:直接光贡献累加到 direct ----
    for (uint i = 0; i < lightCascade.pointLightCount; ++i) {
        const float3 lightPos = lightCascade.pointLights[i].positionRadius.xyz;
        const float radius = lightCascade.pointLights[i].positionRadius.w;
        const float3 toLight = lightPos - vertIn.fragWorldPos;
        const float d2 = dot(toLight, toLight);
        const float r2 = radius * radius;
        if (d2 <= 1e-8 || d2 >= r2)
            continue;

        const float d = sqrt(d2);
        const float3 Lp = toLight / d;
        const float q = d2 / r2;
        const float window = saturate(1.0 - q * q);
        const float attenuation = window * window / max(d2, 1e-4);

        // 方案 B:按方向选 cube 面,再用该面的 VP 投影出与阴影图同尺度的深度。
        // 和方向光级联一样先做法线偏移,压掉墙面贴近灯时的自阴影 acne。
        const float3 dirFromLight = -Lp;
        const float3 dirAbs = abs(dirFromLight);
        const float majorAxis = max(dirAbs.x, max(dirAbs.y, dirAbs.z));
        const float worldTexel = 2.0 * d * majorAxis / 512.0;
        const float c = clamp(dot(N, Lp), 0.2, 1.0);
        const float normalOffset = worldTexel * sqrt(1.0 - c * c) / c;
        const float3 shadowWorld = vertIn.fragWorldPos + N * normalOffset;

        const float3 shadowToLight = lightPos - shadowWorld;
        const float3 shadowDirToFrag = -normalize(shadowToLight);
        const float3 a = abs(shadowDirToFrag);
        uint face;
        if (a.x >= a.y && a.x >= a.z)
            face = (shadowDirToFrag.x > 0.0) ? 0u : 1u;
        else if (a.y >= a.z)
            face = (shadowDirToFrag.y > 0.0) ? 2u : 3u;
        else
            face = (shadowDirToFrag.z > 0.0) ? 4u : 5u;

        const float4 clip = mul(lightCascade.pointFaceVP[i * 6 + face],
            float4(shadowWorld, 1.0));
        const float ref = clip.z / clip.w - 1e-4;
        const float pointShadow = pointShadowMaps[NonUniformResourceIndex(i)]
            .SampleCmpLevelZero(pointShadowSampler, shadowDirToFrag, ref);

        const float NdotLp = saturate(dot(N, Lp));
        const float3 Hp = normalize(V + Lp);
        const float3 Fp = FresnelSchlick(saturate(dot(Hp, V)), F0);
        const float3 kDp = (1.0 - Fp) * (1.0 - metallic);
        const float3 specP = DistributionGGX(N, Hp, alpha)
            * VisibilitySmithGGXCorrelated(NdotV, NdotLp, alpha) * Fp;
        const float3 radianceP = lightCascade.pointLights[i].color.rgb * k_Pi * attenuation;
        direct += (kDp * albedo.rgb / k_Pi + specP) * radianceP * NdotLp * pointShadow;
    }
    // 环境光按法线朝上/朝下分两档:朝上取满值,朝下取 0.25 倍。
    // 只改方向权重,不加资源和 UBO 字段;0.25 是 shader 常量。
    const float hemi = saturate(N.y * 0.5 + 0.5);
    const float3 ambient = kD * albedo.rgb * lightCascade.ambientColor.rgb
        * lerp(0.25, 1.0, hemi);
    // 金属的 kD 为 0,没有这一项时背光处只剩纯黑。环境色沿用 ambientColor。
    const float3 envSpecular = F0 * lightCascade.ambientColor.rgb;
    // 距离雾:视深三次方混向灰白;250 m 处 fog = 1,和阴影 far 解耦。
    const float fog = saturate(viewDepth / 250.0);
    const float3 fogColor = float3(0.8, 0.8, 0.8);
    const float3 color = lerp(direct + ambient + envSpecular + inst.emissive, fogColor, fog * fog * fog);

    return float4(color, albedo.a);
}
