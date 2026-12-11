# 生成 town 场景的网格模块。所有尺寸单位是米,原点在底面中心(墙/柱/道具),
# 贴图 UV 按世界尺寸展开 —— tile 表示贴图多少米重复一次,实例整体缩放不会拉花。
# 输出 Playground/assets/models/town/*.obj。

import math
import os

OUT_DIR = "Playground/assets/models/town"


# ---------- 向量 ----------

def sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def add(a, b):
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def mul(a, s):
    return (a[0] * s, a[1] * s, a[2] * s)


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1],
            a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0])


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def unit(a):
    l = math.sqrt(dot(a, a))
    return (a[0] / l, a[1] / l, a[2] / l) if l > 1e-9 else (0.0, 1.0, 0.0)


# ---------- OBJ ----------

class Obj:
    def __init__(self):
        self.v = []
        self.vt = []
        self.vn = []
        self.f = []

    def vert(self, p, uv, n):
        self.v.append(p)
        self.vt.append(uv)
        self.vn.append(n)
        return len(self.v)

    def tri(self, pts, uvs, normals):
        idx = [self.vert(pts[i], uvs[i], normals[i]) for i in range(3)]
        self.f.append(idx)

    def quad(self, pts, uvs, normals):
        idx = [self.vert(pts[i], uvs[i], normals[i]) for i in range(4)]
        self.f.append((idx[0], idx[1], idx[2]))
        self.f.append((idx[0], idx[2], idx[3]))

    def poly(self, pts, uvs, normals, expected):
        """扇形三角化;每个三角形按 expected 方向校正绕序。"""
        for k in range(1, len(pts) - 1):
            p0, p1, p2 = pts[0], pts[k], pts[k + 1]
            uv0, uv1, uv2 = uvs[0], uvs[k], uvs[k + 1]
            n0, n1, n2 = normals[0], normals[k], normals[k + 1]
            if dot(cross(sub(p1, p0), sub(p2, p0)), expected) < 0.0:
                p1, p2 = p2, p1
                uv1, uv2 = uv2, uv1
                n1, n2 = n2, n1
            self.tri((p0, p1, p2), (uv0, uv1, uv2), (n0, n1, n2))

    def write(self, name, note):
        os.makedirs(OUT_DIR, exist_ok=True)
        path = os.path.join(OUT_DIR, name + ".obj")
        lines = ["# 程序生成: Tools/gen_town_meshes.py — " + note]
        for p in self.v:
            lines.append("v %.5f %.5f %.5f" % p)
        for uv in self.vt:
            lines.append("vt %.5f %.5f" % uv)
        for n in self.vn:
            lines.append("vn %.5f %.5f %.5f" % n)
        for face in self.f:
            lines.append("f %d/%d/%d %d/%d/%d %d/%d/%d" %
                         (face[0], face[0], face[0],
                          face[1], face[1], face[1],
                          face[2], face[2], face[2]))
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write("\n".join(lines) + "\n")
        print("wrote", path, len(self.v), "verts", len(self.f), "faces")


# ---------- 图元 ----------

def add_box(obj, center, size, tile, uv_shift=0.0):
    """轴对齐盒子,六个面各自的 UV 按面尺寸展开。"""
    cx, cy, cz = center
    sx, sy, sz = size
    faces = [
        (( 1, 0, 0), (0, 0, -1), (0, 1, 0), (cx + sx / 2, cy, cz), sz / 2, sy / 2),
        ((-1, 0, 0), (0, 0,  1), (0, 1, 0), (cx - sx / 2, cy, cz), sz / 2, sy / 2),
        ((0,  1, 0), (1, 0, 0), (0, 0, -1), (cx, cy + sy / 2, cz), sx / 2, sz / 2),
        ((0, -1, 0), (1, 0, 0), (0, 0,  1), (cx, cy - sy / 2, cz), sx / 2, sz / 2),
        ((0, 0,  1), (1, 0, 0), (0, 1, 0), (cx, cy, cz + sz / 2), sx / 2, sy / 2),
        ((0, 0, -1), (-1, 0, 0), (0, 1, 0), (cx, cy, cz - sz / 2), sx / 2, sy / 2),
    ]
    for n, u, v, c, hu, hv in faces:
        p00 = sub(sub(c, mul(u, hu)), mul(v, hv))
        p10 = sub(add(c, mul(u, hu)), mul(v, hv))
        p11 = add(add(c, mul(u, hu)), mul(v, hv))
        p01 = add(sub(c, mul(u, hu)), mul(v, hv))
        u0, v0 = uv_shift, uv_shift
        u1, v1 = uv_shift + 2 * hu / tile, uv_shift + 2 * hv / tile
        obj.quad((p00, p10, p11, p01),
                 ((u0, v0), (u1, v0), (u1, v1), (u0, v1)),
                 (n, n, n, n))


