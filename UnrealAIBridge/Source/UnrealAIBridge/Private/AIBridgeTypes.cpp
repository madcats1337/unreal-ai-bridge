#include "AIBridgeTypes.h"

#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

DEFINE_LOG_CATEGORY(LogAIBridge);

namespace AIBridgeTypesPrivate
{
	static FString SerializeJsonValue(const TSharedPtr<FJsonValue>& Value)
	{
		if (!Value.IsValid())
		{
			return TEXT("null");
		}
		FString Out;
		TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
		if (Value->Type == EJson::Object && Value->AsObject().IsValid())
		{
			FJsonSerializer::Serialize(Value->AsObject().ToSharedRef(), Writer);
		}
		else if (Value->Type == EJson::Array)
		{
			FJsonSerializer::Serialize(Value->AsArray(), Writer);
		}
		else
		{
			FJsonSerializer::Serialize(Value, FString(), Writer);
		}
		return Out;
	}

	static TSharedPtr<FJsonValue> ParseJsonText(const FString& Text)
	{
		TSharedPtr<FJsonValue> Value;
		TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Text);
		if (FJsonSerializer::Deserialize(Reader, Value) && Value.IsValid())
		{
			return Value;
		}
		return nullptr;
	}

	static bool LooksLikeJson(const FString& Text)
	{
		const FString Trimmed = Text.TrimStartAndEnd();
		return (Trimmed.StartsWith(TEXT("{")) && Trimmed.EndsWith(TEXT("}"))) || (Trimmed.StartsWith(TEXT("[")) && Trimmed.EndsWith(TEXT("]")));
	}

	static TSharedPtr<FJsonValue> FindFieldInsensitive(const TSharedPtr<FJsonObject>& Object, const FString& Name)
	{
		if (!Object.IsValid())
		{
			return nullptr;
		}
		// FJsonObject keys hash case-insensitively, but be explicit so behavior is stable across engine versions.
		if (const TSharedPtr<FJsonValue>* Found = Object->Values.Find(Name))
		{
			return *Found;
		}
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Object->Values)
		{
			if (Pair.Key.Equals(Name, ESearchCase::IgnoreCase))
			{
				return Pair.Value;
			}
		}
		return nullptr;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// FAIBridgeResult

FAIBridgeResult FAIBridgeResult::Success(const TSharedPtr<FJsonObject>& Object)
{
	return Success(Object.IsValid() ? StaticCastSharedRef<FJsonValue>(MakeShared<FJsonValueObject>(Object)) : TSharedPtr<FJsonValue>(MakeShared<FJsonValueNull>()));
}

FAIBridgeResult FAIBridgeResult::Success(const TSharedPtr<FJsonValue>& Value)
{
	FAIBridgeResult Result;
	Result.Data = Value;
	Result.Text = AIBridgeTypesPrivate::SerializeJsonValue(Value);
	return Result;
}

FAIBridgeResult FAIBridgeResult::Message(const FString& InText)
{
	FAIBridgeResult Result;
	Result.Text = InText;
	return Result;
}

FAIBridgeResult FAIBridgeResult::Error(const FString& InMessage)
{
	FAIBridgeResult Result;
	Result.bIsError = true;
	Result.Text = InMessage;
	return Result;
}

FAIBridgeResult& FAIBridgeResult::AddImage(const FString& Base64, const FString& Mime)
{
	FAIBridgeImage& Image = Images.AddDefaulted_GetRef();
	Image.Base64Data = Base64;
	Image.MimeType = Mime;
	return *this;
}

// ---------------------------------------------------------------------------------------------------------------------
// FAIBridgeArgs

FAIBridgeArgs::FAIBridgeArgs()
	: Object(MakeShared<FJsonObject>())
{
}

FAIBridgeArgs::FAIBridgeArgs(const TSharedPtr<FJsonObject>& InObject)
	: Object(InObject.IsValid() ? InObject : MakeShared<FJsonObject>())
{
}

bool FAIBridgeArgs::Has(const FString& Name) const
{
	const TSharedPtr<FJsonValue> Value = GetValue(Name);
	return Value.IsValid() && Value->Type != EJson::Null && Value->Type != EJson::None;
}

TSharedPtr<FJsonValue> FAIBridgeArgs::GetValue(const FString& Name) const
{
	return AIBridgeTypesPrivate::FindFieldInsensitive(Object, Name);
}

