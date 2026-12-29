"""Run the frozen Gate A corpus. Each process has its own assets and caches."""
import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import shlex
import subprocess
import sys
from time import perf_counter

FIXTURE = Path(__file__).resolve().parents[1] / "fixtures/feature_cases.json"
FIELDS = {
    "feature-v1": "shape seed width height generator projection height_seed humidity_seed "
                  "temperature_seed feature_seed min_temp max_temp richness energy chunks",
    "final": "x z features height temperature temperature_c humidity energy land_height_m "
             "land_height_sea_m water_distance landform_level_m flow strength biome land "
             "vegetation crust ravine preview_water",
    "chunk": "x y z air_bound",
    "column": "x z surface_y floor_y roof_under slope shape generated_wet ice_depth snow_depth "
              "snow_slope legacy_ice lava_top vent_block vent_y lava_owner glacier water_y "
              "body reach flow_x flow_z edited fill river_depth graded ceiling rocks soil floor_soil",
    "tile": "x y z block shape liquid origin level sun light cover cover_state",
    "end": "regions chunks",
    **dict.fromkeys(("block", "rock", "soil", "cover"), "id key"),
}
FIELDS = {name: ["stage", *fields.split()] for name, fields in FIELDS.items()}


def layout(case, corpus):
    size = case["size"]
    yield "feature-v1", [case["shape"], case["seed"], size, size, corpus["generator"],
                         case["projection"], *corpus["settings"], len(case["chunks"])]
    for kind in ("block", "rock", "soil", "cover"):
        for index in range(1, corpus["resources"][kind] + 1):
            yield kind, [index]
    for z in range(size):
        for x in range(size):
            yield "final", [x, z]
    for chunk in case["chunks"]:
        yield "chunk", chunk
        for z in range(16):
            for x in range(16):
                yield "column", [x, z]
        for z in range(16):
            for y in range(16):
                for x in range(16):
                    yield "tile", [x, y, z]
    yield "end", [size * size, len(case["chunks"])]


class Difference(ValueError):
    pass


def check_record(where, prefix, names, left, right, fields):
    if (not left.endswith(b"\n") or fields[:len(prefix)] != prefix
            or len(fields) != len(names)):
        raise Difference(f"{where}: invalid reference, got {fields[:6]}")
    if left != right:
        actual = right.decode().split()
        for index, (name, value) in enumerate(zip(names, fields)):
            other = actual[index] if index < len(actual) else "<missing>"
            if other != value:
                raise Difference(f"{where} {name}: expected {value}, actual {other}")
        raise Difference(f"{where}: extra fields or malformed record")


def placement_layout(case, corpus):
    n = case["size"]
    yield ["placement-v1", case["shape"], case["seed"], n, n, case["projection"]], ()
    names = FIELDS["final"][:-1] + ["lake_coverage"]
    for stage in case["stages"]:
        for z in range(n):
            for x in range(n):
                yield [stage, x, z], names
    yield ["end", corpus["generator"]], ()


def compare_stages(reference, other, case, corpus, mutate=False):
    digest = sha256()
    with reference.with_suffix(".stages").open("rb") as expected, \
            other.with_suffix(".stages").open("rb") as actual:
        for line, (prefix, names) in enumerate(placement_layout(case, corpus), 1):
            left = expected.readline()
            right = actual.readline()
            digest.update(left)
            if mutate and prefix == ["hydrology", 0, 0]:
                edited = right.split()
                edited[-1] = str(int(edited[-1]) ^ 1).encode()
                right = b" ".join(edited) + b"\n"
            where = f"placement line {line} {prefix}"
            check_record(where, list(map(str, prefix)), names or prefix,
                         left, right, left.decode().split())
        if expected.read(1) or actual.read(1):
            raise Difference("unexpected placement after end")
    if digest.hexdigest() != case["placement_sha256"]:
        raise Difference(f"unexpected placement digest {digest.hexdigest()}")


def compare(reference, candidate, case, corpus):
    digest = sha256()
    counts = Counter()
    chunk = None
    with reference.open("rb") as expected:
        for line, (stage, coords) in enumerate(layout(case, corpus), 1):
            left = expected.readline()
            right = next(candidate, b"")
            digest.update(left)
            fields = left.decode().split()
            names = FIELDS[stage]
            if stage == "chunk":
                chunk = coords
            where = f"line {line} {stage} {coords}"
            if chunk and stage in ("column", "tile"):
                axes = (0, 2) if stage == "column" else (0, 1, 2)
                world = [16 * chunk[i] + v for i, v in zip(axes, coords)]
                where += f" chunk={chunk} world={world} region={[world[0]//128, world[-1]//128]}"
            prefix = [stage, *map(str, coords)]
            check_record(where, prefix, names, left, right, fields)
            if stage == "final" and fields[3] != "-":
                counts.update(fields[3].split(","))
        if expected.read(1) or next(candidate, None) is not None:
            raise Difference("unexpected record after end")
    if not counts or counts != Counter(case["features"]):
        raise Difference(f"feature counts expected {case['features']}, actual {dict(counts)}")
    return digest.hexdigest()