def add_lathe(obj, profile, segments, tile, cap_bottom=True, cap_top=True):
    """绕 Y 轴的旋转体。profile 是 [(y, r), ...],从下往上。"""
    rings = []
    for y, r in profile:
        ring = []
        for i in range(segments + 1):
            a = 2.0 * math.pi * i / segments
            ring.append((r * math.cos(a), y, r * math.sin(a)))
        rings.append(ring)

    for j in range(len(profile) - 1):
        y0, r0 = profile[j]
        y1, r1 = profile[j + 1]
        slope = (r0 - r1) / max(y1 - y0, 1e-6)
        for i in range(segments):
            a0 = 2.0 * math.pi * i / segments
            a1 = 2.0 * math.pi * (i + 1) / segments
            n0 = unit((math.cos(a0), slope, math.sin(a0)))
            n1 = unit((math.cos(a1), slope, math.sin(a1)))
            p0 = rings[j][i]
            p1 = rings[j][i + 1]
            p2 = rings[j + 1][i + 1]
            p3 = rings[j + 1][i]
            u0 = a0 * r0 / tile
            u1 = a1 * r0 / tile
            u0t = a0 * r1 / tile
            u1t = a1 * r1 / tile
            obj.quad((p0, p3, p2, p1),
                     ((u0, y0 / tile), (u0t, y1 / tile), (u1t, y1 / tile), (u1, y0 / tile)),
                     (n0, n0, n1, n1))

    def cap(y, r, up):
        n = (0.0, 1.0, 0.0) if up else (0.0, -1.0, 0.0)
        c = (0.0, y, 0.0)
        for i in range(segments):
            a0 = 2.0 * math.pi * i / segments
            a1 = 2.0 * math.pi * (i + 1) / segments
            p0 = (r * math.cos(a0), y, r * math.sin(a0))
            p1 = (r * math.cos(a1), y, r * math.sin(a1))
            uv_c = (0.5, 0.5)
            uv0 = (0.5 + 0.5 * math.cos(a0), 0.5 + 0.5 * math.sin(a0))
            uv1 = (0.5 + 0.5 * math.cos(a1), 0.5 + 0.5 * math.sin(a1))
            if up:
                obj.tri((c, p1, p0), (uv_c, uv1, uv0), (n, n, n))
            else:
                obj.tri((c, p0, p1), (uv_c, uv0, uv1), (n, n, n))

    if cap_bottom:
        cap(profile[0][0], profile[0][1], False)
    if cap_top:
        cap(profile[-1][0], profile[-1][1], True)


def add_sphere(obj, center, radius, segments, rings, tile):
    cx, cy, cz = center
    first = 0
    for j in range(rings + 1):
        v = j / rings
        phi = v * math.pi
        for i in range(segments + 1):
            theta = 2.0 * math.pi * i / segments
            n = (math.sin(phi) * math.cos(theta), math.cos(phi), math.sin(phi) * math.sin(theta))
            p = (cx + radius * n[0], cy + radius * n[1], cz + radius * n[2])
            uv = (i / segments * (2.0 * math.pi * radius / tile), v * math.pi * radius / tile)
            obj.vert(p, uv, n)
            if j == 0 and i == 0:
                first = len(obj.v) - 1

    def idx(j, i):
        return first + 1 + j * (segments + 1) + i

    for j in range(rings):
        for i in range(segments):
            a = idx(j, i)
            b = idx(j, i + 1)
            c = idx(j + 1, i + 1)
            d = idx(j + 1, i)
            if j != 0:
                obj.f.append((a, b, c))
            if j != rings - 1:
                obj.f.append((a, c, d))


