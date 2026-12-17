#include "Server/AIBridgeMcpServer.h"

#include "AIBridgeSettings.h"
#include "AIBridgeToolRegistry.h"
#include "HttpPath.h"
#include "HttpRequestHandler.h"
#include "HttpServerConstants.h"
#include "HttpServerModule.h"
#include "HttpServerRequest.h"
#include "HttpServerResponse.h"
#include "IHttpRouter.h"
#include "IPAddress.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/EngineVersion.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Stats/Stats.h"
#include "TickableEditorObject.h"
#include "HAL/PlatformProcess.h"
#include "Util/AIBridgeUtils.h"

#include <type_traits>

const TCHAR* FAIBridgeMcpServer::ClientServerName = TEXT("unreal-mcp");

namespace AIBridgeMcpPrivate
{
	static const TCHAR* const SupportedProtocolVersions[] =
	{
		TEXT("2025-11-25"),
		TEXT("2025-06-18"),
		TEXT("2025-03-26"),
		TEXT("2024-11-05"),
	};

	/** Builds an FHttpRequestHandler from a lambda whether the engine defines it as a delegate or a TFunction. */
	template <typename LambdaType>
	FHttpRequestHandler MakeRequestHandler(LambdaType&& Lambda)
	{
		if constexpr (std::is_constructible_v<FHttpRequestHandler, LambdaType&&>)
		{
			return FHttpRequestHandler(Forward<LambdaType>(Lambda));
		}
		else
		{
			using FDependentHandler = std::conditional_t<sizeof(LambdaType) != 0, FHttpRequestHandler, void>;
			return FDependentHandler::CreateLambda(Forward<LambdaType>(Lambda));
		}
	}

	static TUniquePtr<FHttpServerResponse> MakeJsonResponse(const FString& Json, EHttpServerResponseCodes Code)
	{
		TUniquePtr<FHttpServerResponse> Response = FHttpServerResponse::Create(Json, TEXT("application/json"));
		Response->Code = Code;
		return Response;
	}

	static TUniquePtr<FHttpServerResponse> MakeEmptyResponse(EHttpServerResponseCodes Code)
	{
		TUniquePtr<FHttpServerResponse> Response = MakeUnique<FHttpServerResponse>();
		Response->Code = Code;
		return Response;
	}

	static TSharedPtr<FJsonObject> MakeRpcError(const TSharedPtr<FJsonValue>& Id, int32 Code, const FString& Message)
	{
		TSharedPtr<FJsonObject> Response = MakeShared<FJsonObject>();
		Response->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
		Response->SetField(TEXT("id"), Id.IsValid() ? Id : StaticCastSharedRef<FJsonValue>(MakeShared<FJsonValueNull>()));
		TSharedPtr<FJsonObject> Error = MakeShared<FJsonObject>();
		Error->SetNumberField(TEXT("code"), Code);
		Error->SetStringField(TEXT("message"), Message);
		Response->SetObjectField(TEXT("error"), Error);
		return Response;
	}

	static TUniquePtr<FHttpServerResponse> MakeRpcErrorResponse(int32 RpcCode, const FString& Message, EHttpServerResponseCodes HttpCode)
	{
		return MakeJsonResponse(AIBridge::JsonToString(MakeRpcError(nullptr, RpcCode, Message)), HttpCode);
	}

	static const FString* FindHeader(const FHttpServerRequest& Request, const TCHAR* Name)
	{
		for (const TPair<FString, TArray<FString>>& Pair : Request.Headers)
		{
			if (Pair.Key.Equals(Name, ESearchCase::IgnoreCase) && Pair.Value.Num() > 0)
			{
				return &Pair.Value[0];
			}
		}
		return nullptr;
	}

	/** True for an IPv4 literal in 127.0.0.0/8: exactly four decimal octets, so names like 127.example.com don't match. */
	static bool IsLoopbackIPv4(const FString& Host)
	{
		TArray<FString> Octets;
		Host.ParseIntoArray(Octets, TEXT("."), false);
		if (Octets.Num() != 4 || Octets[0] != TEXT("127"))
		{
			return false;
		}
		for (const FString& Octet : Octets)
		{
			if (Octet.IsEmpty() || Octet.Len() > 3)
			{
				return false;
			}
			for (const TCHAR Char : Octet)
			{
				if (!FChar::IsDigit(Char))
				{
					return false;
				}
			}
			if (FCString::Atoi(*Octet) > 255)
			{
				return false;
			}
		}
		return true;
	}

