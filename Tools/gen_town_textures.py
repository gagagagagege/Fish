# 生成 town 场景的平铺贴图: albedo(_albedo.png) + 切线空间法线(_normal.png)。
# 输出 Playground/assets/textures/town/,512x512。
#
# 颜色按 sRGB 存,引擎用 RGBA8_SRGB 加载;法线是线性数据,引擎用 RGBA8_UNORM 加载。
# 全部图案在整数周期内生成,用 roll / 取模保证可平铺。

import os

import numpy as np
from PIL import Image, ImageDraw

SIZE = 512
OUT_DIR = "Playground/assets/textures/town"


# ---------- 噪声 ----------

def value_noise(cells: int, rng: np.random.Generator) -> np.ndarray:
    grid = rng.random((cells, cells), dtype=np.float32)
    x = np.arange(SIZE, dtype=np.float32) * cells / SIZE
    i0 = np.floor(x).astype(np.int32)
    f = x - i0
    f = f * f * (3.0 - 2.0 * f)
    i0 %= cells
    i1 = (i0 + 1) % cells

    g00 = grid[np.ix_(i0, i0)]
    g10 = grid[np.ix_(i0, i1)]
    g01 = grid[np.ix_(i1, i0)]
    g11 = grid[np.ix_(i1, i1)]
    top = g00 * (1.0 - f[None, :]) + g10 * f[None, :]
    bot = g01 * (1.0 - f[None, :]) + g11 * f[None, :]
    return top * (1.0 - f[:, None]) + bot * f[:, None]


def fbm(base_cells: int, rng: np.random.Generator, octaves: int = 5) -> np.ndarray:
    total = np.zeros((SIZE, SIZE), np.float32)
    amp = 1.0
    norm = 0.0
    for o in range(octaves):
        total += amp * value_noise(base_cells << o, rng)
        norm += amp
        amp *= 0.5
    return total / norm