def add_ring_prism(obj, r_in, r_out, height, segments, tile, y0=0.0):
    """水平放置的环形棱柱(喷泉池、井圈)。"""
    for i in range(segments):
        a0 = 2.0 * math.pi * i / segments
        a1 = 2.0 * math.pi * (i + 1) / segments
        am = 0.5 * (a0 + a1)
        c0, s0 = math.cos(a0), math.sin(a0)
        c1, s1 = math.cos(a1), math.sin(a1)
        cm, sm = math.cos(am), math.sin(am)

        outer0 = (r_out * c0, y0, r_out * s0)
        outer1 = (r_out * c1, y0, r_out * s1)
        outer2 = (r_out * c1, y0 + height, r_out * s1)
        outer3 = (r_out * c0, y0 + height, r_out * s0)
        inner0 = (r_in * c0, y0, r_in * s0)
        inner1 = (r_in * c1, y0, r_in * s1)
        inner2 = (r_in * c1, y0 + height, r_in * s1)
        inner3 = (r_in * c0, y0 + height, r_in * s0)

        u0 = a0 * r_out / tile
        u1 = a1 * r_out / tile
        obj.poly((outer0, outer1, outer2, outer3),
                 ((u0, 0), (u1, 0), (u1, height / tile), (u0, height / tile)),
                 ((cm, 0, sm),) * 4, (cm, 0, sm))
        obj.poly((inner0, inner1, inner2, inner3),
                 ((u0, 0), (u1, 0), (u1, height / tile), (u0, height / tile)),
                 ((-cm, 0, -sm),) * 4, (-cm, 0, -sm))

        top = ((outer3, outer2, inner2, inner3))
        obj.poly(top,
                 ((outer3[0] / tile, outer3[2] / tile), (outer2[0] / tile, outer2[2] / tile),
                  (inner2[0] / tile, inner2[2] / tile), (inner3[0] / tile, inner3[2] / tile)),
                 ((0, 1, 0),) * 4, (0, 1, 0))


def add_arch(obj, r_in, r_out, depth, segments, tile, offset=(0.0, 0.0, 0.0)):
    """半圆拱,横跨在 XY 平面,厚度沿 Z。原点在起拱线中点。"""
    for i in range(segments):
        a0 = math.pi * i / segments
        a1 = math.pi * (i + 1) / segments
        am = 0.5 * (a0 + a1)
        cm, sm = math.cos(am), math.sin(am)

        def pt(r, a, z):
            return (offset[0] + r * math.cos(a),
                    offset[1] + r * math.sin(a),
                    offset[2] + z)

        of0, of1 = pt(r_out, a0, -depth / 2), pt(r_out, a1, -depth / 2)
        of2, of3 = pt(r_out, a1, depth / 2), pt(r_out, a0, depth / 2)
        inf0, inf1 = pt(r_in, a0, -depth / 2), pt(r_in, a1, -depth / 2)
        inf2, inf3 = pt(r_in, a1, depth / 2), pt(r_in, a0, depth / 2)

        u0 = a0 * r_out / tile
        u1 = a1 * r_out / tile
        v0 = (r_in - r_in) / tile
        v1 = (r_out - r_in) / tile

        obj.poly((of0, of1, inf1, inf0),
                 ((u0, v0), (u1, v0), (u1, v1), (u0, v1)),
                 ((0, 0, -1),) * 4, (0, 0, -1))
        obj.poly((of3, of2, inf2, inf3),
                 ((u0, v0), (u1, v0), (u1, v1), (u0, v1)),
                 ((0, 0, 1),) * 4, (0, 0, 1))
        obj.poly((of0, of3, of2, of1),
                 ((u0, 0), (u0, depth / tile), (u1, depth / tile), (u1, 0)),
                 ((cm, sm, 0),) * 4, (cm, sm, 0))
        obj.poly((inf0, inf3, inf2, inf1),
                 ((u0, 0), (u0, depth / tile), (u1, depth / tile), (u1, 0)),
                 ((-cm, -sm, 0),) * 4, (-cm, -sm, 0))

    def end_cap(a, expected):
        c, s = math.cos(a), math.sin(a)
        p = [(offset[0] + r_out * c, offset[1] + r_out * s, offset[2] - depth / 2),
             (offset[0] + r_out * c, offset[1] + r_out * s, offset[2] + depth / 2),
             (offset[0] + r_in * c, offset[1] + r_in * s, offset[2] + depth / 2),
             (offset[0] + r_in * c, offset[1] + r_in * s, offset[2] - depth / 2)]
        uv = [(0, 0), (depth / tile, 0), (depth / tile, (r_out - r_in) / tile),
              (0, (r_out - r_in) / tile)]
        obj.poly(p, uv, (expected,) * 4, expected)

    end_cap(0.0, (1, 0, 0))
    end_cap(math.pi, (-1, 0, 0))


