"""Deterministic 560x384 RGB gradient used as the ii-pix demo input."""
import sys
from PIL import Image

im = Image.new("RGB", (560, 384))
px = im.load()
for y in range(384):
    for x in range(560):
        px[x, y] = (255 * x // 559, 255 * y // 383, 255 - 255 * x // 559)
im.save(sys.argv[1])
