#include "UnrealAIBridgeModule.h"

#include "AIBridgeSettings.h"
#include "AIBridgeToolRegistry.h"
#include "Chat/AIBridgeChatSession.h"
#include "Chat/SAIBridgeChatPanel.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"
#include "Server/AIBridgeClientConfig.h"
#include "Server/AIBridgeMcpServer.h"
#include "Styling/AppStyle.h"
#include "ToolMenus.h"
#include "Tools/AIBridgeToolsets.h"
#include "Util/AIBridgeLogCapture.h"
#include "Widgets/Docking/SDockTab.h"
#include "WorkspaceMenuStructure.h"
#include "WorkspaceMenuStructureModule.h"
#include "Engine/Engine.h"

#define LOCTEXT_NAMESPACE "UnrealAIBridge"

const FName FUnrealAIBridgeModule::ChatTabName(TEXT("AIBridgeChat"));

FUnrealAIBridgeModule::FUnrealAIBridgeModule() = default;

// Defined here, where FAIBridgeMcpServer is a complete type.
FUnrealAIBridgeModule::~FUnrealAIBridgeModule() = default;

FUnrealAIBridgeModule& FUnrealAIBridgeModule::Get()
{
	return FModuleManager::LoadModuleChecked<FUnrealAIBridgeModule>(TEXT("UnrealAIBridge"));
}

bool FUnrealAIBridgeModule::IsAvailable()
{
	return FModuleManager::Get().IsModuleLoaded(TEXT("UnrealAIBridge"));
}

void FUnrealAIBridgeModule::StartupModule()
{
	FAIBridgeLogCapture::Get().Install();
	RegisterBuiltinToolsets();
	RegisterConsoleCommands();

	if (IsRunningCommandlet() || !GIsEditor)
	{
		return;
	}

	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(ChatTabName, FOnSpawnTab::CreateRaw(this, &FUnrealAIBridgeModule::SpawnChatTab))
		.SetDisplayName(LOCTEXT("ChatTabTitle", "AI Assistant"))
		.SetTooltipText(LOCTEXT("ChatTabTooltip", "Chat with Claude. It can see and change anything in your project."))
		.SetGroup(WorkspaceMenu::GetMenuStructure().GetToolsCategory())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Comment"));

	UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this, &FUnrealAIBridgeModule::RegisterMenus));

	if (GEngine && GEngine->IsInitialized())
	{
		OnPostEngineInit();
	}
	else
	{
		PostEngineInitHandle = FCoreDelegates::OnPostEngineInit.AddRaw(this, &FUnrealAIBridgeModule::OnPostEngineInit);
	}
}

void FUnrealAIBridgeModule::ShutdownModule()
{
	FCoreDelegates::OnPostEngineInit.Remove(PostEngineInitHandle);

	if (ConsoleChat.IsValid())
	{
		ConsoleChat->Cancel();
		ConsoleChat.Reset();
	}
	StopServer();
	Server.Reset();

	UnregisterConsoleCommands();

	if (UObjectInitialized() && UToolMenus::TryGet())
	{
		UToolMenus::UnRegisterStartupCallback(this);
		UToolMenus::UnregisterOwner(this);
	}
	if (FSlateApplication::IsInitialized())
	{
		FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(ChatTabName);
	}

	FAIBridgeToolRegistry::Get().UnregisterAll();
	FAIBridgeLogCapture::Get().Uninstall();
}

