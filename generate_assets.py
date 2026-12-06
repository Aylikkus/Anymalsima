#!/usr/bin/env python3
import os
import json
import subprocess

# You need to build the project once
# in order to have shaderc executable
SHADERC_PATH = "build/external/bgfx.cmake-1.143-9241-532/cmake/bgfx/shaderc"

ASSETS_DIR = "assets"
SHADERS_DIR = "shaders"
MATERIALS_DIR = "materials"
TEXTURES_DIR = "textures"
DEFINITIONS_FILE = os.path.join(ASSETS_DIR, "definitions.json")

IMAGE_EXT = {".png", ".jpg", ".jpeg", ".webp", ".tga"}
AUDIO_EXT = {".flac", ".ogg", ".wav", ".mp3"}
JSON_EXT = {".json"}
VERT_SHADER_EXT = ".vert"
FRAG_SHADER_EXT = ".frag"
# Compute sources use .comp (VS Code treats .cs as C#); the binary suffix
# stays .cs.bin for bgfx.
COMPUTE_SHADER_EXT = ".comp"
BIN_VERT_SHADER_EXT = ".vs.bin"
BIN_FRAG_SHADER_EXT = ".fs.bin"
BIN_COMPUTE_SHADER_EXT = ".cs.bin"

def run_shaderc(args, file):
    process = subprocess.run(args, capture_output=True)
    if process.stdout:
        print(process.stdout.decode())
    if process.returncode != 0:
        raise RuntimeError(
            "shaderc failed for " + file + ":\n" + process.stderr.decode())
    # The compiler can warn on stderr even when it succeeds.
    if process.stderr:
        print(process.stderr.decode())

def compile_shaders():
    for root, _, files in os.walk(SHADERS_DIR):
        for f in files:
            file = os.path.join(root, f)
            rel = os.path.relpath(file, SHADERS_DIR) 
            basename = os.path.splitext(os.path.basename(rel))[0]
            ext = os.path.splitext(file)[1].lower()
            include = os.path.join("external", "bgfx.cmake-1.143-9241-532",
                                   "bgfx", "src")
            stage = {
                VERT_SHADER_EXT: ("v", BIN_VERT_SHADER_EXT),
                FRAG_SHADER_EXT: ("f", BIN_FRAG_SHADER_EXT),
                COMPUTE_SHADER_EXT: ("c", BIN_COMPUTE_SHADER_EXT),
            }.get(ext)
            if not stage:
                continue
            type_flag, binary_ext = stage
            args = [
                SHADERC_PATH,
                "-f", file,
                "-o", os.path.join(ASSETS_DIR, "shaders",
                                   basename + binary_ext),
                "--type", type_flag,
                "-p", "spirv",
                "-i", include,
            ]
            # Compute stages have no vertex/fragment interface.
            if ext != COMPUTE_SHADER_EXT:
                args += ["--varyingdef",
                         os.path.join(root, "varying.def.sc")]
            run_shaderc(args, file)


def load_definitions():
    if os.path.exists(DEFINITIONS_FILE):
        with open(DEFINITIONS_FILE, "r", encoding="utf-8") as f:
            return json.load(f)
    return {}


def save_definitions(data):
    with open(DEFINITIONS_FILE, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2, ensure_ascii=False)


def normalize(path):
    return path.replace("\\", "/")


def scan_assets():
    textures = {}
    music = {}
    sounds = {}
    shaders = {}
    compute = {}
    materials = {}

    for root, dirs, files in os.walk(ASSETS_DIR):
        dirs[:] = [d for d in dirs if d not in ("i18n", "fonts")]

        for file in files:
            ext = os.path.splitext(file)[1].lower()
            full_path = normalize(os.path.join(root, file))
            rel_path = normalize(os.path.relpath(full_path, ASSETS_DIR))

            if rel_path.startswith("i18n/") or rel_path.startswith("fonts/"):
                continue

            key = os.path.splitext(rel_path)[0].replace("/", ".")

            sh_ext = rel_path[rel_path.find("."):]

            if rel_path.startswith(TEXTURES_DIR+"/") and ext in IMAGE_EXT:
                textures[key.replace("textures.", "")] = f"assets/{rel_path}"

            elif rel_path.startswith(MATERIALS_DIR+"/") and ext in IMAGE_EXT:
                materials[key.replace("materials.", "")] = f"assets/{rel_path}"

            elif ext in AUDIO_EXT:
                if "/music/" in rel_path:
                    music[key.replace("audio.music.", "")] = f"assets/{rel_path}"
                elif "/sounds/" in rel_path:
                    sounds[key.replace("audio.sounds.", "")] = f"assets/{rel_path}"

            elif sh_ext == BIN_VERT_SHADER_EXT or sh_ext == BIN_FRAG_SHADER_EXT:
                sh_key = rel_path.replace(sh_ext, "").replace("/", ".")
                shaders[sh_key.replace("shaders.", "")] = f"assets/{rel_path.replace(sh_ext, "")}"
            elif sh_ext == BIN_COMPUTE_SHADER_EXT:
                sh_key = rel_path.replace(sh_ext, "").replace("/", ".")
                compute[sh_key.replace("shaders.", "")] = f"assets/{rel_path.replace(sh_ext, "")}"

    return textures, music, sounds, shaders, compute, materials


