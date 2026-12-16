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


def find_pulp_checkpoint(source):
    deployed = source.parent / "endoplanner" / PULP_CHECKPOINT
    if deployed.is_file():
        return deployed
    for parent in list(source.parents)[:4]:
        local = parent / "LocalAssets" / "endoplanner" / PULP_CHECKPOINT
        if local.is_file():
            return local
    raise RuntimeError(f"Missing EndoPlanner checkpoint: {deployed}. See README for setup.")


def missing_checkpoints(results):
    return [
        results / dataset / configuration / "fold_5" / "checkpoint_final.pth"
        for dataset, configuration in CHECKPOINTS
        if not (results / dataset / configuration / "fold_5" / "checkpoint_final.pth").is_file()
    ]


def find_checkpoints(source):
    deployed = source.parent / "toothseg-model" / "nnUNet_results"
    if not missing_checkpoints(deployed):
        return deployed
    for parent in list(source.parents)[:4]:
        local = parent / "LocalAssets" / "toothseg-model" / "nnUNet_results"
        if not missing_checkpoints(local):
            return local
    raise RuntimeError(f"Missing ToothSeg checkpoint: {missing_checkpoints(deployed)[0]}; "
                       "also checked LocalAssets")


def prepare_python(cache, source):
    if sys.version_info < (3, 9):
        raise RuntimeError("ToothSeg requires Python 3.9 or newer")
    environment = cache / "python"
    python = environment / "Scripts" / "python.exe" if os.name == "nt" else environment / "bin" / "python"
    marker = environment / "toothseg-ready-v1"
    if marker.is_file() and python.is_file():
        return python
    progress("Installing ToothSeg Python dependencies (first run)...")
    venv.create(environment, with_pip=True, clear=True)
    subprocess.run(
        [str(python), "-m", "pip", "install", "-e", str(source),
         "SimpleITK", "nibabel", "scipy", "pandas"],
        check=True,
    )
    subprocess.run(
        [str(python), "-c", "import torch, nnunetv2, SimpleITK, nibabel, scipy, pandas, acvl_utils"],
        check=True,
    )
    marker.write_text("1\n", encoding="ascii")
    return python


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--device", choices=("cpu", "cuda"), default="cuda")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--pulp", action="store_true")
    mode.add_argument("--with-pulp", action="store_true")
    args = parser.parse_args()
    try:
        source = args.source.resolve()
        name = "EndoPlanner" if args.pulp else "ToothSeg"
        infer = source / "scripts" / ("pulp_inference.py" if args.pulp else "toothseg_inference.py")
        if not infer.is_file():
            raise RuntimeError(f"{name} inference script is missing: {infer}")
        if args.pulp:
            model_args = ["--checkpoint", str(find_pulp_checkpoint(source))]
        else:
            if not (source / "toothseg/datasets/toothfairy2/fdi_pair_distrs.json").is_file():
                raise RuntimeError(f"Missing ToothSeg source or tooth distributions in {source}")
            models = find_checkpoints(source)
            model_args = ["--nnunet-results", str(models)]
            if args.with_pulp:
                model_args.extend(["--pulp-checkpoint", str(find_pulp_checkpoint(source))])
        cache = args.cache.resolve()
        cache.mkdir(parents=True, exist_ok=True)
        python = prepare_python(cache, source)
        progress(f"Loading {name} and PyTorch...")
        env = os.environ.copy()
        env["PATH"] = str(python.parent) + os.pathsep + env.get("PATH", "")
        env["PYTHONPATH"] = str(source)
        if not args.pulp:
            env["nnUNet_results"] = str(models)
            env["nnUNet_compile"] = "F"
        subprocess.run(
            [str(python), "-u", str(infer), str(args.input), str(args.output),
             *model_args, "--device", args.device],
            env=env,
            check=True,
        )
        return 0
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"Segmentation setup/inference failed: {error}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    sys.exit(main())
