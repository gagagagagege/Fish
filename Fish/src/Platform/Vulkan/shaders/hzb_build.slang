// HZB 构建:逐 mip 一次 dispatch,8x8 线程/组。
// mip0 从当前帧深度图采 2x2 取最远深度(标准 [0,1] 深度,越大越远);屏幕外补 1.0 保守。
// 更高 mip 从上一级 storage image 2x2 取 max。整图 build 期间在 GENERAL,级间靠内存 barrier。

struct HzbBuildPush {
    uint level;   // 0 = 首级(读深度图),>0 读上一级 HZB
    uint srcW;    // 源像素宽(level 0 = 屏幕宽;level>0 = 上一级 mip 宽)
    uint srcH;
    uint dstW;    // 目标 mip 宽
    uint dstH;
};

[[vk::binding(1, 4)]] Texture2D<float> sceneDepth;   // 深度图 depth aspect 只读视图
[[vk::binding(2, 4)]] RWTexture2D<float> hzbSrc;     // 上一级 HZB 的 storage view
[[vk::binding(3, 4)]] RWTexture2D<float> hzbDst;     // 当前级 HZB 的 storage view
[[vk::push_constant]] ConstantBuffer<HzbBuildPush> pc;

[numthreads(8, 8, 1)]
void compMain(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= pc.dstW || tid.y >= pc.dstH)
        return;

    float farthest = 0.0;
    for (uint dy = 0; dy < 2; ++dy) {
        for (uint dx = 0; dx < 2; ++dx) {
            const uint sx = tid.x * 2 + dx;
            const uint sy = tid.y * 2 + dy;
            if (sx >= pc.srcW || sy >= pc.srcH)
                continue;
            float d;
            if (pc.level == 0) {
                d = sceneDepth.Load(int3(int(sx), int(sy), 0));
            } else {
                d = hzbSrc.Load(int2(int(sx), int(sy)));
            }
            farthest = max(farthest, d);
        }
    }
    // 屏幕外补最远深度(1.0):该纹素覆盖到屏幕外的块保守地不参与剔除。
    if (pc.level == 0) {
        const bool outsideX = (tid.x * 2 + 1) >= pc.srcW;
        const bool outsideY = (tid.y * 2 + 1) >= pc.srcH;
        // 屏幕外像素不应当作遮挡物;用 1.0(最远)让块最大值变成 1.0。
        if (outsideX || outsideY)
            farthest = 1.0;
    }
    hzbDst[tid.xy] = farthest;
}
