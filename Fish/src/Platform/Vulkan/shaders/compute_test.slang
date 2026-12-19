// 最小计算测试:每个线程写 data[id.x] = id.x + 1。
// 只用于验证 compute 管线、SSBO 描述符、dispatch、屏障和读回链路,不参与画面。

[[vk::binding(0, 3)]] RWStructuredBuffer<uint> data;

[shader("compute")]
[numthreads(64, 1, 1)]
void compMain(uint3 id : SV_DispatchThreadID) {
    data[id.x] = id.x + 1;
}
