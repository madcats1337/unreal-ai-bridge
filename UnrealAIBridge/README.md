# Unreal AI Bridge

An Unreal Engine 5.5 and 5.7 editor plugin that gives AI full control of the editor, two ways:

- **MCP server inside the editor.** Claude Code (and Claude Desktop, Cursor, VS Code, Gemini CLI, Codex) connects to `http://127.0.0.1:8000/mcp` and drives the editor. It speaks the same interface as Epic's `unreal-mcp` server, so the **Unreal Engine Skills for Claude Code** plugin works with it as is.
- **AI Assistant tab.** Chat with Claude inside the editor. It uses the same tools.

Both share 93 tools in 15 toolsets: actors, levels, assets, Blueprints and their graphs, materials, any property or function of any object, editor Python, the console, screenshots and the viewport camera, Play-In-Editor, Live Coding, project files, plugins and settings.

## Requirements

- **Windows and Unreal Engine 5.5 or 5.7** from the Epic Games Launcher (any 5.5.x or 5.7.x). `Binaries/Win64` is prebuilt for one of them, so a Blueprint-only project needs no compiler; the release zip has a copy for each.
- Only to change the C++ or build it for another engine version: Visual Studio 2022 or its Build Tools with the **Desktop development with C++** workload **and the .NET Framework 4.6.2+ SDK** (Unreal needs that SDK for any C++ editor build; without it the build stops with *"Could not find NetFxSDK install dir"*).
- The Python Editor Script Plugin and Editor Scripting Utilities are enabled automatically.

## Install

With the release zip: close Unreal Editor, double-click `Install.bat` and pick your project's `.uproject`. It copies the build for your project's engine version into `<YourProject>/Plugins/UnrealAIBridge/`.

By hand:

1. Copy the `UnrealAIBridge` folder built for your engine version into your project: `<YourProject>/Plugins/UnrealAIBridge/`.
2. Open the project. The prebuilt module loads directly.
3. In the Output Log you should see:
   `LogAIBridge: MCP server listening at http://127.0.0.1:8000/mcp`

To build the plugin yourself from the command line:

```powershell
& "<UE_5.5>\Engine\Build\BatchFiles\RunUAT.bat" BuildPlugin -Plugin="<path>\UnrealAIBridge\UnrealAIBridge.uplugin" -Package="<output folder>" -TargetPlatforms=Win64
```

## Use it from Claude Code

