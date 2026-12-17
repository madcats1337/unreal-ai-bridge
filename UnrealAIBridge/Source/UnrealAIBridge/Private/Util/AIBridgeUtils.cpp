#include "Util/AIBridgeUtils.h"

#include "AIBridgeSettings.h"
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Components/ActorComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Editor.h"
#include "EditorSubsystem.h"
#include "Engine/Blueprint.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/WorldSettings.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Policies/PrettyJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Subsystems/EngineSubsystem.h"
#include "Subsystems/WorldSubsystem.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

namespace AIBridgeUtilsPrivate
{
	static IAssetRegistry& GetAssetRegistry()
	{
		return FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	}

	/** Finds an asset under /Game by its short name (e.g. "BP_Door"). */
	static UObject* FindAssetByShortName(const FString& Name, UClass* ClassFilter)
	{
		if (Name.IsEmpty() || Name.Contains(TEXT("/")))
		{
			return nullptr;
		}
		FARFilter Filter;
		Filter.PackagePaths.Add(FName(TEXT("/Game")));
		Filter.bRecursivePaths = true;
		if (ClassFilter)
		{
			Filter.ClassPaths.Add(ClassFilter->GetClassPathName());
			Filter.bRecursiveClasses = true;
		}
		TArray<FAssetData> Assets;
		GetAssetRegistry().GetAssets(Filter, Assets);
		for (const FAssetData& Asset : Assets)
		{
			if (Asset.AssetName.ToString().Equals(Name, ESearchCase::IgnoreCase))
			{
				return Asset.GetAsset();
			}
		}
		return nullptr;
	}

	static FString StripExportTextWrapper(const FString& In)
	{
		// StaticMesh'/Game/A/B.B'  ->  /Game/A/B.B
		FString Path = In.TrimStartAndEnd();
		int32 Quote = INDEX_NONE;
		if (Path.EndsWith(TEXT("'")) && Path.FindChar(TEXT('\''), Quote) && Quote < Path.Len() - 1)
		{
			Path = Path.Mid(Quote + 1, Path.Len() - Quote - 2);
		}
		if (Path.StartsWith(TEXT("\"")) && Path.EndsWith(TEXT("\"")) && Path.Len() >= 2)
		{
			Path = Path.Mid(1, Path.Len() - 2);
		}
		return Path;
	}

	static FString MobilityToString(EComponentMobility::Type Mobility)
	{
		switch (Mobility)
		{
		case EComponentMobility::Static: return TEXT("Static");
		case EComponentMobility::Stationary: return TEXT("Stationary");
		case EComponentMobility::Movable: return TEXT("Movable");
		default: return TEXT("Unknown");
		}
	}
}

namespace AIBridge
{
	UWorld* GetEditorWorld()
	{
		return GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
	}

	UWorld* GetPIEWorld()
	{
		return (GEditor && GEditor->PlayWorld) ? GEditor->PlayWorld.Get() : nullptr;
	}

	UWorld* GetWorld(const FString& Which, FString& OutError)
	{
		const FString W = Which.TrimStartAndEnd().ToLower();
		if (W.IsEmpty() || W == TEXT("editor") || W == TEXT("level"))
		{
			UWorld* World = GetEditorWorld();
			if (!World)
			{
				OutError = TEXT("No editor world is loaded.");
			}
			return World;
		}
		if (W == TEXT("pie") || W == TEXT("game") || W == TEXT("play") || W == TEXT("playing"))
		{
			UWorld* World = GetPIEWorld();
			if (!World)
			{
				OutError = TEXT("Play-In-Editor is not running. Start it with PlayTools.start_play.");
			}
			return World;
		}
		OutError = FString::Printf(TEXT("Unknown world '%s'. Use \"editor\" or \"pie\"."), *Which);
		return nullptr;
	}

	FString GetActorLabelOrName(const AActor* Actor)
	{
		if (!Actor)
		{
			return FString();
		}
		const FString Label = Actor->GetActorLabel();
		return Label.IsEmpty() ? Actor->GetName() : Label;
	}

