#!/usr/bin/env python3
"""Fails if any first-party include points against the dependency direction, or if code that must
build everywhere reaches for a platform's own headers.

Engine modules may include only modules at or below their own layer, so the dependency graph stays
acyclic. The kit (ADR 0023) sits on the capability layer, `annotate`, below the core: the layer
order keeps it from reaching into the core, and the modules above it may include only its two
entry points, so they hold it as the owner of the hook points and nothing more. Import shares only `base` and `format` with the Engine. The portable layers also compile
to WebAssembly, so outside the few files that choose between platforms themselves, they may not
include Apple's headers directly. Nor may they use std::format: in WebAssembly it brings in the
whole C++ locale, 84 KB of the page's engine, for an option nothing uses; base/fmt.h writes the
same text.

The kit uses nothing an extension can't (ADR 0023, decision 6): each method of
`annotate::Capabilities` names, after "api/2:", the methods, events or hook points through which an
extension does the same, and each name must be one the hub offers (Web/viewer/api/sessions.js).
The core reaches the kit only as the owner of its hook points, through `hooks_`.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

# Each module may depend on itself and on modules listed earlier.
ENGINE_LAYERS = [
    "base", "math", "format", "shaders", "scene", "model", "nav", "pick", "render", "gallery",
    "annotate", "kit", "core",
    "ipc",
    "library", "gpu", "webgpu", "browser",
]
IMPORT_ALLOWED = {"base", "format", "step", "stl", "mesh", "cache", "helper", "occt"}
# What the modules above the kit may include of it: the kit itself, and the kit in pictures.
KIT_ENTRY_POINTS = {"kit/kit.h", "kit/picture.h"}
KIT_INCLUDE = re.compile(r'^\s*#\s*(?:include|import)\s+"(kit/[^"]+)"', re.MULTILINE)
INCLUDE = re.compile(r'^\s*#\s*(?:include|import)\s+"([a-z_0-9]+)/', re.MULTILINE)
SOURCE_SUFFIXES = {".h", ".hpp", ".cpp", ".mm", ".metal", ".inl"}

# Code that also builds as WebAssembly, and the files in it allowed to pick per platform.
PORTABLE = ["Engine/base", "Engine/math", "Engine/scene", "Engine/model", "Engine/nav",
            "Engine/render", "Engine/gallery", "Engine/annotate", "Engine/kit", "Engine/core",
            "Engine/webgpu",
            "Import/step", "Import/stl", "Import/mesh", "Import/cache", "Import/format"]
PLATFORM_CHOOSERS = {"Engine/base/simd.h", "Engine/base/parallel.h", "Engine/base/parallel.cpp",
                     "Engine/base/trace.cpp",
                     "Engine/base/time.cpp", "Engine/base/xxhash.h", "Import/step/part21.cpp",
                     "Import/step/step_import.cpp"}
FMT = {"Engine/base/fmt.h", "Engine/base/fmt.cpp"}  # which say why
STD_FORMAT = re.compile(r'<format>|\bstd::(?:v?format(?:_to(?:_n)?)?|formatted_size)\b')
APPLE_INCLUDE = re.compile(
    r'^\s*#\s*(?:include|import)\s+<(simd/|dispatch/|mach/|xlocale|arm_neon|libproc|sys/sysctl|'
    r'os/|CoreFoundation/|Foundation/|Metal/)', re.MULTILINE)


def check_file(path: Path, module: str, allowed: set[str]) -> list[str]:
    text = path.read_text(encoding="utf-8")
    errors = [
        f"{path}: module '{module}' must not include '{target}/'"
        for target in INCLUDE.findall(text)
        if target not in allowed
    ]
    if module != "kit":
        errors.extend(
            f"{path}: module '{module}' may include only the kit's entry points "
            f"({', '.join(sorted(KIT_ENTRY_POINTS))}), not '{header}'"
            for header in KIT_INCLUDE.findall(text)
            if header not in KIT_ENTRY_POINTS
        )
    return errors


CAPABILITIES = "Engine/annotate/hooks.h"
HUB = "Web/viewer/api/sessions.js"
HUB_LISTS = re.compile(
    r'const (kMethods2?|kEvents2?|kOwnEvents2?|kSceneQueries|kHookPoints)\s*=\s*\[(.*?)\]', re.DOTALL)
QUOTED = re.compile(r'"([a-z][a-zA-Z0-9.]*)"')
VIRTUAL = re.compile(r'^\s*virtual\s[^;{]*?\b(\w+)\s*\(', re.MULTILINE)
API_NAMES = re.compile(r'`([a-z][a-zA-Z0-9.]*)`')


def offered(root: Path) -> set[str]:
    """The names the hub offers: version 1's and 2's methods and events, and the hook points' asks."""
    names = {"hello"}
    for name, body in HUB_LISTS.findall((root / HUB).read_text(encoding="utf-8")):
        found = QUOTED.findall(body)
        names.update(f"hook.{point}" for point in found) if name == "kHookPoints" else names.update(found)
    return names


