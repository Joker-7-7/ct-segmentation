"""Handle sequential segmentation requests from the viewer over its private stdin pipe."""

import gc
import json
import os
from pathlib import Path
import sys

from toothseg_bootstrap import find_checkpoints, find_pulp_checkpoint, progress


def run_job(source, directory, mode, device):
    if mode not in ("teeth", "combined", "pulp") or device not in ("cpu", "cuda"):
        raise ValueError("Invalid segmentation request")
    input_path, output_path = directory / "input.nii", directory / "output.nii.gz"
    if mode == "pulp":
        checkpoint = find_pulp_checkpoint(source)
        from pulp_inference import predict
        predict(input_path, output_path, checkpoint, device)
        return

    models = find_checkpoints(source)
    checkpoint = find_pulp_checkpoint(source) if mode == "combined" else None
    os.environ["nnUNet_results"] = str(models)
    import torch
    from toothseg_inference import infer
    original, teeth, actual_device = infer(input_path, output_path, models, torch.device(device))
    if checkpoint:
        from pulp_inference import predict_all
        predict_all(original, teeth, directory, checkpoint, actual_device)


def serve(source, requests):
    for line in requests:
        job = json.loads(line)
        progress("Loading EndoPlanner..." if job["mode"] == "pulp" else "Loading ToothSeg...")
        run_job(source, Path(job["directory"]), job["mode"], job["device"])
        # Drop the job frame and any cycles before the viewer removes its temporary files.
        del job
        gc.collect()
        import torch
        if torch.cuda.is_initialized():
            torch.cuda.empty_cache()
        print("TOOTHSEG_DONE", flush=True)


if __name__ == "__main__":
    serve(Path(__file__).resolve().parents[1], sys.stdin.buffer)
