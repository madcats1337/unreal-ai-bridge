#include "AIBridgeToolRegistry.h"

#include "AIBridgeSettings.h"
#include "Editor.h"
#include "HAL/PlatformTime.h"
#include "Misc/CoreMisc.h"
#include "ScopedTransaction.h"
#include "Util/AIBridgeLogCapture.h"

FAIBridgeToolRegistry& FAIBridgeToolRegistry::Get()
{
	static FAIBridgeToolRegistry Instance;
	return Instance;
}

void FAIBridgeToolRegistry::RegisterToolset(FAIBridgeToolset Toolset)
{
	check(IsInGameThread());
	const int32 Existing = Toolsets.IndexOfByPredicate([&Toolset](const FAIBridgeToolset& Set)
	{
		return Set.Name.Equals(Toolset.Name, ESearchCase::IgnoreCase);
	});
	if (Existing != INDEX_NONE)
	{
		Toolsets[Existing] = MoveTemp(Toolset);
	}
	else
	{
		Toolsets.Add(MoveTemp(Toolset));
	}
	ToolsetsChanged.Broadcast();
}

void FAIBridgeToolRegistry::UnregisterToolset(const FString& Name)
{
	check(IsInGameThread());
	if (Toolsets.RemoveAll([&Name](const FAIBridgeToolset& Set) { return Set.Name.Equals(Name, ESearchCase::IgnoreCase); }) > 0)
	{
		ToolsetsChanged.Broadcast();
	}
}

void FAIBridgeToolRegistry::UnregisterAll()
{
	Toolsets.Reset();
	ToolsetsChanged.Broadcast();
}

const FAIBridgeToolset* FAIBridgeToolRegistry::FindToolset(const FString& Name) const
{
	return Toolsets.FindByPredicate([&Name](const FAIBridgeToolset& Set) { return Set.Name.Equals(Name, ESearchCase::IgnoreCase); });
}

const FAIBridgeTool* FAIBridgeToolRegistry::FindTool(const FString& ToolsetName, const FString& ToolName, const FAIBridgeToolset** OutToolset) const
{
	const FAIBridgeToolset* Set = FindToolset(ToolsetName);
	if (OutToolset)
	{
		*OutToolset = Set;
	}
	if (!Set)
	{
		return nullptr;
	}
	return Set->Tools.FindByPredicate([&ToolName](const FAIBridgeTool& Tool) { return Tool.Name.Equals(ToolName, ESearchCase::IgnoreCase); });
}

