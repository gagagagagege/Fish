# 生成可平铺的瓷砖法线贴图: 程序化高度场 -> 法线, 不需要高模。
#
# 输出 Playground/assets/textures/TileNormal.png, 512x512, 8x8 格。
# 8x8 是为了和 Checkerboard.png 的格子对齐(它也是 8x8, 地面 UV 0-10)。
#
# 约定:
#   - 切线空间, +u 对应贴图 +x, +v 对应贴图 +y(行号增大方向), 绿色通道按 +v。
#   - 这是线性数据, 采样时不能用 sRGB 格式, 否则会被 gamma 解码。
#
# 改图案只改下面的常量: 格子数、倒角宽度、起伏强度、噪声。

import numpy as np
from PIL import Image

SIZE = 512
CELLS = 8
BEVEL = 4        # 倒角宽度(像素), 凹槽总宽约 2 * BEVEL
STRENGTH = 2.0   # 高度梯度放大倍数, 越大越陡


def periodic_noise(size: int) -> np.ndarray:
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    noise = np.zeros((size, size), np.float32)
    rng = np.random.default_rng(20261209)
    # 每个频率分量在整张图上转整数圈, 保证可平铺。
    for cycles, amplitude in ((16, 0.010), (32, 0.008), (64, 0.006), (128, 0.004)):
        ax, ay = rng.normal(size=2)
        phase = rng.uniform(0.0, 2.0 * np.pi)
        t = 2.0 * np.pi * cycles / size
        noise += amplitude * np.sin(t * (ax * xx + ay * yy) + phase)
    return noise


def main() -> None:
    cell = SIZE / CELLS
    yy, xx = np.mgrid[0:SIZE, 0:SIZE].astype(np.float32) + 0.5

    # 到最近格线的距离, 两个方向取更近的那个。
    mx = xx % cell
    my = yy % cell
    dx = np.minimum(mx, cell - mx)
    dy = np.minimum(my, cell - my)
    d = np.minimum(dx, dy)

    t = np.clip(d / BEVEL, 0.0, 1.0)
    height = t * t * (3.0 - 2.0 * t)          # 格线处 0, 格内平台 1
    height += periodic_noise(SIZE)

    # 中心差分, 用 roll 保证可平铺。
    dhdx = (np.roll(height, -1, axis=1) - np.roll(height, 1, axis=1)) * 0.5
    dhdy = (np.roll(height, -1, axis=0) - np.roll(height, 1, axis=0)) * 0.5

    nx = -dhdx * STRENGTH
    ny = -dhdy * STRENGTH
    nz = np.ones_like(nx)
    length = np.sqrt(nx * nx + ny * ny + nz * nz)
    nx, ny, nz = nx / length, ny / length, nz / length

    rgb = np.stack([nx, ny, nz], axis=-1)
    rgb = np.clip((rgb * 0.5 + 0.5) * 255.0 + 0.5, 0, 255).astype(np.uint8)

    Image.fromarray(rgb, "RGB").save("Playground/assets/textures/TileNormal.png")

    tilt = np.degrees(np.arccos(np.clip(nz, -1.0, 1.0)))
    print(f"tilt max {tilt.max():.1f} deg, mean {tilt.mean():.1f} deg")
    print(f"flat (<1 deg) {np.mean(tilt < 1.0) * 100:.1f}% of pixels")


if __name__ == "__main__":
    main()
