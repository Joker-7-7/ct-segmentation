# Writing and generating code for ct-segmentation

Write all project rules and guides in English.
Before changing C++ or QML, read the [coding guidelines](docs/coding-rules.md).
Apply them to the code you touch, including generated code.

## Before editing

1. Define the expected outcome and the behavior to preserve. For a bug fix, identify the root cause and a way to reproduce the failure.
2. Find the closest existing implementation, its callers, and its tests. For changes to the C++ and QML interface, check both sides, including type registration in `Backend/Main.cpp` and resources in `resources.qrc`.
3. Check API signatures and availability against the headers and `CMakeLists.txt`. The project uses C++17 and Qt 6. Account for both Windows and macOS.

[CheckLabelGroups](Tests/LabelsTest.cpp) illustrates a testable acceptance criterion. If one label is hidden and another is visible,
hiding the group must leave both hidden and emit `labelsChanged` once. Repeating the command must emit no further signal.

## While generating code

- Keep the diff small and complete. Reuse existing types and components. Avoid unrelated API renames and justify any new dependency.
- For deferred work, identify the data owner, the thread that runs the callback, and what happens on cancellation, window closure, or a change of CT volume.
- If an error appears in the output of `moc` or `rcc`, fix the inputs. Do not edit build artifacts in `out/` by hand.
- Keep unrelated changes, patient scans, model weights, and machine-specific paths out of the patch.

## Before finishing

- Review the actual diff, including new files. Compare the behavior with the request and use the verification table in the guide to select relevant checks.
- When behavior changes, add or update a test for the observable outcome. If only manual verification is feasible, record the steps and expected result.
- Report what changed, which checks passed, what remains unverified, and any residual risks. Distinguish observed results from assumptions.
