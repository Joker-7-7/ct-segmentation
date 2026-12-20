"""Exercise the unpacked Windows viewer and workers without a build SDK or model weights."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile

from MakeDicomSeries import write_series


def check(program, arguments, expected_code, marker):
    env = os.environ.copy()
    env["PATH"] = os.path.join(env["SYSTEMROOT"], "System32")
    env["QT_FORCE_STDERR_LOGGING"] = "1"
    env["QT_OPENGL"] = "desktop"
    result = subprocess.run([program, *arguments], env=env, capture_output=True,
                            timeout=60, encoding="utf-8", errors="replace")
    output = result.stdout + result.stderr
    if result.returncode != expected_code or marker not in output:
        print(output, flush=True)
        raise RuntimeError(f"{program.name} failed the bundle test (exit {result.returncode})")
    print(f"{program.name}: {marker}", flush=True)


if __name__ == "__main__":
    app = Path(sys.argv[1]).resolve()
    check(app / "DentalInference.exe", [], 2, "Usage: DentalInference")
    with tempfile.TemporaryDirectory() as temp:
        # Single prediction checks for missing weights before creating a Python environment.
        source = app / "toothseg-source"
        check(Path(sys.executable), [
            "-B", source / "scripts" / "toothseg_bootstrap.py",
            "--source", source, "--cache", temp, "input.nii.gz", "output.nii.gz",
        ], 1, "Missing ToothSeg checkpoint")
        series = Path(temp) / "Серия КТ"
        write_series(series)
        check(app / "Segmentation.exe", ["--smoke-test", series],
              0, "Synthetic DICOM series rendered")
