"""Run the frozen Gate A corpus. Each process has its own assets and caches."""
import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import shlex
import subprocess
import sys
from tempfile import TemporaryDirectory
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

FULL_FIELDS = {
    "details-v1": "stage shape seed width height generator projection chunks",
    "fullchunk": "stage x y z highest roots edits piece_cells piece_removals stamp_day stamp_version piece_rows",
    "tile": "stage x y z block shape liquid origin level sun light cover cover_state "
            "root_owner root_block root_cover root_cover_state root_shape root_edited "
            "piece_entry piece_count",
    "piece": "stage cx cy cz x y z id block shape offset_x offset_y offset_z fill "
             "ceiling origin_kind origin_owner",
    "flora": "stage x y z resolved stamp_day stamp_version count",
    "plant": "stage x y z px pz py species flags seed rotation birth harvest",
    "snowheader": "stage x y z supported",
    "snow": "stage x y z lx lz wx wz pack bottom top capacity snow_depth snow_slope "
            "generated_wet ice_depth glacier shape_profile shape_facing",
    "end": "stage chunks",
}
FULL_FIELDS = {name: fields.split() for name, fields in FULL_FIELDS.items()}

QUERY_FIELDS = {
    "queries-v1": "stage shape seed width height generator projection chunks",
    "surface": "stage cx cy cz lx lz wx wz ground_y floor_y surface_y column_floor_y "
               "roof_under shape material rock_material snow_top glacier water_y "
               "water_body water_reach flow_x flow_z edited top_fill river_depth "
               "graded floor_cover roof_material cover_layer cover_density cover_tint "
               "initial_cover_type initial_height initial_water_depth initial_snow_depth "
               "initial_material initial_cover_layer initial_cover_density initial_cover_tint "
               "initial_ice initial_ice_sheet initial_glacier initial_lava structure_top "
               "has_roof has_cliff needs_stepped flat_profile ground_water_y ground_body "
               "ground_reach",
    "bands": "stage x y z ground_x ground_z ground_min ground_max ground_partial "
             "water_present water_min water_max water_partial",
    "lod": "stage x y z lx lz spacing height",
    "aliasheader": "stage x y z count",
    "alias": "stage x y z image_x image_z turn ax az surface_y material rock_material "
             "water_y water_body water_reach shape snow_top overhang",
    "collision": "stage x y z tested hit distance point_x point_y point_z normal_x "
                 "normal_y normal_z cell_valid cell_x cell_y cell_z piece",
    "landing": "stage x y z tested hit fraction point_x point_y point_z normal_x normal_y normal_z",
    "reservoirheader": "stage x y z pools local_cells",
    "pool": "stage x y z id level fill parent closed_crest",
    "localwater": "stage x y z x y z fill",
    "weather": "stage cx cy cz cloud precipitation visual temperature_offset baseline "
               "temperature wind_x wind_z wind_speed snow_fraction condition daylight",
    "end": "stage chunks",
}
QUERY_FIELDS = {name: fields.split() for name, fields in QUERY_FIELDS.items()}

RELOAD_FIELDS = {
    name: names for name, names in FULL_FIELDS.items()
}
RELOAD_FIELDS.update({
    "reload-v1": FULL_FIELDS["details-v1"],
    "editheader": "stage count".split(),
    "edit": "stage cx cy cz x y z status block remove_status".split(),
    "reloadchunk": FULL_FIELDS["fullchunk"],
    "rtile": FULL_FIELDS["tile"],
    "rpiece": FULL_FIELDS["piece"],
    "rflora": FULL_FIELDS["flora"],
    "rplant": FULL_FIELDS["plant"],
    "rsnowheader": FULL_FIELDS["snowheader"],
    "rsnow": FULL_FIELDS["snow"],
    "reload_end": FULL_FIELDS["end"],
})


def dimensions(case):
    width = case.get("width", case.get("size"))
    height = case.get("height", width)
    return width, height


