// HZB 构建:逐 mip 一次 dispatch,8x8 线程/组。
// 同时写两张 mip 链:
//   hzb=max 链:hzbDst, mip0 从深度图 2x2 取最远深度(越大越远),屏幕外补 1.0 保守;
//   hzbMin=min 链:hzbMinDst, mip0 从深度图 2x2 取最近深度,给相机平移动态保守剔除用。
// 更高 mip 从上一级 storage image 2x2 取 max / min。整图 build 期间在 GENERAL,级间靠内存 barrier。

struct HzbBuildPush {
    uint level;   // 0 = 首级(读深度图),>0 读上一级 HZB
    uint srcW;    // 源像素宽(level 0 = 屏幕宽;level>0 = 上一级 mip 宽)
    uint srcH;
    uint dstW;    // 目标 mip 宽
    uint dstH;
};

[[vk::binding(1, 4)]] Texture2D<float> sceneDepth;   // 深度图 depth aspect 只读视图
[[vk::binding(2, 4)]] RWTexture2D<float> hzbSrc;     // 上一级 max-HZB 的 storage view
[[vk::binding(3, 4)]] RWTexture2D<float> hzbDst;     // 当前级 max-HZB 的 storage view
[[vk::binding(9, 4)]] RWTexture2D<float> hzbMinSrc;  // 上一级 min-HZB 的 storage view
[[vk::binding(10, 4)]] RWTexture2D<float> hzbMinDst; // 当前级 min-HZB 的 storage view
[[vk::push_constant]] ConstantBuffer<HzbBuildPush> pc;

[numthreads(8, 8, 1)]
void compMain(uint3 tid : SV_DispatchThreadID) {
    if (tid.x >= pc.dstW || tid.y >= pc.dstH)
        return;

    float farthest = 0.0;
    float nearest = 1.0;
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
                const int2 coord = int2(int(sx), int(sy));
                d = hzbSrc.Load(coord);
                nearest = min(nearest, hzbMinSrc.Load(coord));
            }
            farthest = max(farthest, d);
            if (pc.level == 0)
                nearest = min(nearest, d);
        }
    }
    // 屏幕外补最远深度(1.0):该纹素覆盖到屏幕外的块保守地不参与剔除。
    // min 链不补 1.0(补 1.0 不会降低 min,但显式跳过无效像素更清楚)。
    if (pc.level == 0) {
        const bool outsideX = (tid.x * 2 + 1) >= pc.srcW;
        const bool outsideY = (tid.y * 2 + 1) >= pc.srcH;
        // 屏幕外像素不应当作遮挡物;用 1.0(最远)让块最大值变成 1.0。
        if (outsideX || outsideY)
            farthest = 1.0;
    }
    hzbDst[tid.xy] = farthest;
    hzbMinDst[tid.xy] = nearest;
}