void FUnrealAIBridgeModule::OnPostEngineInit()
{
	if (bStarted)
	{
		return;
	}
	bStarted = true;

	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	bool bStart = Settings->bAutoStartServer;
	if (FParse::Param(FCommandLine::Get(), TEXT("AIBridgeStartServer")) || FParse::Param(FCommandLine::Get(), TEXT("ModelContextProtocolStartServer")))
	{
		bStart = true;
	}
	if (FParse::Param(FCommandLine::Get(), TEXT("AIBridgeNoServer")))
	{
		bStart = false;
	}

	int32 Port = 0;
	if (!FParse::Value(FCommandLine::Get(), TEXT("AIBridgePort="), Port))
	{
		FParse::Value(FCommandLine::Get(), TEXT("ModelContextProtocolPort="), Port);
	}

	if (bStart)
	{
		FString Error;
		if (!StartServer(Port, Error))
		{
			UE_LOG(LogAIBridge, Error, TEXT("MCP server did not start: %s"), *Error);
		}
	}
	else
	{
		UE_LOG(LogAIBridge, Display, TEXT("MCP server is off. Start it with the console command AIBridge.StartServer, or turn on Auto Start in Editor Preferences > Plugins > Unreal AI Bridge."));
	}
}

bool FUnrealAIBridgeModule::StartServer(int32 Port, FString& OutError)
{
	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	if (Port <= 0)
	{
		Port = Settings->ServerPort;
	}
	if (Server.IsValid() && Server->IsRunning() && Server->GetPort() == Port)
	{
		return true;
	}
	if (!Server.IsValid())
	{
		Server = MakeUnique<FAIBridgeMcpServer>();
	}
	if (!Server->Start(Port, Settings->ServerUrlPath, OutError))
	{
		return false;
	}
	UE_LOG(LogAIBridge, Display, TEXT("MCP server listening at %s (%d tools in %d toolsets). Connect Claude Code with: claude mcp add --transport http %s %s   or run AIBridge.GenerateClientConfig ClaudeCode"),
		*Server->GetUrl(),
		[]() { int32 Count = 0; for (const FAIBridgeToolset& Set : FAIBridgeToolRegistry::Get().GetToolsets()) { Count += Set.Tools.Num(); } return Count; }(),
		FAIBridgeToolRegistry::Get().GetToolsets().Num(),
		FAIBridgeMcpServer::ClientServerName,
		*Server->GetUrl());
	return true;
}

void FUnrealAIBridgeModule::StopServer()
{
	if (Server.IsValid() && Server->IsRunning())
	{
		Server->Stop();
		UE_LOG(LogAIBridge, Display, TEXT("MCP server stopped."));
	}
}

bool FUnrealAIBridgeModule::RestartServer(FString& OutError)
{
	const bool bWasRunning = IsServerRunning();
	StopServer();
	if (!bWasRunning)
	{
		return true;
	}
	return StartServer(0, OutError);
}

bool FUnrealAIBridgeModule::IsServerRunning() const
{
	return Server.IsValid() && Server->IsRunning();
}

FString FUnrealAIBridgeModule::GetServerUrl() const
{
	return IsServerRunning() ? Server->GetUrl() : FString();
}

void FUnrealAIBridgeModule::RegisterBuiltinToolsets()
{
	AIBridgeTools::RegisterAll(FAIBridgeToolRegistry::Get());
}

void FUnrealAIBridgeModule::RefreshTools()
{
	FAIBridgeToolRegistry::Get().UnregisterAll();
	RegisterBuiltinToolsets();
	UE_LOG(LogAIBridge, Display, TEXT("Toolsets refreshed: %d toolsets."), FAIBridgeToolRegistry::Get().GetToolsets().Num());
}

