param(
    [string]$Prefix = 'C:/msys64/ucrt64',
    [string]$Build = 'build/chargestudio',
    [string]$Output
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$buildDir = [IO.Path]::GetFullPath($Build, $repo)
$buildInfo = Get-Content -LiteralPath (Join-Path $buildDir 'build-info.json') -Raw | ConvertFrom-Json
$name = switch ([string]$buildInfo.brand) {
    'BSKJ' { 'BSKJCharger.exe' }
    'Vina' { 'ChargeStudio.exe' }
    '' { 'ChargeStudio.exe' }
    default { throw "Unsupported build brand: $($buildInfo.brand)" }
}
if ($buildInfo.executable -and $buildInfo.executable -cne $name) {
    throw "Unexpected executable for the build brand: $($buildInfo.executable)"
}
if (!$Output) {
    $Output = if ($name -eq 'BSKJCharger.exe') { 'dist/bskj' } else { 'dist/chargestudio' }
}
$outputDir = [IO.Path]::GetFullPath($Output, $repo)
$bin = Join-Path $Prefix 'bin'
$env:PATH = "$bin;$env:PATH"
$deploy = Join-Path $bin 'windeployqt.exe'
$objdump = Join-Path $bin 'objdump.exe'

# Assemble a complete portable directory before switching the launch path.
$parent = Split-Path -Parent $outputDir
$canonical = @('dist/chargestudio', 'dist/bskj') | ForEach-Object { [IO.Path]::GetFullPath($_, $repo) }
$archiveRoot = if ($outputDir -in $canonical) { Join-Path $repo 'archive/deployments' } else { Join-Path $parent 'archive/deployments' }
if (!$parent -or $outputDir -eq $buildDir -or $buildDir.StartsWith(($outputDir + '\'), [StringComparison]::OrdinalIgnoreCase)) {
    throw "Choose a portable output separate from the source and build directory."
}
if ((Test-Path -LiteralPath $outputDir) -and !(Test-Path -LiteralPath (Join-Path $outputDir $name) -PathType Leaf) -and
    (Get-ChildItem -LiteralPath $outputDir -Force | Select-Object -First 1)) {
    throw "The output directory contains files from another application: $outputDir"
}
$destination = Join-Path $parent ('.chargestudio-stage-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $destination -Force | Out-Null
function Build-PortableDirectory {
    $program = Join-Path $destination $name
    Copy-Item -LiteralPath (Join-Path $buildDir $name) -Destination $program -Force
    Copy-Item -LiteralPath (Join-Path $buildDir 'ChargeStudioMcp.exe') -Destination $destination -Force
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'resources/firmware-catalog') -Destination $destination -Recurse -Force
    $offlineCatalog = Join-Path $outputDir 'archive-catalog.json'
    if (Test-Path -LiteralPath $offlineCatalog -PathType Leaf) {
        Copy-Item -LiteralPath $offlineCatalog -Destination $destination
    }
    & $deploy --release --no-translations --no-compiler-runtime $program
    if ($LASTEXITCODE) { throw "Qt deployment failed for $name" }

    $pending = [System.Collections.Generic.Queue[string]]::new()
    $seen = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    $dependencies = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    Get-ChildItem -LiteralPath $destination -Recurse -File | Where-Object Extension -In '.dll', '.exe' |
        ForEach-Object { $pending.Enqueue($_.FullName) }
    while ($pending.Count) {
        $binary = $pending.Dequeue()
        if (!$seen.Add($binary)) { continue }
        $imports = & $objdump -p $binary
        if ($LASTEXITCODE) { throw "Cannot inspect dependencies of $binary" }
        foreach ($line in $imports) {
            if ($line -notmatch '^\s*DLL Name:\s*(\S+)') { continue }
            $dll = $Matches[1]
            $from = Join-Path $bin $dll
            $to = Join-Path $destination $dll
            if (Test-Path -LiteralPath $from -PathType Leaf) {
                $null = $dependencies.Add($dll)
                if (!(Test-Path -LiteralPath $to)) {
                    Copy-Item -LiteralPath $from -Destination $to
                    $pending.Enqueue($to)
                }
            } elseif (!(Test-Path -LiteralPath $to) -and
                      !(Test-Path -LiteralPath (Join-Path $env:SystemRoot "System32/$dll")) -and
                      $dll -notmatch '^(api-ms-win-|ext-ms-win-)') {
                throw "Missing runtime dependency $dll imported by $binary"
            }
        }
    }

    $licenses = Join-Path $destination 'licenses'
    New-Item -ItemType Directory -Path $licenses -Force | Out-Null
    $packages = & (Join-Path $Prefix '../usr/bin/pacman.exe') -Qoq @(
        $dependencies | ForEach-Object { "/ucrt64/bin/$_" }
    ) 2>$null
    foreach ($package in ($packages | Sort-Object -Unique)) {
        $short = $package -replace '^mingw-w64-ucrt-x86_64-', ''
        $licenseDir = Join-Path $Prefix "share/licenses/$short"
        if (Test-Path -LiteralPath $licenseDir -PathType Container) {
            Copy-Item -LiteralPath $licenseDir -Destination $licenses -Recurse -Force
        }
    }
    $qtLicenses = Join-Path $Prefix 'share/licenses/qt6-base'
    if (Test-Path -LiteralPath $qtLicenses -PathType Container) {
        Copy-Item -LiteralPath $qtLicenses -Destination $licenses -Recurse -Force
    }
    $buildInfo | Add-Member -NotePropertyName executable_sha256 -NotePropertyValue (Get-FileHash -LiteralPath $program).Hash.ToLowerInvariant()
    $buildInfo | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $destination 'build-info.json') -Encoding utf8
}

$lockId = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($outputDir.ToUpperInvariant())))
$lock = [Threading.Mutex]::new($false, "ChargeStudio-deploy-$lockId")
$held = $false
$previous = $null
try {
    try { $held = $lock.WaitOne(0) } catch [Threading.AbandonedMutexException] { $held = $true }
    if (!$held) { throw "Another deployment is updating $outputDir" }
    Build-PortableDirectory
    if (Test-Path -LiteralPath $outputDir) {
        $oldExe = Join-Path $outputDir $name
        $id = if (Test-Path -LiteralPath $oldExe) { (Get-FileHash -LiteralPath $oldExe).Hash.Substring(0, 12) } else { 'empty' }
        [void][IO.Directory]::CreateDirectory($archiveRoot)
        $previous = Join-Path $archiveRoot ("{0}-{1}-{2}" -f (Get-Date -Format 'yyyyMMdd-HHmmss-fffffff'), (Split-Path $outputDir -Leaf), $id)
        [IO.Directory]::Move($outputDir, $previous)
    }
    try { [IO.Directory]::Move($destination, $outputDir) } catch {
        if ($previous -and !(Test-Path -LiteralPath $outputDir)) { [IO.Directory]::Move($previous, $outputDir) }
        throw
    }
} finally {
    if ($held) { $lock.ReleaseMutex() }
    $lock.Dispose()
    if (Test-Path -LiteralPath $destination) {
        $remaining = Get-Item -LiteralPath $destination -Force
        if ($remaining.Parent.FullName -eq $parent -and $remaining.Name -match '^\.chargestudio-stage-[a-f0-9]{32}$' -and
            !($remaining.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            Remove-Item -LiteralPath $remaining.FullName -Force -Recurse
        }
    }
}
if ($previous) { Write-Output "Archived: $previous" }
Write-Output (Join-Path $outputDir $name)
