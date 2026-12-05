#!/usr/bin/env python3
"""Download the project's pinned source dependencies (Python 3.12+)."""

import argparse
import http.client
from pathlib import Path, PurePosixPath
import shutil
import sys
import tarfile
import tempfile
import urllib.error
import urllib.request


def github_archive(repository, revision):
    return f"https://github.com/{repository}/archive/{revision}.tar.gz"


# Destination, source archive, and files required by our CMake setup.
# The bgfx release asset includes bx, bimg, and bgfx; GitHub's automatic
# source archive does not include those submodules.
DEPENDENCIES = (
    (
        "bgfx.cmake-1.143-9241-532",
        "https://github.com/bkaradzic/bgfx.cmake/releases/download/"
        "v1.143.9241-532/bgfx.cmake.v1.143.9241-532.tar.gz",
        ("CMakeLists.txt", "bgfx/include/bgfx/bgfx.h",
         "bx/include/bx/bx.h", "bimg/include/bimg/bimg.h"),
    ),
    ("entt-3.16.0", github_archive("skypjack/entt", "v3.16.0"),
     ("CMakeLists.txt", "src/entt/entt.hpp")),
    ("fmt-12.1.0", github_archive("fmtlib/fmt", "12.1.0"),
     ("CMakeLists.txt", "include/fmt/format.h")),
    ("json-3.12.0", github_archive("nlohmann/json", "v3.12.0"),
     ("CMakeLists.txt", "include/nlohmann/json.hpp")),
    ("JoltPhysics-5.7.0", github_archive("jrouwe/JoltPhysics", "v5.7.0"),
     ("Build/CMakeLists.txt", "Jolt/Jolt.cmake")),
    ("LuaBridge3-3.0-rc16", github_archive(
        "kunitoki/LuaBridge3", "3.0-rc16"),
     ("CMakeLists.txt", "Source/CMakeLists.txt",
      "Source/LuaBridge/LuaBridge.h", "LICENSE.txt")),
    ("LuaJIT-2.1-b82d612", github_archive(
        "LuaJIT/LuaJIT", "b82d612fe6d4d9901e63cb9fb9d7ddd201b03180"),
     ("src/Makefile", "src/msvcbuild.bat", "src/lj_arch.h", "src/lua.h",
      "src/lua.hpp")),
    ("meshoptimizer-0.25", github_archive("zeux/meshoptimizer", "v0.25"),
     ("CMakeLists.txt", "src/meshoptimizer.h")),
    ("miniaudio-0.11.25", github_archive("mackron/miniaudio", "0.11.25"),
     ("CMakeLists.txt", "miniaudio.h")),
    ("ozz-animation-0.17.0", github_archive(
        "guillaumeblanc/ozz-animation",
        "744eb9d99f606eda849acb0b1204f7a3dc20bca1"),
     ("CMakeLists.txt",
      "include/ozz/animation/runtime/skeleton.h",
      "include/ozz/animation/offline/skeleton_builder.h")),
    ("SDL3-3.4.8", github_archive("libsdl-org/SDL", "release-3.4.8"),
     ("CMakeLists.txt", "include/SDL3/SDL.h")),
    ("thread-pool-5.1.0", github_archive("bshoshany/thread-pool", "v5.1.0"),
     ("include/BS_thread_pool.hpp",)),
    ("tinygltf-2.9.0", github_archive("syoyo/tinygltf", "v2.9.0"),
     ("CMakeLists.txt", "tiny_gltf.h", "json.hpp")),
    ("tinyobjloader-2.0.0rc13", github_archive(
        "tinyobjloader/tinyobjloader", "v2.0.0rc13"),
     ("CMakeLists.txt", "tiny_obj_loader.h", "tiny_obj_loader.cc")),
    ("tracy-f2a4f25-0.15.0", github_archive(
        "wolfpld/tracy", "f2a4f2529e7e71844c9e434b877770a21ecf7587"),
     ("CMakeLists.txt", "public/tracy/Tracy.hpp")),
    ("zstd-1.5.7", github_archive("facebook/zstd", "v1.5.7"),
     ("build/cmake/CMakeLists.txt", "lib/zstd.h")),
)

# Only needed by DEV_BUILD. Kept separate so ordinary builds do not download
# the developer panel's sources.
DEV_DEPENDENCIES = (
    ("imgui-1.93.1", github_archive("ocornut/imgui", "v1.93.1"),
     ("imgui.cpp", "imgui.h", "imgui_draw.cpp", "imgui_tables.cpp",
      "imgui_widgets.cpp", "backends/imgui_impl_sdl3.cpp",
      "backends/imgui_impl_sdl3.h")),
)


def validate(directory, required):
    missing = [name for name in required if not (directory / name).is_file()]
    if missing:
        raise ValueError(f"{directory}: missing {', '.join(missing)}")


def install_dependency(external, name, url, required):
    destination = external / name
    if destination.exists() or destination.is_symlink():
        if not destination.is_dir() or destination.is_symlink():
            raise ValueError(f"{destination}: expected a regular directory")
        validate(destination, required)
        print(f"Skipping {name}: already exists (version not verified).",
              flush=True)
        return

    print(f"Downloading {name}...", flush=True)
    with tempfile.TemporaryDirectory(prefix=".download-", dir=external) as tmp:
        temporary = Path(tmp)
        archive = temporary / "source.tar.gz"
        request = urllib.request.Request(
            url, headers={"User-Agent": "Anymalsima-dependency-setup"})
        with urllib.request.urlopen(request, timeout=60) as response:
            with archive.open("wb") as output:
                shutil.copyfileobj(response, output)
            expected = response.headers.get("Content-Length")
            if expected and archive.stat().st_size != int(expected):
                raise ValueError("Incomplete download")

        extracted = temporary / "source"
        extracted.mkdir()
        with tarfile.open(archive, "r:gz") as source:
            for member in source.getmembers():
                path = PurePosixPath(member.name)
                if path.is_absolute() or ".." in path.parts:
                    raise ValueError(f"Unsafe archive path: {member.name}")
            # data_filter rejects escaping paths/links and special files.
            source.extractall(extracted, filter="data")
        entries = list(extracted.iterdir())
        root = (entries[0] if len(entries) == 1 and entries[0].is_dir()
                else extracted)
        validate(root, required)
        if destination.exists() or destination.is_symlink():
            raise ValueError(f"{destination}: appeared during download")
        root.rename(destination)
    print(f"Installed {name}.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--dev", action="store_true",
        help="also install Dear ImGui v1.93.1 for DEV_BUILD")
    args = parser.parse_args()
    if sys.version_info < (3, 12):
        parser.error("Python 3.12 or newer is required")

    dependencies = DEPENDENCIES + (DEV_DEPENDENCIES if args.dev else ())
    external = Path(__file__).resolve().parent / "external"
    name = "external directory"
    try:
        external.mkdir(exist_ok=True)
        for name, url, required in dependencies:
            install_dependency(external, name, url, required)
    except (OSError, EOFError, ValueError, tarfile.TarError,
            http.client.HTTPException, urllib.error.URLError) as error:
        print(f"Error setting up {name}: {error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nDownload interrupted; rerun to continue.", file=sys.stderr)
        return 1
    print("Dependencies are ready. Using the repository's bundled stb package.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
