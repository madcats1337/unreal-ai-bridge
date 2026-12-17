#include "Server/AIBridgeClientConfig.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Server/AIBridgeMcpServer.h"
#include "Util/AIBridgeUtils.h"

namespace AIBridgeClientConfigPrivate
{
	static FString FindNodeExecutable()
	{
		const FString Exe = PLATFORM_WINDOWS ? TEXT("node.exe") : TEXT("node");
		TArray<FString> Dirs;
		FPlatformMisc::GetEnvironmentVariable(TEXT("PATH")).ParseIntoArray(Dirs, PLATFORM_WINDOWS ? TEXT(";") : TEXT(":"), true);
#if PLATFORM_WINDOWS
		Dirs.Add(TEXT("C:/Program Files/nodejs"));
#endif
		for (const FString& Dir : Dirs)
		{
			const FString Candidate = FPaths::Combine(Dir.TrimStartAndEnd().TrimQuotes(), Exe);
			if (FPaths::FileExists(Candidate))
			{
				return FPaths::ConvertRelativePathToFull(Candidate);
			}
		}
		return FString();
	}

	/**
	 * The Claude desktop app only starts local (stdio) servers, so it reaches the editor through the plugin's
	 * bridge script, which keeps running while the editor is closed. The script is copied to a fixed place in
	 * the user folder so one app config serves every project. The app's config file also holds its own
	 * preferences, so it is never edited from here: the entry is printed to paste in.
	 */
	static bool WriteClaudeDesktop(const FString& Url, const FString& AuthToken, FString& OutMessage)
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("UnrealAIBridge"));
		const FString Source = Plugin.IsValid() ? FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("Bridge/unreal-mcp-bridge.mjs")) : FString();
		if (Source.IsEmpty() || !FPaths::FileExists(Source))
		{
			OutMessage = TEXT("Bridge/unreal-mcp-bridge.mjs is missing from the plugin folder; reinstall the plugin.");
			return false;
		}
		FString Home = FPlatformMisc::GetEnvironmentVariable(TEXT("USERPROFILE"));
		if (Home.IsEmpty())
		{
			Home = FPlatformMisc::GetEnvironmentVariable(TEXT("HOME"));
		}
		if (Home.IsEmpty())
		{
			OutMessage = TEXT("Could not find your user folder to put the bridge in.");
			return false;
		}
		FString Target = FPaths::Combine(Home, TEXT(".unreal-ai-bridge"), TEXT("unreal-mcp-bridge.mjs"));
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Target), true);
		if (IFileManager::Get().Copy(*Target, *Source, true, true) != COPY_OK)
		{
			OutMessage = FString::Printf(TEXT("Could not copy the bridge to %s."), *Target);
			return false;
		}

		const FString Node = FindNodeExecutable();
		FString NodeCommand = Node.IsEmpty() ? FString(TEXT("node")) : Node;
		FPaths::MakePlatformFilename(NodeCommand);
		FPaths::MakePlatformFilename(Target);

		TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
		Entry->SetStringField(TEXT("command"), NodeCommand);
		Entry->SetArrayField(TEXT("args"), { MakeShared<FJsonValueString>(Target), MakeShared<FJsonValueString>(Url) });
		if (!AuthToken.IsEmpty())
		{
			// A placeholder: the token itself shouldn't end up in the editor log.
			TSharedPtr<FJsonObject> Env = MakeShared<FJsonObject>();
			Env->SetStringField(TEXT("UNREAL_MCP_TOKEN"), TEXT("<your Auth Token>"));
			Entry->SetObjectField(TEXT("env"), Env);
		}
		TSharedPtr<FJsonObject> Servers = MakeShared<FJsonObject>();
		Servers->SetObjectField(FAIBridgeMcpServer::ClientServerName, Entry);
		TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetObjectField(TEXT("mcpServers"), Servers);

		OutMessage = FString::Printf(
			TEXT("Claude desktop app: copied the bridge to %s.%s\n")
			TEXT("In the app, open Settings > Developer > Edit Config, merge this into claude_desktop_config.json, then quit the app fully and reopen it:\n%s\n")
			TEXT("The bridge keeps running while the editor is closed; the tools work whenever the editor is open.%s"),
			*Target,
			Node.IsEmpty() ? TEXT(" Node.js was not found: install Node.js 18 or later first.") : TEXT(""),
			*AIBridge::JsonToString(Root, true),
			AuthToken.IsEmpty() ? TEXT("") : TEXT("\nReplace <your Auth Token> with the token from Editor Preferences > Plugins > Unreal AI Bridge."));
		return true;
	}

	static bool MergeJsonConfig(const FString& FilePath, const FString& RootKey, const TSharedPtr<FJsonObject>& Entry, FString& OutMessage)
	{
		TSharedPtr<FJsonObject> Root;
		if (FPaths::FileExists(FilePath))
		{
			FString Existing;
			if (FFileHelper::LoadFileToString(Existing, *FilePath) && !Existing.TrimStartAndEnd().IsEmpty())
			{
				Root = AIBridge::ParseJsonObject(Existing);
				if (!Root.IsValid())
				{
					OutMessage = FString::Printf(TEXT("%s exists but is not valid JSON, so it was left alone."), *FilePath);
					return false;
				}
			}
		}
		if (!Root.IsValid())
		{
			Root = MakeShared<FJsonObject>();
		}

		TSharedPtr<FJsonObject> Servers;
		const TSharedPtr<FJsonObject>* ExistingServers = nullptr;
		if (Root->TryGetObjectField(RootKey, ExistingServers) && ExistingServers && ExistingServers->IsValid())
		{
			Servers = *ExistingServers;
		}
		else
		{
			Servers = MakeShared<FJsonObject>();
			Root->SetObjectField(RootKey, Servers);
		}
		Servers->SetObjectField(FAIBridgeMcpServer::ClientServerName, Entry);

		IFileManager::Get().MakeDirectory(*FPaths::GetPath(FilePath), true);
		if (!FFileHelper::SaveStringToFile(AIBridge::JsonToString(Root, true), *FilePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			OutMessage = FString::Printf(TEXT("Could not write %s."), *FilePath);
			return false;
		}
		OutMessage = FString::Printf(TEXT("Wrote %s"), *FilePath);
		return true;
	}

	/** Where to put the Auth Token by hand, for clients whose project config can't reference an environment variable. */
	static FString TokenNote(const FString& Client, const FString& AuthToken)
	{
		return AuthToken.IsEmpty()
			? FString()
			: FString::Printf(TEXT(" Your Auth Token is not in that file, since project files often get committed: add the header \"Authorization: Bearer <your token>\" in %s's MCP settings."), *Client);
	}

	static bool WriteClient(const FString& Client, const FString& Url, const FString& AuthToken, FString& OutMessage)
	{
		// Project files often get committed, so the Auth Token itself is never written into them.
		const FString ProjectDir = AIBridge::GetProjectDir();

		if (Client.Equals(TEXT("ClaudeCode"), ESearchCase::IgnoreCase))
		{
			TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("type"), TEXT("http"));
			Entry->SetStringField(TEXT("url"), Url);
			if (!AuthToken.IsEmpty())
			{
				// Claude Code expands ${VAR} in .mcp.json.
				TSharedPtr<FJsonObject> Headers = MakeShared<FJsonObject>();
				Headers->SetStringField(TEXT("Authorization"), TEXT("Bearer ${UNREAL_MCP_TOKEN}"));
				Entry->SetObjectField(TEXT("headers"), Headers);
			}
			const bool bOk = MergeJsonConfig(ProjectDir + TEXT(".mcp.json"), TEXT("mcpServers"), Entry, OutMessage);
			if (bOk && !AuthToken.IsEmpty())
			{
				OutMessage += TEXT(" It reads your Auth Token from the UNREAL_MCP_TOKEN environment variable: set that before starting Claude Code.");
			}
			return bOk;
		}
		if (Client.Equals(TEXT("Cursor"), ESearchCase::IgnoreCase))
		{
			TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("url"), Url);
			const bool bOk = MergeJsonConfig(ProjectDir + TEXT(".cursor/mcp.json"), TEXT("mcpServers"), Entry, OutMessage);
			OutMessage += bOk ? TokenNote(TEXT("Cursor"), AuthToken) : FString();
			return bOk;
		}
		if (Client.Equals(TEXT("VSCode"), ESearchCase::IgnoreCase))
		{
			TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("type"), TEXT("http"));
			Entry->SetStringField(TEXT("url"), Url);
			const bool bOk = MergeJsonConfig(ProjectDir + TEXT(".vscode/mcp.json"), TEXT("servers"), Entry, OutMessage);
			OutMessage += bOk ? TokenNote(TEXT("VSCode"), AuthToken) : FString();
			return bOk;
		}
		if (Client.Equals(TEXT("Gemini"), ESearchCase::IgnoreCase))
		{
			TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("httpUrl"), Url);
			const bool bOk = MergeJsonConfig(ProjectDir + TEXT(".gemini/settings.json"), TEXT("mcpServers"), Entry, OutMessage);
			OutMessage += bOk ? TokenNote(TEXT("Gemini"), AuthToken) : FString();
			return bOk;
		}
		if (Client.Equals(TEXT("Codex"), ESearchCase::IgnoreCase))
		{
			const FString Path = ProjectDir + TEXT(".codex/config.toml");
			if (FPaths::FileExists(Path))
			{
				OutMessage = FString::Printf(TEXT("%s already exists; add this by hand:\n[mcp_servers.%s]\nurl = \"%s\""), *Path, FAIBridgeMcpServer::ClientServerName, *Url);
				return false;
			}
			const FString Toml = FString::Printf(TEXT("[mcp_servers.%s]\nurl = \"%s\"\n"), FAIBridgeMcpServer::ClientServerName, *Url);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
			if (!FFileHelper::SaveStringToFile(Toml, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			{
				OutMessage = FString::Printf(TEXT("Could not write %s."), *Path);
				return false;
			}
			OutMessage = FString::Printf(TEXT("Wrote %s."), *Path) + TokenNote(TEXT("Codex"), AuthToken);
			return true;
		}
		if (Client.Equals(TEXT("ClaudeDesktop"), ESearchCase::IgnoreCase))
		{
			return WriteClaudeDesktop(Url, AuthToken, OutMessage);
		}
		OutMessage = FString::Printf(TEXT("Unknown client '%s'."), *Client);
		return false;
	}
}

