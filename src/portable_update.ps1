$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$versionPattern = '^v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$'
$metadata = Join-Path $stage 'release.txt'
$incoming = Join-Path $stage 'incoming'
$assets = @('FEditor.exe', 'clang-format.exe', 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')
$maxPackageBytes = 100MB

function Read-Release {
    $lines = [IO.File]::ReadAllLines($metadata)
    if ($lines.Count -ne 3 -or $lines[0] -cnotmatch $versionPattern -or
        $lines[1] -cnotmatch '^sha256:[a-f0-9]{64}$' -or $lines[2] -cnotmatch '^[0-9]+$') {
        throw 'Invalid release metadata.'
    }
    $size = [long]$lines[2]
    if ($size -le 0 -or $size -gt $maxPackageBytes) { throw 'Invalid package size.' }
    return @{ Tag = $lines[0]; Hash = $lines[1].Substring(7); Size = $size }
}

function Find-Latest {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $headers = @{ 'User-Agent' = 'FEditor'; Accept = 'application/vnd.github+json' }
    $release = Invoke-RestMethod -UseBasicParsing -Headers $headers -TimeoutSec 20 `
        -Uri 'https://api.github.com/repos/cossoledad/FEditor/releases/latest'
    if ($release.draft -or $release.prerelease -or $release.tag_name -cnotmatch $versionPattern) {
        throw 'Unexpected release.'
    }
    $version = $release.tag_name.Substring(1)
    if ([Version]$version -le [Version]$currentVersion) { return }

    $asset = @($release.assets | Where-Object { $_.name -ceq "FEditor-$version-win-x64.zip" })
    if ($asset.Count -ne 1 -or $asset[0].state -ne 'uploaded' -or
        $asset[0].digest -cnotmatch '^sha256:[a-f0-9]{64}$' -or
        $asset[0].size -le 0 -or $asset[0].size -gt $maxPackageBytes) {
        throw 'Portable release asset is missing.'
    }
    [IO.File]::WriteAllLines($metadata, [string[]]@($release.tag_name, $asset[0].digest, $asset[0].size),
        [Text.Encoding]::ASCII)
}

function Prepare-Package {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $release = Read-Release
    $version = $release.Tag.Substring(1)
    if ([Version]$version -le [Version]$currentVersion) { throw 'The package is not newer.' }
    $name = "FEditor-$version-win-x64"
    $zipFile = Join-Path $stage 'portable.zip'
    $uri = "https://github.com/cossoledad/FEditor/releases/download/$($release.Tag)/$name.zip"
    Invoke-WebRequest -UseBasicParsing -Uri $uri -TimeoutSec 120 -OutFile $zipFile
    if ((Get-Item -LiteralPath $zipFile).Length -ne $release.Size -or
        (Get-FileHash -LiteralPath $zipFile -Algorithm SHA256).Hash -ne $release.Hash) {
        throw 'Release package integrity check failed.'
    }

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($zipFile)
    try {
        $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        $expandedBytes = 0L
        foreach ($entry in $archive.Entries) {
            if ($entry.FullName.EndsWith('/')) { continue }
            $relative = $entry.FullName
            if ($relative.StartsWith("$name/", [StringComparison]::Ordinal)) {
                $relative = $relative.Substring($name.Length + 1)
            }
            if ($relative -cnotin $assets -and $relative -cnotmatch '^licenses/[A-Za-z0-9_-]+\.txt$') {
                throw 'Unexpected file in the portable package.'
            }
            $expandedBytes += $entry.Length
            if (!$seen.Add($relative) -or $expandedBytes -gt 2 * $maxPackageBytes) {
                throw 'Invalid portable package.'
            }
            $path = Join-Path $incoming $relative
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $path)
        }
        foreach ($name in $assets) {
            if (!$seen.Contains($name)) { throw 'Incomplete portable package.' }
        }
    } finally {
        $archive.Dispose()
    }
    $candidate = [Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $incoming 'FEditor.exe'))
    if ($candidate.ProductName -cne 'FEditor' -or $candidate.ProductVersion -cne $version) {
        throw 'The executable version does not match the release.'
    }
    [IO.File]::Delete($zipFile)
}

function Install-Package {
    $root = [IO.Path]::GetDirectoryName($executable)
    $backup = Join-Path $stage 'backup'
    $changes = [Collections.Generic.List[object]]::new()
    $restart = $false
    $keepStage = $false
    $lock = $null
    try {
        $parent = Get-Process -Id $ownerPid -ErrorAction SilentlyContinue
        if ($parent -and !$parent.WaitForExit(60000)) { throw 'FEditor is still running.' }
        $name = [IO.Path]::GetFileNameWithoutExtension($executable)
        $timer = [Diagnostics.Stopwatch]::StartNew()
        do {
            $peers = @(Get-Process -Name $name -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $executable })
            if (!$peers.Count) { break }
            if ($timer.ElapsedMilliseconds -ge 60000) { throw 'Another FEditor instance is still running.' }
            Start-Sleep -Milliseconds 200
        } while ($true)
        $restart = $true

        $lockPath = Join-Path ([IO.Path]::GetDirectoryName($stage)) 'install.lock'
        $lock = [IO.File]::Open($lockPath, 'OpenOrCreate', 'Write', 'None')
        $installed = [Diagnostics.FileVersionInfo]::GetVersionInfo($executable)
        if ($installed.ProductVersion -cne $currentVersion) { throw 'FEditor changed while downloading.' }

        $files = @(Get-ChildItem -LiteralPath $incoming -Recurse -File)
        $files = $files | Sort-Object { $_.Name -ceq 'FEditor.exe' }
        foreach ($file in $files) {
            $relative = $file.FullName.Substring($incoming.Length + 1)
            $destination = if ($relative -ceq 'FEditor.exe') { $executable } else { Join-Path $root $relative }
            $previous = Join-Path $backup $relative
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination))
            $existed = [IO.File]::Exists($destination)
            $changes.Add(@{ Destination = $destination; Backup = $previous; Existed = $existed })
            if ($existed) {
                [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($previous))
                [IO.File]::Replace($file.FullName, $destination, $previous)
            } else {
                [IO.File]::Move($file.FullName, $destination)
            }
        }
        Start-Process -FilePath $executable -WorkingDirectory $root
    } catch {
        for ($i = $changes.Count - 1; $i -ge 0; --$i) {
            $change = $changes[$i]
            try {
                if ([IO.File]::Exists($change.Backup)) {
                    if ([IO.File]::Exists($change.Destination)) {
                        [IO.File]::Replace($change.Backup, $change.Destination, "$($change.Backup).failed")
                    } else {
                        [IO.File]::Move($change.Backup, $change.Destination)
                    }
                } elseif (!$change.Existed) {
                    [IO.File]::Delete($change.Destination)
                }
            } catch {
                $keepStage = $true
            }
        }
        if ($restart -and !$keepStage -and [IO.File]::Exists($executable)) {
            try { Start-Process -FilePath $executable -WorkingDirectory $root } catch {}
        }
        if ($keepStage) { $failureMessage += [Environment]::NewLine + $backup }
        Add-Type -AssemblyName System.Windows.Forms
        [void][Windows.Forms.MessageBox]::Show($failureMessage, 'FEditor', 'OK', 'Error')
        throw
    } finally {
        if ($lock) { $lock.Dispose() }
        if (!$keepStage) {
            try { [IO.Directory]::Delete($stage, $true) } catch {}
        }
    }
}

try {
    switch ($phase) {
        'check' { Find-Latest }
        'download' { Prepare-Package }
        'install' { Install-Package }
        default { throw 'Unknown update step.' }
    }
    exit 0
} catch {
    Write-Error $_ -ErrorAction Continue
    exit 1
}
