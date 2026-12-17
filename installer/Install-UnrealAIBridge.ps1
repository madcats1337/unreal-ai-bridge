<#
  Installs the Unreal AI Bridge plugin into an Unreal Engine project.

  Double-click Install.bat, or run:
    powershell -ExecutionPolicy Bypass -File Install-UnrealAIBridge.ps1 [-Project "C:\path\to\MyGame.uproject"]

  It picks the build that matches the project's engine version and copies it to <Project>\Plugins\UnrealAIBridge.
#>
param([string]$Project)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

function Stop-Install([string]$Message) {
    Write-Host ''
    Write-Host $Message -ForegroundColor Red
    exit 1
}

# The builds in this package: folders named UE<major>.<minor> that hold the plugin.
$builds = @{}
foreach ($dir in Get-ChildItem $here -Directory) {
    if ($dir.Name -match '^UE(\d+\.\d+)$' -and (Test-Path (Join-Path $dir.FullName 'UnrealAIBridge\UnrealAIBridge.uplugin'))) {
        $builds[$Matches[1]] = Join-Path $dir.FullName 'UnrealAIBridge'
    }
}
if ($builds.Count -eq 0) {
    Stop-Install 'No plugin builds were found next to this script. Extract the whole zip first, then run Install.bat from the extracted folder.'
}
$available = ($builds.Keys | Sort-Object) -join ' and '
$firstBuild = $builds[($builds.Keys | Sort-Object | Select-Object -First 1)]
$pluginVersion = (Get-Content (Join-Path $firstBuild 'UnrealAIBridge.uplugin') -Raw | ConvertFrom-Json).VersionName
Write-Host "Unreal AI Bridge $pluginVersion installer (builds for Unreal Engine $available)"

# 1. The project.
if (-not $Project) {
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.OpenFileDialog
    $dialog.Title = 'Pick the .uproject file of the project to install Unreal AI Bridge into'
    $dialog.Filter = 'Unreal project (*.uproject)|*.uproject'
    $defaultFolder = Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Unreal Projects'
    if (Test-Path $defaultFolder) {
        $dialog.InitialDirectory = $defaultFolder
    }
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) {
        Stop-Install 'No project was picked, so nothing was installed.'
    }
    $Project = $dialog.FileName
}
if (-not (Test-Path -LiteralPath $Project -PathType Leaf) -or [IO.Path]::GetExtension($Project) -ne '.uproject') {
    Stop-Install "Not a .uproject file: $Project"
}
$Project = (Resolve-Path -LiteralPath $Project).Path
$projectDir = Split-Path -Parent $Project
$projectName = [IO.Path]::GetFileNameWithoutExtension($Project)
try {
    $descriptor = Get-Content -LiteralPath $Project -Raw | ConvertFrom-Json
} catch {
    Stop-Install "Could not read $Project. Is it a valid .uproject file?"
}
Write-Host "Project: $Project"

# 2. The engine version it uses. Launcher installs are named like "5.5"; anything else is asked for.
$association = [string]$descriptor.EngineAssociation
if ($association -match '^(\d+\.\d+)') {
    $engine = $Matches[1]
} else {
    Write-Host "$projectName doesn't name an Epic Games Launcher engine version ('$association')."
    $engine = (Read-Host "Which Unreal Engine version does it use? ($available)").Trim()
}
if (-not $builds.ContainsKey($engine)) {
    Stop-Install ("$projectName uses Unreal Engine $engine, but this package only has builds for $available. " +
        'Ask whoever sent it for a build for your version, or build it from the Source folder (see README.md).')
}

# 3. Unreal must not have the project open: it locks the plugin's files.
$projectKey = $Project.Replace('/', '\').ToLowerInvariant()
$running = Get-CimInstance Win32_Process -Filter "Name='UnrealEditor.exe'" -ErrorAction SilentlyContinue |
    Where-Object { $_.CommandLine -and $_.CommandLine.Replace('/', '\').ToLowerInvariant().Contains($projectKey) }
if ($running) {
    Stop-Install "Unreal Editor has $projectName open. Close it, then run the installer again."
}

# 4. Copy the plugin. A second copy anywhere under Plugins would clash: Unreal refuses duplicate plugins.
$pluginsDir = Join-Path $projectDir 'Plugins'
$target = Join-Path $pluginsDir 'UnrealAIBridge'
$others = Get-ChildItem $pluginsDir -Recurse -Depth 3 -Filter 'UnrealAIBridge.uplugin' -ErrorAction SilentlyContinue |
    Where-Object { $_.DirectoryName -ne $target }
if ($others) {
    Stop-Install "Another copy of the plugin is at $(@($others)[0].DirectoryName). Delete that folder, then run the installer again."
}
if (Test-Path $target) {
    Write-Host 'Replacing the copy that is already installed...'
    try {
        Remove-Item $target -Recurse -Force
    } catch {
        Stop-Install "Could not replace $target. Is Unreal Editor still running? Close it and try again."
    }
}
New-Item -ItemType Directory -Force $pluginsDir | Out-Null
Copy-Item $builds[$engine] $target -Recurse
Get-ChildItem $target -Recurse -File | Unblock-File

$entry = @($descriptor.Plugins) | Where-Object { $_ -and $_.Name -eq 'UnrealAIBridge' }
if ($entry -and -not $entry.Enabled) {
    Write-Host 'Note: this project has Unreal AI Bridge turned off. Turn it on in Edit > Plugins.' -ForegroundColor Yellow
}

Write-Host ''
Write-Host "Installed Unreal AI Bridge $pluginVersion (built for Unreal Engine $engine) into $projectName." -ForegroundColor Green
Write-Host ''
Write-Host 'Next:'
Write-Host "  1. Open $projectName in Unreal Engine $engine. The Output Log should show:"
Write-Host '       LogAIBridge: MCP server listening at http://127.0.0.1:8000/mcp'
Write-Host '  2. Connect Claude. In Unreal''s console (press the ` key), run one of:'
Write-Host '       AIBridge.GenerateClientConfig ClaudeCode      then start Claude Code in the project folder'
Write-Host '       AIBridge.GenerateClientConfig ClaudeDesktop   for the Claude desktop app (needs Node.js)'
Write-Host '     Or chat inside Unreal: Tools > AI Assistant (needs your own Anthropic API credentials).'
Write-Host ''
Write-Host "Guide: $target\README.md"
exit 0