namespace AIBridgeClientConfig
{
	TArray<FString> GetSupportedClients()
	{
		return { TEXT("ClaudeCode"), TEXT("Cursor"), TEXT("VSCode"), TEXT("Gemini"), TEXT("Codex"), TEXT("ClaudeDesktop") };
	}

	bool Generate(const FString& InClient, const FString& Url, const FString& AuthToken, FString& OutSummary)
	{
		const FString Client = InClient.TrimStartAndEnd().IsEmpty() ? TEXT("ClaudeCode") : InClient.TrimStartAndEnd();
		if (Url.IsEmpty())
		{
			OutSummary = TEXT("The MCP server is not running. Start it first (AIBridge.StartServer).");
			return false;
		}

		TArray<FString> Clients;
		if (Client.Equals(TEXT("All"), ESearchCase::IgnoreCase))
		{
			Clients = GetSupportedClients();
		}
		else
		{
			Clients.Add(Client);
		}

		bool bAllOk = true;
		TArray<FString> Lines;
		for (const FString& Each : Clients)
		{
			FString Message;
			bAllOk &= AIBridgeClientConfigPrivate::WriteClient(Each, Url, AuthToken, Message);
			Lines.Add(Message);
		}
		OutSummary = FString::Join(Lines, TEXT("\n"));
		return bAllOk;
	}
}