	/**
	 * True when a Host or Origin host (with or without a port) can only mean this machine: localhost, *.localhost
	 * (browsers never look those up in DNS), [::1] or a 127.x.y.z literal. Anything else, including DNS names that
	 * merely start with "127.", is refused: that is what stops DNS rebinding.
	 */
	static bool IsLocalHostName(const FString& InHost)
	{
		FString Host = InHost.TrimStartAndEnd().ToLower();
		if (Host == TEXT("::1"))
		{
			return true;
		}
		if (Host.StartsWith(TEXT("[")))
		{
			int32 End = INDEX_NONE;
			if (!Host.FindChar(TEXT(']'), End))
			{
				return false;
			}
			const FString Rest = Host.Mid(End + 1);
			if (!Rest.IsEmpty() && !Rest.StartsWith(TEXT(":")))
			{
				return false;
			}
			return Host.Mid(1, End - 1) == TEXT("::1");
		}
		int32 Colon = INDEX_NONE;
		if (Host.FindChar(TEXT(':'), Colon))
		{
			const FString Port = Host.Mid(Colon + 1);
			for (const TCHAR Char : Port)
			{
				if (!FChar::IsDigit(Char))
				{
					return false;
				}
			}
			Host.LeftInline(Colon);
		}
		if (Host == TEXT("localhost") || (Host.EndsWith(TEXT(".localhost")) && Host.Len() > 10))
		{
			return true;
		}
		return IsLoopbackIPv4(Host);
	}

	static bool IsLocalOrigin(const FString& Origin)
	{
		const FString Trimmed = Origin.TrimStartAndEnd();
		int32 SchemeEnd = Trimmed.Find(TEXT("://"));
		if (SchemeEnd == INDEX_NONE)
		{
			return false;
		}
		FString HostPart = Trimmed.Mid(SchemeEnd + 3);
		int32 Slash = INDEX_NONE;
		if (HostPart.FindChar(TEXT('/'), Slash))
		{
			HostPart.LeftInline(Slash);
		}
		return IsLocalHostName(HostPart);
	}

	static bool IsLoopbackPeer(const FHttpServerRequest& Request)
	{
		if (!Request.PeerAddress.IsValid())
		{
			return false; // Unknown caller: refuse rather than assume it is local.
		}
		const FString Ip = Request.PeerAddress->ToString(false).ToLower();
		return Ip.StartsWith(TEXT("127.")) || Ip == TEXT("::1") || Ip.StartsWith(TEXT("::ffff:127.")) || Ip == TEXT("0:0:0:0:0:0:0:1");
	}

	static TSharedPtr<FJsonObject> GetObjectField(const TSharedPtr<FJsonObject>& Object, const TCHAR* Name)
	{
		if (!Object.IsValid())
		{
			return nullptr;
		}
		const TSharedPtr<FJsonValue> Value = Object->TryGetField(Name);
		if (!Value.IsValid())
		{
			return nullptr;
		}
		if (Value->Type == EJson::Object)
		{
			return Value->AsObject();
		}
		if (Value->Type == EJson::String)
		{
			// Some clients send arguments as a JSON string.
			return AIBridge::ParseJsonObject(Value->AsString());
		}
		return nullptr;
	}

	static FString GetStringField(const TSharedPtr<FJsonObject>& Object, const TCHAR* Name)
	{
		FString Out;
		if (Object.IsValid())
		{
			Object->TryGetStringField(Name, Out);
		}
		return Out;
	}

	/**
	 * Makes sure the engine's HTTP listener for this port binds where we want. Returns a function that restores
	 * the original config once the listener exists.
	 */
	static TFunction<void()> ApplyBindAddressOverride(int32 Port, bool bLoopbackOnly)
	{
		const TCHAR* Section = TEXT("HTTPServer.Listeners");
		FString BindAddress = TEXT("localhost");
		GConfig->GetString(Section, TEXT("DefaultBindAddress"), BindAddress, GEngineIni);

		TArray<FString> Overrides;
		const bool bHadOverrides = GConfig->GetArray(Section, TEXT("ListenerOverrides"), Overrides, GEngineIni) > 0;
		for (const FString& Entry : Overrides)
		{
			uint32 EntryPort = 0;
			if (FParse::Value(*Entry, TEXT("Port="), EntryPort) && EntryPort == static_cast<uint32>(Port))
			{
				FString EntryAddress;
				if (FParse::Value(*Entry, TEXT("BindAddress="), EntryAddress))
				{
					BindAddress = EntryAddress.Replace(TEXT(")"), TEXT(""));
				}
				break;
			}
		}

		const bool bIsLoopback = BindAddress.Equals(TEXT("localhost"), ESearchCase::IgnoreCase) || BindAddress.StartsWith(TEXT("127."));
		if (bLoopbackOnly == bIsLoopback)
		{
			return [] {};
		}

		TArray<FString> NewOverrides;
		NewOverrides.Add(FString::Printf(TEXT("(Port=%d,BindAddress=%s)"), Port, bLoopbackOnly ? TEXT("127.0.0.1") : TEXT("any")));
		NewOverrides.Append(Overrides);
		GConfig->SetArray(Section, TEXT("ListenerOverrides"), NewOverrides, GEngineIni);

		return [Section, Overrides, bHadOverrides]
		{
			if (bHadOverrides)
			{
				GConfig->SetArray(Section, TEXT("ListenerOverrides"), Overrides, GEngineIni);
			}
			else
			{
				GConfig->RemoveKey(Section, TEXT("ListenerOverrides"), GEngineIni);
			}
		};
	}
}

