# Assembles the built artifacts into an SD-card-ready layout and zips it.
# Run build.ps1 first. Produces dist\gcadapter-oc-nx.zip whose contents extract
# directly onto the root of a Switch SD card.

$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$dist = Join-Path $root 'dist'
$tid  = '00ff000047434f43'   # sys-gcoc program id, lowercase per Atmosphere convention

$sys = Join-Path $dist 'sys-gcoc.nsp'
$ovl = Join-Path $dist 'gcoc-overlay.ovl'
foreach ($f in @($sys, $ovl)) {
    if (-not (Test-Path $f)) { throw "missing $f - run .\build.ps1 first" }
}

$pkg = Join-Path $dist 'package'
if (Test-Path $pkg) { Remove-Item -Recurse -Force $pkg }

# Sysmodule: /atmosphere/contents/<tid>/exefs.nsp + boot2 flag to auto-start.
$contents = Join-Path $pkg "atmosphere\contents\$tid"
New-Item -ItemType Directory -Force (Join-Path $contents 'flags') | Out-Null
Copy-Item $sys (Join-Path $contents 'exefs.nsp')
New-Item -ItemType File -Force (Join-Path $contents 'flags\boot2.flag') | Out-Null

# Overlay: /switch/.overlays/
$overlays = Join-Path $pkg 'switch\.overlays'
New-Item -ItemType Directory -Force $overlays | Out-Null
Copy-Item $ovl $overlays

# Default config: /config/sys-gcoc/config.ini
$cfgdir = Join-Path $pkg 'config\sys-gcoc'
New-Item -ItemType Directory -Force $cfgdir | Out-Null
@"
; gcadapter-oc-nx configuration
;
; WARNING: overclocking does NOT work on Switch. On real hardware, raising the
; rate makes Horizon drop the adapter entirely (no inputs; gone from Settings ->
; Controllers) until you disable this and FULLY power-cycle the console. See the
; README. This ships DISABLED for that reason - enabling it is an experiment.
;
; rate: 1000 | 500 | 250 | 125   (see docs/patches.md)
[general]
enabled=0
rate=125
apply_on_boot=0
logging=0
"@ | Set-Content -Path (Join-Path $cfgdir 'config.ini') -Encoding ASCII

# Docs alongside, so the zip is self-documenting.
$docdst = Join-Path $pkg 'switch\gcadapter-oc-nx'
New-Item -ItemType Directory -Force $docdst | Out-Null
Copy-Item (Join-Path $root 'README.md') $docdst
Copy-Item (Join-Path $root 'dist\gcprobe.nro') $docdst -ErrorAction SilentlyContinue
Copy-Item (Join-Path $root 'docs') $docdst -Recurse -Force

$zip = Join-Path $dist 'gcadapter-oc-nx.zip'
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path (Join-Path $pkg '*') -DestinationPath $zip

Write-Host "packaged -> $zip" -ForegroundColor Green
Get-ChildItem -Recurse $pkg -File | ForEach-Object {
    Write-Host ('  ' + $_.FullName.Substring($pkg.Length + 1))
}
