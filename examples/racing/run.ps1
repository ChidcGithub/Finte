# Build and launch Fresco Grand Prix in a QEMU window (UEFI GOP, full colour).
param(
    [string]$Distro = "Ubuntu-26.04",
    [switch]$NoBuild,
    [ValidateSet("auto", "whpx", "tcg")]
    [string]$Accel = "auto",
    [string]$OvmfCode = $env:FINTE_OVMF_CODE,
    [string]$OvmfVars = $env:FINTE_OVMF_VARS
)

$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $here "..\..")).Path
$build = Join-Path $root "build"
$img = Join-Path $build "finte-race.img"

$qemu = "C:\Program Files\qemu\qemu-system-x86_64.exe"
if (-not (Test-Path $qemu)) {
    $cmd = Get-Command qemu-system-x86_64 -ErrorAction SilentlyContinue
    if (-not $cmd) {
        throw "qemu-system-x86_64 not found. Install QEMU for Windows."
    }
    $qemu = $cmd.Source
}
$qemuDir = Split-Path -Parent $qemu

function Resolve-Firmware {
    param([string]$CodeHint, [string]$VarsHint)
    if ($CodeHint -or $VarsHint) {
        if (-not ($CodeHint -and $VarsHint)) {
            throw "Set both -OvmfCode/-OvmfVars (or FINTE_OVMF_CODE/FINTE_OVMF_VARS)."
        }
        if (-not (Test-Path $CodeHint) -or -not (Test-Path $VarsHint)) {
            throw "UEFI firmware paths do not exist: $CodeHint / $VarsHint"
        }
        return @{ Code = (Resolve-Path $CodeHint).Path
                  Vars = (Resolve-Path $VarsHint).Path }
    }
    $share = Join-Path $qemuDir "share"
    $pairs = @(
        @{ Code = (Join-Path $share "edk2-x86_64-code.fd");
           Vars = (Join-Path $share "edk2-i386-vars.fd") },
        @{ Code = (Join-Path $share "OVMF_CODE_4M.fd");
           Vars = (Join-Path $share "OVMF_VARS_4M.fd") },
        @{ Code = (Join-Path $share "OVMF_CODE.fd");
           Vars = (Join-Path $share "OVMF_VARS.fd") },
        @{ Code = (Join-Path $share "ovmf\OVMF_CODE.fd");
           Vars = (Join-Path $share "ovmf\OVMF_VARS.fd") },
        @{ Code = (Join-Path $share "OVMF\OVMF_CODE.fd");
           Vars = (Join-Path $share "OVMF\OVMF_VARS.fd") }
    )
    foreach ($p in $pairs) {
        if ((Test-Path $p.Code) -and (Test-Path $p.Vars)) {
            return $p
        }
    }
    $searched = ($pairs | ForEach-Object { $_.Code }) -join "; "
    throw ("UEFI firmware (OVMF/edk2) not found in $share. " +
           "Install the full QEMU package or set FINTE_OVMF_CODE and " +
           "FINTE_OVMF_VARS. Looked for: $searched")
}

if (-not $NoBuild) {
    Write-Host "Building Fresco Grand Prix image via WSL..." -ForegroundColor Cyan
    wsl -d $Distro --cd $root -- bash -lc "make race-image"
    if ($LASTEXITCODE -ne 0) {
        throw "make race-image failed"
    }
} elseif (-not (Test-Path $img)) {
    throw "build/finte-race.img is missing; run without -NoBuild"
}

$fw = Resolve-Firmware -CodeHint $OvmfCode -VarsHint $OvmfVars

$accelName = "tcg"
$stage = Join-Path $env:LOCALAPPDATA "FinteRacing"
New-Item -ItemType Directory -Force -Path $stage | Out-Null
if ($Accel -eq "whpx") {
    $accelName = "whpx"
} elseif ($Accel -eq "auto") {
    $accelCache = Join-Path $stage "accel.txt"
    $cached = $null
    if (Test-Path $accelCache) {
        $cached = (Get-Content $accelCache -ErrorAction SilentlyContinue |
                   Select-Object -First 1)
    }
    if ($cached -eq "whpx" -or $cached -eq "tcg") {
        $accelName = $cached
    } else {
        $probeErr = Join-Path $env:TEMP "finte-racing-probe.txt"
        $probe = Start-Process $qemu -ArgumentList @(
            "-accel", "whpx", "-machine", "q35", "-m", "16M",
            "-display", "none", "-serial", "none", "-monitor", "none",
            "-nodefaults", "-no-reboot"
        ) -RedirectStandardError $probeErr -PassThru
        Start-Sleep -Milliseconds 700
        if (-not $probe.HasExited) {
            $accelName = "whpx"
            Stop-Process -Id $probe.Id -Force -ErrorAction SilentlyContinue
        }
        Set-Content -Path $accelCache -Value $accelName
    }
}
if ($accelName -eq "whpx") {
    Write-Host "Hardware acceleration: WHPX (256x160 Fresco render)" -ForegroundColor Green
} else {
    Write-Host "Hardware acceleration: TCG software emulation (adaptive compact render)" -ForegroundColor Yellow
}

# Stage under a plain ASCII path so QEMU on Windows can open the image and
# firmware files, keeping the writable OVMF variable store out of Program Files.
$stageImg = Join-Path $stage "finte-race.img"
Copy-Item $img $stageImg -Force
$stageCode = Join-Path $stage "OVMF_CODE.fd"
Copy-Item $fw.Code $stageCode -Force
$stageVars = Join-Path $stage "OVMF_VARS.fd"
Copy-Item $fw.Vars $stageVars -Force

$display = if ($accelName -eq "whpx") { "sdl" } else { "gtk" }
$qemuArgs = @(
    "-accel", $accelName,
    "-m", "256M",
    "-smp", "2",
    "-machine", "q35",
    "-name", "Fresco Grand Prix",
    "-display", $display,
    "-serial", "none",
    "-monitor", "none",
    "-no-reboot",
    "-nic", "none",
    "-drive", "if=pflash,format=raw,readonly=on,unit=0,file=$stageCode",
    "-drive", "if=pflash,format=raw,unit=1,file=$stageVars",
    "-drive", "format=raw,file=$stageImg,if=ide,index=0,media=disk",
    "-boot", "c",
    "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04"
)
if ($accelName -eq "whpx") {
    $qemuArgs += @("-cpu", "qemu64,-svm")
}
Write-Host "Starting Fresco Grand Prix (Finte UEFI GOP, full colour)." -ForegroundColor Cyan
Write-Host "Click inside the QEMU window first so it receives keyboard input." -ForegroundColor Yellow
Write-Host "ENTER start  W/UP gas  S/DN brake  A/D or arrows steer  SPACE handbrake" -ForegroundColor Cyan
Write-Host "P auto demo  R restart  Q quit" -ForegroundColor Cyan
& $qemu @qemuArgs
if ($LASTEXITCODE -eq 33) { exit 0 }
exit $LASTEXITCODE
