[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$RepositoryRoot,
    [Parameter(Mandatory)][ValidateSet('Stable', 'Nightly')][string]$Channel,
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$Archive
)

$ErrorActionPreference = 'Stop'
$tagPattern = if ($Channel -eq 'Stable') { '^v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$' } else { '^nightly-[0-9]{8}-[1-9][0-9]*$' }
if ($Build -cnotmatch $tagPattern) { throw "Invalid $Channel release tag '$Build'." }
$repository = (Resolve-Path -LiteralPath $RepositoryRoot).Path
$commit = git -C $repository rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $commit -notmatch '^[0-9a-f]{40}$') { throw 'Cannot identify the build source.' }
$distribution = Join-Path $repository 'distr'
$root = Join-Path $distribution 'TweakerUI'
$requiredFiles = Join-Path $repository 'TweakerCore/Updates/required-bundle-files.txt'
foreach ($line in Get-Content -LiteralPath $requiredFiles -Encoding utf8) {
    $required = $line.Trim()
    if (-not $required) { continue }

    if (-not (Test-Path -LiteralPath (Join-Path $root $required) -PathType Leaf)) {
        throw "The distribution is missing '$required'."
    }
}

$manifest = [ordered]@{
    format = 1
    channel = $Channel
    build = $Build
    commit = $commit
}
$manifestName = 'update-bundle.json'
$manifestPath = Join-Path $root $manifestName
$files = [ordered]@{}
foreach ($file in Get-ChildItem -LiteralPath $root -Recurse -File -Force | Sort-Object FullName) {
    if ($file.FullName -eq $manifestPath) { continue }
    $relative = $file.FullName.Substring($root.Length + 1).Replace('\', '/')
    $files[$relative] = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
}
$manifest | ConvertTo-Json | Set-Content -LiteralPath 'update-release.json' -Encoding utf8
$manifest.files = $files
$manifest | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $manifestPath -Encoding utf8

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::Open([IO.Path]::GetFullPath($Archive), [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($relative in @($files.Keys) + $manifestName) {
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $zip, (Join-Path $root $relative), "TweakerUI/$relative", [IO.Compression.CompressionLevel]::Optimal)
    }
}
finally {
    $zip.Dispose()
}
