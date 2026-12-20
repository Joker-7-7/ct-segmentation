"""Finish deploying Homebrew dylibs after macdeployqt has collected the Qt modules."""

from collections import deque
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys


def load_commands(binary):
    # Read LC_ID_DYLIB separately from dependencies (both appear in otool -L).
    output = subprocess.check_output(["otool", "-l", binary], text=True)
    return re.findall(r"cmd (LC_\w+)\s+cmdsize \d+\s+(?:name|path) (.+?) \(offset \d+\)", output)


def sign(path):
    subprocess.run(["codesign", "--force", "--sign", "-", "--timestamp=none", path], check=True)


def relocate(app, ort):
    contents = app / "Contents"
    frameworks = contents / "Frameworks"
    executables = contents / "MacOS"
    bundle_rpath = "@executable_path/../Frameworks"
    binaries = deque(executables.iterdir())
    binaries.extend(contents.rglob("*.dylib"))
    for framework in frameworks.glob("*.framework"):
        binaries.append(framework / framework.stem)

    seen = set()
    while binaries:
        binary = binaries.popleft().resolve(strict=True)
        if binary in seen:
            continue
        binary.relative_to(contents)  # Never rewrite a symlink target outside the bundle.
        seen.add(binary)
        commands = load_commands(binary)
        edits = []
        for command, path in commands:
            if command == "LC_RPATH":
                if path.startswith(("/opt/", "/usr/local/", "/Users/", "/private/")):
                    edits.extend(["-delete_rpath", path])
                continue
            if command == "LC_ID_DYLIB":
                if path.startswith("/"):
                    name = binary.relative_to(frameworks) if frameworks in binary.parents else binary.name
                    edits.extend(["-id", "@rpath/" + str(name)])
                continue
            if not command.endswith("DYLIB") or path.startswith(("/usr/lib/", "/System/")):
                continue
            # Qt frameworks retain their Versions/A layout. Third-party dylibs
            # live directly under Frameworks, including indirect VTK dependencies.
            match = re.search(r"([^/]+[.]framework/.+)$", path)
            relative = match[1] if match else Path(path).name
            target = frameworks / relative
            if not target.is_file():
                sources = [Path(path), ort / relative, Path("/opt/homebrew/lib") / relative]
                source = next((p for p in sources if p.is_absolute() and p.is_file()), None)
                if match or not source:
                    raise RuntimeError(f"Unresolved dependency of {binary}: {path}")
                shutil.copy2(source, target)
                binaries.append(target)
            new_path = "@rpath/" + relative
            if path != new_path:
                edits.extend(["-change", path, new_path])

        if binary.parent == executables and ("LC_RPATH", bundle_rpath) not in commands:
            edits.extend(["-add_rpath", bundle_rpath])
        if edits:
            binary.chmod(binary.stat().st_mode | stat.S_IWUSR)
            subprocess.run(["install_name_tool", *edits, binary], check=True)

    # Editing load commands invalidates the original signatures. Sign the nested
    # code before signing the outer app and sealing its resource files.
    for binary in sorted(seen):
        if binary.name != "Segmentation" and ".framework/" not in str(binary):
            sign(binary)
    for framework in frameworks.glob("*.framework"):
        sign(framework)
    sign(app)


if __name__ == "__main__":
    relocate(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve())
