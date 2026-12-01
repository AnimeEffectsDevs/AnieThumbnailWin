<#
.SYNOPSIS
    Restarts Windows Explorer and reopens the folders that were open before.

.DESCRIPTION
    Captures the filesystem folder of every open File Explorer window, clears
    the per-user Windows thumbnail cache, stops explorer.exe, starts it again,
    waits for the shell to come back, then opens one window per captured folder.

    Windows stores thumbnails in shared per-user thumbcache_*.db databases, so
    the whole thumbnail cache is deleted; cached thumbnails (including .anie)
    are rebuilt on demand. There is no per-extension cache to target.

    Non-filesystem locations (This PC, Quick Access, libraries, control panel,
    etc.) are skipped: they either have no stable path to reopen or are already
    part of the default shell state.

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File .\reload-explorer.ps1

.NOTES
    This closes every open Explorer window and clears all cached thumbnails.
    Save open documents first.
#>

[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

function Clear-ThumbnailCache {
    $directory = Join-Path $env:LOCALAPPDATA 'Microsoft\Windows\Explorer'
    $result = [pscustomobject]@{
        Deleted = 0
        Failed = @()
        Directory = $directory
    }

    if (-not (Test-Path -LiteralPath $directory -PathType Container)) {
        return $result
    }

    $files = @(Get-ChildItem -LiteralPath $directory -Filter 'thumbcache_*.db' -File -ErrorAction SilentlyContinue)
    foreach ($file in $files) {
        $removed = $false
        for ($attempt = 0; $attempt -lt 15; $attempt++) {
            try {
                Remove-Item -LiteralPath $file.FullName -Force -ErrorAction Stop
                $removed = $true
                break
            } catch {
                Start-Sleep -Milliseconds 200
            }
        }
        if ($removed) {
            $result.Deleted++
        } else {
            $result.Failed += $file.Name
        }
    }
    return $result
}

function Get-OpenExplorerFolders {
    $folders = [System.Collections.Generic.List[string]]::new()
    $seen = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)

    try {
        $shell = New-Object -ComObject Shell.Application
        foreach ($window in $shell.Windows()) {
            $path = $null
            try {
                $url = [string]$window.LocationURL
                if ($url -like 'file://*') {
                    $path = ([Uri]$url).LocalPath
                }
            } catch {
                $path = $null
            }

            if (-not $path) {
                try {
                    $candidate = [string]$window.Document.Folder.Self.Path
                    if ($candidate -and -not $candidate.StartsWith('::')) {
                        $path = $candidate
                    }
                } catch {
                    $path = $null
                }
            }

            if (-not $path) { continue }
            if (-not (Test-Path -LiteralPath $path -PathType Container)) { continue }
            $normalized = [System.IO.Path]::GetFullPath($path)
            if ($seen.Add($normalized)) {
                $folders.Add($normalized)
            }
        }
    } catch {
        # Shell COM may be unavailable. Restart Explorer anyway.
    } finally {
        if ($shell) {
            [void][System.Runtime.InteropServices.Marshal]::ReleaseComObject($shell)
        }
    }

    return $folders
}

$folders = @(Get-OpenExplorerFolders)

Write-Host ("Restarting Explorer; reopening {0} folder(s)..." -f $folders.Count)
foreach ($folder in $folders) {
    Write-Host ("  {0}" -f $folder)
}

Stop-Process -Name explorer -Force -ErrorAction SilentlyContinue

# Wait for the shell processes to exit so their thumbnail databases are closed.
for ($i = 0; $i -lt 50; $i++) {
    if (-not (Get-Process -Name explorer -ErrorAction SilentlyContinue)) {
        break
    }
    Start-Sleep -Milliseconds 100
}

$cache = Clear-ThumbnailCache
Write-Host ("Cleared {0} thumbnail cache database(s)." -f $cache.Deleted)
if ($cache.Failed.Count -gt 0) {
    Write-Warning ("Could not delete: {0}" -f ($cache.Failed -join ', '))
    Write-Warning 'Close any program using the thumbnail cache and run the script again.'
}

# Start a fresh shell.
Start-Sleep -Milliseconds 300
Start-Process -FilePath (Join-Path $env:WINDIR 'explorer.exe')

$started = $false
for ($i = 0; $i -lt 50; $i++) {
    if (Get-Process -Name explorer -ErrorAction SilentlyContinue) {
        $started = $true
        break
    }
    Start-Sleep -Milliseconds 100
}

if (-not $started) {
    Write-Error 'Explorer did not restart.'
    exit 1
}

# Give the shell a moment to create its window and namespace before asking it
# to open folders; too early, the first request can be swallowed.
Start-Sleep -Milliseconds 1500

foreach ($folder in $folders) {
    Start-Process -FilePath (Join-Path $env:WINDIR 'explorer.exe') -ArgumentList ('"{0}"' -f $folder)
}

Write-Host 'Explorer reloaded.'
if ($cache.Failed.Count -gt 0) {
    exit 1
}
exit 0