def add_gable_roof(obj, width, depth, height, tile, overhang=0.35):
    w = width + 2 * overhang
    d = depth + 2 * overhang
    hw, hd = w / 2, d / 2
    a = (-hw, 0, -hd)
    b = (hw, 0, -hd)
    c = (hw, 0, hd)
    dpt = (-hw, 0, hd)
    r1 = (-hw, height, 0)
    r2 = (hw, height, 0)
    slope = math.sqrt(height * height + hd * hd)

    def suv(x, v):
        return (x / tile, v / tile)

    # 两个坡面
    back_normal = unit((0, height, -hd))
    front_normal = unit((0, height, hd))
    obj.poly((a, b, r2, r1),
             (suv(a[0], 0), suv(b[0], 0), suv(r2[0], slope), suv(r1[0], slope)),
             (back_normal,) * 4, back_normal)
    obj.poly((dpt, c, r2, r1),
             (suv(dpt[0], 0), suv(c[0], 0), suv(r2[0], slope), suv(r1[0], slope)),
             (front_normal,) * 4, front_normal)
    # 山墙
    obj.poly((a, dpt, r1),
             (suv(a[2], a[1]), suv(dpt[2], dpt[1]), suv(r1[2], r1[1])),
             ((-1, 0, 0),) * 3, (-1, 0, 0))
    obj.poly((b, c, r2),
             (suv(b[2], b[1]), suv(c[2], c[1]), suv(r2[2], r2[1])),
             ((1, 0, 0),) * 3, (1, 0, 0))
    # 底面(仰视时才可见)
    obj.poly((a, b, c, dpt),
             (suv(a[0], a[2]), suv(b[0], b[2]), suv(c[0], c[2]), suv(dpt[0], dpt[2])),
             ((0, -1, 0),) * 4, (0, -1, 0))


# ---------- 模块 ----------

def ground():
    obj = Obj()
    add_box(obj, (0, -0.01, 0), (340.0, 0.02, 340.0), 2.5)
    obj.write("ground", "地面 340 x 340")


def plaza_slab():
    obj = Obj()
    add_box(obj, (0, 0.01, 0), (30.0, 0.02, 30.0), 2.0)
    obj.write("plaza_slab", "广场铺装 30 x 30")


def wall(name, width, height, depth, tile=2.0):
    obj = Obj()
    add_box(obj, (0, height / 2, 0), (width, height, depth), tile)
    obj.write(name, "墙体模块 %.1f x %.1f x %.1f" % (width, height, depth))


def window_frame():
    obj = Obj()
    t = 1.0
    add_box(obj, (-0.66, 0.80, 0), (0.08, 1.60, 0.12), t, 0.03)
    add_box(obj, ( 0.66, 0.80, 0), (0.08, 1.60, 0.12), t, 0.11)
    add_box(obj, (0.00, 1.56, 0), (1.40, 0.08, 0.12), t, 0.19)
    add_box(obj, (0.00, 0.04, 0), (1.40, 0.08, 0.12), t, 0.27)
    add_box(obj, (0.00, 0.80, 0.01), (0.06, 1.44, 0.10), t, 0.35)
    add_box(obj, (0.00, 0.80, 0.01), (1.24, 0.06, 0.10), t, 0.43)
    obj.write("window_frame", "窗框 1.4 x 1.6")


def window_pane():
    obj = Obj()
    add_box(obj, (0, 0.80, -0.02), (1.24, 1.44, 0.03), 1.0)
    obj.write("window_pane", "窗玻璃 1.24 x 1.44")


def door():
    obj = Obj()
    add_box(obj, (0, 1.15, 0), (1.20, 2.30, 0.09), 1.0)
    # 门板压条,让平面有一点层次
    for x in (-0.4, 0.0, 0.4):
        add_box(obj, (x, 1.15, 0.06), (0.06, 2.10, 0.03), 1.0, 0.2 + x)
    obj.write("door", "木门 1.2 x 2.3")


