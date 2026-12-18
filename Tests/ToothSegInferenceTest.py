"""Numerical checks using the ToothSeg environment, without weights or patient data."""

from functools import partial
import json
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import nibabel as nib
import numpy as np
import torch
from nnunetv2.preprocessing.preprocessors.default_preprocessor import DefaultPreprocessor
from nnunetv2.preprocessing.resampling.resample_torch import resample_torch_fornnunet, resample_torch_simple
from scipy.stats import multivariate_normal
from toothseg.toothseg.postprocess_predictions.assign_mincost_tooth_labels import process_case

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Tools"))
import toothseg_inference as inference


class ToothSegInferenceTest(unittest.TestCase):
    def make_predictor(self):
        stats = {"mean": 250.0, "std": 310.0, "percentile_00_5": -500.0, "percentile_99_5": 1800.0}
        plans = SimpleNamespace(transpose_forward=[0, 1, 2],
                                foreground_intensity_properties_per_channel={"0": stats})
        resample = partial(resample_torch_fornnunet, force_separate_z=False)
        config = SimpleNamespace(preprocessor_class=DefaultPreprocessor, spacing=[0.2] * 3,
                                 normalization_schemes=["CTNormalization"], use_mask_for_norm=[False],
                                 resampling_fn_data=resample, resampling_fn_seg=partial(resample, is_seg=True))
        return SimpleNamespace(plans_manager=plans, configuration_manager=config, dataset_json={})

    def test_ct_preprocessing_matches_nnunet_and_keeps_source_intact(self):
        predictor = self.make_predictor()
        config = predictor.configuration_manager
        volume = np.zeros((11, 13, 15), dtype=np.float32)
        volume[1:9, 2:12, 3:14] = -800
        volume[2:6, 3:8, 4:8] = 2500
        volume[4, 5, 6] = 0  # Enclosed hole must not change the crop.
        spacing = (0.2,) * 3
        for image, target in ((volume, 0.2), (volume[::-1, :, ::-1], 0.3), (np.zeros_like(volume), 0.3)):
            with self.subTest(target=target, empty=not image.any()):
                config.spacing = [target] * 3
                original = image.copy()
                expected, _, meta = DefaultPreprocessor(verbose=False).run_case_npy(
                    image[None], None, {"spacing": spacing}, predictor.plans_manager, config, {},
                )
                with patch.object(DefaultPreprocessor, "run_case_npy") as full:
                    data, bbox = inference.preprocess(image, spacing, predictor)
                    full.assert_not_called()
                np.testing.assert_array_equal(bbox, meta["bbox_used_for_cropping"])
                np.testing.assert_array_equal(data, expected)
                np.testing.assert_array_equal(image, original)

    def test_only_disposable_boundary_image_is_normalized_in_place(self):
        image = np.zeros((7, 9, 11), dtype=np.float32)
        image[1:-1, 1:-1, 1:-1] = -800
        predictor = self.make_predictor()
        spacing = (0.2,) * 3
        expected, bbox = inference.preprocess(image, spacing, predictor)
        self.assertFalse(np.shares_memory(expected, image))
        actual, bounds = inference.preprocess(image, spacing, predictor, overwrite_input=True)
        self.assertTrue(np.shares_memory(actual, image))
        np.testing.assert_array_equal(bounds, bbox)
        np.testing.assert_array_equal(actual, expected)

    def test_other_plans_keep_their_preprocessor(self):
        class CustomPreprocessor(DefaultPreprocessor):
            pass

        volume = np.zeros((4, 5, 6), dtype=np.float32)
        bounds = [[0, 4], [0, 5], [0, 6]]
        for option in (dict(use_mask_for_norm=[True]), dict(normalization_schemes=["ZScoreNormalization"]),
                       dict(preprocessor_class=CustomPreprocessor), dict(spacing=[0.3, 0.3])):
            with self.subTest(option=option):
                predictor = self.make_predictor()
                vars(predictor.configuration_manager).update(option)
                result = (volume[None], None, {"bbox_used_for_cropping": bounds})
                with patch.object(DefaultPreprocessor, "run_case_npy", return_value=result) as full:
                    data, bbox = inference.preprocess(volume, (0.2,) * 3, predictor)
                    full.assert_called_once()
                self.assertIs(data, result[0])
                np.testing.assert_array_equal(bbox, bounds)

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
        borders = np.empty(logits.shape[1:], dtype=np.uint8)
        inference.write_boundary_labels(borders, logits)
        with patch.object(inference, "predict", return_value=(borders, bbox)), \
                patch.object(inference, "convert_semantic_to_instanceseg",
                             return_value=components) as convert, \
                patch.object(inference, "postprocess_instance_segmentation", side_effect=lambda x: x):
            labels = inference.find_instances(volume, (0.2,) * 3, None, torch.device("cpu"))
        np.testing.assert_array_equal(convert.call_args.args[0], expected[box])
        np.testing.assert_array_equal(labels, expected != 0)

    def test_empty_boundaries_report_no_teeth(self):
        volume = np.zeros((4, 5, 6), dtype=np.float32)
        bbox = np.array([[0, 4], [0, 5], [0, 6]])
        borders = np.zeros_like(volume, dtype=np.uint8)
        with patch.object(inference, "predict", return_value=(borders, bbox)), \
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

    def test_large_predictions_match_nnunet_with_padding_and_overlap(self):
        torch.manual_seed(47)
        bbox = np.array([[2, 10], [4, 41], [3, 37]])
        points = np.array([[2, 4, 3], [9, 40, 36], [3, 22, 12], [5, 23, 12],
                           [5, 23, 12], [0, 0, 0], [10, 4, 3]], dtype=np.int32)
        # A padded Z axis, two nearly coincident slabs, and uneven Z steps.
        for classes, shape in ((3, (11, 25, 50)), (3, (20, 13, 30)), (3, (44, 21, 17)),
                               (33, (11, 25, 50)), (33, (37, 11, 50))):
            with self.subTest(classes=classes, shape=shape):
                data = torch.randn(1, *shape)
                predictor = inference.nnUNetPredictor(device=torch.device("cpu"), use_mirroring=False,
                                                      perform_everything_on_device=False, allow_tqdm=False,
                                                      tile_step_size=0.75)
                predictor.configuration_manager = SimpleNamespace(patch_size=[16] * 3)
                predictor.label_manager = SimpleNamespace(num_segmentation_heads=classes)
                predictor.network = torch.nn.Conv3d(1, classes, 3, padding=1)
                predictor.list_of_parameters = [predictor.network.state_dict()]
                steps = inference.compute_steps_for_sliding_window(np.maximum(shape, 16), (16,) * 3, 0.75)
                dense = predictor.predict_logits_from_preprocessed_data(data)
                if classes == 3:
                    actual = inference.predict_large(predictor, data, steps, bbox, None, "boundaries")
                    np.testing.assert_array_equal(actual, dense.argmax(0).numpy())
                else:
                    sparse = inference.predict_large(predictor, data, steps, bbox, points, "classes")
                    self.assertLess(sparse.values.numel(), dense.numel())
                    self.assertTrue(torch.equal(sparse.values, dense[(slice(None), *sparse.indices)]))
                    np.testing.assert_array_equal(inference.sample_probabilities(sparse, bbox, points),
                                                  inference.sample_probabilities(dense, bbox, points))

    def test_large_class_predictions_skip_tiles_outside_tooth_support(self):
        image = np.full((14, 17, 47), 200, dtype=np.float32)
        points = np.array([[0, 0, 0], [1, 2, 1]], dtype=np.int32)
        predictor = self.make_predictor()
        predictor.configuration_manager.patch_size = [16] * 3
        predictor.label_manager = SimpleNamespace(num_segmentation_heads=33)
        predictor.device = torch.device("cpu")
        predictor.tile_step_size = 0.75
        predictor.network = torch.nn.Conv3d(1, 33, 1)
        with patch.object(inference, "MAX_DENSE_LOGITS_BYTES", 1), \
                patch.object(inference, "nnUNetPredictor", return_value=predictor), \
                patch.object(inference, "initialize_predictor"), \
                patch.object(predictor.network, "forward", wraps=predictor.network.forward) as forward:
            sparse, _ = inference.predict(image, (0.2,) * 3, None, predictor.device, "classes", points=points)
            self.assertIsInstance(sparse, inference.SparseLogits)
            # Two overlapping tiles in Y, only the first tile in X.
            self.assertEqual(forward.call_count, 2)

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

    def test_restore_cropped_instances_matches_full_grid(self):
        rng = np.random.default_rng(42)
        shape = (10, 14, 18)
        for start, stop in (((1, 2, 3), (9, 10, 15)), ((0, 1, 4), (10, 13, 18)),
                            ((2, 4, 6), (4, 6, 8)), ((9, 13, 17), shape)):
            box = tuple(slice(a, b) for a, b in zip(start, stop))
            full = np.zeros(shape, dtype=np.uint8)
            crop = rng.choice(np.array([1, 2, 7], dtype=np.uint8), size=full[box].shape)
            full[box] = crop
            for target in ((5, 7, 9), (5, 7, 10), shape):
                with self.subTest(start=start, stop=stop, target=target):
                    expected = inference.resize_instances(full, target)
                    actual = inference.restore_instances(crop, box, shape, target)
                    np.testing.assert_array_equal(actual, expected)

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
