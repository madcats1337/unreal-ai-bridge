#include "Chat/AIBridgeChatSession.h"

#include "AIBridgeSettings.h"
#include "AIBridgeToolRegistry.h"
#include "Containers/Ticker.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "Misc/App.h"
#include "Misc/EngineVersion.h"
#include "Util/AIBridgeUtils.h"

#include <type_traits>
#include <utility>

const TCHAR* FAIBridgeChatSession::ApiVersion = TEXT("2026-10-21");

namespace AIBridgeChatPrivate
{
	/** Sets the per-request "no data received" timeout where the engine supports it (UE's default is 30 s). */
	template <typename RequestType, typename = void>
	struct THasSetActivityTimeout : std::false_type {};

	template <typename RequestType>
	struct THasSetActivityTimeout<RequestType, std::void_t<decltype(std::declval<RequestType&>().SetActivityTimeout(1.0f))>> : std::true_type {};

	template <typename RequestType>
	static void TrySetActivityTimeout(RequestType& Request, float Seconds)
	{
		if constexpr (THasSetActivityTimeout<RequestType>::value)
		{
			Request.SetActivityTimeout(Seconds);
		}
	}

	static bool StartsWithAny(const FString& Text, std::initializer_list<const TCHAR*> Prefixes)
	{
		for (const TCHAR* Prefix : Prefixes)
		{
			if (Text.StartsWith(Prefix))
			{
				return true;
			}
		}
		return false;
	}

	/** Models that take adaptive thinking and output_config.effort. */
	static bool UsesAdaptiveThinking(const FString& Model)
	{
		return StartsWithAny(Model, { TEXT("claude-fable-"), TEXT("claude-mythos-"), TEXT("claude-opus-5"), TEXT("claude-sonnet-5"), TEXT("claude-haiku-5"),
			TEXT("claude-opus-4-6"), TEXT("claude-opus-4-7"), TEXT("claude-opus-4-8"), TEXT("claude-sonnet-4-6") });
	}

	/** Models that return short progress notes between tool calls with thinking.display = "updates". */
	static bool SupportsDisplayUpdates(const FString& Model)
	{
		return StartsWithAny(Model, { TEXT("claude-fable-5"), TEXT("claude-mythos-5-1"), TEXT("claude-mythos-5-2"), TEXT("claude-opus-5-5"), TEXT("claude-sonnet-5-5") });
	}

	/** Models that support the server-side refusal fallback ("fallbacks": "default"). */
	static bool SupportsServerFallback(const FString& Model)
	{
		return Model == TEXT("claude-opus-5")
			|| StartsWithAny(Model, { TEXT("claude-opus-5-5"), TEXT("claude-sonnet-5-5"), TEXT("claude-fable-5-1"), TEXT("claude-fable-5-2"), TEXT("claude-mythos-5-1"), TEXT("claude-mythos-5-2") });
	}

	static TSharedPtr<FJsonObject> TextBlock(const FString& Text)
	{
		TSharedPtr<FJsonObject> Block = MakeShared<FJsonObject>();
		Block->SetStringField(TEXT("type"), TEXT("text"));
		Block->SetStringField(TEXT("text"), Text.IsEmpty() ? TEXT("(empty)") : Text);
		return Block;
	}

	static FString Shorten(const FString& Text, int32 MaxChars)
	{
		FString OneLine = Text.Replace(TEXT("\r"), TEXT(" ")).Replace(TEXT("\n"), TEXT(" "));
		return OneLine.Len() > MaxChars ? OneLine.Left(MaxChars) + TEXT("...") : OneLine;
	}

	static FString FormatTokens(int64 Tokens)
	{
		return Tokens >= 1000 ? FString::Printf(TEXT("%.1fk"), Tokens / 1000.0) : FString::Printf(TEXT("%lld"), static_cast<long long>(Tokens));
	}
}

FAIBridgeChatSession::~FAIBridgeChatSession()
{
	if (ActiveRequest.IsValid())
	{
		ActiveRequest->OnProcessRequestComplete().Unbind();
		ActiveRequest->CancelRequest();
	}
}

