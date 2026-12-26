"""Draws the app icons. Needs Pillow."""
from PIL import Image, ImageDraw
def icon(path, bg, fg):
    n = 1024
    im = Image.new("RGBA", (n, n), (0, 0, 0, 0)); d = ImageDraw.Draw(im)
    d.rounded_rectangle((32, 32, 992, 992), 220, fill=bg)
    d.rounded_rectangle((420, 300, 860, 724), 60, fill=fg)            # center screen
    d.rounded_rectangle((164, 360, 340, 664), 50, outline=fg, width=56)  # left screen
    im.save(path, sizes=[(s, s) for s in (16, 20, 24, 32, 40, 48, 64, 128, 256)])
icon("on.ico", (0, 95, 184, 255), (255, 255, 255, 255))
icon("off.ico", (96, 96, 96, 255), (225, 225, 225, 255))
