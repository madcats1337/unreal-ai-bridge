#include "Util/AIBridgeReflection.h"

#include "Components/ActorComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "JsonObjectConverter.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"
#include "Util/AIBridgeUtils.h"

namespace AIBridgeReflectionPrivate
{
	static bool LooksLikeJsonText(const FString& Text)
	{
		const FString Trimmed = Text.TrimStartAndEnd();
		return (Trimmed.StartsWith(TEXT("{")) && Trimmed.EndsWith(TEXT("}"))) || (Trimmed.StartsWith(TEXT("[")) && Trimmed.EndsWith(TEXT("]")));
	}

	/** Maps [a, b, c] onto a struct's fields, using conventional component order for math types. */
	static TSharedPtr<FJsonValue> ArrayToStructObject(const UScriptStruct* Struct, const TArray<TSharedPtr<FJsonValue>>& Items)
	{
		const FString Name = Struct ? Struct->GetName() : FString();
		TArray<FString> Fields;
		if (Name == TEXT("Vector") || Name == TEXT("Vector3f") || Name == TEXT("Vector3d") || Name == TEXT("IntVector"))
		{
			Fields = { TEXT("X"), TEXT("Y"), TEXT("Z") };
		}
		else if (Name == TEXT("Vector2D") || Name == TEXT("Vector2f") || Name == TEXT("IntPoint"))
		{
			Fields = { TEXT("X"), TEXT("Y") };
		}
		else if (Name == TEXT("Vector4") || Name == TEXT("Vector4f") || Name == TEXT("Vector4d") || Name == TEXT("Quat") || Name == TEXT("Quat4f"))
		{
			Fields = { TEXT("X"), TEXT("Y"), TEXT("Z"), TEXT("W") };
		}
		else if (Name == TEXT("Rotator") || Name == TEXT("Rotator3f") || Name == TEXT("Rotator3d"))
		{
			Fields = { TEXT("Pitch"), TEXT("Yaw"), TEXT("Roll") };
		}
		else if (Name == TEXT("LinearColor") || Name == TEXT("Color"))
		{
			Fields = { TEXT("R"), TEXT("G"), TEXT("B"), TEXT("A") };
		}
		else if (Struct)
		{
			for (TFieldIterator<FProperty> It(Struct); It; ++It)
			{
				Fields.Add(It->GetName());
			}
		}

		TSharedPtr<FJsonObject> Object = MakeShared<FJsonObject>();
		for (int32 Index = 0; Index < Items.Num() && Index < Fields.Num(); ++Index)
		{
			Object->SetField(Fields[Index], Items[Index]);
		}
		// Colors given as [r, g, b] get full alpha.
		if ((Name == TEXT("LinearColor") || Name == TEXT("Color")) && Items.Num() == 3)
		{
			Object->SetNumberField(TEXT("A"), Name == TEXT("Color") ? 255.0 : 1.0);
		}
		return MakeShared<FJsonValueObject>(Object);
	}

	static bool SetEnumFromString(const UEnum* Enum, const FString& InText, int64& OutValue, FString& OutError)
	{
		const FString Text = InText.TrimStartAndEnd();
		int64 Value = Enum->GetValueByNameString(Text);
		if (Value == INDEX_NONE)
		{
			// Accept the short name ("Movable") for "EComponentMobility::Movable", and display names.
			for (int32 Index = 0; Index < Enum->NumEnums(); ++Index)
			{
				const FString ShortName = Enum->GetNameStringByIndex(Index);
				const FString DisplayName = Enum->GetDisplayNameTextByIndex(Index).ToString();
				if (ShortName.Equals(Text, ESearchCase::IgnoreCase) || DisplayName.Equals(Text, ESearchCase::IgnoreCase))
				{
					Value = Enum->GetValueByIndex(Index);
					break;
				}
			}
		}
		if (Value == INDEX_NONE && Text.IsNumeric())
		{
			Value = FCString::Atoi64(*Text);
		}
		if (Value == INDEX_NONE)
		{
			TArray<FString> Names;
			for (int32 Index = 0; Index < Enum->NumEnums() - 1; ++Index)
			{
				Names.Add(Enum->GetNameStringByIndex(Index));
			}
			OutError = FString::Printf(TEXT("'%s' is not a value of %s. Valid values: %s"), *Text, *Enum->GetName(), *FString::Join(Names, TEXT(", ")));
			return false;
		}
		OutValue = Value;
		return true;
	}

