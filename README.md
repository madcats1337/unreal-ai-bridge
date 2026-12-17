# Unreal AI Bridge

An Unreal Engine 5.5 and 5.7 editor plugin that gives AI full control of the editor. Claude Code, the Claude desktop app and other MCP clients drive it through an MCP server inside the editor, and the **AI Assistant** tab lets you chat with Claude without leaving Unreal.

93 tools cover actors, levels, assets, Blueprints and their graphs, materials, any property or function of any object, editor Python, the console, screenshots of the viewport or any editor window, Play-In-Editor, Live Coding, project files and settings.

## Install

1. Download `UnrealAIBridge-<version>-Win64.zip` from the [latest release](https://github.com/madcats1337/unreal-ai-bridge/releases/latest).
2. Extract it, close Unreal Editor, double-click `Install.bat` and pick your project's `.uproject` file.
3. Open the project. The Output Log shows `LogAIBridge: MCP server listening at http://127.0.0.1:8000/mcp`.

Needs Windows and Unreal Engine 5.5 or 5.7 from the Epic Games Launcher (any 5.5.x or 5.7.x). No Visual Studio needed. `INSTALL.txt` in the zip explains how to connect Claude.

## Documentation

[UnrealAIBridge/README.md](UnrealAIBridge/README.md) covers connecting Claude Code and the Claude desktop app, the in-editor chat, the toolsets, settings, safety and troubleshooting.

## Making a release

`Package-UnrealAIBridge.ps1` builds the plugin for each Epic Games Launcher install of Unreal Engine 5.5 and 5.7 it finds (or the engine folders you pass with `-Engines`) and writes `dist\UnrealAIBridge-<version>-Win64.zip` with the installer. Bump `VersionName` in `UnrealAIBridge/UnrealAIBridge.uplugin` first. Building needs Visual Studio 2022 with the C++ workload and the .NET Framework 4.8 SDK.

## Layout

- `UnrealAIBridge/`: the plugin (C++ source, the Claude desktop bridge script, agent skills)
- `installer/`: `Install.bat`, `Install-UnrealAIBridge.ps1` and `INSTALL.txt`, copied into each release zip
- `Package-UnrealAIBridge.ps1`: builds a release zip
