#pragma once

#include "CoreMinimal.h"
#include "AIBridgeTypes.h"

/**
 * Holds every toolset the AI can use. The MCP server, the in-editor chat and Python
 * (unreal.AIBridgeScriptLibrary) all dispatch through here.
 *
 * Other editor modules can add their own toolsets:
 *
 *   FAIBridgeToolset Set(TEXT("MyGameTools"), TEXT("Spawns and tunes enemies in MyGame."));
 *   Set.AddTool(TEXT("spawn_wave"), TEXT("Spawns a wave of enemies."),
 *       FAIBridgeSchema().Int(TEXT("count"), TEXT("Number of enemies."), true),
 *       [](const FAIBridgeArgs& Args) { ...; return FAIBridgeResult::Message(TEXT("Done")); });
 *   FAIBridgeToolRegistry::Get().RegisterToolset(MoveTemp(Set));
 */
class UNREALAIBRIDGE_API FAIBridgeToolRegistry
{
public:
	static FAIBridgeToolRegistry& Get();

	/** Adds a toolset, replacing any toolset with the same name. */
	void RegisterToolset(FAIBridgeToolset Toolset);
	void UnregisterToolset(const FString& Name);
	void UnregisterAll();

	const TArray<FAIBridgeToolset>& GetToolsets() const { return Toolsets; }
	const FAIBridgeToolset* FindToolset(const FString& Name) const;
	const FAIBridgeTool* FindTool(const FString& ToolsetName, const FString& ToolName, const FAIBridgeToolset** OutToolset = nullptr) const;

	/** Runs a tool on the game thread and returns its result. Never throws; failures come back with bIsError. */
	FAIBridgeResult CallTool(const FString& ToolsetName, const FString& ToolName, const TSharedPtr<FJsonObject>& Arguments, const FString& Caller = TEXT("mcp"));

	/** [{name, description, tool_count}] */
	TArray<TSharedPtr<FJsonValue>> ListToolsetsJson() const;
	/** {name, description, tools: [{name, description, input_schema, read_only, destructive}]} */
	TSharedPtr<FJsonObject> DescribeToolsetJson(const FAIBridgeToolset& Toolset) const;

	FSimpleMulticastDelegate& OnToolsetsChanged() { return ToolsetsChanged; }

	DECLARE_MULTICAST_DELEGATE_FiveParams(FOnToolCalled, const FString& /*Toolset*/, const FString& /*Tool*/, const FString& /*Caller*/, const FAIBridgeResult& /*Result*/, double /*Seconds*/);
	FOnToolCalled& OnToolCalled() { return ToolCalled; }

	/** Maximum characters of text a tool may return before it is truncated. */
	static constexpr int32 MaxResultChars = 100000;

private:
	TArray<FAIBridgeToolset> Toolsets;
	FSimpleMulticastDelegate ToolsetsChanged;
	FOnToolCalled ToolCalled;
};