/**
 * Runs queued requests from the editor's own tick, once per frame. Task-graph tasks (AsyncTask) can also run
 * inside engine waits such as FlushRenderingCommands, in the middle of another operation; the editor tick can't.
 */
class FAIBridgeRequestQueue : public FTickableEditorObject
{
public:
	void Add(TUniqueFunction<void()>&& Work)
	{
		FScopeLock Lock(&Mutex);
		Pending.Add(MoveTemp(Work));
	}

	/** Runs everything queued so far. Work queued meanwhile waits for the next tick. */
	void RunPending()
	{
		TArray<TUniqueFunction<void()>> Ready;
		{
			FScopeLock Lock(&Mutex);
			Swap(Ready, Pending);
		}
		for (TUniqueFunction<void()>& Work : Ready)
		{
			Work();
		}
	}

	virtual void Tick(float DeltaTime) override
	{
		RunPending();
	}

	virtual bool IsTickable() const override
	{
		FScopeLock Lock(&Mutex);
		return Pending.Num() > 0;
	}

	virtual ETickableTickType GetTickableTickType() const override
	{
		return ETickableTickType::Conditional;
	}

	virtual TStatId GetStatId() const override
	{
		RETURN_QUICK_DECLARE_CYCLE_STAT(FAIBridgeRequestQueue, STATGROUP_Tickables);
	}

private:
	mutable FCriticalSection Mutex;
	TArray<TUniqueFunction<void()>> Pending;
};

FAIBridgeMcpServer::FAIBridgeMcpServer()
	: RequestQueue(MakeUnique<FAIBridgeRequestQueue>())
{
}

FAIBridgeMcpServer::~FAIBridgeMcpServer()
{
	Stop();
}

FString FAIBridgeMcpServer::GetUrl() const
{
	return bRunning ? FString::Printf(TEXT("http://127.0.0.1:%d%s"), Port, *UrlPath) : FString();
}