void FUnrealAIBridgeModule::RegisterConsoleCommands()
{
	IConsoleManager& ConsoleManager = IConsoleManager::Get();

	auto Register = [this, &ConsoleManager](const FString& Name, const TCHAR* Help, const FConsoleCommandWithArgsDelegate& Delegate)
	{
		// Never take over a command another plugin owns (e.g. Epic's ModelContextProtocol plugin in newer engines).
		if (ConsoleManager.FindConsoleObject(*Name))
		{
			return;
		}
		if (IConsoleObject* Object = ConsoleManager.RegisterConsoleCommand(*Name, Help, Delegate, ECVF_Default))
		{
			ConsoleObjects.Add(Object);
		}
	};

	for (const TCHAR* Prefix : { TEXT("AIBridge"), TEXT("ModelContextProtocol") })
	{
		Register(FString::Printf(TEXT("%s.StartServer"), Prefix),
			TEXT("Starts the Unreal AI Bridge MCP server. Optional argument: port."),
			FConsoleCommandWithArgsDelegate::CreateLambda([this](const TArray<FString>& Args)
			{
				const int32 Port = Args.Num() > 0 ? FCString::Atoi(*Args[0]) : 0;
				FString Error;
				if (StartServer(Port, Error))
				{
					UE_LOG(LogAIBridge, Display, TEXT("MCP server running at %s"), *GetServerUrl());
				}
				else
				{
					UE_LOG(LogAIBridge, Error, TEXT("%s"), *Error);
				}
			}));

		Register(FString::Printf(TEXT("%s.StopServer"), Prefix),
			TEXT("Stops the Unreal AI Bridge MCP server."),
			FConsoleCommandWithArgsDelegate::CreateLambda([this](const TArray<FString>&)
			{
				StopServer();
			}));

		Register(FString::Printf(TEXT("%s.RefreshTools"), Prefix),
			TEXT("Re-registers the Unreal AI Bridge toolsets."),
			FConsoleCommandWithArgsDelegate::CreateLambda([this](const TArray<FString>&)
			{
				RefreshTools();
			}));

		Register(FString::Printf(TEXT("%s.GenerateClientConfig"), Prefix),
			TEXT("Writes MCP client config next to the .uproject. Argument: ClaudeCode (default), Cursor, VSCode, Gemini, Codex, ClaudeDesktop or All."),
			FConsoleCommandWithArgsDelegate::CreateLambda([this](const TArray<FString>& Args)
			{
				FString Summary;
				const bool bOk = AIBridgeClientConfig::Generate(Args.Num() > 0 ? Args[0] : TEXT("ClaudeCode"), GetServerUrl(), UAIBridgeSettings::Get()->AuthToken, Summary);
				if (bOk)
				{
					UE_LOG(LogAIBridge, Display, TEXT("%s"), *Summary);
				}
				else
				{
					UE_LOG(LogAIBridge, Warning, TEXT("%s"), *Summary);
				}
			}));
	}

	Register(TEXT("AIBridge.Status"),
		TEXT("Prints the Unreal AI Bridge server status and toolsets."),
		FConsoleCommandWithArgsDelegate::CreateLambda([this](const TArray<FString>&)
		{
			UE_LOG(LogAIBridge, Display, TEXT("MCP server: %s"), IsServerRunning() ? *GetServerUrl() : TEXT("stopped"));
			for (const FAIBridgeToolset& Set : FAIBridgeToolRegistry::Get().GetToolsets())
			{
				UE_LOG(LogAIBridge, Display, TEXT("  %s (%d tools)"), *Set.Name, Set.Tools.Num());
			}
		}));

	Register(TEXT("AIBridge.OpenChat"),
		TEXT("Opens the AI Assistant chat tab. With a message, also sends it there: AIBridge.OpenChat Add a sky light."),
		FConsoleCommandWithArgsDelegate::CreateLambda([this](const TArray<FString>& Args)
		{
			OpenChatTab();
			const FString Message = FString::Join(Args, TEXT(" ")).TrimStartAndEnd();
			if (!Message.IsEmpty())
			{
				TSharedPtr<SAIBridgeChatPanel> Panel = ChatPanel.Pin();
				if (!Panel.IsValid() || !Panel->SubmitPrompt(Message))
				{
					UE_LOG(LogAIBridge, Warning, TEXT("The AI Assistant is still answering; send the message when it has finished."));
				}
			}
		}));

	Register(TEXT("AIBridge.Ask"),
		TEXT("Sends a message to Claude without the chat window (same settings and tools); the conversation is printed to the Output Log. AIBridge.Ask reset starts over."),
		FConsoleCommandWithArgsDelegate::CreateLambda([this](const TArray<FString>& Args)
		{
			const FString Prompt = FString::Join(Args, TEXT(" ")).TrimStartAndEnd();
			if (Prompt.IsEmpty())
			{
				UE_LOG(LogAIBridge, Display, TEXT("Usage: AIBridge.Ask <message>   (AIBridge.Ask reset starts a new conversation)"));
				return;
			}
			if (Prompt.Equals(TEXT("reset"), ESearchCase::IgnoreCase))
			{
				if (ConsoleChat.IsValid())
				{
					ConsoleChat->Reset();
				}
				UE_LOG(LogAIBridge, Display, TEXT("[chat] New conversation."));
				return;
			}
			if (!ConsoleChat.IsValid())
			{
				ConsoleChat = MakeShared<FAIBridgeChatSession>();
				ConsoleChat->OnItem.AddLambda([](const FAIBridgeChatItem& Item)
				{
					const TCHAR* Kind = TEXT("info");
					switch (Item.Kind)
					{
					case EAIBridgeChatItemKind::User: Kind = TEXT("you"); break;
					case EAIBridgeChatItemKind::Assistant: Kind = TEXT("claude"); break;
					case EAIBridgeChatItemKind::Progress: Kind = TEXT("progress"); break;
					case EAIBridgeChatItemKind::ToolCall: Kind = TEXT("tool"); break;
					case EAIBridgeChatItemKind::ToolResult: Kind = Item.bIsError ? TEXT("tool failed") : TEXT("tool result"); break;
					case EAIBridgeChatItemKind::Error: Kind = TEXT("error"); break;
					default: break;
					}
					UE_LOG(LogAIBridge, Display, TEXT("[chat:%s] %s"), Kind, *Item.Text.Left(4000));
				});
				ConsoleChat->OnStateChanged.AddLambda([this]()
				{
					if (ConsoleChat.IsValid() && !ConsoleChat->IsBusy())
					{
						UE_LOG(LogAIBridge, Display, TEXT("[chat:status] %s"), *ConsoleChat->GetStatus());
					}
				});
			}
			if (ConsoleChat->IsBusy())
			{
				UE_LOG(LogAIBridge, Warning, TEXT("[chat] Still working on the previous message."));
				return;
			}
			ConsoleChat->Send(Prompt);
		}));
}

