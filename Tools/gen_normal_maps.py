# 生成 500 张不同的可平铺法线贴图,给 LayerField 的球体用。
# 输出 Playground/assets/textures/normal_maps/000.png ... 499.png,128x128。
#
# 每张图由随机周期的正弦高度场叠加,再按种子选一种结构(凹槽/圆点/条纹/纯噪声),
# 最后用中心差分求法线。周期取整数圈,保证可平铺。

import os

import numpy as np
from PIL import Image

SIZE = 128
COUNT = 500
OUT_DIR = "Playground/assets/textures/normal_maps"


def height_field(rng: np.random.Generator, kind: int) -> np.ndarray:
    yy, xx = np.mgrid[0:SIZE, 0:SIZE].astype(np.float32) / SIZE

    height = np.zeros((SIZE, SIZE), np.float32)
    for _ in range(int(rng.integers(2, 5))):
        kx = int(rng.integers(-8, 9))
        ky = int(rng.integers(-8, 9))
        if kx == 0 and ky == 0:
            kx = 1
        phase = float(rng.uniform(0.0, 2.0 * np.pi))
        amp = float(rng.uniform(0.01, 0.05))
        height += amp * np.sin(2.0 * np.pi * (kx * xx + ky * yy) + phase)

    cells = int(rng.integers(3, 9))
    if kind == 0:
        # 凹槽:到最近格线的距离做平滑倒角。
        d = np.minimum(np.abs((xx * cells) % 1.0 - 0.5),
                       np.abs((yy * cells) % 1.0 - 0.5))
        d = 0.5 - d
        height += 0.25 * np.clip(d * 6.0, 0.0, 1.0)
    elif kind == 1:
        # 圆点:每格一个凸起。
        cx = (xx * cells) % 1.0 - 0.5
        cy = (yy * cells) % 1.0 - 0.5
        r = np.sqrt(cx * cx + cy * cy)
        height += 0.25 * np.clip((0.35 - r) * 8.0, 0.0, 1.0)
    elif kind == 2:
        # 条纹:只沿一个方向。
        height += 0.15 * np.sin(2.0 * np.pi * (cells * xx))

    return height


def main() -> None:
    os.makedirs(OUT_DIR, exist_ok=True)
    for idx in range(COUNT):
        rng = np.random.default_rng(20261209 + idx)
        kind = idx % 4
        height = height_field(rng, kind)

        dx = (np.roll(height, -1, axis=1) - np.roll(height, 1, axis=1)) * 0.5
        dy = (np.roll(height, -1, axis=0) - np.roll(height, 1, axis=0)) * 0.5
        strength = float(rng.uniform(1.5, 3.5))

        nx = -dx * strength
        ny = -dy * strength
        nz = np.ones_like(nx)
        length = np.sqrt(nx * nx + ny * ny + nz * nz)
        nx, ny, nz = nx / length, ny / length, nz / length

        rgb = np.stack([nx, ny, nz], axis=-1)
        rgb = np.clip((rgb * 0.5 + 0.5) * 255.0 + 0.5, 0, 255).astype(np.uint8)
        Image.fromarray(rgb, "RGB").save(os.path.join(OUT_DIR, "%03d.png" % idx))

    print("wrote", COUNT, "normal maps to", OUT_DIR)


if __name__ == "__main__":
    main()
