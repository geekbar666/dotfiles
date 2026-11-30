"""Grade ASCII wallpapers against the original painting.
Both are averaged per character cell in linear light (what the eye sees from a normal distance), converted to
CIE Lab, and compared: mean dE76 (lower = closer), plus brightness ratio (100% = same brightness)."""
import sys, re, numpy as np
from PIL import Image

def srgb_to_lin(a): return np.where(a <= 0.04045, a / 12.92, ((a + 0.055) / 1.055) ** 2.4)
def lin_to_lab(lin):
    M = np.array([[0.4124, 0.3576, 0.1805], [0.2126, 0.7152, 0.0722], [0.0193, 0.1192, 0.9505]])
    xyz = lin @ M.T / np.array([0.95047, 1.0, 1.08883])
    f = np.where(xyz > 0.008856, np.cbrt(xyz), 7.787 * xyz + 16 / 116)
    return np.stack([116 * f[..., 1] - 16, 500 * (f[..., 0] - f[..., 1]), 200 * (f[..., 1] - f[..., 2])], -1)
def cells(img, cw, ch):
    a = srgb_to_lin(np.asarray(img.convert('RGB'), np.float64) / 255)
    h, w = a.shape[:2]
    return a.reshape(h // ch, ch, w // cw, cw, 3).mean(axis=(1, 3))
def original(path, focus, trim, W=1920, H=1080):
    img = Image.open(path).convert('RGB')
    if trim:
        dx, dy = round(img.width * trim), round(img.height * trim)
        img = img.crop((dx, dy, img.width - dx, img.height - dy))
    want = W / H; iw, ih = img.size
    if iw / ih > want:
        nw = round(ih * want); x0 = round((iw - nw) * focus); img = img.crop((x0, 0, x0 + nw, ih))
    else:
        nh = round(iw / want); y0 = round((ih - nh) * focus); img = img.crop((0, y0, iw, y0 + nh))
    return img.resize((W, H), Image.LANCZOS)
def grade(orig, wall, cw=6, ch=12):
    o, w = cells(orig, cw, ch), cells(wall, cw, ch)
    de = np.linalg.norm(lin_to_lab(o) - lin_to_lab(w), axis=-1).mean()
    yo, yw = (o @ [0.2126, 0.7152, 0.0722]).mean(), (w @ [0.2126, 0.7152, 0.0722]).mean()
    return de, yw / yo * 100
