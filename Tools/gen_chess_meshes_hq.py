# 高精度版本棋子(供 1 万实例 LayerArena 用):同样的 50 个变体形状,但提高旋转/球面细分,
# 并把旋转体 profile 用 Catmull-Rom 细分,输出到 Playground/assets/models/chess_hq。
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_town_meshes as g

g.OUT_DIR = "Playground/assets/models/chess_hq"

Obj = g.Obj
add_box = g.add_box
add_sphere = g.add_sphere

SEG = 192
SPH = 64
RING = 44
PROFILE_SUBDIV = 4


def catmull(p0, p1, p2, p3, t):
    t2 = t * t
    t3 = t2 * t
    return 0.5 * ((2.0 * p1) + (-p0 + p2) * t +
                  (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t2 +
                  (-p0 + 3.0 * p1 - 3.0 * p2 + p3) * t3)


def smooth_profile(profile, subdiv):
    pts = list(profile)
    if len(pts) < 3:
        return pts
    out = []
    n = len(pts)
    for i in range(n - 1):
        p0 = pts[max(i - 1, 0)]
        p1 = pts[i]
        p2 = pts[i + 1]
        p3 = pts[min(i + 2, n - 1)]
        steps = subdiv if i < n - 2 else subdiv + 1
        for s in range(steps):
            t = s / subdiv
            y = catmull(p0[0], p1[0], p2[0], p3[0], t)
            r = catmull(p0[1], p1[1], p2[1], p3[1], t)
            r = max(r, 0.0)
            out.append((y, r))
    # 保证严格从下往上(保持原样;profile 本来就是升序)
    return out


def add_lathe(obj, profile, segments, tile, cap_bottom=True, cap_top=True):
    g.add_lathe(obj, smooth_profile(profile, PROFILE_SUBDIV), segments, tile, cap_bottom, cap_top)


def base(obj, r):
    add_lathe(obj, [(0.0, r * 1.18), (0.08, r * 1.18), (0.10, r * 1.02),
                    (0.14, r * 1.08), (0.18, r * 0.88)],
              SEG, 1.0, cap_bottom=True, cap_top=True)
    return 0.18


def pawn(i):
    obj = Obj()
    h = 0.90 + 0.045 * i
    br = 0.38 + 0.008 * i
    sr = 0.17 + 0.004 * i
    y0 = base(obj, br)
    add_lathe(obj, [(y0, sr * 1.35), (y0 + 0.04, sr * 1.50),
                    (h * 0.62, sr), (h * 0.70, sr * 1.45),
                    (h * 0.78, sr * 0.95), (h * 0.84, sr * 1.10)],
              SEG, 1.0, cap_bottom=False, cap_top=True)
    ball = 0.15 + 0.005 * i
    add_sphere(obj, (0.0, h * 0.84 + ball, 0.0), ball, SPH, RING, 1.0)
    return obj


def rook(i):
    obj = Obj()
    h = 1.10 + 0.035 * i
    r = 0.33 + 0.007 * i
    y0 = base(obj, r * 1.15)
    add_lathe(obj, [(y0, r), (h * 0.72, r * 0.95),
                    (h * 0.80, r * 1.12), (h * 0.90, r * 1.12)],
              SEG, 1.0, cap_bottom=False, cap_top=True)
    n = 4 + (i % 3) * 2
    for k in range(n):
        a = 2.0 * math.pi * k / n
        x = r * 1.10 * math.cos(a)
        z = r * 1.10 * math.sin(a)
        add_box(obj, (x, h * 0.95, z), (0.13, 0.20, 0.13), 1.0)
    return obj


def knight(i):
    obj = Obj()
    h = 1.20 + 0.04 * i
    r = 0.35 + 0.007 * i
    y0 = base(obj, r * 1.12)
    add_lathe(obj, [(y0, r), (h * 0.42, r * 0.55), (h * 0.58, r * 0.42)],
              SEG, 1.0, cap_bottom=False, cap_top=True)
    hy = h * 0.72
    hz = r * 0.55
    add_sphere(obj, (0.0, hy, hz), r * 0.55, SPH, RING, 1.0)
    add_box(obj, (0.0, hy - 0.04, hz + r * 0.55),
            (r * 0.55, r * 0.55, r * 0.90), 1.0)
    for s in (-1.0, 1.0):
        add_box(obj, (s * r * 0.22, hy + r * 0.45, hz - r * 0.25),
                (r * 0.15, r * 0.35, r * 0.15), 1.0)
    for k in range(4):
        add_sphere(obj, (0.0, hy + 0.05 - 0.09 * k, hz - r * 0.55 - 0.05 * k),
                   r * 0.16, SPH // 2, RING // 2, 1.0)
    return obj


def bishop(i):
    obj = Obj()
    h = 1.20 + 0.035 * i
    r = 0.31 + 0.006 * i
    y0 = base(obj, r * 1.15)
    add_lathe(obj, [(y0, r), (h * 0.52, r * 0.48), (h * 0.60, r * 0.58),
                    (h * 0.74, r * 0.50)],
              SEG, 1.0, cap_bottom=False, cap_top=False)
    add_lathe(obj, [(h * 0.74, r * 0.50), (h * 0.92, r * 0.34),
                    (h * 1.08, r * 0.10)],
              SEG, 1.0, cap_bottom=True, cap_top=True)
    add_sphere(obj, (0.0, h * 1.12, 0.0), 0.09, SPH, RING, 1.0)
    return obj


def queen(i):
    obj = Obj()
    h = 1.40 + 0.035 * i
    r = 0.35 + 0.006 * i
    y0 = base(obj, r * 1.15)
    add_lathe(obj, [(y0, r), (h * 0.52, r * 0.48), (h * 0.62, r * 0.60),
                    (h * 0.76, r * 0.46)],
              SEG, 1.0, cap_bottom=False, cap_top=False)
    add_lathe(obj, [(h * 0.76, r * 0.46), (h * 0.82, r * 0.58),
                    (h * 0.88, r * 0.58), (h * 0.92, r * 0.45)],
              SEG, 1.0, cap_bottom=True, cap_top=True)
    n = 5 + (i % 3)
    for k in range(n):
        a = 2.0 * math.pi * k / n
        add_sphere(obj, (r * 0.52 * math.cos(a), h * 0.95,
                         r * 0.52 * math.sin(a)), 0.065, SPH // 2, RING // 2, 1.0)
    add_sphere(obj, (0.0, h * 1.00, 0.0), 0.11, SPH, RING, 1.0)
    return obj


def king(i):
    obj = Obj()
    h = 1.55 + 0.035 * i
    r = 0.37 + 0.006 * i
    y0 = base(obj, r * 1.15)
    add_lathe(obj, [(y0, r), (h * 0.52, r * 0.50), (h * 0.62, r * 0.62),
                    (h * 0.76, r * 0.48)],
              SEG, 1.0, cap_bottom=False, cap_top=False)
    add_lathe(obj, [(h * 0.76, r * 0.48), (h * 0.82, r * 0.60),
                    (h * 0.88, r * 0.60), (h * 0.92, r * 0.46)],
              SEG, 1.0, cap_bottom=True, cap_top=True)
    add_box(obj, (0.0, h * 0.96, 0.0), (0.10, 0.06, 0.10), 1.0)
    add_box(obj, (0.0, h * 1.08, 0.0), (0.055, 0.28, 0.055), 1.0)
    add_box(obj, (0.0, h * 1.13, 0.0), (0.22, 0.055, 0.055), 1.0)
    return obj


def main():
    pieces = []
    for i in range(10):
        pieces.append(("pawn", pawn(i)))
    for i in range(8):
        pieces.append(("rook", rook(i)))
    for i in range(8):
        pieces.append(("knight", knight(i)))
    for i in range(8):
        pieces.append(("bishop", bishop(i)))
    for i in range(8):
        pieces.append(("queen", queen(i)))
    for i in range(8):
        pieces.append(("king", king(i)))
    for idx, (kind, obj) in enumerate(pieces):
        obj.write("chess_%02d" % idx, "%s %d" % (kind, idx))
    print("pieces", len(pieces), "output", g.OUT_DIR)


if __name__ == "__main__":
    main()