bool FAIBridgeArgs::TryGetString(const FString& Name, FString& Out) const
{
	const TSharedPtr<FJsonValue> Value = GetValue(Name);
	if (!Value.IsValid())
	{
		return false;
	}
	switch (Value->Type)
	{
	case EJson::String:
		Out = Value->AsString();
		return true;
	case EJson::Number:
	{
		const double Number = Value->AsNumber();
		Out = (FMath::Frac(Number) == 0.0 && FMath::Abs(Number) < 1e15) ? FString::Printf(TEXT("%lld"), static_cast<long long>(Number)) : FString::SanitizeFloat(Number);
		return true;
	}
	case EJson::Boolean:
		Out = Value->AsBool() ? TEXT("true") : TEXT("false");
		return true;
	case EJson::Object:
	case EJson::Array:
		Out = AIBridgeTypesPrivate::SerializeJsonValue(Value);
		return true;
	default:
		return false;
	}
}

FString FAIBridgeArgs::GetString(const FString& Name, const FString& Default) const
{
	FString Out;
	return TryGetString(Name, Out) ? Out : Default;
}

bool FAIBridgeArgs::JsonToNumber(const TSharedPtr<FJsonValue>& Value, double& Out)
{
	if (!Value.IsValid())
	{
		return false;
	}
	if (Value->Type == EJson::Number)
	{
		Out = Value->AsNumber();
		return true;
	}
	if (Value->Type == EJson::Boolean)
	{
		Out = Value->AsBool() ? 1.0 : 0.0;
		return true;
	}
	if (Value->Type == EJson::String)
	{
		const FString Text = Value->AsString().TrimStartAndEnd();
		if (Text.IsNumeric())
		{
			Out = FCString::Atod(*Text);
			return true;
		}
	}
	return false;
}

bool FAIBridgeArgs::TryGetNumber(const FString& Name, double& Out) const
{
	return JsonToNumber(GetValue(Name), Out);
}

double FAIBridgeArgs::GetNumber(const FString& Name, double Default) const
{
	double Out = 0.0;
	return TryGetNumber(Name, Out) ? Out : Default;
}

int32 FAIBridgeArgs::GetInt(const FString& Name, int32 Default) const
{
	double Out = 0.0;
	return TryGetNumber(Name, Out) ? static_cast<int32>(FMath::RoundToInt(Out)) : Default;
}

bool FAIBridgeArgs::TryGetBool(const FString& Name, bool& bOut) const
{
	const TSharedPtr<FJsonValue> Value = GetValue(Name);
	if (!Value.IsValid())
	{
		return false;
	}
	if (Value->Type == EJson::Boolean)
	{
		bOut = Value->AsBool();
		return true;
	}
	if (Value->Type == EJson::Number)
	{
		bOut = Value->AsNumber() != 0.0;
		return true;
	}
	if (Value->Type == EJson::String)
	{
		const FString Text = Value->AsString().TrimStartAndEnd();
		if (Text.Equals(TEXT("true"), ESearchCase::IgnoreCase) || Text == TEXT("1") || Text.Equals(TEXT("yes"), ESearchCase::IgnoreCase))
		{
			bOut = true;
			return true;
		}
		if (Text.Equals(TEXT("false"), ESearchCase::IgnoreCase) || Text == TEXT("0") || Text.Equals(TEXT("no"), ESearchCase::IgnoreCase))
		{
			bOut = false;
			return true;
		}
	}
	return false;
}

bool FAIBridgeArgs::GetBool(const FString& Name, bool bDefault) const
{
	bool bOut = false;
	return TryGetBool(Name, bOut) ? bOut : bDefault;
}

TArray<TSharedPtr<FJsonValue>> FAIBridgeArgs::GetArray(const FString& Name) const
{
	const TSharedPtr<FJsonValue> Value = GetValue(Name);
	if (!Value.IsValid())
	{
		return {};
	}
	if (Value->Type == EJson::Array)
	{
		return Value->AsArray();
	}
	if (Value->Type == EJson::String && AIBridgeTypesPrivate::LooksLikeJson(Value->AsString()))
	{
		const TSharedPtr<FJsonValue> Parsed = AIBridgeTypesPrivate::ParseJsonText(Value->AsString());
		if (Parsed.IsValid() && Parsed->Type == EJson::Array)
		{
			return Parsed->AsArray();
		}
	}
	if (Value->Type != EJson::Null && Value->Type != EJson::None)
	{
		return { Value };
	}
	return {};
}

