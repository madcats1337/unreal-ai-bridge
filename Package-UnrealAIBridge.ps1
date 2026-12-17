<#
.SYNOPSIS
  Builds Unreal AI Bridge for each engine you list and makes the zip you share with friends.

.DESCRIPTION
  Without -Engines it builds for every Epic Games Launcher install of Unreal Engine 5.5 and 5.7 it finds.
  For every engine root it runs RunUAT BuildPlugin, then puts each build in UE<major>.<minor>\UnrealAIBridge
  (without build leftovers and debug symbols) next to Install.bat, Install-UnrealAIBridge.ps1 and INSTALL.txt,
  and zips that as dist\UnrealAIBridge-<VersionName>-Win64.zip. Bump VersionName in UnrealAIBridge.uplugin
  for a new release.

.EXAMPLE
  .\Package-UnrealAIBridge.ps1
  .\Package-UnrealAIBridge.ps1 -Engines "D:\Epic Games\UE_5.5", "D:\Epic Games\UE_5.7"
#>
param(
    [string[]]$Engines,
    [string]$PluginDir = (Join-Path $PSScriptRoot 'UnrealAIBridge'),
    [string]$InstallerDir = (Join-Path $PSScriptRoot 'installer'),
    [string]$OutDir = (Join-Path $PSScriptRoot 'dist'),
    [string]$WorkDir = (Join-Path $env:TEMP 'UnrealAIBridge-package')
)

$ErrorActionPreference = 'Stop'

# Engine versions the plugin is built and tested for.
$SupportedVersions = @('5.5', '5.7')

function Find-LauncherEngines {
    $roots = @()
    $manifests = 'C:\ProgramData\Epic\EpicGamesLauncher\Data\Manifests'
    if (Test-Path $manifests) {
        foreach ($item in Get-ChildItem $manifests -Filter '*.item') {
            $manifest = Get-Content $item.FullName -Raw | ConvertFrom-Json
            if ($manifest.AppName -match '^UE_\d') {
                $roots += $manifest.InstallLocation
            }
        }
    }
    $installed = 'C:\ProgramData\Epic\UnrealEngineLauncher\LauncherInstalled.dat'
    if (Test-Path $installed) {
        foreach ($entry in (Get-Content $installed -Raw | ConvertFrom-Json).InstallationList) {
            if ($entry.AppName -match '^UE_\d') {
                $roots += $entry.InstallLocation
            }
        }
    }
    foreach ($version in $SupportedVersions) {
        $roots += Join-Path $env:ProgramFiles "Epic Games\UE_$version"
    }
    $found = [ordered]@{}
    foreach ($root in $roots) {
        $buildFile = Join-Path $root 'Engine\Build\Build.version'
        if (-not $root -or -not (Test-Path $buildFile)) {
            continue
        }
        $build = Get-Content $buildFile -Raw | ConvertFrom-Json
        $version = "$($build.MajorVersion).$($build.MinorVersion)"
        if ($SupportedVersions -contains $version -and -not $found.Contains($version)) {
            $found[$version] = $root
        }
    }
    return @($found.Values)
}

if (-not $Engines -or $Engines.Count -eq 0) {
    $Engines = Find-LauncherEngines
    if ($Engines.Count -eq 0) {
        throw "No Epic Games Launcher install of Unreal Engine $($SupportedVersions -join ' or ') was found. Pass the engine folders with -Engines."
    }
    Write-Host "Found Unreal Engine installs: $($Engines -join ', ')"
}

$uplugin = Join-Path $PluginDir 'UnrealAIBridge.uplugin'
$version = (Get-Content $uplugin -Raw | ConvertFrom-Json).VersionName
$name = "UnrealAIBridge-$version"
$stage = Join-Path $WorkDir $name
if (Test-Path $WorkDir) {
    Remove-Item $WorkDir -Recurse -Force
}
New-Item -ItemType Directory -Force $stage | Out-Null

$built = @()
foreach ($engine in $Engines) {
    $buildVersion = Get-Content (Join-Path $engine 'Engine\Build\Build.version') -Raw | ConvertFrom-Json
    $ue = "$($buildVersion.MajorVersion).$($buildVersion.MinorVersion)"
    $package = Join-Path $WorkDir "build-UE$ue\UnrealAIBridge"
    $log = Join-Path $WorkDir "build-UE$ue.log"
    Write-Host "Building Unreal AI Bridge $version for Unreal Engine $ue ($engine)..."
    & (Join-Path $engine 'Engine\Build\BatchFiles\RunUAT.bat') BuildPlugin "-Plugin=$uplugin" "-Package=$package" -TargetPlatforms=Win64 -Rocket *> $log
    if ($LASTEXITCODE -ne 0) {
        throw "The build for Unreal Engine $ue failed; see $log"
    }
    $warnings = @(Select-String -Path $log -Pattern 'warning C\d+')
    if ($warnings.Count -gt 0) {
        Write-Warning "The build for Unreal Engine $ue has $($warnings.Count) compiler warnings; see $log"
    }

    $target = Join-Path $stage "UE$ue\UnrealAIBridge"
    New-Item -ItemType Directory -Force $target | Out-Null
    Copy-Item (Join-Path $package '*') $target -Recurse -Exclude 'Intermediate'
    Get-ChildItem $target -Recurse -Filter '*.pdb' | Remove-Item -Force
    $built += $ue
}

# Installer files. Windows tools expect CRLF in .bat and .txt files.
$engineList = ($built | Sort-Object) -join ' or '
foreach ($file in Get-ChildItem $InstallerDir -File) {
    $text = [IO.File]::ReadAllText($file.FullName).Replace('{VERSION}', $version).Replace('{ENGINES}', $engineList)
    if ($file.Extension -in '.bat', '.txt') {
        $text = $text.Replace("`r`n", "`n").Replace("`n", "`r`n")
    }
    [IO.File]::WriteAllText((Join-Path $stage $file.Name), $text, (New-Object System.Text.UTF8Encoding $false))
}

New-Item -ItemType Directory -Force $OutDir | Out-Null
$zip = Join-Path $OutDir "$name-Win64.zip"
if (Test-Path $zip) {
    Remove-Item $zip -Force
}
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory($stage, $zip, [IO.Compression.CompressionLevel]::Optimal, $true)
Write-Host ''
Write-Host ("Made {0} ({1:N1} MB) with builds for Unreal Engine {2}." -f $zip, ((Get-Item $zip).Length / 1MB), $engineList)
