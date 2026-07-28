# Builds the project's Switch homebrew with devkitPro.
#
# devkitPro's Makefiles break on paths containing spaces, and this project's
# folder has them, so the whole tree is copied to a space-free staging directory
# and built there. The tree (not each component in isolation) is staged so that
# shared includes like `../common` resolve. Artifacts are copied back to dist\.
#
# Usage:  .\build.ps1                 build every component
#         .\build.ps1 probe sys-gcoc  build specific components
#         .\build.ps1 -Clean          wipe staging and artifacts first

param(
    [string[]] $Components = @('probe', 'sys-gcoc', 'overlay'),
    [switch] $Clean
)

$ErrorActionPreference = 'Stop'

$dkp = $env:DEVKITPRO
if (-not $dkp -or -not (Test-Path $dkp)) { $dkp = 'C:\devkitPro' }
if (-not (Test-Path $dkp)) {
    throw "devkitPro not found. Install from https://devkitpro.org/wiki/Getting_Started or set DEVKITPRO."
}

$make = Join-Path $dkp 'msys2\usr\bin\make.exe'
if (-not (Test-Path $make)) { throw "make.exe not found at $make" }

$root  = $PSScriptRoot
$stage = Join-Path $env:TEMP 'gcadapter-oc-nx-build'
$dist  = Join-Path $root 'dist'

if ($Clean -and (Test-Path $stage)) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force $stage | Out-Null
New-Item -ItemType Directory -Force $dist  | Out-Null

# devkitA64's gcc needs a writable temp dir; the default is not always usable.
$tmp = Join-Path $stage 'tmp'
New-Item -ItemType Directory -Force $tmp | Out-Null
$env:TMP = $tmp; $env:TEMP = $tmp; $env:TMPDIR = $tmp

$dkpPosix = '/' + ($dkp -replace ':', '' -replace '\\', '/')
$env:DEVKITPRO = $dkpPosix
$env:DEVKITA64 = "$dkpPosix/devkitA64"
$env:PATH = (Join-Path $dkp 'devkitA64\bin') + ';' + (Join-Path $dkp 'tools\bin') + ';' + $env:PATH

# Mirror the source tree into staging, minus artifacts and build detritus.
$src = Join-Path $stage 'src'
if (Test-Path $src) { Remove-Item -Recurse -Force $src }
New-Item -ItemType Directory -Force $src | Out-Null
$exclude = @('dist', 'build', '.git', '.claude')
Get-ChildItem $root -Force | Where-Object { $exclude -notcontains $_.Name } | ForEach-Object {
    Copy-Item $_.FullName -Destination $src -Recurse -Force
}

foreach ($c in $Components) {
    $work = Join-Path $src $c
    if (-not (Test-Path (Join-Path $work 'Makefile'))) {
        Write-Warning "skip $c (no Makefile)"
        continue
    }

    Write-Host "==> building $c" -ForegroundColor Cyan
    Push-Location $work
    try {
        # NO_ICON is needed by the NRO (probe) and harmlessly ignored elsewhere.
        & $make "DEVKITPRO=$dkpPosix" "DEVKITA64=$dkpPosix/devkitA64" NO_ICON=1 2>&1 |
            Where-Object { $_ -notmatch 'unknown option to' } |
            ForEach-Object { Write-Host "    $_" }
        if ($LASTEXITCODE -ne 0) { throw "build failed for $c (exit $LASTEXITCODE)" }
    } finally {
        Pop-Location
    }

    Get-ChildItem (Join-Path $work '*') -Include *.nro, *.nsp, *.ovl, *.kip -File |
        ForEach-Object {
            Copy-Item $_.FullName $dist -Force
            Write-Host ("    -> dist\" + $_.Name) -ForegroundColor Green
        }
}

Write-Host "done." -ForegroundColor Cyan