def layout(case, corpus):
    width, height = dimensions(case)
    yield "feature-v1", [case["shape"], case["seed"], width, height,
                         corpus["generator"], case["projection"],
                         *case.get("settings", corpus["settings"]), len(case["chunks"])]
    for kind in ("block", "rock", "soil", "cover"):
        for index in range(1, corpus["resources"][kind] + 1):
            yield kind, [index]
    for z in range(height):
        for x in range(width):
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
    yield "end", [width * height, len(case["chunks"])]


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
    width, height = dimensions(case)
    yield ["placement-v1", case["shape"], case["seed"], width, height,
           case["projection"]], ()
    names = FIELDS["final"][:-1] + ["lake_coverage"]
    for stage in case["stages"]:
        for z in range(height):
            for x in range(width):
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


LANDMARK = ("x z key kind center_x center_z radius base rim floor seed wetland_base "
            "neighbors wet_active wet_x wet_z wet_radius strength depression province pockets")
OWNER_FIELDS = {
    "owners-v1": "seed width height generator projection",
    "published": "seed width height generator projection",
    "region": "x z ceiling",
    "landmark": LANDMARK,
    "water": LANDMARK,
    "province": "x z key family reference_x reference_z cell_x cell_z size size_x size_z "
                "center_x center_z radius_x radius_z exponent lift fade seed",
    "pocket": "x z key body center_x center_z radius bed level",
    "volcano": "x z key center_x center_z radius rim_inner rim_outer vent_radius "
               "base peak bed lava basalt_block vent_block",
    "ravine": "x z key selector axis cell_x cell_z start_rx start_rz end_rx end_rz count "
              "start_x start_z dir_x dir_z length amplitude phase floor_width wall_width "
              "rim_width head_fade mouth_fade seed",
    "glacier": "x z shape center_x center_z extent half_width dir_x dir_z bend rise pointed seed",
    "cliff": "x z start_x start_z end_x end_z owner_x owner_z active center_x center_z "
             "dir_x dir_z half_length half_width rise",
    "fan": "fork_x fork_z reach seed dir_x dir_z length half_width stage outlets",
    "outlet": "reach inlet_x inlet_z mouth_x mouth_z capacity",
    "end": "regions",
}
for _phase in ("fallback", "cliffs", "preflight", "hydrology"):
    OWNER_FIELDS[_phase] = OWNER_FIELDS["owners-v1"]
OWNER_FIELDS = {key: ["type", *value.split()] for key, value in OWNER_FIELDS.items()}


def owner_mutation_field(case):
    return "radius" if any(counts.get("landmark", 0)
                           for counts in case["owner_counts"].values()) else "ceiling"


def compare_owners(reference, other, case, corpus, mutate=False):
    compare_geometry(reference, other, case, corpus, ".owners",
                     list(case["owner_counts"].items()), case["owner_sha256"],
                     mutate, owner_mutation_field(case))
    # A retry can legitimately repeat the same pre-veto phase.
    veto = [(entry["stage"], entry["counts"]) for entry in case["veto_counts"]]
    compare_geometry(reference, other, case, corpus, ".veto", veto, case["veto_sha256"])


