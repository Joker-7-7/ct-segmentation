function Get-VerifiedFile($Url, $Sha256, $Path) {
    if ((Test-Path -LiteralPath $Path) -and (Get-FileHash -LiteralPath $Path).Hash -eq $Sha256) {
        return
    }
    Write-Host "Downloading $Url"
    curl.exe --fail --silent --show-error --location --connect-timeout 20 --max-time 240 `
        --speed-limit 1024 --speed-time 45 --retry 2 --retry-max-time 300 --retry-all-errors $Url -o $Path
    if ((Get-FileHash -LiteralPath $Path).Hash -ne $Sha256) {
        throw "SHA-256 mismatch for $Url"
    }
}

function Install-Archive($Url, $Sha256, $Destination, [string[]] $Files = @()) {
    $temp = $env:RUNNER_TEMP ?? [IO.Path]::GetTempPath()
    $archive = Join-Path $temp (Split-Path $Url -Leaf)
    Get-VerifiedFile $Url $Sha256 $archive
    Write-Host "Extracting $archive to $Destination"
    # Windows tar.exe fails on Unicode paths in Boost, even for excluded files.
    $stage = New-Item -ItemType Directory -Path (Join-Path $temp ([IO.Path]::GetRandomFileName()))
    cmake -E chdir $stage.FullName cmake -E tar xf $archive @Files
    $source = @(Get-ChildItem -LiteralPath $stage.FullName -Force)
    if ($source.Count -ne 1 -or !$source[0].PSIsContainer) {
        throw "Expected one top-level directory in $archive"
    }
    New-Item -ItemType Directory -Force -Path (Split-Path $Destination -Parent) | Out-Null
    Move-Item -LiteralPath $source[0].FullName -Destination $Destination
}
