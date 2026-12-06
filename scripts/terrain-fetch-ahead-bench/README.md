# Terrain fetch-ahead benchmark

Scripted camera paths over public elevation tiles, run with `Map::setTerrainFetchAhead` off and on in turns. It measures how long the tiles the view wants were missing while the camera moved, the requests and bytes, the memory and the frame time.

The renderer, the tile pyramid and the fetch-ahead code are the real ones. The network and the cache are a model in the test: a file source with 20 request slots, a fixed latency and transfer rate per request, High, Regular and Low queues like the online file source, and a cache that answers every later request at once. Every run sees the same link, so runs on different machines compare.

## 1. Get the tiles

```sh
pip install numpy pillow
python3 scripts/terrain-fetch-ahead-bench/prepare_tiles.py --out /path/to/tiles
```

It downloads about 960 [Terrain Tiles on AWS](https://registry.opendata.aws/terrain-tiles/) elevation tiles (Terrarium encoding, about 100 MB) over Yosemite Valley and the high country to its north, zoom 0 to 15, and writes image tiles next to them: a hillshade with a height tint computed from the same elevation, so there is no imagery license to think about. Run it once. It skips files it already has. With `--labeled` it also writes `<out>-labeled`, whose image tiles have their zoom, x and y written on them (use it as `tiles=` for pictures: a coarse parent tile then shows as a bigger label).

## 2. Build the test runner

Any platform with a headless backend works. On Linux:

```sh
cmake --preset linux-opengl -B build-linux -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-linux --target mbgl-test-runner -j8
```

## 3. Run it

```sh
python3 scripts/terrain-fetch-ahead-bench/run_bench.py \
    --runner build-linux/mbgl-test-runner --tiles /path/to/tiles \
    --wrapper "xvfb-run -a" --pairs 5 --out bench-results
```

On a machine without a GPU, set `LIBGL_ALWAYS_SOFTWARE=1` and `EGL_PLATFORM=surfaceless` (the script sets both if they are unset). It takes about 45 minutes: six paths, two links, five pairs each, one run per path thrown away first. Inside each pair the order alternates, so neither setting gets the quiet or the busy part of the run. `bench-results/runs.csv` has every run and `bench-results/table.md` the medians.

Paths: a slow pan (150 points per second, 12 seconds), a fast pan (600 points per second, 6 seconds), a gentle turn (8 degrees per second) and a fast turn (20 degrees per second), all at pitch 60 and zoom 14, where the view needs the most tiles. Two more are at zoom 15, which needs about a quarter of them: a slow pan and a fast pan. Links: 100 ms and 2 MB/s per request, and 400 ms and 0.4 MB/s per request. The view is 160 by 240 points. That is small on purpose: the benchmark moves the camera by the clock, and a software renderer that takes over half a second per frame loses the camera's motion, which fetching ahead needs. The map's center stays on the ground (`setCenterClampedToGround`), as in an app.

## One run by hand

The runs are the `TerrainTileWarming.Bench` test, set up by the `WARM_BENCH` environment variable:

```sh
WARM_BENCH="journey=pan;speed=600;seconds=6;pitch=60;zoom=14;latency=0.4;rate=400000;tiles=/path/to/tiles;start=37.74,-119.59;warming=1" \
    build-linux/mbgl-test-runner --gtest_filter=TerrainTileWarming.Bench
```

| Key | Meaning |
| :-- | :------ |
| `journey` | `pan` (north), `turn` (in place), `zoom`, `wander` |
| `speed`, `turn`, `seconds` | Points per second, degrees per second, length of the move |
| `warming` | `1` for `setTerrainFetchAhead(true)` |
| `tiles`, `start`, `zoom`, `pitch`, `size` | The tile directory, start (`lat,lon`), view zoom and pitch, size in points |
| `latency`, `rate` | Seconds and bytes per second of one request |
| `frames`, `frameEvery` | Directory for a picture (`frame-<number>-t<seconds>.png`) every `frameEvery` seconds (default 0.1) of the move. Reading the pictures back costs time, so these runs are not measurements. |
| `lookahead`, `inflight`, `handover`, `maxpitch`, `holdback` | The fetch-ahead variables, as in `MLN_TILE_WARMING` |

It prints one `WARMBENCH` line:

| Field | Meaning |
| :---- | :------ |
| `motionMissImage`, `motionMissDem` | Tile-seconds the image and elevation tiles the view wants were not loaded, while the camera moved |
| `missImage`, `missDem` | The same until the view had settled |
| `viewRequests`, `aheadRequests`, `aheadUsed` | Requests of the view, requests ahead, tiles fetched ahead that the view then used |
| `viewMB`, `aheadMB` | Megabytes that came over the link |
| `residentStartMB`, `residentPeakMB`, `residentEndMB` | Resident memory of the process (Linux) |
| `frames`, `frameMeanMs`, `frameP50Ms`, `frameP95Ms`, `frameMaxMs` | Time between the observer's start and finish of each rendered frame, while the camera moved |
| `renderSeconds` | The same, added up over the move and the settling after it, so work a slow link puts off until after the move counts too |
| `emptyTiles` | Requests for tiles the directory does not have. Non-zero means the path leaves the area the tiles cover. |

The camera moves by the clock, so a slow renderer draws fewer frames of the same path. Frame times from a software renderer show the cost on the CPU side only. Compare runs of one machine with each other, not with another machine's.
