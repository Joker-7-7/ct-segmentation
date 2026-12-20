#requires -Version 7.4
param([Parameter(Mandatory)] [string] $Root)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

# ITKVtkGlue embeds VTK_DIR directly in a CMake string.
$Root = $Root.Replace('\', '/')

# Cache the installed SDKs only. Keep source and object paths short for MSVC.
$work = "$Root-src"
New-Item -ItemType Directory -Path $work | Out-Null

function Get-VerifiedFile($Url, $Sha256, $Path) {
    curl.exe --fail --silent --show-error --location --retry 3 --retry-all-errors $Url -o $Path
    if ((Get-FileHash $Path).Hash -ne $Sha256) {
        throw "SHA-256 mismatch for $Url"
    }
}

function Install-Archive($Url, $Sha256, $Destination, [string[]] $Files = @()) {
    $archive = Join-Path $work (Split-Path $Url -Leaf)
    Get-VerifiedFile $Url $Sha256 $archive
    New-Item -ItemType Directory -Path $Destination | Out-Null
    tar -xf $archive -C $Destination --strip-components=1 @Files
}

# Only the Boost headers are needed for Signals2.
Install-Archive 'https://archives.boost.io/release/1.90.0/source/boost_1_90_0.tar.bz2' `
    '49551aff3b22cbc5c5a9ed3dbc92f0e23ea50a0f7325b0d198b705e8ee3fc305' "$Root/boost" `
    'boost_1_90_0/boost', 'boost_1_90_0/LICENSE_1_0.txt'

Install-Archive 'https://github.com/microsoft/onnxruntime/releases/download/v1.20.1/onnxruntime-win-x64-1.20.1.zip' `
    '78d447051e48bd2e1e778bba378bec4ece11191c9e538cf7b2c4a4565e8f5581' "$Root/ort"
Install-Archive 'https://github.com/MIC-DKFZ/ToothSeg/archive/b29d1017fa124f89645fa56f98649e3f3f43bdb0.tar.gz' `
    '0ae3fdf38f96ca4cb699ca6ddcd20ee12818dc4becbc4f68f8345f99d04b7184' "$Root/ToothSeg"

# Use the vtk-dicom revision from VTK 9.5.2's Remote/vtkDICOM.remote.cmake.
Install-Archive 'https://github.com/Kitware/VTK/archive/7c0494a68bff379d32d6b1fbaa3d10d27a73af54.tar.gz' `
    '9d9da792c22ca815dc4b363a547c36a1fef0c9d64fea17bd5f69c222f49f08be' "$work/vtk"
Install-Archive 'https://github.com/dgobbi/vtk-dicom/archive/d29a996ab2a49375a59cef5e381c1c25185ffa50.tar.gz' `
    '11526c861cc7778462ec1107b0457d3255f7ff00a0c46d98bd54000901659a2d' "$work/vtk/Remote/vtkDICOM"
$vtkModules = @(
    'DICOM', 'GUISupportQt', 'InteractionImage', 'InteractionStyle',
    'InteractionWidgets', 'IOImage', 'ImagingColor', 'ImagingSources', 'ImagingStencil', 'ImagingGeneral',
    'RenderingAnnotation', 'RenderingFreeType', 'RenderingImage', 'RenderingOpenGL2',
    'RenderingVolumeOpenGL2', 'CommonComputationalGeometry'
)
$vtkOptions = $vtkModules | ForEach-Object { "-DVTK_MODULE_ENABLE_VTK_${_}=YES" }
cmake -S "$work/vtk" -B "$work/v" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$Root/vtk" `
    -DBUILD_SHARED_LIBS=ON -DVTK_BUILD_TESTING=OFF -DVTK_ENABLE_REMOTE_MODULES=ON `
    -DVTK_ENABLE_WRAPPING=OFF -DVTK_QT_VERSION=6 `
    -DVTK_GROUP_ENABLE_StandAlone=DONT_WANT -DVTK_GROUP_ENABLE_Rendering=DONT_WANT @vtkOptions
cmake --build "$work/v" --target install
Copy-Item "$work/vtk/Copyright.txt" "$Root/vtk/Copyright.txt"
Copy-Item "$work/vtk/Remote/vtkDICOM/Copyright.txt" "$Root/vtk/vtkDICOM.txt"

# ITK 5.4.0. VtkGlue is excluded from ITK's default module set.
Install-Archive 'https://github.com/InsightSoftwareConsortium/ITK/archive/311b7060ef39e371f3cd209ec135284ff5fde735.tar.gz' `
    '32f55ec554e0a3c71d0fa110cc3d6d8b07141b29d9f8273d17d0b548acf0d037' "$work/itk"
$itkModules = @(
    'VtkGlue', 'IOGDCM', 'IONIFTI', 'AnisotropicSmoothing', 'ConnectedComponents',
    'DistanceMap', 'ImageGradient', 'ImageGrid', 'ImageIntensity', 'ImageStatistics',
    'Thresholding', 'Watersheds'
)
$itkOptions = $itkModules | ForEach-Object { "-DModule_ITK${_}=ON" }
cmake -S "$work/itk" -B "$work/i" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$Root/itk" `
    -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF -DITK_BUILD_DEFAULT_MODULES=OFF `
    "-DVTK_DIR:PATH=$Root/vtk/lib/cmake/vtk-9.5" @itkOptions
cmake --build "$work/i" --target install
Copy-Item "$work/itk/LICENSE", "$work/itk/NOTICE" "$Root/itk"

$qtLicenses = "https://raw.githubusercontent.com/qt/qtbase/v$env:QT_VERSION/LICENSES"
Get-VerifiedFile "$qtLicenses/LGPL-3.0-only.txt" `
    'da7eabb7bafdf7d3ae5e9f223aa5bdc1eece45ac569dc21b3b037520b4464768' "$Root/LGPL-3.0-only.txt"
Get-VerifiedFile "$qtLicenses/GPL-3.0-only.txt" `
    '8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903' "$Root/GPL-3.0-only.txt"
