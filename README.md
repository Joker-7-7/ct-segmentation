# ct-segmentation — DICOM Viewer and Label Editor

A desktop application for viewing DICOM CT scans and manually segmenting volumes. It displays axial, coronal, and sagittal slices, supports brush-based labeling, and generates 3D surfaces from labels. An optional separate process segments dental anatomy automatically.

Built with C++17, Qt 6/QML, VTK, and ITK.

The DICOM viewer and manual labeling work without model files. **Segment whole CT** requires the optional setup below.

## Screenshots

![Color-coded tooth segmentation on axial, coronal, and sagittal CT slices alongside a 3D model of the teeth](docs/images/tooth-segmentation.png)

![Enlarged 3D view of the upper skull, teeth, and mandibular canals beside three stacked CT slices](docs/images/dental-anatomy-3d.png)

## Installation

1. Install CMake, a C++17 compiler, and the required libraries: Qt 6 (Core, Quick, Network), VTK, ITK, and Boost 1.85 or newer. The current build targets Windows x64.
2. Clone the repository and run the following commands from its root:

   ```powershell
   cmake -S . -B out/build/x64-Release -DCMAKE_BUILD_TYPE=Release
   cmake --build out/build/x64-Release
   ```

CMake must be able to find the installed libraries. If necessary, provide their locations through `CMAKE_PREFIX_PATH` or package-specific CMake variables. At runtime, the required DLLs must be available on `PATH` or deployed alongside the application.

## CI/CD

[Windows CI/CD](.github/workflows/windows.yml) runs on pull requests, pushes to `main`, version tags and manual runs from the Actions tab. It builds Release for Windows x64 with MSVC and Ninja, runs CTest, the synthetic ToothSeg tests and the native resampling checks. No scans, weights or GPU are required.

The first run builds VTK with Qt and vtk-dicom and ITK with VtkGlue. Later runs reuse the installed SDKs. To change dependency versions or modules, update [windows-deps.ps1](Tools/ci/windows-deps.ps1) or `QT_VERSION` in the workflow. Both are part of the cache key.

Each successful build uploads a `windows-x64` artifact containing a ZIP and its SHA-256 checksum. Extract the application ZIP before running `Segmentation.exe`. If needed, install the included Visual C++ redistributable. The package includes the CPU inference executable, ONNX Runtime and ToothSeg source. For automatic segmentation, place the exported dental files in `dental-model/` and the ToothSeg datasets in `toothseg-model/nnUNet_results/` beside the executable, following the setup below.

To publish a release, push a new tag matching `vMAJOR.MINOR.PATCH` on the intended commit, for example `v0.1.0`. After the checks pass, the release job verifies the checksum and publishes the same ZIP and checksum to GitHub Releases. Only that job requests `contents: write` on the built-in `GITHUB_TOKEN`. Manual runs only produce artifacts.

## Usage

Run `out/build/x64-Release/Segmentation.exe`. Then:

1. Use **Open** to choose a DICOM file or a folder containing a scan series.
2. Select a label or use **Add label** to choose a color. Dots mark colors that already have a label. Select **Brush** or **Eraser** in the toolbar, then choose a shape and radius in the side panel.
3. Paint on a slice with the left mouse button. Use the mouse wheel to change the brush radius.

The layout buttons switch between four equal views and a large 3D view with three slices. Use the expand button in any view to focus on it. Press **Esc** to restore the previous layout.

Use **Active label** to rename, hide or delete the selection. The eye next to a group toggles all its labels. Opening another volume resets the labels. Project saving and segmentation export are not implemented yet.

### Automatic segmentation

The optional `DentalInference.exe` runs DentalSegmentator on CPU or NVIDIA CUDA. To enable CPU inference on a fresh clone:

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

### Segmenting individual teeth with ToothSeg