bool FAIBridgeMcpServer::Start(int32 InPort, const FString& InUrlPath, FString& OutError)
{
	Stop();

	if (InPort <= 0 || InPort > 65535)
	{
		OutError = FString::Printf(TEXT("Invalid port %d."), InPort);
		return false;
	}

	FString Path = InUrlPath.TrimStartAndEnd();
	if (Path.IsEmpty())
	{
		Path = TEXT("/mcp");
	}
	if (!Path.StartsWith(TEXT("/")))
	{
		Path = TEXT("/") + Path;
	}
	while (Path.Len() > 1 && Path.EndsWith(TEXT("/")))
	{
		Path.LeftChopInline(1);
	}

	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	const bool bLoopbackOnly = !(Settings && Settings->bAllowRemoteConnections);

	FHttpServerModule& HttpServerModule = FHttpServerModule::Get();
	// Enable listeners first so GetHttpRouter binds right away and reports a busy port.
	HttpServerModule.StartAllListeners();

	{
		TFunction<void()> RestoreConfig = AIBridgeMcpPrivate::ApplyBindAddressOverride(InPort, bLoopbackOnly);
		Router = HttpServerModule.GetHttpRouter(static_cast<uint32>(InPort), /*bFailOnBindFailure*/ true);
		RestoreConfig();
	}

	if (!Router.IsValid())
	{
		OutError = FString::Printf(TEXT("Could not listen on port %d. Another program (or another Unreal Editor) is probably using it. Pick another port in Editor Preferences > Plugins > Unreal AI Bridge, or run AIBridge.StartServer <port>."), InPort);
		return false;
	}

	AliveToken = MakeShared<bool>(true);
	RouteHandle = Router->BindRoute(
		FHttpPath(Path),
		EHttpServerRequestVerbs::VERB_POST | EHttpServerRequestVerbs::VERB_GET | EHttpServerRequestVerbs::VERB_DELETE | EHttpServerRequestVerbs::VERB_OPTIONS,
		AIBridgeMcpPrivate::MakeRequestHandler([this](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
		{
			return HandleHttpRequest(Request, OnComplete);
		}));

	if (!RouteHandle.IsValid())
	{
		OutError = FString::Printf(TEXT("Path %s on port %d is already in use by another handler."), *Path, InPort);
		Router.Reset();
		AliveToken.Reset();
		return false;
	}

	HttpServerModule.StartAllListeners();

	Port = InPort;
	UrlPath = Path;
	bRunning = true;
	return true;
}

void FAIBridgeMcpServer::Stop()
{
	if (Router.IsValid() && RouteHandle.IsValid())
	{
		Router->UnbindRoute(RouteHandle);
	}
	RouteHandle.Reset();
	Router.Reset();
	AliveToken.Reset();
	bRunning = false;
	// Answer requests that were still waiting ("The MCP server was stopped.").
	if (RequestQueue.IsValid())
	{
		RequestQueue->RunPending();
	}
}

bool FAIBridgeMcpServer::ValidateRequest(const FHttpServerRequest& Request, int32& OutStatus, FString& OutError) const
{
	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	const bool bAllowRemote = Settings && Settings->bAllowRemoteConnections;

	if (!bAllowRemote)
	{
		if (!AIBridgeMcpPrivate::IsLoopbackPeer(Request))
		{
			OutStatus = 403;
			OutError = TEXT("Only local connections are allowed.");
			return false;
		}
		// DNS rebinding protection: the Host header must be there and name this machine.
		const FString* Host = AIBridgeMcpPrivate::FindHeader(Request, TEXT("Host"));
		if (!Host || !AIBridgeMcpPrivate::IsLocalHostName(*Host))
		{
			OutStatus = 403;
			OutError = TEXT("Host not allowed.");
			return false;
		}
		// Browsers send Origin; only local pages may talk to the editor.
		if (const FString* Origin = AIBridgeMcpPrivate::FindHeader(Request, TEXT("Origin")))
		{
			if (!AIBridgeMcpPrivate::IsLocalOrigin(*Origin))
			{
				OutStatus = 403;
				OutError = TEXT("Origin not allowed.");
				return false;
			}
		}
	}

	if (Settings && !Settings->AuthToken.IsEmpty())
	{
		const FString* Authorization = AIBridgeMcpPrivate::FindHeader(Request, TEXT("Authorization"));
		const FString Expected = TEXT("Bearer ") + Settings->AuthToken;
		if (!Authorization || !Authorization->TrimStartAndEnd().Equals(Expected, ESearchCase::CaseSensitive))
		{
			OutStatus = 401;
			OutError = TEXT("Missing or wrong bearer token.");
			return false;
		}
	}
	return true;
}

bool FAIBridgeMcpServer::HandleHttpRequest(const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete)
{
	int32 Status = 0;
	FString Error;
	if (!ValidateRequest(Request, Status, Error))
	{
		OnComplete(AIBridgeMcpPrivate::MakeRpcErrorResponse(-32600, Error, Status == 401 ? EHttpServerResponseCodes::Denied : EHttpServerResponseCodes::Forbidden));
		return true;
	}

	if (Request.Verb != EHttpServerRequestVerbs::VERB_POST)
	{
		// No server-initiated SSE stream and no sessions: GET and DELETE are not supported (allowed by the MCP spec).
		TUniquePtr<FHttpServerResponse> Response = AIBridgeMcpPrivate::MakeEmptyResponse(EHttpServerResponseCodes::BadMethod);
		Response->Headers.Add(TEXT("Allow"), TArray<FString>{ TEXT("POST") });
		OnComplete(MoveTemp(Response));
		return true;
	}

	// Browsers can't send application/json to another site without a CORS preflight, which this server never grants.
	const FString* ContentType = AIBridgeMcpPrivate::FindHeader(Request, TEXT("Content-Type"));
	if (!ContentType || !ContentType->TrimStartAndEnd().StartsWith(TEXT("application/json"), ESearchCase::IgnoreCase))
	{
		OnComplete(AIBridgeMcpPrivate::MakeRpcErrorResponse(-32600, TEXT("Content-Type must be application/json."), EHttpServerResponseCodes::UnsupportedMedia));
		return true;
	}

	FString Body;
	if (Request.Body.Num() > 0)
	{
		FUTF8ToTCHAR Converter(reinterpret_cast<const ANSICHAR*>(Request.Body.GetData()), Request.Body.Num());
		Body = FString(Converter.Length(), Converter.Get());
	}

	// Run from the editor's tick: not inside the HTTP server's tick, since tools can do anything (load maps,
	// compile, pump Slate), and not as a task-graph task, which can run in the middle of other engine work.
	TWeakPtr<bool> Alive = AliveToken;
	FHttpResultCallback Callback = OnComplete;
	RequestQueue->Add([this, Alive, Body = MoveTemp(Body), Callback]()
	{
		if (!Alive.IsValid())
		{
			Callback(AIBridgeMcpPrivate::MakeRpcErrorResponse(-32603, TEXT("The MCP server was stopped."), EHttpServerResponseCodes::ServiceUnavail));
			return;
		}
		ProcessPost(Body, Callback);
	});
	return true;
}

void FAIBridgeMcpServer::ProcessPost(const FString& Body, const FHttpResultCallback& OnComplete)
{
	const TSharedPtr<FJsonValue> Parsed = AIBridge::ParseJsonValue(Body);
	if (!Parsed.IsValid())
	{
		OnComplete(AIBridgeMcpPrivate::MakeRpcErrorResponse(-32700, TEXT("Parse error: the body is not valid JSON."), EHttpServerResponseCodes::BadRequest));
		return;
	}

	if (Parsed->Type == EJson::Array)
	{
		TArray<TSharedPtr<FJsonValue>> Responses;
		for (const TSharedPtr<FJsonValue>& Item : Parsed->AsArray())
		{
			if (Item.IsValid() && Item->Type == EJson::Object)
			{
				if (TSharedPtr<FJsonObject> Response = ProcessMessage(Item->AsObject()))
				{
					Responses.Add(MakeShared<FJsonValueObject>(Response));
				}
			}
		}
		if (Responses.Num() == 0)
		{
			OnComplete(AIBridgeMcpPrivate::MakeEmptyResponse(EHttpServerResponseCodes::Accepted));
			return;
		}
		OnComplete(AIBridgeMcpPrivate::MakeJsonResponse(AIBridge::JsonToString(MakeShared<FJsonValueArray>(Responses)), EHttpServerResponseCodes::Ok));
		return;
	}

	if (Parsed->Type != EJson::Object)
	{
		OnComplete(AIBridgeMcpPrivate::MakeRpcErrorResponse(-32600, TEXT("Invalid request."), EHttpServerResponseCodes::BadRequest));
		return;
	}

	const TSharedPtr<FJsonObject> Response = ProcessMessage(Parsed->AsObject());
	if (!Response.IsValid())
	{
		OnComplete(AIBridgeMcpPrivate::MakeEmptyResponse(EHttpServerResponseCodes::Accepted));
		return;
	}
	OnComplete(AIBridgeMcpPrivate::MakeJsonResponse(AIBridge::JsonToString(Response), EHttpServerResponseCodes::Ok));
}

TSharedPtr<FJsonObject> FAIBridgeMcpServer::ProcessMessage(const TSharedPtr<FJsonObject>& Message)
{
	if (!Message.IsValid())
	{
		return nullptr;
	}

	FString Method;
	const bool bHasMethod = Message->TryGetStringField(TEXT("method"), Method);
	const TSharedPtr<FJsonValue> Id = Message->TryGetField(TEXT("id"));
	const bool bHasId = Id.IsValid() && Id->Type != EJson::Null && Id->Type != EJson::None;

	if (!bHasMethod)
	{
		// A response to a server request (we send none) or junk: nothing to answer.
		return nullptr;
	}
	if (!bHasId)
	{
		// Notification (notifications/initialized, notifications/cancelled, ...).
		return nullptr;
	}

	TSharedPtr<FJsonObject> Params = AIBridgeMcpPrivate::GetObjectField(Message, TEXT("params"));
	if (!Params.IsValid())
	{
		Params = MakeShared<FJsonObject>();
	}

	TSharedPtr<FJsonObject> Result;
	if (Method == TEXT("initialize"))
	{
		Result = HandleInitialize(Params);
	}
	else if (Method == TEXT("ping") || Method == TEXT("logging/setLevel"))
	{
		Result = MakeShared<FJsonObject>();
	}
	else if (Method == TEXT("tools/list"))
	{
		Result = HandleToolsList();
	}
	else if (Method == TEXT("tools/call"))
	{
		Result = HandleToolsCall(Params);
	}
	else if (Method == TEXT("resources/list"))
	{
		Result = MakeShared<FJsonObject>();
		Result->SetArrayField(TEXT("resources"), {});
	}
	else if (Method == TEXT("resources/templates/list"))
	{
		Result = MakeShared<FJsonObject>();
		Result->SetArrayField(TEXT("resourceTemplates"), {});
	}
	else if (Method == TEXT("prompts/list"))
	{
		Result = MakeShared<FJsonObject>();
		Result->SetArrayField(TEXT("prompts"), {});
	}
	else
	{
		return AIBridgeMcpPrivate::MakeRpcError(Id, -32601, FString::Printf(TEXT("Method not found: %s"), *Method));
	}

	TSharedPtr<FJsonObject> Response = MakeShared<FJsonObject>();
	Response->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
	Response->SetField(TEXT("id"), Id);
	Response->SetObjectField(TEXT("result"), Result.IsValid() ? Result : MakeShared<FJsonObject>());
	return Response;
}

TSharedPtr<FJsonObject> FAIBridgeMcpServer::HandleInitialize(const TSharedPtr<FJsonObject>& Params) const
{
	const FString Requested = AIBridgeMcpPrivate::GetStringField(Params, TEXT("protocolVersion"));
	FString Version = AIBridgeMcpPrivate::SupportedProtocolVersions[0];
	for (const TCHAR* Supported : AIBridgeMcpPrivate::SupportedProtocolVersions)
	{
		if (Requested == Supported)
		{
			Version = Requested;
			break;
		}
	}

	TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("protocolVersion"), Version);

	TSharedPtr<FJsonObject> Capabilities = MakeShared<FJsonObject>();
	TSharedPtr<FJsonObject> ToolsCapability = MakeShared<FJsonObject>();
	ToolsCapability->SetBoolField(TEXT("listChanged"), false);
	Capabilities->SetObjectField(TEXT("tools"), ToolsCapability);
	Capabilities->SetObjectField(TEXT("logging"), MakeShared<FJsonObject>());
	Result->SetObjectField(TEXT("capabilities"), Capabilities);

	FString PluginVersion = TEXT("1.0.0");
	if (TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("UnrealAIBridge")))
	{
		PluginVersion = Plugin->GetDescriptor().VersionName;
	}
	TSharedPtr<FJsonObject> ServerInfo = MakeShared<FJsonObject>();
	ServerInfo->SetStringField(TEXT("name"), TEXT("unreal-ai-bridge"));
	ServerInfo->SetStringField(TEXT("title"), TEXT("Unreal AI Bridge"));
	ServerInfo->SetStringField(TEXT("version"), PluginVersion);
	Result->SetObjectField(TEXT("serverInfo"), ServerInfo);

	const FString ProjectFile = FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath());
	TSharedPtr<FJsonObject> Instance = MakeShared<FJsonObject>();
	Instance->SetNumberField(TEXT("processId"), FPlatformProcess::GetCurrentProcessId());
	Instance->SetStringField(TEXT("engineVersion"), FEngineVersion::Current().ToString());
	Instance->SetStringField(TEXT("projectName"), FApp::GetProjectName());
	Instance->SetStringField(TEXT("projectDirectory"), AIBridge::GetProjectDir());
	Instance->SetStringField(TEXT("projectFile"), ProjectFile);
	Instance->SetStringField(TEXT("engineDirectory"), FPaths::ConvertRelativePathToFull(FPaths::EngineDir()));
	TSharedPtr<FJsonObject> Meta = MakeShared<FJsonObject>();
	Meta->SetObjectField(TEXT("unrealaibridge/instance"), Instance);
	Result->SetObjectField(TEXT("_meta"), Meta);

	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	const bool bToolSearch = !Settings || Settings->bEnableToolSearch;
	FString Instructions = FString::Printf(
		TEXT("Live control of a running Unreal Editor %s (project %s, %s, editor process %u) through Unreal AI Bridge.\n"),
		*FEngineVersion::Current().ToString(EVersionComponent::Patch), FApp::GetProjectName(), *ProjectFile, FPlatformProcess::GetCurrentProcessId());
	if (bToolSearch)
	{
		Instructions += TEXT("Tools are grouped in toolsets: call list_toolsets, then describe_toolset for schemas, then call_tool with toolset_name, tool_name and arguments.\n");
	}
	Instructions += TEXT("Actors are addressed by their Outliner label. ObjectTools reads and writes any property and calls any function on any object; PythonTools.execute_python runs editor Python with the full unreal module for anything else. ")
		TEXT("Read every result before the next step: failures come back as errors with the editor's log attached. Mutating tools are undoable (EditorTools.undo). ")
		TEXT("Save with EditorTools.save_all after significant changes. Project-specific guidance: AgentSkillToolset.ListSkills.");
	Result->SetStringField(TEXT("instructions"), Instructions);
	return Result;
}

