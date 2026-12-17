#include "Tools/AIBridgeToolsets.h"

#include "AIBridgeToolRegistry.h"
#include "AssetImportTask.h"
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetToolsModule.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Factories/Factory.h"
#include "FileHelpers.h"
#include "IAssetTools.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Subsystems/EditorAssetSubsystem.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "Util/AIBridgeReflection.h"
#include "Util/AIBridgeUtils.h"

namespace AIBridgeAssetToolsPrivate
{
	static IAssetRegistry& GetRegistry()
	{
		return FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	}

	static IAssetTools& GetAssetTools()
	{
		return FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
	}

	static UEditorAssetSubsystem* GetAssetSubsystem()
	{
		return GEditor ? GEditor->GetEditorSubsystem<UEditorAssetSubsystem>() : nullptr;
	}

	static UFactory* FindFactoryFor(UClass* AssetClass)
	{
		UClass* Best = nullptr;
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* Class = *It;
			if (!Class->IsChildOf(UFactory::StaticClass()) || Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
			{
				continue;
			}
			const UFactory* Default = Class->GetDefaultObject<UFactory>();
			if (!Default || !Default->CanCreateNew() || Default->SupportedClass != AssetClass)
			{
				continue;
			}
			// Prefer the factory with the highest import priority, then the shortest name ("MaterialFactoryNew").
			if (!Best || Default->ImportPriority > Best->GetDefaultObject<UFactory>()->ImportPriority)
			{
				Best = Class;
			}
		}
		return Best ? NewObject<UFactory>(GetTransientPackage(), Best) : nullptr;
	}

	static FAIBridgeToolset MakeAssetToolset()
	{
		FAIBridgeToolset Set(TEXT("AssetTools"),
			TEXT("Content Browser assets: search by folder, class and name; inspect tags, dependencies and referencers; create any asset type through its factory (materials, material instances, data assets, data tables, sound cues, widget and animation Blueprints, levels...); import files (FBX, OBJ, glTF, PNG, WAV...); duplicate, rename/move, delete and save; manage folders. Asset properties are edited with ObjectTools."));

		Set.AddTool(TEXT("find_assets"),
			TEXT("Searches the asset registry. Returns object paths usable by every other tool."),
			FAIBridgeSchema()
				.Str(TEXT("path"), TEXT("Folder to search, e.g. /Game/Characters. Default /Game. Use /Engine for engine content."))
				.Str(TEXT("class"), TEXT("Only this asset class or subclasses, e.g. StaticMesh, Material, MaterialInstanceConstant, Blueprint, World, Texture2D, SoundWave."))
				.Str(TEXT("name_contains"), TEXT("Only assets whose name contains this text."))
				.Bool(TEXT("recursive"), TEXT("Search subfolders. Default true."))
				.Int(TEXT("limit"), TEXT("Maximum results. Default 100."))
				.Int(TEXT("offset"), TEXT("Skip this many results (paging).")),
			[](const FAIBridgeArgs& Args)
			{
				FARFilter Filter;
				FString Path = Args.GetString(TEXT("path"), TEXT("/Game"));
				while (Path.Len() > 1 && Path.EndsWith(TEXT("/")))
				{
					Path.LeftChopInline(1);
				}
				Filter.PackagePaths.Add(FName(*Path));
				Filter.bRecursivePaths = Args.GetBool(TEXT("recursive"), true);
				const FString ClassName = Args.GetString(TEXT("class"));
				if (!ClassName.IsEmpty())
				{
					FString Error;
					UClass* Class = AIBridge::ResolveClass(ClassName, Error);
					if (!Class)
					{
						return FAIBridgeResult::Error(Error);
					}
					Filter.ClassPaths.Add(Class->GetClassPathName());
					Filter.bRecursiveClasses = true;
				}

				TArray<FAssetData> Assets;
				GetRegistry().GetAssets(Filter, Assets);
				const FString NameContains = Args.GetString(TEXT("name_contains"));
				if (!NameContains.IsEmpty())
				{
					Assets.RemoveAll([&NameContains](const FAssetData& Asset) { return !Asset.AssetName.ToString().Contains(NameContains); });
				}
				Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.PackageName.LexicalLess(B.PackageName); });

				const int32 Limit = FMath::Clamp(Args.GetInt(TEXT("limit"), 100), 1, 5000);
				const int32 Offset = FMath::Max(0, Args.GetInt(TEXT("offset"), 0));
				TArray<TSharedPtr<FJsonValue>> Found;
				for (int32 Index = Offset; Index < Assets.Num() && Found.Num() < Limit; ++Index)
				{
					Found.Add(MakeShared<FJsonValueObject>(AIBridge::DescribeAsset(Assets[Index])));
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetNumberField(TEXT("total"), Assets.Num());
				Out->SetArrayField(TEXT("assets"), Found);
				if (GetRegistry().IsLoadingAssets())
				{
					Out->SetBoolField(TEXT("registry_still_scanning"), true);
				}
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("get_asset_info"),
			TEXT("Describes an asset: class, whether it is loaded or has unsaved changes, registry tags, the packages it depends on and the packages that reference it."),
			FAIBridgeSchema().Str(TEXT("asset"), TEXT("Asset path."), true),
			[](const FAIBridgeArgs& Args)
			{
				const FString Path = AIBridge::NormalizeObjectPath(Args.GetString(TEXT("asset")));
				IAssetRegistry& Registry = GetRegistry();
				const FAssetData Data = Registry.GetAssetByObjectPath(FSoftObjectPath(Path));
				if (!Data.IsValid())
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("No asset at %s. find_assets searches by name."), *Path));
				}
				TSharedPtr<FJsonObject> Out = AIBridge::DescribeAsset(Data);
				Out->SetStringField(TEXT("package"), Data.PackageName.ToString());
				Out->SetBoolField(TEXT("loaded"), Data.IsAssetLoaded());
				if (Data.IsAssetLoaded())
				{
					if (UObject* Asset = Data.GetAsset())
					{
						Out->SetBoolField(TEXT("unsaved_changes"), Asset->GetOutermost()->IsDirty());
					}
				}
				TSharedPtr<FJsonObject> Tags = MakeShared<FJsonObject>();
				int32 TagCount = 0;
				for (const auto& Pair : Data.TagsAndValues)
				{
					if (TagCount++ >= 40)
					{
						break;
					}
					Tags->SetStringField(Pair.Key.ToString(), Pair.Value.AsString().Left(300));
				}
				Out->SetObjectField(TEXT("tags"), Tags);

