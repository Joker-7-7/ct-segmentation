"""Run the extracted app and its native worker with no SDK paths in the environment."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from MakeDicomSeries import write_series


def check_executable(program, arguments, expected_code, marker):
    env = {"HOME": os.environ["HOME"], "PATH": "/usr/bin:/bin", "TMPDIR": tempfile.gettempdir()}
    result = subprocess.run([program, *arguments], env=env, capture_output=True,
                            timeout=60, encoding="utf-8", errors="replace")
    output = result.stdout + result.stderr
    print(output, flush=True)
    if result.returncode != expected_code or marker not in output:
        raise RuntimeError(f"{program.name} failed the bundle test (exit {result.returncode})")


def check_python_worker(resources, temp):
    # A missing model must be reported before any ML imports or package installation.
    source = resources / "toothseg-source"
    script = source / "scripts" / "toothseg_bootstrap.py"
    cache = temp.resolve() / "Application Support" / "Segmentation" / "ToothSeg"
    python = cache / "python" / "bin" / "python"
    python.parent.mkdir(parents=True)
    python.symlink_to(sys.executable)
    request = {"directory": str(temp), "mode": "teeth", "device": "cpu"}
    result = subprocess.run(
        [python, "-B", script, "--source", source, "--cache", cache, "--serve"],
        input=json.dumps(request) + "\n", capture_output=True, text=True, timeout=15,
    )
    if result.returncode == 0 or "Missing ToothSeg checkpoint" not in result.stderr or \
            str(cache.parent / "toothseg-model") not in result.stderr:
        raise RuntimeError(f"Unexpected ToothSeg response: {result.stdout} {result.stderr}")


if __name__ == "__main__":
    binaries = Path(sys.argv[1]).resolve() / "Contents" / "MacOS"
    check_executable(binaries / "DentalInference", [], 2, "Usage: DentalInference")
    with tempfile.TemporaryDirectory() as temp:
        check_python_worker(binaries.parent / "Resources", Path(temp))
        series = Path(temp) / "Серия КТ"
        write_series(series)
        check_executable(binaries / "Segmentation", ["--smoke-test", series],
                         0, "Synthetic DICOM series rendered")