	static const UEnum* GetPropertyEnum(const FProperty* Property)
	{
		if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
		{
			return EnumProperty->GetEnum();
		}
		if (const FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
		{
			return ByteProperty->Enum;
		}
		return nullptr;
	}

	static TSharedPtr<FJsonValue> FindArg(const TSharedPtr<FJsonObject>& Args, const FProperty* Param)
	{
		if (!Args.IsValid())
		{
			return nullptr;
		}
		const FString Name = Param->GetName();
		const FString Authored = Param->GetAuthoredName();
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Args->Values)
		{
			if (Pair.Key.Equals(Name, ESearchCase::IgnoreCase) || Pair.Key.Equals(Authored, ESearchCase::IgnoreCase))
			{
				return Pair.Value;
			}
		}
		// "bForce" given as "force"
		if (CastField<FBoolProperty>(Param) && Name.StartsWith(TEXT("b")))
		{
			const FString Short = Name.Mid(1);
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Args->Values)
			{
				if (Pair.Key.Equals(Short, ESearchCase::IgnoreCase))
				{
					return Pair.Value;
				}
			}
		}
		return nullptr;
	}
}

namespace AIBridgeReflection
{
	FProperty* FindPropertyByName(const UStruct* Struct, const FString& InName)
	{
		if (!Struct)
		{
			return nullptr;
		}
		const FString Name = InName.TrimStartAndEnd();
		if (Name.IsEmpty())
		{
			return nullptr;
		}
		if (FProperty* Exact = FindFProperty<FProperty>(Struct, FName(*Name)))
		{
			return Exact;
		}
		const FString Compact = Name.Replace(TEXT(" "), TEXT(""));
		for (TFieldIterator<FProperty> It(Struct); It; ++It)
		{
			FProperty* Property = *It;
			if (Property->GetName().Equals(Compact, ESearchCase::IgnoreCase))
			{
				return Property;
			}
			if (Property->GetAuthoredName().Replace(TEXT(" "), TEXT("")).Equals(Compact, ESearchCase::IgnoreCase))
			{
				return Property;
			}
			const FString DisplayName = Property->GetMetaData(TEXT("DisplayName"));
			if (!DisplayName.IsEmpty() && DisplayName.Replace(TEXT(" "), TEXT("")).Equals(Compact, ESearchCase::IgnoreCase))
			{
				return Property;
			}
			if (CastField<FBoolProperty>(Property) && Property->GetName().StartsWith(TEXT("b")) && Property->GetName().Mid(1).Equals(Compact, ESearchCase::IgnoreCase))
			{
				return Property;
			}
		}
		return nullptr;
	}