TSharedPtr<FJsonObject> FAIBridgeMcpServer::MakeToolDefinition(const FString& Name, const FString& Description, const TSharedPtr<FJsonObject>& Schema, bool bReadOnly, bool bDestructive)
{
	TSharedPtr<FJsonObject> Tool = MakeShared<FJsonObject>();
	Tool->SetStringField(TEXT("name"), Name);
	Tool->SetStringField(TEXT("description"), Description);
	Tool->SetObjectField(TEXT("inputSchema"), Schema.IsValid() ? Schema : FAIBridgeSchema().Build());
	TSharedPtr<FJsonObject> Annotations = MakeShared<FJsonObject>();
	Annotations->SetBoolField(TEXT("readOnlyHint"), bReadOnly);
	Annotations->SetBoolField(TEXT("destructiveHint"), bDestructive);
	Annotations->SetBoolField(TEXT("openWorldHint"), false);
	Tool->SetObjectField(TEXT("annotations"), Annotations);
	return Tool;
}

TSharedPtr<FJsonObject> FAIBridgeMcpServer::HandleToolsList() const
{
	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	const bool bToolSearch = !Settings || Settings->bEnableToolSearch;

	TArray<TSharedPtr<FJsonValue>> Tools;
	if (bToolSearch)
	{
		Tools.Add(MakeShared<FJsonValueObject>(MakeToolDefinition(
			TEXT("list_toolsets"),
			TEXT("Lists the Unreal Editor toolsets (actors, levels, assets, Blueprints, materials, properties and functions of any object, Python, console, viewport and Play-In-Editor, Live Coding, project files and settings, project skills) with a description of each. Start here."),
			FAIBridgeSchema().Build(), true, false)));
		Tools.Add(MakeShared<FJsonValueObject>(MakeToolDefinition(
			TEXT("describe_toolset"),
			TEXT("Returns the tools in one or more toolsets with their descriptions and input schemas, so you can call them with call_tool."),
			FAIBridgeSchema()
				.Str(TEXT("toolset_name"), TEXT("Toolset to describe, e.g. ActorTools."))
				.StrArray(TEXT("toolset_names"), TEXT("Several toolsets to describe at once."))
				.Build(), true, false)));
		Tools.Add(MakeShared<FJsonValueObject>(MakeToolDefinition(
			TEXT("call_tool"),
			TEXT("Runs one tool from a toolset in the live Unreal Editor and returns its result. Read the tool's schema with describe_toolset first."),
			FAIBridgeSchema()
				.Str(TEXT("toolset_name"), TEXT("Toolset that owns the tool, e.g. ActorTools."), true)
				.Str(TEXT("tool_name"), TEXT("Tool to run, e.g. spawn_actor."), true)
				.Obj(TEXT("arguments"), TEXT("Arguments matching the tool's input schema."))
				.Build(), false, true)));
	}
	else
	{
		for (const FAIBridgeToolset& Set : FAIBridgeToolRegistry::Get().GetToolsets())
		{
			for (const FAIBridgeTool& Tool : Set.Tools)
			{
				FString Name = Set.Name + TEXT("__") + Tool.Name;
				if (Name.Len() > 64)
				{
					Name.LeftInline(64);
				}
				Tools.Add(MakeShared<FJsonValueObject>(MakeToolDefinition(Name, FString::Printf(TEXT("[%s] %s"), *Set.Name, *Tool.Description), Tool.InputSchema, Tool.bReadOnly, Tool.bDestructive)));
			}
		}
	}

	TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetArrayField(TEXT("tools"), Tools);
	return Result;
}

