// 剔除之后:每线程一 (view, mesh),把可见计数拼成间接绘制命令。
//
// commands[view * meshCount + m] = { indexCount, meshCounts[view][m], firstIndex,
//                                    vertexOffset, firstInstance }
// firstInstance = view * instanceCount + meshCullInfo[m].base,所以 VS 的实例槽位落在
// 该 view 下该 mesh 的 visibleIds 区间内。主 pass 只有 view 0。

struct MeshCullInfo {
    uint base;
    uint indexCount;
    uint firstIndex;
    int  vertexOffset;
};

struct ViewPlanes {
    float4 planes[6];
};

static const uint k_MaxCullViews = 28;

struct GpuFrameCullUbo {
    ViewPlanes views[k_MaxCullViews];
    uint   instanceCount;
    uint   meshCount;
    uint   viewCount;
    uint   castersOnly;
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
    const uint view = id3.y;
    if (m >= frameUbo.meshCount || view >= frameUbo.viewCount)
        return;

    const MeshCullInfo geo = meshCullInfo[m];
    const uint count = meshCounts[view * frameUbo.meshCount + m];

    DrawIndexedIndirectCommand cmd;
    cmd.indexCount = geo.indexCount;
    cmd.instanceCount = count;
    cmd.firstIndex = geo.firstIndex;
    cmd.vertexOffset = geo.vertexOffset;
    cmd.firstInstance = view * frameUbo.instanceCount + geo.base;
    commands[view * frameUbo.meshCount + m] = cmd;
}