FAIBridgeResult FAIBridgeToolRegistry::CallTool(const FString& ToolsetName, const FString& ToolName, const TSharedPtr<FJsonObject>& Arguments, const FString& Caller)
{
	if (!IsInGameThread())
	{
		return FAIBridgeResult::Error(TEXT("Tools must run on the game thread."));
	}

	const FAIBridgeToolset* Set = nullptr;
	const FAIBridgeTool* Tool = FindTool(ToolsetName, ToolName, &Set);
	if (!Set)
	{
		TArray<FString> Names;
		for (const FAIBridgeToolset& Each : Toolsets)
		{
			Names.Add(Each.Name);
		}
		return FAIBridgeResult::Error(FString::Printf(TEXT("Unknown toolset '%s'. Available toolsets: %s"), *ToolsetName, *FString::Join(Names, TEXT(", "))));
	}
	if (!Tool)
	{
		TArray<FString> Names;
		for (const FAIBridgeTool& Each : Set->Tools)
		{
			Names.Add(Each.Name);
		}
		return FAIBridgeResult::Error(FString::Printf(TEXT("Unknown tool '%s' in toolset '%s'. Available tools: %s"), *ToolName, *Set->Name, *FString::Join(Names, TEXT(", "))));
	}

	// Copy what we need: a tool may register or unregister toolsets while it runs.
	const FAIBridgeToolHandler Handler = Tool->Handler;
	const bool bTransactional = Tool->bTransactional && !Tool->bReadOnly && GEditor != nullptr;
	const FString SetName = Set->Name;
	const FString FullName = Set->Name + TEXT(".") + Tool->Name;

	if (!Handler)
	{
		return FAIBridgeResult::Error(FString::Printf(TEXT("Tool %s has no handler."), *FullName));
	}

	const FAIBridgeArgs Args(Arguments);
	FAIBridgeLogCapture& LogCapture = FAIBridgeLogCapture::Get();
	const uint64 LogStart = LogCapture.GetNextSequence();
	const double StartTime = FPlatformTime::Seconds();

	FAIBridgeResult Result;
	{
		// Modal dialogs would block the editor while nobody is looking at it.
		TGuardValue<bool> UnattendedGuard(GIsRunningUnattendedScript, true);
		TUniquePtr<FScopedTransaction> Transaction;
		if (bTransactional)
		{
			Transaction = MakeUnique<FScopedTransaction>(FText::FromString(FString::Printf(TEXT("AI: %s"), *FullName)));
		}
		Result = Handler(Args);
	}

	const double Seconds = FPlatformTime::Seconds() - StartTime;

	// Report warnings and errors the editor logged while the tool ran.
	const TArray<FAIBridgeLogCapture::FEntry> Logged = LogCapture.GetEntries(LogStart, ELogVerbosity::Warning, 40);
	TArray<FString> LogLines;
	for (const FAIBridgeLogCapture::FEntry& Entry : Logged)
	{
		if (Entry.Category == LogAIBridge.GetCategoryName())
		{
			continue;
		}
		LogLines.Add(FString::Printf(TEXT("%s %s: %s"), FAIBridgeLogCapture::VerbosityToString(Entry.Verbosity), *Entry.Category.ToString(), *Entry.Message));
	}
	if (LogLines.Num() > 0)
	{
		Result.LogText = FString::Printf(TEXT("Editor log during this call:\n%s"), *FString::Join(LogLines, TEXT("\n")));
	}

	if (Result.Text.Len() > MaxResultChars)
	{
		const int32 FullLen = Result.Text.Len();
		Result.Text = Result.Text.Left(MaxResultChars) + FString::Printf(TEXT("\n... [truncated: %d of %d characters shown. Narrow the request, e.g. with filters or a limit.]"), MaxResultChars, FullLen);
	}

	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	if (!Settings || Settings->bLogToolCalls)
	{
		UE_LOG(LogAIBridge, Log, TEXT("[%s] %s %s (%.0f ms)"), *Caller, *FullName, Result.bIsError ? TEXT("FAILED") : TEXT("ok"), Seconds * 1000.0);
		if (Result.bIsError)
		{
			UE_LOG(LogAIBridge, Log, TEXT("  %s"), *Result.Text.Left(500));
		}
	}

	ToolCalled.Broadcast(SetName, ToolName, Caller, Result, Seconds);
	return Result;
}

TArray<TSharedPtr<FJsonValue>> FAIBridgeToolRegistry::ListToolsetsJson() const
{
	TArray<TSharedPtr<FJsonValue>> Out;
	for (const FAIBridgeToolset& Set : Toolsets)
	{
		TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetStringField(TEXT("name"), Set.Name);
		Obj->SetStringField(TEXT("description"), Set.Description);
		Obj->SetNumberField(TEXT("tool_count"), Set.Tools.Num());
		Out.Add(MakeShared<FJsonValueObject>(Obj));
	}
	return Out;
}

TSharedPtr<FJsonObject> FAIBridgeToolRegistry::DescribeToolsetJson(const FAIBridgeToolset& Toolset) const
{
	TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
	Obj->SetStringField(TEXT("name"), Toolset.Name);
	Obj->SetStringField(TEXT("description"), Toolset.Description);
	TArray<TSharedPtr<FJsonValue>> Tools;
	for (const FAIBridgeTool& Tool : Toolset.Tools)
	{
		TSharedPtr<FJsonObject> ToolObj = MakeShared<FJsonObject>();
		ToolObj->SetStringField(TEXT("name"), Tool.Name);
		ToolObj->SetStringField(TEXT("description"), Tool.Description);
		ToolObj->SetObjectField(TEXT("input_schema"), Tool.InputSchema.IsValid() ? Tool.InputSchema : MakeShared<FJsonObject>());
		if (Tool.bReadOnly)
		{
			ToolObj->SetBoolField(TEXT("read_only"), true);
		}
		if (Tool.bDestructive)
		{
			ToolObj->SetBoolField(TEXT("destructive"), true);
		}
		Tools.Add(MakeShared<FJsonValueObject>(ToolObj));
	}
	Obj->SetArrayField(TEXT("tools"), Tools);
	return Obj;
}
