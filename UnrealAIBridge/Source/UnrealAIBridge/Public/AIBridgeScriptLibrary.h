#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "AIBridgeScriptLibrary.generated.h"

/**
 * Exposes Unreal AI Bridge to Python and Editor Utility Blueprints.
 * Python: unreal.AIBridgeScriptLibrary.call_tool("ActorTools", "list_actors", '{"limit": 10}')
 */
UCLASS()
class UNREALAIBRIDGE_API UAIBridgeScriptLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Runs an AI Bridge tool.
	 * @param ArgumentsJson The tool's arguments as a JSON object string. Empty for none.
	 * @return JSON string: {"is_error": bool, "text": string, "log": string, "image_count": int}.
	 */
	UFUNCTION(BlueprintCallable, Category = "AI Bridge")
	static FString CallTool(const FString& Toolset, const FString& Tool, const FString& ArgumentsJson);

	/** @return JSON array of {name, description, tool_count}. */
	UFUNCTION(BlueprintCallable, Category = "AI Bridge")
	static FString ListToolsets();

	/** @return JSON description of the toolset's tools and their input schemas, or an empty string if unknown. */
	UFUNCTION(BlueprintCallable, Category = "AI Bridge")
	static FString DescribeToolset(const FString& Toolset);

	/** Starts the MCP server. Port 0 uses the port from settings. */
	UFUNCTION(BlueprintCallable, Category = "AI Bridge")
	static bool StartServer(int32 Port = 0);

	UFUNCTION(BlueprintCallable, Category = "AI Bridge")
	static void StopServer();

	UFUNCTION(BlueprintPure, Category = "AI Bridge")
	static bool IsServerRunning();

	/** @return The MCP endpoint URL, e.g. http://127.0.0.1:8000/mcp, or an empty string if stopped. */
	UFUNCTION(BlueprintPure, Category = "AI Bridge")
	static FString GetServerUrl();
};
