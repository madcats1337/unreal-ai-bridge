#pragma once

#include "CoreMinimal.h"

/** Writes MCP client configuration files that point at the running server. */
namespace AIBridgeClientConfig
{
	/** Clients: ClaudeCode, Cursor, VSCode, Gemini, Codex, ClaudeDesktop, All. Returns a summary of what was written. */
	bool Generate(const FString& Client, const FString& Url, const FString& AuthToken, FString& OutSummary);

	TArray<FString> GetSupportedClients();
}
