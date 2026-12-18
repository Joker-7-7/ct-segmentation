"""EndoPlanner STU-Net inference on one cropped tooth, in the original NIfTI grid.

Adapted from Yi Zhang et al., SlicerEndoPlanner (Apache-2.0, see EndoPlanner-LICENSE).
https://github.com/ZhyBrian/SlicerEndoPlanner/tree/d0cd3b9c1280a185b45cbb2574b5423904af2dd0
Only the final segmentation branch is needed. No Slicer or planning dependencies.
"""

import argparse
from functools import lru_cache
import hashlib
import os
from pathlib import Path

import nibabel as nib
import numpy as np
from scipy import ndimage
import torch
from torch import nn

from toothseg_bootstrap import progress


MODEL_SHA256 = "d05487774221bd2ddad71a4ca9c822ef45dc900b0a4b29777276ed3631c389bd"
INPUT_SIZE = (96, 96, 160)


class EmptyPulp(ValueError):
    """A tooth without a usable prediction can be skipped during a full scan."""


class ResidualBlock(nn.Module):
    def __init__(self, inputs, outputs, stride=1):
        super().__init__()
        self.conv1 = nn.Conv3d(inputs, outputs, 3, stride=stride, padding=1)
        self.norm1 = nn.InstanceNorm3d(outputs, affine=True)
        self.conv2 = nn.Conv3d(outputs, outputs, 3, padding=1)
        self.norm2 = nn.InstanceNorm3d(outputs, affine=True)
        self.conv3 = nn.Conv3d(inputs, outputs, 1, stride=stride)
        self.activation = nn.LeakyReLU(inplace=True)

    def forward(self, x):
        y = self.activation(self.norm1(self.conv1(x)))
        return self.activation(self.norm2(self.conv2(y)) + self.conv3(x))


class Upsample(nn.Module):
    def __init__(self, inputs, outputs, scale):
        super().__init__()
        self.scale = scale
        self.conv = nn.Conv3d(inputs, outputs, 1)

    def forward(self, x):
        return self.conv(nn.functional.interpolate(
            x, scale_factor=self.scale, mode="trilinear", align_corners=False))


class EndoPlannerSegmentation(nn.Module):
    """Segmentation path of STUNet_hm_cls_v2, using the checkpoint's layer names."""

    def __init__(self):
        super().__init__()
        channels = (16, 32, 64, 128, 256, 256)
        strides = ((2, 2, 2),) * 4 + ((2, 1, 1),)
        self.conv_blocks_context = nn.ModuleList([nn.Sequential(ResidualBlock(1, channels[0]))])
        self.upsample_layers = nn.ModuleList()
        self.conv_blocks_localization = nn.ModuleList()
        stages = list(zip(channels, channels[1:], strides))
        for inputs, outputs, stride in stages:
            self.conv_blocks_context.append(nn.Sequential(ResidualBlock(inputs, outputs, stride)))
        for outputs, inputs, stride in reversed(stages):
            self.upsample_layers.append(Upsample(inputs, outputs, stride))
            self.conv_blocks_localization.append(nn.Sequential(ResidualBlock(outputs * 2, outputs)))
        self.conv1 = nn.Conv3d(16, 16, 3, padding=1)
        self.bn1 = nn.InstanceNorm3d(16, affine=True)
        self.conv2 = nn.Conv3d(16, 16, 3, padding=1)
        self.bn2 = nn.InstanceNorm3d(16, affine=True)
        self.conv_out = nn.Conv3d(16, 2, 3, padding=1)
        self.activation = nn.LeakyReLU(inplace=True)

    def forward(self, x):
        skips = []
        for block in self.conv_blocks_context:
            x = block(x)
            skips.append(x)
        skips.pop()
        for up, block in zip(self.upsample_layers, self.conv_blocks_localization):
            x = block(torch.cat((up(x), skips.pop()), dim=1))
        x = self.activation(self.bn1(self.conv1(x)))
        return self.conv_out(self.activation(self.bn2(self.conv2(x))))


@lru_cache(maxsize=1)
def _verified_weights(checkpoint, file_version):
    """Cache only the verified segmentation weights on CPU between requests."""
    with checkpoint.open("rb") as stream:
        digest = hashlib.sha256()
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
        if digest.hexdigest() != MODEL_SHA256:
            raise RuntimeError("EndoPlanner checkpoint SHA-256 mismatch. Reinstall the model.")
        stream.seek(0)
        state = torch.load(stream, map_location="cpu", weights_only=True)["model_state_dict"]
    prefixes = ("conv_blocks_context.", "conv_blocks_localization.", "upsample_layers.",
                "seg_outputs.4.")
    return {key.removeprefix("seg_outputs.4."): value
            for key, value in state.items() if key.startswith(prefixes)}


def load_model(checkpoint, device):
    info = checkpoint.stat()
    weights = _verified_weights(checkpoint, (info.st_ino, info.st_size, info.st_mtime_ns))
    model = EndoPlannerSegmentation()
    model.load_state_dict(weights)
    return model.eval().to(device)


