[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$RepositoryRoot,
    [Parameter(Mandatory)][ValidateSet('Stable', 'Nightly')][string]$Channel,
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$Archive
)

$ErrorActionPreference = 'Stop'
$repository = (Resolve-Path -LiteralPath $RepositoryRoot).Path
$root = Join-Path $repository 'distr/TweakerUI'
$manifestName = 'update-bundle.json'
$manifestPath = Join-Path $root $manifestName

if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
    throw "Missing '$manifestPath'. Run Deploy with the release channel and build tag."
}

$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding utf8 | ConvertFrom-Json
if ($manifest.format -ne 1 -or -not $manifest.files) {
    throw "Invalid bundle manifest '$manifestPath'."
}

$matchesRelease = $manifest.channel -ceq $Channel -and $manifest.build -ceq $Build
$isLocalBuild = $manifest.build -like 'local-*'

if (-not $matchesRelease -or $isLocalBuild) {
    throw "The deployed bundle does not identify $Channel release '$Build'."
}

$commit = git -C $repository rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $manifest.commit -cne $commit) {
    throw 'The bundle was deployed from a different source commit.'
}

$files = @($manifest.files.PSObject.Properties.Name)

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::Open([IO.Path]::GetFullPath($Archive), [IO.Compression.ZipArchiveMode]::Create)
try {
    foreach ($relative in $files + $manifestName) {
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
            $zip, (Join-Path $root $relative), "TweakerUI/$relative", [IO.Compression.CompressionLevel]::Optimal)
    }
}
finally {
    $zip.Dispose()
}

$manifest | Select-Object format, channel, build, commit |
    ConvertTo-Json | Set-Content -LiteralPath 'update-release.json' -Encoding utf8
