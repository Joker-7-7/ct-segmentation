"""Numerical checks using the ToothSeg environment, without weights or patient data."""

import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

import nibabel as nib
import numpy as np
import torch
from nnunetv2.preprocessing.resampling.resample_torch import resample_torch_simple
from scipy.stats import multivariate_normal
from toothseg.toothseg.postprocess_predictions.assign_mincost_tooth_labels import process_case

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Tools"))
import toothseg_inference as inference


class ToothSegInferenceTest(unittest.TestCase):
    def make_prior(self, root):
        prior = root / "pairs.json"
        prior.write_text(json.dumps({"means": np.zeros((32, 32, 2)).tolist(),
                                     "covs": np.tile(np.eye(2), (32, 32, 1, 1)).tolist()}))
        return prior

    def assign_with_collision(self, labels, scores):
        with tempfile.TemporaryDirectory() as tmp:
            prior = self.make_prior(Path(tmp))
            with patch.object(inference, "dynamic_programming",
                              side_effect=lambda p, *_: (np.zeros(len(p), dtype=int), 0)):
                return inference.number_teeth(labels, np.argwhere(labels), scores, np.ones(3), prior)

    def test_repeated_arch_classes_keep_individual_instances(self):
        # Four touching incisors per arch. Only the first of the two instances
        # competing for the same class has a plausible alternative.
        labels = np.arange(1, 9, dtype=np.uint8).reshape(2, 1, 4)
        scores = np.full((8, 33), 1e-6)
        for row, offset in ((0, 0), (4, 16)):
            scores[row, offset + 1] = 0.53
            scores[row, offset + 2] = 0.47
            scores[row + 1, offset + 1] = 0.99
            scores[row + 2, offset + 9] = 0.99
            scores[row + 3, offset + 10] = 0.99
        actual = self.assign_with_collision(labels, scores)
        np.testing.assert_array_equal(actual.ravel(), [2, 1, 9, 10, 18, 17, 25, 26])

    def test_extra_candidate_does_not_displace_stronger_teeth(self):
        labels = np.arange(1, 18, dtype=np.uint8).reshape(1, 1, 17)
        scores = np.full((17, 33), 1e-6)
        scores[np.arange(16), np.arange(1, 17)] = 0.93
        scores[16, [0, 13]] = [0.4, 0.6]
        actual = self.assign_with_collision(labels, scores)
        np.testing.assert_array_equal(actual.ravel(), [*range(1, 17), 0])

    def test_boundary_labels_and_bounds_preserve_crop_offsets_and_ties(self):
        volume = np.zeros((23, 22, 25), dtype=np.float32)
        bbox = np.array([[1, 20], [0, 22], [2, 25]])
        logits = torch.zeros(3, 19, 22, 23, dtype=torch.float16)
        logits[1:, 1:, 2:18, :19] = 2  # Tied classes on both sides of the 16-slice split.
        logits[2, -1, 0, -1] = 3
        expected = np.zeros_like(volume, dtype=np.uint8)
        expected[1:20, :, 2:25] = logits.argmax(0).numpy()
        box = tuple(slice(a.min(), a.max() + 1) for a in np.nonzero(expected))
        components = (expected[box] != 0).astype(np.uint8)
        with patch.object(inference, "predict", return_value=(logits, bbox)), \
                patch.object(inference, "convert_semantic_to_instanceseg",
                             return_value=components) as convert, \
                patch.object(inference, "postprocess_instance_segmentation", side_effect=lambda x: x):
            labels = inference.find_instances(volume, (0.2,) * 3, None, torch.device("cpu"))
        np.testing.assert_array_equal(convert.call_args.args[0], expected[box])
        np.testing.assert_array_equal(labels, expected != 0)

    def test_empty_boundaries_report_no_teeth(self):
        volume = np.zeros((4, 5, 6), dtype=np.float32)
        bbox = np.array([[0, 4], [0, 5], [0, 6]])
        logits = torch.zeros(3, *volume.shape, dtype=torch.float16)
        with patch.object(inference, "predict", return_value=(logits, bbox)), \
                self.assertRaisesRegex(RuntimeError, "no tooth boundaries"):
            inference.find_instances(volume, (0.2,) * 3, None, torch.device("cpu"))

    def test_split_points_match_channel_batches_exactly(self):
        torch.manual_seed(11)
        logits = torch.randn(5, 5, 6, 9, dtype=torch.float16)
        bbox = np.array([[2, 9], [1, 12], [4, 17]])
        points = np.argwhere(np.ones((7, 11, 13), dtype=bool))[::47] + bbox[:, 0]
        points[1] = [9, 3, 5]  # Outside the crop.
        for count in (0, 1, 7, 8, 19):
            with self.subTest(count=count):
                expected = inference.sample_probabilities(logits, bbox, points[:count])
                with patch.object(inference, "SAMPLE_BATCH_BYTES", 1), \
                        patch.object(torch, "get_num_threads", return_value=8):
                    actual = inference.sample_probabilities(logits, bbox, points[:count])
                np.testing.assert_array_equal(actual, expected)

    def test_sparse_scores_match_dense_resampling(self):
        torch.manual_seed(7)
        logits = torch.randn(33, 5, 6, 9, dtype=torch.float16)
        bbox = np.array([[2, 9], [1, 12], [4, 17]])
        points = np.argwhere(np.ones((7, 11, 13), dtype=bool)) + bbox[:, 0]
        dense = resample_torch_simple(logits, (7, 11, 13)).softmax(0)
        sparse = inference.sample_probabilities(logits, bbox, points)
        np.testing.assert_allclose(sparse, dense.flatten(1).T.numpy(), atol=2e-6)
        outside = inference.sample_probabilities(logits, bbox, np.array([[0, 0, 0], [9, 3, 5]]))
        np.testing.assert_array_equal(outside[:, 0], 1)

    def test_instance_resize_matches_nnunet(self):
        labels = np.zeros((8, 11, 6), dtype=np.uint8)
        labels[1:4, 1:6, 1:] = 1
        labels[4:7, 2:9, 1:] = 7
        for shape in ((6, 9, 4), (13, 14, 11), labels.shape):
            reference = resample_torch_simple(torch.from_numpy(labels)[None], shape, is_seg=True)
            np.testing.assert_array_equal(inference.resize_instances(labels, shape), reference[0])

    def test_numbering_matches_toothseg_with_split_and_background(self):
        labels = np.zeros((5, 7, 12), dtype=np.uint8)
        labels[1, 1:3, 1:10] = 1
        labels[2, 3:5, 2:5] = 4
        labels[3, 1:5, 6:10] = 5
        probs = np.zeros((33, *labels.shape), dtype=np.float32)
        probs[0, labels == 0] = 1
        probs[1, 1, 1:3, 1:5] = 1
        probs[2, 1, 1:3, 5:10] = 1
        probs[17, labels == 4] = 1
        probs[0, labels == 5] = 1
        points = np.argwhere(labels)
        sparse = probs[:, labels != 0].T.copy()
        sparse[sparse == 0] = 1e-6
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            output = root / "out"
            output.mkdir()
            spacing = np.array([0.3, 0.25, 0.2])
            affine = np.diag([*spacing[::-1], 1])
            nib.save(nib.Nifti1Image(labels.T, affine), root / "case.nii.gz")
            np.savez(root / "case.npz", probabilities=probs)
            prior = self.make_prior(root)
            normal = multivariate_normal(np.zeros(2), np.eye(2))
            process_case(root, output, [[normal] * 32] * 32, True, root / "case.nii.gz")
            expected = np.asarray(nib.load(output / "case.nii.gz").dataobj).T
            actual = inference.number_teeth(labels, points, sparse, spacing, prior)
            np.testing.assert_array_equal(actual, expected)

    def test_preserve_permuted_flipped_input(self):
        affine = np.array([[0, -0.3, 0, 8], [0.2, 0, 0, -2], [0, 0, -0.4, 3], [0, 0, 0, 1]])
        pixels = np.zeros((5, 7, 9), dtype=np.float32)
        pixels[1, 2, 3] = 1
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            original = nib.Nifti1Image(pixels, affine)
            canonical = nib.as_closest_canonical(original)
            result = np.asarray(canonical.dataobj, dtype=np.uint8).T
            inference.write_mask(original, canonical.affine, result, root / "output.nii.gz")
            output = nib.load(root / "output.nii.gz")
            np.testing.assert_array_equal(np.asarray(output.dataobj), pixels)
            np.testing.assert_allclose(output.affine, affine, atol=1e-6)


if __name__ == "__main__":
    unittest.main()
