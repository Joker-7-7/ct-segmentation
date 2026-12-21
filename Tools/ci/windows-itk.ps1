#requires -Version 7.4
param([Parameter(Mandatory)] [string] $Root)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
. "$PSScriptRoot/windows-download.ps1"

# ITKVtkGlue embeds VTK_DIR directly in a CMake string.
$Root = $Root.Replace('\', '/')
$work = "$Root-src"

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
New-Item -ItemType Directory -Force -Path "$Root/itk" | Out-Null
Copy-Item "$work/itk/LICENSE", "$work/itk/NOTICE" "$Root/itk"
