# C++ and QML coding guidelines for ct-segmentation

Use this guide when writing, generating, or reviewing code. [AGENTS.md](../AGENTS.md) describes the workflow for coding agents.

**Required rules** protect data integrity, object lifetimes, and public APIs.
**Style conventions** apply to new code. When extending an existing type, follow its naming and formatting.
Keep bulk reformatting and unrelated API migrations out of functional changes.

This guide adapts `coding-rules.md`, `conventions.md`, and the rendering guidelines from `dentomatic-viewer-v2/docs`.
The module boundaries, QML registration process, and build commands below are specific to ct-segmentation.

## Where changes belong

| Task | Where to look | Responsibility |
|---|---|---|
| Configure startup or register a type | [Backend/Main.cpp](../Backend/Main.cpp) | Create the application, register types, and load QML |
| Display state or handle input | [Gui/Ui](../Gui/Ui) | Bindings, navigation, dialogs, and local view state |
| Validate a command or update a model | [UI/Adapters](../UI/Adapters) | The QML interface, operation lifecycle, and communication between threads |
| Edit masks, labels, or brushes | [Segmentation](../Backend/Segmentation), [Overlay](../Backend/Overlay) | Editing and merge rules that can be tested without a window |
| Update slices or the 3D view | [Layering](../Backend/Layering), [LabelRegistry](../Backend/Segmentation/LabelRegistry.hpp) | Projections, actors, and scene state |
| Change model inference | [Inference](../Inference), [Tools](../Tools) | Computation in a separate executable or Python process launched by [DentalInferenceJob](../UI/Adapters/DentalInferenceJob.hpp) |

