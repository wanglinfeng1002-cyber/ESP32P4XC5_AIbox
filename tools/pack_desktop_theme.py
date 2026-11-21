"""把 ImageGen 场景图集打包为首页使用的 RGB565 背景和带透明色的 I8 图标。"""
from pathlib import Path
import struct

from PIL import Image, ImageDraw, ImageFilter, ImageOps

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "docs/desktop-themes"
OUTPUT = ROOT / "main/ui/launcher/art"
# 默认单枚图标在原始图集中的横向中心。
CENTERS = (145, 396, 642, 893, 1142, 1395)


def icon_bytes(sprite):
    sprite = sprite.resize((144, 144), Image.Resampling.LANCZOS)
    mask = Image.new("L", sprite.size)
    mask.putdata([int(r < 42 and 8 <= g < 63 and 10 <= b < 70 and r + 4 < g)
                  for r, g, b in struct.iter_unpack("BBB", sprite.tobytes())])
    # 只清除与外边缘相连的底色，保留显示器和唱机内部的深色细节。
    for x in range(144):
        for point in ((x, 0), (x, 143), (0, x), (143, x)):
            if mask.getpixel(point) == 1:
                ImageDraw.floodfill(mask, point, 2)
    indexed = sprite.quantize(colors=255)
    palette = indexed.getpalette()
    colors = bytearray(4)  # 索引零透明，其余颜色为 LVGL BGRA 顺序。
    for i in range(255):
        r, g, b = palette[3*i:3*i+3]
        colors.extend((b, g, r, 255))
    pixels = bytes(0 if m == 2 else i + 1 for m, i in zip(mask.tobytes(), indexed.tobytes()))
    return bytes(colors) + pixels


def prepare_studio_face(scene):
    # 仅在原画指针及投影范围内，从对称的下半盘取样，保留表盘纹理与刻度。
    mask = Image.new("L", scene.size)
    pen = ImageDraw.Draw(mask)
    path = ((501, 270), (528, 289), (570, 262))
    pen.line(path, fill=255, width=18)
    for x, y in path:
        pen.ellipse((x-9, y-9, x+9, y+9), fill=255)
    mask = mask.filter(ImageFilter.GaussianBlur(1.5))
    face = scene.copy()
    for y in range(249, 305):
        for x in range(486, 584):
            face.putpixel((x, y), scene.getpixel((x, 289 + max(13, abs(289-y)))))
    scene.paste(face, mask=mask)


def rgb565(scene):
    # 在压成 RGB565 时对低位有序抖动，减少墙面和木纹浅色渐变的色带。
    bayer = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))
    data = bytearray()
    for i, (r, g, b) in enumerate(struct.iter_unpack("BBB", scene.tobytes())):
        row, col = divmod(i, scene.width)
        bias = bayer[row % 4][col % 4] * 16 + 8
        rgb565 = (((r * 31 + bias) // 255) << 11 |
                  ((g * 63 + bias) // 255) << 5 | (b * 31 + bias) // 255)
        data.extend(struct.pack("<H", rgb565))
    return data


def pack():
    with Image.open(SOURCE / "studio-scene.png") as source:
        scene = ImageOps.fit(source.convert("RGB"), (1280, 452), Image.Resampling.LANCZOS)
    prepare_studio_face(scene)
    data = rgb565(scene)
    with Image.open(SOURCE / "studio.png") as source:
        atlas = source.convert("RGB")
    with Image.open(SOURCE / "studio-room.png") as source:
        room = ImageOps.fit(source.convert("RGB"), (320, 113), Image.Resampling.LANCZOS)
    data.extend(room.tobytes("raw", "BGR"))
    with Image.open(SOURCE / "studio-games.png") as source:
        shelf = ImageOps.fit(source.convert("RGB"), (640, 226), Image.Resampling.LANCZOS)
    data.extend(shelf.tobytes("raw", "BGR"))
    # 聊天机器人需要随表情视图缩放，直接保存带透明通道的像素。
    robot = icon_bytes(atlas.crop((CENTERS[1]-124, 658, CENTERS[1]+124, 906)))
    for index in robot[1024:]:
        data.extend(robot[index*4:index*4+4])
    OUTPUT.mkdir(parents=True, exist_ok=True)
    (OUTPUT / "desk_studio.art").write_bytes(data)


if __name__ == "__main__":
    pack()
