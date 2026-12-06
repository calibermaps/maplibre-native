#!/usr/bin/env python3
"""Download public elevation tiles and derive matching image tiles for the fetch-ahead benchmark.

Elevation: Terrain Tiles on AWS (https://registry.opendata.aws/terrain-tiles/), Terrarium encoding.
Image tiles: hillshade with a height tint, computed here from the same elevation, so the run needs
no imagery license and no private data.

    python3 prepare_tiles.py --out /path/to/tiles

writes <out>/dem/{z}/{x}/{y}.png and <out>/image/{z}/{x}/{y}.png for z 0..15 over the benchmark's
area (a box around the start of the camera paths) and <out>/manifest.json.
Needs numpy and Pillow.
"""

import argparse
import concurrent.futures
import io
import json
import math
import os
import sys
import time
import urllib.request

import numpy as np
from PIL import Image, ImageDraw, ImageFont

SOURCE = "https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{z}/{x}/{y}.png"
# Yosemite Valley, looking north into the high country
START = (37.7400, -119.5900)
MAX_ZOOM = 15


def tile_of(lat, lon, z):
    n = 2**z
    x = int((lon + 180.0) / 360.0 * n)
    y = int((1.0 - math.asinh(math.tan(math.radians(lat))) / math.pi) / 2.0 * n)
    return min(max(x, 0), n - 1), min(max(y, 0), n - 1)


def fetch(url, tries=5):
    for attempt in range(tries):
        try:
            request = urllib.request.Request(url, headers={"User-Agent": "terrain-fetch-ahead-bench"})
            with urllib.request.urlopen(request, timeout=30) as response:
                return response.read()
        except Exception:
            if attempt == tries - 1:
                raise
            time.sleep(1.5 * (attempt + 1))


def terrarium_to_metres(png):
    rgb = np.asarray(Image.open(io.BytesIO(png)).convert("RGB"), dtype=np.float64)
    return rgb[..., 0] * 256.0 + rgb[..., 1] + rgb[..., 2] / 256.0 - 32768.0


def shade(heights, cell, low, high):
    """Hillshade (sun from the north-west, 45 degrees up) times a green-to-white height tint."""
    dy, dx = np.gradient(heights, cell)
    slope = np.arctan(np.hypot(dx, dy))
    aspect = np.arctan2(-dx, dy)
    azimuth, altitude = math.radians(315.0), math.radians(45.0)
    light = np.sin(altitude) * np.cos(slope) + np.cos(altitude) * np.sin(slope) * np.cos(azimuth - aspect)
    light = np.clip(light, 0.0, 1.0)
    t = np.clip((heights - low) / max(high - low, 1.0), 0.0, 1.0)[..., None]
    stops = np.array(
        [[0.00, 104, 148, 84], [0.20, 176, 176, 104], [0.45, 168, 136, 100], [0.70, 186, 180, 172], [1.00, 250, 250, 250]]
    )
    colour = np.stack([np.interp(t[..., 0], stops[:, 0], stops[:, c]) for c in (1, 2, 3)], axis=-1)
    return np.clip(colour * (0.45 + 0.55 * light[..., None]) * 1.1, 0, 255).astype(np.uint8)


