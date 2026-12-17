#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"

enum class EAIBridgeChatItemKind : uint8
{
	User,
	Assistant,
	/** Claude's short notes between tool calls. */
	Progress,
	ToolCall,
	ToolResult,
	Info,
	Error,
};

struct FAIBridgeChatItem
{
	EAIBridgeChatItemKind Kind = EAIBridgeChatItemKind::Info;
	FString Text;
	/** Longer content shown on demand (tool arguments, full tool output). */
	FString Detail;
	bool bIsError = false;
};

/**
 * A conversation with Claude through the Messages API, with the AI Bridge tools attached.
 * Runs the tool-use loop on the game thread: send, run the tools Claude asks for, send the results, repeat.
 * History is append-only and replayed verbatim (thinking blocks included), as the API requires.
 */
class FAIBridgeChatSession : public TSharedFromThis<FAIBridgeChatSession>
{
public:
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnItem, const FAIBridgeChatItem&);
	DECLARE_MULTICAST_DELEGATE(FOnStateChanged);

	~FAIBridgeChatSession();

	void Send(const FString& UserText);
	void Cancel();
	void Reset();

	bool IsBusy() const { return bBusy; }
	const FString& GetStatus() const { return Status; }

	FOnItem OnItem;
	FOnStateChanged OnStateChanged;

	/** API version header sent with every request. */
	static const TCHAR* ApiVersion;

private:
	void StartRequest();
	void ScheduleRequest(float DelaySeconds);
	void HandleResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully);
	void ProcessMessage(const TSharedPtr<FJsonObject>& Message);
	void RunTools(const TArray<TSharedPtr<FJsonObject>>& ToolUses);
	void Finish(const FString& FinalStatus);
	void RollBackTurn();
	void Emit(EAIBridgeChatItemKind Kind, const FString& Text, const FString& Detail = FString(), bool bIsError = false);
	void SetStatus(const FString& NewStatus);

	bool ResolveCredentials(FString& OutHeaderName, FString& OutHeaderValue, FString& OutError);
	void BuildToolsAndPrompt();
	TSharedPtr<FJsonObject> BuildRequestBody(TArray<FString>& OutBetas) const;

	TArray<TSharedPtr<FJsonValue>> Messages;
	TArray<TSharedPtr<FJsonValue>> ToolDefinitions;
	TMap<FString, TPair<FString, FString>> ToolNameMap;
	FString SystemPrompt;

	TSharedPtr<IHttpRequest, ESPMode::ThreadSafe> ActiveRequest;

	int32 TurnStartMessageCount = 0;
	int32 TurnStartLastContentCount = INDEX_NONE;
	int32 StepCount = 0;
	int32 MaxTokensOverride = 0;
	int32 RetryCount = 0;
	int32 PauseResumeCount = 0;
	bool bBusy = false;
	bool bCancelled = false;
	FString Status;

	int64 TurnInputTokens = 0;
	int64 TurnCachedTokens = 0;
	int64 TurnOutputTokens = 0;

	FString CachedBearerToken;
	double CachedBearerTime = 0.0;
};