	bool ResolvePropertyPath(UObject* Root, const FString& Path, FPropertyTarget& Out, FString& OutError)
	{
		if (!Root)
		{
			OutError = TEXT("No object.");
			return false;
		}
		TArray<FString> Segments;
		Path.ParseIntoArray(Segments, TEXT("."), true);
		if (Segments.Num() == 0)
		{
			OutError = TEXT("Empty property path.");
			return false;
		}

		UObject* CurrentOwner = Root;
		const UStruct* CurrentStruct = Root->GetClass();
		void* Container = Root;
		FProperty* MemberProperty = nullptr;
		FProperty* Property = nullptr;
		void* ValuePtr = nullptr;

		for (int32 SegmentIndex = 0; SegmentIndex < Segments.Num(); ++SegmentIndex)
		{
			FString Segment = Segments[SegmentIndex].TrimStartAndEnd();
			int32 ElementIndex = INDEX_NONE;
			int32 Bracket = INDEX_NONE;
			if (Segment.FindChar(TEXT('['), Bracket) && Segment.EndsWith(TEXT("]")))
			{
				const FString IndexText = Segment.Mid(Bracket + 1, Segment.Len() - Bracket - 2);
				if (!IndexText.IsNumeric())
				{
					OutError = FString::Printf(TEXT("Bad index in '%s'."), *Segments[SegmentIndex]);
					return false;
				}
				ElementIndex = FCString::Atoi(*IndexText);
				Segment.LeftInline(Bracket);
			}

			FProperty* Found = FindPropertyByName(CurrentStruct, Segment);
			if (!Found)
			{
				// On an actor, a segment may name one of its components.
				AActor* Actor = Cast<AActor>(CurrentOwner);
				if (Actor && Container == static_cast<void*>(CurrentOwner))
				{
					if (UActorComponent* Component = AIBridge::FindComponent(Actor, Segment))
					{
						if (SegmentIndex == Segments.Num() - 1)
						{
							OutError = FString::Printf(TEXT("'%s' is a component. Name one of its properties, e.g. %s.RelativeLocation."), *Segment, *Segment);
							return false;
						}
						CurrentOwner = Component;
						CurrentStruct = Component->GetClass();
						Container = Component;
						MemberProperty = nullptr;
						continue;
					}
				}
				OutError = FString::Printf(TEXT("Property '%s' not found on %s. ObjectTools.get_properties with names_only=true lists them."), *Segment, CurrentStruct ? *CurrentStruct->GetName() : TEXT("object"));
				return false;
			}

			Property = Found;
			if (!MemberProperty)
			{
				MemberProperty = Property;
			}

			if (ElementIndex != INDEX_NONE && Property->ArrayDim > 1)
			{
				if (ElementIndex < 0 || ElementIndex >= Property->ArrayDim)
				{
					OutError = FString::Printf(TEXT("Index %d out of range for %s (size %d)."), ElementIndex, *Segment, Property->ArrayDim);
					return false;
				}
				ValuePtr = Property->ContainerPtrToValuePtr<void>(Container, ElementIndex);
			}
			else
			{
				ValuePtr = Property->ContainerPtrToValuePtr<void>(Container);
				if (ElementIndex != INDEX_NONE)
				{
					FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
					if (!ArrayProperty)
					{
						OutError = FString::Printf(TEXT("%s is not an array."), *Segment);
						return false;
					}
					FScriptArrayHelper Helper(ArrayProperty, ValuePtr);
					if (!Helper.IsValidIndex(ElementIndex))
					{
						OutError = FString::Printf(TEXT("Index %d out of range for %s (%d elements)."), ElementIndex, *Segment, Helper.Num());
						return false;
					}
					ValuePtr = Helper.GetRawPtr(ElementIndex);
					Property = ArrayProperty->Inner;
				}
			}

			if (SegmentIndex == Segments.Num() - 1)
			{
				break;
			}

			if (FStructProperty* StructProperty = CastField<FStructProperty>(Property))
			{
				CurrentStruct = StructProperty->Struct;
				Container = ValuePtr;
			}
			else if (FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
			{
				UObject* Object = ObjectProperty->GetObjectPropertyValue(ValuePtr);
				if (!Object)
				{
					OutError = FString::Printf(TEXT("%s is None."), *Segment);
					return false;
				}
				CurrentOwner = Object;
				CurrentStruct = Object->GetClass();
				Container = Object;
				MemberProperty = nullptr;
			}
			else
			{
				OutError = FString::Printf(TEXT("%s (%s) has no sub-properties."), *Segment, *DescribeType(Property));
				return false;
			}
		}

		Out.Property = Property;
		Out.ValuePtr = ValuePtr;
		Out.OwnerObject = CurrentOwner;
		Out.MemberProperty = MemberProperty ? MemberProperty : Property;
		return Property != nullptr && ValuePtr != nullptr;
	}

	TSharedPtr<FJsonValue> ValueToJson(FProperty* Property, const void* ValuePtr, int32 MaxChars)
	{
		if (!Property || !ValuePtr)
		{
			return MakeShared<FJsonValueNull>();
		}

		if (CastField<FSoftObjectProperty>(Property))
		{
			const FSoftObjectPtr* Soft = static_cast<const FSoftObjectPtr*>(ValuePtr);
			const FString Path = Soft->ToSoftObjectPath().ToString();
			return Path.IsEmpty() ? StaticCastSharedRef<FJsonValue>(MakeShared<FJsonValueNull>()) : StaticCastSharedRef<FJsonValue>(MakeShared<FJsonValueString>(Path));
		}
		if (FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			UObject* Object = ObjectProperty->GetObjectPropertyValue(ValuePtr);
			return Object ? StaticCastSharedRef<FJsonValue>(MakeShared<FJsonValueString>(Object->GetPathName())) : StaticCastSharedRef<FJsonValue>(MakeShared<FJsonValueNull>());
		}

		TSharedPtr<FJsonValue> Json = FJsonObjectConverter::UPropertyToJsonValue(Property, ValuePtr, 0, 0);
		if (!Json.IsValid())
		{
			FString Text;
			Property->ExportText_Direct(Text, ValuePtr, nullptr, nullptr, PPF_None);
			Json = MakeShared<FJsonValueString>(Text);
		}

		if (MaxChars > 0)
		{
			const FString Serialized = AIBridge::JsonToString(Json);
			if (Serialized.Len() > MaxChars)
			{
				return MakeShared<FJsonValueString>(FString::Printf(TEXT("<%d characters, too large to show. Read part of it with a path such as Name[0] or Name.Field.>"), Serialized.Len()));
			}
		}
		return Json;
	}

	bool JsonToValue(const TSharedPtr<FJsonValue>& InJson, FProperty* Property, void* ValuePtr, UObject* Owner, FString& OutError)
	{
		if (!Property || !ValuePtr)
		{
			OutError = TEXT("No property.");
			return false;
		}
		TSharedPtr<FJsonValue> Json = InJson.IsValid() ? InJson : StaticCastSharedRef<FJsonValue>(MakeShared<FJsonValueNull>());

		// Strings that hold JSON (common when a client double-encodes) get parsed first, except for string properties.
		const bool bIsStringLike = CastField<FStrProperty>(Property) || CastField<FNameProperty>(Property) || CastField<FTextProperty>(Property);
		if (!bIsStringLike && Json->Type == EJson::String && AIBridgeReflectionPrivate::LooksLikeJsonText(Json->AsString()))
		{
			if (TSharedPtr<FJsonValue> Parsed = AIBridge::ParseJsonValue(Json->AsString()))
			{
				Json = Parsed;
			}
		}

		// Object and class references: accept actor labels, asset paths and class names.
		if (FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			if (Json->Type == EJson::Null || (Json->Type == EJson::String && (Json->AsString().IsEmpty() || Json->AsString().Equals(TEXT("None"), ESearchCase::IgnoreCase))))
			{
				ObjectProperty->SetObjectPropertyValue(ValuePtr, nullptr);
				return true;
			}
			if (Json->Type == EJson::String)
			{
				const FString Ref = Json->AsString();
				FString ResolveError;
				UObject* Resolved = nullptr;
				if (FClassProperty* ClassProperty = CastField<FClassProperty>(Property))
				{
					Resolved = AIBridge::ResolveClass(Ref, ResolveError, ClassProperty->MetaClass);
				}
				else if (FSoftClassProperty* SoftClassProperty = CastField<FSoftClassProperty>(Property))
				{
					Resolved = AIBridge::ResolveClass(Ref, ResolveError, SoftClassProperty->MetaClass);
				}
				else
				{
					Resolved = AIBridge::ResolveObject(Ref, Owner ? Owner->GetWorld() : nullptr, ResolveError);
					if (Resolved && ObjectProperty->PropertyClass && !Resolved->IsA(ObjectProperty->PropertyClass))
					{
						OutError = FString::Printf(TEXT("'%s' is a %s, but this property needs a %s."), *Ref, *Resolved->GetClass()->GetName(), *ObjectProperty->PropertyClass->GetName());
						return false;
					}
				}
				if (!Resolved)
				{
					OutError = ResolveError;
					return false;
				}
				ObjectProperty->SetObjectPropertyValue(ValuePtr, Resolved);
				return true;
			}
		}

		// Structs given as [x, y, z] or as export text "(X=1,Y=2,Z=3)".
		if (FStructProperty* StructProperty = CastField<FStructProperty>(Property))
		{
			if (Json->Type == EJson::Array)
			{
				Json = AIBridgeReflectionPrivate::ArrayToStructObject(StructProperty->Struct, Json->AsArray());
			}
			else if (Json->Type == EJson::String)
			{
				const FString Text = Json->AsString();
				if (!StructProperty->ImportText_Direct(*Text, ValuePtr, Owner, PPF_None))
				{
					OutError = FString::Printf(TEXT("Could not parse '%s' as %s. Use a JSON object such as {\"X\":1,\"Y\":2,\"Z\":3} or an array."), *Text, *StructProperty->Struct->GetName());
					return false;
				}
				return true;
			}
		}

		// Enums by name.
		if (const UEnum* Enum = AIBridgeReflectionPrivate::GetPropertyEnum(Property))
		{
			if (Json->Type == EJson::String)
			{
				int64 EnumValue = 0;
				if (!AIBridgeReflectionPrivate::SetEnumFromString(Enum, Json->AsString(), EnumValue, OutError))
				{
					return false;
				}
				if (FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
				{
					EnumProperty->GetUnderlyingProperty()->SetIntPropertyValue(ValuePtr, EnumValue);
				}
				else if (FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
				{
					ByteProperty->SetIntPropertyValue(ValuePtr, static_cast<uint64>(EnumValue));
				}
				return true;
			}
		}

		if (FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
		{
			if (Json->Type == EJson::String)
			{
				BoolProperty->SetPropertyValue(ValuePtr, Json->AsString().TrimStartAndEnd().ToBool());
				return true;
			}
		}

		// Other non-string properties given as strings: use the engine's text import.
		if (Json->Type == EJson::String && !bIsStringLike)
		{
			const FString Text = Json->AsString();
			if (!Property->ImportText_Direct(*Text, ValuePtr, Owner, PPF_None))
			{
				OutError = FString::Printf(TEXT("Could not parse '%s' as %s."), *Text, *DescribeType(Property));
				return false;
			}
			return true;
		}

		if (!FJsonObjectConverter::JsonValueToUProperty(Json, Property, ValuePtr, 0, 0))
		{
			OutError = FString::Printf(TEXT("Could not convert %s to %s."), *AIBridge::JsonToString(Json).Left(200), *DescribeType(Property));
			return false;
		}
		return true;
	}

	bool SetPropertyByPath(UObject* Root, const FString& Path, const TSharedPtr<FJsonValue>& Json, FString& OutError, TSharedPtr<FJsonValue>* OutNewValue)
	{
		FPropertyTarget Target;
		if (!ResolvePropertyPath(Root, Path, Target, OutError))
		{
			return false;
		}
		if (Target.MemberProperty && Target.MemberProperty->HasAnyPropertyFlags(CPF_EditConst) && !Target.MemberProperty->HasAnyPropertyFlags(CPF_Edit))
		{
			// Allowed anyway: the AI has full control. The note helps explain unexpected results.
			UE_LOG(LogTemp, Verbose, TEXT("Setting read-only property %s"), *Path);
		}

		UObject* Owner = Target.OwnerObject;
		Owner->Modify();
		Owner->PreEditChange(Target.MemberProperty);
		const bool bOk = JsonToValue(Json, Target.Property, Target.ValuePtr, Owner, OutError);
		FPropertyChangedEvent ChangedEvent(Target.Property, EPropertyChangeType::ValueSet);
		ChangedEvent.MemberProperty = Target.MemberProperty;
		Owner->PostEditChangeProperty(ChangedEvent);
		Owner->MarkPackageDirty();

		if (bOk && OutNewValue)
		{
			// PostEditChange can rebuild things (e.g. construction scripts recreate components), so resolve again.
			FPropertyTarget After;
			FString Ignored;
			if (ResolvePropertyPath(Root, Path, After, Ignored))
			{
				*OutNewValue = ValueToJson(After.Property, After.ValuePtr);
			}
		}
		return bOk;
	}

	FString DescribeType(const FProperty* Property)
	{
		if (!Property)
		{
			return TEXT("unknown");
		}
		FString Extended;
		const FString Type = Property->GetCPPType(&Extended, 0);
		return Type + Extended;
	}

	TSharedPtr<FJsonObject> DescribeProperty(const FProperty* Property)
	{
		TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("name"), Property->GetName());
		Out->SetStringField(TEXT("type"), DescribeType(Property));
		const FString Authored = Property->GetAuthoredName();
		if (!Authored.Equals(Property->GetName()))
		{
			Out->SetStringField(TEXT("display_name"), Authored);
		}
		const FString Category = Property->GetMetaData(TEXT("Category"));
		if (!Category.IsEmpty())
		{
			Out->SetStringField(TEXT("category"), Category);
		}
		if (!Property->HasAnyPropertyFlags(CPF_Edit))
		{
			Out->SetBoolField(TEXT("editable"), false);
		}
		else if (Property->HasAnyPropertyFlags(CPF_EditConst))
		{
			Out->SetBoolField(TEXT("read_only"), true);
		}
		if (const UEnum* Enum = AIBridgeReflectionPrivate::GetPropertyEnum(Property))
		{
			TArray<FString> Names;
			for (int32 Index = 0; Index < Enum->NumEnums() - 1; ++Index)
			{
				if (!Enum->HasMetaData(TEXT("Hidden"), Index))
				{
					Names.Add(Enum->GetNameStringByIndex(Index));
				}
			}
			Out->SetField(TEXT("enum_values"), AIBridge::StringArrayToJson(Names));
		}
		const FString Tooltip = Property->GetToolTipText(true).ToString();
		if (!Tooltip.IsEmpty())
		{
			Out->SetStringField(TEXT("tooltip"), Tooltip.Left(200));
		}
		return Out;
	}

	TSharedPtr<FJsonObject> DescribeFunction(const UFunction* Function)
	{
		TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("name"), Function->GetName());
		const FString DisplayName = Function->GetMetaData(TEXT("DisplayName"));
		if (!DisplayName.IsEmpty())
		{
			Out->SetStringField(TEXT("display_name"), DisplayName);
		}
		if (const UClass* Owner = Function->GetOwnerClass())
		{
			Out->SetStringField(TEXT("owner"), Owner->GetName());
		}
		TArray<FString> Flags;
		if (Function->HasAnyFunctionFlags(FUNC_Static)) Flags.Add(TEXT("static"));
		if (Function->HasAnyFunctionFlags(FUNC_BlueprintPure)) Flags.Add(TEXT("pure"));
		if (Function->HasAnyFunctionFlags(FUNC_Const)) Flags.Add(TEXT("const"));
		if (Function->HasAnyFunctionFlags(FUNC_BlueprintCallable)) Flags.Add(TEXT("blueprint_callable"));
		if (Function->HasAnyFunctionFlags(FUNC_BlueprintEvent)) Flags.Add(TEXT("event"));
		if (Function->HasMetaData(TEXT("Latent"))) Flags.Add(TEXT("latent"));
		if (Flags.Num() > 0)
		{
			Out->SetField(TEXT("flags"), AIBridge::StringArrayToJson(Flags));
		}

		TArray<TSharedPtr<FJsonValue>> Params;
		for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			const FProperty* Param = *It;
			if (Param->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				Out->SetStringField(TEXT("returns"), DescribeType(Param));
				continue;
			}
			TSharedPtr<FJsonObject> ParamObj = MakeShared<FJsonObject>();
			ParamObj->SetStringField(TEXT("name"), Param->GetName());
			ParamObj->SetStringField(TEXT("type"), DescribeType(Param));
			if (Param->HasAnyPropertyFlags(CPF_OutParm) && !Param->HasAnyPropertyFlags(CPF_ReferenceParm))
			{
				ParamObj->SetBoolField(TEXT("output"), true);
			}
			const FString Default = Function->GetMetaData(*FString::Printf(TEXT("CPP_Default_%s"), *Param->GetName()));
			if (!Default.IsEmpty())
			{
				ParamObj->SetStringField(TEXT("default"), Default);
			}
			Params.Add(MakeShared<FJsonValueObject>(ParamObj));
		}
		Out->SetArrayField(TEXT("params"), Params);

		const FString Tooltip = Function->GetToolTipText(true).ToString();
		if (!Tooltip.IsEmpty())
		{
			Out->SetStringField(TEXT("tooltip"), Tooltip.Left(300));
		}
		return Out;
	}

	UFunction* FindFunction(const UClass* Class, const FString& InName)
	{
		if (!Class)
		{
			return nullptr;
		}
		const FString Name = InName.TrimStartAndEnd();
		if (UFunction* Exact = Class->FindFunctionByName(FName(*Name)))
		{
			return Exact;
		}
		if (UFunction* K2 = Class->FindFunctionByName(FName(*(TEXT("K2_") + Name))))
		{
			return K2;
		}
		const FString Compact = Name.Replace(TEXT(" "), TEXT(""));
		for (TFieldIterator<UFunction> It(Class, EFieldIteratorFlags::IncludeSuper); It; ++It)
		{
			UFunction* Function = *It;
			if (Function->GetName().Equals(Compact, ESearchCase::IgnoreCase))
			{
				return Function;
			}
			const FString DisplayName = Function->GetMetaData(TEXT("DisplayName"));
			if (!DisplayName.IsEmpty() && DisplayName.Replace(TEXT(" "), TEXT("")).Equals(Compact, ESearchCase::IgnoreCase))
			{
				return Function;
			}
		}
		return nullptr;
	}

	bool CallFunction(UObject* Target, UFunction* Function, const TSharedPtr<FJsonObject>& Args, TSharedPtr<FJsonObject>& OutResult, FString& OutError)
	{
		if (!Function)
		{
			OutError = TEXT("No function.");
			return false;
		}
		if (Function->HasAnyFunctionFlags(FUNC_Static))
		{
			Target = Function->GetOwnerClass()->GetDefaultObject();
		}
		if (!Target)
		{
			OutError = TEXT("No target object.");
			return false;
		}
		if (!Target->GetClass()->IsChildOf(Function->GetOwnerClass()))
		{
			OutError = FString::Printf(TEXT("%s is a %s, which has no function %s (it belongs to %s)."), *Target->GetName(), *Target->GetClass()->GetName(), *Function->GetName(), *Function->GetOwnerClass()->GetName());
			return false;
		}
		if (Function->HasMetaData(TEXT("Latent")))
		{
			OutError = FString::Printf(TEXT("%s is latent (it finishes over several frames) and cannot be called directly. Use Python or a Blueprint graph instead."), *Function->GetName());
			return false;
		}

		const FString WorldContextName = Function->GetMetaData(TEXT("WorldContext"));
		UWorld* ContextWorld = Target->GetWorld() ? Target->GetWorld() : AIBridge::GetEditorWorld();

		const int32 ParamsSize = FMath::Max<int32>(Function->ParmsSize, 1);
		uint8* Params = static_cast<uint8*>(FMemory::Malloc(ParamsSize, Function->GetMinAlignment()));
		FMemory::Memzero(Params, ParamsSize);
		for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			It->InitializeValue_InContainer(Params);
		}

		bool bOk = true;
		TArray<FString> Unused;
		if (Args.IsValid())
		{
			Args->Values.GetKeys(Unused);
		}

		for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			FProperty* Param = *It;
			if (Param->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				continue;
			}
			void* ValuePtr = Param->ContainerPtrToValuePtr<void>(Params);
			const TSharedPtr<FJsonValue> ArgValue = AIBridgeReflectionPrivate::FindArg(Args, Param);
			if (ArgValue.IsValid())
			{
				Unused.RemoveAll([Param](const FString& Key)
				{
					return Key.Equals(Param->GetName(), ESearchCase::IgnoreCase) || Key.Equals(Param->GetAuthoredName(), ESearchCase::IgnoreCase)
						|| (Param->GetName().StartsWith(TEXT("b")) && Key.Equals(Param->GetName().Mid(1), ESearchCase::IgnoreCase));
				});
				FString ParamError;
				if (!JsonToValue(ArgValue, Param, ValuePtr, Target, ParamError))
				{
					OutError = FString::Printf(TEXT("Parameter %s: %s"), *Param->GetName(), *ParamError);
					bOk = false;
					break;
				}
				continue;
			}

			FObjectPropertyBase* ObjectParam = CastField<FObjectPropertyBase>(Param);
			if (ObjectParam && (Param->GetName() == WorldContextName || Param->GetName() == TEXT("WorldContextObject")))
			{
				ObjectParam->SetObjectPropertyValue(ValuePtr, ContextWorld);
				continue;
			}

			const bool bIsOutput = Param->HasAnyPropertyFlags(CPF_OutParm) && !Param->HasAnyPropertyFlags(CPF_ReferenceParm);
			if (!bIsOutput)
			{
				const FString Default = Function->GetMetaData(*FString::Printf(TEXT("CPP_Default_%s"), *Param->GetName()));
				if (!Default.IsEmpty())
				{
					Param->ImportText_Direct(*Default, ValuePtr, nullptr, PPF_None);
				}
			}
		}