def label_font(size):
    for name in ("Helvetica.ttc", "DejaVuSans.ttf", "Arial.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            pass
    return ImageFont.load_default()


def labeled(tile, z, x, y):
    """The tile with its edge and its zoom/x/y written on it, so that a coarse parent tile shows."""
    image = Image.fromarray(tile)
    draw = ImageDraw.Draw(image)
    draw.rectangle((0, 0, 255, 255), outline=(200, 40, 40), width=2)
    draw.line((0, 128, 255, 128), fill=(200, 40, 40, 255), width=1)
    draw.line((128, 0, 128, 255), fill=(200, 40, 40, 255), width=1)
    draw.text((10, 10), f"{z}/{x}/{y}", font=label_font(30 if z >= 10 else 40), fill=(255, 255, 255), stroke_width=2,
              stroke_fill=(0, 0, 0))
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", required=True)
    parser.add_argument("--lat", type=float, default=START[0])
    parser.add_argument("--lon", type=float, default=START[1])
    parser.add_argument("--west-east-km", type=float, default=8.0, help="half width of the area")
    parser.add_argument("--south-km", type=float, default=6.0)
    parser.add_argument("--north-km", type=float, default=32.0)
    parser.add_argument("--jobs", type=int, default=6)
    parser.add_argument("--labeled", action="store_true",
                        help="also write <out>-labeled with the zoom/x/y written on every image tile, for pictures")
    args = parser.parse_args()

    kmlat = 111.32
    kmlon = 111.32 * math.cos(math.radians(args.lat))
    south, north = args.lat - args.south_km / kmlat, args.lat + args.north_km / kmlat
    west, east = args.lon - args.west_east_km / kmlon, args.lon + args.west_east_km / kmlon

    wanted = {}
    for z in range(MAX_ZOOM + 1):
        x0, y1 = tile_of(south, west, z)
        x1, y0 = tile_of(north, east, z)
        wanted[z] = (x0, x1, y0, y1)
    count = sum((b[1] - b[0] + 1) * (b[3] - b[2] + 1) for b in wanted.values())
    print(f"{count} elevation tiles, {(wanted[MAX_ZOOM][1] - wanted[MAX_ZOOM][0] + 1)} x "
          f"{(wanted[MAX_ZOOM][3] - wanted[MAX_ZOOM][2] + 1)} at zoom {MAX_ZOOM}")

    jobs = [(z, x, y) for z, (x0, x1, y0, y1) in wanted.items() for x in range(x0, x1 + 1) for y in range(y0, y1 + 1)]
    raw = {}

    def get(job):
        z, x, y = job
        path = os.path.join(args.out, "dem", str(z), str(x), f"{y}.png")
        if os.path.exists(path):
            with open(path, "rb") as f:
                return job, f.read()
        data = fetch(SOURCE.format(z=z, x=x, y=y))
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
        return job, data

    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        for done, (job, data) in enumerate(pool.map(get, jobs), 1):
            raw[job] = data
            if done % 50 == 0:
                print(f"  {done}/{count}", flush=True)

    # One mosaic per zoom so that the shading is continuous across tile edges
    total_bytes = sum(len(d) for d in raw.values())
    z15 = [j for j in raw if j[0] == MAX_ZOOM]
    top = max(terrarium_to_metres(raw[j]).max() for j in z15)
    bottom = min(terrarium_to_metres(raw[j]).min() for j in z15)
    for z, (x0, x1, y0, y1) in wanted.items():
        cell = 40075016.686 * math.cos(math.radians(args.lat)) / (256 * 2**z)
        mosaic = np.zeros(((y1 - y0 + 1) * 256, (x1 - x0 + 1) * 256))
        for x in range(x0, x1 + 1):
            for y in range(y0, y1 + 1):
                mosaic[(y - y0) * 256:(y - y0 + 1) * 256, (x - x0) * 256:(x - x0 + 1) * 256] = terrarium_to_metres(
                    raw[(z, x, y)]
                )
        rgb = shade(mosaic, cell, bottom, top)
        for x in range(x0, x1 + 1):
            for y in range(y0, y1 + 1):
                path = os.path.join(args.out, "image", str(z), str(x), f"{y}.png")
                os.makedirs(os.path.dirname(path), exist_ok=True)
                piece = np.ascontiguousarray(rgb[(y - y0) * 256:(y - y0 + 1) * 256, (x - x0) * 256:(x - x0 + 1) * 256])
                Image.fromarray(piece).save(path, optimize=False)
                if args.labeled:
                    path = os.path.join(args.out + "-labeled", "image", str(z), str(x), f"{y}.png")
                    os.makedirs(os.path.dirname(path), exist_ok=True)
                    labeled(piece, z, x, y).save(path)
    if args.labeled:
        link = os.path.join(args.out + "-labeled", "dem")
        if not os.path.lexists(link):
            os.symlink(os.path.abspath(os.path.join(args.out, "dem")), link)
    with open(os.path.join(args.out, "manifest.json"), "w") as f:
        json.dump(
            {
                "source": SOURCE,
                "encoding": "terrarium",
                "start": [args.lat, args.lon],
                "bounds": [west, south, east, north],
                "maxzoom": MAX_ZOOM,
                "tiles": count,
                "demBytes": total_bytes,
                "heightRangeMetres": [bottom, top],
            },
            f,
            indent=2,
        )
    print(f"done: {total_bytes / 1e6:.1f} MB of elevation, heights {bottom:.0f} to {top:.0f} m")


if __name__ == "__main__":
    sys.exit(main())
