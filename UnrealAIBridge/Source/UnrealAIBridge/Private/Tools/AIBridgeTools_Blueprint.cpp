#include "Tools/AIBridgeToolsets.h"

#include "AIBridgeToolRegistry.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "GameFramework/Actor.h"
#include "K2Node_BreakStruct.h"
#include "K2Node_CallFunction.h"
#include "K2Node_ComponentBoundEvent.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_DynamicCast.h"
#include "K2Node_Event.h"
#include "K2Node_ExecutionSequence.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_FunctionResult.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_Knot.h"
#include "K2Node_MacroInstance.h"
#include "K2Node_MakeStruct.h"
#include "K2Node_Self.h"
#include "K2Node_SpawnActorFromClass.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetArrayLibrary.h"
#include "Kismet/KismetMathLibrary.h"
#include "Kismet/KismetStringLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Logging/TokenizedMessage.h"
#include "Misc/PackageName.h"
#include "Subsystems/EditorAssetSubsystem.h"
#include "UObject/Interface.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"
#include "Util/AIBridgeReflection.h"
#include "Util/AIBridgeUtils.h"

namespace AIBridgeBlueprintToolsPrivate
{
	// ---------------------------------------------------------------- lookup helpers

	static UBlueprint* LoadBlueprint(const FString& Ref, FString& OutError)
	{
		UObject* Object = AIBridge::LoadAssetByPath(Ref);
		if (!Object)
		{
			FString Ignored;
			Object = AIBridge::ResolveObject(Ref, nullptr, Ignored);
		}
		if (UBlueprint* Blueprint = Cast<UBlueprint>(Object))
		{
			return Blueprint;
		}
		if (UClass* Class = Cast<UClass>(Object))
		{
			if (UBlueprint* Blueprint = Cast<UBlueprint>(Class->ClassGeneratedBy))
			{
				return Blueprint;
			}
		}
		if (Object)
		{
			if (UBlueprint* Blueprint = Cast<UBlueprint>(Object->GetClass()->ClassGeneratedBy))
			{
				return Blueprint;
			}
		}
		OutError = FString::Printf(TEXT("Blueprint '%s' not found. Use its asset path, e.g. /Game/Blueprints/BP_Door."), *Ref);
		return nullptr;
	}

	/** The Blueprint's class as compiled so far (the skeleton class while editing), for property and function lookups. */
	static UClass* GetCompiledClass(UBlueprint* Blueprint)
	{
		UClass* Skeleton = Blueprint->SkeletonGeneratedClass;
		UClass* Generated = Blueprint->GeneratedClass;
		return Skeleton ? Skeleton : Generated;
	}

	static UEdGraph* FindGraph(UBlueprint* Blueprint, const FString& Name)
	{
		if (Name.IsEmpty() || Name.Equals(TEXT("EventGraph"), ESearchCase::IgnoreCase))
		{
			if (UEdGraph* EventGraph = FBlueprintEditorUtils::FindEventGraph(Blueprint))
			{
				return EventGraph;
			}
		}
		TArray<UEdGraph*> Graphs;
		Blueprint->GetAllGraphs(Graphs);
		for (UEdGraph* Graph : Graphs)
		{
			if (Graph && Graph->GetName().Equals(Name, ESearchCase::IgnoreCase))
			{
				return Graph;
			}
		}
		return nullptr;
	}

	static FString NodeId(const UEdGraphNode* Node)
	{
		return Node->NodeGuid.ToString(EGuidFormats::Digits);
	}