void FAIBridgeChatSession::Emit(EAIBridgeChatItemKind Kind, const FString& Text, const FString& Detail, bool bIsError)
{
	FAIBridgeChatItem Item;
	Item.Kind = Kind;
	Item.Text = Text;
	Item.Detail = Detail;
	Item.bIsError = bIsError;
	OnItem.Broadcast(Item);
}

void FAIBridgeChatSession::SetStatus(const FString& NewStatus)
{
	Status = NewStatus;
	OnStateChanged.Broadcast();
}

void FAIBridgeChatSession::BuildToolsAndPrompt()
{
	ToolDefinitions.Reset();
	ToolNameMap.Reset();
	for (const FAIBridgeToolset& Set : FAIBridgeToolRegistry::Get().GetToolsets())
	{
		for (const FAIBridgeTool& Tool : Set.Tools)
		{
			FString ApiName = Set.Name + TEXT("__") + Tool.Name;
			if (ApiName.Len() > 64)
			{
				ApiName.LeftInline(64);
			}
			ToolNameMap.Add(ApiName, TPair<FString, FString>(Set.Name, Tool.Name));

			TSharedPtr<FJsonObject> Definition = MakeShared<FJsonObject>();
			Definition->SetStringField(TEXT("name"), ApiName);
			Definition->SetStringField(TEXT("description"), FString::Printf(TEXT("[%s] %s"), *Set.Description.Left(160), *Tool.Description));
			Definition->SetObjectField(TEXT("input_schema"), Tool.InputSchema.IsValid() ? Tool.InputSchema : FAIBridgeSchema().Build());
			ToolDefinitions.Add(MakeShared<FJsonValueObject>(Definition));
		}
	}

	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	SystemPrompt = FString::Printf(
		TEXT("You are an AI assistant inside the Unreal Editor (Unreal Engine %s), working on the project \"%s\". ")
		TEXT("Your tools control the editor directly: actors and levels, assets, Blueprints and their graphs, materials, the properties and functions of any object (ObjectTools), editor Python with the full unreal module (PythonTools), console commands, the viewport camera and screenshots, Play-In-Editor, project files and settings, and Live Coding for C++.\n\n")
		TEXT("How to work:\n")
		TEXT("- Do the work with the tools rather than telling the user how to do it. Read each result before the next step; failures come back as errors with the editor's log attached.\n")
		TEXT("- Look before you change things: list or inspect the actors, assets or graph involved. After visual changes, check them with ViewportTools__take_screenshot (move the camera with ViewportTools__set_camera to get a good view).\n")
		TEXT("- Actors are addressed by their Outliner label. Units are centimeters with Z up; rotations are [pitch, yaw, roll] in degrees.\n")
		TEXT("- Every tool call is one undo step for the user. Save with EditorTools__save_all when you finish a meaningful piece of work.\n")
		TEXT("- Ask before deleting assets, overwriting existing files, or restarting the editor, unless the user clearly asked for it.\n")
		TEXT("- The project may have its own conventions as skills: check AgentSkillToolset__ListSkills when starting unfamiliar work.\n")
		TEXT("- Before your first tool call, say in one sentence what you are about to do. When you finish, summarize what you changed in a few short lines."),
		*FEngineVersion::Current().ToString(EVersionComponent::Patch), FApp::GetProjectName());
	if (Settings && !Settings->AdditionalInstructions.TrimStartAndEnd().IsEmpty())
	{
		SystemPrompt += TEXT("\n\nProject instructions from the user:\n") + Settings->AdditionalInstructions.TrimStartAndEnd();
	}
}

