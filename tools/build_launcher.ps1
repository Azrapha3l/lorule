# Builds "Lorule Launcher.exe" (tools/launcher.py frozen with PyInstaller) and the distribution folder
# dist\Lorule\ that is handed out (zip it as it is):
#
#   powershell -ExecutionPolicy Bypass -File tools\build_launcher.ps1 [-NoDist]
#
#   dist\Lorule\Lorule Launcher.exe   the launcher; also the Python that runs the tool scripts below
#   dist\Lorule\tools\                build steps (extract, recompile, link)
#   dist\Lorule\native\               the native platform layer, compiled on the player's PC
#   dist\Lorule\third_party\          licences of bundled code; LICENSE, README.md, VERSION
#   dist\Lorule\recomplauncher.json    for RecompLauncher (its setup step runs the launcher with --cli)
#
# and the release asset dist\Lorule-v<VERSION>-Windows-x64.zip: that folder zipped, named the way
# RecompLauncher picks Windows builds.
#
# Only files Git tracks (or new files Git does not ignore) are copied, so nothing from build\ or from a
# ROM can end up in the folder. Not included, fetched by the launcher on the player's PC (SHA-256
# checked): the LLVM-MinGW toolchain, SDL3, zlib. The player supplies the ROM.
#
# Needs Python 3.10+ and Git on this PC to build; the player needs neither. PyInstaller is installed
# into build\launcher-venv (first run only, from PyPI). A copy of the exe is also put in the source
# folder, where it works on this checkout.
param(
    [string]$Python = "python",
    [string]$PyInstallerVersion = "6.16.0",
    [switch]$NoDist,
    [ValidateSet("", "patch", "minor", "major")]
    [string]$Bump = ""
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$verFile = Join-Path $root "VERSION"
if ($Bump) {
    $old = (Get-Content -LiteralPath $verFile -Raw).Trim()
    if ($old -notmatch '^(\d+)\.(\d+)\.(\d+)$') { throw "VERSION is not major.minor.patch: '$old'" }
    $ma = [int]$Matches[1]; $mi = [int]$Matches[2]; $pa = [int]$Matches[3]
    switch ($Bump) {
        "patch" { $pa++ }
        "minor" { $mi++; $pa = 0 }
        "major" { $ma++; $mi = 0; $pa = 0 }
    }
    $new = "$ma.$mi.$pa"
    [System.IO.File]::WriteAllText($verFile, "$new`n")
    Write-Host "Version $old -> $new"
}
$venv = Join-Path $root "build\launcher-venv"
$py = Join-Path $venv "Scripts\python.exe"
$work = Join-Path $root "build\launcher-pyi"
$name = "Lorule Launcher"

if (-not (Test-Path $py)) {
    Write-Host "Creating $venv"
    & $Python -m venv $venv
    if ($LASTEXITCODE) { throw "python -m venv failed (is Python 3.10+ on PATH? use -Python <path>)" }
}
& $py -m pip install --disable-pip-version-check -q "pyinstaller==$PyInstallerVersion"
if ($LASTEXITCODE) { throw "pip install pyinstaller==$PyInstallerVersion failed" }

# The exe runs the tool scripts itself, so bundle every standard-library module they import.
$launcher = Join-Path $root "tools\launcher.py"
$mods = & $py $launcher --list-imports
if ($LASTEXITCODE) { throw "launcher.py --list-imports failed" }
$hidden = @()
foreach ($m in $mods) { if ($m) { $hidden += @("--hidden-import", $m.Trim()) } }

$pyiArgs = @("-m", "PyInstaller", "--noconfirm", "--clean", "--onefile", "--windowed",
             "--name", $name, "--icon", (Join-Path $root "native\res\lorule.ico"), "--distpath", $root, "--workpath", $work, "--specpath", $work) +
           $hidden + @($launcher)
& $py @pyiArgs
if ($LASTEXITCODE) { throw "PyInstaller failed" }
$exe = Join-Path $root "$name.exe"
Write-Host "Built $exe"
if ($NoDist) { exit 0 }

$dist = Join-Path $root "dist\Lorule"
& $py $launcher --make-dist $dist
if ($LASTEXITCODE) { throw "launcher.py --make-dist failed" }
Copy-Item -LiteralPath $exe -Destination (Join-Path $dist "$name.exe") -Force
$mb = [math]::Round(((Get-ChildItem -LiteralPath $dist -Recurse -File | Measure-Object Length -Sum).Sum) / 1MB, 1)
Write-Host "Distribution folder: $dist ($mb MB)"
$ver = (Get-Content -LiteralPath $verFile -Raw).Trim()
$zip = Join-Path $root "dist\Lorule-v$ver-Windows-x64.zip"
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip }
Compress-Archive -Path (Join-Path $dist "*") -DestinationPath $zip
Write-Host "Release asset: $zip"