Place the [ToothSeg source tree](https://github.com/MIC-DKFZ/ToothSeg) in `LocalAssets/toothseg-source/` before configuring CMake. The directory should contain `pyproject.toml`, `setup.py`, `LICENSE`, `README.md` and the `toothseg/` package. CMake copies these files beside the executable. To keep an existing checkout next to this repository, configure with `-DTOOTHSEG_SOURCE_DIR=../ToothSeg`. Python 3.9 or newer must be installed. On Windows the application prefers `python` from `PATH`, then the `py -3` launcher.

Download the published [ToothSeg.zip](https://zenodo.org/records/14893540) separately and extract its `ToothSeg/Dataset121_ToothFairy2_Teeth` and `ToothSeg/Dataset123_ToothFairy2fixed_teeth_spacing02_brd3px` directories into `LocalAssets/toothseg-model/nnUNet_results/`. CMake checks both `fold_5/checkpoint_final.pth` files at build time. Its `ToothSegModelFiles` target copies changed files beside the executable on every build, as with the whole-CT model. `TOOTHSEG_MODEL_DIRECTORY` can override the source directory. `LocalAssets/` is ignored by Git.

To keep the jaws and mandibular canal, open **Auto-segment** and run **Segment whole CT** first, then **Segment individual teeth** on the same scan. You can also run ToothSeg directly on an open CT. The **Auto-segment** menu includes the CPU and CUDA options.

Select a numbered button under **Upper teeth** or **Lower teeth** to edit that class. Search by label name or class number. ToothSeg assigns classes 1–16 to the upper arch and 17–32 to the lower arch. These indices are independent of FDI numbering and can include empty labels for missing teeth.

If ToothSeg assigns the same class to multiple instances on one arch, the application matches instances to unique classes using the model probabilities. Each arch supports up to 16 labels. When more instances compete, only the best scoring assignment is retained. Run **Segment individual teeth** again to correct class collisions in an older result. Importing an existing mask preserves the class IDs in that file. Tooth surfaces use lighter smoothing to retain narrow gaps and small features.

ToothSeg replaces grouped or individual tooth labels, derived root canal layers and their edits. It can add teeth on background voxels. All other labels, including manually added ones, keep their names, colors, visibility and voxels even where a predicted tooth overlaps them. The current mask stays intact on cancellation, failure, insufficient free colors or a result with no usable tooth voxels. Running **Segment whole CT** again replaces the entire segmentation.

The application checks checkpoints beside the executable and, for a local development build, in the repository's `LocalAssets` directory. It reports a missing file instead of downloading weights. On the first run, it creates a Python environment under the application's local user data directory and installs ToothSeg dependencies. Subsequent runs reuse the environment. Internet access may be needed for those dependencies. When CUDA is selected but unavailable to PyTorch, ToothSeg reports the fallback and runs on CPU. A CUDA-enabled PyTorch installation is needed for GPU inference. Enough RAM or GPU memory is required for inference. **Cancel** stops the process and its child processes on Windows.

For an existing ToothSeg result, choose **Open → Import ToothSeg mask** and select its NIfTI file. The import checks dimensions, spacing, origin, direction, and class values (0–32) against the open CT and applies the same merge rules.

The progress display reports completed tiles separately for **1/2 Boundaries** and **2/2 Tooth classes**. Both networks run in a single Python worker. It accumulates the tiles in RAM, then samples class probabilities only at detected tooth voxels. This avoids exporting 33 full-resolution probability volumes. Tiles overlap on all devices. The worker reduces tile size on memory-constrained devices. The changed context can affect predictions near tile boundaries. The temporary input is an uncompressed float32 NIfTI file, so allow four bytes per voxel on the temporary drive.

### Segmenting the pulp chamber and root canals with EndoPlanner

1. Download [STU-NET-S-HM-CLS-V2_2026.pth](https://github.com/ZhyBrian/SlicerEndoPlanner/releases/download/ModelWeights/STU-NET-S-HM-CLS-V2_2026.pth) into `LocalAssets/endoplanner/` before configuring CMake. The build copies the weights into `endoplanner/` beside `Segmentation.exe`. For a packaged build, place the file there directly. The worker verifies SHA-256 `d05487774221bd2ddad71a4ca9c822ef45dc900b0a4b29777276ed3631c389bd` before loading. The checkpoint stays outside Git and the release ZIP.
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

CMake uses the CPU runtime by default. To enable CUDA, set `ONNXRUNTIME_ROOT` to the GPU runtime directory when configuring; `DENTAL_CUDA_RUNTIME_ROOT` defaults to `LocalAssets/dental-cuda-runtime`. `DENTAL_MODEL_DIRECTORY` can override the exported model directory. Each build copies the model to `dental-model/` beside `Segmentation.exe` and the required runtime DLLs beside the executables, including when the executables themselves do not need rebuilding.

## Project structure

- `Gui/Ui/` — QML interface.
- `UI/Adapters/` — bridge between the interface and C++, including the inference job.
- `Backend/` — DICOM loading, slice rendering, labels, and 3D surfaces.
- `Inference/` — separate executable for automatic segmentation.
- `Tests/` — regression tests.
- `Tools/` — model export and validation scripts.

## Data

DICOM scans and model weights are not included. To use the application, provide your own DICOM file or scan series. The application is not intended for clinical use.

## Tests

To build the tests, add `-DSEGMENTATION_BUILD_TESTS=ON` when configuring CMake, then run:

```powershell
cmake --build out/build/x64-Release
ctest --test-dir out/build/x64-Release --output-on-failure
```

With the ToothSeg environment installed, run the Python checks on synthetic data. The optional native checks use local models. The EndoPlanner check takes the original CT, its ToothSeg mask, a nonempty class ID and a device. It checks cancellation, inference and placement in the CT grid.

```powershell
& "$env:LOCALAPPDATA/Segmentation/ToothSeg/python/Scripts/python.exe" Tests/ToothSegInferenceTest.py
& "$env:LOCALAPPDATA/Segmentation/ToothSeg/python/Scripts/python.exe" Tests/PulpInferenceTest.py
& out/build/x64-Release/ToothSegImportTest.exe --infer path/to/ct.nii.gz cuda
& out/build/x64-Release/ToothSegImportTest.exe --combined path/to/ct.nii.gz cuda
& out/build/x64-Release/ToothSegImportTest.exe --pulp path/to/ct.nii.gz path/to/teeth.nii.gz 6 cuda
```

## License

The project code is licensed under the [MIT License](LICENSE). Third-party libraries and model files retain their own licenses. The EndoPlanner integration adapts the STU-Net segmentation path from [Zhang et al.](https://doi.org/10.1016/j.media.2026.104294) under the [Apache 2.0 license](Tools/EndoPlanner-LICENSE).
