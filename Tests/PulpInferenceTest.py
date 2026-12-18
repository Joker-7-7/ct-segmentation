"""CPU regression tests for the EndoPlanner crop contract, without weights or CT data."""

import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import weakref

import nibabel as nib
import numpy as np
import torch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Tools"))
import pulp_inference as pulp
import toothseg_worker as worker
from toothseg_bootstrap import find_pulp_checkpoint, PULP_CHECKPOINT


class PulpInferenceTest(unittest.TestCase):
    def test_axes_window_and_center_padding(self):
        image = np.full((96, 42, 87), -500, np.float32)
        image[20:40, 4:19, 51:75] = 1500
        image[70:80, 31:39, 20:36] = 3200
        x, box = pulp.prepare(image)
        self.assertEqual(tuple(x.shape), (1, 1, 160, 96, 96))
        self.assertEqual(x[0, 0, 36 + 51, 20, 27 + 4].item(), .5)
        self.assertEqual(x[0, 0, 36 + 20, 70, 27 + 31].item(), 1)
        mask = pulp.restore(x[0, 0].numpy() >= .5, box, image.shape)
        np.testing.assert_array_equal(mask, image == 1500)

    def test_crop_round_trip(self):
        # A non-square crop with a rotated grid and nonzero physical origin.
        image = np.zeros((35, 29, 66), np.float32)
        image[10:20, 6:16, 15:53] = 2200
        affine = np.array([[0, -.3, 0, 25], [.4, 0, 0, 72], [0, 0, .35, -7], [0, 0, 0, 1]])
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "crop.nii"
            out = Path(tmp) / "prediction.nii.gz"
            nib.save(nib.Nifti1Image(image, affine), source)
            with patch.object(pulp, "load_model", return_value=lambda x: torch.cat([1-x, x], 1)):
                pulp.predict(source, out, None, "cpu")
            restored = nib.load(out)
            np.testing.assert_allclose(restored.affine, affine)
            self.assertEqual(restored.get_data_dtype(), np.uint8)
            np.testing.assert_array_equal(restored.get_fdata(), image > 0)

    def test_batch_uses_one_model_and_preserves_each_crop_grid(self):
        affine = np.array([[0, -.5, 0, 25], [.25, 0, 0, 72], [0, 0, 1, -7], [0, 0, 0, 1]])
        image = nib.Nifti1Image(np.zeros((40, 30, 20), np.float32), affine)
        teeth = np.zeros(image.shape, np.uint8)
        teeth[10:17, 7:11, 5:15] = 3
        teeth[36:, :4, 12:] = 27
        model = object()

        def segment(volume, network, device):
            self.assertIs(network, model)
            if volume.shape == (8, 6, 9):
                raise pulp.EmptyPulp("empty tooth")
            return np.ones(volume.shape, dtype=np.uint8)

        with tempfile.TemporaryDirectory() as tmp, patch.object(
            pulp, "load_model", return_value=model
        ) as load, patch.object(pulp, "segment_crop", side_effect=segment) as predict:
            directory = Path(tmp)
            pulp.predict_all(image, teeth, directory, None, "cpu")
            load.assert_called_once_with(None, "cpu")
            self.assertEqual(predict.call_count, 2)
            self.assertEqual({p.name for p in directory.iterdir()}, {"pulp-3.nii.gz", "pulp-27.nii.gz"})
            for idx, roi, expected in [(3, np.s_[6:21, 5:13, 4:16], 1), (27, np.s_[32:, :6, 11:], 0)]:
                mask = nib.load(directory / f"pulp-{idx}.nii.gz")
                self.assertEqual(mask.shape, image.slicer[roi].shape)
                np.testing.assert_allclose(mask.affine, image.slicer[roi].affine)
                np.testing.assert_array_equal(mask.get_fdata(), expected)

    def test_batch_rejects_empty_teeth_and_propagates_worker_errors(self):
        image = nib.Nifti1Image(np.zeros((4, 4, 4), np.float32), np.eye(4))
        teeth = np.zeros(image.shape, np.uint8)
        with tempfile.TemporaryDirectory() as tmp, patch.object(pulp, "load_model") as load:
            with self.assertRaisesRegex(ValueError, "No teeth"):
                pulp.predict_all(image, teeth, Path(tmp), None, "cpu")
            load.assert_not_called()
            teeth[0] = 6
            with patch.object(pulp, "segment_crop", side_effect=RuntimeError("worker failed")):
                with self.assertRaisesRegex(RuntimeError, "worker failed"):
                    pulp.predict_all(image, teeth, Path(tmp), None, "cpu")
            self.assertFalse(list(Path(tmp).iterdir()))

    def test_invalid_or_empty_input(self):
        for invalid in [np.ones((4, 8, 6)), np.zeros((8, 8)), np.full((2, 4, 6), np.nan)]:
            with self.assertRaises(ValueError):
                pulp.prepare(invalid)
        with self.assertRaises(ValueError):
            pulp.restore(np.zeros((8, 8, 8)), (slice(None),) * 3, (8, 8, 8))

    def test_checkpoint_required_and_verified_before_loading(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "toothseg-source"
            with self.assertRaisesRegex(RuntimeError, "Missing EndoPlanner"):
                find_pulp_checkpoint(source)
            path = Path(tmp) / "endoplanner" / PULP_CHECKPOINT
            path.parent.mkdir()
            path.write_bytes(b"corrupt")
            with patch.object(torch, "load") as load:
                with self.assertRaisesRegex(RuntimeError, "SHA-256"):
                    pulp.load_model(find_pulp_checkpoint(source), "cpu")
                load.assert_not_called()

    def test_worker_releases_crop_and_mask_between_requests(self):
        buffers = []

        def segment(volume, model, device):
            mask = np.ones(volume.shape, dtype=np.uint8)
            buffers.extend((weakref.ref(volume), weakref.ref(mask)))
            return mask

        def requests(root):
            for index in range(2):
                directory = root / str(index)
                directory.mkdir()
                crop = nib.Nifti1Image(np.zeros((4, 5, 6), np.float32), np.eye(4))
                nib.save(crop, directory / "input.nii")
                yield json.dumps(dict(directory=str(directory), mode="pulp", device="cpu")).encode()
                self.assertTrue((directory / "output.nii.gz").is_file())
                self.assertEqual(len(buffers), 2)
                self.assertTrue(all(ref() is None for ref in buffers))
                buffers.clear()

        with tempfile.TemporaryDirectory() as tmp, patch.object(worker, "find_pulp_checkpoint"), \
                patch.object(pulp, "load_model"), patch.object(pulp, "segment_crop", new=segment):
            worker.serve(Path(tmp), requests(Path(tmp)))

    def test_only_verified_weights_are_reused_until_checkpoint_changes(self):
        self.addCleanup(pulp._verified_weights.cache_clear)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / PULP_CHECKPOINT
            torch.save({"model_state_dict": {"seg_outputs.4.bias": torch.ones(2),
                                             "unrelated": torch.ones(1)}}, path)
            digest = hashlib.sha256(path.read_bytes()).hexdigest()
            with patch.object(pulp, "MODEL_SHA256", digest), \
                    patch.object(pulp, "EndoPlannerSegmentation") as model, \
                    patch.object(torch, "load", wraps=torch.load) as load:
                pulp.load_model(path, "cpu")
                pulp.load_model(path, "cpu")
                load.assert_called_once()
                weights = model.return_value.load_state_dict.call_args.args[0]
                self.assertEqual(list(weights), ["bias"])
                self.assertEqual(weights["bias"].device.type, "cpu")
                path.write_bytes(b"replaced")
                with self.assertRaisesRegex(RuntimeError, "SHA-256"):
                    pulp.load_model(path, "cpu")
                load.assert_called_once()


if __name__ == "__main__":
    unittest.main()