void FUnrealAIBridgeModule::UnregisterConsoleCommands()
{
	for (IConsoleObject* Object : ConsoleObjects)
	{
		IConsoleManager::Get().UnregisterConsoleObject(Object, false);
	}
	ConsoleObjects.Reset();
}

void FUnrealAIBridgeModule::RegisterMenus()
{
	FToolMenuOwnerScoped OwnerScoped(this);

	if (UToolMenu* Toolbar = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.LevelEditorToolBar.PlayToolBar")))
	{
		FToolMenuSection& Section = Toolbar->FindOrAddSection(TEXT("PluginTools"));
		FToolMenuEntry Entry = FToolMenuEntry::InitToolBarButton(
			TEXT("OpenAIBridgeChat"),
			FUIAction(FExecuteAction::CreateRaw(this, &FUnrealAIBridgeModule::OpenChatTab)),
			LOCTEXT("ToolbarButton", "AI"),
			LOCTEXT("ToolbarButtonTooltip", "Open the AI Assistant"),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Comment"));
		Section.AddEntry(Entry);
	}
}

void FUnrealAIBridgeModule::OpenChatTab()
{
	FGlobalTabmanager::Get()->TryInvokeTab(ChatTabName);
}

TSharedRef<SDockTab> FUnrealAIBridgeModule::SpawnChatTab(const FSpawnTabArgs& Args)
{
	TSharedRef<SAIBridgeChatPanel> Panel = SNew(SAIBridgeChatPanel);
	ChatPanel = Panel;
	return SNew(SDockTab)
		.TabRole(ETabRole::NomadTab)
		[
			Panel
		];
}

#undef LOCTEXT_NAMESPACE

IMPLEMENT_MODULE(FUnrealAIBridgeModule, UnrealAIBridge)