def compare_geometry(reference, other, case, corpus, suffix, snapshots, checksum,
                     mutate=False, mutate_field="radius"):
    digest = sha256()
    width, height = dimensions(case)
    metadata = list(map(str, [case["seed"], width, height, corpus["generator"], case["projection"]]))
    counts = []
    phases = {name for name, _ in snapshots}
    phase = None
    region = None
    with reference.with_suffix(suffix).open("rb") as expected, \
            other.with_suffix(suffix).open("rb") as actual:
        for line, left in enumerate(expected, 1):
            right = actual.readline()
            digest.update(left)
            fields = left.decode().split()
            if not fields or fields[0] not in OWNER_FIELDS or phase == "end":
                raise Difference(f"unexpected owner record at line {line}")
            tag = fields[0]
            names = OWNER_FIELDS[tag]
            prefix = [tag]
            if tag in phases:
                if len(counts) >= len(snapshots) or snapshots[len(counts)][0] != tag:
                    raise Difference(f"out of order geometry stage {tag}")
                phase = tag
                region = None
                counts.append(Counter())
                prefix.extend(metadata)
            elif tag == "end":
                if not counts or len(counts) != len(snapshots):
                    raise Difference(f"missing {suffix} snapshot")
                phase = tag
                prefix.append(str(width * height))
            elif phase not in phases:
                raise Difference("missing owner header")
            else:
                if tag == "region":
                    index = counts[-1][tag]
                    region = [str(index % width), str(index // width)]
                    prefix.extend(region)
                elif tag in ("landmark", "volcano", "glacier", "cliff", "ravine"):
                    if not region:
                        raise Difference("owner before region")
                    prefix.extend(region)
                counts[-1][tag] += 1
            if mutate and ((mutate_field == "radius" and tag == "landmark") or
                           (mutate_field == "ceiling" and tag == "region")):
                edited = right.split()
                index = names.index(mutate_field)
                edited[index] = str(int(edited[index]) ^ 1).encode()
                right = b" ".join(edited) + b"\n"
            where = f"{phase} line {line} {tag} {fields[1:4]}"
            check_record(where, prefix, names, left, right, fields)
        if phase != "end" or actual.read(1):
            raise Difference("missing end or extra geometry records")
    for (stage, required), seen in zip(snapshots, counts):
        if required != seen or seen["region"] != width * height:
            raise Difference(f"{stage} expected owner counts {required}, actual {seen}")
    if digest.hexdigest() != checksum:
        raise Difference(f"unexpected {suffix} digest {digest.hexdigest()}")


def stream_record(expected, actual, digest):
    left = expected.readline()
    right = actual.readline()
    if not left:
        raise Difference("unexpected end of reference stream")
    if not right:
        raise Difference("missing candidate record")
    digest.update(left)
    return left, right, left.decode().split()


def compare_full(reference, other, case, corpus, mutate=False):
    digest = sha256()
    with reference.with_suffix(".full").open("rb") as expected, \
            other.with_suffix(".full").open("rb") as actual:
        left, right, fields = stream_record(expected, actual, digest)
        width, height = dimensions(case)
        prefix = ["details-v1", case["shape"], str(case["seed"]),
                  str(width), str(height), str(corpus["generator"]),
                  str(case["projection"]), str(len(case["chunks"]))]
        check_record("details header", prefix, FULL_FIELDS["details-v1"],
                     left, right, fields)
        for chunk in case["chunks"]:
            left, right, fields = stream_record(expected, actual, digest)
            chunk_prefix = ["fullchunk", *map(str, chunk)]
            check_record(f"fullchunk {chunk}", chunk_prefix,
                         FULL_FIELDS["fullchunk"], left, right, fields)
            piece_rows = int(fields[-1])
            for z in range(16):
                for y in range(16):
                    for x in range(16):
                        left, right, fields = stream_record(expected, actual, digest)
                        prefix = ["tile", *map(str, (x, y, z))]
                        if mutate and prefix == ["tile", "0", "0", "0"]:
                            edited = right.split()
                            i = FULL_FIELDS["tile"].index("block")
                            edited[i] = str(int(edited[i]) ^ 1).encode()
                            right = b" ".join(edited) + b"\n"
                        check_record(f"full tile {chunk} {x,y,z}", prefix,
                                     FULL_FIELDS["tile"], left, right, fields)
            for i in range(piece_rows):
                left, right, fields = stream_record(expected, actual, digest)
                prefix = ["piece", *map(str, chunk)]
                check_record(f"full piece {chunk} {i}", prefix,
                             FULL_FIELDS["piece"], left, right, fields)
            left, right, fields = stream_record(expected, actual, digest)
            prefix = ["flora", *map(str, chunk)]
            check_record(f"full flora {chunk}", prefix, FULL_FIELDS["flora"],
                         left, right, fields)
            plants = int(fields[-1])
            for i in range(plants):
                left, right, fields = stream_record(expected, actual, digest)
                prefix = ["plant", *map(str, chunk)]
                check_record(f"full plant {chunk} {i}", prefix,
                             FULL_FIELDS["plant"], left, right, fields)
            left, right, fields = stream_record(expected, actual, digest)
            prefix = ["snowheader", *map(str, chunk)]
            check_record(f"full snow header {chunk}", prefix,
                         FULL_FIELDS["snowheader"], left, right, fields)
            for z in range(16):
                for x in range(16):
                    left, right, fields = stream_record(expected, actual, digest)
                    prefix = ["snow", *map(str, chunk), *map(str, (x, z))]
                    check_record(f"full snow {chunk} {x,z}", prefix,
                                 FULL_FIELDS["snow"], left, right, fields)
        left, right, fields = stream_record(expected, actual, digest)
        check_record("full end", ["end", str(len(case["chunks"]))],
                     FULL_FIELDS["end"], left, right, fields)
        if expected.read(1) or actual.read(1):
            raise Difference("unexpected record after full end")
    if not mutate and digest.hexdigest() != case["full_sha256"]:
        raise Difference(f"unexpected full digest {digest.hexdigest()}")


def compare_queries(reference, other, case, corpus, mutate=False):
    digest = sha256()
    with reference.with_suffix(".queries").open("rb") as expected, \
            other.with_suffix(".queries").open("rb") as actual:
        left, right, fields = stream_record(expected, actual, digest)
        width, height = dimensions(case)
        prefix = ["queries-v1", case["shape"], str(case["seed"]),
                  str(width), str(height), str(corpus["generator"]),
                  str(case["projection"]), str(len(case["chunks"]))]
        check_record("queries header", prefix, QUERY_FIELDS["queries-v1"],
                     left, right, fields)
        for chunk in case["chunks"]:
            for z in range(16):
                for x in range(16):
                    left, right, fields = stream_record(expected, actual, digest)
                    prefix = ["surface", *map(str, chunk), *map(str, (x, z))]
                    if mutate and x == 0 and z == 0:
                        edited = right.split()
                        i = QUERY_FIELDS["surface"].index("material")
                        edited[i] = str(int(edited[i]) ^ 1).encode()
                        right = b" ".join(edited) + b"\n"
                    check_record(f"surface {chunk} {x,z}", prefix,
                                 QUERY_FIELDS["surface"], left, right, fields)
            left, right, fields = stream_record(expected, actual, digest)
            check_record(f"bands {chunk}", ["bands", *map(str, chunk)],
                         QUERY_FIELDS["bands"], left, right, fields)
            for lx, lz in ((0, 0), (15, 0), (0, 15), (15, 15), (8, 8)):
                for spacing in (1, 2, 4):
                    left, right, fields = stream_record(expected, actual, digest)
                    prefix = ["lod", *map(str, chunk), *map(str, (lx, lz, spacing))]
                    check_record(f"lod {chunk} {lx,lz,spacing}", prefix,
                                 QUERY_FIELDS["lod"], left, right, fields)
            left, right, fields = stream_record(expected, actual, digest)
            check_record(f"alias header {chunk}", ["aliasheader", *map(str, chunk)],
                         QUERY_FIELDS["aliasheader"], left, right, fields)
            images = int(fields[-1])
            for i in range(images):
                left, right, fields = stream_record(expected, actual, digest)
                prefix = ["alias", *map(str, chunk)]
                check_record(f"alias {chunk} {i}", prefix, QUERY_FIELDS["alias"],
                             left, right, fields)
            for tag in ("collision", "landing"):
                left, right, fields = stream_record(expected, actual, digest)
                check_record(f"{tag} {chunk}", [tag, *map(str, chunk)],
                             QUERY_FIELDS[tag], left, right, fields)
            left, right, fields = stream_record(expected, actual, digest)
            check_record(f"reservoir header {chunk}",
                         ["reservoirheader", *map(str, chunk)],
                         QUERY_FIELDS["reservoirheader"], left, right, fields)
            pools, locals_ = int(fields[-2]), int(fields[-1])
            for i in range(pools):
                left, right, fields = stream_record(expected, actual, digest)
                check_record(f"pool {chunk} {i}", ["pool", *map(str, chunk)],
                             QUERY_FIELDS["pool"], left, right, fields)
            for i in range(locals_):
                left, right, fields = stream_record(expected, actual, digest)
                check_record(f"local water {chunk} {i}",
                             ["localwater", *map(str, chunk)],
                             QUERY_FIELDS["localwater"], left, right, fields)
            left, right, fields = stream_record(expected, actual, digest)
            check_record(f"weather {chunk}", ["weather", *map(str, chunk)],
                         QUERY_FIELDS["weather"], left, right, fields)
        left, right, fields = stream_record(expected, actual, digest)
        check_record("queries end", ["end", str(len(case["chunks"]))],
                     QUERY_FIELDS["end"], left, right, fields)
        if expected.read(1) or actual.read(1):
            raise Difference("unexpected record after queries end")
    if not mutate and digest.hexdigest() != case["queries_sha256"]:
        raise Difference(f"unexpected queries digest {digest.hexdigest()}")


def compare_controlled(reference, other, corpus, mutate=False):
    digest = sha256()
    with reference.with_suffix(".controlled").open("rb") as expected, \
            other.with_suffix(".controlled").open("rb") as actual:
        left, right, fields = stream_record(expected, actual, digest)
        if len(fields) != 2 or fields[0] != "controlled-v1":
            raise Difference("invalid controlled header")
        if fields[1] != str(corpus["controlled_rows"]):
            raise Difference(f"controlled rows expected {corpus['controlled_rows']}, actual {fields[1]}")
        names = ["label", "value", "result"]
        for index in range(int(fields[1])):
            left, right, fields = stream_record(expected, actual, digest)
            if mutate and index == 0:
                edited = right.split()
                edited[-1] = str(int(edited[-1]) ^ 1).encode()
                right = b" ".join(edited) + b"\n"
            label = left.decode().split()[0]
            check_record(f"controlled line {index + 2}", [label],
                         names, left, right, fields)
        if expected.read(1) or actual.read(1):
            raise Difference("unexpected record after controlled end")
    if not mutate and digest.hexdigest() != corpus["controlled_sha256"]:
        raise Difference(f"unexpected controlled digest {digest.hexdigest()}")


def compare_reload(reference, other, case, corpus, mutate=False):
    digest = sha256()
    with reference.with_suffix(".reload").open("rb") as expected, \
            other.with_suffix(".reload").open("rb") as actual:
        left, right, fields = stream_record(expected, actual, digest)
        width, height = dimensions(case)
        header = ["reload-v1", case["shape"], str(case["seed"]),
                  str(width), str(height), str(corpus["generator"]),
                  str(case["projection"]), str(len(case["chunks"]))]
        check_record("reload header", header, RELOAD_FIELDS["reload-v1"],
                     left, right, fields)
        left, right, fields = stream_record(expected, actual, digest)
        check_record("reload edit header", ["editheader"], RELOAD_FIELDS["editheader"],
                     left, right, fields)
        edits = int(fields[-1])
        for i in range(edits):
            left, right, fields = stream_record(expected, actual, digest)
            check_record(f"reload edit {i}", ["edit"], RELOAD_FIELDS["edit"],
                         left, right, fields)
        for chunk in case["chunks"]:
            left, right, fields = stream_record(expected, actual, digest)
            check_record(f"reload chunk {chunk}", ["reloadchunk", *map(str, chunk)],
                         RELOAD_FIELDS["reloadchunk"], left, right, fields)
            piece_rows = int(fields[-1])
            for z in range(16):
                for y in range(16):
                    for x in range(16):
                        left, right, fields = stream_record(expected, actual, digest)
                        prefix = ["rtile", *map(str, (x, y, z))]
                        if mutate and prefix == ["rtile", "0", "0", "0"]:
                            edited = right.split()
                            idx = RELOAD_FIELDS["rtile"].index("block")
                            edited[idx] = str(int(edited[idx]) ^ 1).encode()
                            right = b" ".join(edited) + b"\n"
                        check_record(f"reload tile {chunk} {x,y,z}", prefix,
                                     RELOAD_FIELDS["rtile"], left, right, fields)
            for i in range(piece_rows):
                left, right, fields = stream_record(expected, actual, digest)
                check_record(f"reload piece {chunk} {i}",
                             ["rpiece", *map(str, chunk)],
                             RELOAD_FIELDS["rpiece"], left, right, fields)
            left, right, fields = stream_record(expected, actual, digest)
            check_record(f"reload flora {chunk}", ["rflora", *map(str, chunk)],
                         RELOAD_FIELDS["rflora"], left, right, fields)
            plants = int(fields[-1])
            for i in range(plants):
                left, right, fields = stream_record(expected, actual, digest)
                check_record(f"reload plant {chunk} {i}",
                             ["rplant", *map(str, chunk)],
                             RELOAD_FIELDS["rplant"], left, right, fields)
            left, right, fields = stream_record(expected, actual, digest)
            check_record(f"reload snow header {chunk}",
                         ["rsnowheader", *map(str, chunk)],
                         RELOAD_FIELDS["rsnowheader"], left, right, fields)
            for z in range(16):
                for x in range(16):
                    left, right, fields = stream_record(expected, actual, digest)
                    check_record(f"reload snow {chunk} {x,z}",
                                 ["rsnow", *map(str, chunk), *map(str, (x, z))],
                                 RELOAD_FIELDS["rsnow"], left, right, fields)
        left, right, fields = stream_record(expected, actual, digest)
        check_record("reload end", ["reload_end", str(len(case["chunks"]))],
                     RELOAD_FIELDS["reload_end"], left, right, fields)
        if expected.read(1) or actual.read(1):
            raise Difference("unexpected record after reload end")
    if not mutate and digest.hexdigest() != case["reload_sha256"]:
        raise Difference(f"unexpected reload digest {digest.hexdigest()}")


def compare(reference, candidate, case, corpus):
    digest = sha256()
    counts = Counter()
    pending = dict(case.get("sites", {}))
    empty_sites = {tuple(site) for site in pending.values()}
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
            if stage == "tile" and empty_sites and int(fields[4]):
                empty_sites.discard(tuple(chunk))
            if stage == "final" and fields[3] != "-":
                keys = fields[3].split(",")
                counts.update(keys)
                for key in keys:
                    if key in pending:
                        x, y, z = pending[key]
                        if coords == [x // 8, z // 8] and [x, y, z] in case["chunks"]:
                            del pending[key]
        if expected.read(1) or next(candidate, None) is not None:
            raise Difference("unexpected record after end")
    if pending:
        raise Difference(f"unvisited feature sites {pending}")
    if empty_sites:
        raise Difference(f"empty feature chunks {sorted(empty_sites)}")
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
    try:
        compare_owners(reference, reference, case, corpus, mutate=True)
    except Difference as error:
        field = owner_mutation_field(case)
        if f" {field}:" not in str(error):
            raise
    else:
        raise Difference("missed reconstructed owner corruption")
    for field in ("features", "height", "block", "chunk"):
        with reference.open("rb") as stream:
            try:
                compare(reference, corrupted(stream, field), case, corpus)
            except Difference as error:
                if f" {field}" not in str(error):
                    raise
            else:
                raise Difference(f"missed negative control {field}")
    try:
        compare_full(reference, reference, case, corpus, mutate=True)
    except Difference as error:
        if " block:" not in str(error):
            raise
    else:
        raise Difference("missed full tile corruption")
    try:
        compare_queries(reference, reference, case, corpus, mutate=True)
    except Difference as error:
        if " material:" not in str(error):
            raise
    else:
        raise Difference("missed query material corruption")
    try:
        compare_reload(reference, reference, case, corpus, mutate=True)
    except Difference as error:
        if " block:" not in str(error):
            raise
    else:
        raise Difference("missed reload tile corruption")
    try:
        compare_controlled(reference, reference, corpus, mutate=True)
    except Difference as error:
        if " result:" not in str(error):
            raise
    else:
        raise Difference("missed controlled threshold corruption")


def export(binary, directory, case):
    directory.mkdir(exist_ok=True, parents=True)
    output = directory / "records"
    coords = [str(v) for chunk in case["chunks"] for v in chunk]
    width, height = dimensions(case)
    size_arg = f"{width}x{height}"
    start = perf_counter()
    # A previous success must never supply a missing file on replay.
    with TemporaryDirectory(dir=directory) as scratch:
        subprocess.run([binary.resolve(), output.name, case["shape"], str(case["seed"]),
                        size_arg, *coords], cwd=scratch, check=True, timeout=180)
        for suffix in ("", ".stages", ".owners", ".veto", ".full", ".queries", ".reload", ".controlled"):
            (Path(scratch) / output.name).with_suffix(suffix).replace(output.with_suffix(suffix))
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
    compare_owners(reference, repeat, case, corpus)
    compare_full(reference, repeat, case, corpus)
    compare_queries(reference, repeat, case, corpus)
    compare_reload(reference, repeat, case, corpus)
    compare_controlled(reference, repeat, corpus)
    with repeat.open("rb") as stream:
        digest = compare(reference, stream, case, corpus)
    if digest != case["sha256"]:
        raise Difference(f"expected sha256 {case['sha256']}, actual {digest}")
    print(f"{name} verified sha256 {digest}")
    if args.controls:
        controls(reference, case, corpus)
        print("all ten negative controls detected")
    if args.quick:
        return
    candidate = export(args.candidate, directory / "candidate", case)
    compare_stages(reference, candidate, case, corpus)
    compare_owners(reference, candidate, case, corpus)
    compare_full(reference, candidate, case, corpus)
    compare_queries(reference, candidate, case, corpus)
    compare_reload(reference, candidate, case, corpus)
    compare_controlled(reference, candidate, corpus)
    with candidate.open("rb") as stream:
        compare(reference, stream, case, corpus)
    stages = len(case["stages"])
    width, height = dimensions(case)
    print(f"{name} matched {stages} placement stages, "
          f"{width*height} regions, {len(chunks)} chunks, "
          f"{256*len(chunks)} columns, {4096*len(chunks)} tiles")


def check_coverage(corpus):
    shared = set("""
        lake delta oasis ice_sheet glacier permafrost sea_ice ravine cliff plateau
        volcano crater swamp marsh dense_forest clearing desert_dunes salt_flats
        badlands beach coral_reef ice_grave
    """.split())
    for shape in ("sphere", "torus"):
        required = shared if shape == "sphere" else shared | {"burned_area", "dead_zone"}
        seen = {key for c in corpus["cases"].values() if c["shape"] == shape
                for key, n in c["features"].items() if n > 0}
        if seen != required:
            raise Difference(f"{shape} missing {required - seen}, unexpected {seen - required}")


def main():
    corpus = json.loads(FIXTURE.read_text())
    check_coverage(corpus)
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
            width, height = dimensions(case)
            sys.exit(f"{name} {case['shape']} seed={case['seed']} size={width}x{height} "
                     f"generator={corpus['generator']} projection={case['projection']} "
                     f"settings={case.get('settings', corpus['settings'])}\n{error}\nReplay: {shlex.join(cmd)}")


if __name__ == "__main__":
    main()