TArray<FString> FAIBridgeArgs::GetStringArray(const FString& Name) const
{
	TArray<FString> Out;
	for (const TSharedPtr<FJsonValue>& Item : GetArray(Name))
	{
		if (!Item.IsValid())
		{
			continue;
		}
		if (Item->Type == EJson::String)
		{
			Out.Add(Item->AsString());
		}
		else if (Item->Type == EJson::Number)
		{
			Out.Add(FString::SanitizeFloat(Item->AsNumber()));
		}
		else if (Item->Type == EJson::Boolean)
		{
			Out.Add(Item->AsBool() ? TEXT("true") : TEXT("false"));
		}
		else
		{
			Out.Add(AIBridgeTypesPrivate::SerializeJsonValue(Item));
		}
	}
	return Out;
}

TSharedPtr<FJsonObject> FAIBridgeArgs::GetJsonObject(const FString& Name) const
{
	const TSharedPtr<FJsonValue> Value = GetValue(Name);
	if (!Value.IsValid())
	{
		return nullptr;
	}
	if (Value->Type == EJson::Object)
	{
		return Value->AsObject();
	}
	if (Value->Type == EJson::String && AIBridgeTypesPrivate::LooksLikeJson(Value->AsString()))
	{
		const TSharedPtr<FJsonValue> Parsed = AIBridgeTypesPrivate::ParseJsonText(Value->AsString());
		if (Parsed.IsValid() && Parsed->Type == EJson::Object)
		{
			return Parsed->AsObject();
		}
	}
	return nullptr;
}

bool FAIBridgeArgs::JsonToVector(const TSharedPtr<FJsonValue>& Value, FVector& Out)
{
	if (!Value.IsValid())
	{
		return false;
	}
	if (Value->Type == EJson::Array)
	{
		const TArray<TSharedPtr<FJsonValue>>& Items = Value->AsArray();
		if (Items.Num() < 3)
		{
			return false;
		}
		double X = 0.0, Y = 0.0, Z = 0.0;
		if (JsonToNumber(Items[0], X) && JsonToNumber(Items[1], Y) && JsonToNumber(Items[2], Z))
		{
			Out = FVector(X, Y, Z);
			return true;
		}
		return false;
	}
	if (Value->Type == EJson::Object)
	{
		const TSharedPtr<FJsonObject> Obj = Value->AsObject();
		double X = 0.0, Y = 0.0, Z = 0.0;
		if (JsonToNumber(AIBridgeTypesPrivate::FindFieldInsensitive(Obj, TEXT("x")), X)
			&& JsonToNumber(AIBridgeTypesPrivate::FindFieldInsensitive(Obj, TEXT("y")), Y)
			&& JsonToNumber(AIBridgeTypesPrivate::FindFieldInsensitive(Obj, TEXT("z")), Z))
		{
			Out = FVector(X, Y, Z);
			return true;
		}
		return false;
	}
	if (Value->Type == EJson::String)
	{
		const FString Text = Value->AsString().TrimStartAndEnd();
		if (AIBridgeTypesPrivate::LooksLikeJson(Text))
		{
			return JsonToVector(AIBridgeTypesPrivate::ParseJsonText(Text), Out);
		}
		if (Out.InitFromString(Text))
		{
			return true;
		}
		TArray<FString> Parts;
		Text.Replace(TEXT("("), TEXT("")).Replace(TEXT(")"), TEXT("")).ParseIntoArray(Parts, TEXT(","));
		if (Parts.Num() == 3 && Parts[0].TrimStartAndEnd().IsNumeric() && Parts[1].TrimStartAndEnd().IsNumeric() && Parts[2].TrimStartAndEnd().IsNumeric())
		{
			Out = FVector(FCString::Atod(*Parts[0]), FCString::Atod(*Parts[1]), FCString::Atod(*Parts[2]));
			return true;
		}
	}
	return false;
}

