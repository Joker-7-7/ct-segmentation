#requires -Version 7.4
param([Parameter(Mandatory)] [string] $Sdk)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

# Always start with empty directories. Never archive the build tree or LocalAssets.
$stage = 'out/package'
$dist = 'out/dist'
New-Item -ItemType Directory -Path $stage, $dist | Out-Null
Copy-Item 'out/ci/Segmentation.exe', 'out/ci/DentalInference.exe', 'out/ci/onnxruntime.dll', 'LICENSE' $stage
Copy-Item -Recurse 'out/ci/Assets', 'out/ci/toothseg-source' $stage

# The SDK has Release-only VTK DLLs and static ITK. VTK uses Qt OpenGL widgets.
Copy-Item "$Sdk/vtk/bin/*.dll" $stage
windeployqt --release --qmldir Gui/Ui --compiler-runtime --no-translations --no-opengl-sw `
    --openglwidgets --svg "$stage/Segmentation.exe"

$licenses = "$stage/licenses"
New-Item -ItemType Directory -Path $licenses | Out-Null
Copy-Item -Recurse "$Sdk/vtk/share/licenses/VTK" $licenses
Copy-Item "$Sdk/vtk/Copyright.txt", "$Sdk/vtk/vtkDICOM.txt" "$licenses/VTK"
Copy-Item "$Sdk/boost/LICENSE_1_0.txt" "$licenses/Boost.txt"
Copy-Item "$Sdk/itk/LICENSE" "$licenses/ITK.txt"
Copy-Item "$Sdk/itk/NOTICE" "$licenses/ITK-NOTICE.txt"
Copy-Item "$Sdk/ort/LICENSE" "$licenses/ONNX-Runtime.txt"
Copy-Item "$Sdk/ort/ThirdPartyNotices.txt" "$licenses/ONNX-Runtime-ThirdPartyNotices.txt"
Copy-Item "$Sdk/LGPL-3.0-only.txt", "$Sdk/GPL-3.0-only.txt" $licenses

foreach ($file in @(
    'vtkDICOM-9.5.dll', 'vtkGUISupportQt-9.5.dll', 'Qt6OpenGLWidgets.dll',
    'platforms/qwindows.dll', 'imageformats/qsvg.dll', 'qml/QtQuick/Controls/Basic/qmldir',
    'qml/QtQuick/Dialogs/qmldir', 'toothseg-source/toothseg/datasets/toothfairy2/fdi_pair_distrs.json',
    'toothseg-source/scripts/toothseg_worker.py', 'toothseg-source/scripts/toothseg_bootstrap.py',
    'toothseg-source/scripts/toothseg_inference.py', 'toothseg-source/scripts/pulp_inference.py',
    'toothseg-source/scripts/EndoPlanner-LICENSE'
)) {
    if (-not (Test-Path -LiteralPath "$stage/$file" -PathType Leaf)) {
        throw "Missing runtime file: $file"
    }
}

$name = 'ct-segmentation-windows-x64.zip'
[IO.Compression.ZipFile]::CreateFromDirectory((Resolve-Path $stage).Path, "$PWD/$dist/$name")
$hash = (Get-FileHash "$dist/$name").Hash.ToLowerInvariant()
Set-Content "$dist/$name.sha256" "$hash  $name`n" -NoNewline -Encoding ascii
