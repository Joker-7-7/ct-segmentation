#requires -Version 7.4
param([Parameter(Mandatory)] [string] $Root)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

New-Item -ItemType Directory -Path $Root | Out-Null
python -m pip install --target "$Root/python" pydicom==3.0.1

# The Windows runner has no GPU. Keep Mesa out of the distributed archive.
$archive = "$Root.7z"
curl.exe --fail --silent --show-error --location --retry 3 --retry-all-errors `
    'https://github.com/pal1000/mesa-dist-win/releases/download/26.3.2/mesa3d-26.3.2-release-msvc.7z' -o $archive
if ((Get-FileHash $archive).Hash -ne 'c84f03ab5732298821e9d72c9d459f5301a1f1a98ce9a195f0e5fabfc8056d08') {
    throw 'SHA-256 mismatch for Mesa'
}
tar -xf $archive -C $Root --strip-components=1 x64/opengl32.dll x64/libgallium_wgl.dll