	static UEdGraphNode* FindNode(UEdGraph* Graph, const FString& Ref)
	{
		if (!Graph || Ref.IsEmpty())
		{
			return nullptr;
		}
		FGuid Guid;
		const bool bIsGuid = FGuid::Parse(Ref, Guid);
		UEdGraphNode* ByTitle = nullptr;
		int32 TitleMatches = 0;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (!Node)
			{
				continue;
			}
			if ((bIsGuid && Node->NodeGuid == Guid) || Node->GetName().Equals(Ref, ESearchCase::IgnoreCase))
			{
				return Node;
			}
			if (Node->GetNodeTitle(ENodeTitleType::ListView).ToString().Equals(Ref, ESearchCase::IgnoreCase))
			{
				ByTitle = Node;
				++TitleMatches;
			}
		}
		return TitleMatches == 1 ? ByTitle : nullptr;
	}

	static UEdGraphPin* FindPin(UEdGraphNode* Node, const FString& InName, EEdGraphPinDirection Preferred)
	{
		if (!Node)
		{
			return nullptr;
		}
		const FString Name = InName.TrimStartAndEnd();
		const FString Compact = Name.Replace(TEXT(" "), TEXT(""));

		auto Pick = [Preferred](const TArray<UEdGraphPin*>& Candidates) -> UEdGraphPin*
		{
			for (UEdGraphPin* Pin : Candidates)
			{
				if (Pin->Direction == Preferred)
				{
					return Pin;
				}
			}
			return Candidates.Num() > 0 ? Candidates[0] : nullptr;
		};

		TArray<UEdGraphPin*> Matches;
		for (UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin && Pin->PinName.ToString().Equals(Name, ESearchCase::IgnoreCase))
			{
				Matches.Add(Pin);
			}
		}
		if (Matches.Num() == 0)
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin && (Pin->GetDisplayName().ToString().Replace(TEXT(" "), TEXT("")).Equals(Compact, ESearchCase::IgnoreCase) || Pin->PinFriendlyName.ToString().Replace(TEXT(" "), TEXT("")).Equals(Compact, ESearchCase::IgnoreCase)))
				{
					Matches.Add(Pin);
				}
			}
		}
		if (Matches.Num() > 0)
		{
			return Pick(Matches);
		}

		// Common aliases.
		const FString Lower = Compact.ToLower();
		FName Alias = NAME_None;
		if (Lower == TEXT("exec") || Lower == TEXT("in") || Lower == TEXT("execute"))
		{
			Alias = UEdGraphSchema_K2::PN_Execute;
		}
		else if (Lower == TEXT("out") || Lower == TEXT("then") || Lower == TEXT("next") || Lower == TEXT("completed"))
		{
			Alias = UEdGraphSchema_K2::PN_Then;
		}
		else if (Lower == TEXT("true"))
		{
			Alias = UEdGraphSchema_K2::PN_Then;
		}
		else if (Lower == TEXT("false"))
		{
			Alias = UEdGraphSchema_K2::PN_Else;
		}
		else if (Lower == TEXT("return") || Lower == TEXT("result") || Lower == TEXT("output"))
		{
			Alias = UEdGraphSchema_K2::PN_ReturnValue;
		}
		else if (Lower == TEXT("target") || Lower == TEXT("self"))
		{
			Alias = UEdGraphSchema_K2::PN_Self;
		}
		if (!Alias.IsNone())
		{
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin && Pin->PinName == Alias)
				{
					Matches.Add(Pin);
				}
			}
			if (Matches.Num() > 0)
			{
				return Pick(Matches);
			}
		}

		// "exec"-style requests on nodes whose exec pins have other names: take the only exec pin in that direction.
		if (Lower == TEXT("exec") || Lower == TEXT("then") || Lower == TEXT("out") || Lower == TEXT("in"))
		{
			const EEdGraphPinDirection Direction = (Lower == TEXT("exec") || Lower == TEXT("in")) ? EGPD_Input : EGPD_Output;
			for (UEdGraphPin* Pin : Node->Pins)
			{
				if (Pin && Pin->Direction == Direction && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec)
				{
					Matches.Add(Pin);
				}
			}
			if (Matches.Num() == 1)
			{
				return Matches[0];
			}
		}
		return nullptr;
	}

	static FString PinTypeToString(const FEdGraphPinType& Type)
	{
		FString Base = Type.PinCategory.ToString();
		if (UObject* SubObject = Type.PinSubCategoryObject.Get())
		{
			Base += TEXT(":") + SubObject->GetName();
		}
		else if (!Type.PinSubCategory.IsNone())
		{
			Base += TEXT(":") + Type.PinSubCategory.ToString();
		}
		switch (Type.ContainerType)
		{
		case EPinContainerType::Array:
			return FString::Printf(TEXT("array<%s>"), *Base);
		case EPinContainerType::Set:
			return FString::Printf(TEXT("set<%s>"), *Base);
		case EPinContainerType::Map:
		{
			FString Value = Type.PinValueType.TerminalCategory.ToString();
			if (UObject* ValueObject = Type.PinValueType.TerminalSubCategoryObject.Get())
			{
				Value += TEXT(":") + ValueObject->GetName();
			}
			return FString::Printf(TEXT("map<%s,%s>"), *Base, *Value);
		}
		default:
			return Base;
		}
	}

	static bool ParseTerminalType(const FString& InType, FEdGraphPinType& Out, FString& OutError)
	{
		const FString Type = InType.TrimStartAndEnd();
		const FString Lower = Type.ToLower();

		if (Lower == TEXT("bool") || Lower == TEXT("boolean")) { Out.PinCategory = UEdGraphSchema_K2::PC_Boolean; return true; }
		if (Lower == TEXT("byte") || Lower == TEXT("uint8")) { Out.PinCategory = UEdGraphSchema_K2::PC_Byte; return true; }
		if (Lower == TEXT("int") || Lower == TEXT("int32") || Lower == TEXT("integer")) { Out.PinCategory = UEdGraphSchema_K2::PC_Int; return true; }
		if (Lower == TEXT("int64")) { Out.PinCategory = UEdGraphSchema_K2::PC_Int64; return true; }
		if (Lower == TEXT("float") || Lower == TEXT("double") || Lower == TEXT("real") || Lower == TEXT("number"))
		{
			Out.PinCategory = UEdGraphSchema_K2::PC_Real;
			Out.PinSubCategory = UEdGraphSchema_K2::PC_Double;
			return true;
		}
		if (Lower == TEXT("string") || Lower == TEXT("fstring")) { Out.PinCategory = UEdGraphSchema_K2::PC_String; return true; }
		if (Lower == TEXT("name") || Lower == TEXT("fname")) { Out.PinCategory = UEdGraphSchema_K2::PC_Name; return true; }
		if (Lower == TEXT("text") || Lower == TEXT("ftext")) { Out.PinCategory = UEdGraphSchema_K2::PC_Text; return true; }
		if (Lower == TEXT("exec")) { Out.PinCategory = UEdGraphSchema_K2::PC_Exec; return true; }

		FString Kind, Rest;
		if (Type.Split(TEXT(":"), &Kind, &Rest))
		{
			Kind = Kind.TrimStartAndEnd().ToLower();
			Rest = Rest.TrimStartAndEnd();
			if (Kind == TEXT("struct"))
			{
				if (UScriptStruct* Struct = AIBridge::ResolveStruct(Rest))
				{
					Out.PinCategory = UEdGraphSchema_K2::PC_Struct;
					Out.PinSubCategoryObject = Struct;
					return true;
				}
				OutError = FString::Printf(TEXT("Struct '%s' not found."), *Rest);
				return false;
			}
			if (Kind == TEXT("enum"))
			{
				if (UEnum* Enum = AIBridge::ResolveEnum(Rest))
				{
					Out.PinCategory = UEdGraphSchema_K2::PC_Byte;
					Out.PinSubCategoryObject = Enum;
					return true;
				}
				OutError = FString::Printf(TEXT("Enum '%s' not found."), *Rest);
				return false;
			}
			UClass* Class = AIBridge::ResolveClass(Rest, OutError);
			if (!Class)
			{
				return false;
			}
			if (Kind == TEXT("object")) { Out.PinCategory = UEdGraphSchema_K2::PC_Object; }
			else if (Kind == TEXT("class")) { Out.PinCategory = UEdGraphSchema_K2::PC_Class; }
			else if (Kind == TEXT("softobject")) { Out.PinCategory = UEdGraphSchema_K2::PC_SoftObject; }
			else if (Kind == TEXT("softclass")) { Out.PinCategory = UEdGraphSchema_K2::PC_SoftClass; }
			else if (Kind == TEXT("interface")) { Out.PinCategory = UEdGraphSchema_K2::PC_Interface; }
			else
			{
				OutError = FString::Printf(TEXT("Unknown type kind '%s'. Use object:, class:, softobject:, softclass:, interface:, struct: or enum:."), *Kind);
				return false;
			}
			Out.PinSubCategoryObject = Class;
			return true;
		}

		if (UScriptStruct* Struct = AIBridge::ResolveStruct(Type))
		{
			Out.PinCategory = UEdGraphSchema_K2::PC_Struct;
			Out.PinSubCategoryObject = Struct;
			return true;
		}
		FString ClassError;
		if (UClass* Class = AIBridge::ResolveClass(Type, ClassError))
		{
			Out.PinCategory = UEdGraphSchema_K2::PC_Object;
			Out.PinSubCategoryObject = Class;
			return true;
		}
		if (UEnum* Enum = AIBridge::ResolveEnum(Type))
		{
			Out.PinCategory = UEdGraphSchema_K2::PC_Byte;
			Out.PinSubCategoryObject = Enum;
			return true;
		}
		OutError = FString::Printf(TEXT("Unknown type '%s'. Examples: bool, int, float, string, name, text, Vector, Rotator, Transform, LinearColor, Actor (object reference), class:Actor, struct:MyStruct, enum:EMyEnum, array<float>, map<name,int>."), *Type);
		return false;
	}

	static bool ParsePinType(const FString& InType, FEdGraphPinType& Out, FString& OutError)
	{
		Out = FEdGraphPinType();
		FString Type = InType.TrimStartAndEnd();
		const FString Lower = Type.ToLower();

		if (Lower.StartsWith(TEXT("map<")) && Type.EndsWith(TEXT(">")))
		{
			const FString Inner = Type.Mid(4, Type.Len() - 5);
			FString Key, Value;
			if (!Inner.Split(TEXT(","), &Key, &Value))
			{
				OutError = TEXT("map types look like map<name,int>.");
				return false;
			}
			if (!ParseTerminalType(Key, Out, OutError))
			{
				return false;
			}
			FEdGraphPinType ValueType;
			if (!ParseTerminalType(Value, ValueType, OutError))
			{
				return false;
			}
			Out.ContainerType = EPinContainerType::Map;
			Out.PinValueType = FEdGraphTerminalType::FromPinType(ValueType);
			return true;
		}
		EPinContainerType Container = EPinContainerType::None;
		if (Lower.StartsWith(TEXT("array<")) && Type.EndsWith(TEXT(">")))
		{
			Container = EPinContainerType::Array;
			Type = Type.Mid(6, Type.Len() - 7);
		}
		else if (Lower.StartsWith(TEXT("set<")) && Type.EndsWith(TEXT(">")))
		{
			Container = EPinContainerType::Set;
			Type = Type.Mid(4, Type.Len() - 5);
		}
		else if (Type.EndsWith(TEXT("[]")))
		{
			Container = EPinContainerType::Array;
			Type.LeftChopInline(2);
		}
		if (!ParseTerminalType(Type, Out, OutError))
		{
			return false;
		}
		Out.ContainerType = Container;
		return true;
	}

	static TSharedPtr<FJsonObject> DescribeNode(UEdGraphNode* Node, bool bIncludePins)
	{
		TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("id"), NodeId(Node));
		Out->SetStringField(TEXT("name"), Node->GetName());
		Out->SetStringField(TEXT("class"), Node->GetClass()->GetName());
		Out->SetStringField(TEXT("title"), Node->GetNodeTitle(ENodeTitleType::ListView).ToString());
		Out->SetNumberField(TEXT("x"), Node->NodePosX);
		Out->SetNumberField(TEXT("y"), Node->NodePosY);
		if (!Node->NodeComment.IsEmpty())
		{
			Out->SetStringField(TEXT("comment"), Node->NodeComment);
		}
		if (!bIncludePins)
		{
			return Out;
		}
		TArray<TSharedPtr<FJsonValue>> Pins;
		for (UEdGraphPin* Pin : Node->Pins)
		{
			if (!Pin || (Pin->bHidden && Pin->LinkedTo.Num() == 0))
			{
				continue;
			}
			TSharedPtr<FJsonObject> PinObj = MakeShared<FJsonObject>();
			PinObj->SetStringField(TEXT("name"), Pin->PinName.ToString());
			const FString Display = Pin->GetDisplayName().ToString();
			if (!Display.IsEmpty() && !Display.Equals(Pin->PinName.ToString()))
			{
				PinObj->SetStringField(TEXT("display_name"), Display);
			}
			PinObj->SetStringField(TEXT("direction"), Pin->Direction == EGPD_Input ? TEXT("in") : TEXT("out"));
			PinObj->SetStringField(TEXT("type"), PinTypeToString(Pin->PinType));
			if (Pin->Direction == EGPD_Input && Pin->LinkedTo.Num() == 0 && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
			{
				if (Pin->DefaultObject)
				{
					PinObj->SetStringField(TEXT("default"), Pin->DefaultObject->GetPathName());
				}
				else if (!Pin->DefaultTextValue.IsEmpty())
				{
					PinObj->SetStringField(TEXT("default"), Pin->DefaultTextValue.ToString());
				}
				else if (!Pin->DefaultValue.IsEmpty())
				{
					PinObj->SetStringField(TEXT("default"), Pin->DefaultValue);
				}
			}
			if (Pin->LinkedTo.Num() > 0)
			{
				TArray<FString> Links;
				for (UEdGraphPin* Linked : Pin->LinkedTo)
				{
					if (Linked && Linked->GetOwningNodeUnchecked())
					{
						Links.Add(FString::Printf(TEXT("%s:%s"), *NodeId(Linked->GetOwningNode()), *Linked->PinName.ToString()));
					}
				}
				PinObj->SetField(TEXT("linked_to"), AIBridge::StringArrayToJson(Links));
			}
			Pins.Add(MakeShared<FJsonValueObject>(PinObj));
		}
		Out->SetArrayField(TEXT("pins"), Pins);
		return Out;
	}

	static void SaveIfRequested(UBlueprint* Blueprint, const FAIBridgeArgs& Args, bool bDefault)
	{
		if (Args.GetBool(TEXT("save"), bDefault) && GEditor)
		{
			if (UEditorAssetSubsystem* Assets = GEditor->GetEditorSubsystem<UEditorAssetSubsystem>())
			{
				Assets->SaveLoadedAsset(Blueprint, false);
			}
		}
	}

	static TSharedPtr<FJsonObject> Compile(UBlueprint* Blueprint)
	{
		FCompilerResultsLog Results;
		Results.SetSourcePath(Blueprint->GetPathName());
		Results.BeginEvent(TEXT("Compile"));
		FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipGarbageCollection, &Results);
		Results.EndEvent();

		TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		FString Status;
		switch (Blueprint->Status)
		{
		case BS_UpToDate: Status = TEXT("up_to_date"); break;
		case BS_UpToDateWithWarnings: Status = TEXT("up_to_date_with_warnings"); break;
		case BS_Error: Status = TEXT("error"); break;
		case BS_Dirty: Status = TEXT("dirty"); break;
		default: Status = TEXT("unknown"); break;
		}
		Out->SetStringField(TEXT("status"), Status);
		Out->SetNumberField(TEXT("errors"), Results.NumErrors);
		Out->SetNumberField(TEXT("warnings"), Results.NumWarnings);
		TArray<FString> Messages;
		for (const TSharedRef<FTokenizedMessage>& Message : Results.Messages)
		{
			const EMessageSeverity::Type Severity = Message->GetSeverity();
			if (Severity == EMessageSeverity::Error || Severity == EMessageSeverity::Warning || Severity == EMessageSeverity::PerformanceWarning)
			{
				Messages.Add(FString::Printf(TEXT("%s: %s"), Severity == EMessageSeverity::Error ? TEXT("Error") : TEXT("Warning"), *Message->ToText().ToString()));
			}
		}
		if (Messages.Num() > 0)
		{
			Out->SetField(TEXT("messages"), AIBridge::StringArrayToJson(Messages));
		}
		return Out;
	}

	static UFunction* FindCallableFunction(UBlueprint* Blueprint, const FString& InFunction, const FString& InClass, FString& OutError)
	{
		FString FunctionName = InFunction.TrimStartAndEnd();
		FString ClassName = InClass.TrimStartAndEnd();
		if (ClassName.IsEmpty())
		{
			FString Left, Right;
			if (FunctionName.Split(TEXT("."), &Left, &Right, ESearchCase::IgnoreCase, ESearchDir::FromEnd))
			{
				ClassName = Left;
				FunctionName = Right;
			}
		}
		if (!ClassName.IsEmpty())
		{
			UClass* Class = AIBridge::ResolveClass(ClassName, OutError);
			if (!Class)
			{
				return nullptr;
			}
			if (UFunction* Function = AIBridgeReflection::FindFunction(Class, FunctionName))
			{
				return Function;
			}
			OutError = FString::Printf(TEXT("%s has no function %s. ObjectTools.list_functions lists them."), *Class->GetName(), *FunctionName);
			return nullptr;
		}

		TArray<UClass*> SearchOrder;
		if (Blueprint->SkeletonGeneratedClass)
		{
			SearchOrder.Add(Blueprint->SkeletonGeneratedClass);
		}
		if (Blueprint->ParentClass)
		{
			SearchOrder.Add(Blueprint->ParentClass);
		}
		SearchOrder.Add(UKismetSystemLibrary::StaticClass());
		SearchOrder.Add(UKismetMathLibrary::StaticClass());
		SearchOrder.Add(UGameplayStatics::StaticClass());
		SearchOrder.Add(UKismetStringLibrary::StaticClass());
		SearchOrder.Add(UKismetArrayLibrary::StaticClass());
		for (UClass* Class : SearchOrder)
		{
			if (UFunction* Function = AIBridgeReflection::FindFunction(Class, FunctionName))
			{
				return Function;
			}
		}
		TArray<UClass*> Libraries;
		GetDerivedClasses(UBlueprintFunctionLibrary::StaticClass(), Libraries, true);
		for (UClass* Library : Libraries)
		{
			if (Library->HasAnyClassFlags(CLASS_Deprecated | CLASS_NewerVersionExists))
			{
				continue;
			}
			if (UFunction* Function = Library->FindFunctionByName(FName(*FunctionName), EIncludeSuperFlag::ExcludeSuper))
			{
				return Function;
			}
		}
		OutError = FString::Printf(TEXT("Function '%s' not found on the Blueprint, its parent, or any function library. Give class, e.g. class \"KismetSystemLibrary\"."), *FunctionName);
		return nullptr;
	}

	static UFunction* FindEventFunction(UBlueprint* Blueprint, const FString& InName)
	{
		UClass* Parent = Blueprint->ParentClass;
		if (!Parent)
		{
			return nullptr;
		}
		const FString Name = InName.TrimStartAndEnd();
		static const TMap<FString, FString> Aliases =
		{
			{ TEXT("beginplay"), TEXT("ReceiveBeginPlay") },
			{ TEXT("tick"), TEXT("ReceiveTick") },
			{ TEXT("endplay"), TEXT("ReceiveEndPlay") },
			{ TEXT("destroyed"), TEXT("ReceiveDestroyed") },
			{ TEXT("actorbeginoverlap"), TEXT("ReceiveActorBeginOverlap") },
			{ TEXT("actorendoverlap"), TEXT("ReceiveActorEndOverlap") },
			{ TEXT("hit"), TEXT("ReceiveHit") },
			{ TEXT("anydamage"), TEXT("ReceiveAnyDamage") },
			{ TEXT("possessed"), TEXT("ReceivePossessed") },
			{ TEXT("unpossessed"), TEXT("ReceiveUnpossessed") },
			{ TEXT("constructionscript"), TEXT("UserConstructionScript") },
		};
		TArray<FString> Candidates;
		if (const FString* Alias = Aliases.Find(Name.ToLower().Replace(TEXT(" "), TEXT(""))))
		{
			Candidates.Add(*Alias);
		}
		Candidates.Add(Name);
		Candidates.Add(TEXT("Receive") + Name);
		Candidates.Add(TEXT("K2_") + Name);
		for (const FString& Candidate : Candidates)
		{
			if (UFunction* Function = Parent->FindFunctionByName(FName(*Candidate)))
			{
				if (Function->HasAnyFunctionFlags(FUNC_BlueprintEvent))
				{
					return Function;
				}
			}
		}
		return nullptr;
	}

	static UEdGraph* FindStandardMacro(const FString& Name)
	{
		UBlueprint* Macros = LoadObject<UBlueprint>(nullptr, TEXT("/Engine/EditorBlueprintResources/StandardMacros.StandardMacros"));
		if (!Macros)
		{
			return nullptr;
		}
		const FString Compact = Name.Replace(TEXT(" "), TEXT(""));
		for (UEdGraph* Graph : Macros->MacroGraphs)
		{
			if (Graph && Graph->GetName().Replace(TEXT(" "), TEXT("")).Equals(Compact, ESearchCase::IgnoreCase))
			{
				return Graph;
			}
		}
		return nullptr;
	}

	/** Formats a JSON value as a pin default string. */
	static FString JsonToPinDefault(const TSharedPtr<FJsonValue>& Value, const FEdGraphPinType& PinType)
	{
		if (!Value.IsValid())
		{
			return FString();
		}
		if (Value->Type == EJson::Array)
		{
			const TArray<TSharedPtr<FJsonValue>>& Items = Value->AsArray();
			TArray<FString> Parts;
			for (const TSharedPtr<FJsonValue>& Item : Items)
			{
				double Number = 0.0;
				Parts.Add(FAIBridgeArgs::JsonToNumber(Item, Number) ? FString::SanitizeFloat(Number) : Item->AsString());
			}
			const UObject* Struct = PinType.PinSubCategoryObject.Get();
			if (Struct && Struct->GetName() == TEXT("LinearColor") && Parts.Num() >= 3)
			{
				return FString::Printf(TEXT("(R=%s,G=%s,B=%s,A=%s)"), *Parts[0], *Parts[1], *Parts[2], Parts.Num() > 3 ? *Parts[3] : TEXT("1.0"));
			}
			return FString::Join(Parts, TEXT(","));
		}
		if (Value->Type == EJson::Boolean)
		{
			return Value->AsBool() ? TEXT("true") : TEXT("false");
		}
		if (Value->Type == EJson::Number)
		{
			return FString::SanitizeFloat(Value->AsNumber());
		}
		if (Value->Type == EJson::Object)
		{
			return AIBridge::JsonToString(Value);
		}
		return Value->AsString();
	}

	// ---------------------------------------------------------------- toolset

	static FAIBridgeToolset MakeBlueprintToolset()
	{
		FAIBridgeToolset Set(TEXT("BlueprintTools"),
			TEXT("Blueprint authoring: create Blueprints of any parent class, inspect them, add/remove variables, components, functions and interfaces, read and edit graphs node by node (events, function calls, variables, branches, casts, macros, structs, comments), connect pins, set pin defaults, and compile with the compiler's errors returned. Class default values are set with ObjectTools on the default_object path that get_blueprint returns."));

		const FString BlueprintDesc = TEXT("Blueprint asset path, e.g. /Game/Blueprints/BP_Door.");
		const FString GraphDesc = TEXT("Graph name: EventGraph (default), a function name, or a macro name.");

		Set.AddTool(TEXT("create_blueprint"),
			TEXT("Creates a Blueprint class asset and compiles it."),
			FAIBridgeSchema()
				.Str(TEXT("path"), TEXT("Path of the new Blueprint, e.g. /Game/Blueprints/BP_Door."), true)
				.Str(TEXT("parent_class"), TEXT("Parent class: Actor (default), Pawn, Character, PlayerController, GameModeBase, ActorComponent, SceneComponent, a C++ class or another Blueprint."))
				.Enum(TEXT("type"), { TEXT("normal"), TEXT("function_library"), TEXT("interface"), TEXT("macro_library") }, TEXT("Kind of Blueprint. Default normal."))
				.Bool(TEXT("save"), TEXT("Save to disk. Default true.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Folder, Name;
				if (!AIBridge::SplitAssetPath(Args.GetString(TEXT("path")), Folder, Name))
				{
					return FAIBridgeResult::Error(TEXT("path must look like /Game/Folder/BP_Name."));
				}
				const FString PackageName = Folder + TEXT("/") + Name;
				if (FPackageName::DoesPackageExist(PackageName) || FindObject<UPackage>(nullptr, *PackageName))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("%s already exists."), *PackageName));
				}

				const FString Type = Args.GetString(TEXT("type"), TEXT("normal")).ToLower();
				EBlueprintType BlueprintType = BPTYPE_Normal;
				UClass* Parent = nullptr;
				FString Error;
				if (Type == TEXT("function_library"))
				{
					BlueprintType = BPTYPE_FunctionLibrary;
					Parent = UBlueprintFunctionLibrary::StaticClass();
				}
				else if (Type == TEXT("interface"))
				{
					BlueprintType = BPTYPE_Interface;
					Parent = UInterface::StaticClass();
				}
				else
				{
					if (Type == TEXT("macro_library"))
					{
						BlueprintType = BPTYPE_MacroLibrary;
					}
					Parent = AIBridge::ResolveClass(Args.GetString(TEXT("parent_class"), TEXT("Actor")), Error);
					if (!Parent)
					{
						return FAIBridgeResult::Error(Error);
					}
				}
				if (!FKismetEditorUtilities::CanCreateBlueprintOfClass(Parent))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Blueprints cannot derive from %s."), *Parent->GetName()));
				}

				UPackage* Package = CreatePackage(*PackageName);
				UBlueprint* Blueprint = FKismetEditorUtilities::CreateBlueprint(Parent, Package, FName(*Name), BlueprintType, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass(), FName(TEXT("UnrealAIBridge")));
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(TEXT("Blueprint creation failed (see the editor log)."));
				}
				FAssetRegistryModule::AssetCreated(Blueprint);
				Blueprint->MarkPackageDirty();
				TSharedPtr<FJsonObject> Out = Compile(Blueprint);
				SaveIfRequested(Blueprint, Args, true);
				Out->SetStringField(TEXT("path"), Blueprint->GetPathName());
				Out->SetStringField(TEXT("parent_class"), Parent->GetName());
				if (Blueprint->GeneratedClass)
				{
					Out->SetStringField(TEXT("default_object"), Blueprint->GeneratedClass->GetDefaultObject()->GetPathName());
				}
				return FAIBridgeResult::Success(Out);
			});

		Set.AddTool(TEXT("get_blueprint"),
			TEXT("Describes a Blueprint: parent class, compile status, variables (with defaults), components (with template paths for ObjectTools), functions, macros, event graphs, interfaces, and the class default object path."),
			FAIBridgeSchema().Str(TEXT("blueprint"), BlueprintDesc, true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("path"), Blueprint->GetPathName());
				Out->SetStringField(TEXT("parent_class"), Blueprint->ParentClass ? Blueprint->ParentClass->GetPathName() : TEXT("None"));
				UObject* DefaultObject = Blueprint->GeneratedClass ? Blueprint->GeneratedClass->GetDefaultObject() : nullptr;
				if (Blueprint->GeneratedClass)
				{
					Out->SetStringField(TEXT("generated_class"), Blueprint->GeneratedClass->GetPathName());
					Out->SetStringField(TEXT("default_object"), DefaultObject->GetPathName());
				}
				Out->SetStringField(TEXT("status"), Blueprint->Status == BS_Error ? TEXT("error") : (Blueprint->Status == BS_Dirty ? TEXT("dirty") : TEXT("ok")));

				TArray<TSharedPtr<FJsonValue>> Variables;
				for (const FBPVariableDescription& Variable : Blueprint->NewVariables)
				{
					TSharedPtr<FJsonObject> Var = MakeShared<FJsonObject>();
					Var->SetStringField(TEXT("name"), Variable.VarName.ToString());
					Var->SetStringField(TEXT("type"), PinTypeToString(Variable.VarType));
					if (!Variable.Category.IsEmpty())
					{
						Var->SetStringField(TEXT("category"), Variable.Category.ToString());
					}
					Var->SetBoolField(TEXT("instance_editable"), !(Variable.PropertyFlags & CPF_DisableEditOnInstance));
					if (DefaultObject)
					{
						if (FProperty* Property = DefaultObject->GetClass()->FindPropertyByName(Variable.VarName))
						{
							Var->SetField(TEXT("default"), AIBridgeReflection::ValueToJson(Property, Property->ContainerPtrToValuePtr<void>(DefaultObject), 1000));
						}
					}
					Variables.Add(MakeShared<FJsonValueObject>(Var));
				}
				Out->SetArrayField(TEXT("variables"), Variables);

				TArray<TSharedPtr<FJsonValue>> Components;
				if (Blueprint->SimpleConstructionScript)
				{
					for (USCS_Node* Node : Blueprint->SimpleConstructionScript->GetAllNodes())
					{
						if (!Node)
						{
							continue;
						}
						TSharedPtr<FJsonObject> Comp = MakeShared<FJsonObject>();
						Comp->SetStringField(TEXT("name"), Node->GetVariableName().ToString());
						Comp->SetStringField(TEXT("class"), Node->ComponentClass ? Node->ComponentClass->GetName() : TEXT("None"));
						if (!Node->ParentComponentOrVariableName.IsNone())
						{
							Comp->SetStringField(TEXT("parent"), Node->ParentComponentOrVariableName.ToString());
						}
						if (Node->ComponentTemplate)
						{
							Comp->SetStringField(TEXT("template"), Node->ComponentTemplate->GetPathName());
						}
						Components.Add(MakeShared<FJsonValueObject>(Comp));
					}
					// Parent links inside the SCS are stored as child lists; add them for clarity.
					for (USCS_Node* Node : Blueprint->SimpleConstructionScript->GetAllNodes())
					{
						if (!Node)
						{
							continue;
						}
						for (USCS_Node* Child : Node->GetChildNodes())
						{
							for (TSharedPtr<FJsonValue>& Value : Components)
							{
								TSharedPtr<FJsonObject> Comp = Value->AsObject();
								if (Child && Comp->GetStringField(TEXT("name")) == Child->GetVariableName().ToString())
								{
									Comp->SetStringField(TEXT("parent"), Node->GetVariableName().ToString());
								}
							}
						}
					}
				}
				if (AActor* ActorDefault = Cast<AActor>(DefaultObject))
				{
					TInlineComponentArray<UActorComponent*> Inherited(ActorDefault);
					for (UActorComponent* Component : Inherited)
					{
						if (!Component)
						{
							continue;
						}
						TSharedPtr<FJsonObject> Comp = MakeShared<FJsonObject>();
						Comp->SetStringField(TEXT("name"), Component->GetName());
						Comp->SetStringField(TEXT("class"), Component->GetClass()->GetName());
						Comp->SetBoolField(TEXT("inherited"), true);
						Comp->SetStringField(TEXT("template"), Component->GetPathName());
						Components.Add(MakeShared<FJsonValueObject>(Comp));
					}
				}
				Out->SetArrayField(TEXT("components"), Components);

				auto GraphNames = [](const TArray<TObjectPtr<UEdGraph>>& Graphs)
				{
					TArray<FString> Names;
					for (const TObjectPtr<UEdGraph>& Graph : Graphs)
					{
						if (Graph)
						{
							Names.Add(Graph->GetName());
						}
					}
					return AIBridge::StringArrayToJson(Names);
				};
				Out->SetField(TEXT("event_graphs"), GraphNames(Blueprint->UbergraphPages));
				Out->SetField(TEXT("functions"), GraphNames(Blueprint->FunctionGraphs));
				Out->SetField(TEXT("macros"), GraphNames(Blueprint->MacroGraphs));

				TArray<FString> Interfaces;
				for (const FBPInterfaceDescription& Interface : Blueprint->ImplementedInterfaces)
				{
					if (Interface.Interface)
					{
						Interfaces.Add(Interface.Interface->GetName());
					}
				}
				Out->SetField(TEXT("interfaces"), AIBridge::StringArrayToJson(Interfaces));
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("compile_blueprint"),
			TEXT("Compiles a Blueprint and returns its status with every compiler error and warning."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Bool(TEXT("save"), TEXT("Save after compiling. Default false.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				TSharedPtr<FJsonObject> Out = Compile(Blueprint);
				SaveIfRequested(Blueprint, Args, false);
				FAIBridgeResult Result = FAIBridgeResult::Success(Out);
				Result.bIsError = Blueprint->Status == BS_Error;
				return Result;
			}).NoTransaction();

		Set.AddTool(TEXT("add_variable"),
			TEXT("Adds a member variable to a Blueprint and compiles it."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("name"), TEXT("Variable name."), true)
				.Str(TEXT("type"), TEXT("bool, int, int64, float, string, name, text, Vector, Rotator, Transform, LinearColor, an object class (Actor, StaticMesh...), class:Actor, struct:Name, enum:Name; wrap as array<T>, set<T> or map<K,V>."), true)
				.Any(TEXT("default_value"), TEXT("Default value (number, bool, string, [x,y,z], object path...)."))
				.Str(TEXT("category"), TEXT("Category shown in the Details panel."))
				.Bool(TEXT("instance_editable"), TEXT("Editable on placed instances (the eye icon). Default false."))
				.Bool(TEXT("expose_on_spawn"), TEXT("Show as a pin on Spawn Actor nodes."))
				.Str(TEXT("tooltip"), TEXT("Tooltip text."))
				.Bool(TEXT("replicated"), TEXT("Replicate over the network.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				const FName VarName(*Args.GetString(TEXT("name")));
				if (VarName.IsNone())
				{
					return FAIBridgeResult::Error(TEXT("name is required."));
				}
				if (FBlueprintEditorUtils::FindNewVariableIndex(Blueprint, VarName) != INDEX_NONE)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("%s already has a variable named %s."), *Blueprint->GetName(), *VarName.ToString()));
				}
				FEdGraphPinType PinType;
				if (!ParsePinType(Args.GetString(TEXT("type")), PinType, Error))
				{
					return FAIBridgeResult::Error(Error);
				}
				if (!FBlueprintEditorUtils::AddMemberVariable(Blueprint, VarName, PinType))
				{
					return FAIBridgeResult::Error(TEXT("Could not add the variable (name taken by a function, component or parent property?)."));
				}

				const bool bExposeOnSpawn = Args.GetBool(TEXT("expose_on_spawn"));
				if (Args.GetBool(TEXT("instance_editable")) || bExposeOnSpawn)
				{
					FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(Blueprint, VarName, false);
				}
				if (bExposeOnSpawn)
				{
					FBlueprintEditorUtils::SetBlueprintVariableMetaData(Blueprint, VarName, nullptr, FBlueprintMetadata::MD_ExposeOnSpawn, TEXT("true"));
				}
				const FString Category = Args.GetString(TEXT("category"));
				if (!Category.IsEmpty())
				{
					FBlueprintEditorUtils::SetBlueprintVariableCategory(Blueprint, VarName, nullptr, FText::FromString(Category));
				}
				const FString Tooltip = Args.GetString(TEXT("tooltip"));
				if (!Tooltip.IsEmpty())
				{
					FBlueprintEditorUtils::SetBlueprintVariableMetaData(Blueprint, VarName, nullptr, FBlueprintMetadata::MD_Tooltip, Tooltip);
				}
				if (Args.GetBool(TEXT("replicated")))
				{
					const int32 Index = FBlueprintEditorUtils::FindNewVariableIndex(Blueprint, VarName);
					if (Blueprint->NewVariables.IsValidIndex(Index))
					{
						Blueprint->NewVariables[Index].PropertyFlags |= CPF_Net;
					}
				}
				FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
				TSharedPtr<FJsonObject> Out = Compile(Blueprint);

				// Defaults live on the class default object once the variable exists.
				if (Args.Has(TEXT("default_value")) && Blueprint->GeneratedClass)
				{
					UObject* DefaultObject = Blueprint->GeneratedClass->GetDefaultObject();
					FString SetError;
					TSharedPtr<FJsonValue> NewValue;
					if (AIBridgeReflection::SetPropertyByPath(DefaultObject, VarName.ToString(), Args.GetValue(TEXT("default_value")), SetError, &NewValue))
					{
						Out->SetField(TEXT("default_value"), NewValue);
						FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
					}
					else
					{
						Out->SetStringField(TEXT("default_value_error"), SetError);
					}
				}
				Out->SetStringField(TEXT("variable"), VarName.ToString());
				Out->SetStringField(TEXT("type"), PinTypeToString(PinType));
				return FAIBridgeResult::Success(Out);
			});

		Set.AddTool(TEXT("remove_variable"),
			TEXT("Removes a member variable from a Blueprint (nodes using it are removed too)."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("name"), TEXT("Variable name."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				const FName VarName(*Args.GetString(TEXT("name")));
				if (FBlueprintEditorUtils::FindNewVariableIndex(Blueprint, VarName) == INDEX_NONE)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("No variable %s."), *VarName.ToString()));
				}
				FBlueprintEditorUtils::RemoveMemberVariable(Blueprint, VarName);
				return FAIBridgeResult::Success(Compile(Blueprint));
			}).Destructive();

		Set.AddTool(TEXT("add_component"),
			TEXT("Adds a component to a Blueprint's component tree (e.g. StaticMeshComponent, PointLightComponent, BoxComponent, ProjectileMovementComponent). Set its properties here or later with ObjectTools on the returned template path."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("class"), TEXT("Component class."), true)
				.Str(TEXT("name"), TEXT("Component (variable) name."))
				.Str(TEXT("parent"), TEXT("Component to attach to (a Blueprint component or an inherited one such as CollisionCylinder). Default: the root."))
				.Obj(TEXT("properties"), TEXT("Properties for the component template, e.g. {\"StaticMesh\": \"/Engine/BasicShapes/Cube\", \"RelativeLocation\": [0,0,50]}.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript;
				if (!SCS)
				{
					return FAIBridgeResult::Error(TEXT("This Blueprint has no component tree (only Actor Blueprints do)."));
				}
				UClass* Class = AIBridge::ResolveClass(Args.GetString(TEXT("class")), Error, UActorComponent::StaticClass());
				if (!Class)
				{
					return FAIBridgeResult::Error(Error);
				}
				FString BaseName = Args.GetString(TEXT("name"));
				if (BaseName.IsEmpty())
				{
					BaseName = Class->GetName();
					BaseName.RemoveFromEnd(TEXT("Component"));
				}
				FString UniqueName = BaseName;
				for (int32 Suffix = 1; SCS->FindSCSNode(FName(*UniqueName)) || FBlueprintEditorUtils::FindNewVariableIndex(Blueprint, FName(*UniqueName)) != INDEX_NONE; ++Suffix)
				{
					UniqueName = FString::Printf(TEXT("%s%d"), *BaseName, Suffix);
				}

				AActor* ActorDefault = Blueprint->GeneratedClass ? Cast<AActor>(Blueprint->GeneratedClass->GetDefaultObject()) : nullptr;
				const FString ParentName = Args.GetString(TEXT("parent"));
				USCS_Node* ParentNode = nullptr;
				USceneComponent* NativeParent = nullptr;
				if (!ParentName.IsEmpty())
				{
					ParentNode = SCS->FindSCSNode(FName(*ParentName));
					if (!ParentNode && ActorDefault)
					{
						NativeParent = Cast<USceneComponent>(AIBridge::FindComponent(ActorDefault, ParentName));
					}
					if (!ParentNode && !NativeParent)
					{
						return FAIBridgeResult::Error(FString::Printf(TEXT("Parent component '%s' not found. get_blueprint lists the components."), *ParentName));
					}
				}

				Blueprint->Modify();
				SCS->Modify();
				USCS_Node* Node = SCS->CreateNode(Class, FName(*UniqueName));
				const bool bIsScene = Class->IsChildOf(USceneComponent::StaticClass());
				if (ParentNode)
				{
					ParentNode->AddChildNode(Node);
				}
				else if (NativeParent)
				{
					Node->SetParent(NativeParent);
					SCS->AddNode(Node);
				}
				else if (bIsScene && ActorDefault && ActorDefault->GetRootComponent())
				{
					Node->SetParent(ActorDefault->GetRootComponent());
					SCS->AddNode(Node);
				}
				else if (bIsScene && SCS->GetRootNodes().Num() > 0 && SCS->GetRootNodes()[0]->ComponentTemplate && SCS->GetRootNodes()[0]->ComponentTemplate->IsA<USceneComponent>())
				{
					SCS->GetRootNodes()[0]->AddChildNode(Node);
				}
				else
				{
					SCS->AddNode(Node);
				}

				TArray<FString> Errors;
				if (const TSharedPtr<FJsonObject> Properties = Args.GetJsonObject(TEXT("properties")))
				{
					for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Properties->Values)
					{
						FString SetError;
						if (!AIBridgeReflection::SetPropertyByPath(Node->ComponentTemplate, Pair.Key, Pair.Value, SetError))
						{
							Errors.Add(FString::Printf(TEXT("%s: %s"), *Pair.Key, *SetError));
						}
					}
				}
				FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
				TSharedPtr<FJsonObject> Out = Compile(Blueprint);
				Out->SetStringField(TEXT("component"), Node->GetVariableName().ToString());
				if (Node->ComponentTemplate)
				{
					Out->SetStringField(TEXT("template"), Node->ComponentTemplate->GetPathName());
				}
				if (Errors.Num() > 0)
				{
					Out->SetField(TEXT("property_errors"), AIBridge::StringArrayToJson(Errors));
				}
				return FAIBridgeResult::Success(Out);
			});

		Set.AddTool(TEXT("remove_component"),
			TEXT("Removes a component from a Blueprint's component tree. Its children move up to its parent."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("name"), TEXT("Component name."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript;
				USCS_Node* Node = SCS ? SCS->FindSCSNode(FName(*Args.GetString(TEXT("name")))) : nullptr;
				if (!Node)
				{
					return FAIBridgeResult::Error(TEXT("Component not found in the Blueprint's own component tree (inherited components cannot be removed)."));
				}
				Blueprint->Modify();
				SCS->Modify();
				SCS->RemoveNodeAndPromoteChildren(Node);
				FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
				return FAIBridgeResult::Success(Compile(Blueprint));
			}).Destructive();

		Set.AddTool(TEXT("add_function"),
			TEXT("Adds a function graph with inputs and outputs. Build its body with add_node/connect_pins on the function's graph (its entry node is titled with the function name)."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("name"), TEXT("Function name."), true)
				.ObjArray(TEXT("inputs"), TEXT("Parameters: [{\"name\": \"Damage\", \"type\": \"float\"}]."))
				.ObjArray(TEXT("outputs"), TEXT("Return values: [{\"name\": \"bKilled\", \"type\": \"bool\"}]."))
				.Bool(TEXT("pure"), TEXT("Pure function (no exec pins)."))
				.Str(TEXT("category"), TEXT("Category in the palette.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				const FString Name = Args.GetString(TEXT("name"));
				if (Name.IsEmpty() || FindGraph(Blueprint, Name))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("A graph named '%s' already exists (or no name given)."), *Name));
				}

				struct FParam { FName Name; FEdGraphPinType Type; };
				auto ParseParams = [&Error](const TArray<TSharedPtr<FJsonValue>>& Items, TArray<FParam>& Out) -> bool
				{
					for (const TSharedPtr<FJsonValue>& Item : Items)
					{
						const TSharedPtr<FJsonObject> Obj = Item.IsValid() ? Item->AsObject() : nullptr;
						FString ParamName, ParamType;
						if (!Obj.IsValid() || !Obj->TryGetStringField(TEXT("name"), ParamName) || !Obj->TryGetStringField(TEXT("type"), ParamType))
						{
							Error = TEXT("Each parameter needs a name and a type.");
							return false;
						}
						FParam& Param = Out.AddDefaulted_GetRef();
						Param.Name = FName(*ParamName);
						if (!ParsePinType(ParamType, Param.Type, Error))
						{
							return false;
						}
					}
					return true;
				};
				TArray<FParam> Inputs, Outputs;
				if (!ParseParams(Args.GetArray(TEXT("inputs")), Inputs) || !ParseParams(Args.GetArray(TEXT("outputs")), Outputs))
				{
					return FAIBridgeResult::Error(Error);
				}

				Blueprint->Modify();
				UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(Blueprint, FName(*Name), UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
				FBlueprintEditorUtils::AddFunctionGraph<UClass>(Blueprint, Graph, true, nullptr);

				TArray<UK2Node_FunctionEntry*> Entries;
				Graph->GetNodesOfClass(Entries);
				UK2Node_FunctionEntry* Entry = Entries.Num() > 0 ? Entries[0] : nullptr;
				if (!Entry)
				{
					return FAIBridgeResult::Error(TEXT("The function graph has no entry node."));
				}
				for (const FParam& Input : Inputs)
				{
					Entry->CreateUserDefinedPin(Input.Name, Input.Type, EGPD_Output);
				}
				if (Args.GetBool(TEXT("pure")))
				{
					Entry->AddExtraFlags(FUNC_BlueprintPure);
				}
				const FString Category = Args.GetString(TEXT("category"));
				if (!Category.IsEmpty())
				{
					Entry->MetaData.Category = FText::FromString(Category);
				}
				if (Outputs.Num() > 0)
				{
					UK2Node_FunctionResult* ResultNode = FBlueprintEditorUtils::FindOrCreateFunctionResultNode(Entry);
					if (ResultNode)
					{
						for (const FParam& Output : Outputs)
						{
							ResultNode->CreateUserDefinedPin(Output.Name, Output.Type, EGPD_Input);
						}
						UEdGraphPin* Then = Entry->FindPin(UEdGraphSchema_K2::PN_Then);
						UEdGraphPin* Execute = ResultNode->FindPin(UEdGraphSchema_K2::PN_Execute);
						if (Then && Execute && Then->LinkedTo.Num() == 0)
						{
							Graph->GetSchema()->TryCreateConnection(Then, Execute);
						}
					}
				}
				FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
				TSharedPtr<FJsonObject> Out = Compile(Blueprint);
				Out->SetStringField(TEXT("graph"), Graph->GetName());
				TArray<TSharedPtr<FJsonValue>> Nodes;
				for (UEdGraphNode* Node : Graph->Nodes)
				{
					Nodes.Add(MakeShared<FJsonValueObject>(DescribeNode(Node, true)));
				}
				Out->SetArrayField(TEXT("nodes"), Nodes);
				return FAIBridgeResult::Success(Out);
			});

		Set.AddTool(TEXT("remove_graph"),
			TEXT("Removes a function or macro graph from a Blueprint."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("graph"), TEXT("Function or macro name."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				UEdGraph* Graph = FindGraph(Blueprint, Args.GetString(TEXT("graph")));
				if (!Graph || Graph == FBlueprintEditorUtils::FindEventGraph(Blueprint))
				{
					return FAIBridgeResult::Error(TEXT("Graph not found (the main event graph cannot be removed)."));
				}
				FBlueprintEditorUtils::RemoveGraph(Blueprint, Graph, EGraphRemoveFlags::Recompile);
				return FAIBridgeResult::Success(Compile(Blueprint));
			}).Destructive();

		Set.AddTool(TEXT("add_interface"),
			TEXT("Makes a Blueprint implement an interface (its functions appear as events or functions to implement)."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("interface"), TEXT("Interface class name or Blueprint interface path."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				UClass* Interface = AIBridge::ResolveClass(Args.GetString(TEXT("interface")), Error, UInterface::StaticClass());
				if (!Interface)
				{
					return FAIBridgeResult::Error(Error);
				}
				if (!FBlueprintEditorUtils::ImplementNewInterface(Blueprint, Interface->GetClassPathName()))
				{
					return FAIBridgeResult::Error(TEXT("Could not add the interface (already implemented?)."));
				}
				return FAIBridgeResult::Success(Compile(Blueprint));
			});

		Set.AddTool(TEXT("get_graph"),
			TEXT("Returns the nodes of a graph with ids, titles, positions and pins (name, direction, type, default, links as \"nodeId:pin\")."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("graph"), GraphDesc)
				.Bool(TEXT("include_pins"), TEXT("Include pins. Default true."))
				.StrArray(TEXT("node_ids"), TEXT("Only these nodes.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				UEdGraph* Graph = FindGraph(Blueprint, Args.GetString(TEXT("graph")));
				if (!Graph)
				{
					return FAIBridgeResult::Error(TEXT("Graph not found. get_blueprint lists the graphs."));
				}
				const TArray<FString> OnlyIds = Args.GetStringArray(TEXT("node_ids"));
				const bool bPins = Args.GetBool(TEXT("include_pins"), true);
				TArray<TSharedPtr<FJsonValue>> Nodes;
				for (UEdGraphNode* Node : Graph->Nodes)
				{
					if (!Node)
					{
						continue;
					}
					if (OnlyIds.Num() > 0 && !OnlyIds.Contains(NodeId(Node)) && !OnlyIds.Contains(Node->GetName()))
					{
						continue;
					}
					Nodes.Add(MakeShared<FJsonValueObject>(DescribeNode(Node, bPins)));
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("graph"), Graph->GetName());
				Out->SetNumberField(TEXT("node_count"), Graph->Nodes.Num());
				Out->SetArrayField(TEXT("nodes"), Nodes);
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("add_node"),
			TEXT("Adds a node to a graph and returns it with its pins. node_type: event (event: BeginPlay, Tick, ActorBeginOverlap, Hit, AnyDamage, or any BlueprintImplementableEvent), custom_event (name, inputs), component_event (component, delegate e.g. OnComponentBeginOverlap), function_call (function, optional class; \"Class.Function\" also works), variable_get / variable_set (variable), branch, sequence, cast (class), self, spawn_actor (class), macro (macro: ForEachLoop, ForLoop, WhileLoop, DoOnce, Gate, FlipFlop, IsValid...), make_struct / break_struct (struct), comment (comment, width, height), reroute, node_class (node_class, properties) for any other node."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("graph"), GraphDesc)
				.Enum(TEXT("node_type"), { TEXT("event"), TEXT("custom_event"), TEXT("component_event"), TEXT("function_call"), TEXT("variable_get"), TEXT("variable_set"), TEXT("branch"), TEXT("sequence"), TEXT("cast"), TEXT("self"), TEXT("spawn_actor"), TEXT("macro"), TEXT("make_struct"), TEXT("break_struct"), TEXT("comment"), TEXT("reroute"), TEXT("node_class") }, TEXT("Kind of node."), true)
				.Num(TEXT("x"), TEXT("Graph X position."))
				.Num(TEXT("y"), TEXT("Graph Y position."))
				.Str(TEXT("event"), TEXT("For event."))
				.Str(TEXT("name"), TEXT("For custom_event."))
				.ObjArray(TEXT("inputs"), TEXT("For custom_event: [{\"name\":..., \"type\":...}]."))
				.Str(TEXT("component"), TEXT("For component_event."))
				.Str(TEXT("delegate"), TEXT("For component_event."))
				.Str(TEXT("function"), TEXT("For function_call."))
				.Str(TEXT("class"), TEXT("For function_call (owning class), cast and spawn_actor."))
				.Str(TEXT("variable"), TEXT("For variable_get / variable_set."))
				.Str(TEXT("macro"), TEXT("For macro."))
				.Str(TEXT("struct"), TEXT("For make_struct / break_struct."))
				.Str(TEXT("comment"), TEXT("For comment."))
				.Num(TEXT("width"), TEXT("For comment."))
				.Num(TEXT("height"), TEXT("For comment."))
				.Str(TEXT("node_class"), TEXT("For node_class: an EdGraphNode class such as K2Node_SwitchEnum."))
				.Obj(TEXT("properties"), TEXT("For node_class: properties set before the pins are created.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				UEdGraph* Graph = FindGraph(Blueprint, Args.GetString(TEXT("graph")));
				if (!Graph)
				{
					return FAIBridgeResult::Error(TEXT("Graph not found. get_blueprint lists the graphs."));
				}
				const FString NodeType = Args.GetString(TEXT("node_type")).ToLower();
				const int32 X = static_cast<int32>(Args.GetNumber(TEXT("x"), 0.0));
				const int32 Y = static_cast<int32>(Args.GetNumber(TEXT("y"), 0.0));
				bool bStructural = false;
				UEdGraphNode* NewNode = nullptr;

				Blueprint->Modify();
				Graph->Modify();

				if (NodeType == TEXT("function_call"))
				{
					UFunction* Function = FindCallableFunction(Blueprint, Args.GetString(TEXT("function")), Args.GetString(TEXT("class")), Error);
					if (!Function)
					{
						return FAIBridgeResult::Error(Error);
					}
					FGraphNodeCreator<UK2Node_CallFunction> Creator(*Graph);
					UK2Node_CallFunction* Node = Creator.CreateNode(false);
					Node->SetFromFunction(Function);
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					NewNode = Node;
				}
				else if (NodeType == TEXT("event"))
				{
					UFunction* Function = FindEventFunction(Blueprint, Args.GetString(TEXT("event")));
					if (!Function)
					{
						return FAIBridgeResult::Error(FString::Printf(TEXT("No overridable event '%s' on %s. For your own events use custom_event; for component events use component_event."), *Args.GetString(TEXT("event")), Blueprint->ParentClass ? *Blueprint->ParentClass->GetName() : TEXT("the parent")));
					}
					if (UK2Node_Event* Existing = FBlueprintEditorUtils::FindOverrideForFunction(Blueprint, Function->GetOwnerClass(), Function->GetFName()))
					{
						TSharedPtr<FJsonObject> Out = DescribeNode(Existing, true);
						Out->SetStringField(TEXT("note"), TEXT("This event already exists in the Blueprint; returning the existing node."));
						return FAIBridgeResult::Success(Out);
					}
					FGraphNodeCreator<UK2Node_Event> Creator(*Graph);
					UK2Node_Event* Node = Creator.CreateNode(false);
					Node->EventReference.SetExternalMember(Function->GetFName(), Function->GetOwnerClass());
					Node->bOverrideFunction = true;
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					NewNode = Node;
				}
				else if (NodeType == TEXT("custom_event"))
				{
					const FString Name = Args.GetString(TEXT("name"));
					if (Name.IsEmpty())
					{
						return FAIBridgeResult::Error(TEXT("custom_event needs a name."));
					}
					TArray<TPair<FName, FEdGraphPinType>> Inputs;
					for (const TSharedPtr<FJsonValue>& Item : Args.GetArray(TEXT("inputs")))
					{
						const TSharedPtr<FJsonObject> Obj = Item.IsValid() ? Item->AsObject() : nullptr;
						FString ParamName, ParamType;
						FEdGraphPinType PinType;
						if (!Obj.IsValid() || !Obj->TryGetStringField(TEXT("name"), ParamName) || !Obj->TryGetStringField(TEXT("type"), ParamType) || !ParsePinType(ParamType, PinType, Error))
						{
							return FAIBridgeResult::Error(Error.IsEmpty() ? TEXT("Each input needs a name and a type.") : Error);
						}
						Inputs.Emplace(FName(*ParamName), PinType);
					}
					FGraphNodeCreator<UK2Node_CustomEvent> Creator(*Graph);
					UK2Node_CustomEvent* Node = Creator.CreateNode(false);
					Node->CustomFunctionName = FName(*Name);
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					for (const TPair<FName, FEdGraphPinType>& Input : Inputs)
					{
						Node->CreateUserDefinedPin(Input.Key, Input.Value, EGPD_Output);
					}
					NewNode = Node;
					bStructural = true;
				}
				else if (NodeType == TEXT("component_event"))
				{
					UClass* SearchClass = GetCompiledClass(Blueprint);
					FObjectProperty* ComponentProperty = SearchClass ? FindFProperty<FObjectProperty>(SearchClass, FName(*Args.GetString(TEXT("component")))) : nullptr;
					if (!ComponentProperty)
					{
						return FAIBridgeResult::Error(TEXT("Component not found on the Blueprint (compile it after adding components)."));
					}
					FMulticastDelegateProperty* Delegate = FindFProperty<FMulticastDelegateProperty>(ComponentProperty->PropertyClass, FName(*Args.GetString(TEXT("delegate"))));
					if (!Delegate)
					{
						TArray<FString> Names;
						for (TFieldIterator<FMulticastDelegateProperty> It(ComponentProperty->PropertyClass); It; ++It)
						{
							Names.Add(It->GetName());
						}
						return FAIBridgeResult::Error(FString::Printf(TEXT("Unknown delegate. %s has: %s"), *ComponentProperty->PropertyClass->GetName(), *FString::Join(Names, TEXT(", "))));
					}
					FGraphNodeCreator<UK2Node_ComponentBoundEvent> Creator(*Graph);
					UK2Node_ComponentBoundEvent* Node = Creator.CreateNode(false);
					Node->InitializeComponentBoundEventParams(ComponentProperty, Delegate);
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					NewNode = Node;
					bStructural = true;
				}
				else if (NodeType == TEXT("variable_get") || NodeType == TEXT("variable_set"))
				{
					const FName Variable(*Args.GetString(TEXT("variable")));
					UClass* OwnerClass = nullptr;
					const FString ClassName = Args.GetString(TEXT("class"));
					if (!ClassName.IsEmpty())
					{
						OwnerClass = AIBridge::ResolveClass(ClassName, Error);
						if (!OwnerClass)
						{
							return FAIBridgeResult::Error(Error);
						}
					}
					UClass* SearchClass = OwnerClass ? OwnerClass : GetCompiledClass(Blueprint);
					if (!SearchClass || !FindFProperty<FProperty>(SearchClass, Variable))
					{
						return FAIBridgeResult::Error(FString::Printf(TEXT("Variable %s not found. Add it with add_variable first (and compile)."), *Variable.ToString()));
					}
					if (NodeType == TEXT("variable_get"))
					{
						FGraphNodeCreator<UK2Node_VariableGet> Creator(*Graph);
						UK2Node_VariableGet* Node = Creator.CreateNode(false);
						if (OwnerClass)
						{
							Node->VariableReference.SetExternalMember(Variable, OwnerClass);
						}
						else
						{
							Node->VariableReference.SetSelfMember(Variable);
						}
						Node->NodePosX = X;
						Node->NodePosY = Y;
						Creator.Finalize();
						NewNode = Node;
					}
					else
					{
						FGraphNodeCreator<UK2Node_VariableSet> Creator(*Graph);
						UK2Node_VariableSet* Node = Creator.CreateNode(false);
						if (OwnerClass)
						{
							Node->VariableReference.SetExternalMember(Variable, OwnerClass);
						}
						else
						{
							Node->VariableReference.SetSelfMember(Variable);
						}
						Node->NodePosX = X;
						Node->NodePosY = Y;
						Creator.Finalize();
						NewNode = Node;
					}
				}
				else if (NodeType == TEXT("branch"))
				{
					FGraphNodeCreator<UK2Node_IfThenElse> Creator(*Graph);
					UK2Node_IfThenElse* Node = Creator.CreateNode(false);
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					NewNode = Node;
				}
				else if (NodeType == TEXT("sequence"))
				{
					FGraphNodeCreator<UK2Node_ExecutionSequence> Creator(*Graph);
					UK2Node_ExecutionSequence* Node = Creator.CreateNode(false);
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					NewNode = Node;
				}
				else if (NodeType == TEXT("cast"))
				{
					UClass* Target = AIBridge::ResolveClass(Args.GetString(TEXT("class")), Error);
					if (!Target)
					{
						return FAIBridgeResult::Error(Error);
					}
					FGraphNodeCreator<UK2Node_DynamicCast> Creator(*Graph);
					UK2Node_DynamicCast* Node = Creator.CreateNode(false);
					Node->TargetType = Target;
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					NewNode = Node;
				}
				else if (NodeType == TEXT("self"))
				{
					FGraphNodeCreator<UK2Node_Self> Creator(*Graph);
					UK2Node_Self* Node = Creator.CreateNode(false);
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					NewNode = Node;
				}
				else if (NodeType == TEXT("spawn_actor"))
				{
					UClass* ActorClass = nullptr;
					const FString ClassName = Args.GetString(TEXT("class"));
					if (!ClassName.IsEmpty())
					{
						ActorClass = AIBridge::ResolveClass(ClassName, Error, AActor::StaticClass());
						if (!ActorClass)
						{
							return FAIBridgeResult::Error(Error);
						}
					}
					FGraphNodeCreator<UK2Node_SpawnActorFromClass> Creator(*Graph);
					UK2Node_SpawnActorFromClass* Node = Creator.CreateNode(false);
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					if (ActorClass)
					{
						if (UEdGraphPin* ClassPin = Node->GetClassPin())
						{
							Graph->GetSchema()->TrySetDefaultObject(*ClassPin, ActorClass);
						}
					}
					NewNode = Node;
				}
				else if (NodeType == TEXT("macro"))
				{
					UEdGraph* MacroGraph = FindStandardMacro(Args.GetString(TEXT("macro")));
					if (!MacroGraph)
					{
						return FAIBridgeResult::Error(TEXT("Macro not found. Standard macros include ForEachLoop, ForEachLoopWithBreak, ForLoop, ForLoopWithBreak, WhileLoop, DoOnce, DoN, Gate, MultiGate, FlipFlop, IsValid."));
					}
					FGraphNodeCreator<UK2Node_MacroInstance> Creator(*Graph);
					UK2Node_MacroInstance* Node = Creator.CreateNode(false);
					Node->SetMacroGraph(MacroGraph);
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					NewNode = Node;
				}
				else if (NodeType == TEXT("make_struct") || NodeType == TEXT("break_struct"))
				{
					UScriptStruct* Struct = AIBridge::ResolveStruct(Args.GetString(TEXT("struct")));
					if (!Struct)
					{
						return FAIBridgeResult::Error(TEXT("Struct not found."));
					}
					if (NodeType == TEXT("make_struct"))
					{
						FGraphNodeCreator<UK2Node_MakeStruct> Creator(*Graph);
						UK2Node_MakeStruct* Node = Creator.CreateNode(false);
						Node->StructType = Struct;
						Node->NodePosX = X;
						Node->NodePosY = Y;
						Creator.Finalize();
						NewNode = Node;
					}
					else
					{
						FGraphNodeCreator<UK2Node_BreakStruct> Creator(*Graph);
						UK2Node_BreakStruct* Node = Creator.CreateNode(false);
						Node->StructType = Struct;
						Node->NodePosX = X;
						Node->NodePosY = Y;
						Creator.Finalize();
						NewNode = Node;
					}
				}
				else if (NodeType == TEXT("comment"))
				{
					FGraphNodeCreator<UEdGraphNode_Comment> Creator(*Graph);
					UEdGraphNode_Comment* Node = Creator.CreateNode(false);
					Node->NodeComment = Args.GetString(TEXT("comment"), TEXT("Comment"));
					Node->NodeWidth = FMath::Max(64, static_cast<int32>(Args.GetNumber(TEXT("width"), 400.0)));
					Node->NodeHeight = FMath::Max(64, static_cast<int32>(Args.GetNumber(TEXT("height"), 200.0)));
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					NewNode = Node;
				}
				else if (NodeType == TEXT("reroute"))
				{
					FGraphNodeCreator<UK2Node_Knot> Creator(*Graph);
					UK2Node_Knot* Node = Creator.CreateNode(false);
					Node->NodePosX = X;
					Node->NodePosY = Y;
					Creator.Finalize();
					NewNode = Node;
				}
				else if (NodeType == TEXT("node_class"))
				{
					UClass* NodeClass = AIBridge::ResolveClass(Args.GetString(TEXT("node_class")), Error, UEdGraphNode::StaticClass());
					if (!NodeClass)
					{
						return FAIBridgeResult::Error(Error);
					}
					UEdGraphNode* Node = NewObject<UEdGraphNode>(Graph, NodeClass, NAME_None, RF_Transactional);
					TArray<FString> Errors;
					if (const TSharedPtr<FJsonObject> Properties = Args.GetJsonObject(TEXT("properties")))
					{
						for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Properties->Values)
						{
							AIBridgeReflection::FPropertyTarget Target;
							FString SetError;
							if (AIBridgeReflection::ResolvePropertyPath(Node, Pair.Key, Target, SetError) && AIBridgeReflection::JsonToValue(Pair.Value, Target.Property, Target.ValuePtr, Node, SetError))
							{
								continue;
							}
							Errors.Add(FString::Printf(TEXT("%s: %s"), *Pair.Key, *SetError));
						}
					}
					Graph->AddNode(Node, false, false);
					Node->CreateNewGuid();
					Node->PostPlacedNewNode();
					Node->AllocateDefaultPins();
					Node->NodePosX = X;
					Node->NodePosY = Y;
					NewNode = Node;
					bStructural = true;
					if (Errors.Num() > 0)
					{
						UE_LOG(LogAIBridge, Warning, TEXT("add_node property errors: %s"), *FString::Join(Errors, TEXT("; ")));
					}
				}
				else
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Unknown node_type '%s'."), *NodeType));
				}

				if (bStructural)
				{
					FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
				}
				else
				{
					FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
				}
				TSharedPtr<FJsonObject> Out = DescribeNode(NewNode, true);
				Out->SetStringField(TEXT("graph"), Graph->GetName());
				return FAIBridgeResult::Success(Out);
			});

		Set.AddTool(TEXT("connect_pins"),
			TEXT("Connects pins between nodes. Give one connection with from_node/from_pin/to_node/to_pin, or several in connections. Pins are matched by name or display name; exec pins also answer to exec/then, branch outputs to true/false, return values to return, targets to self."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("graph"), GraphDesc)
				.Str(TEXT("from_node"), TEXT("Source node id or name."))
				.Str(TEXT("from_pin"), TEXT("Source (usually output) pin."))
				.Str(TEXT("to_node"), TEXT("Target node id or name."))
				.Str(TEXT("to_pin"), TEXT("Target (usually input) pin."))
				.ObjArray(TEXT("connections"), TEXT("Several connections: [{\"from_node\":..,\"from_pin\":..,\"to_node\":..,\"to_pin\":..}].")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				UEdGraph* Graph = FindGraph(Blueprint, Args.GetString(TEXT("graph")));
				if (!Graph)
				{
					return FAIBridgeResult::Error(TEXT("Graph not found."));
				}
				TArray<TSharedPtr<FJsonObject>> Connections;
				for (const TSharedPtr<FJsonValue>& Item : Args.GetArray(TEXT("connections")))
				{
					if (Item.IsValid() && Item->Type == EJson::Object)
					{
						Connections.Add(Item->AsObject());
					}
				}
				if (Args.Has(TEXT("from_node")))
				{
					Connections.Add(Args.GetObject());
				}
				if (Connections.Num() == 0)
				{
					return FAIBridgeResult::Error(TEXT("No connection given."));
				}

				const UEdGraphSchema* Schema = Graph->GetSchema();
				Graph->Modify();
				TArray<FString> Done, Failed;
				for (const TSharedPtr<FJsonObject>& Connection : Connections)
				{
					const FAIBridgeArgs C(Connection);
					const FString Label = FString::Printf(TEXT("%s.%s -> %s.%s"), *C.GetString(TEXT("from_node")), *C.GetString(TEXT("from_pin")), *C.GetString(TEXT("to_node")), *C.GetString(TEXT("to_pin")));
					UEdGraphNode* FromNode = FindNode(Graph, C.GetString(TEXT("from_node")));
					UEdGraphNode* ToNode = FindNode(Graph, C.GetString(TEXT("to_node")));
					if (!FromNode || !ToNode)
					{
						Failed.Add(Label + TEXT(": node not found"));
						continue;
					}
					UEdGraphPin* FromPin = FindPin(FromNode, C.GetString(TEXT("from_pin")), EGPD_Output);
					UEdGraphPin* ToPin = FindPin(ToNode, C.GetString(TEXT("to_pin")), EGPD_Input);
					if (!FromPin || !ToPin)
					{
						Failed.Add(Label + TEXT(": pin not found (get_graph lists pin names)"));
						continue;
					}
					const FPinConnectionResponse Response = Schema->CanCreateConnection(FromPin, ToPin);
					if (Response.Response == CONNECT_RESPONSE_DISALLOW)
					{
						Failed.Add(Label + TEXT(": ") + Response.Message.ToString());
						continue;
					}
					if (!Schema->TryCreateConnection(FromPin, ToPin))
					{
						Failed.Add(Label + TEXT(": connection refused"));
						continue;
					}
					Done.Add(Label);
				}
				FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetField(TEXT("connected"), AIBridge::StringArrayToJson(Done));
				if (Failed.Num() > 0)
				{
					Out->SetField(TEXT("failed"), AIBridge::StringArrayToJson(Failed));
				}
				FAIBridgeResult Result = FAIBridgeResult::Success(Out);
				Result.bIsError = Done.Num() == 0;
				return Result;
			});

		Set.AddTool(TEXT("disconnect_pins"),
			TEXT("Breaks the links of a pin, or one specific link if other_node/other_pin are given."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("graph"), GraphDesc)
				.Str(TEXT("node"), TEXT("Node id or name."), true)
				.Str(TEXT("pin"), TEXT("Pin name."), true)
				.Str(TEXT("other_node"), TEXT("Node on the other end."))
				.Str(TEXT("other_pin"), TEXT("Pin on the other end.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				UEdGraph* Graph = FindGraph(Blueprint, Args.GetString(TEXT("graph")));
				UEdGraphNode* Node = FindNode(Graph, Args.GetString(TEXT("node")));
				UEdGraphPin* Pin = FindPin(Node, Args.GetString(TEXT("pin")), EGPD_Output);
				if (!Pin)
				{
					return FAIBridgeResult::Error(TEXT("Node or pin not found."));
				}
				const UEdGraphSchema* Schema = Graph->GetSchema();
				Graph->Modify();
				if (Args.Has(TEXT("other_node")))
				{
					UEdGraphPin* Other = FindPin(FindNode(Graph, Args.GetString(TEXT("other_node"))), Args.GetString(TEXT("other_pin")), EGPD_Input);
					if (!Other)
					{
						return FAIBridgeResult::Error(TEXT("Other node or pin not found."));
					}
					Schema->BreakSinglePinLink(Pin, Other);
				}
				else
				{
					Schema->BreakPinLinks(*Pin, true);
				}
				FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
				return FAIBridgeResult::Message(TEXT("Disconnected."));
			});

		Set.AddTool(TEXT("set_pin_default"),
			TEXT("Sets the default value of an unconnected input pin. Objects and classes take paths or names; vectors take [x, y, z]; colors [r, g, b, a]."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("graph"), GraphDesc)
				.Str(TEXT("node"), TEXT("Node id or name."), true)
				.Str(TEXT("pin"), TEXT("Input pin name."), true)
				.Any(TEXT("value"), TEXT("The value."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				UEdGraph* Graph = FindGraph(Blueprint, Args.GetString(TEXT("graph")));
				UEdGraphNode* Node = FindNode(Graph, Args.GetString(TEXT("node")));
				UEdGraphPin* Pin = FindPin(Node, Args.GetString(TEXT("pin")), EGPD_Input);
				if (!Pin)
				{
					return FAIBridgeResult::Error(TEXT("Node or pin not found."));
				}
				const UEdGraphSchema_K2* Schema = Cast<const UEdGraphSchema_K2>(Graph->GetSchema());
				if (!Schema)
				{
					return FAIBridgeResult::Error(TEXT("Not a Blueprint graph."));
				}
				Graph->Modify();
				Node->Modify();
				const TSharedPtr<FJsonValue> Value = Args.GetValue(TEXT("value"));
				const FName Category = Pin->PinType.PinCategory;
				if (Category == UEdGraphSchema_K2::PC_Object || Category == UEdGraphSchema_K2::PC_Class || Category == UEdGraphSchema_K2::PC_SoftObject || Category == UEdGraphSchema_K2::PC_SoftClass || Category == UEdGraphSchema_K2::PC_Interface)
				{
					const FString Ref = Value.IsValid() ? Value->AsString() : FString();
					UObject* Object = nullptr;
					if (!Ref.IsEmpty() && !Ref.Equals(TEXT("None"), ESearchCase::IgnoreCase))
					{
						if (Category == UEdGraphSchema_K2::PC_Class || Category == UEdGraphSchema_K2::PC_SoftClass)
						{
							Object = AIBridge::ResolveClass(Ref, Error);
						}
						else
						{
							Object = AIBridge::ResolveObject(Ref, nullptr, Error);
						}
						if (!Object)
						{
							return FAIBridgeResult::Error(Error);
						}
					}
					Schema->TrySetDefaultObject(*Pin, Object);
				}
				else if (Category == UEdGraphSchema_K2::PC_Text)
				{
					Schema->TrySetDefaultText(*Pin, FText::FromString(Value.IsValid() ? Value->AsString() : FString()));
				}
				else
				{
					Schema->TrySetDefaultValue(*Pin, JsonToPinDefault(Value, Pin->PinType));
				}
				const FString Invalid = Schema->IsPinDefaultValid(Pin, Pin->DefaultValue, Pin->DefaultObject, Pin->DefaultTextValue);
				FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("pin"), Pin->PinName.ToString());
				Out->SetStringField(TEXT("default"), Pin->DefaultObject ? Pin->DefaultObject->GetPathName() : (Pin->DefaultTextValue.IsEmpty() ? Pin->DefaultValue : Pin->DefaultTextValue.ToString()));
				if (!Invalid.IsEmpty())
				{
					Out->SetStringField(TEXT("problem"), Invalid);
				}
				FAIBridgeResult Result = FAIBridgeResult::Success(Out);
				Result.bIsError = !Invalid.IsEmpty();
				return Result;
			});

		Set.AddTool(TEXT("remove_node"),
			TEXT("Removes nodes from a graph."),
			FAIBridgeSchema()
				.Str(TEXT("blueprint"), BlueprintDesc, true)
				.Str(TEXT("graph"), GraphDesc)
				.StrArray(TEXT("nodes"), TEXT("Node ids or names."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UBlueprint* Blueprint = LoadBlueprint(Args.GetString(TEXT("blueprint")), Error);
				if (!Blueprint)
				{
					return FAIBridgeResult::Error(Error);
				}
				UEdGraph* Graph = FindGraph(Blueprint, Args.GetString(TEXT("graph")));
				if (!Graph)
				{
					return FAIBridgeResult::Error(TEXT("Graph not found."));
				}
				int32 Removed = 0;
				TArray<FString> Missing;
				for (const FString& Ref : Args.GetStringArray(TEXT("nodes")))
				{
					if (UEdGraphNode* Node = FindNode(Graph, Ref))
					{
						if (!Node->CanUserDeleteNode())
						{
							Missing.Add(Ref + TEXT(" (cannot be deleted)"));
							continue;
						}
						FBlueprintEditorUtils::RemoveNode(Blueprint, Node, true);
						++Removed;
					}
					else
					{
						Missing.Add(Ref);
					}
				}
				FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
				FString Message = FString::Printf(TEXT("Removed %d node(s)."), Removed);
				if (Missing.Num() > 0)
				{
					Message += TEXT(" Not removed: ") + FString::Join(Missing, TEXT(", "));
				}
				FAIBridgeResult Result = FAIBridgeResult::Message(Message);
				Result.bIsError = Removed == 0;
				return Result;
			}).Destructive();

		return Set;
	}
}

namespace AIBridgeTools
{
	void RegisterBlueprintTools(FAIBridgeToolRegistry& Registry)
	{
		Registry.RegisterToolset(AIBridgeBlueprintToolsPrivate::MakeBlueprintToolset());
	}
}