void FAIBridgeChatSession::Send(const FString& InUserText)
{
	const FString UserText = InUserText.TrimStartAndEnd();
	if (bBusy || UserText.IsEmpty())
	{
		return;
	}
	if (ToolDefinitions.Num() == 0)
	{
		BuildToolsAndPrompt();
	}

	TurnStartMessageCount = Messages.Num();
	TurnStartLastContentCount = INDEX_NONE;

	// After a cancel the history can end with a user message (tool results); add to it instead of starting another.
	TSharedPtr<FJsonObject> Last = Messages.Num() > 0 ? Messages.Last()->AsObject() : nullptr;
	if (Last.IsValid() && Last->GetStringField(TEXT("role")) == TEXT("user"))
	{
		TArray<TSharedPtr<FJsonValue>> Content = Last->GetArrayField(TEXT("content"));
		TurnStartLastContentCount = Content.Num();
		Content.Add(MakeShared<FJsonValueObject>(AIBridgeChatPrivate::TextBlock(UserText)));
		Last->SetArrayField(TEXT("content"), Content);
	}
	else
	{
		TSharedPtr<FJsonObject> Message = MakeShared<FJsonObject>();
		Message->SetStringField(TEXT("role"), TEXT("user"));
		Message->SetArrayField(TEXT("content"), { MakeShared<FJsonValueObject>(AIBridgeChatPrivate::TextBlock(UserText)) });
		Messages.Add(MakeShared<FJsonValueObject>(Message));
	}

	Emit(EAIBridgeChatItemKind::User, UserText);
	StepCount = 0;
	MaxTokensOverride = 0;
	RetryCount = 0;
	PauseResumeCount = 0;
	TurnInputTokens = TurnCachedTokens = TurnOutputTokens = 0;
	bCancelled = false;
	bBusy = true;
	SetStatus(TEXT("Thinking..."));
	StartRequest();
}

void FAIBridgeChatSession::Cancel()
{
	if (!bBusy)
	{
		return;
	}
	bCancelled = true;
	if (ActiveRequest.IsValid())
	{
		TSharedPtr<IHttpRequest, ESPMode::ThreadSafe> Request = ActiveRequest;
		ActiveRequest.Reset();
		Request->OnProcessRequestComplete().Unbind();
		Request->CancelRequest();
	}
	Finish(TEXT("Stopped."));
}

void FAIBridgeChatSession::Reset()
{
	Cancel();
	Messages.Reset();
	ToolDefinitions.Reset();
	ToolNameMap.Reset();
	SetStatus(FString());
}

void FAIBridgeChatSession::Finish(const FString& FinalStatus)
{
	bBusy = false;
	FString Text = FinalStatus;
	if (TurnInputTokens + TurnOutputTokens > 0)
	{
		Text += FString::Printf(TEXT("  (%s tokens in, %s from cache, %s out)"),
			*AIBridgeChatPrivate::FormatTokens(TurnInputTokens + TurnCachedTokens),
			*AIBridgeChatPrivate::FormatTokens(TurnCachedTokens),
			*AIBridgeChatPrivate::FormatTokens(TurnOutputTokens));
	}
	SetStatus(Text);
}

void FAIBridgeChatSession::RollBackTurn()
{
	Messages.SetNum(FMath::Min(Messages.Num(), TurnStartMessageCount));
	if (TurnStartLastContentCount != INDEX_NONE && Messages.Num() > 0)
	{
		TSharedPtr<FJsonObject> Last = Messages.Last()->AsObject();
		if (Last.IsValid())
		{
			TArray<TSharedPtr<FJsonValue>> Content = Last->GetArrayField(TEXT("content"));
			Content.SetNum(FMath::Min(Content.Num(), TurnStartLastContentCount));
			Last->SetArrayField(TEXT("content"), Content);
		}
	}
}