TSharedPtr<FJsonObject> FAIBridgeMcpServer::MakeTextResult(const FString& Text, bool bIsError)
{
	TSharedPtr<FJsonObject> Result = MakeShared<FJsonObject>();
	TSharedPtr<FJsonObject> Block = MakeShared<FJsonObject>();
	Block->SetStringField(TEXT("type"), TEXT("text"));
	Block->SetStringField(TEXT("text"), Text);
	Result->SetArrayField(TEXT("content"), { MakeShared<FJsonValueObject>(Block) });
	Result->SetBoolField(TEXT("isError"), bIsError);
	return Result;
}

TSharedPtr<FJsonObject> FAIBridgeMcpServer::MakeCallResult(const FAIBridgeResult& Result)
{
	TArray<TSharedPtr<FJsonValue>> Content;

	TSharedPtr<FJsonObject> TextBlock = MakeShared<FJsonObject>();
	TextBlock->SetStringField(TEXT("type"), TEXT("text"));
	TextBlock->SetStringField(TEXT("text"), Result.Text.IsEmpty() ? (Result.bIsError ? TEXT("Error") : TEXT("OK")) : Result.Text);
	Content.Add(MakeShared<FJsonValueObject>(TextBlock));

	for (const FAIBridgeImage& Image : Result.Images)
	{
		TSharedPtr<FJsonObject> ImageBlock = MakeShared<FJsonObject>();
		ImageBlock->SetStringField(TEXT("type"), TEXT("image"));
		ImageBlock->SetStringField(TEXT("data"), Image.Base64Data);
		ImageBlock->SetStringField(TEXT("mimeType"), Image.MimeType);
		Content.Add(MakeShared<FJsonValueObject>(ImageBlock));
	}

	if (!Result.LogText.IsEmpty())
	{
		TSharedPtr<FJsonObject> LogBlock = MakeShared<FJsonObject>();
		LogBlock->SetStringField(TEXT("type"), TEXT("text"));
		LogBlock->SetStringField(TEXT("text"), Result.LogText);
		Content.Add(MakeShared<FJsonValueObject>(LogBlock));
	}

	TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
	Out->SetArrayField(TEXT("content"), Content);
	Out->SetBoolField(TEXT("isError"), Result.bIsError);
	return Out;
}

