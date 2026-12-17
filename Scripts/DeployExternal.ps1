<#
.SYNOPSIS
    Builds the same distributable bundle as Deploy.ps1, but into a folder next to the repository:
    <parent>\<repository-name>-Builds\distr instead of <repository>\distr.

.DESCRIPTION
    Same bundle, same steps, one different output folder. Everything else is Deploy.ps1, called here
    with -DistributionRoot; this script only decides where that folder is, so the two cannot drift.

    Why the bundle is built outside the repository at all. DeepSeek Harness stamps its workspace root
    with a Low mandatory integrity label - S-1-16-4096, "IL 0x1000" - and that label's ACE is
    inheritable: every object created anywhere under the repository picks it up, including a bundle
    built into <repository>\distr, and including one built from a medium-integrity shell (measured:
    a file created in distr\ from a medium token still comes out 0x1000, while the same file created
    in a new folder beside the repository has no label at all). A Low-labelled TweakerUI.exe cannot
    write to the user's medium-integrity files, so such a bundle does not work. A folder next to the
    repository inherits nothing from that root, which is the whole point of this script.

    What this does and does not move:
    - Only the bundle moves. Intermediates (obj\, bin\, the CMake build trees) stay in the
      repository; they are never shipped, and a medium-integrity process may write into Low-labelled
      folders regardless.
    - The builds folder is outside the workspace, so a confined (workspace-write) session cannot
      write there; run this in a session with full file access. The persistence is on disk, not in
      the session, so nothing else has to be repeated.
    - The update manifest is written for the external folder (Write-UpdateBundleManifest.ps1 gets
      the same -DistributionRoot), so the bundle is complete, not just relocated.
    - <repository>\distr is left alone: this does not clean or replace it.

.PARAMETER Configuration
    Build configuration for both projects. Default: Release.

.PARAMETER Runtime
    RID for the self-contained TweakerUI publish. Default: win-x64.

.PARAMETER UpdateChannel
    Release channel, or the initial update preference for a local bundle. Default: Nightly.

.PARAMETER UpdateBuild
    Release tag. Omit for a local bundle identified by its source commit.

.EXAMPLE
    .\Scripts\DeployExternal.ps1
#>
[CmdletBinding()]
param(
    [string]$Configuration = "Release",
    [string]$Runtime = "win-x64",
    [ValidateSet('Stable', 'Nightly')][string]$UpdateChannel = 'Nightly',
    [string]$UpdateBuild
)

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path -LiteralPath (Split-Path -Parent $PSScriptRoot)).Path
$parentDir = Split-Path -Parent $repoRoot
if (-not $parentDir) {
    throw "Cannot place a builds folder next to $repoRoot - it sits at a drive root."
}
$buildsRoot = Join-Path $parentDir ((Split-Path -Leaf $repoRoot) + "-Builds")
$distDir = Join-Path $buildsRoot "distr"

# The one assumption behind the label story is that this folder is outside the workspace root.
if ($buildsRoot.StartsWith($repoRoot + [System.IO.Path]::DirectorySeparatorChar,
                           [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to build into $buildsRoot - it is inside the repository."
}

Write-Host "==> External bundle into $distDir"
Write-Host "    (outside the repository, so it inherits no workspace integrity label)"

$forward = @{ DistributionRoot = $distDir }
foreach ($name in $PSBoundParameters.Keys) { $forward[$name] = $PSBoundParameters[$name] }
& (Join-Path $PSScriptRoot "Deploy.ps1") @forward