def corrupted(stream, field):
    changed = False
    for raw in stream:
        stage = raw.split(b" ", 1)[0].decode()
        if not changed and stage == "chunk" and field == "chunk":
            # Skip an entire chunk, including all columns and all-air cells.
            for _ in range(256 + 4096):
                next(stream)
            changed = True
            continue
        if not changed and (stage, field) in (("final", "features"), ("final", "height"),
                                             ("tile", "block")):
            record = raw.split()
            i = FIELDS[stage].index(field)
            if field == "features":
                keys = set(record[i].split(b",")) - {b"-"}
                record[i] = b",".join(sorted(keys ^ {b"lake"})) or b"-"
            else:
                record[i] = str(int(record[i]) ^ 1).encode()
            raw = b" ".join(record) + b"\n"
            changed = True
        yield raw


def controls(reference, case, corpus):
    try:
        compare_stages(reference, reference, case, corpus, mutate=True)
    except Difference as error:
        if "lake_coverage:" not in str(error):
            raise
    else:
        raise Difference("missed intermediate hydrology corruption")
    for field in ("features", "height", "block", "chunk"):
        with reference.open("rb") as stream:
            try:
                compare(reference, corrupted(stream, field), case, corpus)
            except Difference as error:
                if f" {field}" not in str(error):
                    raise
            else:
                raise Difference(f"missed negative control {field}")


def export(binary, directory, case):
    directory.mkdir(exist_ok=True, parents=True)
    output = directory / "records"
    coords = [str(v) for chunk in case["chunks"] for v in chunk]
    start = perf_counter()
    subprocess.run([binary.resolve(), output.name, case["shape"], str(case["seed"]),
                    str(case["size"]), *coords], cwd=directory, check=True, timeout=180)
    print(f"{directory.name} {perf_counter() - start:.3f}s", flush=True)
    return output


def run(args, name, case, corpus):
    chunks = case["chunks"]
    if not chunks or len(set(map(tuple, chunks))) != len(chunks):
        raise ValueError("missing or repeated chunks")
    directory = args.output / name
    if args.quick:
        reference = export(args.candidate, directory / "quick", case)
        repeat = reference
    else:
        if args.reference.samefile(args.candidate):
            raise ValueError("use independent binaries for the differential run")
        reference = export(args.reference, directory / "reference", case)
        repeat = export(args.reference, directory / "repeat", case)
    compare_stages(reference, repeat, case, corpus)
    with repeat.open("rb") as stream:
        digest = compare(reference, stream, case, corpus)
    if digest != case["sha256"]:
        raise Difference(f"expected sha256 {case['sha256']}, actual {digest}")
    print(f"{name} verified sha256 {digest}")
    if args.controls:
        controls(reference, case, corpus)
        print("all five negative controls detected")
    if args.quick:
        return
    candidate = export(args.candidate, directory / "candidate", case)
    compare_stages(reference, candidate, case, corpus)
    with candidate.open("rb") as stream:
        compare(reference, stream, case, corpus)
    stages = len(case["stages"])
    print(f"{name} matched {stages} placement stages, "
          f"{case['size']**2} regions, {len(chunks)} chunks, "
          f"{256*len(chunks)} columns, {4096*len(chunks)} tiles")


def main():
    corpus = json.loads(FIXTURE.read_text())
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--reference", type=Path)
    mode.add_argument("--quick", action="store_true", help="check candidate against frozen digest only")
    parser.add_argument("--candidate", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--case", choices=corpus["cases"])
    parser.add_argument("--controls", action="store_true")
    args = parser.parse_args()
    for name, case in corpus["cases"].items():
        if args.case and args.case != name:
            continue
        try:
            run(args, name, case, corpus)
        except (OSError, subprocess.SubprocessError, ValueError) as error:
            mode_args = ["--quick"] if args.quick else ["--reference", str(args.reference)]
            cmd = [sys.executable, __file__, *mode_args,
                   "--candidate", str(args.candidate), "--output", str(args.output),
                   "--case", name]
            if args.controls:
                cmd.append("--controls")
            sys.exit(f"{name} {case['shape']} seed={case['seed']} size={case['size']} "
                     f"generator={corpus['generator']} projection={case['projection']} "
                     f"settings={corpus['settings']}\n{error}\nReplay: {shlex.join(cmd)}")


if __name__ == "__main__":
    main()
