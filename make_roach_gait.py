"""Generate photographed body, leg, and antenna layers for roach.exe."""
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent
LAYER_COLS, LAYER_ROWS = 3, 3
PAD_X, PAD_Y = 32, 16
ANTENNA_FRAMES = 32
ANTENNA_X, ANTENNA_Y = 266, 64
ANTENNA_W, ANTENNA_H = 118, 199
# Paths start at the visible body edge. Each side runs rear to front.
LEGS = (
    ((125, 64), (116, 48), (91, 40), (52, 34), (16, 5)),
    ((173, 62), (169, 48), (146, 25), (110, 1)),
    ((215, 70), (215, 56), (204, 37), (192, 9)),
    ((125, 128), (114, 143), (93, 149), (53, 154), (18, 181)),
    ((169, 134), (166, 140), (146, 150), (104, 173)),
    ((214, 130), (214, 137), (203, 151), (195, 168), (198, 180)),
)


def path_distance(x, y, points):
    distance = np.full_like(x, np.inf)
    for (ax, ay), (bx, by) in zip(points, points[1:]):
        dx, dy = bx - ax, by - ay
        u = np.clip(((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy), 0, 1)
        distance = np.minimum(distance, np.hypot(x - ax - u * dx, y - ay - u * dy))
    return distance


def split_antennae(source):
    pixels = np.array(source)
    y, x = np.indices(pixels.shape[:2])
    # Cut only the exposed portions; leave the bases attached to the head.
    masks = ((x >= 270) & (y < 110), (x >= 266) & (y >= 113) & ((x >= 270) | (y >= 114)))
    layers = [Image.fromarray(np.where(mask[..., None], pixels, 0)) for mask in masks]
    pixels[masks[0] | masks[1]] = 0
    return Image.fromarray(pixels), layers


def make_antenna_atlas(layers):
    atlas = Image.new('RGBA', (ANTENNA_W * ANTENNA_FRAMES, ANTENNA_H * len(layers)))
    x = ANTENNA_X + np.arange(ANTENNA_W)
    y = ANTENNA_Y + np.arange(ANTENNA_H)
    columns = np.arange(ANTENNA_W)
    distance_from_root = np.maximum(x - 270, 0)
    # The lower antenna bends toward the bottom before reaching the far right.
    # Use a linear sweep over its shorter horizontal span so the shaft moves too.
    sweeps = (24 * (distance_from_root / 110) ** 2,
              26 * distance_from_root / 91)
    for side, (layer, sweep) in enumerate(zip(layers, sweeps)):
        pixels = np.array(layer.convert('RGBa').crop((ANTENNA_X, 0, ANTENNA_X + ANTENNA_W, layer.height)))
        # A transparent extra row covers samples past the photo's bottom edge.
        padded = np.pad(pixels, ((0, 1), (0, 0), (0, 0)))
        for frame in range(ANTENNA_FRAMES):
            phase = 2 * np.pi * frame / ANTENNA_FRAMES
            offset = np.sin(phase) * sweep
            source_y = y[:, None] - offset
            low = np.floor(source_y).astype(int)
            fraction = (source_y - low)[..., None]
            texture = (padded[np.clip(low, 0, layer.height), columns] * (1 - fraction) +
                       padded[np.clip(low + 1, 0, layer.height), columns] * fraction)
            tile = Image.fromarray(np.rint(texture).astype(np.uint8), 'RGBa').convert('RGBA')
            atlas.paste(tile, (frame * ANTENNA_W, side * ANTENNA_H))
    return atlas


def make_layer_atlas(source):
    if source.size != (380, 233):
        raise ValueError('The leg paths require the calibrated 380x233 source image.')
    tw, th = source.width + 2 * PAD_X, source.height + 2 * PAD_Y
    padded = Image.new('RGBA', (tw, th))
    padded.paste(source, (PAD_X, PAD_Y))
    pixels = np.array(padded.convert('RGBa'))
    y, x = np.indices((th, tw), dtype=float)
    x -= PAD_X
    y -= PAD_Y
    distances = []
    for i, leg in enumerate(LEGS):
        root_y = leg[0][1]
        exposed = y < root_y if i < 3 else y > root_y
        distances.append(np.where(exposed, path_distance(x, y, leg), np.inf))
    owner = np.argmin(distances, axis=0)
    movable = np.min(distances, axis=0) <= 13
    layers = [Image.fromarray(np.where((movable & (owner == i))[..., None], pixels, 0), 'RGBa')
              for i in range(len(LEGS))]
    pixels[movable] = 0
    body = Image.fromarray(pixels, 'RGBa').convert('RGBA')

    atlas = Image.new('RGBA', (tw * LAYER_COLS, th * LAYER_ROWS))
    for i, tile in enumerate([body, *layers]):
        atlas.paste(tile.convert('RGBA'), (i % LAYER_COLS * tw, i // LAYER_COLS * th))
    return atlas


if __name__ == '__main__':
    with Image.open(ROOT / 'roach-photo.png') as photo:
        body, antennae = split_antennae(photo.convert('RGBA'))
    make_layer_atlas(body).save(ROOT / 'roach-layers.png')
    make_antenna_atlas(antennae).save(ROOT / 'roach-antennae.png')