When importing a ToothSeg mask, QML asks for confirmation, the adapter checks the operation state,
and [MergeToothSeg](../Backend/Segmentation/MergeToothSeg.cpp) preserves manually labeled voxels where the masks overlap.
Keep this rule out of the button handler. [Separate computation from presentation](https://doc.qt.io/qt-6/qtquick-bestpractices.html)
so the algorithm can be tested without loading QML.

## Default style

- Write identifiers and code comments in English. Specify units and coordinate systems where ambiguity is possible.
  Document non-obvious preconditions, ownership, and the state after failure in the header.
- [EditorConfig](../.editorconfig) specifies UTF-8 and four-space indentation for C++ and QML.
  Follow [.clang-format](../.clang-format) for C++. Keep lines within 100 columns. Put the opening brace of a function
  or control statement on its own line. Use braces even for a single statement. Write `T* ptr` and `const T& value`.
  Follow [.qmlformat.ini](../.qmlformat.ini) for QML. Preserve import and attribute order when formatting.
- In a `.cpp` file, include its own header first. Group the remaining headers by project, Qt, VTK/ITK/Boost, and standard library.
  Keep [headers self-contained](https://google.github.io/styleguide/cppguide.html#Self_contained_Headers).
  Use `#pragma once`, include direct dependencies, and use forward declarations where an incomplete type suffices.
  Keep `using namespace` out of headers. Put helpers used by only one `.cpp` file in an unnamed namespace.

| Identifier | Convention | Examples |
|---|---|---|
| Types, new files, QML components | PascalCase with `.hpp`, `.cpp`, or `.qml` for files | `LabelListModel.hpp`, `BrushSettings.qml` |
| Named constants and enumerators | PascalCase | `ClassCount`, `VisibilityRole` |
| Algorithm functions in Backend and Inference | PascalCase | `MergeToothSeg`, `Resize` |
| Qt model methods, properties, signals, and QML IDs | camelCase | `setVisible`, `brushRadius`, `brushChanged`, `root` |
| Local variables, parameters, and public struct fields | camelCase | `toothClass`, `isVisible` |
| Private data members | camelCase with a trailing underscore | `activeLabel_`, `items_` |

QML calls `OpenDicom` and `RunToothSeg` on `SegmentationAdapter`. Keep PascalCase for this group of commands.
Use camelCase by default for new Qt APIs. Overrides inherit their names from the base class.

## C++17

[CMakeLists.txt](../CMakeLists.txt) requires C++17 with compiler extensions disabled.
Check the library versions used by [Windows and macOS CI](../.github/workflows/test.yml).
Avoid facilities from later standards such as `std::span`, `std::jthread`, and [`std::expected`](https://en.cppreference.com/w/cpp/utility/expected.html).

### Required rules

1. Use RAII. Store a resource with a single owner by value or in a `std::unique_ptr`.
   For `std::shared_ptr`, identify the independent owners and check for cycles. Borrow through `T&` or, if null is valid, `T*`.
   Check which operations invalidate iterators, references, and `std::string_view` instances.
2. Never give a parented `QObject` a second owner that can delete it independently.
   Use [QPointer](https://doc.qt.io/qt-6/qpointer.html) to observe an externally owned object on its own thread.
   When returning a `QObject*` from a method called by QML, check the [engine's ownership rules](https://doc.qt.io/qt-6/qtqml-cppintegration-data.html#data-ownership).
   For VTK, use `vtkNew<T>` for local construction and [vtkSmartPointer](https://vtk.org/doc/nightly/html/classvtkSmartPointer.html) to retain a reference.
   For ITK, use `T::Pointer` or `T::ConstPointer`. Reference counting does not protect data from concurrent writes.
3. Check ranges before indexing or narrowing a value. Before multiplying volume dimensions, check that both the element count
   and byte count fit their destination types. Validate external input in Release builds too. Reserve `Q_ASSERT` for internal invariants.
4. Follow the caller's error contract. An empty `std::optional<T>` suffices when only the absence of a value matters.
   If the reason matters, preserve it until the operation reports its outcome. Catch exceptions before they escape
   a [Qt slot](https://doc.qt.io/qt-6/exceptionsafety.html), render callback, or thread entry point.
   Report each failure once, release resources, and restore command availability. Keep patient data out of logs and test fixtures.

### API design preferences

- Follow the Rule of Zero. Mark overrides with `override` and single-argument constructors with `explicit` unless implicit conversion is intentional.
  Use `const` for read-only operations, `[[nodiscard]]` for results callers should check, and `noexcept` when the guarantee holds.
- Pass cheap-to-copy inputs by value and large read-only objects by `const&`. Use `std::move` to transfer ownership
  from a named variable to a callee. When returning a local object of the return type, write `return result;` to allow copy elision.
  Prefer `enum class` for mutually exclusive modes over a set of `bool` flags.
- Measure optimizations in Release builds using the same workload before and after the change. For volume processing,
  compare elapsed time and peak memory. For interactive changes, measure frame latency, mesh rebuilds, and binding reevaluations.
  Use the [QML Profiler](https://doc.qt.io/qt-6/qtquick-performance.html) for QML.

These recommendations draw on the [C++ Core Guidelines](https://isocpp.github.io/CppCoreGuidelines/CppCoreGuidelines),
especially C.20, F.6, F.16, F.48, F.53, R.20–21, CP.20, CP.22, and Per.6.

## Threads and scene data

For every deferred operation, **identify the execution thread and the lifetime of each capture**.

| Context | Responsibilities |
|---|---|
| GUI thread | Read and update QML, `QQuickItem`, and [LabelListModel](../UI/Adapters/LabelListModel.hpp). Copy the command parameters and enqueue the command |
| Qt Quick rendering | Access VTK scene objects, [ManualSegmentationManager](../Backend/Segmentation/ManualSegmentationManager.hpp), and the active mask in `initializeVTK` and scene commands |
| Background thread or process | Run lengthy I/O and inference on an isolated snapshot or temporary files. Return results to the owner |

In the adapter, submit GUI commands to the scene through [SegmentationAdapter::Queue](../UI/Adapters/SegmentationAdapter.cpp)
and [AsyncQueue](../UI/AsyncQueue.cpp). The local [QQuickVtkItem](../Backend/ThirdParty/QQuickVtkItem.cpp) implementation
drains the `dispatch_async` queue inside `updatePaintNode` while the [GUI thread waits for synchronization](https://doc.qt.io/qt-6/qtquick-visualcanvas-scenegraph.html).
Keep commands short. Never wait for a GUI response inside a command. Run lengthy computations elsewhere.

- Capture parameters by value or move them into the callback. Copying a pointer to a mutable buffer still shares the data.
  When capturing `this`, ensure that destroying the owner prevents late calls. Provide a context object for lambdas passed
  to [connect](https://doc.qt.io/qt-6/signalsandslots.html) and check the lifetime of every other capture separately.
- Return results through the [receiver thread's event queue](https://doc.qt.io/qt-6/threads-qobject.html)
  using a signal or `QMetaObject::invokeMethod` with `Qt::QueuedConnection`.
- Manage locks with `std::lock_guard` or `std::scoped_lock`. Release them before `emit` or calls to external code.
  Finish background operations before destroying their data. Arrange for `std::thread::join()` without creating a circular wait with the GUI thread.

### Applying a mask

1. Verify that the source CT is still active. Discard stale or canceled results. Compare the image region, spacing, origin,
   and direction. For a crop, check its position and bounds in the CT grid. Account for file format tolerances when reading,
   as in [loadResult](../UI/Adapters/DentalInferenceJob.cpp).
2. Keep the [label ID, tooth class, and canal association](../Backend/Segmentation/LabelMetaData.hpp) distinct.
   Voxel value `0` means background. Never infer a tooth class from the row order, label name, or color.
3. Prepare the replacement mask and metadata separately. Preserve the previous segmentation if preparation fails.
   If 3D surface generation fails after applying the mask, report that failure separately and tell the user the mask has changed.

## Qt and QML

### Required contracts

- Register new C++ types for the `Vtk 1.0` import in [Backend/Main.cpp](../Backend/Main.cpp) before loading QML.
  For types whose instances the adapter provides, use `qmlRegisterUncreatableType` to expose the type without allowing QML to instantiate it.
  Add QML files, JavaScript files, and icons to [resources.qrc](../resources.qrc) with unique aliases under `/Gui`. Check filename case.
- In `Q_INVOKABLE` methods, validate arguments and operation state before changing data. Disabling a button in QML still allows other callers to invoke the method.
- For mutable [C++ properties used in bindings](https://doc.qt.io/qt-6/qtqml-cppintegration-exposecppattributes.html),
  declare `Q_PROPERTY` with `NOTIFY`. Normalize the input and compare it with the current value. Update state and emit the signal
  only when the value changes. Reserve `CONSTANT` for properties whose value never changes. For example, the `labels` pointer
  stays constant even as the model's rows change.
- When inserting or removing [model rows](https://doc.qt.io/qt-6/qabstractitemmodel.html), change storage between
  `beginInsertRows` and `endInsertRows` or between `beginRemoveRows` and `endRemoveRows`.
  For edits, report the affected range and roles via `dataChanged`. Reserve a model reset for full replacement.
  When changing a role, check both [roleNames()](../UI/Adapters/LabelListModel.cpp) and the [delegate](../Gui/Ui/SegmentationsBrowser.qml).
  Select labels by `colorIndex`. A label's row can change when a neighboring row is removed.
- Give each piece of state one owner. Keep [bindings](https://doc.qt.io/qt-6/qtqml-syntax-propertybinding.html) free of side effects.
  Assigning a static value from JavaScript removes the binding. Send commands from user interaction handlers.
  Never rely on binding evaluation order.
- A [Qt Quick layout](https://doc.qt.io/qt-6/qtquicklayouts-overview.html) controls the geometry of its direct children.
  Use `Layout.*` and implicit sizes. Avoid competing assignments to `anchors`, `x`, `y`, `width`, or `height` on those children.

### Component style

- Follow [Qt's QML coding conventions](https://doc.qt.io/qt-6/qml-codingconventions.html). In new components, put `id` first,
  followed by property declarations, signals, functions, property assignments, and child objects.
  Qualify references to properties of other objects with their IDs.
- Pass dependencies through typed `required property` declarations. Mark computed properties `readonly`.
  Explicitly declare the roles used by [delegates](https://doc.qt.io/qt-6/qtquick-modelviewsdata-modelview.html).
  With [`pragma ComponentBehavior: Bound`](https://doc.qt.io/qt-6/qtqml-documents-structure.html), also declare `index` and `modelData`
  as required properties when needed. Reserve `var` for genuinely dynamic data. Prefer `const` and `let` in JavaScript.
- Reuse [AppButton](../Gui/Ui/AppButton.qml), [TrackSlider](../Gui/Ui/TrackSlider.qml), and [Theme.js](../Gui/Ui/Theme.js).
  Use `qsTr()` with placeholders for user-facing text. Give icon-only buttons a meaningful text label.
  Check focus, keyboard navigation, and long labels.

### Example of a brush radius change

In [BrushSettings.qml](../Gui/Ui/BrushSettings.qml), the slider and spin box read the same adapter property.
Here, `root.segmentation` refers to the adapter supplied by the parent.

```qml
SpinBox {
    from: 1
    to: 32
    value: root.segmentation.brushRadius
    onValueModified: root.segmentation.brushRadius = value
}
```

[SpinBox.valueModified](https://doc.qt.io/qt-6/qml-qtquick-controls-spinbox.html#valueModified-signal)
corresponds to user input. An update from C++ should not send a command back to the adapter.
The setter in [SegmentationAdapter.cpp](../UI/Adapters/SegmentationAdapter.cpp) enforces the same range for every input source.

```cpp
void SegmentationAdapter::setBrushRadius(int value)
{
    value = std::clamp(value, 1, 32);
    if (value == brushRadius_)
    {
        return;
    }
    brushRadius_ = value;
    emit brushChanged();
    ApplyBrush();
}
```

To check this behavior, set the radius to 32 and then pass 33 to the setter. The radius should stay at 32
without another `brushChanged` signal or render command. Changing the radius with the mouse wheel should update both controls.

## Building and verifying a change

Add dependencies to the relevant CMake target with `PRIVATE` by default. After adding source files under `UI/`,
rerun CMake configuration and check the explicit source lists for test targets.
Skip directories listed in [.clang-format-ignore](../.clang-format-ignore) when formatting.

| Changed area | What to verify |
|---|---|
| Labels, brushes, visibility, or meshes | Run [segmentation-labels](../Tests/LabelsTest.cpp). Check mask boundaries, active label removal, repeated commands, and update counts |
| Mask loading or merging | Run [toothseg-import](../Tests/ToothSegImportTest.cpp). Check incompatible geometry, an unknown class, and overlap with manual labels |
| Project files or standalone export | Run [segmentation-project](../Tests/SegmentationProjectTest.cpp) and [segmentation-export](../Tests/SegmentationExportTest.cpp). Check physical coordinates, overlapping layers, selection, cancellation and existing files |
| Background operations | Check startup failure, cancellation, retry, and late responses. With tests and native inference enabled, run [DentalJobTest](../Tests/DentalJobTest.cpp) separately with an input volume, model directory, and reference mask |
| QML or a C++ API exposed to QML | Open the affected component. Check bindings after C++ updates, user input, disabled actions, and QML engine diagnostics |
| Slice rendering | In a test build, run `Segmentation --smoke-test <series-directory>` with a series from [MakeDicomSeries.py](../Tests/MakeDicomSeries.py). The [smoke test](../Tests/ViewerSmokeTest.hpp) expects a specific gradient |

Derive expected results from the requirements or an independently worked example. Reproduce a regression before fixing it when possible.
Add tests for new behavior alongside the closest related tests in `Tests/`.

The following commands assume a configured build directory with the [required dependencies](../README.md#building-from-source).
Run them from the repository root and replace `out/ci` with your build directory.

```sh
cmake -S . -B out/ci -DCMAKE_BUILD_TYPE=Release -DSEGMENTATION_BUILD_TESTS=ON
cmake --build out/ci --config Release
ctest --test-dir out/ci -C Release --output-on-failure --no-tests=error --timeout 120
```

The project registers `segmentation-labels`, `toothseg-import`, `dicom-geometry`, `segmentation-project` and `segmentation-export`
with [CTest](https://cmake.org/cmake/help/v3.20/manual/ctest.1.html).
Tests that use models need a separate environment. See the [README](../README.md#tests).

For style checks, substitute the files you changed. These commands leave the source files untouched.

```sh
clang-format --dry-run --Werror Backend/Segmentation/MergeToothSeg.hpp
qmlformat Gui/Ui/BrushSettings.qml
qmllint --resource resources.qrc Gui/Ui/BrushSettings.qml
git diff --check
```

[qmlformat](https://doc.qt.io/qt-6/qtqml-tooling-qmlformat.html) writes formatted output to stdout. Compare it with the source.
[qmllint](https://doc.qt.io/qt-6/qtqml-tooling-qmllint.html) needs type information. Because the application registers `Vtk`
at runtime, the tool may report `[import]` and `[unresolved-type]` warnings even when it exits with code zero.
Compare diagnostics before and after the change and verify that the application loads the QML.
Keep warnings enabled across the project.