		if (bOk && Unused.Num() > 0)
		{
			TArray<FString> ParamNames;
			for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
			{
				if (!It->HasAnyPropertyFlags(CPF_ReturnParm))
				{
					ParamNames.Add(It->GetName());
				}
			}
			OutError = FString::Printf(TEXT("Unknown argument(s) %s for %s. Its parameters are: %s"), *FString::Join(Unused, TEXT(", ")), *Function->GetName(), *FString::Join(ParamNames, TEXT(", ")));
			bOk = false;
		}

		if (bOk)
		{
			Target->ProcessEvent(Function, Params);

			OutResult = MakeShared<FJsonObject>();
			for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
			{
				FProperty* Param = *It;
				void* ValuePtr = Param->ContainerPtrToValuePtr<void>(Params);
				if (Param->HasAnyPropertyFlags(CPF_ReturnParm))
				{
					OutResult->SetField(TEXT("return_value"), ValueToJson(Param, ValuePtr, 20000));
				}
				else if (Param->HasAnyPropertyFlags(CPF_OutParm))
				{
					OutResult->SetField(Param->GetName(), ValueToJson(Param, ValuePtr, 20000));
				}
			}
		}

		for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			It->DestroyValue_InContainer(Params);
		}
		FMemory::Free(Params);
		return bOk;
	}
}