bool FAIBridgeArgs::JsonToRotator(const TSharedPtr<FJsonValue>& Value, FRotator& Out)
{
	if (!Value.IsValid())
	{
		return false;
	}
	if (Value->Type == EJson::Array)
	{
		const TArray<TSharedPtr<FJsonValue>>& Items = Value->AsArray();
		if (Items.Num() < 3)
		{
			return false;
		}
		double P = 0.0, Y = 0.0, R = 0.0;
		if (JsonToNumber(Items[0], P) && JsonToNumber(Items[1], Y) && JsonToNumber(Items[2], R))
		{
			Out = FRotator(P, Y, R);
			return true;
		}
		return false;
	}
	if (Value->Type == EJson::Object)
	{
		const TSharedPtr<FJsonObject> Obj = Value->AsObject();
		double P = 0.0, Y = 0.0, R = 0.0;
		const bool bP = JsonToNumber(AIBridgeTypesPrivate::FindFieldInsensitive(Obj, TEXT("pitch")), P);
		const bool bY = JsonToNumber(AIBridgeTypesPrivate::FindFieldInsensitive(Obj, TEXT("yaw")), Y);
		const bool bR = JsonToNumber(AIBridgeTypesPrivate::FindFieldInsensitive(Obj, TEXT("roll")), R);
		if (bP || bY || bR)
		{
			Out = FRotator(P, Y, R);
			return true;
		}
		return false;
	}
	if (Value->Type == EJson::String)
	{
		const FString Text = Value->AsString().TrimStartAndEnd();
		if (AIBridgeTypesPrivate::LooksLikeJson(Text))
		{
			return JsonToRotator(AIBridgeTypesPrivate::ParseJsonText(Text), Out);
		}
		if (Out.InitFromString(Text))
		{
			return true;
		}
		TArray<FString> Parts;
		Text.Replace(TEXT("("), TEXT("")).Replace(TEXT(")"), TEXT("")).ParseIntoArray(Parts, TEXT(","));
		if (Parts.Num() == 3 && Parts[0].TrimStartAndEnd().IsNumeric() && Parts[1].TrimStartAndEnd().IsNumeric() && Parts[2].TrimStartAndEnd().IsNumeric())
		{
			Out = FRotator(FCString::Atod(*Parts[0]), FCString::Atod(*Parts[1]), FCString::Atod(*Parts[2]));
			return true;
		}
	}
	return false;
}

bool FAIBridgeArgs::TryGetVector(const FString& Name, FVector& Out) const
{
	return JsonToVector(GetValue(Name), Out);
}

bool FAIBridgeArgs::TryGetRotator(const FString& Name, FRotator& Out) const
{
	return JsonToRotator(GetValue(Name), Out);
}

// ---------------------------------------------------------------------------------------------------------------------
// FAIBridgeSchema

namespace AIBridgeTypesPrivate
{
	static TSharedPtr<FJsonObject> MakeTyped(const FString& Type, const FString& Desc)
	{
		TSharedPtr<FJsonObject> Prop = MakeShared<FJsonObject>();
		if (!Type.IsEmpty())
		{
			Prop->SetStringField(TEXT("type"), Type);
		}
		if (!Desc.IsEmpty())
		{
			Prop->SetStringField(TEXT("description"), Desc);
		}
		return Prop;
	}
}

FAIBridgeSchema::FAIBridgeSchema()
	: Properties(MakeShared<FJsonObject>())
{
}

FAIBridgeSchema& FAIBridgeSchema::Add(const FString& Name, const TSharedPtr<FJsonObject>& Property, bool bRequired)
{
	Properties->SetObjectField(Name, Property);
	if (bRequired)
	{
		Required.AddUnique(Name);
	}
	return *this;
}

FAIBridgeSchema& FAIBridgeSchema::Str(const FString& Name, const FString& Desc, bool bRequired)
{
	return Add(Name, AIBridgeTypesPrivate::MakeTyped(TEXT("string"), Desc), bRequired);
}

FAIBridgeSchema& FAIBridgeSchema::Enum(const FString& Name, const TArray<FString>& Values, const FString& Desc, bool bRequired)
{
	TSharedPtr<FJsonObject> Prop = AIBridgeTypesPrivate::MakeTyped(TEXT("string"), Desc);
	TArray<TSharedPtr<FJsonValue>> EnumValues;
	for (const FString& Value : Values)
	{
		EnumValues.Add(MakeShared<FJsonValueString>(Value));
	}
	Prop->SetArrayField(TEXT("enum"), EnumValues);
	return Add(Name, Prop, bRequired);
}