def check_capabilities(root: Path) -> list[str]:
    text = (root / CAPABILITIES).read_text(encoding="utf-8")
    start = text.find("class Capabilities")
    end = text.find("};", start)
    if start < 0 or end < 0:
        return [f"{CAPABILITIES}: no class Capabilities"]
    block = text[start:end]
    names = offered(root)
    errors = []
    for match in VIRTUAL.finditer(block):
        # The comment just above the method, up to the blank line or code before it.
        lines = block[: match.start()].rstrip("\n").split("\n")
        comment = []
        while lines and lines[-1].strip().startswith("///"):
            comment.insert(0, lines.pop().strip()[3:])
        said = " ".join(comment)
        method = match.group(1)
        if "api/2:" not in said:
            errors.append(f"{CAPABILITIES}: Capabilities::{method} names no api/2 method (\"api/2:\")")
            continue
        listed = API_NAMES.findall(said.split("api/2:", 1)[1])
        if not listed:
            errors.append(f"{CAPABILITIES}: Capabilities::{method}'s api/2 names nothing in backticks")
        for name in listed:
            if name not in names:
                errors.append(f"{CAPABILITIES}: Capabilities::{method} names {name}, which the hub "
                              f"doesn't offer ({HUB})")
    return errors


def check_core_reaches_kit(root: Path) -> list[str]:
    errors = []
    for path in (root / "Engine" / "core").rglob("*"):
        if path.suffix in SOURCE_SUFFIXES:
            for number, line in enumerate(path.read_text(encoding="utf-8").split("\n"), 1):
                if re.search(r'\bkit_\s*(\.|->)', line):
                    errors.append(f"{path.relative_to(root)}:{number}: the core reaches the kit only "
                                  "through hooks_, as the owner of its hook points")
    return errors


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    errors: list[str] = []

    for index, module in enumerate(ENGINE_LAYERS):
        # `shared/` is the shaders module's own header directory.
        allowed = set(ENGINE_LAYERS[: index + 1]) | ({"shared"} if module == "shaders" else set())
        for directory in (root / "Engine" / module, root / "Import" / module):
            if not directory.is_dir():
                continue
            for path in directory.rglob("*"):
                if path.suffix in SOURCE_SUFFIXES:
                    errors.extend(check_file(path, module, allowed))

    for directory in (root / "Import").iterdir() if (root / "Import").is_dir() else ():
        if directory.is_dir() and directory.name != "format":
            for path in directory.rglob("*"):
                if path.suffix in SOURCE_SUFFIXES:
                    errors.extend(check_file(path, directory.name, IMPORT_ALLOWED))

    for portable in PORTABLE:
        for path in (root / portable).rglob("*"):
            relative = path.relative_to(root).as_posix()
            if path.suffix not in SOURCE_SUFFIXES or relative in PLATFORM_CHOOSERS:
                continue
            text = path.read_text(encoding="utf-8")
            for header in APPLE_INCLUDE.findall(text):
                errors.append(f"{relative}: portable code must not include <{header}...>; "
                              "go through base/ instead")
            if relative not in FMT and STD_FORMAT.search(text):
                errors.append(f"{relative}: portable code must not use std::format, which brings "
                              "the C++ locale into WebAssembly; use base/fmt.h")

    errors.extend(check_capabilities(root))
    errors.extend(check_core_reaches_kit(root))

    for error in errors:
        print(error, file=sys.stderr)
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
