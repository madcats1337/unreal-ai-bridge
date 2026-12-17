#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "AIBridgeSettings.generated.h"

/** How much the in-editor Claude chat thinks before acting. */
UENUM()
enum class EAIBridgeEffort : uint8
{
	Low,
	Medium,
	High,
	XHigh UMETA(DisplayName = "Extra High"),
	Max
};

/**
 * Settings for Unreal AI Bridge. Stored per user and per project
 * (Saved/Config/<Platform>Editor/EditorPerProjectUserSettings.ini), so API keys never land in source control.
 * Editor Preferences > Plugins > Unreal AI Bridge.
 */
UCLASS(config = EditorPerProjectUserSettings, meta = (DisplayName = "Unreal AI Bridge"))
class UNREALAIBRIDGE_API UAIBridgeSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UAIBridgeSettings();

	static const UAIBridgeSettings* Get() { return GetDefault<UAIBridgeSettings>(); }
	static UAIBridgeSettings* GetMutable() { return GetMutableDefault<UAIBridgeSettings>(); }

	virtual FName GetContainerName() const override { return TEXT("Editor"); }
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }
	virtual FName GetSectionName() const override { return TEXT("UnrealAIBridge"); }

#if WITH_EDITOR
	virtual FText GetSectionText() const override;
	virtual FText GetSectionDescription() const override;
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

	// ---------------------------------------------------------------- MCP server

	/** Start the MCP server automatically when the editor starts. */
	UPROPERTY(config, EditAnywhere, Category = "MCP Server")
	bool bAutoStartServer = true;

	/** Port the MCP server listens on. Give each editor you run at the same time its own port. */
	UPROPERTY(config, EditAnywhere, Category = "MCP Server", meta = (ClampMin = "1", ClampMax = "65535"))
	int32 ServerPort = 8000;

	/** URL path of the MCP endpoint. */
	UPROPERTY(config, EditAnywhere, Category = "MCP Server")
	FString ServerUrlPath = TEXT("/mcp");

	/**
	 * Advertise only three meta-tools (list_toolsets, describe_toolset, call_tool) instead of every tool.
	 * Keeps the client's context small and matches what the unreal-mcp Claude Code skill expects.
	 */
	UPROPERTY(config, EditAnywhere, Category = "MCP Server")
	bool bEnableToolSearch = true;

	/**
	 * Optional shared secret. When set, MCP clients must send "Authorization: Bearer <token>".
	 * GenerateClientConfig writes the header into the client config for you.
	 */
	UPROPERTY(config, EditAnywhere, Category = "MCP Server", meta = (PasswordField = true))
	FString AuthToken;

	/**
	 * Accept connections from other machines. Off by default: the server only answers 127.0.0.1.
	 * Anyone who can reach the port can run any code in your editor.
	 */
	UPROPERTY(config, EditAnywhere, Category = "MCP Server", AdvancedDisplay)
	bool bAllowRemoteConnections = false;

	// ---------------------------------------------------------------- Claude chat

	/**
	 * Claude API key. Leave empty to use, in order: the ANTHROPIC_API_KEY environment variable,
	 * ANTHROPIC_AUTH_TOKEN, or your `ant auth login` sign-in (needs Anthropic's `ant` CLI on PATH).
	 */
	UPROPERTY(config, EditAnywhere, Category = "Claude Chat", meta = (PasswordField = true))
	FString AnthropicApiKey;

	/** Claude model ID. */
	UPROPERTY(config, EditAnywhere, Category = "Claude Chat")
	FString Model = TEXT("claude-opus-5-5");

	/** How much Claude thinks before acting. Higher is slower and costs more; Medium suits most editor work. */
	UPROPERTY(config, EditAnywhere, Category = "Claude Chat")
	EAIBridgeEffort Effort = EAIBridgeEffort::Medium;

	/** Maximum tokens per response (thinking plus reply). */
	UPROPERTY(config, EditAnywhere, Category = "Claude Chat", meta = (ClampMin = "1024", ClampMax = "128000"))
	int32 MaxTokens = 16000;

	/** Maximum tool-using steps Claude may take for one message before it pauses and asks you to continue. */
	UPROPERTY(config, EditAnywhere, Category = "Claude Chat", meta = (ClampMin = "1", ClampMax = "500"))
	int32 MaxAgentSteps = 60;

	/** If Claude's safety classifier declines a request, retry it on the fallback model Anthropic recommends. */
	UPROPERTY(config, EditAnywhere, Category = "Claude Chat")
	bool bEnableRefusalFallback = true;

	/** Extra instructions added to the chat's system prompt (project conventions, art style, naming rules). */
	UPROPERTY(config, EditAnywhere, Category = "Claude Chat", meta = (MultiLine = true))
	FString AdditionalInstructions;

	/** API base URL. */
	UPROPERTY(config, EditAnywhere, Category = "Claude Chat", AdvancedDisplay)
	FString ApiBaseUrl = TEXT("https://api.anthropic.com");

	/** HTTP timeout for one Claude request, in seconds. */
	UPROPERTY(config, EditAnywhere, Category = "Claude Chat", AdvancedDisplay, meta = (ClampMin = "30", ClampMax = "3600"))
	int32 RequestTimeoutSeconds = 600;

	// ---------------------------------------------------------------- Tools

	/** Let the file tools read and write outside the project folder. */
	UPROPERTY(config, EditAnywhere, Category = "Tools")
	bool bAllowFileAccessOutsideProject = false;

	/** Screenshots wider than this are scaled down before being sent to the AI (saves tokens). */
	UPROPERTY(config, EditAnywhere, Category = "Tools", meta = (ClampMin = "256", ClampMax = "4096"))
	int32 ScreenshotMaxWidth = 1280;

	/** Write every tool call the AI makes to the Output Log (category LogAIBridge). */
	UPROPERTY(config, EditAnywhere, Category = "Tools")
	bool bLogToolCalls = true;

	FString GetEffortString() const;
};
