<#
.SYNOPSIS
    Installs the Pico SDK and build tools this project needs into a shared folder (default C:\pico).

.DESCRIPTION
    Each component goes into its own versioned folder, so several projects can share
    C:\pico and pin different versions side by side:

        C:\pico\sdk\2.3.1\             pico-sdk (git clone at tag, with submodules)
        C:\pico\toolchain\15.2.rel1\   Arm GNU toolchain (arm-none-eabi)
        C:\pico\picotool\2.3.1\        picotool (UF2 generation, flashing)
        C:\pico\tools\2.3.1\           pioasm
        C:\pico\ninja\1.13.2\          ninja
        C:\pico\openocd\0.12.0+dev\    OpenOCD (only with -WithOpenOCD)

    Only missing versions are installed; existing folders are left alone. Every download
    is checked against a pinned SHA-256 and the SDK clone against a pinned commit.
    Nothing is added to PATH and no environment variables are set: CMakePresets.json
    points CMake at these folders directly.

    To upgrade, change the versions/URLs/hashes below AND the matching C:/pico paths in
    CMakePresets.json, .vscode/launch.json and .vscode/tasks.json.

.PARAMETER Root
    Shared install folder. Default C:\pico. If you change it, override PICO_ROOT
    in a CMakeUserPresets.json as well.

.PARAMETER WithOpenOCD
    Also install OpenOCD (only needed for debugging with a probe).