	AActor* FindActor(UWorld* World, const FString& InRef)
	{
		const FString Ref = AIBridgeUtilsPrivate::StripExportTextWrapper(InRef);
		if (!World || Ref.IsEmpty())
		{
			return nullptr;
		}

		if (Ref.StartsWith(TEXT("/")) || Ref.Contains(TEXT(":")))
		{
			if (AActor* ByPath = FindObject<AActor>(nullptr, *Ref))
			{
				return ByPath;
			}
		}

		AActor* ByLabelInsensitive = nullptr;
		AActor* ByName = nullptr;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			AActor* Actor = *It;
			if (!IsValid(Actor))
			{
				continue;
			}
			const FString Label = Actor->GetActorLabel();
			if (Label.Equals(Ref, ESearchCase::CaseSensitive))
			{
				return Actor;
			}
			if (!ByLabelInsensitive && Label.Equals(Ref, ESearchCase::IgnoreCase))
			{
				ByLabelInsensitive = Actor;
			}
			if (!ByName && Actor->GetName().Equals(Ref, ESearchCase::IgnoreCase))
			{
				ByName = Actor;
			}
		}
		return ByLabelInsensitive ? ByLabelInsensitive : ByName;
	}

	bool FindActors(UWorld* World, const TArray<FString>& Refs, TArray<AActor*>& OutActors, FString& OutError)
	{
		if (!World)
		{
			OutError = TEXT("No world.");
			return false;
		}
		TArray<FString> Missing;
		for (const FString& Ref : Refs)
		{
			if (AActor* Actor = FindActor(World, Ref))
			{
				OutActors.AddUnique(Actor);
			}
			else
			{
				Missing.Add(Ref);
			}
		}
		if (Missing.Num() > 0)
		{
			OutError = FString::Printf(TEXT("Actor(s) not found: %s. ActorTools.list_actors shows the labels in the level."), *FString::Join(Missing, TEXT(", ")));
			return false;
		}
		if (OutActors.Num() == 0)
		{
			OutError = TEXT("No actors given.");
			return false;
		}
		return true;
	}

	UActorComponent* FindComponent(AActor* Actor, const FString& Name)
	{
		if (!Actor || Name.IsEmpty())
		{
			return nullptr;
		}
		TInlineComponentArray<UActorComponent*> Components(Actor);
		for (UActorComponent* Component : Components)
		{
			if (Component && Component->GetName().Equals(Name, ESearchCase::IgnoreCase))
			{
				return Component;
			}
		}
		for (UActorComponent* Component : Components)
		{
			if (Component && Component->GetClass()->GetName().Equals(Name, ESearchCase::IgnoreCase))
			{
				return Component;
			}
		}
		return nullptr;
	}

	FString NormalizeObjectPath(const FString& InPath)
	{
		const FString Path = AIBridgeUtilsPrivate::StripExportTextWrapper(InPath);
		if (Path.StartsWith(TEXT("/")) && !Path.Contains(TEXT(".")))
		{
			int32 Slash = INDEX_NONE;
			if (Path.FindLastChar(TEXT('/'), Slash) && Slash < Path.Len() - 1)
			{
				return Path + TEXT(".") + Path.Mid(Slash + 1);
			}
		}
		return Path;
	}

	FString ToPackageName(const FString& AssetPath)
	{
		FString Path = NormalizeObjectPath(AssetPath);
		int32 Dot = INDEX_NONE;
		if (Path.FindChar(TEXT('.'), Dot))
		{
			Path.LeftInline(Dot);
		}
		return Path;
	}

	bool SplitAssetPath(const FString& AssetPath, FString& OutFolder, FString& OutName)
	{
		const FString Package = ToPackageName(AssetPath);
		int32 Slash = INDEX_NONE;
		if (!Package.StartsWith(TEXT("/")) || !Package.FindLastChar(TEXT('/'), Slash) || Slash <= 0)
		{
			return false;
		}
		OutFolder = Package.Left(Slash);
		OutName = Package.Mid(Slash + 1);
		return !OutFolder.IsEmpty() && !OutName.IsEmpty();
	}

	UObject* LoadAssetByPath(const FString& Path)
	{
		const FString Normalized = NormalizeObjectPath(Path);
		if (!Normalized.StartsWith(TEXT("/")))
		{
			return nullptr;
		}
		if (UObject* Found = StaticFindObject(UObject::StaticClass(), nullptr, *Normalized))
		{
			return Found;
		}
		const FString Package = ToPackageName(Normalized);
		if (!FPackageName::IsValidLongPackageName(Package) || !FPackageName::DoesPackageExist(Package))
		{
			return nullptr;
		}
		return StaticLoadObject(UObject::StaticClass(), nullptr, *Normalized, nullptr, LOAD_NoWarn | LOAD_Quiet);
	}

	UObject* ResolveObject(const FString& InRef, UWorld* World, FString& OutError)
	{
		const FString Ref = AIBridgeUtilsPrivate::StripExportTextWrapper(InRef);
		if (Ref.IsEmpty())
		{
			OutError = TEXT("Empty object reference.");
			return nullptr;
		}

		UWorld* EffectiveWorld = World ? World : GetEditorWorld();

		if (EffectiveWorld)
		{
			if (Ref.Equals(TEXT("WorldSettings"), ESearchCase::IgnoreCase))
			{
				return EffectiveWorld->GetWorldSettings();
			}
			if (Ref.Equals(TEXT("World"), ESearchCase::IgnoreCase))
			{
				return EffectiveWorld;
			}
			if (AActor* Actor = FindActor(EffectiveWorld, Ref))
			{
				return Actor;
			}
		}

		if (Ref.StartsWith(TEXT("/")))
		{
			const FString Normalized = NormalizeObjectPath(Ref);
			if (UObject* Found = StaticFindObject(UObject::StaticClass(), nullptr, *Normalized))
			{
				return Found;
			}
			if (UObject* Loaded = LoadAssetByPath(Normalized))
			{
				return Loaded;
			}
			if (UObject* Loaded = StaticLoadObject(UObject::StaticClass(), nullptr, *Normalized, nullptr, LOAD_NoWarn | LOAD_Quiet))
			{
				return Loaded;
			}
		}

		// "ActorLabel.ComponentName"
		int32 Dot = INDEX_NONE;
		if (EffectiveWorld && !Ref.StartsWith(TEXT("/")) && Ref.FindLastChar(TEXT('.'), Dot) && Dot > 0)
		{
			if (AActor* Actor = FindActor(EffectiveWorld, Ref.Left(Dot)))
			{
				if (UActorComponent* Component = FindComponent(Actor, Ref.Mid(Dot + 1)))
				{
					return Component;
				}
			}
		}

		// Class name: subsystem instance, or the class default object.
		FString ClassError;
		if (UClass* Class = ResolveClass(Ref, ClassError))
		{
			if (GEditor && Class->IsChildOf(UEditorSubsystem::StaticClass()))
			{
				if (UEditorSubsystem* Subsystem = GEditor->GetEditorSubsystemBase(Class))
				{
					return Subsystem;
				}
			}
			if (GEngine && Class->IsChildOf(UEngineSubsystem::StaticClass()))
			{
				if (UEngineSubsystem* Subsystem = GEngine->GetEngineSubsystemBase(Class))
				{
					return Subsystem;
				}
			}
			if (EffectiveWorld && Class->IsChildOf(UWorldSubsystem::StaticClass()))
			{
				if (UWorldSubsystem* Subsystem = EffectiveWorld->GetSubsystemBase(Class))
				{
					return Subsystem;
				}
			}
			return Class->GetDefaultObject();
		}

		if (UObject* Asset = AIBridgeUtilsPrivate::FindAssetByShortName(Ref, nullptr))
		{
			return Asset;
		}

		OutError = FString::Printf(TEXT("Could not resolve '%s'. Use an actor label, an asset path like /Game/Folder/Asset, a full object path, or a class name."), *Ref);
		return nullptr;
	}

	UClass* ResolveClass(const FString& InRef, FString& OutError, UClass* RequiredBase)
	{
		const FString Ref = AIBridgeUtilsPrivate::StripExportTextWrapper(InRef);
		if (Ref.IsEmpty())
		{
			OutError = TEXT("Empty class name.");
			return nullptr;
		}

		UClass* Found = nullptr;
		if (Ref.StartsWith(TEXT("/")))
		{
			Found = FindObject<UClass>(nullptr, *Ref);
			if (!Found)
			{
				UObject* Asset = LoadAssetByPath(Ref);
				if (UBlueprint* Blueprint = Cast<UBlueprint>(Asset))
				{
					Found = Blueprint->GeneratedClass;
				}
				else if (UClass* AsClass = Cast<UClass>(Asset))
				{
					Found = AsClass;
				}
			}
			if (!Found)
			{
				Found = LoadObject<UClass>(nullptr, *Ref, nullptr, LOAD_NoWarn | LOAD_Quiet);
			}
			if (!Found)
			{
				const FString Normalized = NormalizeObjectPath(Ref);
				if (!Normalized.EndsWith(TEXT("_C")))
				{
					Found = LoadObject<UClass>(nullptr, *(Normalized + TEXT("_C")), nullptr, LOAD_NoWarn | LOAD_Quiet);
				}
			}
		}
		else
		{
			TArray<FString> Candidates;
			Candidates.Add(Ref);
			if (Ref.Len() > 1 && (Ref[0] == TEXT('A') || Ref[0] == TEXT('U')) && FChar::IsUpper(Ref[1]))
			{
				Candidates.Add(Ref.Mid(1));
			}
			if (!Ref.EndsWith(TEXT("_C")))
			{
				Candidates.Add(Ref + TEXT("_C"));
			}
			for (const FString& Candidate : Candidates)
			{
				Found = FindFirstObject<UClass>(*Candidate, EFindFirstObjectOptions::NativeFirst);
				if (Found)
				{
					break;
				}
			}
			if (!Found)
			{
				if (UBlueprint* Blueprint = Cast<UBlueprint>(AIBridgeUtilsPrivate::FindAssetByShortName(Ref, UBlueprint::StaticClass())))
				{
					Found = Blueprint->GeneratedClass;
				}
			}
		}

		if (!Found)
		{
			OutError = FString::Printf(TEXT("Class '%s' not found. Use a class name like StaticMeshActor or PointLight, a path like /Script/Engine.StaticMeshActor, or a Blueprint path like /Game/Blueprints/BP_Door."), *Ref);
			return nullptr;
		}
		if (RequiredBase && !Found->IsChildOf(RequiredBase))
		{
			OutError = FString::Printf(TEXT("Class '%s' is not a %s."), *Found->GetName(), *RequiredBase->GetName());
			return nullptr;
		}
		return Found;
	}

	UScriptStruct* ResolveStruct(const FString& InRef)
	{
		const FString Ref = AIBridgeUtilsPrivate::StripExportTextWrapper(InRef);
		if (Ref.IsEmpty())
		{
			return nullptr;
		}
		if (Ref.StartsWith(TEXT("/")))
		{
			if (UScriptStruct* Struct = FindObject<UScriptStruct>(nullptr, *Ref))
			{
				return Struct;
			}
			return Cast<UScriptStruct>(LoadAssetByPath(Ref));
		}
		TArray<FString> Candidates;
		Candidates.Add(Ref);
		if (Ref.Len() > 1 && Ref[0] == TEXT('F') && FChar::IsUpper(Ref[1]))
		{
			Candidates.Add(Ref.Mid(1));
		}
		for (const FString& Candidate : Candidates)
		{
			if (UScriptStruct* Struct = FindFirstObject<UScriptStruct>(*Candidate, EFindFirstObjectOptions::NativeFirst))
			{
				return Struct;
			}
		}
		return Cast<UScriptStruct>(AIBridgeUtilsPrivate::FindAssetByShortName(Ref, nullptr));
	}

	UEnum* ResolveEnum(const FString& InRef)
	{
		const FString Ref = AIBridgeUtilsPrivate::StripExportTextWrapper(InRef);
		if (Ref.IsEmpty())
		{
			return nullptr;
		}
		if (Ref.StartsWith(TEXT("/")))
		{
			if (UEnum* Enum = FindObject<UEnum>(nullptr, *Ref))
			{
				return Enum;
			}
			return Cast<UEnum>(LoadAssetByPath(Ref));
		}
		if (UEnum* Enum = FindFirstObject<UEnum>(*Ref, EFindFirstObjectOptions::NativeFirst))
		{
			return Enum;
		}
		return Cast<UEnum>(AIBridgeUtilsPrivate::FindAssetByShortName(Ref, nullptr));
	}

	TSharedPtr<FJsonValue> VectorToJson(const FVector& V)
	{
		TArray<TSharedPtr<FJsonValue>> Items;
		Items.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(V.X * 1000.0) / 1000.0));
		Items.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(V.Y * 1000.0) / 1000.0));
		Items.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(V.Z * 1000.0) / 1000.0));
		return MakeShared<FJsonValueArray>(Items);
	}

	TSharedPtr<FJsonValue> RotatorToJson(const FRotator& R)
	{
		TArray<TSharedPtr<FJsonValue>> Items;
		Items.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(R.Pitch * 1000.0) / 1000.0));
		Items.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(R.Yaw * 1000.0) / 1000.0));
		Items.Add(MakeShared<FJsonValueNumber>(FMath::RoundToDouble(R.Roll * 1000.0) / 1000.0));
		return MakeShared<FJsonValueArray>(Items);
	}

	TSharedPtr<FJsonValue> StringArrayToJson(const TArray<FString>& Strings)
	{
		TArray<TSharedPtr<FJsonValue>> Items;
		for (const FString& S : Strings)
		{
			Items.Add(MakeShared<FJsonValueString>(S));
		}
		return MakeShared<FJsonValueArray>(Items);
	}

	TSharedPtr<FJsonObject> DescribeActor(AActor* Actor, bool bDetailed)
	{
		TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		if (!Actor)
		{
			return Out;
		}
		Out->SetStringField(TEXT("label"), GetActorLabelOrName(Actor));
		Out->SetStringField(TEXT("name"), Actor->GetName());
		Out->SetStringField(TEXT("class"), Actor->GetClass()->GetName());
		Out->SetField(TEXT("location"), VectorToJson(Actor->GetActorLocation()));
		Out->SetField(TEXT("rotation"), RotatorToJson(Actor->GetActorRotation()));
		Out->SetField(TEXT("scale"), VectorToJson(Actor->GetActorScale3D()));
		const FName Folder = Actor->GetFolderPath();
		if (!Folder.IsNone())
		{
			Out->SetStringField(TEXT("folder"), Folder.ToString());
		}
		if (Actor->Tags.Num() > 0)
		{
			TArray<FString> Tags;
			for (const FName& Tag : Actor->Tags)
			{
				Tags.Add(Tag.ToString());
			}
			Out->SetField(TEXT("tags"), StringArrayToJson(Tags));
		}
		if (Actor->IsTemporarilyHiddenInEditor())
		{
			Out->SetBoolField(TEXT("hidden_in_editor"), true);
		}

		if (!bDetailed)
		{
			return Out;
		}

		Out->SetStringField(TEXT("path"), Actor->GetPathName());
		Out->SetStringField(TEXT("class_path"), Actor->GetClass()->GetPathName());
		if (UBlueprint* Blueprint = Cast<UBlueprint>(Actor->GetClass()->ClassGeneratedBy))
		{
			Out->SetStringField(TEXT("blueprint"), Blueprint->GetPathName());
		}
		Out->SetBoolField(TEXT("hidden_in_game"), Actor->IsHidden());
		Out->SetBoolField(TEXT("selected"), Actor->IsSelected());
		if (AActor* Parent = Actor->GetAttachParentActor())
		{
			Out->SetStringField(TEXT("attached_to"), GetActorLabelOrName(Parent));
		}
		if (USceneComponent* Root = Actor->GetRootComponent())
		{
			Out->SetStringField(TEXT("mobility"), AIBridgeUtilsPrivate::MobilityToString(Root->Mobility));
		}
		FVector Origin, Extent;
		Actor->GetActorBounds(false, Origin, Extent);
		Out->SetField(TEXT("bounds_center"), VectorToJson(Origin));
		Out->SetField(TEXT("bounds_extent"), VectorToJson(Extent));

		TArray<TSharedPtr<FJsonValue>> ComponentValues;
		TInlineComponentArray<UActorComponent*> Components(Actor);
		const TArray<UActorComponent*>& InstanceComponents = Actor->GetInstanceComponents();
		for (UActorComponent* Component : Components)
		{
			if (!Component)
			{
				continue;
			}
			TSharedPtr<FJsonObject> Comp = MakeShared<FJsonObject>();
			Comp->SetStringField(TEXT("name"), Component->GetName());
			Comp->SetStringField(TEXT("class"), Component->GetClass()->GetName());
			if (USceneComponent* Scene = Cast<USceneComponent>(Component))
			{
				if (Scene == Actor->GetRootComponent())
				{
					Comp->SetBoolField(TEXT("is_root"), true);
				}
				if (USceneComponent* AttachParent = Scene->GetAttachParent())
				{
					Comp->SetStringField(TEXT("attach_parent"), AttachParent->GetName());
				}
				Comp->SetField(TEXT("relative_location"), VectorToJson(Scene->GetRelativeLocation()));
				Comp->SetField(TEXT("relative_rotation"), RotatorToJson(Scene->GetRelativeRotation()));
				Comp->SetField(TEXT("relative_scale"), VectorToJson(Scene->GetRelativeScale3D()));
				if (!Scene->IsVisible())
				{
					Comp->SetBoolField(TEXT("visible"), false);
				}
			}
			if (UStaticMeshComponent* MeshComponent = Cast<UStaticMeshComponent>(Component))
			{
				if (UStaticMesh* Mesh = MeshComponent->GetStaticMesh())
				{
					Comp->SetStringField(TEXT("static_mesh"), Mesh->GetPathName());
				}
			}
			if (UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component))
			{
				TArray<FString> Materials;
				for (int32 Index = 0; Index < Primitive->GetNumMaterials(); ++Index)
				{
					UMaterialInterface* Material = Primitive->GetMaterial(Index);
					Materials.Add(Material ? Material->GetPathName() : TEXT("None"));
				}
				if (Materials.Num() > 0)
				{
					Comp->SetField(TEXT("materials"), StringArrayToJson(Materials));
				}
				Comp->SetStringField(TEXT("collision_profile"), Primitive->GetCollisionProfileName().ToString());
			}
			if (InstanceComponents.Contains(Component))
			{
				Comp->SetBoolField(TEXT("added_in_level"), true);
			}
			ComponentValues.Add(MakeShared<FJsonValueObject>(Comp));
		}
		Out->SetArrayField(TEXT("components"), ComponentValues);
		return Out;
	}

	TSharedPtr<FJsonObject> DescribeAsset(const FAssetData& Asset)
	{
		TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("path"), Asset.GetObjectPathString());
		Out->SetStringField(TEXT("name"), Asset.AssetName.ToString());
		Out->SetStringField(TEXT("class"), Asset.AssetClassPath.GetAssetName().ToString());
		return Out;
	}

	FString JsonToString(const TSharedPtr<FJsonObject>& Object, bool bPretty)
	{
		FString Out;
		if (!Object.IsValid())
		{
			return TEXT("{}");
		}
		if (bPretty)
		{
			TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Out);
			FJsonSerializer::Serialize(Object.ToSharedRef(), Writer);
		}
		else
		{
			TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
			FJsonSerializer::Serialize(Object.ToSharedRef(), Writer);
		}
		return Out;
	}

	FString JsonToString(const TSharedPtr<FJsonValue>& Value, bool bPretty)
	{
		if (!Value.IsValid())
		{
			return TEXT("null");
		}
		if (Value->Type == EJson::Object)
		{
			return JsonToString(Value->AsObject(), bPretty);
		}
		FString Out;
		if (Value->Type == EJson::Array)
		{
			TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
			FJsonSerializer::Serialize(Value->AsArray(), Writer);
			return Out;
		}
		TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
		FJsonSerializer::Serialize(Value, FString(), Writer);
		return Out;
	}

	TSharedPtr<FJsonObject> ParseJsonObject(const FString& Text)
	{
		TSharedPtr<FJsonObject> Object;
		TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Text);
		if (FJsonSerializer::Deserialize(Reader, Object) && Object.IsValid())
		{
			return Object;
		}
		return nullptr;
	}

	TSharedPtr<FJsonValue> ParseJsonValue(const FString& Text)
	{
		TSharedPtr<FJsonValue> Value;
		TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(Text);
		if (FJsonSerializer::Deserialize(Reader, Value) && Value.IsValid())
		{
			return Value;
		}
		return nullptr;
	}

	FString GetProjectDir()
	{
		FString Dir = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir());
		FPaths::NormalizeDirectoryName(Dir);
		return Dir + TEXT("/");
	}

	bool ResolveFilePath(const FString& InPath, FString& OutAbsolutePath, FString& OutError)
	{
		FString Path = InPath.TrimStartAndEnd();
		if (Path.IsEmpty())
		{
			Path = TEXT(".");
		}
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));

		const FString ProjectDir = GetProjectDir();
		FString Absolute = FPaths::IsRelative(Path) ? FPaths::Combine(ProjectDir, Path) : Path;
		Absolute = FPaths::ConvertRelativePathToFull(Absolute);
		FPaths::NormalizeFilename(Absolute);
		FPaths::CollapseRelativeDirectories(Absolute);

		const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
		const bool bAllowOutside = Settings && Settings->bAllowFileAccessOutsideProject;
		const FString ProjectDirNoSlash = ProjectDir.LeftChop(1);
		if (!bAllowOutside && !(FPaths::IsUnderDirectory(Absolute, ProjectDirNoSlash) || Absolute.Equals(ProjectDirNoSlash, ESearchCase::IgnoreCase)))
		{
			OutError = FString::Printf(TEXT("'%s' is outside the project folder (%s). Enable 'Allow File Access Outside Project' in Editor Preferences > Plugins > Unreal AI Bridge to allow it."), *Absolute, *ProjectDir);
			return false;
		}
		OutAbsolutePath = Absolute;
		return true;
	}

	void RedrawViewports()
	{
		if (GEditor)
		{
			GEditor->RedrawLevelEditingViewports(true);
		}
	}
}
