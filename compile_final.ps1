$ErrorActionPreference = 'Continue'

$root     = Split-Path -Parent $MyInvocation.MyCommand.Path
$sketch   = Join-Path $root 'SD2Air'
$libs     = Join-Path $sketch 'libraries'
$buildDir = Join-Path $root 'build'
$distDir  = Join-Path $root 'dist'

# Locate arduino-cli: ARDUINO_CLI env -> PATH -> Arduino IDE bundled copy
$cli = $env:ARDUINO_CLI
if (-not $cli -or -not (Test-Path $cli)) {
  $cmd = Get-Command arduino-cli -ErrorAction SilentlyContinue
  if ($cmd) { $cli = $cmd.Source }
}
if (-not $cli -or -not (Test-Path $cli)) {
  $candidates = @(
    (Join-Path $env:LOCALAPPDATA 'Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe'),
    (Join-Path $env:ProgramFiles 'Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe')
  )
  $cli = $candidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
}
if (-not $cli) {
  Write-Host 'ERROR: arduino-cli not found. Install Arduino IDE, or add arduino-cli to PATH / set ARDUINO_CLI.'
  exit 1
}

New-Item -ItemType Directory -Force $buildDir | Out-Null

$out = & $cli compile $sketch `
  -b 'esp8266:esp8266:generic:eesz=4M1M' `
  --libraries $libs `
  --output-dir $buildDir 2>&1

$errors = $out | Select-String 'error:|Error during build' | Select-Object -First 15
if ($errors) {
  Write-Host '=== BUILD ERRORS (no package produced) ==='
  $errors | ForEach-Object { Write-Host $_.Line }
  exit 1
}

$bin = Join-Path $buildDir 'SD2Air.ino.bin'
if (-not (Test-Path $bin)) {
  Write-Host '=== BUILD FAILED: SD2Air.ino.bin was not produced ==='
  $out | Select-Object -Last 20 | ForEach-Object { Write-Host $_ }
  exit 1
}

Write-Host '=== BUILD OK ==='
$stats = $out | Select-String 'Sketch uses|Flash:|RAM:|IROM|code in flash' | Select-Object -Last 6
$stats | ForEach-Object { Write-Host $_.Line }

# Read FW_VERSION from the sketch and package dist/SD2Air_v<version>_flash.bin
$verLine = Select-String -Path (Join-Path $sketch 'SD2Air.ino') `
  -Pattern '#define\s+FW_VERSION\s+"([^"]+)"' | Select-Object -First 1
$ver = if ($verLine) { $verLine.Matches[0].Groups[1].Value } else { 'dev' }

New-Item -ItemType Directory -Force $distDir | Out-Null
$dst = Join-Path $distDir ("SD2Air_v{0}_flash.bin" -f $ver)
Copy-Item $bin $dst -Force
Write-Host ("deliverable: {0}  [{1} bytes]" -f $dst, (Get-Item $dst).Length)