				TArray<FName> Dependencies;
				Registry.GetDependencies(Data.PackageName, Dependencies);
				TArray<FString> DependencyNames;
				for (const FName& Name : Dependencies)
				{
					if (DependencyNames.Num() < 200)
					{
						DependencyNames.Add(Name.ToString());
					}
				}
				Out->SetField(TEXT("dependencies"), AIBridge::StringArrayToJson(DependencyNames));

				TArray<FName> Referencers;
				Registry.GetReferencers(Data.PackageName, Referencers);
				TArray<FString> ReferencerNames;
				for (const FName& Name : Referencers)
				{
					if (ReferencerNames.Num() < 200)
					{
						ReferencerNames.Add(Name.ToString());
					}
				}
				Out->SetField(TEXT("referencers"), AIBridge::StringArrayToJson(ReferencerNames));
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("create_asset"),
			TEXT("Creates a new asset of any class using its factory. Examples: class Material; class MaterialInstanceConstant with parent /Game/M_Base; class DataTable with factory_properties {\"Struct\": \"/Script/MyGame.MyRow\"}; class WidgetBlueprint; class SoundCue; a UPrimaryDataAsset subclass. For actor Blueprints use BlueprintTools.create_blueprint."),
			FAIBridgeSchema()
				.Str(TEXT("path"), TEXT("Full path of the new asset, e.g. /Game/Materials/M_Ground."), true)
				.Str(TEXT("class"), TEXT("Asset class name or path."), true)
				.Str(TEXT("parent"), TEXT("Parent material for material instances, or parent class for Blueprint-like assets."))
				.Str(TEXT("factory"), TEXT("Factory class to use when several exist, e.g. MaterialInstanceConstantFactoryNew."))
				.Obj(TEXT("factory_properties"), TEXT("Properties to set on the factory before creating, e.g. {\"TargetSkeleton\": \"/Game/Mannequin/SK_Skeleton\"}."))
				.Obj(TEXT("properties"), TEXT("Properties to set on the new asset."))
				.Bool(TEXT("save"), TEXT("Save the new asset to disk. Default true.")),
			[](const FAIBridgeArgs& Args)
			{
				const FString AssetPath = Args.GetString(TEXT("path"));
				FString Folder, Name;
				if (!AIBridge::SplitAssetPath(AssetPath, Folder, Name))
				{
					return FAIBridgeResult::Error(TEXT("path must look like /Game/Folder/AssetName."));
				}
				const FString PackageName = Folder + TEXT("/") + Name;
				if (FPackageName::DoesPackageExist(PackageName) || FindObject<UPackage>(nullptr, *PackageName))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("%s already exists."), *PackageName));
				}

				FString Error;
				UClass* AssetClass = AIBridge::ResolveClass(Args.GetString(TEXT("class")), Error);
				if (!AssetClass)
				{
					return FAIBridgeResult::Error(Error);
				}
				if (AssetClass == UBlueprint::StaticClass())
				{
					return FAIBridgeResult::Error(TEXT("Use BlueprintTools.create_blueprint for Blueprints."));
				}

				UFactory* Factory = nullptr;
				const FString FactoryName = Args.GetString(TEXT("factory"));
				if (!FactoryName.IsEmpty())
				{
					UClass* FactoryClass = AIBridge::ResolveClass(FactoryName, Error, UFactory::StaticClass());
					if (!FactoryClass)
					{
						return FAIBridgeResult::Error(Error);
					}
					Factory = NewObject<UFactory>(GetTransientPackage(), FactoryClass);
				}
				else
				{
					Factory = FindFactoryFor(AssetClass);
				}

				TArray<FString> Warnings;
				const FString Parent = Args.GetString(TEXT("parent"));
				if (Factory && !Parent.IsEmpty())
				{
					bool bParentSet = false;
					for (const TCHAR* Field : { TEXT("InitialParent"), TEXT("ParentClass"), TEXT("Parent"), TEXT("ParentMaterial") })
					{
						if (AIBridgeReflection::FindPropertyByName(Factory->GetClass(), Field))
						{
							FString SetError;
							if (AIBridgeReflection::SetPropertyByPath(Factory, Field, MakeShared<FJsonValueString>(Parent), SetError))
							{
								bParentSet = true;
								break;
							}
							Warnings.Add(SetError);
						}
					}
					if (!bParentSet)
					{
						Warnings.Add(FString::Printf(TEXT("%s has no parent setting; 'parent' was ignored."), *Factory->GetClass()->GetName()));
					}
				}
				if (Factory)
				{
					if (const TSharedPtr<FJsonObject> FactoryProperties = Args.GetJsonObject(TEXT("factory_properties")))
					{
						for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : FactoryProperties->Values)
						{
							FString SetError;
							if (!AIBridgeReflection::SetPropertyByPath(Factory, Pair.Key, Pair.Value, SetError))
							{
								return FAIBridgeResult::Error(FString::Printf(TEXT("Factory property %s: %s"), *Pair.Key, *SetError));
							}
						}
					}
				}

				UObject* NewAsset = nullptr;
				if (Factory)
				{
					NewAsset = GetAssetTools().CreateAsset(Name, Folder, AssetClass, Factory, FName(TEXT("UnrealAIBridge")));
				}
				else
				{
					UPackage* Package = CreatePackage(*PackageName);
					NewAsset = NewObject<UObject>(Package, AssetClass, FName(*Name), RF_Public | RF_Standalone | RF_Transactional);
					if (NewAsset)
					{
						FAssetRegistryModule::AssetCreated(NewAsset);
						NewAsset->MarkPackageDirty();
					}
				}
				if (!NewAsset)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Could not create a %s (see the editor log)."), *AssetClass->GetName()));
				}

				if (const TSharedPtr<FJsonObject> Properties = Args.GetJsonObject(TEXT("properties")))
				{
					for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Properties->Values)
					{
						FString SetError;
						if (!AIBridgeReflection::SetPropertyByPath(NewAsset, Pair.Key, Pair.Value, SetError))
						{
							Warnings.Add(FString::Printf(TEXT("%s: %s"), *Pair.Key, *SetError));
						}
					}
				}

				if (Args.GetBool(TEXT("save"), true))
				{
					if (UEditorAssetSubsystem* Assets = GetAssetSubsystem())
					{
						Assets->SaveLoadedAsset(NewAsset, false);
					}
				}

				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("path"), NewAsset->GetPathName());
				Out->SetStringField(TEXT("class"), NewAsset->GetClass()->GetName());
				if (Factory)
				{
					Out->SetStringField(TEXT("factory"), Factory->GetClass()->GetName());
				}
				if (Warnings.Num() > 0)
				{
					Out->SetField(TEXT("warnings"), AIBridge::StringArrayToJson(Warnings));
				}
				return FAIBridgeResult::Success(Out);
			});

		Set.AddTool(TEXT("import_files"),
			TEXT("Imports files from disk as assets (meshes, textures, audio, etc.) without dialogs. Returns the created asset paths. Files must be inside the project folder unless the user turned on 'Allow File Access Outside Project'."),
			FAIBridgeSchema()
				.StrArray(TEXT("files"), TEXT("Paths relative to the project folder, or absolute paths inside it."), true)
				.Str(TEXT("destination"), TEXT("Content folder to import into, e.g. /Game/Imported."), true)
				.Bool(TEXT("replace_existing"), TEXT("Overwrite assets with the same name. Default true."))
				.Bool(TEXT("save"), TEXT("Save the imported assets. Default true.")),
			[](const FAIBridgeArgs& Args)
			{
				const FString Destination = Args.GetString(TEXT("destination"));
				if (!Destination.StartsWith(TEXT("/")))
				{
					return FAIBridgeResult::Error(TEXT("destination must be a content folder such as /Game/Imported."));
				}
				TArray<UAssetImportTask*> Tasks;
				TArray<FString> Missing;
				for (const FString& File : Args.GetStringArray(TEXT("files")))
				{
					// Same rule as the file tools: only inside the project unless the user allows more.
					FString Absolute;
					FString PathError;
					if (!AIBridge::ResolveFilePath(File, Absolute, PathError))
					{
						return FAIBridgeResult::Error(PathError);
					}
					if (!FPaths::FileExists(Absolute))
					{
						Missing.Add(Absolute);
						continue;
					}
					UAssetImportTask* Task = NewObject<UAssetImportTask>();
					Task->Filename = Absolute;
					Task->DestinationPath = Destination;
					Task->bAutomated = true;
					Task->bReplaceExisting = Args.GetBool(TEXT("replace_existing"), true);
					Task->bSave = Args.GetBool(TEXT("save"), true);
					Tasks.Add(Task);
				}
				if (Missing.Num() > 0)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("File(s) not found: %s"), *FString::Join(Missing, TEXT(", "))));
				}
				if (Tasks.Num() == 0)
				{
					return FAIBridgeResult::Error(TEXT("No files given."));
				}
				GetAssetTools().ImportAssetTasks(Tasks);

				TArray<FString> Imported;
				for (UAssetImportTask* Task : Tasks)
				{
					Imported.Append(Task->ImportedObjectPaths);
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetField(TEXT("imported"), AIBridge::StringArrayToJson(Imported));
				FAIBridgeResult Result = FAIBridgeResult::Success(Out);
				Result.bIsError = Imported.Num() == 0;
				return Result;
			}).NoTransaction();

		Set.AddTool(TEXT("duplicate_asset"),
			TEXT("Copies an asset to a new path."),
			FAIBridgeSchema()
				.Str(TEXT("source"), TEXT("Existing asset path."), true)
				.Str(TEXT("destination"), TEXT("New asset path."), true),
			[](const FAIBridgeArgs& Args)
			{
				UEditorAssetSubsystem* Assets = GetAssetSubsystem();
				UObject* Copy = Assets ? Assets->DuplicateAsset(AIBridge::ToPackageName(Args.GetString(TEXT("source"))), AIBridge::ToPackageName(Args.GetString(TEXT("destination")))) : nullptr;
				if (!Copy)
				{
					return FAIBridgeResult::Error(TEXT("Duplicate failed: check that the source exists and the destination is free."));
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Created %s"), *Copy->GetPathName()));
			}).NoTransaction();

		Set.AddTool(TEXT("rename_asset"),
			TEXT("Renames or moves an asset and fixes references to it."),
			FAIBridgeSchema()
				.Str(TEXT("source"), TEXT("Existing asset path."), true)
				.Str(TEXT("destination"), TEXT("New asset path (may be in another folder)."), true),
			[](const FAIBridgeArgs& Args)
			{
				UEditorAssetSubsystem* Assets = GetAssetSubsystem();
				const FString Destination = AIBridge::ToPackageName(Args.GetString(TEXT("destination")));
				if (!Assets || !Assets->RenameAsset(AIBridge::ToPackageName(Args.GetString(TEXT("source"))), Destination))
				{
					return FAIBridgeResult::Error(TEXT("Rename failed: check that the source exists and the destination is free."));
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Moved to %s"), *Destination));
			}).NoTransaction().Destructive();

		Set.AddTool(TEXT("delete_assets"),
			TEXT("Deletes assets from the project (and from disk). Cannot be undone; anything that still references them will lose the reference."),
			FAIBridgeSchema().StrArray(TEXT("assets"), TEXT("Asset paths."), true),
			[](const FAIBridgeArgs& Args)
			{
				UEditorAssetSubsystem* Assets = GetAssetSubsystem();
				if (!Assets)
				{
					return FAIBridgeResult::Error(TEXT("Editor asset subsystem unavailable."));
				}
				TArray<FString> Deleted, Failed;
				for (const FString& Path : Args.GetStringArray(TEXT("assets")))
				{
					const FString Package = AIBridge::ToPackageName(Path);
					(Assets->DeleteAsset(Package) ? Deleted : Failed).Add(Package);
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetField(TEXT("deleted"), AIBridge::StringArrayToJson(Deleted));
				if (Failed.Num() > 0)
				{
					Out->SetField(TEXT("failed"), AIBridge::StringArrayToJson(Failed));
				}
				FAIBridgeResult Result = FAIBridgeResult::Success(Out);
				Result.bIsError = Deleted.Num() == 0;
				return Result;
			}).NoTransaction().Destructive();

		Set.AddTool(TEXT("save_assets"),
			TEXT("Saves specific assets, or every modified asset with all_modified."),
			FAIBridgeSchema()
				.StrArray(TEXT("assets"), TEXT("Asset paths to save."))
				.Bool(TEXT("all_modified"), TEXT("Save every modified asset (not levels).")),
			[](const FAIBridgeArgs& Args)
			{
				if (Args.GetBool(TEXT("all_modified")))
				{
					const bool bOk = UEditorLoadingAndSavingUtils::SaveDirtyPackages(false, true);
					return bOk ? FAIBridgeResult::Message(TEXT("Saved all modified assets.")) : FAIBridgeResult::Error(TEXT("Some assets could not be saved."));
				}
				UEditorAssetSubsystem* Assets = GetAssetSubsystem();
				TArray<FString> Saved, Failed;
				for (const FString& Path : Args.GetStringArray(TEXT("assets")))
				{
					const FString Package = AIBridge::ToPackageName(Path);
					(Assets && Assets->SaveAsset(Package, false) ? Saved : Failed).Add(Package);
				}
				if (Saved.Num() == 0 && Failed.Num() == 0)
				{
					return FAIBridgeResult::Error(TEXT("Give assets or all_modified=true."));
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetField(TEXT("saved"), AIBridge::StringArrayToJson(Saved));
				if (Failed.Num() > 0)
				{
					Out->SetField(TEXT("failed"), AIBridge::StringArrayToJson(Failed));
				}
				FAIBridgeResult Result = FAIBridgeResult::Success(Out);
				Result.bIsError = Saved.Num() == 0;
				return Result;
			}).NoTransaction();

		Set.AddTool(TEXT("list_folders"),
			TEXT("Lists content folders under a path."),
			FAIBridgeSchema()
				.Str(TEXT("path"), TEXT("Parent folder. Default /Game."))
				.Bool(TEXT("recursive"), TEXT("Include nested folders. Default false.")),
			[](const FAIBridgeArgs& Args)
			{
				TArray<FString> Paths;
				GetRegistry().GetSubPaths(Args.GetString(TEXT("path"), TEXT("/Game")), Paths, Args.GetBool(TEXT("recursive")));
				Paths.Sort();
				return FAIBridgeResult::Success(AIBridge::StringArrayToJson(Paths));
			}).ReadOnly();

		Set.AddTool(TEXT("create_folder"),
			TEXT("Creates a content folder."),
			FAIBridgeSchema().Str(TEXT("path"), TEXT("Folder path, e.g. /Game/Environment/Rocks."), true),
			[](const FAIBridgeArgs& Args)
			{
				UEditorAssetSubsystem* Assets = GetAssetSubsystem();
				const FString Path = Args.GetString(TEXT("path"));
				if (!Assets || !Assets->MakeDirectory(Path))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Could not create %s."), *Path));
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Created %s"), *Path));
			}).NoTransaction();

		return Set;
	}
}

namespace AIBridgeTools
{
	void RegisterAssetTools(FAIBridgeToolRegistry& Registry)
	{
		Registry.RegisterToolset(AIBridgeAssetToolsPrivate::MakeAssetToolset());
	}
}