bool FAIBridgeChatSession::ResolveCredentials(FString& OutHeaderName, FString& OutHeaderValue, FString& OutError)
{
	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	if (Settings && !Settings->AnthropicApiKey.TrimStartAndEnd().IsEmpty())
	{
		OutHeaderName = TEXT("x-api-key");
		OutHeaderValue = Settings->AnthropicApiKey.TrimStartAndEnd();
		return true;
	}
	const FString EnvKey = FPlatformMisc::GetEnvironmentVariable(TEXT("ANTHROPIC_API_KEY")).TrimStartAndEnd();
	if (!EnvKey.IsEmpty())
	{
		OutHeaderName = TEXT("x-api-key");
		OutHeaderValue = EnvKey;
		return true;
	}
	const FString EnvToken = FPlatformMisc::GetEnvironmentVariable(TEXT("ANTHROPIC_AUTH_TOKEN")).TrimStartAndEnd();
	if (!EnvToken.IsEmpty())
	{
		OutHeaderName = TEXT("Authorization");
		OutHeaderValue = TEXT("Bearer ") + EnvToken;
		return true;
	}

	// Sign-in through Anthropic's CLI (`ant auth login`): ask it for a short-lived access token.
	if (!CachedBearerToken.IsEmpty() && FPlatformTime::Seconds() - CachedBearerTime < 240.0)
	{
		OutHeaderName = TEXT("Authorization");
		OutHeaderValue = TEXT("Bearer ") + CachedBearerToken;
		return true;
	}
	int32 ReturnCode = -1;
	FString StdOut, StdErr;
	if (FPlatformProcess::ExecProcess(TEXT("ant"), TEXT("auth print-credentials --access-token"), &ReturnCode, &StdOut, &StdErr) && ReturnCode == 0)
	{
		const FString Token = StdOut.TrimStartAndEnd();
		if (!Token.IsEmpty() && !Token.Contains(TEXT(" ")) && !Token.Contains(TEXT("\n")))
		{
			CachedBearerToken = Token;
			CachedBearerTime = FPlatformTime::Seconds();
			OutHeaderName = TEXT("Authorization");
			OutHeaderValue = TEXT("Bearer ") + Token;
			return true;
		}
	}

	OutError = TEXT("No Claude credentials found. Sign in with Anthropic's CLI (run `ant auth login` in a terminal, then try again), or set the ANTHROPIC_API_KEY environment variable, or paste an API key in Editor Preferences > Plugins > Unreal AI Bridge.");
	return false;
}

TSharedPtr<FJsonObject> FAIBridgeChatSession::BuildRequestBody(TArray<FString>& OutBetas) const
{
	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	const FString Model = (Settings && !Settings->Model.TrimStartAndEnd().IsEmpty()) ? Settings->Model.TrimStartAndEnd() : TEXT("claude-opus-5-5");
	const int32 MaxTokens = MaxTokensOverride > 0 ? MaxTokensOverride : (Settings ? Settings->MaxTokens : 16000);

	TSharedPtr<FJsonObject> Body = MakeShared<FJsonObject>();
	Body->SetStringField(TEXT("model"), Model);
	Body->SetNumberField(TEXT("max_tokens"), MaxTokens);
	Body->SetStringField(TEXT("system"), SystemPrompt);
	Body->SetArrayField(TEXT("tools"), ToolDefinitions);
	Body->SetArrayField(TEXT("messages"), Messages);

	// Cache the stable prefix (tools, system prompt, history) automatically.
	TSharedPtr<FJsonObject> CacheControl = MakeShared<FJsonObject>();
	CacheControl->SetStringField(TEXT("type"), TEXT("ephemeral"));
	Body->SetObjectField(TEXT("cache_control"), CacheControl);

	if (AIBridgeChatPrivate::UsesAdaptiveThinking(Model))
	{
		TSharedPtr<FJsonObject> Thinking = MakeShared<FJsonObject>();
		Thinking->SetStringField(TEXT("type"), TEXT("adaptive"));
		if (AIBridgeChatPrivate::SupportsDisplayUpdates(Model))
		{
			Thinking->SetStringField(TEXT("display"), TEXT("updates"));
			OutBetas.Add(TEXT("thinking-display-updates-2026-08-18"));
		}
		else
		{
			Thinking->SetStringField(TEXT("display"), TEXT("summarized"));
		}
		Body->SetObjectField(TEXT("thinking"), Thinking);

		TSharedPtr<FJsonObject> OutputConfig = MakeShared<FJsonObject>();
		OutputConfig->SetStringField(TEXT("effort"), Settings ? Settings->GetEffortString() : TEXT("medium"));
		Body->SetObjectField(TEXT("output_config"), OutputConfig);
	}

	if (Settings && Settings->bEnableRefusalFallback && AIBridgeChatPrivate::SupportsServerFallback(Model))
	{
		Body->SetStringField(TEXT("fallbacks"), TEXT("default"));
		OutBetas.Add(TEXT("server-side-fallback-2026-07-01"));
	}
	return Body;
}

