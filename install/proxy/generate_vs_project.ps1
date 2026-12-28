[CmdletBinding()]
param(
    [ValidateSet('2022', '2026')]
    [string]$VisualStudioVersion
)

$ErrorActionPreference = 'Stop'
& "$PSScriptRoot/install_windows.ps1" -PrepareOnly
$previousSources = $env:X_VCPKG_ASSET_SOURCES
try {
    $env:X_VCPKG_ASSET_SOURCES = 'clear;x-block-origin'
    & "$PSScriptRoot/../generate_vs_project.ps1" @PSBoundParameters
} finally {
    $env:X_VCPKG_ASSET_SOURCES = $previousSources
}
