// Mesh shader 管线接入冒烟测试:task -> mesh -> fragment 各一个入口。
// FS_MESH_SMOKE=1 时主 pass 末尾画一个品红色小三角形,验证扩展、task/mesh 入口反射、
// mesh 管线创建、描述符 stage 标志与 DrawMeshTasksEXT 全链路;不参与正式渲染。
// 绑定 set 3 binding 0(现有 InstanceData storage buffer),确保 mesh stage 的描述符反射被合并。
// 注意:Slang 的 direct SPIR-V 后端在多入口同模块时 task payload 不生效;实际 task+mesh
// 管线(如 prepass)用 -emit-spirv-via-glsl 分文件编 task/mesh 两个模块。这个冒烟只测管线接入,
// 不依赖 payload 值。

struct Payload {
    uint id;
};

struct VOut {
    float4 pos   : SV_Position;
    float4 color : COLOR0;
};

[[vk::binding(0, 3)]] StructuredBuffer<float4> smokeData;
groupshared Payload sPayload;

[shader("amplification")]
[numthreads(32, 1, 1)]
void taskMain(in uint3 gid : SV_GroupID, in uint tid : SV_GroupThreadID) {
    if (tid == 0)
        sPayload.id = gid.x;
    DispatchMesh(1, 1, 1, sPayload);
}

[shader("mesh")]
[outputtopology("triangle")]
[numthreads(32, 1, 1)]
void meshMain(
    in uint3 gid : SV_GroupID,
    in uint tid : SV_GroupThreadID,
    in payload Payload payload,
    out vertices VOut verts[3],
    out indices uint3 tris[1])
{
    SetMeshOutputCounts(3, 1);
    const float t = saturate(abs(smokeData[0].x));
    if (tid < 3) {
        const float2 p = (tid == 0) ? float2(-0.8, -0.8)
                       : ((tid == 1) ? float2(-0.4, -0.8) : float2(-0.6, -0.4));
        verts[tid].pos = float4(p, 0.0, 1.0);
        verts[tid].color = float4(0.9, 0.15 + 0.2 * t, 0.6, 1.0);
    }
    if (tid == 0)
        tris[0] = uint3(0, 1, 2);
}

[shader("fragment")]
float4 fragMain(VOut v) : SV_Target {
    return v.color;
}
