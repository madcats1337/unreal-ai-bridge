#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "HttpResultCallback.h"
#include "HttpRouteHandle.h"

class FAIBridgeRequestQueue;
class IHttpRouter;
struct FAIBridgeResult;
struct FHttpServerRequest;

/**
 * Model Context Protocol server over Streamable HTTP (JSON responses, no server-initiated stream).
 * Runs inside the editor and dispatches tool calls to FAIBridgeToolRegistry on the game thread.
 */
class FAIBridgeMcpServer
{
public:
	FAIBridgeMcpServer();
	~FAIBridgeMcpServer();

	bool Start(int32 InPort, const FString& InUrlPath, FString& OutError);
	void Stop();

	bool IsRunning() const { return bRunning; }
	int32 GetPort() const { return Port; }
	FString GetUrl() const;

	/** Name MCP clients know this server by (matches the unreal-mcp Claude Code skill). */
	static const TCHAR* ClientServerName;

private:
	bool HandleHttpRequest(const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete);
	bool ValidateRequest(const FHttpServerRequest& Request, int32& OutStatus, FString& OutError) const;
	void ProcessPost(const FString& Body, const FHttpResultCallback& OnComplete);

	/** Returns the JSON-RPC response, or null for notifications. */
	TSharedPtr<FJsonObject> ProcessMessage(const TSharedPtr<FJsonObject>& Message);

	TSharedPtr<FJsonObject> HandleInitialize(const TSharedPtr<FJsonObject>& Params) const;
	TSharedPtr<FJsonObject> HandleToolsList() const;
	TSharedPtr<FJsonObject> HandleToolsCall(const TSharedPtr<FJsonObject>& Params);

	TSharedPtr<FJsonObject> RunMetaListToolsets() const;
	TSharedPtr<FJsonObject> RunMetaDescribeToolset(const TSharedPtr<FJsonObject>& Arguments) const;
	TSharedPtr<FJsonObject> RunMetaCallTool(const TSharedPtr<FJsonObject>& Arguments);

	static TSharedPtr<FJsonObject> MakeCallResult(const FAIBridgeResult& Result);
	static TSharedPtr<FJsonObject> MakeTextResult(const FString& Text, bool bIsError);
	static TSharedPtr<FJsonObject> MakeToolDefinition(const FString& Name, const FString& Description, const TSharedPtr<FJsonObject>& Schema, bool bReadOnly, bool bDestructive);

	TSharedPtr<IHttpRouter> Router;
	FHttpRouteHandle RouteHandle;
	int32 Port = 0;
	FString UrlPath;
	bool bRunning = false;
	/** Reset on Stop so deferred requests can tell the server is gone. */
	TSharedPtr<bool> AliveToken;
	/** Requests waiting for the editor's next tick. */
	TUniquePtr<FAIBridgeRequestQueue> RequestQueue;
};
