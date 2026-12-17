#include "Tools/AIBridgeToolsets.h"

#include "AIBridgeToolRegistry.h"
#include "Components/ActorComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "UObject/Class.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "Util/AIBridgeReflection.h"
#include "Util/AIBridgeUtils.h"

namespace AIBridgeObjectToolsPrivate
{
	/** Resolves "object" (+ optional "component" and "world") arguments to a UObject. */
	static UObject* ResolveTarget(const FAIBridgeArgs& Args, FString& OutError)
	{
		FString WorldError;
		UWorld* World = AIBridge::GetWorld(Args.GetString(TEXT("world")), WorldError);
		if (!World && Args.Has(TEXT("world")))
		{
			OutError = WorldError;
			return nullptr;
		}
		const FString Ref = Args.GetString(TEXT("object"));
		if (Ref.IsEmpty())
		{
			OutError = TEXT("object is required.");
			return nullptr;
		}
		UObject* Object = AIBridge::ResolveObject(Ref, World, OutError);
		if (!Object)
		{
			return nullptr;
		}
		const FString ComponentName = Args.GetString(TEXT("component"));
		if (!ComponentName.IsEmpty())
		{
			AActor* Actor = Cast<AActor>(Object);
			if (!Actor)
			{
				OutError = FString::Printf(TEXT("%s is not an actor, so it has no component %s."), *Object->GetName(), *ComponentName);
				return nullptr;
			}
			UActorComponent* Component = AIBridge::FindComponent(Actor, ComponentName);
			if (!Component)
			{
				OutError = FString::Printf(TEXT("Actor %s has no component %s. ActorTools.get_actor lists its components."), *AIBridge::GetActorLabelOrName(Actor), *ComponentName);
				return nullptr;
			}
			return Component;
		}
		return Object;
	}

	static bool ShouldListProperty(const FProperty* Property, bool bIncludeAll)
	{
		if (Property->HasAnyPropertyFlags(CPF_Deprecated | CPF_Transient) && !bIncludeAll)
		{
			return false;
		}
		return bIncludeAll || Property->HasAnyPropertyFlags(CPF_Edit | CPF_BlueprintVisible);
	}

