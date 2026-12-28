[CmdletBinding()]
param(
    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Release',
    [switch]$SkipBuild,
    [switch]$PrepareOnly
)

$ErrorActionPreference = 'Stop'
$InstallRoot = (Resolve-Path -LiteralPath "$PSScriptRoot/../..").Path
$VcpkgRoot = Join-Path $InstallRoot 'kbe/vcpkg'
$VcpkgRepository = 'https://gitcode.com/GitHub_Trending/vc/vcpkg.git'
$VcpkgRef = 'd7d5eee2611cd25a114e65ac4d148738f206be81'
$MirrorRepository = 'https://gitcode.com/KBEngineLab/kbe-vcpkg-proxy-v2-win.git'
$MirrorRef = 'c7bdfa94c5b55f77dafd074eab2d790212c3f202'
$Downloads = if ($env:VCPKG_DOWNLOADS) { $env:VCPKG_DOWNLOADS } else { Join-Path $VcpkgRoot 'downloads' }
$Mirror = Join-Path $VcpkgRoot 'downloads/mirror-win'

foreach ($tool in 'git', 'cmake', 'git-lfs') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
        throw "Required tool not found: $tool. Install Git, Git LFS and CMake first."
    }
}
if ($Downloads -notmatch '^(?:[a-z]:[\\/]|[\\/]{2})') {
    throw 'VCPKG_DOWNLOADS must be an absolute path.'
}

function Ensure-Checkout([string]$Path, [string]$Repository, [string]$Revision, [switch]$Assets) {
    if (-not (Test-Path -LiteralPath "$Path/.git")) {
        if (Test-Path -LiteralPath $Path) {
            throw "$Path exists but is not a Git worktree. Move it aside and retry."
        }
        git init -q $Path
        if ($LASTEXITCODE -ne 0) { throw "Failed to initialize $Path." }
        git -C $Path remote add origin $Repository
        if ($LASTEXITCODE -ne 0) { throw "Failed to configure $Repository." }
    }
    $head = git -C $Path rev-parse --verify --quiet HEAD
    if (-not $head) {
        # Retry an interrupted fetch, but never switch an existing checkout.
        if ((git -C $Path remote get-url origin) -ne $Repository) {
            throw "Unexpected origin for the empty worktree at $Path."
        }
        Write-Host "[INFO] Fetching $Repository at $Revision"
        $options = @('--no-tags')
        if ($Assets) {
            $options += '--depth=1'
            # Fetch LFS objects separately so an interrupted transfer can resume.
            git -C $Path lfs install --local --skip-smudge
            if ($LASTEXITCODE -ne 0) { throw 'Failed to initialize Git LFS in the mirror.' }
        }
        git -C $Path fetch @options origin $Revision
        if ($LASTEXITCODE -ne 0) { throw "Failed to fetch $Repository. Rerun the installer to retry." }
        git -C $Path checkout -q --detach $Revision
        if ($LASTEXITCODE -ne 0) { throw "Failed to check out $Revision in $Path." }
    } elseif ($head -ne $Revision) {
        throw "Found $head in $Path. Check out $Revision or move the directory aside and retry."
    }
}

# Old ports require the full vcpkg history. Only the asset mirror can be shallow.
Ensure-Checkout $VcpkgRoot $VcpkgRepository $VcpkgRef
if ((git -C $VcpkgRoot rev-parse --is-shallow-repository) -ne 'false') {
    throw "A full vcpkg history is required. Unshallow $VcpkgRoot or move it aside and retry."
}
git -C $VcpkgRoot diff --exit-code --stat HEAD
if ($LASTEXITCODE -ne 0) { throw "The vcpkg checkout at $VcpkgRoot has local changes. Move it aside and retry." }
Ensure-Checkout $Mirror $MirrorRepository $MirrorRef -Assets
$Missing = git -C $Mirror ls-files --deleted
if ($LASTEXITCODE -ne 0) { throw 'Failed to inspect the Windows mirror.' }
if ($Missing) {
    git -C $Mirror checkout-index -- $Missing
    if ($LASTEXITCODE -ne 0) { throw 'Failed to restore missing mirror files.' }
}
git -C $Mirror lfs pull
if ($LASTEXITCODE -ne 0) { throw 'Failed to download Windows tools. Install Git LFS and retry.' }
git -C $Mirror diff --exit-code --stat HEAD
if ($LASTEXITCODE -ne 0) { throw "The mirror at $Mirror has local changes. Move it aside and retry." }

$Bootstrap = Join-Path $Mirror 'vcpkg.exe'
$ExpectedHash = 'd67bd2bdc929f9b66a610c8ff0c97b0703d6a10aa221999eadea5ff73e92822877c4643a421183497dcc45d7927327f7d62cbae93194ab32f5705107b04714d4'
$Checksum = & cmake -E sha512sum $Bootstrap
if ($LASTEXITCODE -ne 0 -or ($Checksum -split ' ')[0] -ne $ExpectedHash) {
    throw 'The mirrored vcpkg.exe does not match the pinned vcpkg version.'
}
$Names = git -C $Mirror ls-files -- ':!vcpkg.exe' ':!.gitattributes'
if ($LASTEXITCODE -ne 0 -or -not $Names) { throw 'Failed to list the Windows mirror archives.' }
$Packages = foreach ($name in $Names) {
    $path = Join-Path $Mirror $name
    if ($name -like '*.zip' -and (Get-Item -LiteralPath $path).Length -lt 1024) {
        throw "Unresolved Git LFS pointer: $name. Check the Git LFS download filters."
    }
    $path
}
New-Item -ItemType Directory -Path $Downloads -Force | Out-Null
& cmake -E copy_if_different $Packages $Downloads
if ($LASTEXITCODE -ne 0) { throw 'Failed to copy vcpkg downloads.' }
& cmake -E copy_if_different $Bootstrap "$VcpkgRoot/vcpkg.exe"
if ($LASTEXITCODE -ne 0) { throw 'Failed to copy vcpkg.exe.' }

Write-Host "[INFO] Windows mirror ready: $($Packages.Count) downloads in $Downloads"
if ($PrepareOnly) { return }

# Block upstream asset downloads only for this build, not the caller's PowerShell session.
$previousSources = $env:X_VCPKG_ASSET_SOURCES
try {
    $env:X_VCPKG_ASSET_SOURCES = 'clear;x-block-origin'
    & "$PSScriptRoot/../install_windows.ps1" -Configuration $Configuration -SkipBuild:$SkipBuild
} finally {
    $env:X_VCPKG_ASSET_SOURCES = $previousSources
}