void FAIBridgeChatSession::ScheduleRequest(float DelaySeconds)
{
	TWeakPtr<FAIBridgeChatSession> WeakSession = AsShared();
	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakSession](float)
	{
		if (TSharedPtr<FAIBridgeChatSession> This = WeakSession.Pin())
		{
			if (This->bBusy && !This->bCancelled)
			{
				This->StartRequest();
			}
		}
		return false;
	}), DelaySeconds);
}

void FAIBridgeChatSession::StartRequest()
{
	if (bCancelled)
	{
		return;
	}

	FString HeaderName, HeaderValue, Error;
	if (!ResolveCredentials(HeaderName, HeaderValue, Error))
	{
		Emit(EAIBridgeChatItemKind::Error, Error, FString(), true);
		RollBackTurn();
		Finish(TEXT("Not signed in."));
		return;
	}

	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	TArray<FString> Betas;
	const TSharedPtr<FJsonObject> Body = BuildRequestBody(Betas);

	FString BaseUrl = Settings ? Settings->ApiBaseUrl.TrimStartAndEnd() : FString();
	if (BaseUrl.IsEmpty())
	{
		BaseUrl = TEXT("https://api.anthropic.com");
	}
	while (BaseUrl.EndsWith(TEXT("/")))
	{
		BaseUrl.LeftChopInline(1);
	}

	TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(BaseUrl + TEXT("/v1/messages"));
	Request->SetVerb(TEXT("POST"));
	Request->SetHeader(TEXT("content-type"), TEXT("application/json"));
	Request->SetHeader(TEXT("anthropic-version"), ApiVersion);
	Request->SetHeader(HeaderName, HeaderValue);
	if (Betas.Num() > 0)
	{
		Request->SetHeader(TEXT("anthropic-beta"), FString::Join(Betas, TEXT(",")));
	}
	Request->SetContentAsString(AIBridge::JsonToString(Body));
	const float Timeout = static_cast<float>(Settings ? Settings->RequestTimeoutSeconds : 600);
	Request->SetTimeout(Timeout);
	AIBridgeChatPrivate::TrySetActivityTimeout(Request.Get(), Timeout);

	TWeakPtr<FAIBridgeChatSession> WeakSession = AsShared();
	Request->OnProcessRequestComplete().BindLambda([WeakSession](FHttpRequestPtr InRequest, FHttpResponsePtr InResponse, bool bConnected)
	{
		if (TSharedPtr<FAIBridgeChatSession> This = WeakSession.Pin())
		{
			This->HandleResponse(InRequest, InResponse, bConnected);
		}
	});

	ActiveRequest = Request;
	if (!Request->ProcessRequest())
	{
		ActiveRequest.Reset();
		Emit(EAIBridgeChatItemKind::Error, TEXT("Could not send the request to the Claude API."), FString(), true);
		Finish(TEXT("Request failed."));
	}
}

void FAIBridgeChatSession::HandleResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully)
{
	if (Request != ActiveRequest)
	{
		return;
	}
	ActiveRequest.Reset();
	if (bCancelled || !bBusy)
	{
		return;
	}

	const int32 Code = Response.IsValid() ? Response->GetResponseCode() : 0;
	const bool bRetryable = !bConnectedSuccessfully || !Response.IsValid() || Code == 429 || Code == 500 || Code == 502 || Code == 503 || Code == 504 || Code == 529;
	if (bRetryable && RetryCount < 3)
	{
		++RetryCount;
		float Delay = FMath::Pow(2.0f, static_cast<float>(RetryCount));
		if (Response.IsValid())
		{
			const FString RetryAfter = Response->GetHeader(TEXT("retry-after"));
			if (RetryAfter.IsNumeric())
			{
				Delay = FMath::Clamp(FCString::Atof(*RetryAfter), 1.0f, 60.0f);
			}
		}
		SetStatus(FString::Printf(TEXT("Claude API busy or unreachable (%d); retrying in %.0f s..."), Code, Delay));
		ScheduleRequest(Delay);
		return;
	}

	if (!bConnectedSuccessfully || !Response.IsValid())
	{
		Emit(EAIBridgeChatItemKind::Error, TEXT("Could not reach the Claude API. Check your internet connection (and the API base URL in settings)."), FString(), true);
		Finish(TEXT("Connection failed."));
		return;
	}

	const FString Content = Response->GetContentAsString();
	const TSharedPtr<FJsonObject> Json = AIBridge::ParseJsonObject(Content);
	if (Code != 200)
	{
		FString Message = FString::Printf(TEXT("Claude API error %d"), Code);
		if (Json.IsValid())
		{
			const TSharedPtr<FJsonObject>* ErrorObject = nullptr;
			if (Json->TryGetObjectField(TEXT("error"), ErrorObject) && ErrorObject && ErrorObject->IsValid())
			{
				FString Type, Text;
				(*ErrorObject)->TryGetStringField(TEXT("type"), Type);
				(*ErrorObject)->TryGetStringField(TEXT("message"), Text);
				Message += FString::Printf(TEXT(" (%s): %s"), *Type, *Text);
			}
		}
		else
		{
			Message += TEXT(": ") + Content.Left(500);
		}
		if (Code == 401 || Code == 403)
		{
			CachedBearerToken.Reset();
			Message += TEXT("\nCheck your API key or run `ant auth login` again.");
		}
		Emit(EAIBridgeChatItemKind::Error, Message, FString(), true);
		Finish(TEXT("Request failed."));
		return;
	}
	if (!Json.IsValid())
	{
		Emit(EAIBridgeChatItemKind::Error, TEXT("The Claude API returned a response that is not JSON."), Content.Left(2000), true);
		Finish(TEXT("Request failed."));
		return;
	}

	RetryCount = 0;
	ProcessMessage(Json);
}