FAIBridgeSchema& FAIBridgeSchema::Num(const FString& Name, const FString& Desc, bool bRequired)
{
	return Add(Name, AIBridgeTypesPrivate::MakeTyped(TEXT("number"), Desc), bRequired);
}

FAIBridgeSchema& FAIBridgeSchema::Int(const FString& Name, const FString& Desc, bool bRequired)
{
	return Add(Name, AIBridgeTypesPrivate::MakeTyped(TEXT("integer"), Desc), bRequired);
}

FAIBridgeSchema& FAIBridgeSchema::Bool(const FString& Name, const FString& Desc, bool bRequired)
{
	return Add(Name, AIBridgeTypesPrivate::MakeTyped(TEXT("boolean"), Desc), bRequired);
}

FAIBridgeSchema& FAIBridgeSchema::Obj(const FString& Name, const FString& Desc, bool bRequired)
{
	TSharedPtr<FJsonObject> Prop = AIBridgeTypesPrivate::MakeTyped(TEXT("object"), Desc);
	Prop->SetBoolField(TEXT("additionalProperties"), true);
	return Add(Name, Prop, bRequired);
}

FAIBridgeSchema& FAIBridgeSchema::StrArray(const FString& Name, const FString& Desc, bool bRequired)
{
	TSharedPtr<FJsonObject> Prop = AIBridgeTypesPrivate::MakeTyped(TEXT("array"), Desc);
	Prop->SetObjectField(TEXT("items"), AIBridgeTypesPrivate::MakeTyped(TEXT("string"), FString()));
	return Add(Name, Prop, bRequired);
}

FAIBridgeSchema& FAIBridgeSchema::ObjArray(const FString& Name, const FString& Desc, bool bRequired)
{
	TSharedPtr<FJsonObject> Prop = AIBridgeTypesPrivate::MakeTyped(TEXT("array"), Desc);
	TSharedPtr<FJsonObject> Items = AIBridgeTypesPrivate::MakeTyped(TEXT("object"), FString());
	Items->SetBoolField(TEXT("additionalProperties"), true);
	Prop->SetObjectField(TEXT("items"), Items);
	return Add(Name, Prop, bRequired);
}

FAIBridgeSchema& FAIBridgeSchema::Vec3(const FString& Name, const FString& Desc, bool bRequired)
{
	TSharedPtr<FJsonObject> Prop = AIBridgeTypesPrivate::MakeTyped(TEXT("array"), Desc);
	Prop->SetObjectField(TEXT("items"), AIBridgeTypesPrivate::MakeTyped(TEXT("number"), FString()));
	Prop->SetNumberField(TEXT("minItems"), 3);
	Prop->SetNumberField(TEXT("maxItems"), 3);
	return Add(Name, Prop, bRequired);
}

FAIBridgeSchema& FAIBridgeSchema::Any(const FString& Name, const FString& Desc, bool bRequired)
{
	return Add(Name, AIBridgeTypesPrivate::MakeTyped(FString(), Desc), bRequired);
}

TSharedPtr<FJsonObject> FAIBridgeSchema::Build() const
{
	TSharedPtr<FJsonObject> Schema = MakeShared<FJsonObject>();
	Schema->SetStringField(TEXT("type"), TEXT("object"));
	// Copy so the builder can be reused.
	TSharedPtr<FJsonObject> PropsCopy = MakeShared<FJsonObject>();
	PropsCopy->Values = Properties->Values;
	Schema->SetObjectField(TEXT("properties"), PropsCopy);
	if (Required.Num() > 0)
	{
		TArray<TSharedPtr<FJsonValue>> RequiredValues;
		for (const FString& Name : Required)
		{
			RequiredValues.Add(MakeShared<FJsonValueString>(Name));
		}
		Schema->SetArrayField(TEXT("required"), RequiredValues);
	}
	return Schema;
}

// ---------------------------------------------------------------------------------------------------------------------
// FAIBridgeToolset

FAIBridgeTool& FAIBridgeToolset::AddTool(const FString& InName, const FString& InDescription, const FAIBridgeSchema& Schema, FAIBridgeToolHandler InHandler)
{
	FAIBridgeTool& Tool = Tools.AddDefaulted_GetRef();
	Tool.Name = InName;
	Tool.Description = InDescription;
	Tool.InputSchema = Schema.Build();
	Tool.Handler = MoveTemp(InHandler);
	return Tool;
}
