#include "AIBridgeScriptLibrary.h"

#include "AIBridgeToolRegistry.h"
#include "UnrealAIBridgeModule.h"
#include "Util/AIBridgeUtils.h"

FString UAIBridgeScriptLibrary::CallTool(const FString& Toolset, const FString& Tool, const FString& ArgumentsJson)
{
	TSharedPtr<FJsonObject> Arguments;
	if (!ArgumentsJson.TrimStartAndEnd().IsEmpty())
	{
		Arguments = AIBridge::ParseJsonObject(ArgumentsJson);
		if (!Arguments.IsValid())
		{
			TSharedPtr<FJsonObject> Error = MakeShared<FJsonObject>();
			Error->SetBoolField(TEXT("is_error"), true);
			Error->SetStringField(TEXT("text"), TEXT("ArgumentsJson is not a JSON object."));
			return AIBridge::JsonToString(Error);
		}
	}

	const FAIBridgeResult Result = FAIBridgeToolRegistry::Get().CallTool(Toolset, Tool, Arguments, TEXT("script"));
	TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
	Out->SetBoolField(TEXT("is_error"), Result.bIsError);
	Out->SetStringField(TEXT("text"), Result.Text);
	Out->SetStringField(TEXT("log"), Result.LogText);
	Out->SetNumberField(TEXT("image_count"), Result.Images.Num());
	return AIBridge::JsonToString(Out);
}

FString UAIBridgeScriptLibrary::ListToolsets()
{
	return AIBridge::JsonToString(MakeShared<FJsonValueArray>(FAIBridgeToolRegistry::Get().ListToolsetsJson()));
}

FString UAIBridgeScriptLibrary::DescribeToolset(const FString& Toolset)
{
	const FAIBridgeToolRegistry& Registry = FAIBridgeToolRegistry::Get();
	if (const FAIBridgeToolset* Set = Registry.FindToolset(Toolset))
	{
		return AIBridge::JsonToString(Registry.DescribeToolsetJson(*Set));
	}
	return FString();
}

bool UAIBridgeScriptLibrary::StartServer(int32 Port)
{
	FString Error;
	const bool bOk = FUnrealAIBridgeModule::Get().StartServer(Port, Error);
	if (!bOk)
	{
		UE_LOG(LogAIBridge, Error, TEXT("%s"), *Error);
	}
	return bOk;
}

void UAIBridgeScriptLibrary::StopServer()
{
	FUnrealAIBridgeModule::Get().StopServer();
}

bool UAIBridgeScriptLibrary::IsServerRunning()
{
	return FUnrealAIBridgeModule::IsAvailable() && FUnrealAIBridgeModule::Get().IsServerRunning();
}

FString UAIBridgeScriptLibrary::GetServerUrl()
{
	return FUnrealAIBridgeModule::IsAvailable() ? FUnrealAIBridgeModule::Get().GetServerUrl() : FString();
}