#>
param(
    [string]$Root = 'C:\pico',
    [switch]$WithOpenOCD
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

# ---------------------------------------------------------------------------------------
# Pinned versions (sources: github.com/raspberrypi/pico-sdk-tools release v2.3.1-0,
# developer.arm.com 15.2.Rel1, github.com/ninja-build/ninja v1.13.2)
# ---------------------------------------------------------------------------------------

$Sdk = @{
    Name   = 'pico-sdk 2.3.1'
    Dir    = 'sdk\2.3.1'
    Repo   = 'https://github.com/raspberrypi/pico-sdk.git'
    Tag    = '2.3.1'
    Commit = '079c6f39023649b154152db30f1d781e884879bc'
}

$Zips = @(
    @{
        Name   = 'Arm GNU toolchain 15.2.Rel1'
        Dir    = 'toolchain\15.2.rel1'
        Url    = 'https://armkeil.blob.core.windows.net/developer/files/downloads/gnu/15.2.rel1/binrel/arm-gnu-toolchain-15.2.rel1-mingw-w64-x86_64-arm-none-eabi.zip'
        Sha256 = '7936cac895611023ffb22a64b8e426098c7104cb689778c1894572ca840b9ece'
        Check  = 'bin\arm-none-eabi-gcc.exe'
    }
    @{
        Name   = 'picotool 2.3.1'
        Dir    = 'picotool\2.3.1'
        Url    = 'https://github.com/raspberrypi/pico-sdk-tools/releases/download/v2.3.1-0/picotool-2.3.1-x64-win.zip'
        Sha256 = '68730be0813f8f35be2cca147cf7f1572662d5dcf0f5ba468e02a6dd9e85db2b'
        Check  = 'picotool\*onfig.cmake'
    }
    @{
        Name   = 'pioasm 2.3.1 (pico-sdk-tools)'
        Dir    = 'tools\2.3.1'
        Url    = 'https://github.com/raspberrypi/pico-sdk-tools/releases/download/v2.3.1-0/pico-sdk-tools-2.3.1-x64-win.zip'
        Sha256 = 'c5d18dae371eb088da61a038ccf56a23fbd19171a319461efebeae1646c06ade'
        Check  = 'pioasm\*onfig.cmake'
    }
    @{
        Name   = 'ninja 1.13.2'
        Dir    = 'ninja\1.13.2'
        Url    = 'https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip'
        Sha256 = '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65'
        Check  = 'ninja.exe'
    }
)

if ($WithOpenOCD) {
    $Zips += @{
        Name   = 'OpenOCD 0.12.0+dev'
        Dir    = 'openocd\0.12.0+dev'
        Url    = 'https://github.com/raspberrypi/pico-sdk-tools/releases/download/v2.3.1-0/openocd-0.12.0%2Bdev-x64-win.zip'
        Sha256 = 'd13b7bbedaab72b7575f32c7f2f6120e14949f2dfb89366d4618fd8170f6a493'
        Check  = 'openocd.exe'
    }
}

# ---------------------------------------------------------------------------------------

$Tar = Join-Path $env:SystemRoot 'System32\tar.exe'   # Windows' bsdtar; extracts .zip quickly

function New-StagingDir {
    # Work inside $Root so the final Move-Item is a same-volume rename; a half-finished
    # install never sits at the final path.
    $d = Join-Path $Root ('.staging-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -ItemType Directory -Force $d | Out-Null
    $d
}

function Install-Zip($t) {
    $dest = Join-Path $Root $t.Dir
    if (Test-Path $dest) { Write-Host "present  $($t.Name)"; return }

    Write-Host "install  $($t.Name)"
    $stage = New-StagingDir
    try {
        $zip = Join-Path $stage 'download.zip'
        Invoke-WebRequest -Uri $t.Url -OutFile $zip -UseBasicParsing

        $hash = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant()
        if ($hash -ne $t.Sha256) {
            throw "SHA-256 mismatch for $($t.Url)`n  expected $($t.Sha256)`n  got      $hash"
        }

        $out = Join-Path $stage 'x'
        New-Item -ItemType Directory $out | Out-Null
        & $Tar -xf $zip -C $out
        if ($LASTEXITCODE) { throw "Extracting $($t.Url) failed" }

        # Some archives wrap everything in one top-level folder; step into it.
        $src = $out
        if (-not (Test-Path (Join-Path $src $t.Check))) {
            $entries = @(Get-ChildItem -Force $src)
            if ($entries.Count -eq 1 -and $entries[0].PSIsContainer) { $src = $entries[0].FullName }
        }
        if (-not (Test-Path (Join-Path $src $t.Check))) {
            throw "Unexpected layout in $($t.Url): '$($t.Check)' not found"
        }

        New-Item -ItemType Directory -Force (Split-Path $dest) | Out-Null
        Move-Item $src $dest
    }
    finally {
        Remove-Item -Recurse -Force $stage -ErrorAction SilentlyContinue
    }
}

function Install-Sdk($s) {
    $dest = Join-Path $Root $s.Dir
    if (Test-Path $dest) {
        $head = git -C $dest rev-parse HEAD
        if ($head -ne $s.Commit) { throw "$dest is at $head, expected $($s.Commit). Remove it and re-run." }
        Write-Host "present  $($s.Name)"
        return
    }

    Write-Host "install  $($s.Name) (clone with submodules, takes a while)"
    $stage = New-StagingDir
    try {
        $clone = Join-Path $stage 'sdk'
        git -c advice.detachedHead=false clone --quiet --branch $s.Tag $s.Repo $clone
        if ($LASTEXITCODE) { throw 'git clone failed' }

        $head = git -C $clone rev-parse HEAD
        if ($head -ne $s.Commit) { throw "Tag $($s.Tag) resolved to $head, expected $($s.Commit)" }

        git -C $clone submodule update --init --recursive --quiet
        if ($LASTEXITCODE) { throw 'git submodule update failed' }

        New-Item -ItemType Directory -Force (Split-Path $dest) | Out-Null
        Move-Item $clone $dest
    }
    finally {
        Remove-Item -Recurse -Force $stage -ErrorAction SilentlyContinue
    }
}

New-Item -ItemType Directory -Force $Root | Out-Null
Install-Sdk $Sdk
foreach ($z in $Zips) { Install-Zip $z }

Write-Host ""
Write-Host "Done. Build with:"
Write-Host "  cmake --preset debug    ; cmake --build --preset debug"
Write-Host "  cmake --preset release  ; cmake --build --preset release"