def roofs():
    obj = Obj()
    add_gable_roof(obj, 8.0, 8.0, 3.0, 1.5)
    obj.write("roof_gable_8x8", "8 x 8 双坡屋顶")

    obj = Obj()
    add_gable_roof(obj, 12.0, 8.0, 3.2, 1.5)
    obj.write("roof_gable_12x8", "12 x 8 双坡屋顶")

    obj = Obj()
    add_gable_roof(obj, 12.0, 12.0, 3.6, 1.5)
    obj.write("roof_gable_12x12", "12 x 12 双坡屋顶")


def city_block():
    obj = Obj()
    add_box(obj, (0, 3.25, 0), (8.0, 6.5, 8.0), 2.0)
    add_box(obj, (0, 6.65, 0), (8.6, 0.30, 8.6), 2.0, 0.4)
    obj.write("city_block", "远景街区体块 8 x 6.5 x 8")

    obj = Obj()
    add_box(obj, (0, 0.25, 0), (8.4, 0.50, 8.4), 2.0)
    obj.write("block_base", "远景街区石基座 8.4")


def column():
    obj = Obj()
    add_lathe(obj, [(0.0, 0.30), (0.25, 0.26), (3.0, 0.20), (3.2, 0.24)],
              16, 1.5, cap_bottom=True, cap_top=True)
    obj.write("column", "石柱 r0.2 h3.2")


def arch():
    obj = Obj()
    add_arch(obj, 1.4, 2.2, 0.6, 24, 1.5)
    obj.write("arch", "半圆拱 内1.4 外2.2")


def stairs():
    obj = Obj()
    rise, run = 0.18, 0.36
    for i in range(5):
        h = rise * (i + 1)
        add_box(obj, (0, h / 2, i * run + run / 2), (4.0, h, run), 1.5, 0.1 * i)
    obj.write("stairs", "5 级石阶 宽4")


def barrel():
    obj = Obj()
    add_lathe(obj, [(0.0, 0.30), (0.15, 0.36), (0.45, 0.40), (0.75, 0.36), (0.9, 0.30)],
              18, 1.0)
    obj.write("barrel", "木桶 r0.4 h0.9")


def crate():
    obj = Obj()
    add_box(obj, (0, 0.425, 0), (0.85, 0.85, 0.85), 1.0)
    for x in (-0.40, 0.40):
        add_box(obj, (x, 0.425, 0), (0.05, 0.90, 0.90), 1.0, 0.3)
    obj.write("crate", "木箱 0.85^3")


def bench():
    obj = Obj()
    for i, z in enumerate((-0.15, 0.0, 0.15)):
        add_box(obj, (0, 0.46, z), (1.8, 0.06, 0.12), 1.0, 0.12 * i)
    for i, y in enumerate((0.70, 0.86, 1.02)):
        add_box(obj, (0, y, -0.30), (1.8, 0.11, 0.05), 1.0, 0.2 + 0.1 * i)
    for x in (-0.80, 0.80):
        add_box(obj, (x, 0.23, -0.02), (0.08, 0.46, 0.42), 1.0, 0.05)
        add_box(obj, (x, 0.76, -0.30), (0.08, 0.60, 0.06), 1.0, 0.15)
    obj.write("bench", "长椅 1.8")


def lamp():
    obj = Obj()
    add_lathe(obj, [(0.0, 0.18), (0.30, 0.14), (0.35, 0.08), (4.0, 0.06)], 12, 1.0)
    add_box(obj, (0.45, 4.0, 0), (0.90, 0.08, 0.08), 1.0)
    # 灯头只留顶板、底板和四根立柱,玻璃夹在中间才看得见。
    add_box(obj, (0.92, 4.02, 0), (0.50, 0.08, 0.50), 1.0)
    add_box(obj, (0.92, 3.46, 0), (0.46, 0.06, 0.46), 1.0)
    for dx in (-0.21, 0.21):
        for dz in (-0.21, 0.21):
            add_box(obj, (0.92 + dx, 3.74, dz), (0.05, 0.48, 0.05), 1.0)
    obj.write("lamp_post", "路灯 h4.2")

    obj = Obj()
    add_box(obj, (0.92, 3.74, 0), (0.34, 0.42, 0.34), 1.0)
    obj.write("lamp_glass", "灯罩玻璃")


