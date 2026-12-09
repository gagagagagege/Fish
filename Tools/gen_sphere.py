# 生成带 UV 和法线的单位球 OBJ。半径 0.5,和 cube.obj 一样以原点为中心。
# 输出 Playground/assets/models/sphere.obj。

import math

SEGMENTS = 32   # 经度分段
RINGS = 16      # 纬度分段
RADIUS = 0.5
OUT = "Playground/assets/models/sphere.obj"


def main() -> None:
    verts = []
    uvs = []
    normals = []

    for j in range(RINGS + 1):
        v = j / RINGS
        phi = v * math.pi
        for i in range(SEGMENTS + 1):
            u = i / SEGMENTS
            theta = u * 2.0 * math.pi
            x = math.sin(phi) * math.cos(theta)
            y = math.cos(phi)
            z = math.sin(phi) * math.sin(theta)
            verts.append((RADIUS * x, RADIUS * y, RADIUS * z))
            normals.append((x, y, z))
            uvs.append((u, v))

    def index(j: int, i: int) -> int:
        return j * (SEGMENTS + 1) + i + 1   # OBJ 下标从 1 开始

    lines = ["# 程序生成:tools/gen_sphere.py, %d x %d, 带 UV 和法线" % (SEGMENTS, RINGS)]
    for x, y, z in verts:
        lines.append("v %.6f %.6f %.6f" % (x, y, z))
    for u, v in uvs:
        lines.append("vt %.6f %.6f" % (u, v))
    for x, y, z in normals:
        lines.append("vn %.6f %.6f %.6f" % (x, y, z))

    for j in range(RINGS):
        for i in range(SEGMENTS):
            a = index(j, i)
            b = index(j, i + 1)
            c = index(j + 1, i + 1)
            d = index(j + 1, i)
            # 极点处的退化三角形跳过(两个顶点重合)。
            if j != 0:
                lines.append("f %d/%d/%d %d/%d/%d %d/%d/%d" % (a, a, a, b, b, b, c, c, c))
            if j != RINGS - 1:
                lines.append("f %d/%d/%d %d/%d/%d %d/%d/%d" % (a, a, a, c, c, c, d, d, d))

    with open(OUT, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print("wrote", OUT, len(verts), "verts")


if __name__ == "__main__":
    main()
