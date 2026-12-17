#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

class FAIBridgeChatSession;
class FAIBridgeMcpServer;
class FSpawnTabArgs;
class IConsoleObject;
class SAIBridgeChatPanel;
class SDockTab;

class UNREALAIBRIDGE_API FUnrealAIBridgeModule : public IModuleInterface
{
public:
	FUnrealAIBridgeModule();
	virtual ~FUnrealAIBridgeModule() override;

	static FUnrealAIBridgeModule& Get();
	static bool IsAvailable();

	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	/** Starts the MCP server. Port <= 0 uses the port from settings. */
	bool StartServer(int32 Port, FString& OutError);
	void StopServer();
	bool RestartServer(FString& OutError);
	bool IsServerRunning() const;
	/** The endpoint URL, e.g. http://127.0.0.1:8000/mcp. Empty when stopped. */
	FString GetServerUrl() const;

	/** Drops and re-registers the built-in toolsets. */
	void RefreshTools();

	void OpenChatTab();

	static const FName ChatTabName;

private:
	void OnPostEngineInit();
	void RegisterBuiltinToolsets();
	void RegisterConsoleCommands();
	void UnregisterConsoleCommands();
	void RegisterMenus();
	TSharedRef<SDockTab> SpawnChatTab(const FSpawnTabArgs& Args);

	TUniquePtr<FAIBridgeMcpServer> Server;
	/** Conversation used by the AIBridge.Ask console command (no chat window). */
	TSharedPtr<FAIBridgeChatSession> ConsoleChat;
	TWeakPtr<SAIBridgeChatPanel> ChatPanel;
	TArray<IConsoleObject*> ConsoleObjects;
	FDelegateHandle PostEngineInitHandle;
	bool bStarted = false;
};