def smoothstep(edge0, edge1, x):
    t = np.clip((x - edge0) / (edge1 - edge0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def normal_from_height(height: np.ndarray, strength: float) -> np.ndarray:
    dhdx = (np.roll(height, -1, axis=1) - np.roll(height, 1, axis=1)) * 0.5
    dhdy = (np.roll(height, -1, axis=0) - np.roll(height, 1, axis=0)) * 0.5
    nx = -dhdx * strength
    ny = -dhdy * strength
    nz = np.ones_like(nx)
    length = np.sqrt(nx * nx + ny * ny + nz * nz)
    return np.stack([nx / length, ny / length, nz / length], axis=-1)


def save(name: str, albedo: np.ndarray, height: np.ndarray | None, strength: float = 2.0) -> None:
    os.makedirs(OUT_DIR, exist_ok=True)
    rgb = np.clip(albedo * 255.0 + 0.5, 0, 255).astype(np.uint8)
    Image.fromarray(rgb, "RGB").save(os.path.join(OUT_DIR, name + "_albedo.png"))
    if height is not None:
        n = normal_from_height(height, strength)
        enc = np.clip((n * 0.5 + 0.5) * 255.0 + 0.5, 0, 255).astype(np.uint8)
        Image.fromarray(enc, "RGB").save(os.path.join(OUT_DIR, name + "_normal.png"))


def grid_pixels():
    return np.mgrid[0:SIZE, 0:SIZE].astype(np.float32) + 0.5


# ---------- 材质 ----------

def brick() -> None:
    rng = np.random.default_rng(1101)
    yy, xx = grid_pixels()
    bw, bh, mortar, bevel = 64.0, 32.0, 4.5, 3.0
    rows, cols = int(SIZE / bh), int(SIZE / bw)

    row = (yy // bh).astype(np.int32)
    offset = (row % 2) * (bw * 0.5)
    col = (np.mod(xx - offset, SIZE) // bw).astype(np.int32)

    bx = np.mod(xx - offset, bw)
    by = np.mod(yy, bh)
    edge = np.minimum(np.minimum(bx, bw - bx), np.minimum(by, bh - by))
    face = smoothstep(mortar * 0.55, mortar + bevel, edge)

    tint = rng.uniform(0.78, 1.18, (rows, cols, 1)).astype(np.float32)
    hue = rng.uniform(-0.03, 0.03, (rows, cols, 1)).astype(np.float32)
    base = np.array([0.52, 0.22, 0.16], np.float32)
    brick_color = base * tint
    brick_color[..., 0] += hue[..., 0] * 0.5
    brick_color[..., 1] += hue[..., 0] * 0.2

    grain = value_noise(64, rng) * 0.35 + value_noise(128, rng) * 0.15
    brick_rgb = brick_color[row, col] * (0.82 + 0.35 * grain[..., None])
    mortar_rgb = np.array([0.60, 0.57, 0.52], np.float32) * (0.85 + 0.25 * grain[..., None])

    albedo = mortar_rgb * (1.0 - face[..., None]) + brick_rgb * face[..., None]
    height = face * 0.75 + grain * 0.05
    save("brick", albedo, height, 2.2)


def plaster() -> None:
    rng = np.random.default_rng(1102)
    n = fbm(4, rng, 5)
    fine = value_noise(128, rng)
    stain = smoothstep(0.55, 0.85, fbm(3, rng, 4))

    base = np.array([0.80, 0.75, 0.66], np.float32)
    albedo = base * (0.82 + 0.25 * n[..., None]) * (0.90 + 0.12 * fine[..., None])
    albedo *= 1.0 - 0.10 * stain[..., None]
    height = n * 0.10 + fine * 0.02
    save("plaster", albedo, height, 0.7)


def stone() -> None:
    rng = np.random.default_rng(1103)
    yy, xx = grid_pixels()
    bw, bh, mortar, bevel = 128.0, 64.0, 5.0, 4.0
    rows, cols = int(SIZE / bh), int(SIZE / bw)

    row = (yy // bh).astype(np.int32)
    offset = (row % 2) * (bw * 0.5)
    col = (np.mod(xx - offset, SIZE) // bw).astype(np.int32)
    bx = np.mod(xx - offset, bw)
    by = np.mod(yy, bh)
    edge = np.minimum(np.minimum(bx, bw - bx), np.minimum(by, bh - by))
    face = smoothstep(mortar * 0.5, mortar + bevel, edge)

    tint = rng.uniform(0.82, 1.12, (rows, cols, 1)).astype(np.float32)
    base = np.array([0.50, 0.49, 0.46], np.float32)
    block = base * tint
    grain = fbm(8, rng, 4) * 0.45 + value_noise(96, rng) * 0.2
    block_rgb = block[row, col] * (0.78 + 0.35 * grain[..., None])
    mortar_rgb = np.array([0.36, 0.35, 0.33], np.float32)

    albedo = mortar_rgb * (1.0 - face[..., None]) + block_rgb * face[..., None]
    height = face * 0.8 + grain * 0.06
    save("stone", albedo, height, 2.0)


def cobblestone() -> None:
    rng = np.random.default_rng(1104)
    yy, xx = grid_pixels()
    cells = 9
    step = SIZE / cells

    sx = (np.arange(cells)[None, :] + 0.5 + rng.uniform(-0.38, 0.38, (cells, cells))) * step
    sy = (np.arange(cells)[:, None] + 0.5 + rng.uniform(-0.38, 0.38, (cells, cells))) * step
    stone_rgb = rng.uniform(0.34, 0.56, (cells, cells, 1)).astype(np.float32)
    warm = rng.uniform(0.90, 1.10, (cells, cells, 1)).astype(np.float32)

    d1 = np.full((SIZE, SIZE), 1e9, np.float32)
    d2 = np.full((SIZE, SIZE), 1e9, np.float32)
    idx = np.zeros((SIZE, SIZE), np.int32)

    # 周期性:每个格点往 3x3 邻域复制一份,取最近和次近。
    for gy in range(cells):
        for gx in range(cells):
            for oy in (-1, 0, 1):
                for ox in (-1, 0, 1):
                    px = sx[gy, gx] + ox * SIZE
                    py = sy[gy, gx] + oy * SIZE
                    d = np.sqrt((xx - px) ** 2 + (yy - py) ** 2)
                    nearer = d < d1
                    d2 = np.where(nearer, d1, np.minimum(d2, d))
                    d1 = np.where(nearer, d, d1)
                    idx = np.where(nearer, gy * cells + gx, idx)

    border = smoothstep(0.0, 7.0, d2 - d1)
    dome = 1.0 - np.clip(d1 / (step * 0.55), 0.0, 1.0)
    height = border * (0.55 + 0.45 * dome)

    grain = fbm(16, rng, 4)
    rgb = np.stack([stone_rgb.reshape(-1)[idx], stone_rgb.reshape(-1)[idx] * 0.98,
                    stone_rgb.reshape(-1)[idx] * 0.94], axis=-1)
    rgb *= warm.reshape(-1)[idx][..., None]
    albedo = rgb * (0.72 + 0.38 * grain[..., None]) * (0.55 + 0.45 * border[..., None])
    save("cobblestone", albedo, height, 3.0)


def roof_tile() -> None:
    rng = np.random.default_rng(1105)
    yy, xx = grid_pixels()
    tw, th = 64.0, 42.0
    rows, cols = int(np.ceil(SIZE / th)), int(np.ceil(SIZE / tw))

    row = (yy // th).astype(np.int32)
    offset = (row % 2) * (tw * 0.5)
    col = (np.mod(xx - offset, SIZE) // tw).astype(np.int32)
    u = np.mod(xx - offset, tw) / tw
    v = np.mod(yy, th) / th

    profile = np.sin(np.pi * u)
    lap = smoothstep(0.0, 0.18, v)          # 每排瓦片的下缘压低,形成叠压
    height = (0.35 + 0.65 * profile) * (0.55 + 0.45 * lap)

    tint = rng.uniform(0.72, 1.12, (rows, cols, 1)).astype(np.float32)
    base = np.array([0.62, 0.28, 0.19], np.float32)
    tile = base * tint
    grain = value_noise(96, rng) * 0.25
    albedo = tile[row, col] * (0.76 + 0.30 * grain[..., None]) * (0.50 + 0.50 * height[..., None])
    save("roof_tile", albedo, height, 2.8)


def wood() -> None:
    rng = np.random.default_rng(1106)
    yy, xx = grid_pixels()
    pw, gap = 64.0, 2.0
    rows = int(SIZE / pw)

    col = (xx // pw).astype(np.int32)
    bx = np.mod(xx, pw)
    seam = smoothstep(0.0, gap + 1.0, np.minimum(bx, pw - bx))

    tint = rng.uniform(0.75, 1.12, rows).astype(np.float32)
    grain = fbm(4, rng, 4)
    streak = np.sin((xx * 0.09 + grain * 14.0) * np.pi) * 0.5 + 0.5
    fine = value_noise(128, rng)

    base = np.array([0.42, 0.26, 0.14], np.float32)
    rgb = base * tint[col][..., None] * (0.72 + 0.30 * streak[..., None]) * (0.88 + 0.18 * fine[..., None])
    albedo = rgb * (0.35 + 0.65 * seam[..., None])
    height = 0.65 * seam + streak * 0.06 + fine * 0.02
    save("wood", albedo, height, 1.2)


def metal() -> None:
    rng = np.random.default_rng(1107)
    n = fbm(8, rng, 5)
    rust = smoothstep(0.58, 0.86, n)

    # 划痕:随机线段画到位图,再按 3x3 膨胀成抗锯齿的细线。
    scratch = Image.new("L", (SIZE, SIZE), 0)
    draw = ImageDraw.Draw(scratch)
    for _ in range(42):
        x0, y0 = rng.uniform(0, SIZE, 2)
        ang = rng.uniform(0, np.pi)
        length = rng.uniform(18, 90)
        x1 = x0 + np.cos(ang) * length
        y1 = y0 + np.sin(ang) * length
        for ox in (-SIZE, 0, SIZE):
            for oy in (-SIZE, 0, SIZE):
                draw.line((x0 + ox, y0 + oy, x1 + ox, y1 + oy), fill=180, width=1)
    m = np.asarray(scratch, dtype=np.float32) / 255.0
    m = np.maximum.reduce([np.roll(np.roll(m, dy, 0), dx, 1)
                           for dy in (-1, 0, 1) for dx in (-1, 0, 1)])

    base = np.array([0.20, 0.21, 0.23], np.float32)
    rust_rgb = np.array([0.42, 0.20, 0.09], np.float32)
    albedo = base * (0.80 + 0.30 * n[..., None])
    albedo = albedo * (1.0 - rust[..., None]) + rust_rgb * rust[..., None]
    albedo = albedo * (1.0 + 0.45 * m[..., None])
    height = rust * 0.15 + m * 0.20 + n * 0.05
    save("metal", albedo, height, 1.5)


def foliage() -> None:
    rng = np.random.default_rng(1108)
    canvas = Image.new("RGB", (SIZE, SIZE), (18, 38, 12))
    draw = ImageDraw.Draw(canvas)
    for _ in range(520):
        cx, cy = rng.uniform(0, SIZE, 2)
        rx, ry = rng.uniform(7, 22, 2)
        g = rng.uniform(0.55, 1.0)
        color = (int(45 + 40 * g + rng.uniform(0, 12)),
                 int(80 + 60 * g + rng.uniform(0, 16)),
                 int(30 + 25 * g + rng.uniform(0, 10)))
        for ox in (-SIZE, 0, SIZE):
            for oy in (-SIZE, 0, SIZE):
                draw.ellipse((cx + ox - rx, cy + oy - ry, cx + ox + rx, cy + oy + ry),
                             fill=color)
    albedo = np.asarray(canvas, dtype=np.float32) / 255.0
    lum = albedo.mean(axis=-1)
    height = smoothstep(0.10, 0.55, lum) * 0.7 + value_noise(64, rng) * 0.08
    save("foliage", albedo, height, 1.6)


def burlap() -> None:
    rng = np.random.default_rng(1110)
    yy, xx = grid_pixels()
    # 4 px 一格的经纬编织,加低频污渍。
    warp = (np.mod(xx, 4.0) < 2.0).astype(np.float32)
    weft = (np.mod(yy, 4.0) < 2.0).astype(np.float32)
    weave = 0.5 * (warp + weft)
    stain = fbm(4, rng, 4)
    fine = value_noise(128, rng)

    base = np.array([0.46, 0.37, 0.25], np.float32)
    albedo = base * (0.72 + 0.28 * weave[..., None]) * (0.82 + 0.30 * stain[..., None])
    albedo *= 0.92 + 0.16 * fine[..., None]
    height = weave * 0.25 + stain * 0.08
    save("burlap", albedo, height, 1.0)


def cloth() -> None:
    rng = np.random.default_rng(1109)
    yy, xx = grid_pixels()
    stripe = (np.mod(xx, 128.0) < 64.0).astype(np.float32)
    weave = (np.mod(xx, 4.0) < 2.0).astype(np.float32) * 0.5 + \
            (np.mod(yy, 4.0) < 2.0).astype(np.float32) * 0.5
    n = fbm(8, rng, 4)

    cream = np.array([0.78, 0.72, 0.58], np.float32)
    red = np.array([0.55, 0.16, 0.12], np.float32)
    albedo = cream * (1.0 - stripe[..., None]) + red * stripe[..., None]
    albedo *= 0.82 + 0.18 * weave[..., None] + 0.10 * n[..., None]
    height = weave * 0.18 + n * 0.05
    save("cloth", albedo, height, 0.9)


def glass() -> None:
    yy, xx = grid_pixels()
    grad = smoothstep(0.0, 1.0, yy / SIZE)
    streak = (np.sin(xx * 0.05 + yy * 0.013) * 0.5 + 0.5) * 0.10
    base = np.array([0.10, 0.15, 0.17], np.float32)
    albedo = base * (0.65 + 0.55 * grad[..., None]) + streak[..., None]
    save("glass", albedo, None)


def water() -> None:
    rng = np.random.default_rng(1111)
    yy, xx = grid_pixels()
    n = fbm(4, rng, 5)
    ripple = np.sin((xx * 0.08 + n * 12.0) * np.pi) * 0.5 + 0.5
    base = np.array([0.10, 0.22, 0.24], np.float32)
    albedo = base * (0.70 + 0.50 * ripple[..., None])
    height = n * 0.6 + ripple * 0.15
    save("water", albedo, height, 1.6)


def lamp() -> None:
    yy, xx = grid_pixels()
    cx = cy = SIZE * 0.5
    r = np.sqrt((xx - cx) ** 2 + (yy - cy) ** 2) / (SIZE * 0.5)
    glow = 1.0 - smoothstep(0.0, 1.0, r)
    base = np.array([1.00, 0.82, 0.45], np.float32)
    albedo = base * (0.55 + 0.70 * glow[..., None])
    save("lamp", albedo, None)


def clay() -> None:
    rng = np.random.default_rng(1112)
    n = fbm(8, rng, 4)
    base = np.array([0.56, 0.29, 0.18], np.float32)
    albedo = base * (0.80 + 0.30 * n[..., None]) * (0.88 + 0.14 * value_noise(96, rng)[..., None])
    height = n * 0.12
    save("clay", albedo, height, 0.8)


def main() -> None:
    for fn in (brick, plaster, stone, cobblestone, roof_tile, wood, metal,
               foliage, burlap, cloth, glass, water, lamp, clay):
        fn()
        print("wrote", fn.__name__)
    print("output:", OUT_DIR)


if __name__ == "__main__":
    main()