def tree():
    obj = Obj()
    add_lathe(obj, [(0.0, 0.26), (2.2, 0.17), (2.9, 0.10)], 12, 1.0)
    obj.write("tree_trunk", "树干 h2.9")

    obj = Obj()
    add_sphere(obj, (0.0, 3.3, 0.0), 1.35, 16, 10, 1.5)
    add_sphere(obj, (0.75, 2.9, 0.35), 0.95, 14, 9, 1.5)
    add_sphere(obj, (-0.65, 3.0, -0.45), 0.95, 14, 9, 1.5)
    obj.write("tree_canopy", "树冠 3 球")


def stall():
    obj = Obj()
    for x in (-1.45, 1.45):
        for z in (-0.95, 0.95):
            add_box(obj, (x, 1.20, z), (0.09, 2.40, 0.09), 1.0, 0.05)
    add_box(obj, (0, 0.45, 0.62), (3.0, 0.90, 0.70), 1.0, 0.21)
    add_box(obj, (0, 0.90, 0.62), (3.1, 0.08, 0.80), 1.0, 0.33)
    add_box(obj, (0, 1.60, -0.80), (3.0, 0.08, 0.35), 1.0, 0.41)
    obj.write("stall_frame", "摊位木架 3 x 2.4")

    obj = Obj()
    add_box(obj, (0, 2.48, 0), (3.5, 0.06, 2.4), 1.0)
    obj.write("stall_canopy", "摊位布棚 3.5 x 2.4")


def fountain():
    obj = Obj()
    add_ring_prism(obj, 2.55, 3.0, 0.70, 24, 1.5)
    obj.write("fountain_basin", "喷泉池 外3.0")

    obj = Obj()
    add_lathe(obj, [(0.0, 0.45), (0.45, 0.30), (1.55, 0.22), (1.75, 0.85),
                    (1.90, 0.85), (1.98, 0.25)], 16, 1.5)
    obj.write("fountain_column", "喷泉中柱")

    obj = Obj()
    add_lathe(obj, [(0.0, 2.45), (0.06, 2.45)], 24, 2.0)
    obj.write("fountain_water", "喷泉水面 r2.45")


def planter():
    obj = Obj()
    add_box(obj, (0, 0.30, 0), (1.0, 0.60, 1.0), 1.5)
    add_box(obj, (0, 0.62, 0), (0.86, 0.04, 0.86), 1.5, 0.2)
    obj.write("planter", "石花箱 1.0")


