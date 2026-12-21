#requires -Version 7.4
param([Parameter(Mandatory)] [string] $Root)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
. "$PSScriptRoot/windows-download.ps1"

New-Item -ItemType Directory -Path $Root | Out-Null
python -m pip install --target "$Root/python" pydicom==3.0.1

# Extract only the two x64 Mesa DLLs for the GPU-less test runner.
Install-Archive 'https://github.com/pal1000/mesa-dist-win/releases/download/26.3.2/mesa3d-26.3.2-release-msvc.7z' `
    'c84f03ab5732298821e9d72c9d459f5301a1f1a98ce9a195f0e5fabfc8056d08' "$Root/mesa" `
    'x64/opengl32.dll', 'x64/libgallium_wgl.dll'