TSharedPtr<FJsonObject> FAIBridgeMcpServer::RunMetaListToolsets() const
{
	const TArray<TSharedPtr<FJsonValue>> Sets = FAIBridgeToolRegistry::Get().ListToolsetsJson();
	return MakeTextResult(AIBridge::JsonToString(MakeShared<FJsonValueArray>(Sets)), false);
}

TSharedPtr<FJsonObject> FAIBridgeMcpServer::RunMetaDescribeToolset(const TSharedPtr<FJsonObject>& Arguments) const
{
	const FAIBridgeArgs Args(Arguments);
	TArray<FString> Names = Args.GetStringArray(TEXT("toolset_names"));
	const FString Single = Args.GetString(TEXT("toolset_name"));
	if (!Single.IsEmpty())
	{
		Names.AddUnique(Single);
	}
	if (Names.Num() == 0)
	{
		return MakeTextResult(TEXT("Give toolset_name (or toolset_names). list_toolsets shows the names."), true);
	}

	FAIBridgeToolRegistry& Registry = FAIBridgeToolRegistry::Get();
	TArray<TSharedPtr<FJsonValue>> Described;
	TArray<FString> Unknown;
	for (const FString& Name : Names)
	{
		if (const FAIBridgeToolset* Set = Registry.FindToolset(Name))
		{
			Described.Add(MakeShared<FJsonValueObject>(Registry.DescribeToolsetJson(*Set)));
		}
		else
		{
			Unknown.Add(Name);
		}
	}
	if (Described.Num() == 0)
	{
		TArray<FString> Available;
		for (const FAIBridgeToolset& Set : Registry.GetToolsets())
		{
			Available.Add(Set.Name);
		}
		return MakeTextResult(FString::Printf(TEXT("Unknown toolset(s): %s. Available: %s"), *FString::Join(Unknown, TEXT(", ")), *FString::Join(Available, TEXT(", "))), true);
	}
	FString Text = Described.Num() == 1 ? AIBridge::JsonToString(Described[0]) : AIBridge::JsonToString(MakeShared<FJsonValueArray>(Described));
	if (Unknown.Num() > 0)
	{
		Text += FString::Printf(TEXT("\nUnknown toolset(s): %s"), *FString::Join(Unknown, TEXT(", ")));
	}
	return MakeTextResult(Text, false);
}