def scan_item_definitions():
    """Return the sorted *.item.json list for the item content loader.

    Item content lives beneath assets/data/items/ and is documented in
    docs/modding/items.md. Static JSON is parsed natively; a linked behavior
    script is listed separately so it is never also run as a complete item.
    """
    items_root = os.path.join(ASSETS_DIR, "data", "items")
    result = []

    if not os.path.exists(items_root):
        return result

    for root, dirs, files in os.walk(items_root):
        dirs.sort()
        for file in sorted(files):
            if not file.endswith(".item.json"):
                continue
            full_path = normalize(os.path.join(root, file))
            rel_path = normalize(os.path.relpath(full_path, ASSETS_DIR))
            result.append(f"assets/{rel_path}")

    return sorted(result)


def linked_item_scripts(definitions):
    """Behavior scripts referenced by *.item.json, in manifest form."""
    result = set()
    for definition in definitions:
        with open(definition, "r", encoding="utf-8") as handle:
            data = json.load(handle)
        objects = data if isinstance(data, list) else [data]
        for item in objects:
            if not isinstance(item, dict):
                continue
            script = item.get("script")
            if not isinstance(script, str):
                continue
            script = normalize(script)
            if not script.startswith("assets/data/items/"):
                script = "assets/data/items/" + script
            result.add(script)
    return result


def scan_item_scripts(excluded):
    """Return standalone *.lua item scripts in deterministic order.

    Linked behavior scripts are excluded: their JSON definition owns the
    declarative fields, and the loader runs the script only for behavior. See
    docs/modding/items.md.
    """
    items_root = os.path.join(ASSETS_DIR, "data", "items")
    result = []

    if not os.path.exists(items_root):
        return result

    for root, dirs, files in os.walk(items_root):
        dirs.sort()
        for file in sorted(files):
            if not file.endswith(".lua"):
                continue
            full_path = normalize(os.path.join(root, file))
            rel_path = normalize(os.path.relpath(full_path, ASSETS_DIR))
            manifest_path = f"assets/{rel_path}"
            # A behavior-only script runs from its JSON definition, never as
            # a complete standalone definition.
            if manifest_path in excluded:
                continue
            result.append(manifest_path)

    # The manifest is the loader's deterministic order. Keep it sorted even
    # when the filesystem enumerates entries differently.
    return sorted(result)


def scan_data_assets(previous):
    data_root = os.path.join(ASSETS_DIR, "data")
    result = []
    block_files = next((entry["files"] for entry in previous
                        if entry["type"] == "blocks"), [])

    if not os.path.exists(data_root):
        return result

    for data_type in os.listdir(data_root):
        type_path = os.path.join(data_root, data_type)

        if not os.path.isdir(type_path):
            continue

        files = []

        for root, _, filenames in os.walk(type_path):
            for file in filenames:
                # Item JSON is owned by the item loader, not legacy data.
                if file.endswith(".item.json"):
                    continue
                ext = os.path.splitext(file)[1].lower()
                if ext not in JSON_EXT:
                    continue

                full_path = normalize(os.path.join(root, file))
                rel_path = normalize(os.path.relpath(full_path, ASSETS_DIR))

                files.append(f"assets/{rel_path}")

        if files:
            files = sorted(files)
            if data_type == "blocks":
                # Block IDs are positions in the concatenated definitions.
                # Keep existing files in load order and append new files.
                files = ([file for file in block_files if file in files] +
                         [file for file in files if file not in block_files])
            result.append({"type": data_type, "files": files})

    return result


def main():
    compile_shaders()
    old_def = load_definitions()

    textures, music, sounds, shaders, compute, materials = scan_assets()
    data = scan_data_assets(old_def.get("data", []))
    item_definitions = scan_item_definitions()
    item_scripts = scan_item_scripts(linked_item_scripts(item_definitions))

    new_def = {}

    # Preserve fonts exactly as-is
    if "fonts" in old_def:
        new_def["fonts"] = old_def["fonts"]

    new_def["textures"] = dict(sorted(textures.items()))
    new_def["materials"] = dict(sorted(materials.items()))
    new_def["music"] = dict(sorted(music.items()))
    new_def["sounds"] = dict(sorted(sounds.items()))
    new_def["shaders"] = dict(sorted(shaders.items()))
    new_def["compute_shaders"] = dict(sorted(compute.items()))
    new_def["data"] = data
    # Item definitions are loaded by the item content loader: static JSON is
    # parsed natively, standalone Lua runs in complete-definition mode, and a
    # JSON definition's linked script runs in behavior mode. Keep both lists
    # separate from legacy `data`.
    new_def["item_definitions"] = item_definitions
    new_def["item_scripts"] = item_scripts

    save_definitions(new_def)


if __name__ == "__main__":
    main()