void FAIBridgeChatSession::ProcessMessage(const TSharedPtr<FJsonObject>& Message)
{
	FString StopReason;
	Message->TryGetStringField(TEXT("stop_reason"), StopReason);

	const TSharedPtr<FJsonObject>* Usage = nullptr;
	if (Message->TryGetObjectField(TEXT("usage"), Usage) && Usage && Usage->IsValid())
	{
		double Value = 0.0;
		if ((*Usage)->TryGetNumberField(TEXT("input_tokens"), Value)) { TurnInputTokens += static_cast<int64>(Value); }
		if ((*Usage)->TryGetNumberField(TEXT("cache_creation_input_tokens"), Value)) { TurnInputTokens += static_cast<int64>(Value); }
		if ((*Usage)->TryGetNumberField(TEXT("cache_read_input_tokens"), Value)) { TurnCachedTokens += static_cast<int64>(Value); }
		if ((*Usage)->TryGetNumberField(TEXT("output_tokens"), Value)) { TurnOutputTokens += static_cast<int64>(Value); }
	}

	const TArray<TSharedPtr<FJsonValue>>* ContentPtr = nullptr;
	TArray<TSharedPtr<FJsonValue>> Content;
	if (Message->TryGetArrayField(TEXT("content"), ContentPtr) && ContentPtr)
	{
		Content = *ContentPtr;
	}

	if (StopReason == TEXT("refusal"))
	{
		FString Category;
		const TSharedPtr<FJsonObject>* Details = nullptr;
		if (Message->TryGetObjectField(TEXT("stop_details"), Details) && Details && Details->IsValid())
		{
			(*Details)->TryGetStringField(TEXT("category"), Category);
		}
		Emit(EAIBridgeChatItemKind::Error, Category.IsEmpty()
			? TEXT("Claude declined this request. Rephrase it and try again.")
			: FString::Printf(TEXT("Claude declined this request (%s). Rephrase it and try again."), *Category), FString(), true);
		// Drop the whole turn so the conversation stays valid; editor changes already made remain (undoable).
		RollBackTurn();
		Finish(TEXT("Declined."));
		return;
	}

	TArray<TSharedPtr<FJsonObject>> ToolUses;
	for (const TSharedPtr<FJsonValue>& Value : Content)
	{
		const TSharedPtr<FJsonObject> Block = Value.IsValid() ? Value->AsObject() : nullptr;
		FString Type;
		if (Block.IsValid() && Block->TryGetStringField(TEXT("type"), Type) && Type == TEXT("tool_use"))
		{
			ToolUses.Add(Block);
		}
	}

	if (StopReason == TEXT("max_tokens") && ToolUses.Num() > 0)
	{
		const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
		const int32 Current = MaxTokensOverride > 0 ? MaxTokensOverride : (Settings ? Settings->MaxTokens : 16000);
		if (Current < 64000)
		{
			// A tool call was cut off mid-input: retry the same request with room to finish it.
			MaxTokensOverride = FMath::Min(64000, Current * 2);
			Emit(EAIBridgeChatItemKind::Info, FString::Printf(TEXT("Response hit the token limit; retrying with %d tokens."), MaxTokensOverride));
			StartRequest();
			return;
		}
	}

	// Keep the assistant turn exactly as returned (thinking, fallback and tool blocks included).
	TSharedPtr<FJsonObject> Assistant = MakeShared<FJsonObject>();
	Assistant->SetStringField(TEXT("role"), TEXT("assistant"));
	Assistant->SetArrayField(TEXT("content"), Content);
	Messages.Add(MakeShared<FJsonValueObject>(Assistant));

	for (const TSharedPtr<FJsonValue>& Value : Content)
	{
		const TSharedPtr<FJsonObject> Block = Value.IsValid() ? Value->AsObject() : nullptr;
		if (!Block.IsValid())
		{
			continue;
		}
		FString Type;
		Block->TryGetStringField(TEXT("type"), Type);
		if (Type == TEXT("text"))
		{
			FString Text;
			if (Block->TryGetStringField(TEXT("text"), Text) && !Text.TrimStartAndEnd().IsEmpty())
			{
				Emit(EAIBridgeChatItemKind::Assistant, Text.TrimStartAndEnd());
			}
		}
		else if (Type == TEXT("thinking"))
		{
			FString Text;
			if (Block->TryGetStringField(TEXT("thinking"), Text) && !Text.TrimStartAndEnd().IsEmpty())
			{
				Emit(EAIBridgeChatItemKind::Progress, Text.TrimStartAndEnd());
			}
		}
		else if (Type == TEXT("fallback"))
		{
			const TSharedPtr<FJsonObject>* From = nullptr;
			const TSharedPtr<FJsonObject>* To = nullptr;
			FString FromModel, ToModel;
			if (Block->TryGetObjectField(TEXT("from"), From) && From && From->IsValid())
			{
				(*From)->TryGetStringField(TEXT("model"), FromModel);
			}
			if (Block->TryGetObjectField(TEXT("to"), To) && To && To->IsValid())
			{
				(*To)->TryGetStringField(TEXT("model"), ToModel);
			}
			Emit(EAIBridgeChatItemKind::Info, FString::Printf(TEXT("%s declined part of this request; %s continued it."), *FromModel, *ToModel));
		}
	}

	if (StopReason == TEXT("pause_turn") && PauseResumeCount < 5)
	{
		++PauseResumeCount;
		StartRequest();
		return;
	}

	if (StopReason == TEXT("tool_use") && ToolUses.Num() > 0)
	{
		RunTools(ToolUses);
		return;
	}

	if (StopReason == TEXT("max_tokens"))
	{
		Emit(EAIBridgeChatItemKind::Info, TEXT("The reply was cut off at the token limit (raise Max Tokens in settings, or ask Claude to continue)."));
	}
	Finish(TEXT("Done."));
}

