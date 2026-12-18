"""Single-volume ToothSeg inference without a dense, full-resolution 33-class export."""

import argparse
from itertools import product
import json
import math
import os
from pathlib import Path
from typing import NamedTuple

import nibabel as nib
import numpy as np
import torch
import torch.nn.functional as F
from acvl_utils.cropping_and_padding.bounding_boxes import bounding_box_to_slice, get_bbox_from_mask
from acvl_utils.cropping_and_padding.padding import pad_nd_image
from acvl_utils.instance_segmentation.instance_as_semantic_seg import (
    convert_semantic_to_instanceseg, postprocess_instance_segmentation,
)
from nnunetv2.inference.predict_from_raw_data import nnUNetPredictor
from nnunetv2.inference.sliding_window_prediction import compute_gaussian, compute_steps_for_sliding_window
from nnunetv2.preprocessing.normalization.default_normalization_schemes import CTNormalization
from nnunetv2.preprocessing.preprocessors.default_preprocessor import DefaultPreprocessor
from nnunetv2.preprocessing.resampling.default_resampling import compute_new_shape
from scipy.optimize import linear_sum_assignment
from scipy.stats import multivariate_normal
from toothseg.toothseg.postprocess_predictions.assign_mincost_tooth_labels import (
    determine_sequence, determine_transition_probabilities, dynamic_programming,
)

from toothseg_bootstrap import CHECKPOINTS, progress

SAMPLE_BATCH_BYTES = 64 << 20
# nnU-Net's final isinf check can allocate another full copy of the FP16 logits.
MAX_DENSE_LOGITS_BYTES = 4 << 30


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


def preprocess(volume, spacing, predictor, *, overwrite_input=False):
    """Prepare a single CT channel in the axis order checked by predict()."""
    plans = predictor.plans_manager
    config = predictor.configuration_manager
    if (config.preprocessor_class is not DefaultPreprocessor or len(config.spacing) != 3
            or config.normalization_schemes != ["CTNormalization"]
            or config.use_mask_for_norm != [False]):
        data, _, properties = config.preprocessor_class(verbose=False).run_case_npy(
            volume[None], None, {"spacing": spacing}, plans, config, predictor.dataset_json,
        )
        return data, np.asarray(properties["bbox_used_for_cropping"])

    # Filling holes cannot change the nonzero bounds. Neither ToothSeg model
    # needs the auxiliary mask for normalization or inference.
    bbox = get_bbox_from_mask(volume)
    # CTNormalization modifies the crop in place. Only the temporary resampled
    # boundary image can be overwritten, never the source CT.
    crop = volume[bounding_box_to_slice(bbox)].astype(np.float32, copy=not overwrite_input)
    stats = plans.foreground_intensity_properties_per_channel["0"]
    data = CTNormalization(use_mask_for_norm=False, intensityproperties=stats).run(crop)
    shape = compute_new_shape(data.shape, spacing, config.spacing)
    data = config.resampling_fn_data(data[None], shape, list(spacing), config.spacing)
    return data, np.asarray(bbox)


class SparseLogits(NamedTuple):
    shape: tuple
    indices: tuple
    values: torch.Tensor


def interpolation_voxels(shape, bbox, points):
    """Keep the neighbors needed by grid_sample in the unpadded prediction grid."""
    relative = points - bbox[:, 0]
    size = bbox[:, 1] - bbox[:, 0]
    inside = relative[np.all((relative >= 0) & (relative < size), axis=1)]
    # align_corners=False maps p to (p + .5) * scale - .5. Include both sides
    # of the nearest voxel even when float32 rounding crosses an integer.
    centers = np.floor((inside + 0.5) * shape / size).astype(np.int32)
    last = np.asarray(shape, dtype=np.int32) - 1
    neighbors = [np.clip(centers + offset, 0, last) for offset in (-1, 0, 1)]
    needed = np.zeros(shape, dtype=bool)
    for z, y, x in product(neighbors, repeat=3):
        needed[z[:, 0], y[:, 1], x[:, 2]] = True
    return np.nonzero(needed)


def write_boundary_labels(output, logits, weights=None):
    if logits.shape[0] != 3:
        raise RuntimeError("Unexpected ToothSeg boundary output geometry")
    for z in range(0, len(output), 16):
        block = logits[:, z:z + 16]
        if weights is not None:
            block.div_(weights[z:z + 16])
            if torch.isinf(block).any():
                raise RuntimeError("Encountered inf in ToothSeg predictions")
        # max preserves the first winning class on ties, including across tiles.
        output[z:z + 16] = block.max(0).indices.numpy()