TSharedPtr<FJsonObject> FAIBridgeMcpServer::RunMetaCallTool(const TSharedPtr<FJsonObject>& Arguments)
{
	FString ToolsetName = AIBridgeMcpPrivate::GetStringField(Arguments, TEXT("toolset_name"));
	FString ToolName = AIBridgeMcpPrivate::GetStringField(Arguments, TEXT("tool_name"));
	TSharedPtr<FJsonObject> ToolArguments = AIBridgeMcpPrivate::GetObjectField(Arguments, TEXT("arguments"));
	if (!ToolArguments.IsValid())
	{
		ToolArguments = MakeShared<FJsonObject>();
	}

	if (ToolsetName.IsEmpty())
	{
		FString Left, Right;
		if (ToolName.Split(TEXT("."), &Left, &Right))
		{
			ToolsetName = Left;
			ToolName = Right;
		}
		else if (ToolName == TEXT("list_toolsets"))
		{
			return RunMetaListToolsets();
		}
		else if (ToolName == TEXT("describe_toolset"))
		{
			return RunMetaDescribeToolset(ToolArguments);
		}
		else
		{
			return MakeTextResult(TEXT("toolset_name is required (call_tool cannot dispatch itself). list_toolsets shows the toolsets."), true);
		}
	}
	if (ToolName.IsEmpty())
	{
		return MakeTextResult(TEXT("tool_name is required. describe_toolset shows the tools in a toolset."), true);
	}

	return MakeCallResult(FAIBridgeToolRegistry::Get().CallTool(ToolsetName, ToolName, ToolArguments, TEXT("mcp")));
}

TSharedPtr<FJsonObject> FAIBridgeMcpServer::HandleToolsCall(const TSharedPtr<FJsonObject>& Params)
{
	const FString Name = AIBridgeMcpPrivate::GetStringField(Params, TEXT("name"));
	TSharedPtr<FJsonObject> Arguments = AIBridgeMcpPrivate::GetObjectField(Params, TEXT("arguments"));
	if (!Arguments.IsValid())
	{
		Arguments = MakeShared<FJsonObject>();
	}

	if (Name == TEXT("list_toolsets"))
	{
		return RunMetaListToolsets();
	}
	if (Name == TEXT("describe_toolset"))
	{
		return RunMetaDescribeToolset(Arguments);
	}
	if (Name == TEXT("call_tool"))
	{
		return RunMetaCallTool(Arguments);
	}

	// Native mode: "Toolset__tool".
	FString ToolsetName, ToolName;
	if (Name.Split(TEXT("__"), &ToolsetName, &ToolName))
	{
		return MakeCallResult(FAIBridgeToolRegistry::Get().CallTool(ToolsetName, ToolName, Arguments, TEXT("mcp")));
	}

	return MakeTextResult(FString::Printf(TEXT("Unknown tool '%s'."), *Name), true);
}
