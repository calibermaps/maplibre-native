# 3D Terrain

MapLibre Native can drape a map over elevation data and draw it in 3D. The feature follows the [`terrain`](https://maplibre.org/maplibre-style-spec/terrain/) property of the MapLibre Style Spec and the terrain of MapLibre GL JS. It is available on the OpenGL, Metal, Vulkan and WebGPU renderers.

> [!NOTE]
> 3D terrain lives on the `feature/terrain-3d` branch for now. `TERRAIN.md` in the root of the repository holds the implementation notes for contributors. This page is for people who use terrain.

## Enable terrain

Terrain needs a `raster-dem` source and a `terrain` object that names it:

```json
{
  "version": 8,
  "sources": {
    "dem": {
      "type": "raster-dem",
      "url": "https://tiles.mapterhorn.com/tilejson.json"
    }
  },
  "terrain": {
    "source": "dem",
    "exaggeration": 1.5
  },
  "layers": []
}
```

| Property | Type | Default | Description |
| :------- | :--- | :------ | :---------- |
| `source` | string | required | ID of a `raster-dem` source |
| `exaggeration` | number | `1` | Vertical multiplier. `1` is true scale and `0` flattens the map. |

Give the source a `url` that points to a TileJSON, not an inline `tiles` array. The TileJSON carries the `encoding`, `tileSize` and `bounds`, and the source picks them up. A wrong `tileSize` makes the mesh and the elevation data disagree, and the map stays blank without an error in the log.

Two DEM encodings work: Mapbox Terrain-RGB (`mapbox`, the default) and Terrarium (`terrarium`).

You can also set terrain at runtime. Wait until the style has loaded, because loading a style replaces the terrain.

| Platform | Set terrain | Remove terrain |
| :------- | :---------- | :------------- |
| C++ | `style.setTerrain(std::make_unique<mln::style::Terrain>("dem", 1.5f))` | `style.setTerrain(nullptr)` |
| Android | `style.setTerrain(Terrain("dem", 1.5f))` | `style.setTerrain(null)` |
| iOS | `style.terrain = MLNTerrain(sourceIdentifier: "dem", exaggeration: 1.5)` | `style.terrain = nil` |

See the platform pages for examples: [Android](https://maplibre.org/maplibre-native/android/examples/styling/terrain/) and [iOS](https://maplibre.org/maplibre-native/ios/latest/documentation/maplibre/terrainexample).

## What terrain does to layers

- Background, fill, line, raster, hillshade and color-relief layers are draped on the terrain mesh.
- Symbol, circle, heatmap and fill-extrusion layers sit on the terrain surface, and symbols, circles and heatmap kernels behind a ridge are hidden.
- Custom layers are not draped. They draw after the terrain with its depth buffer, so a custom layer that tests depth is hidden by terrain in front of it.
- On Android and iOS, markers, view annotations and projection calls (`Projection.toScreenLocation`, `convertCoordinate:toPointToView:`) use the terrain surface. macOS does not yet.

A raster-dem source can be shared between terrain and a hillshade layer on MapLibre Native. MapLibre GL JS recommends separate sources, so use separate sources if the style must also run there.

## Read the ground height

Each platform can return the height of the drawn terrain under a coordinate, in meters with the exaggeration applied. The answer is empty when terrain is off or the elevation tile has not loaded yet. Divide by the exaggeration to get the true elevation.

| Platform | API |
| :------- | :-- |
| C++ | `Map::getTerrainElevation(const LatLng&)` |
| Android | `MapLibreMap.getTerrainElevation(LatLng)` (main thread) |
| iOS | `MLNMapView.terrainElevation(at:)` |

## Place the camera

With terrain on, gestures move the center of the map up onto the ground under it, so `target` and `zoom` describe a view only together with the center altitude. Save the altitude with the camera and restore it first.

| Platform | Center altitude | Eye position | Field of view |
| :------- | :-------------- | :----------- | :------------ |
| Android | `getCenterAltitude()`, `setCenterAltitudeKeepingView(double)` | `setCameraFromEye(center, centerAltitude, eye, eyeAltitude)` | `getFieldOfView()`, `setFieldOfView(degrees)` |
| iOS | `centerAltitude`, `setCenterAltitudeKeepingView(_:)` | `setCenter(_:centerAltitude:fromEyeCoordinate:eyeAltitude:)` | `fieldOfView` |

The field of view is vertical, in degrees, from 0.1 to 150. The default is about 36.87. Set it before placing the camera at an eye position, because changing it afterwards moves the camera off the eye.

## Tune performance and looks

These are options of the map, not of the style:

- Load mode (`TerrainLoadMode`): `QUALITY` (default), `BALANCED` or `PERFORMANCE` spread tile and drape work over frames on weaker GPUs.
- Skirt length (`TerrainSkirtLength`): `AUTO` (default), `NONE` or `SHARED`. Use `NONE` over a transparent background.
- Haze (color and range): fades far terrain toward a color. It is off by default.
- Center clamp (`setCenterClampedToGround`): keeps the center on the ground. It is experimental.

## Fetch tiles ahead of the camera

On a slow link, a pan or a turn over terrain can outrun the tile requests: the new ground shows holes, or a blurry parent tile, until its own tiles arrive. Fetching ahead asks for the raster and elevation tiles the camera is heading for, a moment before they come into view.

It is off by default. Turn it on after you make the map:

| Platform | Turn on |
| :------- | :------ |
| C++ | `map.setTerrainFetchAhead(true)` |
| iOS and macOS | `mapView.terrainFetchesTilesAhead = true` |
| Android | `maplibreMap.setTerrainFetchesTilesAhead(true)` |

It costs a little bandwidth, since not every tile fetched ahead is drawn. An app that wants to spare mobile data or battery can turn it on only on an unmetered network, or leave it off.

How it works:

- The map predicts where the camera will be a short time from now (by default 1.5 times a recent request's round trip plus 0.3 seconds, from 0.6 to 2.5 seconds) from the speed of its center, zoom, bearing and pitch over the last few frames. A camera that is still, or has just jumped, predicts nothing.
- It asks for the tiles of that view that are not in the current view or loaded yet, nearest to the camera first, at low priority.
- A tile fetched ahead is not decoded or kept in memory. Its response goes to the file source's cache, and the view's own tile reads it from there when it comes into view.
- It leaves room for the view. A request ahead is made only while, by the map's last count of its own waiting tiles (of every source) and requests ahead, at least four of the 20 request slots are free. A request already sent keeps its slot until it is answered or canceled.
- It asks for nothing outside a source's `bounds`.
- A request ahead is canceled when the camera turns away from it or jumps. A view tile that waits for a request ahead for more than two seconds asks for itself.

It has no effect when terrain is off, when the map is not continuous, or when the file source has no cache. Vector sources are left alone by default.

Do not turn it on with the ambient cache size set to 0: tiles fetched ahead would be downloaded again for the view.

### Tune it

The defaults suit most maps. To try other values, set the `MLN_TILE_WARMING` environment variable before the app starts, as a comma-separated list. It is read once.

| Name | Default | Meaning |
| :--- | :------ | :------ |
| `lookahead` | `0` | Seconds of camera motion to look ahead. `0` picks the time from the last round trips. |
| `inflight` | `12` | Most requests ahead on their way at once. |
| `maxpitch` | `90` | Above this pitch, in degrees, nothing is asked for. |
| `handover` | `2` | Seconds a view tile waits for its request ahead before it asks for itself. |
| `vector` | `0` | `1` also fetches vector tiles ahead. |
| `holdback` | `0` | `1` holds back a new view tile that the camera is about to leave. |

```
MLN_TILE_WARMING=lookahead=1.2,inflight=8,maxpitch=75
```

### Read the stats

Set `MLN_TILE_WARMING_LOG` to a file path and the map adds one line to it every second while it renders. The counts start when the process starts and only grow, so subtract two lines to measure a stretch.

```
1764931200.512 on=1 missRaster=3.1 missDem=1.2 missOther=0.0 nearRaster=0.9 nearDem=0.4 nearOther=0.0 made=41 answered=39 letGo=2 waitedOut=0 used=33 inFlight=2 viewPending=1 roundTrip=0.412
```

| Field | Meaning |
| :---- | :------ |
| `on` | `1` when fetching ahead is on |
| `missRaster`, `missDem`, `missOther` | Tile-seconds that tiles the view wants had no data yet, so a blurry parent tile or a hole was drawn instead. Counted for raster sources, the terrain's elevation source and the rest. One tile missing for two seconds is two. |
| `nearRaster`, `nearDem`, `nearOther` | The same for the twelve tiles nearest the camera |
| `made` | Requests ahead made |
| `answered` | Requests ahead that got a response |
| `letGo` | Requests ahead canceled because the camera turned away or jumped |
| `waitedOut` | Requests ahead a view tile stopped waiting for |
| `used` | Tiles fetched ahead that the view then came to |
| `inFlight`, `viewPending` | Requests ahead on their way now, and view tiles waiting for data now |
| `roundTrip` | Seconds a request ahead has lately taken |

Compare a run with fetching ahead off and on over the same path. Lower `miss` numbers are better. A `used` close to `made` means the prediction is good, and a large `letGo` means the camera changes direction often.

### Measure it

`scripts/terrain-fetch-ahead-bench` runs scripted camera paths over public elevation tiles, with the setting off and on in turns. Its README has the steps.

## Try it

The Android test app has five "3D Terrain" activities in its Style section. They use [Mapterhorn](https://mapterhorn.com/data-access/) elevation tiles, which cover the world. The demo tiles at `demotiles.maplibre.org` cover a small area around Innsbruck only.

## Known limitations

Each item links to an issue. Numbers are filled in when the issues are opened.

- The tile zoom rule on tilted views differs from MapLibre GL JS: [#5170](https://github.com/maplibre/maplibre-native/issues/5170)
- `symbol-height-offset` and `symbol-height-anchor` do not work with terrain: [#5171](https://github.com/maplibre/maplibre-native/issues/5171)
- The pattern on fill-extrusion walls is shifted against MapLibre GL JS: [#5172](https://github.com/maplibre/maplibre-native/issues/5172)
- Removing and re-adding terrain leaves the camera too low and the center off: [#5169](https://github.com/maplibre/maplibre-native/issues/5169)
- Drape targets have no mipmaps on Vulkan and WebGPU, so thin lines alias at a steep pitch: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- Overlay tile sources keep up to 190 tiles loaded at a ground-level eye: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- A steady view at pitch 75 costs about three times the frame time of pitch 60: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- macOS conversions ignore the terrain, and its terrain camera API is missing: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- Terrain test coverage gaps, including WebGPU not run end to end: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- `LocationIndicatorLayer` is drawn at sea level over terrain: [#5174](https://github.com/maplibre/maplibre-native/issues/5174)
- A draped layer keeps its old paint after a paint transition, a feature-state change or a zoom change within one zoom level: [#5166](https://github.com/maplibre/maplibre-native/issues/5166)
- On OpenGL the depth pass draws only 64 mesh tiles, so icons show through ridges past that: [#5167](https://github.com/maplibre/maplibre-native/issues/5167)
- A terrain whose source is missing or not a `raster-dem` blanks the draped layers: [#5168](https://github.com/maplibre/maplibre-native/issues/5168)
- A negative or very large exaggeration is not validated: [#5173](https://github.com/maplibre/maplibre-native/issues/5173)
