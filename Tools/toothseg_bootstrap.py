"""Run ToothSeg or EndoPlanner using the shared local PyTorch environment."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import venv


def progress(message):
    print(f"TOOTHSEG_PROGRESS {message}", flush=True)


CHECKPOINTS = (
    ("Dataset121_ToothFairy2_Teeth",
     "nnUNetTrainer_onlyMirror01_DASegOrd0__nnUNetPlans__3d_fullres_resample_torch_256_bs8_ctnorm"),
    ("Dataset123_ToothFairy2fixed_teeth_spacing02_brd3px",
     "nnUNetTrainer__nnUNetPlans__3d_fullres_resample_torch_192_bs8_ctnorm"),
)
PULP_CHECKPOINT = "STU-NET-S-HM-CLS-V2_2026.pth"


def model_roots(source):
    yield source.parent
    if sys.platform == "darwin" and "SEGMENTATION_MODEL_DIR" in os.environ:
        yield Path(os.environ["SEGMENTATION_MODEL_DIR"])
    else:
        for parent in list(source.parents)[:4]:
            yield parent / "LocalAssets"


def find_pulp_checkpoint(source):
    for root in model_roots(source):
        checkpoint = root / "endoplanner" / PULP_CHECKPOINT
        if checkpoint.is_file():
            return checkpoint
    raise RuntimeError(f"Missing EndoPlanner checkpoint: {checkpoint}. See README for setup.")


def missing_checkpoints(results):
    return [
        results / dataset / configuration / "fold_5" / "checkpoint_final.pth"
        for dataset, configuration in CHECKPOINTS
        if not (results / dataset / configuration / "fold_5" / "checkpoint_final.pth").is_file()
    ]


def find_checkpoints(source):
    if not (source / "toothseg/datasets/toothfairy2/fdi_pair_distrs.json").is_file():
        raise RuntimeError(f"Missing ToothSeg source or tooth distributions in {source}")
    for root in model_roots(source):
        results = root / "toothseg-model" / "nnUNet_results"
        missing = missing_checkpoints(results)
        if not missing:
            return results
    raise RuntimeError(f"Missing ToothSeg checkpoint: {missing[0]}. See README for setup.")


def prepare_python(cache, source):
    if sys.version_info < (3, 9):
        raise RuntimeError("ToothSeg requires Python 3.9 or newer")
    environment = cache / "python"
    python = environment / "Scripts" / "python.exe" if os.name == "nt" else environment / "bin" / "python"
    if sys.platform == "darwin":
        # Never clear a user-managed environment or run pip against a signed app bundle.
        if not python.is_file():
            raise RuntimeError(f"Missing optional ToothSeg Python environment: {python}")
        return python
    marker = environment / "toothseg-ready-v1"
    if marker.is_file() and python.is_file():
        return python
    progress("Installing ToothSeg Python dependencies (first run)...")
    venv.create(environment, with_pip=True, clear=True)
    subprocess.run(
        [str(python), "-m", "pip", "install", "-e", str(source),
         "SimpleITK", "nibabel", "scipy", "pandas"],
        stdin=subprocess.DEVNULL,  # The worker's first request may already be in the pipe.
        check=True,
    )
    subprocess.run(
        [str(python), "-c", "import torch, nnunetv2, SimpleITK, nibabel, scipy, pandas, acvl_utils"],
        stdin=subprocess.DEVNULL,
        check=True,
    )
    marker.write_text("1\n", encoding="ascii")
    return python


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, nargs="?")
    parser.add_argument("output", type=Path, nargs="?")
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--device", choices=("cpu", "cuda"), default="cuda")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--pulp", action="store_true")
    mode.add_argument("--with-pulp", action="store_true")
    mode.add_argument("--serve", action="store_true")
    args = parser.parse_args()
    if not args.serve and (args.input is None or args.output is None):
        parser.error("input and output are required for a single prediction")
    try:
        source = args.source.resolve()
        name = "EndoPlanner" if args.pulp else "ToothSeg"
        script = "pulp_inference.py" if args.pulp else "toothseg_inference.py"
        infer = source / "scripts" / ("toothseg_worker.py" if args.serve else script)
        if not infer.is_file():
            raise RuntimeError(f"{name} inference script is missing: {infer}")
        arguments = [] if args.serve else [str(args.input), str(args.output), "--device", args.device]
        if args.pulp:
            arguments.extend(["--checkpoint", str(find_pulp_checkpoint(source))])
        elif not args.serve:
            models = find_checkpoints(source)
            arguments.extend(["--nnunet-results", str(models)])
            if args.with_pulp:
                arguments.extend(["--pulp-checkpoint", str(find_pulp_checkpoint(source))])
        cache = args.cache.resolve()
        if sys.platform == "darwin":
            os.environ["SEGMENTATION_MODEL_DIR"] = str(cache.parent)
        cache.mkdir(parents=True, exist_ok=True)
        python = prepare_python(cache, source)
        progress("Starting segmentation worker..." if args.serve else f"Loading {name} and PyTorch...")
        env = os.environ.copy()
        env["PATH"] = str(python.parent) + os.pathsep + env.get("PATH", "")
        env["PYTHONPATH"] = str(source)
        if not args.pulp and not args.serve:
            env["nnUNet_results"] = str(models)
        env["nnUNet_compile"] = "F"
        if os.name == "posix":
            # Keep QProcess attached to the inference process when the user cancels.
            os.execve(python, [str(python), "-B", "-u", str(infer), *arguments], env)
        subprocess.run(
            [str(python), "-u", str(infer), *arguments],
            env=env, stdin=sys.stdin if args.serve else None,
            check=True,
        )
        return 0
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"Segmentation setup/inference failed: {error}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