def pot():
    obj = Obj()
    segments = 16
    tile = 0.6

    # 外壁:底部到罐口,罐口不封顶。
    outer = [(0.0, 0.15), (0.08, 0.25), (0.36, 0.30),
             (0.50, 0.24), (0.60, 0.22), (0.64, 0.24)]
    add_lathe(obj, outer, segments, tile, cap_bottom=True, cap_top=False)

    # 内壁:从罐口往下,法线朝轴心。
    inner = [(0.12, 0.19), (0.55, 0.205), (0.64, 0.205)]
    rings = []
    for y, r in inner:
        rings.append([(r * math.cos(2 * math.pi * i / segments), y,
                       r * math.sin(2 * math.pi * i / segments))
                      for i in range(segments + 1)])

    for j in range(len(inner) - 1):
        y0, r0 = inner[j]
        y1, r1 = inner[j + 1]
        slope = (r0 - r1) / max(y1 - y0, 1e-6)
        for i in range(segments):
            a0 = 2 * math.pi * i / segments
            a1 = 2 * math.pi * (i + 1) / segments
            am = 0.5 * (a0 + a1)
            n0 = unit((-math.cos(a0), -slope, -math.sin(a0)))
            n1 = unit((-math.cos(a1), -slope, -math.sin(a1)))
            expected = unit((-math.cos(am), -slope, -math.sin(am)))
            p0, p1 = rings[j][i], rings[j][i + 1]
            p2, p3 = rings[j + 1][i + 1], rings[j + 1][i]
            u0, u1 = a0 * r0 / tile, a1 * r0 / tile
            u0t, u1t = a0 * r1 / tile, a1 * r1 / tile
            obj.poly((p0, p3, p2, p1),
                     ((u0, y0 / tile), (u0t, y1 / tile),
                      (u1t, y1 / tile), (u1, y0 / tile)),
                     (n0, n0, n1, n1), expected)

    # 罐口环:连接外壁 r=0.24 和内壁 r=0.205。
    y = 0.64
    r_out, r_in = 0.24, 0.205
    for i in range(segments):
        a0 = 2 * math.pi * i / segments
        a1 = 2 * math.pi * (i + 1) / segments
        p0 = (r_out * math.cos(a0), y, r_out * math.sin(a0))
        p1 = (r_out * math.cos(a1), y, r_out * math.sin(a1))
        p2 = (r_in * math.cos(a1), y, r_in * math.sin(a1))
        p3 = (r_in * math.cos(a0), y, r_in * math.sin(a0))
        obj.poly((p0, p1, p2, p3),
                 ((p0[0] / tile, p0[2] / tile), (p1[0] / tile, p1[2] / tile),
                  (p2[0] / tile, p2[2] / tile), (p3[0] / tile, p3[2] / tile)),
                 ((0, 1, 0),) * 4, (0, 1, 0))

    # 内底:朝上的圆盘。
    y = 0.12
    r = 0.19
    c = (0.0, y, 0.0)
    for i in range(segments):
        a0 = 2 * math.pi * i / segments
        a1 = 2 * math.pi * (i + 1) / segments
        p0 = (r * math.cos(a0), y, r * math.sin(a0))
        p1 = (r * math.cos(a1), y, r * math.sin(a1))
        obj.poly((c, p0, p1),
                 ((0.5, 0.5), (0.5 + 0.5 * math.cos(a0), 0.5 + 0.5 * math.sin(a0)),
                  (0.5 + 0.5 * math.cos(a1), 0.5 + 0.5 * math.sin(a1))),
                 ((0, 1, 0),) * 3, (0, 1, 0))

    obj.write("pot", "空心陶罐 r0.3 h0.64")


def sack():
    obj = Obj()
    add_sphere(obj, (0, 0.32, 0), 0.38, 14, 9, 0.8)
    obj.write("sack", "麻袋球 r0.38")


def bush():
    obj = Obj()
    add_sphere(obj, (0, 0.55, 0), 0.55, 14, 9, 1.2)
    add_sphere(obj, (0.35, 0.42, 0.20), 0.34, 10, 7, 1.2)
    add_sphere(obj, (-0.32, 0.40, -0.18), 0.30, 10, 7, 1.2)
    obj.write("bush", "灌木 3 球")


def low_wall():
    obj = Obj()
    add_box(obj, (0, 0.50, 0), (2.4, 1.0, 0.35), 1.5)
    add_box(obj, (0, 1.03, 0), (2.55, 0.06, 0.45), 1.5, 0.3)
    obj.write("low_wall", "矮墙 2.4 x 1.0")


def city_wall():
    obj = Obj()
    h = 27.0
    add_box(obj, (0, h / 2, 0), (4.0, h, 0.8), 1.5)
    add_box(obj, (0, 0.60, 0), (4.3, 1.2, 1.1), 1.5, 0.2)
    add_box(obj, (0, h + 0.60, 0), (4.0, 1.2, 0.8), 1.5, 0.4)
    for x in (-1.6, -0.8, 0.0, 0.8, 1.6):
        add_box(obj, (x, h + 1.50, 0), (0.55, 0.6, 0.55), 1.5, 0.6 + 0.1 * x)
    obj.write("city_wall", "城墙 4 x 27,带垛口")


def city_gate():
    obj = Obj()
    # 两座塔
    for sx in (-1, 1):
        add_box(obj, (sx * 15.0, 16.0, 0), (9.0, 32.0, 12.0), 1.5)
        add_box(obj, (sx * 15.0, 0.60, 0), (9.4, 1.2, 12.4), 1.5, 0.2)
        for dx in (-3.0, -1.0, 1.0, 3.0):
            add_box(obj, (sx * 15.0 + dx, 32.6, 0), (1.1, 1.2, 12.0), 1.5, 0.3)
    # 门洞上方过梁
    add_box(obj, (0, 26.0, 0), (21.0, 12.0, 12.0), 1.5)
    for dx in (-8.0, -4.0, 0.0, 4.0, 8.0):
        add_box(obj, (dx, 32.6, 0), (1.1, 1.2, 12.0), 1.5, 0.4)
    # 正面拱圈
    add_arch(obj, 10.5, 13.5, 1.6, 24, 1.5, (0.0, 20.0, 6.1))
    obj.write("city_gate", "城门 39 x 32,拱洞宽21")