void FAIBridgeChatSession::RunTools(const TArray<TSharedPtr<FJsonObject>>& ToolUses)
{
	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	const int32 MaxSteps = Settings ? Settings->MaxAgentSteps : 60;
	const bool bOverLimit = ++StepCount > MaxSteps;

	TArray<TSharedPtr<FJsonValue>> Results;
	for (const TSharedPtr<FJsonObject>& ToolUse : ToolUses)
	{
		FString Id, ApiName;
		ToolUse->TryGetStringField(TEXT("id"), Id);
		ToolUse->TryGetStringField(TEXT("name"), ApiName);
		const TSharedPtr<FJsonObject>* InputPtr = nullptr;
		TSharedPtr<FJsonObject> Input = (ToolUse->TryGetObjectField(TEXT("input"), InputPtr) && InputPtr) ? *InputPtr : MakeShared<FJsonObject>();

		TSharedPtr<FJsonObject> ResultBlock = MakeShared<FJsonObject>();
		ResultBlock->SetStringField(TEXT("type"), TEXT("tool_result"));
		ResultBlock->SetStringField(TEXT("tool_use_id"), Id);

		const TPair<FString, FString>* Target = ToolNameMap.Find(ApiName);
		const FString DisplayName = Target ? FString::Printf(TEXT("%s.%s"), *Target->Key, *Target->Value) : ApiName;

		if (bCancelled || bOverLimit)
		{
			ResultBlock->SetArrayField(TEXT("content"), { MakeShared<FJsonValueObject>(AIBridgeChatPrivate::TextBlock(bCancelled ? TEXT("Not run: the user stopped the request.") : TEXT("Not run: step limit reached. Wait for the user to say continue."))) });
			ResultBlock->SetBoolField(TEXT("is_error"), true);
			Results.Add(MakeShared<FJsonValueObject>(ResultBlock));
			continue;
		}

		const FString ArgsText = AIBridge::JsonToString(Input);
		Emit(EAIBridgeChatItemKind::ToolCall, DisplayName, ArgsText);
		SetStatus(FString::Printf(TEXT("Running %s..."), *DisplayName));

		const FAIBridgeResult Result = Target
			? FAIBridgeToolRegistry::Get().CallTool(Target->Key, Target->Value, Input, TEXT("chat"))
			: FAIBridgeResult::Error(FString::Printf(TEXT("Unknown tool %s."), *ApiName));

		TArray<TSharedPtr<FJsonValue>> ResultContent;
		ResultContent.Add(MakeShared<FJsonValueObject>(AIBridgeChatPrivate::TextBlock(Result.Text.IsEmpty() ? (Result.bIsError ? TEXT("Error") : TEXT("OK")) : Result.Text)));
		for (const FAIBridgeImage& Image : Result.Images)
		{
			TSharedPtr<FJsonObject> Source = MakeShared<FJsonObject>();
			Source->SetStringField(TEXT("type"), TEXT("base64"));
			Source->SetStringField(TEXT("media_type"), Image.MimeType);
			Source->SetStringField(TEXT("data"), Image.Base64Data);
			TSharedPtr<FJsonObject> ImageBlock = MakeShared<FJsonObject>();
			ImageBlock->SetStringField(TEXT("type"), TEXT("image"));
			ImageBlock->SetObjectField(TEXT("source"), Source);
			ResultContent.Add(MakeShared<FJsonValueObject>(ImageBlock));
		}
		if (!Result.LogText.IsEmpty())
		{
			ResultContent.Add(MakeShared<FJsonValueObject>(AIBridgeChatPrivate::TextBlock(Result.LogText)));
		}
		ResultBlock->SetArrayField(TEXT("content"), ResultContent);
		if (Result.bIsError)
		{
			ResultBlock->SetBoolField(TEXT("is_error"), true);
		}
		Results.Add(MakeShared<FJsonValueObject>(ResultBlock));

		FString Summary = AIBridgeChatPrivate::Shorten(Result.Text, 240);
		if (Result.Images.Num() > 0)
		{
			Summary = FString::Printf(TEXT("[%d image(s)] %s"), Result.Images.Num(), *Summary);
		}
		FString Detail = Result.Text;
		if (!Result.LogText.IsEmpty())
		{
			Detail += TEXT("\n\n") + Result.LogText;
		}
		Emit(EAIBridgeChatItemKind::ToolResult, Summary, Detail.Left(20000), Result.bIsError);
	}

	// All results go back in one user message, matched by tool_use_id.
	TSharedPtr<FJsonObject> UserMessage = MakeShared<FJsonObject>();
	UserMessage->SetStringField(TEXT("role"), TEXT("user"));
	UserMessage->SetArrayField(TEXT("content"), Results);
	Messages.Add(MakeShared<FJsonValueObject>(UserMessage));

	if (bCancelled)
	{
		return;
	}
	if (bOverLimit)
	{
		Emit(EAIBridgeChatItemKind::Info, FString::Printf(TEXT("Paused after %d steps. Say \"continue\" to let Claude keep going."), MaxSteps));
		Finish(TEXT("Paused."));
		return;
	}
	SetStatus(TEXT("Thinking..."));
	// Let the editor redraw before the next request.
	ScheduleRequest(0.0f);
}