def finish_boundary_slab(output, logits, weights, start, stop):
    """No later tile contributes below stop. Keep only the overlapping planes."""
    count = stop - start
    write_boundary_labels(output[start:stop], logits[:, :count], weights[:count])
    if stop == len(output):
        return
    overlap = len(weights) - count
    for buffer in (logits, weights[None]):
        tail = buffer[:, count:]
        # Closely spaced tiles can make the source and destination overlap.
        buffer[:, :overlap].copy_(tail.clone() if count < overlap else tail)
        buffer[:, overlap:].zero_()


@torch.inference_mode()
def predict_large(predictor, data, steps, bbox, points, stage):
    """Single-fold, non-mirrored ToothSeg with nnU-Net's tile order and FP16 weights."""
    device = predictor.device
    patch = tuple(predictor.configuration_manager.patch_size)
    classes = predictor.label_manager.num_segmentation_heads
    shape = tuple(data.shape[1:])
    padded, unpad = pad_nd_image(data, patch, return_slicer=True)
    if points is None:
        # product(*steps) visits all XY tiles at one Z before advancing.
        slab_start = 0
        boundaries = np.empty(padded.shape[1:], dtype=np.uint8)
        output_shape = (patch[0], *padded.shape[2:])
    else:
        # Classification needs only tooth voxels and their interpolation neighbors.
        indices = interpolation_voxels(shape, bbox, points)
        coordinates = tuple(axis + sl.start for axis, sl in zip(indices, unpad[1:]))
        output_shape = (len(indices[0]),)
    logits = torch.zeros((classes, *output_shape), dtype=torch.float16)
    weights = torch.zeros(output_shape, dtype=torch.float16)
    gaussian = compute_gaussian(patch, sigma_scale=1 / 8, value_scaling_factor=10,
                                device=torch.device("cpu"))
    network = predictor.network.to(device).eval()
    total = math.prod(len(axis) for axis in steps)
    with torch.autocast(device.type, enabled=device.type == "cuda"):
        for i, start in enumerate(product(*steps), 1):
            message = f"{stage}: {i}/{total} tiles ({device.type.upper()})"
            tile = tuple(slice(s, s + n) for s, n in zip(start, patch))
            if points is None:
                if start[0] != slab_start:
                    finish_boundary_slab(boundaries, logits, weights, slab_start, start[0])
                    slab_start = start[0]
                source, target = (), (slice(None), *tile[1:])
            else:
                inside = np.ones(output_shape, dtype=bool)
                for axis, sl in zip(coordinates, tile):
                    inside &= (axis >= sl.start) & (axis < sl.stop)
                selected = np.flatnonzero(inside)
                if not len(selected):
                    if i == total:
                        progress(message)
                    continue
                source = tuple(axis[selected] - s for axis, s in zip(coordinates, start))
                target = (selected,)
            image = padded[(slice(None), *tile)].unsqueeze(0).contiguous().to(device)
            prediction = network(image)[0][(slice(None), *source)].cpu()
            weight = gaussian[source]
            logits[(slice(None), *target)] += prediction.mul_(weight)
            weights[target] += weight
            del prediction
            progress(message)

    if points is None:
        finish_boundary_slab(boundaries, logits, weights, slab_start, len(boundaries))
        return boundaries[unpad[1:]]
    logits.div_(weights)
    for chunk in logits.view(-1).split(16 << 20):
        if torch.isinf(chunk).any():
            raise RuntimeError("Encountered inf in ToothSeg predictions")
    return SparseLogits((classes, *shape), indices, logits)