1. In the editor console (press `` ` ``), run `AIBridge.GenerateClientConfig ClaudeCode`. It writes `.mcp.json` next to your `.uproject`.
   (Or run `claude mcp add --transport http unreal-mcp http://127.0.0.1:8000/mcp` in the project folder.)
2. Start Claude Code in the project folder and approve the `unreal-mcp` server. `/mcp` should list it as connected.
3. Ask for anything, for example:
   - "List the actors in this level."
   - "Block out a small arena with lights, then take a screenshot."
   - "Make BP_JumpPad: a box trigger that launches the player upwards, place three of them."

With the **unreal-engine-skills-for-claude-code** plugin installed, Claude follows Epic's `unreal-mcp` workflow: `list_toolsets`, `describe_toolset`, then `call_tool`. The `ModelContextProtocol.*` console commands from Epic's docs work here as aliases; they are skipped if another plugin already owns them.

Other clients: `AIBridge.GenerateClientConfig All` writes configs for Cursor, VS Code, Gemini CLI and Codex, and sets up the Claude desktop app's bridge (below).

## Use it from the Claude desktop app

The chat in the Claude desktop app can drive the editor too. It needs Node.js 18 or later.

1. In the editor console, run `AIBridge.GenerateClientConfig ClaudeDesktop`. It copies the plugin's bridge script to `%USERPROFILE%\.unreal-ai-bridge\` and prints the entry to add.
2. In the Claude app, open **Settings > Developer > Edit Config**, merge the entry into `claude_desktop_config.json`, then quit the app fully (from its tray icon) and reopen it.

The bridge keeps running while Unreal is closed, so the app can start first: the tools work whenever the editor is open, and until then they answer that it isn't running. One entry serves every project on port 8000.

Claude Code and the Claude desktop app run on your claude.ai plan. The AI Assistant tab below always uses the API. claude.ai in a web browser can't reach the server: its connectors connect from Anthropic's servers, not from your PC.

## Use the in-editor chat

Open **Tools > AI Assistant**, or click the **AI** button in the level editor toolbar. Type what you want; Claude works through the tools, shows each step, and can look at the viewport or any editor window with screenshots. **Stop** halts it after the current step.

Claude needs credentials. The plugin uses the first one it finds:

1. Your Anthropic sign-in from the `ant` CLI. On Windows, get it from the Windows zip on its [releases page](https://github.com/anthropics/anthropic-cli/releases) (or `go install github.com/anthropics/anthropic-cli/v2/cmd/ant@latest`), run `ant auth login` in a terminal, and sign in to the Claude Console in the browser tab that opens. That account is separate from claude.ai, and usage is billed to the Console organization. Max, Ultra and Team plans include monthly API credits that you link to a Console organization on claude.ai (Settings > Billing); Free, Pro and Enterprise plans don't.
2. Or an API key from the Claude Console, either in **Editor Preferences > Plugins > Unreal AI Bridge > Anthropic Api Key** or in the `ANTHROPIC_API_KEY` environment variable. (`ANTHROPIC_AUTH_TOKEN` also works.)

If you also use Claude Code: should it warn that its own `/login` is expiring or has ended, run `/login` there before going on. Otherwise Claude Code can switch to the `ant` sign-in without asking, which sends that conversation to the Console organization and bills it.

The default model is `claude-opus-5-5` at **Medium** effort. Both can be changed in the settings. Requests use prompt caching, and if Claude's safety classifier declines a request, it is retried on Anthropic's recommended fallback model (turn off with *Enable Refusal Fallback*).

## Toolsets

| Toolset | What the AI can do |
|---|---|
| EditorTools | Editor/project info, selection, focus viewport, open asset editors, undo/redo, save all, toast notifications |
| ConsoleTools | Run console commands (editor or game), read/write/search console variables |
| LogTools | Read the Output Log, filtered by severity, category and text |
| ObjectTools | Read/write **any** property and call **any** function on actors, components, assets, class defaults, settings and subsystems; find objects and classes |
| ActorTools | List, inspect, spawn (from classes or assets), delete, duplicate, transform, rename, folders, tags, attach, add/remove components, raycast |
| LevelTools | Level info and sublevels, new level (empty/basic/open world/template), open, save and save as |
| AssetTools | Search, inspect (tags, dependencies, referencers), create any asset type via its factory, import files, duplicate, rename/move, delete, save, folders |
| BlueprintTools | Create Blueprints, variables, components, functions, interfaces; read graphs; add nodes (events, calls, variables, branches, casts, macros, structs, comments, any node class); connect pins, set defaults; compile with errors returned |
| MaterialTools | Read material graphs, add/connect/delete expressions, wire material outputs, recompile, material instance parameters and parent, assign materials |
| ViewportTools | Screenshot of the level viewport, the running game or the whole editor window, including Blueprint graphs, panels and dialogs (returned as an image); get/set the camera |
| PlayTools | Start (viewport/new window/simulate; at the PlayerStart, the camera or any location), stop, pause, play state |
| PythonTools | Run editor Python with the full `unreal` module |
| ProjectTools | List/read/write project files, list and enable plugins, find settings objects, restart the editor |
| LiveCodingToolset | Compile C++ changes with Live Coding and return the compiler log |
| AgentSkillToolset | Project "skills": Markdown instructions in `<Project>/AgentSkills/<name>/SKILL.md` that teach the AI your conventions |

Each tool call that changes the level or assets is one undo step (**Ctrl+Z**). File writes, saves, asset deletion and Python are not undoable.

## Console commands

| Command | Does |
|---|---|
| `AIBridge.StartServer [port]` | Start the MCP server |
| `AIBridge.StopServer` | Stop it |
| `AIBridge.Status` | Show the URL and toolsets |
| `AIBridge.GenerateClientConfig <ClaudeCode\|Cursor\|VSCode\|Gemini\|Codex\|ClaudeDesktop\|All>` | Write client config |
| `AIBridge.RefreshTools` | Re-register the toolsets |
| `AIBridge.OpenChat [message]` | Open the AI Assistant tab; with a message, also send it there |
| `AIBridge.Ask <message>` | Talk to Claude without the chat window; the conversation goes to the Output Log (`AIBridge.Ask reset` starts over) |

Launch options: `-AIBridgeStartServer`, `-AIBridgeNoServer`, `-AIBridgePort=8001` (Epic's `-ModelContextProtocolStartServer` / `-ModelContextProtocolPort=` also work).

## Settings

**Editor Preferences > Plugins > Unreal AI Bridge.** They are stored per user, in `Saved/Config`, so keys don't end up in source control.

- **MCP server**
  - Auto start (default on)
  - Port (8000) and URL path (`/mcp`)
  - Tool search: on advertises only the 3 meta-tools; off lists all 93 tools directly
  - Optional bearer token
  - Allow remote connections (default off)
- **Claude chat:** API key, model, effort, max tokens, max steps per message, refusal fallback, extra instructions for your project
- **Tools:**
  - Allow file access outside the project (default off)
  - Screenshot width (1280)
  - Log every tool call (`LogAIBridge`)

## Safety

Giving AI full control means it can run any code in your editor (Python), change or delete assets, and write files. So:

- Commit or back up your project before long AI sessions, and review the changes after.
- The server only listens on `127.0.0.1` and only accepts JSON requests whose `Host` and `Origin` name this machine, which blocks websites and DNS-rebinding tricks. Any program running on your PC can still connect, so set **Auth Token** if that matters to you. `GenerateClientConfig` never writes the token into project files: the Claude Code entry reads it from the `UNREAL_MCP_TOKEN` environment variable, and for other clients it tells you where to add it.
- **Allow File Access Outside Project** (off by default) keeps the file and import tools inside the project folder. It's a guardrail, not a sandbox: editor Python can reach any file.
- In Claude Code, every call goes through the `call_tool` tool, so approving it once approves all editor actions for that session.

## Extending

Register your own tools from any editor module:

```cpp
#include "AIBridgeToolRegistry.h"

FAIBridgeToolset Set(TEXT("MyGameTools"), TEXT("Spawns and tunes enemy waves in MyGame."));
Set.AddTool(TEXT("spawn_wave"), TEXT("Spawns a wave of enemies around the player start."),
    FAIBridgeSchema().Int(TEXT("count"), TEXT("Number of enemies."), true),
    [](const FAIBridgeArgs& Args)
    {
        const int32 Count = Args.GetInt(TEXT("count"));
        // ...
        return FAIBridgeResult::Message(FString::Printf(TEXT("Spawned %d enemies."), Count));
    });
FAIBridgeToolRegistry::Get().RegisterToolset(MoveTemp(Set));
```

From Python or Editor Utility Blueprints:

```python
import unreal, json
print(unreal.AIBridgeScriptLibrary.call_tool("ActorTools", "list_actors", json.dumps({"limit": 5})))
```

Teach the AI your project's conventions with skills: ask it to "create a skill that explains our naming rules", or add `AgentSkills/<name>/SKILL.md` yourself. The plugin ships one skill, `unreal-ai-bridge-basics`, with Blueprint pin names and material node details.

## Troubleshooting

- **Port 8000 in use.** Change the port in settings (or run `AIBridge.StartServer 8001`), then run `AIBridge.GenerateClientConfig ClaudeCode` again. Running two editors at once? Give each its own port.
- **Build fails with "Could not find NetFxSDK install dir".** In the Visual Studio Installer, choose *Modify* and then *Individual components*, and add **.NET Framework 4.8 SDK** (or 4.6.2+).
- **Tool calls hang.** The editor is busy (shader compiling, a modal dialog, loading). They continue when it's free.
- **Screenshots are black.** The level has no lights, or the editor window is minimized.
- **Claude Code doesn't see the tools.** Check that the editor is running and the Output Log shows the server URL, then reconnect with `/mcp`.
- **The Claude desktop app shows `unreal-mcp` as failed.** Check that Node.js 18 or later is installed and that the bridge path in the entry exists; `AIBridge.GenerateClientConfig ClaudeDesktop` reinstalls it.
