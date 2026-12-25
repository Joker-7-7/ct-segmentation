# ct-segmentation — DICOM Viewer and Label Editor

A desktop application for viewing DICOM CT scans and manually segmenting volumes. It displays axial, coronal, and sagittal slices, supports brush-based labeling, and generates 3D surfaces from labels. An optional separate process segments dental anatomy automatically.

Built with C++17, Qt 6/QML, VTK, and ITK.

The DICOM viewer and manual labeling work without model files. **Segment whole CT** requires the optional setup below.

## Screenshots

![Color-coded tooth segmentation on axial, coronal, and sagittal CT slices alongside a 3D model of the teeth](docs/images/tooth-segmentation.png)

![Enlarged 3D view of the upper skull, teeth, and mandibular canals beside three stacked CT slices](docs/images/dental-anatomy-3d.png)

## Installation

### macOS 26 on Apple Silicon

1. Open [CI in GitHub Actions](https://github.com/Joker-7-7/ct-segmentation/actions/workflows/ci.yml) while signed in. Choose a successful run and download `ct-segmentation-macos-arm64.zip` from **Artifacts**.
2. Extract the archive and move `Segmentation.app` to Applications. Open it from Finder. The build is ad-hoc signed and has no Apple notarization. If macOS blocks launch, review [Apple’s guidance for opening an app from an unidentified developer](https://support.apple.com/guide/mac-help/mh40616/mac).
3. Choose **Open** to load a DICOM study. The viewer, label editor and NIfTI mask importer work offline. The bundle contains Qt, VTK, ITK and the CPU inference executable. These features require no separate Homebrew installation or Python environment.

The [macOS build](.github/workflows/test.yml) runs on an arm64 GitHub runner. A second runner checks the archived app's signature and architecture before running the viewer test.

#### Optional macOS models

Keep user-supplied weights outside the signed app under `~/Library/Application Support/Segmentation/`.

| Feature | Files relative to this directory |
| --- | --- |
| Segment whole CT | `dental-model/` containing the exported `dental.onnx`, `plans.json`, `dataset.json` and `gaussian.bin` |
| Segment individual teeth | `toothseg-model/nnUNet_results/` containing the two [ToothSeg datasets](#segmenting-individual-teeth-with-toothseg) |
| Segment root canals | `endoplanner/STU-NET-S-HM-CLS-V2_2026.pth` |

Whole-CT inference runs on CPU without Python. ToothSeg and EndoPlanner additionally require a separately prepared Python environment at `ToothSeg/python/bin/python` under the same directory. The macOS app never installs Python packages or downloads weights. The ToothSeg source and worker scripts are included in the bundle. CUDA is unavailable on macOS.

### Windows x64

1. Open [CI in GitHub Actions](https://github.com/Joker-7-7/ct-segmentation/actions/workflows/ci.yml) while signed in. Choose a successful run and download `ct-segmentation-windows-x64.zip` from **Artifacts**.
2. Extract the entire archive and run `Segmentation.exe`. If the Microsoft Visual C++ runtime is missing, run the included `vc_redist.x64.exe` first.
3. Choose **Open** to load a DICOM study. The archive includes the CPU inference executable. Model weights are separate.

The [Windows build](.github/workflows/test.yml) saves Qt, Boost, ONNX Runtime and ToothSeg before compiling VTK with vtk-dicom and ITK with VtkGlue. Each library has its own cache. Changing the Qt version or [VTK setup](Tools/ci/windows-vtk.ps1) rebuilds both libraries. Changing the [ITK setup](Tools/ci/windows-itk.ps1) rebuilds only ITK. Python and software OpenGL for the viewer test use a separate cache.

#### Building from source

1. Install CMake 3.20 or newer, a C++17 compiler, Qt 6 (Core, Quick, Network), VTK with GUISupportQt, IOGeometry, IOPLY and vtk-dicom, ITK with VtkGlue, and Boost 1.85 or newer.
2. Clone the repository and run the following commands from its root:

   ```powershell
   cmake -S . -B out/build/x64-Release -DCMAKE_BUILD_TYPE=Release
   cmake --build out/build/x64-Release
   ```

CMake must be able to find the installed libraries. If necessary, provide their locations through `CMAKE_PREFIX_PATH` or package-specific CMake variables. At runtime, the required DLLs must be available on `PATH` or deployed alongside the application.

## Usage

Open `Segmentation.app` on macOS or run `Segmentation.exe` on Windows.

1. Use **Open** to choose a DICOM file or a folder containing a scan series.
2. Select a label or use **Add label** to choose a color. Dots mark colors that already have a label. Select **Brush** or **Eraser** in the toolbar, then choose a shape and radius in the side panel.
3. Paint on a slice with the left mouse button. Use the mouse wheel to change the brush radius.

The layout buttons switch between four equal views and a large 3D view with three slices. Use the expand button in any view to focus on it. Press **Esc** to restore the previous layout.

Use **Active label** to rename, hide or delete the selection. The eye next to a group toggles all its labels.

In **Navigate** mode, left-click a surface in **3D labels** to select the nearest visible label at that point. The slices stay in place. Drag to rotate the camera. Clicking the background leaves the selection unchanged.

### Undo and redo

Use the curved arrows next to **Project** or press **Ctrl+Z** and **Ctrl+Y** on Windows (**Command+Z** and **Command+Shift+Z** on macOS). Each brush or eraser drag counts as one step, including strokes across multiple slices. You can also undo adding, deleting, renaming or showing and hiding labels. A group visibility change is one step. Restoring a deleted label also restores its voxels or its separate canal layer.

Saving keeps the history. Returning to the saved state clears the asterisk in the title. A new edit after undo discards the redo steps. History stays in memory for the current session and resets when a CT, project, imported mask or automatic segmentation is successfully applied.

The history has a 64 MiB budget for stored changes. The oldest complete steps expire first. If one edit exceeds the budget, the viewer keeps the edit, clears the history and displays a warning.

### Saving and resuming a project

1. Open a DICOM folder or file and edit the segmentation. An asterisk in the window title marks unsaved changes.
2. Choose **Project → Save project** (Ctrl+S on Windows or Command+S on macOS) and select a local `.ctseg` file. Subsequent saves update that file. Use **Save project as…** to keep a separate copy before running another segmentation.
3. To resume, open the same DICOM series first, then choose **Project → Load project…**. A single slice and its full series are different inputs. You can move the DICOM files without changing their identifiers. No model files are required to resume editing.

The project contains label names, colors, visibility, selection, tooth classes, manual edits and independent pulp and canal layers. It keeps the original CT external. The reader checks the DICOM identifiers and frame order, the physical grid and the integrity of each mask before replacing the current segmentation. A failed save preserves the previous project. Opening another volume, loading a project or closing the window prompts you to discard unsaved changes or cancel.

Version 1 uses a compact JSON manifest on the first line and a sequence of compressed NIfTI masks. The main mask stores palette IDs. Each canal label in manifest order has a binary crop with its own physical origin. Each member starts with its decimal byte length and a newline, followed by the gzip data and a 32-byte SHA-256 digest of the manifest and all length lines and payloads so far. The project is unencrypted. Treat segmentation data and user-entered names as sensitive.

### Exporting masks and surfaces

Choose **Project → Export segmentation…** and select a format. **Active label** writes a single file, even if the selected label is hidden. For **Visible labels** or **All labels, including hidden**, choose a parent folder. Each batch creates a new subfolder such as `segmentation-ply` or `segmentation-ply-2`. Empty labels are skipped. The accompanying `labels.json` maps label IDs to names, colors, tooth classes, canal associations, files and mask values.

| Format | Output |
|---|---|
| NIfTI (`.nii.gz` or `.nii`) | A uint16 mask on the original CT grid. A single label uses 0 and 1. A batch stores the main labels in `segmentation.nii.gz` or `segmentation.nii` with background 0 and the project's palette IDs. Each canal layer has a separate binary mask on the same grid so it can overlap a tooth. |
| STL (`.stl`) | One binary surface per label in DICOM patient coordinates (LPS, millimeters). Select millimeters in the receiving application. |
| PLY (`.ply`) | One binary surface per label in the same coordinates, with the label's RGB color on each vertex. |

Use the manifest to interpret IDs. The ToothSeg importer expects a different mapping based on tooth classes. For uncompressed NIfTI, allow two bytes per CT voxel **per mask**. Export runs in the background. **Cancel** takes effect between files or before publishing the result. Export leaves the project path, unsaved edits and undo history intact. Use **Save project** to resume editing later.

### Automatic segmentation

Choose **Auto-segment → Segment all structures** to run DentalSegmentator, ToothSeg and EndoPlanner in sequence on one CT snapshot. This requires all three sets of weights and the ToothSeg Python environment described below. The jaws and mandibular canal take priority where predictions overlap. Individual teeth replace the two grouped tooth labels. Each accepted pulp and root canal prediction becomes a separate editable layer inside its tooth.

The application replaces **all existing labels and manual edits** only when the full result is ready. Cancelling, a failed stage, an empty whole-CT mask or a merge with no usable teeth leaves the current segmentation intact. An empty or rejected canal prediction skips just that layer. The status bar lists skipped tooth classes.

The optional DentalInference process runs DentalSegmentator on CPU or, on Windows, NVIDIA CUDA. For a packaged Mac app, use the [macOS model locations](#optional-macos-models). To enable CPU inference on a fresh Windows clone, follow these steps.

1. Download the [official DentalSegmentator model](https://github.com/gaudot/SlicerDentalSegmentator/releases/download/v1.0.0-alpha/Dataset111_453CT_v100.zip) and the [ONNX Runtime 1.20.1 Windows x64 CPU package](https://github.com/microsoft/onnxruntime/releases/download/v1.20.1/onnxruntime-win-x64-1.20.1.zip). Extract both archives into `LocalAssets/dental-model/` so the directories match the layout below.
2. Export the model once with Python 3.12:

   ```powershell
   python -m venv out/dental-export-venv
   & out/dental-export-venv/Scripts/python.exe -m pip install -r Tools/dental-export-requirements.txt
   & out/dental-export-venv/Scripts/python.exe Tools/export_dental_model.py `
       LocalAssets/dental-model/Dataset111_453CT/nnUNetTrainer__nnUNetPlans__3d_fullres `
       LocalAssets/dental-model/exported
   ```

3. Configure and build the application:

   ```powershell
   cmake -S . -B out/native-dental `
       -DCMAKE_BUILD_TYPE=Release `
       -DSEGMENTATION_BUILD_DENTAL_INFERENCE=ON
   cmake --build out/native-dental
   ```

The model and runtime binaries are local assets and are not committed to GitHub. Only the DentalSegmentator `Dataset111_453CT` model is supported; arbitrary nnU-Net models are not. Automatically generated labels can be edited manually.

Whole-CT inference uses an uncompressed float32 NIfTI file in the temporary directory. Allow four bytes per input voxel (512 MiB for a 512 × 512 × 512 scan) plus space for the compressed mask.

### Segmenting individual teeth with ToothSeg

Place the [ToothSeg source tree](https://github.com/MIC-DKFZ/ToothSeg) in `LocalAssets/toothseg-source/` before configuring CMake. The directory should contain `pyproject.toml`, `setup.py`, `LICENSE`, `README.md` and the `toothseg/` package. CMake copies these files beside the executable. To keep an existing checkout next to this repository, configure with `-DTOOTHSEG_SOURCE_DIR=../ToothSeg`. Python 3.9 or newer must be installed. On Windows the application prefers `python` from `PATH`, then the `py -3` launcher.

Download the published [ToothSeg.zip](https://zenodo.org/records/14893540) separately and extract its `ToothSeg/Dataset121_ToothFairy2_Teeth` and `ToothSeg/Dataset123_ToothFairy2fixed_teeth_spacing02_brd3px` directories into `LocalAssets/toothseg-model/nnUNet_results/`. CMake checks both `fold_5/checkpoint_final.pth` files at build time. Its `ToothSegModelFiles` target copies changed files beside the executable on every build, as with the whole-CT model. `TOOTHSEG_MODEL_DIRECTORY` can override the source directory. `LocalAssets/` is ignored by Git.

For jaws, mandibular canal and individual teeth without pulp predictions, open **Auto-segment** and run **Segment whole CT** first, then **Segment individual teeth** on the same scan. You can also run ToothSeg directly on an open CT. On Windows, the **Auto-segment** menu includes the CPU and CUDA options.

Select a numbered button under **Upper teeth** or **Lower teeth** to edit that class. Search by label name or class number. ToothSeg assigns classes 1–16 to the upper arch and 17–32 to the lower arch. These indices are independent of FDI numbering and can include empty labels for missing teeth.

Double-click a numbered tooth to show all three CT slices through a voxel near the center of its mask. An empty tooth leaves the slices in place. Navigation preserves label visibility and undo history.

If ToothSeg assigns the same class to multiple instances on one arch, the application matches instances to unique classes using the model probabilities. Each arch supports up to 16 labels. When more instances compete, only the best scoring assignment is retained. Run **Segment individual teeth** again to correct class collisions in an older result. Importing an existing mask preserves the class IDs in that file. Tooth surfaces use lighter smoothing to retain narrow gaps and small features.

ToothSeg replaces grouped or individual tooth labels, derived root canal layers and their edits. It can add teeth on background voxels. All other labels, including manually added ones, keep their names, colors, visibility and voxels even where a predicted tooth overlaps them. The current mask stays intact on cancellation, failure, insufficient free colors or a result with no usable tooth voxels. Running **Segment whole CT** again replaces the entire segmentation.

The application checks checkpoints beside the executable and, for a local development build, in the repository's `LocalAssets` directory. It reports a missing file instead of downloading weights. On Windows, the first run creates a Python environment under the application's local user data directory and installs ToothSeg dependencies. Subsequent runs reuse the environment. Internet access may be needed for those dependencies. When CUDA is selected but unavailable to PyTorch, ToothSeg reports the fallback and runs on CPU. A CUDA-enabled PyTorch installation is needed for GPU inference. Enough RAM or GPU memory is required for inference. **Cancel** stops the process and its child processes on Windows.

ToothSeg and EndoPlanner share a local Python process for up to two minutes between runs. This avoids reloading PyTorch for each tooth. The worker releases CT volumes, crops and masks after each request. Imported libraries, the CUDA context (if used) and verified EndoPlanner weights in CPU memory may stay resident until the worker exits. Starting whole-CT segmentation also closes the idle worker.

For an existing ToothSeg result, choose **Open → Import ToothSeg mask** and select its NIfTI file. The import checks dimensions, spacing, origin, direction, and class values (0–32) against the open CT and applies the same merge rules.

The progress display reports completed tiles separately for **1/2 Boundaries** and **2/2 Tooth classes**. Both networks run in a single Python worker. It accumulates the tiles in RAM, then samples class probabilities only at detected tooth voxels. This avoids exporting 33 full-resolution probability volumes. Tiles overlap on all devices. The worker reduces tile size on memory-constrained devices. The changed context can affect predictions near tile boundaries. The temporary input is an uncompressed float32 NIfTI file, so allow four bytes per voxel on the temporary drive.

### Segmenting the pulp chamber and root canals with EndoPlanner

1. Download [STU-NET-S-HM-CLS-V2_2026.pth](https://github.com/ZhyBrian/SlicerEndoPlanner/releases/download/ModelWeights/STU-NET-S-HM-CLS-V2_2026.pth) into `LocalAssets/endoplanner/` before configuring CMake. The build copies the weights into `endoplanner/` beside `Segmentation.exe`. For a packaged Windows build, place the file there directly. On macOS, use the [macOS model locations](#optional-macos-models).
2. Choose a mode under **Auto-segment**. Both use the local ToothSeg Python environment and the same CPU/CUDA settings.
   - **Segment teeth and root canals** runs ToothSeg and then loads EndoPlanner once to process each detected class in sequence. No tooth selection is needed. The status bar reports how many masks passed the overlap check and lists skipped classes. Teeth with rejected or empty predictions remain available. On success the new teeth and canal layers replace previous ones, including edits. Cancellation or an inference error leaves the previous segmentation intact.
   - **Segment root canals** processes one selected numbered tooth after a ToothSeg run or mask import. Repeating this command replaces only that tooth's canal mask and preserves the layer's name, color and visibility.
3. Inspect **Pulp and root canals** on the three CT planes and in 3D. The numbered buttons match ToothSeg class IDs. Use the group eye to toggle all canal layers together. Showing a layer makes its tooth translucent. Brush and eraser edits stay in the separate crop. Hiding or removing the layer leaves the tooth intact.

The [EndoPlanner segmentation branch](https://github.com/ZhyBrian/SlicerEndoPlanner) predicts a single mask containing the chamber and canals. It does not label individual branches. The adapter crops the original CT to the selected tooth with a 1 mm margin and maps the prediction back onto the CT grid. Only voxels inside the selected tooth are kept. As a guard against a neighboring tooth, the application rejects empty predictions and predictions with half or more of their voxels outside the selected tooth. This overlap check cannot establish accuracy. Thin branches may be missing or disconnected, particularly on coarse scans. Review the slices before using the result for research.

### Local assets

Keep the source assets outside the temporary `out/` directory.

```text
LocalAssets/
├── dental-model/
│   ├── Dataset111_453CT/             # Original model
│   ├── exported/                     # Model files used at runtime
│   ├── onnxruntime-win-x64-1.20.1/   # CPU runtime
│   └── onnxruntime-win-x64-gpu-1.20.1/  # Optional GPU runtime
├── dental-cuda-runtime/              # CUDA and cuDNN files for GPU inference
├── endoplanner/
│   └── STU-NET-S-HM-CLS-V2_2026.pth
├── toothseg-source/                  # ToothSeg Python package and setup files
└── toothseg-model/
    └── nnUNet_results/               # Dataset121 and Dataset123 checkpoints
```

On a new Windows build, CMake prefers the local GPU package if both the CUDA and shared provider DLLs are present. Otherwise it defaults to the CPU package. To switch packages in an existing build, set `ONNXRUNTIME_ROOT` to the desired directory or clear that cache entry to repeat detection. The GPU package also supports CPU inference. CUDA and cuDNN DLLs are read from `DENTAL_CUDA_RUNTIME_ROOT`, which defaults to `LocalAssets/dental-cuda-runtime`.

Building the `Segmentation` target copies the runtime DLLs beside the executables and the exported model into the adjacent `dental-model/` directory, even when the executables are up to date. Set `DENTAL_MODEL_DIRECTORY` to override the source directory for the exported model.

## Project structure

See the [C++ and QML coding guidelines](docs/coding-rules.md) for code style, ownership, threading, and verification.

- `Gui/Ui/` — QML interface.
- `UI/Adapters/` — bridge between the interface and C++, including the inference job.
- `Backend/` — DICOM loading, slice rendering, labels, and 3D surfaces.
- `Inference/` — separate executable for automatic segmentation.
- `Tests/` — regression tests.
- `Tools/` — model export and validation scripts.

## Data

DICOM scans and model weights are not included. To use the application, provide your own DICOM file or scan series. The application is not intended for clinical use.

## CI and releases

The [CI workflow](.github/workflows/ci.yml) pins one commit for both platforms. Windows x64 and macOS arm64 build in parallel, run CTest and upload ZIPs for 14 days. The [approve matrix](.github/workflows/publish.yml) downloads each ZIP on a fresh runner. It checks the workers and opens a synthetic 550 × 550 × 450 DICOM series, scrolls through all three views and checks slice pixels and rendered gradients. CI uses no patient data or model weights.

To publish an existing tag, open **Actions → CI → Run workflow**, select `main`, enter the tag in `vX.Y.Z` format and check **Publish both verified archives**. Leave the checkbox clear for a test run. The tagged commit must contain the build and test scripts for both platforms. After both archives pass, CI checks that the tag still points to the tested commit and publishes the ZIPs and `SHA256SUMS`. Pushes and pull requests never publish a release.

## Tests

To build the tests, add `-DSEGMENTATION_BUILD_TESTS=ON` when configuring CMake, then run:

```powershell
cmake --build out/build/x64-Release
ctest --test-dir out/build/x64-Release --output-on-failure
```

Run `SegmentationLabelsTest --benchmark-brush` in a Release build to time six alternating eraser and brush strokes on a synthetic 384 × 384 × 288 mask. It reports stroke recording, surface generation and slice blending separately. Add `--render` to include an offscreen VTK draw at 800 × 600. This benchmark excludes Qt event delivery and window presentation.

With the ToothSeg environment installed, run the Python checks on synthetic data. The optional native checks use local models. The EndoPlanner check takes the original CT, its ToothSeg mask, a nonempty class ID and a device. It checks cancellation, inference and placement in the CT grid.

```powershell
& "$env:LOCALAPPDATA/Segmentation/ToothSeg/python/Scripts/python.exe" Tests/ToothSegInferenceTest.py
& "$env:LOCALAPPDATA/Segmentation/ToothSeg/python/Scripts/python.exe" Tests/PulpInferenceTest.py
& out/build/x64-Release/ToothSegImportTest.exe --infer path/to/ct.nii.gz cuda
& out/build/x64-Release/ToothSegImportTest.exe --combined path/to/ct.nii.gz cuda
& out/build/x64-Release/ToothSegImportTest.exe --full path/to/ct.nii.gz cuda
& out/build/x64-Release/ToothSegImportTest.exe --pulp path/to/ct.nii.gz path/to/teeth.nii.gz 6 cuda
```

## License

The project code is licensed under the [MIT License](LICENSE). Third-party libraries and model files retain their own licenses. The EndoPlanner integration adapts the STU-Net segmentation path from [Zhang et al.](https://doi.org/10.1016/j.media.2026.104294) under the [Apache 2.0 license](Tools/EndoPlanner-LICENSE).