def predict(volume, spacing, model, device, stage, *, points=None, overwrite_input=False):
    """Return boundary labels or, when given tooth points, class logits."""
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
    data, bbox = preprocess(volume, spacing, predictor, overwrite_input=overwrite_input)
    shape = np.maximum(data.shape[1:], config.patch_size)
    steps = compute_steps_for_sliding_window(shape, config.patch_size, predictor.tile_step_size)
    total = math.prod(len(axis) for axis in steps)
    progress(f"{stage}: 0/{total} tiles ({device.type.upper()}, {config.patch_size[0]}^3)")
    classes = predictor.label_manager.num_segmentation_heads
    if math.prod(shape) * classes * 2 > MAX_DENSE_LOGITS_BYTES:
        result = predict_large(predictor, torch.from_numpy(data), steps, bbox, points, stage)
        # Match nnU-Net's cleanup before tile_limit measures free VRAM for the next model.
        if device.type == "cuda":
            torch.cuda.empty_cache()
        return result, bbox
    done = 0

    def report_tile(module, inputs, output):
        nonlocal done
        done += 1
        progress(f"{stage}: {done}/{total} tiles ({device.type.upper()})")

    with predictor.network.register_forward_hook(report_tile):
        logits = predictor.predict_logits_from_preprocessed_data(torch.from_numpy(data))
    if points is None:
        labels = np.empty(logits.shape[1:], dtype=np.uint8)
        write_boundary_labels(labels, logits)
        return labels, bbox
    return logits, bbox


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
        del mask, score
    return result


def find_instances(volume, spacing, model, device):
    resolution = (0.2, 0.2, 0.2)
    shape = tuple(int(n) for n in compute_new_shape(volume.shape, spacing, resolution))
    image = volume
    if shape != volume.shape:
        progress("Resampling CT for tooth boundaries...")
        image = F.interpolate(torch.from_numpy(np.ascontiguousarray(volume))[None, None],
                              size=shape, mode="trilinear", align_corners=False)[0, 0].numpy()
    borders, bbox = predict(image, resolution, model, device, "1/2 Boundaries", overwrite_input=image is not volume)
    del image
    if tuple(bbox[:, 1] - bbox[:, 0]) != borders.shape:
        raise RuntimeError("Unexpected ToothSeg boundary output geometry")
    progress("Separating touching teeth...")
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
    crop = np.asarray(postprocess_instance_segmentation(ids[components]), dtype=np.uint8)
    del components
    box = tuple(slice(s.start + offset, s.stop + offset) for s, offset in zip(box, bbox[:, 0]))
    progress(f"Restoring {keep.sum()} tooth instances to CT geometry...")
    return restore_instances(crop, box, shape, volume.shape)


def restore_instances(crop, box, shape, target):
    # At exactly 2:1 each trilinear sample reads one aligned 2x2x2 block.
    # Include any missing background voxels at odd crop edges before resizing.
    if all(n == 2 * m for n, m in zip(shape, target)):
        region = tuple(slice(s.start // 2, (s.stop + 1) // 2) for s in box)
        aligned = np.pad(crop, [(s.start % 2, s.stop % 2) for s in box])
        labels = np.zeros(target, dtype=np.uint8)
        labels[region] = resize_instances(aligned, labels[region].shape)
        return labels
    labels = np.zeros(shape, dtype=np.uint8)
    labels[box] = crop
    return resize_instances(labels, target)


def sample_probabilities(logits, bbox, points):
    """Equivalent to trilinear resize then softmax, evaluated at tooth voxels only."""
    # grid_sample parallelizes over the batch. When only one float32 channel fits,
    # split the points instead and share that channel across the batch via expand.
    classes, *shape = logits.shape
    sparse = isinstance(logits, SparseLogits)
    bytes_per_channel = 4 * (math.prod(shape) + len(points))
    batch = 1 if sparse else min(4, max(1, SAMPLE_BATCH_BYTES // bytes_per_channel))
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
    scores = torch.empty((len(points), classes), dtype=torch.float32)
    if sparse:
        # Reuse one channel so grid_sample sees the original coordinates and shape.
        values = torch.zeros((1, 1, *shape), dtype=torch.float32)
    for first in range(0, classes, batch):
        if sparse:
            values[0, 0][logits.indices] = logits.values[first].float()
        else:
            values = logits[first:first + batch, None]
        end = first + len(values)
        rows = max(len(values), groups)
        sampled = F.grid_sample(values.float().expand(rows, -1, -1, -1, -1),
                                grid.expand(rows, -1, -1, -1, -1),
                                mode="bilinear", padding_mode="border", align_corners=False)
        # Restore the original point order and discard padding from the last group.
        scores[:, first:end] = sampled.view(len(values), -1)[:, :len(points)].T
        del sampled
        if end % 4 == 0 or end == classes:
            progress(f"Scoring teeth: {end}/{classes} classes")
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
    points = np.argwhere(instances).astype(np.int32)
    logits, bbox = predict(volume, spacing, semantic, device, "2/2 Tooth classes", points=points)
    if logits.shape[0] != 33:
        raise RuntimeError("Expected 33 ToothSeg classes including background")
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
