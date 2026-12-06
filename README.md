# EQZoneMapper

A standalone viewer that generates 3D EverQuest map files from the zone geometry in the client's
`.eqg`/`.s3d` files, and shows existing map files (stock, Brewall's...) in 3D.

Generated maps are written to `<EverQuest>\maps\ZoneMapper\<zone>.txt` in the stock map format, so
they work anywhere stock maps do (and show up as a map folder in MQNearby). Lines keep their real
heights, so height-filtering viewers show only the floor you're on.

## Using it

Run `EQZoneMapper.exe`. On first run, pick your EverQuest folder.

- **Viewing map files**: tick **Map file** and pick a folder (stock maps, Brewall's Maps, ZoneMapper...).
  Selecting a zone shows its map straight away; zone files aren't needed, so maps for removed zones work
  too. Toggle the base/_1/_2/_3 layers and labels, use the file's colors or one color, and pick any
  background color (black by default). Zones without a map in the folder are dimmed;
  custom maps that aren't zones are listed under "Other map files".
- **Generated map** / **Zone geometry**: turning either on loads the zone's geometry. Adjust the
  generation settings and the map rebuilds as you go. **Save** writes `maps\ZoneMapper\<zone>.txt`;
  **Save as defaults** keeps the settings for next time.
- **Only inside a box (this zone)**: for zones wrapped in something you don't want mapped (Plane of
  Sky sits inside a giant box), size a box by moving its North, South, West and East sides, Top and
  Bottom (north is up on the map, as in game). It's drawn in yellow, the zone geometry is cut to it,
  and lines stop at its sides. Each zone remembers its own box (`[ZoneBoxes]` in the config file),
  and Generate missing maps uses it.
- **Generate missing maps** builds a map, with the current generation settings, for every zone in your
  install that has no map in `maps\ZoneMapper` yet. It runs in the background with a progress bar and
  can be cancelled; failures are listed when you hover the button afterwards.
- **See inside** hides surfaces facing away, so you can look into caves and buildings from outside.
- Camera: hold the right (or left) mouse button to look around; W/S or the wheel fly where you're looking
  (including up and down), A/D strafe, Q/E go straight down/up, middle drag slides, Shift/Ctrl are
  fast/slow. F frames the zone, T looks straight down. The cursor's `/loc` is shown bottom right.
- **Auto-contrast** draws lines and labels whose color is too close to the background in gray.

Command line: `--zone <name>`, `--eqpath <folder>`, `--save`, `--screenshot <file.bmp>`,
`--generate-missing [N]`, `--exit`.

### Where the zone list comes from

The zone list comes from a scan of the EverQuest folder: any `.s3d` containing `<zone>.wld` and
`objects.wld`, or `.eqg` with a `.zon` file. If a `Zones.ini` (`[Expansion]` sections of
`Long Name=shortname`) sits next to the program, zones are grouped and named from it, and anything
it doesn't list goes under "Other zones in EverQuest folder". A `Zones.ini` based on MacroQuest's is
included (`viewer\Zones.ini`) and the build copies it next to the exe; to update it, replace it with
a newer one, such as MacroQuest's `data\resources\Zones.ini`.

## Settings

Kept in `config\EQZoneMapper.ini` next to the program. Generation settings (`[Settings]`):

| Key | Default | |
|---|---|---|
| FloorSlope | 50 | surfaces flatter than this (degrees) count as floor; floor edges become lines |
| WallSlices | 1 | also cut walls horizontally (needed where walls aren't joined to floors) |
| SliceStep | 15 | spacing of wall slices |
| SliceNearFloorsOnly | 1 | keep only the slice just above each floor (one outline per level) |
| SliceFloorReach | 6 | how far a wall may stand from the edge of its floor |
| MinChainLength | 10 | drop connected runs of lines shorter than this |
| SimplifyTolerance | 1 | how far simplified lines may stray from the geometry |
| MaxLines | 150000 | cap per map; the longest runs are kept (0 = no cap) |
| DropBelowZone | 1 | leave out geometry hanging below the zone: flat planes under the whole zone, leftover objects and rooms |
| BelowZoneGap | 500 | how tall an empty height gap must be to cut geometry off from the zone |
| BelowZoneMaxShare | 0.1 | only leave out geometry with at most this share of the zone's triangles, so real lower levels stay |

## Building

Dear ImGui is a git submodule, so clone with `--recursive`:

```
git clone --recursive https://github.com/jessebevil/EQZoneMapper.git
```

(In an existing clone, run `git submodule update --init`. GitHub's "Download ZIP" leaves
`viewer\imgui` empty, so clone instead.)

Then open `viewer\EQZoneMapper.vcxproj` in Visual Studio 2022 or later, or run
`msbuild viewer\EQZoneMapper.vcxproj -p:Configuration=Release -p:Platform=x64`.
It needs nothing else (no vcpkg, zlib, glm or other projects) and links the C++
runtime statically, so the result, `bin\Release\EQZoneMapper.exe`, is a single file that runs
on any 64-bit Windows.

- `core\`: the `.s3d`/`.eqg` readers and the map builder
- `viewer\`: the program (window, UI, camera, map file reader, zone scan)
- `viewer\imgui\`: Dear ImGui (submodule, pinned to v1.92.5)

To share the viewer, send `EQZoneMapper.exe`, plus `Zones.ini` if you want zones grouped by
expansion. It keeps its settings in a `config` folder
next to itself, so put it somewhere writable (not under Program Files).

## Credits

- The zone readers in `core\` (`S3dZone.cpp`, `EqgZone.cpp`, `ZoneGeometry.cpp`) are adapted from
  EQEmu's [zone-utilities](https://github.com/EQEmu/zone-utilities) (GPL v2 or later) and the mesh
  generator of [MQ2Nav](https://github.com/brainiac/MQ2Nav).
- `viewer\Zones.ini` is based on [MacroQuest](https://github.com/macroquest/macroquest)'s (GPL), with
  newer zones added.
- The UI is [Dear ImGui](https://github.com/ocornut/imgui) 1.92.5 (MIT license, see
  `viewer\imgui\LICENSE.txt`), used unmodified as a submodule: the core library plus the Win32 and
  OpenGL 2 backends.

## License

EQZoneMapper is free software: you can redistribute it and/or modify it under the terms of the
GNU General Public License as published by the Free Software Foundation, version 3 of the License.
It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the
implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See [LICENSE](LICENSE)
for details.

If you share `EQZoneMapper.exe`, the GPL requires that its source be available too, for example
alongside it or at a public link. Dear ImGui keeps its own MIT license.
