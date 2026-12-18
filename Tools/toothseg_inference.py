"""Single-volume ToothSeg inference without a dense, full-resolution 33-class export."""

import argparse
import json
import math
import os
from pathlib import Path

import nibabel as nib
import numpy as np
import torch
import torch.nn.functional as F
from acvl_utils.instance_segmentation.instance_as_semantic_seg import (
    convert_semantic_to_instanceseg, postprocess_instance_segmentation,
)
from nnunetv2.inference.predict_from_raw_data import nnUNetPredictor
from nnunetv2.inference.sliding_window_prediction import compute_steps_for_sliding_window
from nnunetv2.preprocessing.resampling.default_resampling import compute_new_shape
from scipy.optimize import linear_sum_assignment
from scipy.stats import multivariate_normal
from toothseg.toothseg.postprocess_predictions.assign_mincost_tooth_labels import (
    determine_sequence, determine_transition_probabilities, dynamic_programming,
)

from toothseg_bootstrap import CHECKPOINTS, progress

SAMPLE_BATCH_BYTES = 64 << 20


def tile_limit(device):
    # Leave space for the CT viewer and convolution workspaces. The two published
    # checkpoints accept multiples of 32. Smaller tiles need overlap for context.
    if device.type != "cuda":
        return 160
    free_mib = torch.cuda.mem_get_info()[0] // (1024 * 1024)
    if free_mib >= 12288:
        return 256
    if free_mib >= 5120:
        return 192
    if free_mib >= 3328:
        return 160
    return 128


def initialize_predictor(predictor, model):
    # The published trainers differ only in augmentation. Build from the same
    # plans without importing training code or allocating random CPU weights.
    if torch.__version__ < "2.6" or not hasattr(np, "_core"):
        predictor.initialize_from_trained_model_folder(str(model), use_folds=(5,))
        return
    from nnunetv2.utilities.get_network_from_plans import get_network_from_plans
    from nnunetv2.utilities.plans_handling.plans_handler import PlansManager
    from nnunetv2.utilities.label_handling.label_handling import determine_num_input_channels

    # These checkpoints store training metrics as NumPy scalars under their NumPy 1.x name.
    scalars = [(np._core.multiarray.scalar, "numpy.core.multiarray.scalar"),
               np.dtype, type(np.dtype(np.float32)), type(np.dtype(np.float64))]
    with torch.serialization.safe_globals(scalars):
        state = torch.load(model / "fold_5/checkpoint_final.pth", map_location="cpu",
                           weights_only=True, mmap=True)
    trainer = state["trainer_name"]
    if trainer not in ("nnUNetTrainer", "nnUNetTrainer_onlyMirror01_DASegOrd0"):
        predictor.initialize_from_trained_model_folder(str(model), use_folds=(5,))
        return
    dataset = json.loads((model / "dataset.json").read_text(encoding="utf-8"))
    plans = PlansManager(str(model / "plans.json"))
    config = plans.get_configuration(state["init_args"]["configuration"])
    inputs = determine_num_input_channels(plans, config, dataset)
    outputs = plans.get_label_manager(dataset).num_segmentation_heads
    with torch.device("meta"):
        network = get_network_from_plans(config.network_arch_class_name, config.network_arch_init_kwargs,
                                         config.network_arch_init_kwargs_req_import, inputs, outputs,
                                         allow_init=False, deep_supervision=False)
    weights = state["network_weights"]
    network.load_state_dict(weights, assign=True)
    predictor.manual_initialization(network, plans, config, [weights], dataset, trainer, None)


