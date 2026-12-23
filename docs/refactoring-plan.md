# C++ and QML audit and refactoring plan

Start with DICOM geometry. The viewer can display a consistent overlay while the CT and mask share the same
incorrect physical coordinates. Establish a reproducible test at the reader boundary before changing the reader,
view code or inference pipeline.

This audit applies the [project guidelines](coding-rules.md) to the current source at `2a87739`. Line links
refer to that revision. **Reproduced** means a local run demonstrated the behavior. **Static** means the code
establishes a path or inconsistency. **Risk** identifies an outcome that still needs a targeted test.
**Decision** marks a proposed behavior change.

**Contracts already in place.** [Type registration](../Backend/Main.cpp#L43-L54) prevents QML from creating a
second instance of the [adapter-owned label model](../UI/Adapters/SegmentationAdapter.hpp#L24-L31).
[Brush controls](../Gui/Ui/BrushSettings.qml#L55-L79) send user actions to a
[setter](../UI/Adapters/SegmentationAdapter.cpp#L385-L395) that clamps the radius and skips no-op changes.
[Group visibility](../UI/Adapters/LabelListModel.cpp#L139-L162) batches changes into one role-specific update.
Preserve these patterns.

| Order | Priority | Scope | Depends on |
| --- | --- | --- | --- |
| 1 | P0 | Preserve patient coordinates and remove the path from logs | Start here. The logging fix can ship independently |
| 2 | P1 | Keep a coherent study and segmentation on failure | Geometry tests from 1 |
| 3 | P1 | Handle scene recreation, exceptions and cancellation | Commit boundaries from 2 |
| 4 | P1 | Protect mask edits and clarify adaptive radius | Independent tests. Use 3 for error reporting |
| 5 | P2 | Synchronize label selection, render updates and QML | Model tests can start immediately |
| 6 | P2 | Reduce measured stalls and peak memory | Lifecycle tests from 3 and editing checks from 4–5 |
| 7 | P3 | Retire obsolete API and clean up style | After checking callers and covering the affected behavior |

Each numbered item within a stage is a candidate for a separate review. Keep behavioral fixes, code moves and
formatting in separate diffs. Retain C++17, Qt 6, the `Vtk 1.0` interface and existing resource aliases
throughout.

## 1. Preserve the DICOM coordinate frame

**Reproduced.** [OpenDirectory](../Backend/SceneVtkData.cpp#L127-L144) casts the reader output and passes it to
ITK without transferring the placement exposed by `GetPatientMatrix()`. Two synthetic 10 × 8 × 3 volumes with
spacing (0.3, 0.4, 1.5) mm produced these results for voxel (1, 2, 1). Its intensity was −908 in both cases.

| Input in patient space | Expected point in mm | ITK point in mm |
| --- | --- | --- |
| Identity at the origin | (0.3, 0.8, 1.5) | (0.3, 0.8, 1.5) |
| +90° about Z, origin (12, −23, 45) | (11.2, −22.7, 46.5) | (0.3, 0.8, 1.5) |

[Mask creation](../Backend/Segmentation/SegmentationMask.cpp#L5-L18) copies that geometry.
[NIfTI validation](../UI/Adapters/DentalInferenceJob.cpp#L614-L658) can therefore reject an aligned external
mask. The [single-file path](../Backend/SceneVtkData.cpp#L149-L182) duplicates the conversion and needs its own
test. Only the directory case was reproduced.

1. Add a small synthetic reader-to-ITK regression to CTest. The
   [viewer fixture](../Tests/MakeDicomSeries.py#L22-L41) uses identity orientation. The
   [rotated ITK test](../Tests/ToothSegImportTest.cpp#L613-L635) starts downstream of DICOM. Assert physical
   points from known fixture values, including corners, along with voxel intensities.
2. Share the conversion between both readers. Apply patient placement once with the configured row order and
   spacing. Keep display indices explicit. A valid 3D rotation can produce a singular 2D submatrix in
   [slice extraction](../Backend/Layering/AxialSliceData.cpp#L31-L48). Exercise all three planes before enabling
   the new transform.
3. **Static, privacy.** [OpenDirectory](../Backend/SceneVtkData.cpp#L103-L119) logs the full directory, which
   can include patient identifiers. Remove the path and log a safe failure category if needed. Capture logs on
   success and failure with a unique synthetic folder name and assert it is absent.

**Exit checks.** Match physical points for identity, translated and rotated inputs. Import an aligned mask,
reject a shifted one and leave the previous mask intact. Pick a landmark in each view, paint it and check the
same voxel, crop location and [3D surface placement](../Backend/Segmentation/LabelMeshBuilder.cpp#L68-L96). Test
a mixed-series folder separately. The current file list has no explicit series selection. Define how ambiguous
input is rejected before accepting it as a single volume.

## 2. Make study and mask replacement recoverable

1. **Static.** [OpenDicom](../UI/Adapters/SegmentationAdapter.cpp#L425-L459) clears readiness before loading.
   [CreateEmptyMask](../Backend/Segmentation/ManualSegmentationManager.cpp#L29-L34) clears surfaces and canal
   layers before allocation. Each
   [slice drops its old dataset](../Backend/Layering/AbstractSliceData.cpp#L65-L86) before the new pipeline
   succeeds. On [failure](../UI/Adapters/SegmentationAdapter.cpp#L483-L521) old GUI labels can remain while the
   scene is partially replaced and editing is disabled.

   **Decision.** Preserve study A on failure. Prepare B's reader, mask and initial slice data separately.
   Publish them together, with rollback for a failed view attachment. Reset labels and connections only on
   success. Measure peak memory while A and B coexist.
2. **Decision.** [Whole-CT inference](../UI/Adapters/DentalInferenceJob.cpp#L89-L101) passes
   `anatomyStage = false`. [The empty-result check](../UI/Adapters/DentalInferenceJob.cpp#L689-L705) covers the
   anatomy stage of the combined run. A standalone all-background mask can reach
   [destructive replacement](../UI/Adapters/SegmentationAdapter.cpp#L157-L171). Reject it before replacement
   unless clearing edits is an explicit product requirement. Preserve the
   [different handling of missing canals](../Backend/Segmentation/PulpSegmentation.cpp#L231-L271) in
   single-tooth and batch runs.
3. Separate [result decoding and geometry checks](../UI/Adapters/DentalInferenceJob.cpp#L573-L658) from process
   control. Extract preparation of the pending mask, labels and canal layers from the
   [adapter callback](../UI/Adapters/SegmentationAdapter.cpp#L19-L198) into testable backend functions alongside
   [MergeToothSeg](../Backend/Segmentation/MergeToothSeg.cpp). Recheck the source CT just before publication.
   Keep the [cancellation cutoff](../UI/Adapters/SegmentationAdapter.cpp#L38-L45) and GUI notifications in the
   adapter. Preserve the existing distinction between a rejected mask and a committed mask whose 3D mesh failed.

**Exit checks.** Edit A, open an invalid B, then inject failure on B's second view. Verify A's selection,
visibility, mask, surfaces and editing still work, `busy` clears and a valid retry succeeds. With synthetic
masks, exercise empty, unknown-label, wrong-grid, out-of-bounds crop, canceled and stale results. A failed mesh
rebuild after commit must leave the new mask editable and report the partial success.

## 3. Bound scene work and background lifetimes

1. **Risk.** [Queue](../UI/Adapters/SegmentationAdapter.cpp#L295-L308) guards the adapter.
   [The deferred open](../UI/Adapters/SegmentationAdapter.cpp#L439-L449) dereferences four items checked
   earlier. The render node [releases its user data](../Backend/ThirdParty/QQuickVtkItem.cpp#L95-L106)
   independently of the raw [scene](../Backend/SceneVtkItem.hpp#L52) and
   [slice](../Backend/Layering/AbstractSliceItem.hpp#L84) pointers. Recheck all targets at execution, invalidate
   render references on scene loss and reject obsolete requests. Report failed submission from
   [AsyncQueue](../UI/AsyncQueue.cpp#L5-L28) and handle allocation failure inside its `noexcept` boundary or
   remove that guarantee. Complete or cancel each request once on the GUI thread, including when a queue
   disappears.
2. **Risk.** [Slice changes](../Backend/Layering/AbstractSliceData.cpp#L219-L236) publish the number before two
   pipeline updates. [Render dispatch](../Backend/ThirdParty/QQuickVtkItem.cpp#L243-L251) invokes callbacks
   directly. Contain exceptions in application callbacks, including
   [watershed updates](../Backend/Overlay/BrushWatershedPipeline.cpp#L129-L134). Restore the last consistent
   view and queue a GUI error. Avoid modifying the vendored dispatcher.
3. **Risk.** [Job destruction](../UI/Adapters/DentalInferenceJob.cpp#L105-L128) can wait indefinitely for
   processes and join the I/O thread. Begin asynchronous cancellation while owners are alive. Bound process
   shutdown, handle termination failure and join before releasing shared state. No deadlock was reproduced.

**Exit checks.** Use a delayed test process. Cancel during input writing, execution and result reading. Close
the window or recreate a pane with a queued command. Verify no stale publication, duplicate completion, orphaned
process or permanently busy surviving window. Force an update error and verify the next slider action works.

## 4. Protect edits and define the adaptive brush footprint

1. **Risk.** [PaintSegment](../Backend/Segmentation/SegmentationMask.cpp#L239-L280) updates dirty labels and
   erases runs before a potentially allocating insertion. Allocation failure can leave a truncated run-length
   encoded row. Prepare the replacement and dirty-label changes before mutation. Reserve final capacity before
   acquiring iterators or build a temporary row and swap it. Measure the extra work per stroke.
2. **Static discrepancy, decision.** [Both adaptive brushes](../Backend/Overlay/BrushPaintContext.hpp#L46-L89)
   scan to radius `R` and pass `R + 5`. The
   [watershed region](../Backend/Overlay/BrushWatershedPipeline.cpp#L93-L108) halves this value and
   [rejects outside voxels](../Backend/Overlay/BrushWatershedPipeline.cpp#L158-L168). A
   [radius](../Gui/Ui/BrushSettings.qml#L55-L79) of 16 permits at most 10 voxels per side, and 32 permits 18.
   Define whether five voxels represent extra context per side. Pass an explicit half-width covering the brush
   and the agreed margin. A larger 3D region increases work.

**Exit checks.** Extend [mask tests](../Tests/LabelsTest.cpp#L290-L307) with split, merge, clipped span, no-op
and failed allocation cases. Require positive run lengths totaling the row width, distinct neighbors and
unchanged rows on failure. Test radii 5, 6, 16 and 32 at the center and edges in each projection. Check
candidate coverage separately from watershed acceptance. Keep erasing limited to the active label.

## 5. Align label notifications, rendering and QML

1. **Static.** [remove](../UI/Adapters/LabelListModel.cpp#L164-L199) emits `labelsChanged` while the deleted ID
   is still active. The [forwarded notification](../UI/Adapters/LabelListModel.hpp#L24-L30) can expose an empty
   `activeItem` before fallback. `replace` always emits `activeLabelChanged`. Set the final selection before
   notifying observers. Emit the ID signal only on an ID change. Still refresh changed details and scene
   metadata when the ID stays the same.
2. **Static and risk.** A [rename](../UI/Adapters/LabelListModel.cpp#L121-L132) triggers
   [SyncLabels](../UI/Adapters/SegmentationAdapter.cpp#L349-L357) and
   [full pixel copies](../Backend/Overlay/BrushPaintContext.cpp#L451-L469). A
   [selection](../Gui/Ui/SegmentationsBrowser.qml#L279-L304) updates
   [3D appearance](../UI/Adapters/SegmentationAdapter.cpp#L200-L217) but can leave
   [cursor color](../Backend/Overlay/PaintbrushInteractorStyle.cpp#L267-L279) stale until the next reload.
   Separate caption, selection and visibility updates. Update the cursor directly and consolidate duplicate
   slice refreshes during removal.
3. **Tool finding.** [Main.qml](../Gui/Ui/Main.qml#L39) shadows the inherited window property `active`. Rename
   the local map to `activeLabelDetails` and update its bindings. Review outer ID references in
   [LabelPicker](../Gui/Ui/LabelPicker.qml#L21-L41) and [ToolBar](../Gui/Ui/ToolBar.qml#L89-L99). Use bound
   components where delegates rely on the creation context and retain explicit required roles.

**Exit checks.** Record signal order and values inside observers. Cover active and inactive deletion, last-row
deletion, replacement with the same ID and a new caption, and
[group visibility](../Tests/LabelsTest.cpp#L65-L111). Switching A to B must update the cursor before painting.
Renaming must preserve pixels without rebuilding overlays. Exercise keyboard selection, dialogs, filtering and
pane expansion. Verify all four VTK items stay live and the window property warning disappears.

## 6. Move expensive work only after measuring it

**Static costs, unmeasured latency.** Commands run during Qt Quick synchronization. Establish Release baselines
on the same machine and synthetic volume. Record warm-up, sample count, p95 command duration, input-to-frame
latency, total operation time and peak resident memory. Change one path per experiment.

| Candidate | Smallest useful experiment | Guardrail |
| --- | --- | --- |
| [DICOM I/O](../UI/Adapters/SegmentationAdapter.cpp#L439-L500) and [CT snapshots](../UI/Adapters/SegmentationAdapter.cpp#L573-L590) | Prepare data in an isolated worker and publish briefly on the render thread. A 550 × 550 × 450 float buffer alone is about 519 MiB | Keep the ownership copy until a separately owned immutable buffer exists. Never lend a live VTK buffer to a worker |
| [Stroke completion](../UI/Adapters/SegmentationAdapter.cpp#L460-L476) and [mesh creation](../Backend/Segmentation/LabelMeshBuilder.cpp#L127-L175) | Time bounds scans, contouring and smoothing separately. If needed, coalesce obsolete rebuilds and publish only the current study and mask revision | Preserve [dirty-label filtering](../Backend/Segmentation/LabelRegistry.cpp#L37-L75). Keep actor updates on the render thread |
| [Resize](../Inference/Volume.cpp#L103-L143) copies the entire input | Profile a reusable working buffer at the [resampling call](../Inference/Main.cpp#L530). Retain original per-slice extrema for the anisotropic path | Run [numerical parity checks](../Tools/validate_dental_resampling.py) before accepting changes |

**Exit checks.** Compare against the same workload and report the memory/latency trade-off. Keep an optimization
only if its target metric improves beyond run-to-run variation and correctness checks still pass.

## 7. Reduce maintenance costs in small diffs

1. [Legacy slice commands](../Backend/Layering/AbstractSliceItem.cpp#L32-L40) access VTK directly and
   [GetMaxSliceNumber](../Backend/Layering/AbstractSliceItem.cpp#L79-L81) returns 500.
   [Legacy scene open handlers](../Backend/SceneVtkItem.cpp#L19-L44) bypass the adapter. No current QML callers
   were found for these paths. Check external consumers before deprecation. Route retained commands through the
   same validated queue and derive bounds from the loaded volume.
2. Share only the common slice extraction setup after stage 1. Preserve
   [sagittal camera orientation](../Backend/Layering/SagittalSliceData.cpp#L27). Remove the header-level
   [namespace directive](../Backend/LogDuration.h#L8) and add direct standard-library includes such as `<set>`
   in [LabelRegistry.hpp](../Backend/Segmentation/LabelRegistry.hpp#L22).
3. Format touched code separately. Resolve runtime type information for QML tooling before making new
   diagnostics a CI failure. Keep the existing warning categories enabled.

**Exit checks.** Build on Windows and macOS, load the packaged QML, verify first and last slices on volumes
below and above 500 slices, and compare diagnostics with the baseline. Avoid unrelated file churn.

## Audit scope and verification

The inventory covered 70 tracked C++ source/header files including five test files, 10 QML files and `Theme.js`.
Manual review focused on the call paths above. Vendored `Backend/ThirdParty` and `Backend/RLEImage` were
excluded from style counts. Their integration boundaries were inspected where relevant.

On Windows x64 with Qt 6.11.0, VTK 9.5 and ITK 5.4, the existing Release build completed and CTest passed
**2/2** (`segmentation-labels`, `toothseg-import`). The
[viewer smoke test](../Tests/ViewerSmokeTest.hpp#L88-L157) exited 0 on 450 synthetic slices, including slider
movement and pixel checks. The commands below use the configured build tree and a temporary directory populated
by [write_series](../Tests/MakeDicomSeries.py#L11-L42).

```powershell
cmake --build out/ci --config Release --target SegmentationLabelsTest ToothSegImportTest DentalResampleProbe --parallel 4
cmake --build out/ci --config Release --target Segmentation --parallel 4
ctest --test-dir out/ci -C Release --output-on-failure --no-tests=error --timeout 120
out/ci/Segmentation.exe --smoke-test $series
```

The geometry finding used an existing local probe and synthetic fixtures outside version control. These commands
produced the observations in stage 1. A clean checkout needs the proposed regression test to reproduce them.

```powershell
cmake --build out/web-geometry-probe/build --config Release --target GeometryProbe
out/web-geometry-probe/build/Release/GeometryProbe.exe out/web-geometry-probe/case1
out/web-geometry-probe/build/Release/GeometryProbe.exe out/web-geometry-probe/case2
```

| Per-file check | Observed baseline |
| --- | --- |
| `clang-format --dry-run --Werror $file` (19.1.5) | 12 of 70 differed, including two tests |
| `qmlformat $file` (6.11.0), comparing normalized line endings | 5 of 10 differed (`AppButton`, `Main`, `NoticeDialog`, `SegmentationsBrowser`, `ToolBar`) |
| `qmllint --resource resources.qrc $file` (6.11.0) | All exited 0 with 143 warnings. Runtime registration of `Vtk` limits type resolution. Count independent causes before assigning fixes |

**Limits.** No macOS run, real scans, model weights, CUDA execution, cancellation stress, fault injection or
performance benchmarks. The resampling probe built. Numerical comparison was unavailable because the selected
Python environment lacked `nnunetv2`. The proposed exit checks are future work.
