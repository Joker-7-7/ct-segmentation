#requires -Version 7.4
param([Parameter(Mandatory)] [string] $Root)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
. "$PSScriptRoot/windows-download.ps1"

# Only the Boost headers are needed for Signals2.
Install-Archive 'https://archives.boost.io/release/1.90.0/source/boost_1_90_0.zip' `
    'bdc79f179d1a4a60c10fe764172946d0eeafad65e576a8703c4d89d49949973c' "$Root/boost" `
    'boost_1_90_0/boost', 'boost_1_90_0/LICENSE_1_0.txt'

Install-Archive 'https://github.com/microsoft/onnxruntime/releases/download/v1.20.1/onnxruntime-win-x64-1.20.1.zip' `
    '78d447051e48bd2e1e778bba378bec4ece11191c9e538cf7b2c4a4565e8f5581' "$Root/ort"
Install-Archive 'https://github.com/MIC-DKFZ/ToothSeg/archive/b29d1017fa124f89645fa56f98649e3f3f43bdb0.tar.gz' `
    '0ae3fdf38f96ca4cb699ca6ddcd20ee12818dc4becbc4f68f8345f99d04b7184' "$Root/ToothSeg"

$qtLicenses = "https://raw.githubusercontent.com/qt/qtbase/v$env:QT_VERSION/LICENSES"
Get-VerifiedFile "$qtLicenses/LGPL-3.0-only.txt" `
    'da7eabb7bafdf7d3ae5e9f223aa5bdc1eece45ac569dc21b3b037520b4464768' "$Root/LGPL-3.0-only.txt"
Get-VerifiedFile "$qtLicenses/GPL-3.0-only.txt" `
    '8ceb4b9ee5adedde47b31e975c1d90c73ad27b6b165a1dcd80c7c545eb65b903' "$Root/GPL-3.0-only.txt"