def predict(volume, spacing, model, device, stage):
    """Keep the sliding window accumulator on the host. Only tiles run on CUDA."""
    progress(f"{stage}: preparing {device.type.upper()} inference...")
    predictor = nnUNetPredictor(device=device, perform_everything_on_device=False,
                               use_mirroring=False, tile_step_size=0.75, allow_tqdm=False)
    if device.type == "cuda":
        # Autotuning large 3D convolutions can exhaust laptop GPU memory before tile 1.
        torch.backends.cudnn.benchmark = False
    initialize_predictor(predictor, model)
    config = predictor.configuration_manager
    if list(predictor.plans_manager.transpose_forward) != [0, 1, 2]:
        raise RuntimeError("Unexpected ToothSeg axis order")
    limit = tile_limit(device)
    if max(config.patch_size) > limit:
        config.configuration["patch_size"] = [min(n, limit) for n in config.patch_size]
    data, mask, properties = config.preprocessor_class(verbose=False).run_case_npy(
        volume[None], None, {"spacing": spacing}, predictor.plans_manager, config,
        predictor.dataset_json,
    )
    del mask
    shape = np.maximum(data.shape[1:], config.patch_size)
    steps = compute_steps_for_sliding_window(shape, config.patch_size, predictor.tile_step_size)
    total = math.prod(len(axis) for axis in steps)
    done = 0

    def report_tile(module, inputs, output):
        nonlocal done
        done += 1
        progress(f"{stage}: {done}/{total} tiles ({device.type.upper()})")

    progress(f"{stage}: 0/{total} tiles ({device.type.upper()}, {config.patch_size[0]}^3)")
    with predictor.network.register_forward_hook(report_tile):
        logits = predictor.predict_logits_from_preprocessed_data(torch.from_numpy(data))
    return logits, np.asarray(properties["bbox_used_for_cropping"])


def resize_instances(labels, shape):
    """Stream one interpolated label at a time instead of one volume per instance."""
    if tuple(shape) == labels.shape:
        return labels
    result = np.zeros(shape, dtype=labels.dtype)
    best = torch.full(tuple(shape), -1, dtype=torch.float16)
    unique = np.unique(labels)
    for index, label in enumerate(unique, 1):
        progress(f"Resampling tooth masks: {index}/{len(unique)}")
        mask = torch.from_numpy(labels == label)[None, None].float()
        score = F.interpolate(mask.mul_(1000), size=tuple(shape), mode="trilinear",
                              align_corners=False)[0, 0].half()
        result[(score > best).numpy()] = label
        torch.maximum(best, score, out=best)
    return result


def find_instances(volume, spacing, model, device):
    resolution = (0.2, 0.2, 0.2)
    shape = tuple(int(n) for n in compute_new_shape(volume.shape, spacing, resolution))
    image = volume
    if shape != volume.shape:
        progress("Resampling CT for tooth boundaries...")
        image = F.interpolate(torch.from_numpy(np.ascontiguousarray(volume))[None, None],
                              size=shape, mode="trilinear", align_corners=False)[0, 0].numpy()
    logits, bbox = predict(image, resolution, model, device, "1/2 Boundaries")
    del image
    if logits.shape[0] != 3 or tuple(bbox[:, 1] - bbox[:, 0]) != tuple(logits.shape[1:]):
        raise RuntimeError("Unexpected ToothSeg boundary output geometry")
    progress("Separating touching teeth...")
    borders = np.zeros(shape, dtype=np.uint8)
    crop = borders[tuple(slice(a, b) for a, b in bbox)]
    for z in range(0, crop.shape[0], 16):
        # On CPU max returns the same first winning class much faster for three channels.
        crop[z:z + 16] = logits[:, z:z + 16].max(0).indices.numpy()
    del logits, crop
    # Project onto each axis without allocating three coordinates per foreground voxel.
    bounds = [np.flatnonzero(borders.any(axis=axes)) for axes in ((1, 2), (0, 2), (0, 1))]
    if not bounds[0].size:
        raise RuntimeError("ToothSeg found no tooth boundaries")
    box = tuple(slice(axis[0], axis[-1] + 1) for axis in bounds)
    components = convert_semantic_to_instanceseg(borders[box], resolution, 16, 0)
    del borders
    counts = np.bincount(components.ravel())
    keep = counts * math.prod(resolution) >= 16
    keep[0] = False
    if not keep.any() or keep.sum() > 255:
        raise RuntimeError(f"Unexpected number of tooth instances: {keep.sum()}")
    ids = np.zeros(len(keep), dtype=np.uint8)
    ids[keep] = np.arange(1, keep.sum() + 1)
    labels = np.zeros(shape, dtype=np.uint8)
    labels[box] = postprocess_instance_segmentation(ids[components])
    del components
    progress(f"Restoring {keep.sum()} tooth instances to CT geometry...")
    return resize_instances(labels, volume.shape)


