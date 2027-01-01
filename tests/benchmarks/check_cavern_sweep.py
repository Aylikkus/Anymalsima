"""Check full lod_render_smoke cavern captures, without a graphics device."""

import csv
from pathlib import Path
import sys


def require(condition, message):
    if not condition:
        raise ValueError(message)


def check(report):
    with report.open(newline="") as stream:
        stops = list(csv.DictReader(stream))
    scenes = {}
    toggles = []
    for stop in stops:
        frame = report.with_name(f"{report.stem}_{stop['phase']}.ppm")
        name = stop["scene"]
        y = float(stop["y"])
        scenes.setdefault(name, []).append(y)
        require(frame.stat().st_size == 1280 * 720 * 3 + 16, f"Truncated {frame}")
        require(int(stop["gaps"]) == 0, f"Uncovered pixels in {frame}")
        if name == "ocean":
            require(int(stop["underwater"]) == (y < 385), f"Waterline at {frame}")
        elif name == "gallery":
            # The blue lamp is centred down the axis of the test gallery.
            with frame.open("rb") as stream:
                stream.seek(16 + (360 * 1280 + 640) * 3)
                red, green, blue = stream.read(3)
            require(blue > green > red and blue > red + 12, f"Lost lamp in {frame}")
        elif name == "toggle":
            toggles.append(frame.read_bytes()[16:])

    heights = [y + d for y in range(0, 513, 16) for d in (-.25, 0, .25)
               if 0 <= y + d <= 512]
    require(scenes["up"] == heights and scenes["down"] == heights[::-1],
            f"Incomplete vertical sweep in {report}")
    require(len(scenes["gallery"]) == 7, "Missing lamp handoff")
    require(scenes["descent"][0] > 512 and scenes["descent"][-1] < 502
            and scenes["mouth"] == scenes["descent"][:1], "Incomplete walk")
    require(min(scenes["ocean"]) == 66 and scenes["ocean"][-1] > 385,
            "Missing deep dive or resurfacing")
    dark, bright, restored = toggles
    require(sum(bright) > sum(dark) and restored == dark,
            f"Night vision did not brighten and restore {report}")
    print(f"{report}: {len(stops)} stops passed")


if __name__ == "__main__":
    if not sys.argv[1:]:
        sys.exit("Supply one or more full cavern sweep CSV files")
    for path in sys.argv[1:]:
        check(Path(path))
