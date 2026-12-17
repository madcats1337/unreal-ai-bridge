#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

class FProperty;
class UClass;
class UFunction;
class UObject;
class UStruct;

/** Reading and writing any UPROPERTY and calling any UFUNCTION through reflection, with JSON values. */
namespace AIBridgeReflection
{
	struct FPropertyTarget
	{
		FProperty* Property = nullptr;
		void* ValuePtr = nullptr;
		/** The object that owns the value (follows object references in the path). */
		UObject* OwnerObject = nullptr;
		/** The top-level property of OwnerObject that contains the value. */
		FProperty* MemberProperty = nullptr;
	};

	/** Finds a property by name, authored name, display name, or bool name without the "b" prefix. */
	FProperty* FindPropertyByName(const UStruct* Struct, const FString& Name);

	/**
	 * Resolves a property path on an object. Segments are separated by dots and may index arrays:
	 * "StaticMeshComponent.RelativeLocation", "Tags[0]", "Settings.Bloom.Intensity".
	 * Object references are followed, and on actors a segment may name a component.
	 */
	bool ResolvePropertyPath(UObject* Root, const FString& Path, FPropertyTarget& Out, FString& OutError);

	/** Converts a property value to JSON. Values whose JSON exceeds MaxChars are replaced by a note. */
	TSharedPtr<FJsonValue> ValueToJson(FProperty* Property, const void* ValuePtr, int32 MaxChars = 4000);

	/** Writes JSON into a property value. Accepts object paths, actor labels, enum names, [x,y,z] arrays and export text. */
	bool JsonToValue(const TSharedPtr<FJsonValue>& Json, FProperty* Property, void* ValuePtr, UObject* Owner, FString& OutError);

	/** Sets a property by path with Modify/PreEditChange/PostEditChangeProperty, like the Details panel. */
	bool SetPropertyByPath(UObject* Root, const FString& Path, const TSharedPtr<FJsonValue>& Json, FString& OutError, TSharedPtr<FJsonValue>* OutNewValue = nullptr);

	FString DescribeType(const FProperty* Property);
	TSharedPtr<FJsonObject> DescribeProperty(const FProperty* Property);
	TSharedPtr<FJsonObject> DescribeFunction(const UFunction* Function);

	/** Finds a function by name, "K2_" name or display name, including inherited functions. */
	UFunction* FindFunction(const UClass* Class, const FString& Name);

	/**
	 * Calls a function with arguments given as a JSON object keyed by parameter name.
	 * Static functions run on the class default object. World context parameters are filled in automatically.
	 * OutResult receives "return_value" and any output parameters.
	 */
	bool CallFunction(UObject* Target, UFunction* Function, const TSharedPtr<FJsonObject>& Args, TSharedPtr<FJsonObject>& OutResult, FString& OutError);
}
