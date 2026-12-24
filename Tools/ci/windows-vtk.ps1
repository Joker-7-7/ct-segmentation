#requires -Version 7.4
param([Parameter(Mandatory)] [string] $Root)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
. "$PSScriptRoot/windows-download.ps1"

# ITKVtkGlue embeds VTK_DIR directly in a CMake string.
$Root = $Root.Replace('\', '/')
$work = "$Root-src"

# Use the vtk-dicom revision from VTK 9.5.2's Remote/vtkDICOM.remote.cmake.
Install-Archive 'https://github.com/Kitware/VTK/archive/7c0494a68bff379d32d6b1fbaa3d10d27a73af54.tar.gz' `
    '9d9da792c22ca815dc4b363a547c36a1fef0c9d64fea17bd5f69c222f49f08be' "$work/vtk"
Install-Archive 'https://github.com/dgobbi/vtk-dicom/archive/d29a996ab2a49375a59cef5e381c1c25185ffa50.tar.gz' `
    '11526c861cc7778462ec1107b0457d3255f7ff00a0c46d98bd54000901659a2d' "$work/vtk/Remote/vtkDICOM"
$vtkModules = @(
    'DICOM', 'GUISupportQt', 'InteractionImage', 'InteractionStyle',
    'InteractionWidgets', 'IOImage', 'IOGeometry', 'IOPLY', 'ImagingColor', 'ImagingSources', 'ImagingStencil', 'ImagingGeneral',
    'RenderingAnnotation', 'RenderingFreeType', 'RenderingImage', 'RenderingOpenGL2',
    'RenderingVolumeOpenGL2', 'CommonComputationalGeometry'
)
$vtkOptions = $vtkModules | ForEach-Object { "-DVTK_MODULE_ENABLE_VTK_${_}=YES" }
cmake -S "$work/vtk" -B "$work/v" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$Root/vtk" `
    -DBUILD_SHARED_LIBS=ON -DVTK_BUILD_TESTING=OFF -DVTK_ENABLE_REMOTE_MODULES=ON `
    -DVTK_ENABLE_WRAPPING=OFF -DVTK_QT_VERSION=6 `
    -DVTK_GROUP_ENABLE_StandAlone=DONT_WANT -DVTK_GROUP_ENABLE_Rendering=DONT_WANT @vtkOptions
New-Item -ItemType Directory -Force -Path "$Root/vtk" | Out-Null
Copy-Item "$work/vtk/Copyright.txt" "$Root/vtk/Copyright.txt"
Copy-Item "$work/vtk/Remote/vtkDICOM/Copyright.txt" "$Root/vtk/vtkDICOM.txt"
