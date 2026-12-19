// 剔除之后:每个 mesh 一个线程,把可见计数拼成间接绘制命令。
//
// commands[m] = { indexCount, meshCounts[m], firstIndex, vertexOffset, base }
// firstInstance 仍是静态的 base,所以 VS 的实例槽位落在该 mesh 的 visibleIds 区间内。

struct MeshCullInfo {
    uint base;
    uint indexCount;
    uint firstIndex;
    int  vertexOffset;
};

struct GpuFrameCullUbo {
    float4 planes[6];
    uint   instanceCount;
    uint   meshCount;
    uint   pad0;
    uint   pad1;
};

struct DrawIndexedIndirectCommand {
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int  vertexOffset;
    uint firstInstance;
};

[[vk::binding(3, 3)]] StructuredBuffer<MeshCullInfo> meshCullInfo;
[[vk::binding(4, 3)]] StructuredBuffer<uint> meshCounts;
[[vk::binding(6, 3)]] RWStructuredBuffer<DrawIndexedIndirectCommand> commands;
[[vk::binding(7, 3)]] ConstantBuffer<GpuFrameCullUbo> frameUbo;

[shader("compute")]
[numthreads(64, 1, 1)]
void compMain(uint3 id3 : SV_DispatchThreadID) {
    const uint m = id3.x;
    if (m >= frameUbo.meshCount)
        return;

    const MeshCullInfo geo = meshCullInfo[m];
    const uint count = meshCounts[m];

    DrawIndexedIndirectCommand cmd;
    cmd.indexCount = geo.indexCount;
    cmd.instanceCount = count;
    cmd.firstIndex = geo.firstIndex;
    cmd.vertexOffset = geo.vertexOffset;
    cmd.firstInstance = geo.base;
    commands[m] = cmd;
}
