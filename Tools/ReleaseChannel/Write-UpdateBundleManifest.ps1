[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$RepositoryRoot,
    [ValidateSet('Stable', 'Nightly')][string]$Channel = 'Nightly',
    [string]$Build,
    # The bundle's own folder - the one Deploy calls its distribution root, holding TweakerUI\.
    # Scripts\DeployExternal.ps1 builds outside the repository and passes it; the default keeps the
    # release tooling pointing at <repository>\distr.
    [string]$DistributionRoot
)

$ErrorActionPreference = 'Stop'
$repository = (Resolve-Path -LiteralPath $RepositoryRoot).Path
$commit = git -C $repository rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $commit -notmatch '^[0-9a-f]{40}$') {
    throw 'Cannot identify the build source.'
}

if ($Build) {
    $tagPattern = if ($Channel -eq 'Stable') {
        '^v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$'
    } else {
        '^nightly-[0-9]{8}-[1-9][0-9]*$'
    }
    if ($Build -cnotmatch $tagPattern) {
        throw "Invalid $Channel release tag '$Build'."
    }
} else {
    $Build = "local-$commit"
}

$distRoot = if ($DistributionRoot) {
    (Resolve-Path -LiteralPath $DistributionRoot).Path
} else {
    Join-Path $repository 'distr'
}
$root = Join-Path $distRoot 'TweakerUI'
$requiredFiles = Join-Path $repository 'TweakerCore/Updates/required-bundle-files.txt'
foreach ($line in Get-Content -LiteralPath $requiredFiles -Encoding utf8) {
    $required = $line.Trim()
    if (-not $required) { continue }

    if (-not (Test-Path -LiteralPath (Join-Path $root $required) -PathType Leaf)) {
        throw "The distribution is missing '$required'."
    }
}

$manifestPath = Join-Path $root 'update-bundle.json'
$files = [ordered]@{}

foreach ($file in Get-ChildItem -LiteralPath $root -Recurse -File -Force | Sort-Object FullName) {
    if ($file.FullName -eq $manifestPath) { continue }

    $relative = $file.FullName.Substring($root.Length + 1).Replace('\', '/')
    $files[$relative] = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
}

[ordered]@{
    format = 1
    channel = $Channel
    build = $Build
    commit = $commit
    files = $files
} | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $manifestPath -Encoding utf8
