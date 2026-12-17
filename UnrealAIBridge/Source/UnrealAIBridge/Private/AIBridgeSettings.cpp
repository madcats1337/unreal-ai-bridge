#include "AIBridgeSettings.h"

#include "AIBridgeTypes.h"
#include "UnrealAIBridgeModule.h"

#define LOCTEXT_NAMESPACE "UnrealAIBridge"

UAIBridgeSettings::UAIBridgeSettings()
{
}

#if WITH_EDITOR
FText UAIBridgeSettings::GetSectionText() const
{
	return LOCTEXT("SettingsSection", "Unreal AI Bridge");
}

FText UAIBridgeSettings::GetSectionDescription() const
{
	return LOCTEXT("SettingsDescription", "MCP server for AI agents such as Claude Code, and the in-editor Claude chat.");
}

void UAIBridgeSettings::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	const FName Name = PropertyChangedEvent.GetMemberPropertyName();
	if (Name == GET_MEMBER_NAME_CHECKED(UAIBridgeSettings, ServerPort)
		|| Name == GET_MEMBER_NAME_CHECKED(UAIBridgeSettings, ServerUrlPath)
		|| Name == GET_MEMBER_NAME_CHECKED(UAIBridgeSettings, bAllowRemoteConnections))
	{
		if (FUnrealAIBridgeModule::IsAvailable() && FUnrealAIBridgeModule::Get().IsServerRunning())
		{
			FString Error;
			if (!FUnrealAIBridgeModule::Get().RestartServer(Error))
			{
				UE_LOG(LogAIBridge, Error, TEXT("Could not restart the MCP server: %s"), *Error);
			}
		}
	}
}
#endif

FString UAIBridgeSettings::GetEffortString() const
{
	switch (Effort)
	{
	case EAIBridgeEffort::Low: return TEXT("low");
	case EAIBridgeEffort::Medium: return TEXT("medium");
	case EAIBridgeEffort::High: return TEXT("high");
	case EAIBridgeEffort::XHigh: return TEXT("xhigh");
	case EAIBridgeEffort::Max: return TEXT("max");
	default: return TEXT("medium");
	}
}

#undef LOCTEXT_NAMESPACE
