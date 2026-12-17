#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Templates/Function.h"

UNREALAIBRIDGE_API DECLARE_LOG_CATEGORY_EXTERN(LogAIBridge, Log, All);

/** An image returned by a tool. Sent to MCP clients and to Claude as an image content block. */
struct UNREALAIBRIDGE_API FAIBridgeImage
{
	FString Base64Data;
	FString MimeType;
};

/** Result of a tool call. Returning normally with bIsError=false means success. */
struct UNREALAIBRIDGE_API FAIBridgeResult
{
	bool bIsError = false;

	/** Main text payload. For structured results this is the serialized JSON of Data. */
	FString Text;

	/** Structured payload, if any. */
	TSharedPtr<FJsonValue> Data;

	/** Images (screenshots). */
	TArray<FAIBridgeImage> Images;

	/** Warnings and errors the editor logged while the tool ran. Filled in by the registry. */
	FString LogText;

	static FAIBridgeResult Success(const TSharedPtr<FJsonObject>& Object);
	static FAIBridgeResult Success(const TSharedPtr<FJsonValue>& Value);
	static FAIBridgeResult Message(const FString& InText);
	static FAIBridgeResult Error(const FString& InMessage);

	FAIBridgeResult& AddImage(const FString& Base64, const FString& Mime);
};

/** Read-only view of a tool's JSON arguments, lenient about how values are encoded. */
class UNREALAIBRIDGE_API FAIBridgeArgs
{
public:
	FAIBridgeArgs();
	explicit FAIBridgeArgs(const TSharedPtr<FJsonObject>& InObject);

	const TSharedPtr<FJsonObject>& GetObject() const { return Object; }

	bool Has(const FString& Name) const;
	TSharedPtr<FJsonValue> GetValue(const FString& Name) const;

	FString GetString(const FString& Name, const FString& Default = FString()) const;
	bool TryGetString(const FString& Name, FString& Out) const;
	double GetNumber(const FString& Name, double Default = 0.0) const;
	bool TryGetNumber(const FString& Name, double& Out) const;
	int32 GetInt(const FString& Name, int32 Default = 0) const;
	bool GetBool(const FString& Name, bool bDefault = false) const;
	bool TryGetBool(const FString& Name, bool& bOut) const;

	/** Accepts an array of strings or a single string. */
	TArray<FString> GetStringArray(const FString& Name) const;
	TArray<TSharedPtr<FJsonValue>> GetArray(const FString& Name) const;

	/** Accepts a JSON object or a string containing one. */
	TSharedPtr<FJsonObject> GetJsonObject(const FString& Name) const;

	/** Accepts [x, y, z], {"x":..,"y":..,"z":..} or "X=.. Y=.. Z=..". */
	bool TryGetVector(const FString& Name, FVector& Out) const;
	/** Accepts [pitch, yaw, roll], {"pitch":..,"yaw":..,"roll":..} or "P=.. Y=.. R=..". */
	bool TryGetRotator(const FString& Name, FRotator& Out) const;

	static bool JsonToNumber(const TSharedPtr<FJsonValue>& Value, double& Out);
	static bool JsonToVector(const TSharedPtr<FJsonValue>& Value, FVector& Out);
	static bool JsonToRotator(const TSharedPtr<FJsonValue>& Value, FRotator& Out);

private:
	TSharedPtr<FJsonObject> Object;
};

/** Small builder for a tool's JSON Schema input ({"type":"object","properties":...}). */
class UNREALAIBRIDGE_API FAIBridgeSchema
{
public:
	FAIBridgeSchema();

	FAIBridgeSchema& Str(const FString& Name, const FString& Desc, bool bRequired = false);
	FAIBridgeSchema& Enum(const FString& Name, const TArray<FString>& Values, const FString& Desc, bool bRequired = false);
	FAIBridgeSchema& Num(const FString& Name, const FString& Desc, bool bRequired = false);
	FAIBridgeSchema& Int(const FString& Name, const FString& Desc, bool bRequired = false);
	FAIBridgeSchema& Bool(const FString& Name, const FString& Desc, bool bRequired = false);
	/** Free-form JSON object. */
	FAIBridgeSchema& Obj(const FString& Name, const FString& Desc, bool bRequired = false);
	FAIBridgeSchema& StrArray(const FString& Name, const FString& Desc, bool bRequired = false);
	FAIBridgeSchema& ObjArray(const FString& Name, const FString& Desc, bool bRequired = false);
	/** Array of 3 numbers. */
	FAIBridgeSchema& Vec3(const FString& Name, const FString& Desc, bool bRequired = false);
	/** Any JSON value. */
	FAIBridgeSchema& Any(const FString& Name, const FString& Desc, bool bRequired = false);

	TSharedPtr<FJsonObject> Build() const;

private:
	FAIBridgeSchema& Add(const FString& Name, const TSharedPtr<FJsonObject>& Property, bool bRequired);

	TSharedPtr<FJsonObject> Properties;
	TArray<FString> Required;
};

using FAIBridgeToolHandler = TFunction<FAIBridgeResult(const FAIBridgeArgs&)>;

/** One AI-callable tool. */
struct UNREALAIBRIDGE_API FAIBridgeTool
{
	FString Name;
	FString Description;
	TSharedPtr<FJsonObject> InputSchema;
	FAIBridgeToolHandler Handler;

	/** The tool only reads state. */
	bool bReadOnly = false;
	/** The tool can delete or overwrite data. */
	bool bDestructive = false;
	/** Wrap the call in an editor undo transaction (ignored for read-only tools). */
	bool bTransactional = true;

	FAIBridgeTool& ReadOnly() { bReadOnly = true; bTransactional = false; return *this; }
	FAIBridgeTool& Destructive() { bDestructive = true; return *this; }
	FAIBridgeTool& NoTransaction() { bTransactional = false; return *this; }
};

/** A named group of related tools. */
struct UNREALAIBRIDGE_API FAIBridgeToolset
{
	FString Name;
	FString Description;
	TArray<FAIBridgeTool> Tools;

	FAIBridgeToolset() = default;
	FAIBridgeToolset(const FString& InName, const FString& InDescription) : Name(InName), Description(InDescription) {}

	/** Adds a tool. The returned reference is only valid until the next AddTool call. */
	FAIBridgeTool& AddTool(const FString& InName, const FString& InDescription, const FAIBridgeSchema& Schema, FAIBridgeToolHandler InHandler);
};