def sample_probabilities(logits, bbox, points):
    """Equivalent to trilinear resize then softmax, evaluated at tooth voxels only."""
    # grid_sample parallelizes over the batch. When only one float32 channel fits,
    # split the points instead and share that channel across the batch via expand.
    bytes_per_channel = 4 * (logits[0].numel() + len(points))
    batch = min(4, max(1, SAMPLE_BATCH_BYTES // bytes_per_channel))
    groups = min(8, torch.get_num_threads()) if batch == 1 else 1
    group_size = (len(points) + groups - 1) // groups

    start = bbox[:, 0]
    size = bbox[:, 1] - start
    # nnU-Net arrays use Z,Y,X. grid_sample expects X,Y,Z normalized to [-1, 1].
    relative = points - start
    grid = np.empty((groups * group_size, 3), dtype=np.float32)
    grid[:len(points)] = 2 * (relative[:, ::-1] + 0.5) / size[::-1] - 1
    grid[len(points):] = 0
    grid = torch.from_numpy(grid).view(groups, 1, 1, group_size, 3)
    scores = torch.empty((len(points), logits.shape[0]), dtype=torch.float32)
    for first in range(0, len(logits), batch):
        values = logits[first:first + batch, None]
        end = first + len(values)
        rows = max(len(values), groups)
        sampled = F.grid_sample(values.float().expand(rows, -1, -1, -1, -1),
                                grid.expand(rows, -1, -1, -1, -1),
                                mode="bilinear", padding_mode="border", align_corners=False)
        # Restore the original point order and discard padding from the last group.
        scores[:, first:end] = sampled.view(len(values), -1)[:, :len(points)].T
        del sampled
        if end % 4 == 0 or end == len(logits):
            progress(f"Scoring teeth: {end}/{len(logits)} classes")
    probabilities = scores.softmax(1).numpy()
    outside = np.any((relative < 0) | (relative >= size), axis=1)
    probabilities[outside] = 0
    probabilities[outside, 0] = 1
    probabilities[probabilities == 0] = 1e-6
    return probabilities


def number_teeth(labels, points, probabilities, spacing, distributions):
    """Apply ToothSeg's instance splitting and arch assignment to sparse scores."""
    instances = labels[tuple(points.T)]
    groups = []
    centers = []
    means = []
    for instance in np.unique(instances):
        indices = np.flatnonzero(instances == instance)
        probs = probabilities[indices]
        winners = probs.argmax(1)
        confident = [c for c in np.flatnonzero(probs.mean(0) >= 0.1)
                     if c and np.any(winners == c) and probs[winners == c, c].mean() >= 0.95]
        split = probs[:, confident].argmax(1) if len(confident) > 1 else np.zeros(len(indices))
        for part in np.unique(split):
            members = indices[split == part]
            mean = probabilities[members].mean(0)
            if mean[0] < 0.95:
                groups.append(members)
                centers.append((points[members].mean(0) * spacing)[::-1])
                means.append(mean)
    if not groups:
        raise RuntimeError("ToothSeg found no teeth to label")
    centers = np.asarray(centers)
    means = np.asarray(means, dtype=np.float64)
    lower = means[:, 17:].sum(1) > means[:, 1:17].sum(1)
    pairs = json.loads(distributions.read_text(encoding="utf-8"))
    normals = [[None] * 32 for _ in range(32)]
    result = np.zeros_like(labels)
    for is_lower, offset in ((False, 0), (True, 16)):
        arch = np.flatnonzero(lower == is_lower)
        if not len(arch):
            continue
        for i in range(offset, offset + 16):
            for j in range(offset, offset + 16):
                normals[i][j] = multivariate_normal(pairs["means"][i][j][:2],
                                                      np.asarray(pairs["covs"][i][j])[:2, :2])
        scores = means[arch, offset + 1:offset + 17]
        normalized = scores / scores.sum(1, keepdims=True)
        order, _ = determine_sequence(centers[arch])
        transitions = determine_transition_probabilities(normals, centers[arch], is_lower, order)
        path, _ = dynamic_programming(normalized, order, transitions)
        if len(np.unique(path)) != len(arch):
            # ToothSeg's arch prior permits repeated classes. Use each class at most
            # once so adjacent instances never become a single editable label.
            # Raw scores retain background uncertainty when more than 16 compete.
            order, path = linear_sum_assignment(-scores)
            progress(f"Resolved conflicting tooth classes: {len(path)}/{len(arch)} instances")
        for group, tooth in zip(arch[order], path):
            result[tuple(points[groups[group]].T)] = offset + tooth + 1
    return result


def infer(input_path, output_path, models, device):
    if output_path.exists():
        raise RuntimeError(f"Output already exists: {output_path}")
    if device.type == "cuda" and not torch.cuda.is_available():
        progress("CUDA unavailable, using CPU...")
        device = torch.device("cpu")
    torch.set_num_threads(min(8, os.cpu_count() or 1))
    original = nib.load(input_path)
    canonical = nib.as_closest_canonical(original)
    volume = np.asarray(canonical.dataobj, dtype=np.float32).T
    spacing = np.asarray(canonical.header.get_zooms()[::-1], dtype=float)
    if volume.ndim != 3 or not np.all(np.isfinite(spacing) & (spacing > 0)):
        raise RuntimeError("Expected a 3D CT with valid voxel spacing")
    semantic, boundary = (models / dataset / config for dataset, config in CHECKPOINTS)
    instances = find_instances(volume, spacing, boundary, device)
    logits, bbox = predict(volume, spacing, semantic, device, "2/2 Tooth classes")
    if logits.shape[0] != 33:
        raise RuntimeError("Expected 33 ToothSeg classes including background")
    points = np.argwhere(instances).astype(np.int32)
    probabilities = sample_probabilities(logits, bbox, points)
    del logits
    progress("Assigning tooth classes...")
    distributions = Path(__file__).resolve().parents[1] / "toothseg/datasets/toothfairy2/fdi_pair_distrs.json"
    result = number_teeth(instances, points, probabilities, spacing, distributions)
    restored = write_mask(original, canonical.affine, result, output_path)
    return original, restored, device


def write_mask(original, canonical_affine, result, output_path):
    progress("Writing tooth mask...")
    transform = nib.orientations.ornt_transform(nib.io_orientation(canonical_affine),
                                                nib.io_orientation(original.affine))
    restored = nib.orientations.apply_orientation(result.T, transform)
    if restored.shape != original.shape:
        raise RuntimeError("ToothSeg result dimensions differ from input")
    header = original.header.copy()
    header.set_data_dtype(np.uint8)
    output = nib.Nifti1Image(restored, original.affine, header=header)
    output.header.set_slope_inter(1, 0)
    nib.save(output, output_path)
    return restored


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--nnunet-results", type=Path, required=True)
    parser.add_argument("--pulp-checkpoint", type=Path)
    parser.add_argument("--device", choices=("cpu", "cuda"), required=True)
    args = parser.parse_args()
    original, teeth, device = infer(args.input, args.output, args.nnunet_results, torch.device(args.device))
    if args.pulp_checkpoint:
        # Release ToothSeg's large temporaries before loading the single-tooth network.
        from pulp_inference import predict_all
        predict_all(original, teeth, args.output.parent, args.pulp_checkpoint, device)
