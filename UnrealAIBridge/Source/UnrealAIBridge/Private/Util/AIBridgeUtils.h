#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

class AActor;
class UActorComponent;
class UClass;
class UEnum;
class UScriptStruct;
class UWorld;
struct FAssetData;

namespace AIBridge
{
	/** The level editor's world. */
	UWorld* GetEditorWorld();
	/** The Play-In-Editor world, or null when not playing. */
	UWorld* GetPIEWorld();
	/** "editor" (default), "pie" / "game" / "play". */
	UWorld* GetWorld(const FString& Which, FString& OutError);

	/** Finds an actor by label, name or object path. */
	AActor* FindActor(UWorld* World, const FString& Ref);
	bool FindActors(UWorld* World, const TArray<FString>& Refs, TArray<AActor*>& OutActors, FString& OutError);
	UActorComponent* FindComponent(AActor* Actor, const FString& Name);
	FString GetActorLabelOrName(const AActor* Actor);

	/** "/Game/A/B" -> "/Game/A/B.B". Leaves full object paths alone. */
	FString NormalizeObjectPath(const FString& Path);
	/** "/Game/A/B" or "/Game/A/B.B" -> folder "/Game/A", name "B". */
	bool SplitAssetPath(const FString& AssetPath, FString& OutFolder, FString& OutName);
	/** "/Game/A/B.B" -> "/Game/A/B". */
	FString ToPackageName(const FString& AssetPath);

	UObject* LoadAssetByPath(const FString& Path);

	/**
	 * Resolves a reference to any object: an actor label/name in the given world, "Actor.Component",
	 * an asset or object path, an editor/engine/world subsystem class name, or a class (returns its default object).
	 */
	UObject* ResolveObject(const FString& Ref, UWorld* World, FString& OutError);

	/** Resolves "StaticMeshActor", "AStaticMeshActor", "/Script/Engine.StaticMeshActor", "/Game/BP/BP_Door" or "BP_Door". */
	UClass* ResolveClass(const FString& Ref, FString& OutError, UClass* RequiredBase = nullptr);
	UScriptStruct* ResolveStruct(const FString& Ref);
	UEnum* ResolveEnum(const FString& Ref);

	TSharedPtr<FJsonValue> VectorToJson(const FVector& V);
	TSharedPtr<FJsonValue> RotatorToJson(const FRotator& R);
	TSharedPtr<FJsonValue> StringArrayToJson(const TArray<FString>& Strings);

	TSharedPtr<FJsonObject> DescribeActor(AActor* Actor, bool bDetailed);
	TSharedPtr<FJsonObject> DescribeAsset(const FAssetData& Asset);

	FString JsonToString(const TSharedPtr<FJsonObject>& Object, bool bPretty = false);
	FString JsonToString(const TSharedPtr<FJsonValue>& Value, bool bPretty = false);
	TSharedPtr<FJsonObject> ParseJsonObject(const FString& Text);
	TSharedPtr<FJsonValue> ParseJsonValue(const FString& Text);

	/** Absolute project directory with a trailing slash. */
	FString GetProjectDir();
	/** Resolves a path relative to the project (or absolute) and enforces the file-access setting. */
	bool ResolveFilePath(const FString& InPath, FString& OutAbsolutePath, FString& OutError);

	/** Redraws level viewports after a change. */
	void RedrawViewports();
}