	static FAIBridgeToolset MakeObjectToolset()
	{
		FAIBridgeToolset Set(TEXT("ObjectTools"),
			TEXT("Reflection access to anything in the engine: read and write any property and call any function on actors, components, assets, class defaults, project settings objects and editor/engine/world subsystems; find objects and classes. Use this when no dedicated tool exists."));

		const FString ObjectDesc = TEXT("Actor label, asset path (/Game/...), full object path, \"Actor.Component\", \"WorldSettings\", a subsystem class (e.g. EditorActorSubsystem), or a class name for its default object.");

		Set.AddTool(TEXT("get_properties"),
			TEXT("Reads properties of an object. Without names, returns every editable property with its value (or just names and types with names_only)."),
			FAIBridgeSchema()
				.Str(TEXT("object"), ObjectDesc, true)
				.Str(TEXT("component"), TEXT("Component of the actor to read instead, e.g. StaticMeshComponent0."))
				.StrArray(TEXT("properties"), TEXT("Property names or paths (e.g. RelativeLocation, Settings.Bloom.Intensity, Tags[0]). Omit for all."))
				.Bool(TEXT("names_only"), TEXT("Return names, types and enum values without values."))
				.Bool(TEXT("include_all"), TEXT("Include properties that are not editable in the Details panel."))
				.Enum(TEXT("world"), { TEXT("editor"), TEXT("pie") }, TEXT("World to look for actors in. Default editor.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UObject* Object = ResolveTarget(Args, Error);
				if (!Object)
				{
					return FAIBridgeResult::Error(Error);
				}

				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("object"), Object->GetPathName());
				Out->SetStringField(TEXT("class"), Object->GetClass()->GetName());

				const TArray<FString> Names = Args.GetStringArray(TEXT("properties"));
				const bool bNamesOnly = Args.GetBool(TEXT("names_only"));
				if (Names.Num() > 0)
				{
					TSharedPtr<FJsonObject> Values = MakeShared<FJsonObject>();
					TArray<FString> Errors;
					for (const FString& Path : Names)
					{
						AIBridgeReflection::FPropertyTarget Target;
						FString PathError;
						if (!AIBridgeReflection::ResolvePropertyPath(Object, Path, Target, PathError))
						{
							Errors.Add(PathError);
							continue;
						}
						Values->SetField(Path, AIBridgeReflection::ValueToJson(Target.Property, Target.ValuePtr, 20000));
					}
					Out->SetObjectField(TEXT("values"), Values);
					if (Errors.Num() > 0)
					{
						Out->SetField(TEXT("errors"), AIBridge::StringArrayToJson(Errors));
					}
					return FAIBridgeResult::Success(Out);
				}

				const bool bIncludeAll = Args.GetBool(TEXT("include_all"));
				if (bNamesOnly)
				{
					TArray<TSharedPtr<FJsonValue>> Props;
					for (TFieldIterator<FProperty> It(Object->GetClass()); It; ++It)
					{
						if (ShouldListProperty(*It, bIncludeAll))
						{
							Props.Add(MakeShared<FJsonValueObject>(AIBridgeReflection::DescribeProperty(*It)));
						}
					}
					Out->SetArrayField(TEXT("properties"), Props);
					return FAIBridgeResult::Success(Out);
				}

				TSharedPtr<FJsonObject> Values = MakeShared<FJsonObject>();
				for (TFieldIterator<FProperty> It(Object->GetClass()); It; ++It)
				{
					FProperty* Property = *It;
					if (ShouldListProperty(Property, bIncludeAll))
					{
						Values->SetField(Property->GetName(), AIBridgeReflection::ValueToJson(Property, Property->ContainerPtrToValuePtr<void>(Object), 1500));
					}
				}
				Out->SetObjectField(TEXT("values"), Values);
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("set_properties"),
			TEXT("Sets properties on an object the way the Details panel does (undoable, triggers construction scripts and change notifications). Values: numbers, strings, booleans, enum names, [x,y,z] for vectors and rotators, {\"R\":..,\"G\":..,\"B\":..,\"A\":..} or [r,g,b,a] for colors, asset paths or actor labels for object references, JSON objects for structs."),
			FAIBridgeSchema()
				.Str(TEXT("object"), ObjectDesc, true)
				.Str(TEXT("component"), TEXT("Component of the actor to modify instead."))
				.Obj(TEXT("values"), TEXT("Map of property name or path to new value, e.g. {\"Intensity\": 5000, \"LightColor\": [255, 200, 150]}."), true)
				.Bool(TEXT("save_config"), TEXT("For project/editor settings objects (class defaults of config classes): also write the values to the config file."))
				.Enum(TEXT("world"), { TEXT("editor"), TEXT("pie") }, TEXT("World to look for actors in. Default editor.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UObject* Object = ResolveTarget(Args, Error);
				if (!Object)
				{
					return FAIBridgeResult::Error(Error);
				}
				const TSharedPtr<FJsonObject> Values = Args.GetJsonObject(TEXT("values"));
				if (!Values.IsValid() || Values->Values.Num() == 0)
				{
					return FAIBridgeResult::Error(TEXT("values must be a non-empty object of property name to value."));
				}

				TSharedPtr<FJsonObject> Applied = MakeShared<FJsonObject>();
				TArray<FString> Errors;
				for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Values->Values)
				{
					FString SetError;
					TSharedPtr<FJsonValue> NewValue;
					if (AIBridgeReflection::SetPropertyByPath(Object, Pair.Key, Pair.Value, SetError, &NewValue))
					{
						Applied->SetField(Pair.Key, NewValue.IsValid() ? NewValue : Pair.Value);
					}
					else
					{
						Errors.Add(FString::Printf(TEXT("%s: %s"), *Pair.Key, *SetError));
					}
				}

				if (Args.GetBool(TEXT("save_config")) && Object->HasAnyFlags(RF_ClassDefaultObject) && Object->GetClass()->HasAnyClassFlags(CLASS_Config))
				{
					if (Object->GetClass()->HasAnyClassFlags(CLASS_DefaultConfig))
					{
						Object->TryUpdateDefaultConfigFile();
					}
					else
					{
						Object->SaveConfig();
					}
				}

				AIBridge::RedrawViewports();

				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("object"), Object->GetPathName());
				Out->SetObjectField(TEXT("applied"), Applied);
				if (Errors.Num() > 0)
				{
					Out->SetField(TEXT("errors"), AIBridge::StringArrayToJson(Errors));
				}
				FAIBridgeResult Result = FAIBridgeResult::Success(Out);
				Result.bIsError = Applied->Values.Num() == 0;
				return Result;
			});

		Set.AddTool(TEXT("call_function"),
			TEXT("Calls any function (UFUNCTION) on an object, including Blueprint-callable library functions and subsystem functions. Static functions can be called through their class name, e.g. object \"KismetMathLibrary\". Returns the return value and output parameters."),
			FAIBridgeSchema()
				.Str(TEXT("object"), ObjectDesc, true)
				.Str(TEXT("function"), TEXT("Function name (K2_ prefixes and display names also work)."), true)
				.Obj(TEXT("args"), TEXT("Arguments keyed by parameter name. list_functions shows the parameters."))
				.Str(TEXT("component"), TEXT("Call on this component of the actor instead."))
				.Enum(TEXT("world"), { TEXT("editor"), TEXT("pie") }, TEXT("World to look for actors in. Default editor.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UObject* Object = ResolveTarget(Args, Error);
				if (!Object)
				{
					return FAIBridgeResult::Error(Error);
				}
				const FString FunctionName = Args.GetString(TEXT("function"));
				UClass* SearchClass = Object->GetClass();
				if (UClass* AsClass = Cast<UClass>(Object))
				{
					SearchClass = AsClass;
					Object = AsClass->GetDefaultObject();
				}
				UFunction* Function = AIBridgeReflection::FindFunction(SearchClass, FunctionName);
				if (!Function)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("%s has no function '%s'. list_functions shows what it has."), *SearchClass->GetName(), *FunctionName));
				}
				TSharedPtr<FJsonObject> Result;
				if (!AIBridgeReflection::CallFunction(Object, Function, Args.GetJsonObject(TEXT("args")), Result, Error))
				{
					return FAIBridgeResult::Error(Error);
				}
				AIBridge::RedrawViewports();
				Result->SetStringField(TEXT("function"), Function->GetName());
				return FAIBridgeResult::Success(Result);
			});

		Set.AddTool(TEXT("list_functions"),
			TEXT("Lists the functions of an object or class with their parameters, so they can be called with call_function."),
			FAIBridgeSchema()
				.Str(TEXT("object"), TEXT("Object reference or class name (e.g. GameplayStatics, EditorLevelLibrary, an actor label)."), true)
				.Str(TEXT("contains"), TEXT("Only functions whose name contains this text."))
				.Bool(TEXT("blueprint_callable_only"), TEXT("Only functions callable from Blueprints/Python. Default true."))
				.Bool(TEXT("include_inherited"), TEXT("Include functions from parent classes. Default true."))
				.Int(TEXT("limit"), TEXT("Maximum results. Default 100.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UObject* Object = ResolveTarget(Args, Error);
				if (!Object)
				{
					return FAIBridgeResult::Error(Error);
				}
				const UClass* Class = Cast<UClass>(Object) ? Cast<UClass>(Object) : Object->GetClass();
				const FString Contains = Args.GetString(TEXT("contains"));
				const bool bCallableOnly = Args.GetBool(TEXT("blueprint_callable_only"), true);
				const bool bInherited = Args.GetBool(TEXT("include_inherited"), true);
				const int32 Limit = FMath::Clamp(Args.GetInt(TEXT("limit"), 100), 1, 1000);

				TArray<TSharedPtr<FJsonValue>> Functions;
				int32 Total = 0;
				for (TFieldIterator<UFunction> It(Class, bInherited ? EFieldIteratorFlags::IncludeSuper : EFieldIteratorFlags::ExcludeSuper); It; ++It)
				{
					const UFunction* Function = *It;
					if (bCallableOnly && !Function->HasAnyFunctionFlags(FUNC_BlueprintCallable | FUNC_BlueprintPure))
					{
						continue;
					}
					if (!Contains.IsEmpty() && !Function->GetName().Contains(Contains) && !Function->GetMetaData(TEXT("DisplayName")).Contains(Contains))
					{
						continue;
					}
					++Total;
					if (Functions.Num() < Limit)
					{
						Functions.Add(MakeShared<FJsonValueObject>(AIBridgeReflection::DescribeFunction(Function)));
					}
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("class"), Class->GetName());
				Out->SetNumberField(TEXT("total"), Total);
				Out->SetArrayField(TEXT("functions"), Functions);
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("find_objects"),
			TEXT("Finds loaded objects by class and/or name (e.g. every PointLightComponent in memory, or a material instance by name)."),
			FAIBridgeSchema()
				.Str(TEXT("class"), TEXT("Class name, e.g. StaticMeshComponent. Default Object."))
				.Str(TEXT("name_contains"), TEXT("Only objects whose name contains this text."))
				.Str(TEXT("path_contains"), TEXT("Only objects whose full path contains this text, e.g. /Game/Maps/MyLevel."))
				.Int(TEXT("limit"), TEXT("Maximum results. Default 50.")),
			[](const FAIBridgeArgs& Args)
			{
				UClass* Class = UObject::StaticClass();
				const FString ClassName = Args.GetString(TEXT("class"));
				if (!ClassName.IsEmpty())
				{
					FString Error;
					Class = AIBridge::ResolveClass(ClassName, Error);
					if (!Class)
					{
						return FAIBridgeResult::Error(Error);
					}
				}
				const FString NameContains = Args.GetString(TEXT("name_contains"));
				const FString PathContains = Args.GetString(TEXT("path_contains"));
				if (Class == UObject::StaticClass() && NameContains.IsEmpty() && PathContains.IsEmpty())
				{
					return FAIBridgeResult::Error(TEXT("Give a class, name_contains or path_contains; listing every object would be huge."));
				}
				const int32 Limit = FMath::Clamp(Args.GetInt(TEXT("limit"), 50), 1, 1000);

				TArray<UObject*> Objects;
				GetObjectsOfClass(Class, Objects, true, RF_ClassDefaultObject | RF_ArchetypeObject);
				TArray<TSharedPtr<FJsonValue>> Found;
				int32 Total = 0;
				for (UObject* Object : Objects)
				{
					if (!IsValid(Object))
					{
						continue;
					}
					if (!NameContains.IsEmpty() && !Object->GetName().Contains(NameContains))
					{
						continue;
					}
					const FString Path = Object->GetPathName();
					if (!PathContains.IsEmpty() && !Path.Contains(PathContains))
					{
						continue;
					}
					++Total;
					if (Found.Num() < Limit)
					{
						TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
						Entry->SetStringField(TEXT("path"), Path);
						Entry->SetStringField(TEXT("class"), Object->GetClass()->GetName());
						Found.Add(MakeShared<FJsonValueObject>(Entry));
					}
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetNumberField(TEXT("total"), Total);
				Out->SetArrayField(TEXT("objects"), Found);
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("list_classes"),
			TEXT("Lists loaded classes derived from a base class, e.g. every Actor or ActorComponent type you can spawn or add, including Blueprint classes that are loaded."),
			FAIBridgeSchema()
				.Str(TEXT("base_class"), TEXT("Base class name. Default Actor."))
				.Str(TEXT("contains"), TEXT("Only classes whose name contains this text."))
				.Bool(TEXT("include_abstract"), TEXT("Include abstract classes. Default false."))
				.Int(TEXT("limit"), TEXT("Maximum results. Default 200.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UClass* Base = AIBridge::ResolveClass(Args.GetString(TEXT("base_class"), TEXT("Actor")), Error);
				if (!Base)
				{
					return FAIBridgeResult::Error(Error);
				}
				const FString Contains = Args.GetString(TEXT("contains"));
				const bool bIncludeAbstract = Args.GetBool(TEXT("include_abstract"));
				const int32 Limit = FMath::Clamp(Args.GetInt(TEXT("limit"), 200), 1, 2000);

				TArray<UClass*> Classes;
				GetDerivedClasses(Base, Classes, true);
				Classes.Add(Base);
				Classes.Sort([](const UClass& A, const UClass& B) { return A.GetName() < B.GetName(); });

				TArray<TSharedPtr<FJsonValue>> Found;
				int32 Total = 0;
				for (UClass* Class : Classes)
				{
					if (!Class || Class->HasAnyClassFlags(CLASS_Deprecated | CLASS_NewerVersionExists | CLASS_Hidden))
					{
						continue;
					}
					if (!bIncludeAbstract && Class->HasAnyClassFlags(CLASS_Abstract))
					{
						continue;
					}
					const FString Name = Class->GetName();
					if (Name.StartsWith(TEXT("SKEL_")) || Name.StartsWith(TEXT("REINST_")) || Name.StartsWith(TEXT("TRASHCLASS_")))
					{
						continue;
					}
					if (!Contains.IsEmpty() && !Name.Contains(Contains))
					{
						continue;
					}
					++Total;
					if (Found.Num() < Limit)
					{
						TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
						Entry->SetStringField(TEXT("name"), Name);
						Entry->SetStringField(TEXT("path"), Class->GetPathName());
						if (Class->ClassGeneratedBy)
						{
							Entry->SetBoolField(TEXT("blueprint"), true);
						}
						Found.Add(MakeShared<FJsonValueObject>(Entry));
					}
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetNumberField(TEXT("total"), Total);
				Out->SetArrayField(TEXT("classes"), Found);
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("describe_class"),
			TEXT("Describes a class: its parent chain, flags, and how many properties and functions it has."),
			FAIBridgeSchema().Str(TEXT("class"), TEXT("Class name or path."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UClass* Class = AIBridge::ResolveClass(Args.GetString(TEXT("class")), Error);
				if (!Class)
				{
					return FAIBridgeResult::Error(Error);
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("name"), Class->GetName());
				Out->SetStringField(TEXT("path"), Class->GetPathName());
				TArray<FString> Parents;
				for (UClass* Parent = Class->GetSuperClass(); Parent; Parent = Parent->GetSuperClass())
				{
					Parents.Add(Parent->GetName());
				}
				Out->SetField(TEXT("parents"), AIBridge::StringArrayToJson(Parents));
				Out->SetBoolField(TEXT("abstract"), Class->HasAnyClassFlags(CLASS_Abstract));
				Out->SetBoolField(TEXT("blueprintable"), Class->GetBoolMetaDataHierarchical(TEXT("IsBlueprintBase")) || Class->GetBoolMetaDataHierarchical(TEXT("Blueprintable")));
				Out->SetBoolField(TEXT("is_blueprint_class"), Class->ClassGeneratedBy != nullptr);
				if (Class->ClassGeneratedBy)
				{
					Out->SetStringField(TEXT("blueprint"), Class->ClassGeneratedBy->GetPathName());
				}
				int32 PropertyCount = 0;
				for (TFieldIterator<FProperty> It(Class); It; ++It)
				{
					++PropertyCount;
				}
				int32 FunctionCount = 0;
				for (TFieldIterator<UFunction> It(Class); It; ++It)
				{
					++FunctionCount;
				}
				Out->SetNumberField(TEXT("property_count"), PropertyCount);
				Out->SetNumberField(TEXT("function_count"), FunctionCount);
				Out->SetStringField(TEXT("default_object"), Class->GetDefaultObject()->GetPathName());
				const FString Tooltip = Class->GetToolTipText(true).ToString();
				if (!Tooltip.IsEmpty())
				{
					Out->SetStringField(TEXT("tooltip"), Tooltip.Left(400));
				}
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		return Set;
	}
}

namespace AIBridgeTools
{
	void RegisterObjectTools(FAIBridgeToolRegistry& Registry)
	{
		Registry.RegisterToolset(AIBridgeObjectToolsPrivate::MakeObjectToolset());
	}
}