def rock():
    obj = Obj()
    add_sphere(obj, (0.0, 0.45, 0.0), 0.85, 12, 8, 1.5)
    add_sphere(obj, (0.55, 0.30, 0.20), 0.55, 10, 7, 1.5)
    add_sphere(obj, (-0.50, 0.28, -0.25), 0.45, 10, 7, 1.5)
    obj.write("rock", "岩石 3 球")


def cart():
    obj = Obj()
    add_box(obj, (0, 0.55, 0), (1.8, 0.18, 1.0), 1.0)
    add_box(obj, (0, 0.85, 0.45), (1.8, 0.45, 0.08), 1.0)
    add_box(obj, (0, 0.85, -0.45), (1.8, 0.45, 0.08), 1.0)
    for x in (-0.65, 0.65):
        add_box(obj, (x, 0.32, 0), (0.12, 0.64, 0.64), 1.0)
    add_box(obj, (1.10, 0.45, 0), (0.8, 0.08, 0.08), 1.0)
    obj.write("cart", "木车 1.8")


def haystack():
    obj = Obj()
    add_lathe(obj, [(0.0, 1.30), (1.10, 0.95), (1.55, 0.45), (1.75, 0.05)],
              14, 1.2, cap_bottom=True, cap_top=True)
    obj.write("haystack", "草垛 r1.3 h1.75")


def fence():
    obj = Obj()
    length = 2.0
    for x in (-length / 2 + 0.05, length / 2 - 0.05):
        add_box(obj, (x, 0.60, 0), (0.08, 1.20, 0.08), 1.0, 0.05)
    for y in (0.35, 1.05):
        add_box(obj, (0, y, 0), (length, 0.06, 0.05), 1.0, 0.1)
    for i in range(6):
        x = -0.75 + 0.30 * i
        add_box(obj, (x, 0.70, 0), (0.035, 0.95, 0.035), 1.0, 0.2 + 0.03 * i)
    obj.write("fence", "铁栅栏 2.0")


def statue():
    # 石基座
    obj = Obj()
    add_box(obj, (0, 0.10, 0), (2.00, 0.20, 2.00), 1.5)
    add_box(obj, (0, 0.55, 0), (1.40, 0.70, 1.40), 1.5, 0.2)
    add_box(obj, (0, 0.95, 0), (1.70, 0.10, 1.70), 1.5, 0.4)
    obj.write("statue_pedestal", "雕像基座 2.0")

    # 人物,原点在基座顶面(局部 y=0)
    obj = Obj()
    add_lathe(obj, [(0.0, 0.52), (0.10, 0.42), (1.10, 0.30),
                    (1.75, 0.36), (1.95, 0.28)], 16, 1.0)
    add_sphere(obj, (0, 2.28, 0), 0.25, 14, 10, 1.0)
    add_box(obj, (0, 1.78, 0), (0.86, 0.18, 0.30), 1.0)        # 肩
    add_box(obj, (0.46, 1.45, 0.08), (0.13, 0.72, 0.13), 1.0)  # 右臂
    add_box(obj, (-0.46, 1.55, 0.08), (0.13, 0.90, 0.13), 1.0) # 左臂
    add_box(obj, (-0.58, 1.35, 0.10), (0.05, 2.30, 0.05), 1.0) # 手杖
    obj.write("statue", "青铜像 h2.5")


def main():
    ground()
    plaza_slab()
    wall("wall_4x3", 4.0, 3.2, 0.35)
    wall("wall_6x3", 6.0, 3.2, 0.35)
    window_frame()
    window_pane()
    door()
    roofs()
    city_block()
    column()
    arch()
    stairs()
    barrel()
    crate()
    bench()
    lamp()
    tree()
    stall()
    fountain()
    planter()
    pot()
    sack()
    bush()
    low_wall()
    fence()
    statue()
    city_wall()
    city_gate()
    rock()
    cart()
    haystack()
    print("output:", OUT_DIR)


if __name__ == "__main__":
    main()
