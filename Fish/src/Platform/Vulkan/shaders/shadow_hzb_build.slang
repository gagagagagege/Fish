// 阴影级联 HZB 构建(max 链):逐 mip 一次 dispatch,8x8 线程/组。
// level 0 从级联阴影深度图 2x2 取最远深度;level >0 从上一级 HZB 2x2 取 max。
// 屏幕外补 1.0(最远),让跨边界的块保守地不参与遮挡剔除。
// 独立 set 7,给 3 张级联阴影深度图各建一份;下一帧阴影 task 用它做光视角遮挡测试。

struct HzbBuildPush {
    uint level;
    uint srcW;
    uint srcH;
    uint dstW;
    uint dstH;
};

[[vk::binding(0, 7)]] Texture2D<float> sceneDepth;
[[vk::binding(1, 7)]] RWTexture2D<float> hzbSrc;
[[vk::binding(2, 7)]] RWTexture2D<float> hzbDst;
[[vk::push_constant]] ConstantBuffer<HzbBuildPush> pc;

[shader("compute")]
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
    if (pc.level == 0) {
        const bool outsideX = (tid.x * 2 + 1) >= pc.srcW;
        const bool outsideY = (tid.y * 2 + 1) >= pc.srcH;
        if (outsideX || outsideY)
            farthest = 1.0;
    }
    hzbDst[tid.xy] = farthest;
}