def prepare(volume):
    if volume.ndim != 3 or min(volume.shape) < 2 or not np.isfinite(volume).all():
        raise ValueError("Invalid 3D tooth crop")
    low, high = np.percentile(volume, (0.1, 99.8))
    scale = min(target / size for target, size in zip(INPUT_SIZE, volume.shape))
    resized = ndimage.zoom(np.clip(volume, low, high).astype(np.float32),
                           scale, order=1, mode="nearest")
    if not resized.size or np.ptp(np.clip(resized, 0, 3000)) == 0:
        raise EmptyPulp("Tooth crop has no usable intensity contrast")
    start = [(target - size) // 2 for target, size in zip(INPUT_SIZE, resized.shape)]
    box = tuple(slice(a, a + size) for a, size in zip(start, resized.shape))
    padded = np.zeros(INPUT_SIZE, dtype=np.float32)
    padded[box] = np.clip(resized, 0, 3000) / 3000
    # EndoPlanner uses Z,X,Y after NIfTI loading, not the usual Z,Y,X.
    return torch.from_numpy(padded.transpose(2, 0, 1).copy())[None, None], box


def restore(foreground, box, shape):
    components, count = ndimage.label(foreground)
    if not count:
        raise EmptyPulp("EndoPlanner found no pulp in the selected tooth")
    largest = np.bincount(components.ravel())[1:].argmax() + 1
    selected = (components.transpose(1, 2, 0)[box] == largest).astype(np.uint8)
    mask = ndimage.zoom(selected, np.divide(shape, selected.shape), order=0, mode="nearest")
    if mask.shape != shape:
        raise ValueError("Unexpected EndoPlanner crop dimensions")
    if not mask.any():
        raise EmptyPulp("No pulp voxels remain in the original tooth grid")
    return mask


@torch.inference_mode()
def segment_crop(volume, model, device):
    tensor, box = prepare(volume)
    logits = model(tensor.to(device))
    if not torch.isfinite(logits).all():
        raise ValueError("EndoPlanner returned non-finite scores")
    foreground = (logits.softmax(dim=1)[0, 1] >= 0.5).cpu().numpy()
    return restore(foreground, box, volume.shape)


def save_mask(original, mask, path):
    header = original.header.copy()
    header.set_data_dtype(np.uint8)
    result = nib.Nifti1Image(mask, original.affine, header=header)
    result.header.set_slope_inter(1, 0)
    nib.save(result, path)


def predict_all(original, teeth, directory, checkpoint, device):
    """Use the original NIfTI axes for both CT and restored ToothSeg classes."""
    if teeth.shape != original.shape or teeth.ndim != 3:
        raise ValueError("ToothSeg and CT grids differ")
    boxes = [(i, box) for i, box in enumerate(ndimage.find_objects(teeth, max_label=32), 1)
             if box is not None]
    if not boxes:
        raise ValueError("No teeth found for EndoPlanner")
    spacing = np.asarray(original.header.get_zooms(), dtype=float)
    if not np.all(np.isfinite(spacing) & (spacing > 0)):
        raise ValueError("Invalid tooth crop spacing")
    margin = np.ceil(1.0 / spacing).astype(int)
    progress("Verifying and loading EndoPlanner...")
    model = load_model(checkpoint, device)
    for index, (tooth, bounds) in enumerate(boxes, 1):
        progress(f"Root canals {index}/{len(boxes)}: tooth class {tooth} ({str(device).upper()})")
        roi = tuple(slice(max(0, b.start - pad), min(n, b.stop + pad))
                    for b, pad, n in zip(bounds, margin, teeth.shape))
        crop = original.slicer[roi]
        try:
            mask = segment_crop(crop.get_fdata(dtype=np.float32), model, device)
        except EmptyPulp:
            # An empty mask records an attempted tooth. Missing files are fatal.
            mask = np.zeros(crop.shape, dtype=np.uint8)
        save_mask(crop, mask, directory / f"pulp-{tooth}.nii.gz")


def predict(input_path, output_path, checkpoint, device):
    if output_path.exists():
        raise FileExistsError(output_path)
    if device == "cuda" and not torch.cuda.is_available():
        progress("CUDA unavailable, using CPU...")
        device = "cpu"
    torch.set_num_threads(min(8, os.cpu_count() or 1))
    original = nib.load(input_path)
    progress("Verifying and loading EndoPlanner...")
    model = load_model(checkpoint, device)
    progress(f"Segmenting pulp and root canals on {device.upper()}...")
    mask = segment_crop(original.get_fdata(dtype=np.float32), model, device)
    save_mask(original, mask, output_path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--checkpoint", type=Path, required=True)
    parser.add_argument("--device", choices=("cpu", "cuda"), required=True)
    args = parser.parse_args()
    predict(args.input, args.output, args.checkpoint, args.device)
