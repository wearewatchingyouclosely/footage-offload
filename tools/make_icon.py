#!/usr/bin/env python3
"""Draws the Footage Offload icon: a yellow SD card, a green arrow down, a drive bar.
Writes assets/images/footage-offload.png (100 px), footage-offload_100.png, footage-offload_80.png and
assets/store/icon.png (256 px). Run from the project root."""
from PIL import Image, ImageDraw

S = 400                                   # draw big, downsample for smooth edges
img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
d = ImageDraw.Draw(img)
# SD card: rounded body with the cut corner top-right
x0, y0, x1, y1 = 110, 20, 290, 230
d.rounded_rectangle([x0, y0, x1, y1], radius=22, fill="#F6CA1E")
d.polygon([(x1 - 60, y0 - 2), (x1 + 2, y0 - 2), (x1 + 2, y0 + 60)], fill=(0, 0, 0, 0))
for i in range(4):                        # contacts
    cx = x0 + 28 + i * 34
    d.rounded_rectangle([cx, y0 + 26, cx + 20, y0 + 80], radius=5, fill="#8A6A00")
# arrow
d.rectangle([182, 140, 218, 268], fill="#31CE31")
d.polygon([(140, 258), (260, 258), (200, 320)], fill="#31CE31")
# drive
d.rounded_rectangle([40, 312, 360, 380], radius=16, fill="#2F6FE0")
d.ellipse([306, 336, 326, 356], fill="#FFFFFF")
for name, size in (("images/footage-offload.png", 100), ("images/footage-offload_100.png", 100),
                   ("images/footage-offload_80.png", 80), ("store/icon.png", 256)):
    img.resize((size, size), Image.LANCZOS).save(f"assets/{name}", optimize=True)
print("ok")
