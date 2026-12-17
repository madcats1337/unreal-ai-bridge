#include "Tools/AIBridgeToolsets.h"

#include "AIBridgeToolRegistry.h"
#include "CollisionQueryParams.h"
#include "Components/ActorComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/HitResult.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FileHelpers.h"
#include "GameFramework/Actor.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/WorldSettings.h"
#include "LevelEditorSubsystem.h"
#include "Misc/PackageName.h"
#include "Subsystems/EditorActorSubsystem.h"
#include "UObject/Package.h"
#include "Util/AIBridgeReflection.h"
#include "Util/AIBridgeUtils.h"

namespace AIBridgeActorToolsPrivate
{
	static UEditorActorSubsystem* GetActorSubsystem()
	{
		return GEditor ? GEditor->GetEditorSubsystem<UEditorActorSubsystem>() : nullptr;
	}

	/**
	 * Spawns an actor of a class into the editor level's current level. Uses UEditorEngine::AddActor (transaction,
	 * unique label) rather than the drag-and-drop placement path, which needs a live viewport and crashed for
	 * Blueprint classes in a windowless editor.
	 */
	static AActor* SpawnActorOfClass(UClass* Class, const FVector& Location, const FRotator& Rotation, FString& OutError)
	{
		UWorld* World = AIBridge::GetEditorWorld();
		if (!World || !GEditor)
		{
			OutError = TEXT("No editor world is loaded.");
			return nullptr;
		}
		if (Class->HasAnyClassFlags(CLASS_Abstract | CLASS_NotPlaceable | CLASS_Transient))
		{
			OutError = FString::Printf(TEXT("%s is abstract, not placeable or transient, so it cannot be placed in a level. ObjectTools.list_classes shows concrete subclasses."), *Class->GetName());
			return nullptr;
		}
		ULevel* Level = World->GetCurrentLevel() ? World->GetCurrentLevel() : World->PersistentLevel.Get();
		AActor* Actor = GEditor->AddActor(Level, Class, FTransform(Rotation, Location), /*bSilent*/ true, RF_Transactional, /*bSelectActor*/ false);
		if (!Actor)
		{
			OutError = FString::Printf(TEXT("Could not spawn %s (is the current level locked?)."), *Class->GetName());
		}
		return Actor;
	}

	static bool ParseMobility(const FString& Text, EComponentMobility::Type& Out)
	{
		if (Text.Equals(TEXT("Static"), ESearchCase::IgnoreCase)) { Out = EComponentMobility::Static; return true; }
		if (Text.Equals(TEXT("Stationary"), ESearchCase::IgnoreCase)) { Out = EComponentMobility::Stationary; return true; }
		if (Text.Equals(TEXT("Movable"), ESearchCase::IgnoreCase)) { Out = EComponentMobility::Movable; return true; }
		return false;
	}

	/** Applies a {path: value} object to an object; returns the errors. */
	static TArray<FString> ApplyProperties(UObject* Object, const TSharedPtr<FJsonObject>& Properties)
	{
		TArray<FString> Errors;
		if (!Object || !Properties.IsValid())
		{
			return Errors;
		}
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Properties->Values)
		{
			FString Error;
			if (!AIBridgeReflection::SetPropertyByPath(Object, Pair.Key, Pair.Value, Error))
			{
				Errors.Add(FString::Printf(TEXT("%s: %s"), *Pair.Key, *Error));
			}
		}
		return Errors;
	}

	static AActor* FindActorArg(const FAIBridgeArgs& Args, const TCHAR* Field, FString& OutError, UWorld** OutWorld = nullptr)
	{
		UWorld* World = AIBridge::GetWorld(Args.GetString(TEXT("world")), OutError);
		if (!World)
		{
			return nullptr;
		}
		if (OutWorld)
		{
			*OutWorld = World;
		}
		const FString Ref = Args.GetString(Field);
		AActor* Actor = AIBridge::FindActor(World, Ref);
		if (!Actor)
		{
			OutError = FString::Printf(TEXT("Actor '%s' not found. ActorTools.list_actors shows the labels in the level."), *Ref);
		}
		return Actor;
	}

	static FAIBridgeToolset MakeActorToolset()
	{
		FAIBridgeToolset Set(TEXT("ActorTools"),
			TEXT("Actors in the open level (or in the running game): list, inspect, spawn from classes or assets, delete, duplicate, move/rotate/scale, rename, organize into folders, tag, attach, add or remove components, and ray-cast into the scene."));

		const FString WorldDesc = TEXT("World to use: editor (default) or pie for the running game.");

		Set.AddTool(TEXT("list_actors"),
			TEXT("Lists actors in the level with label, class and transform (location in cm, rotation as [pitch, yaw, roll] in degrees)."),
			FAIBridgeSchema()
				.Str(TEXT("class"), TEXT("Only actors of this class or a subclass, e.g. StaticMeshActor, PointLight, BP_Door."))
				.Str(TEXT("name_contains"), TEXT("Only actors whose label or name contains this text."))
				.Str(TEXT("folder"), TEXT("Only actors in this Outliner folder (and its subfolders)."))
				.Str(TEXT("tag"), TEXT("Only actors with this tag."))
				.Bool(TEXT("selected_only"), TEXT("Only selected actors."))
				.Bool(TEXT("include_hidden_types"), TEXT("Include actors the Outliner hides (world settings, brushes, internal actors)."))
				.Int(TEXT("limit"), TEXT("Maximum results. Default 200."))
				.Int(TEXT("offset"), TEXT("Skip this many matches (paging)."))
				.Enum(TEXT("world"), { TEXT("editor"), TEXT("pie") }, WorldDesc),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UWorld* World = AIBridge::GetWorld(Args.GetString(TEXT("world")), Error);
				if (!World)
				{
					return FAIBridgeResult::Error(Error);
				}
				UClass* ClassFilter = nullptr;
				const FString ClassName = Args.GetString(TEXT("class"));
				if (!ClassName.IsEmpty())
				{
					ClassFilter = AIBridge::ResolveClass(ClassName, Error, AActor::StaticClass());
					if (!ClassFilter)
					{
						return FAIBridgeResult::Error(Error);
					}
				}
				const FString NameContains = Args.GetString(TEXT("name_contains"));
				const FString Folder = Args.GetString(TEXT("folder"));
				const FString Tag = Args.GetString(TEXT("tag"));
				const bool bSelectedOnly = Args.GetBool(TEXT("selected_only"));
				const bool bIncludeHidden = Args.GetBool(TEXT("include_hidden_types"));
				const int32 Limit = FMath::Clamp(Args.GetInt(TEXT("limit"), 200), 1, 5000);
				const int32 Offset = FMath::Max(0, Args.GetInt(TEXT("offset"), 0));

				TArray<TSharedPtr<FJsonValue>> Actors;
				int32 Matched = 0;
				for (TActorIterator<AActor> It(World); It; ++It)
				{
					AActor* Actor = *It;
					if (!IsValid(Actor))
					{
						continue;
					}
					if (!bIncludeHidden && !Actor->IsListedInSceneOutliner())
					{
						continue;
					}
					if (ClassFilter && !Actor->IsA(ClassFilter))
					{
						continue;
					}
					if (!NameContains.IsEmpty() && !AIBridge::GetActorLabelOrName(Actor).Contains(NameContains) && !Actor->GetName().Contains(NameContains))
					{
						continue;
					}
					if (!Folder.IsEmpty() && !Actor->GetFolderPath().ToString().StartsWith(Folder))
					{
						continue;
					}
					if (!Tag.IsEmpty() && !Actor->ActorHasTag(FName(*Tag)))
					{
						continue;
					}
					if (bSelectedOnly && !Actor->IsSelected())
					{
						continue;
					}
					if (Matched++ < Offset)
					{
						continue;
					}
					if (Actors.Num() < Limit)
					{
						Actors.Add(MakeShared<FJsonValueObject>(AIBridge::DescribeActor(Actor, false)));
					}
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetNumberField(TEXT("total_matches"), Matched);
				Out->SetArrayField(TEXT("actors"), Actors);
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("get_actor"),
			TEXT("Returns details of one actor: transform, bounds, Blueprint, attachment, and its components with their meshes, materials and collision. ObjectTools.get_properties reads any other property."),
			FAIBridgeSchema()
				.Str(TEXT("actor"), TEXT("Actor label or name."), true)
				.Enum(TEXT("world"), { TEXT("editor"), TEXT("pie") }, WorldDesc),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				AActor* Actor = FindActorArg(Args, TEXT("actor"), Error);
				if (!Actor)
				{
					return FAIBridgeResult::Error(Error);
				}
				return FAIBridgeResult::Success(AIBridge::DescribeActor(Actor, true));
			}).ReadOnly();

		Set.AddTool(TEXT("spawn_actor"),
			TEXT("Places a new actor in the level from a class (e.g. PointLight, CameraActor, a Blueprint class) or from an asset (a static mesh becomes a StaticMeshActor, a Blueprint asset an instance of it). Returns the new actor."),
			FAIBridgeSchema()
				.Str(TEXT("class"), TEXT("Actor class name or Blueprint path. Use this or asset."))
				.Str(TEXT("asset"), TEXT("Asset path to place, e.g. /Game/Meshes/SM_Rock or /Engine/BasicShapes/Cube."))
				.Vec3(TEXT("location"), TEXT("World location [x, y, z] in cm. Default [0, 0, 0]."))
				.Vec3(TEXT("rotation"), TEXT("Rotation [pitch, yaw, roll] in degrees."))
				.Vec3(TEXT("scale"), TEXT("Scale [x, y, z]. Default [1, 1, 1]."))
				.Str(TEXT("label"), TEXT("Outliner label."))
				.Str(TEXT("folder"), TEXT("Outliner folder, e.g. Lighting/Key."))
				.Obj(TEXT("properties"), TEXT("Properties to set after spawning, as for ObjectTools.set_properties.")),
			[](const FAIBridgeArgs& Args)
			{
				UEditorActorSubsystem* ActorSubsystem = GetActorSubsystem();
				if (!ActorSubsystem)
				{
					return FAIBridgeResult::Error(TEXT("Editor actor subsystem unavailable."));
				}
				if (AIBridge::GetPIEWorld())
				{
					UE_LOG(LogAIBridge, Verbose, TEXT("Spawning into the editor level while Play-In-Editor runs."));
				}
				FVector Location = FVector::ZeroVector;
				FRotator Rotation = FRotator::ZeroRotator;
				Args.TryGetVector(TEXT("location"), Location);
				Args.TryGetRotator(TEXT("rotation"), Rotation);

				AActor* Actor = nullptr;
				FString Error;
				const FString AssetPath = Args.GetString(TEXT("asset"));
				const FString ClassName = Args.GetString(TEXT("class"));
				if (!AssetPath.IsEmpty())
				{
					UObject* Asset = AIBridge::LoadAssetByPath(AssetPath);
					if (!Asset)
					{
						Asset = AIBridge::ResolveObject(AssetPath, nullptr, Error);
					}
					if (!Asset)
					{
						return FAIBridgeResult::Error(FString::Printf(TEXT("Asset not found: %s"), *AssetPath));
					}
					UClass* AssetClass = Cast<UClass>(Asset);
					if (UBlueprint* Blueprint = Cast<UBlueprint>(Asset))
					{
						AssetClass = Blueprint->GeneratedClass;
					}
					if (AssetClass)
					{
						if (!AssetClass->IsChildOf(AActor::StaticClass()))
						{
							return FAIBridgeResult::Error(FString::Printf(TEXT("%s is not an Actor class."), *AssetClass->GetName()));
						}
						Actor = SpawnActorOfClass(AssetClass, Location, Rotation, Error);
					}
					else
					{
						// Meshes, sounds, particle systems...: let the editor's actor factories pick the actor type.
						Actor = ActorSubsystem->SpawnActorFromObject(Asset, Location, Rotation);
					}
				}
				else if (!ClassName.IsEmpty())
				{
					UClass* Class = AIBridge::ResolveClass(ClassName, Error, AActor::StaticClass());
					if (!Class)
					{
						return FAIBridgeResult::Error(Error);
					}
					Actor = SpawnActorOfClass(Class, Location, Rotation, Error);
				}
				else
				{
					return FAIBridgeResult::Error(TEXT("Give class or asset."));
				}

				if (!Actor)
				{
					return FAIBridgeResult::Error(TEXT("Spawning failed (see the editor log)."));
				}

				FVector Scale;
				if (Args.TryGetVector(TEXT("scale"), Scale))
				{
					Actor->SetActorScale3D(Scale);
				}
				const FString Label = Args.GetString(TEXT("label"));
				if (!Label.IsEmpty())
				{
					Actor->SetActorLabel(Label);
				}
				const FString Folder = Args.GetString(TEXT("folder"));
				if (!Folder.IsEmpty())
				{
					Actor->SetFolderPath(FName(*Folder));
				}
				const TArray<FString> Errors = ApplyProperties(Actor, Args.GetJsonObject(TEXT("properties")));
				AIBridge::RedrawViewports();

				TSharedPtr<FJsonObject> Out = AIBridge::DescribeActor(Actor, false);
				if (Errors.Num() > 0)
				{
					Out->SetField(TEXT("property_errors"), AIBridge::StringArrayToJson(Errors));
				}
				return FAIBridgeResult::Success(Out);
			});

		Set.AddTool(TEXT("delete_actors"),
			TEXT("Deletes actors from the level (undoable)."),
			FAIBridgeSchema().StrArray(TEXT("actors"), TEXT("Actor labels or names."), true),
			[](const FAIBridgeArgs& Args)
			{
				TArray<AActor*> Actors;
				FString Error;
				if (!AIBridge::FindActors(AIBridge::GetEditorWorld(), Args.GetStringArray(TEXT("actors")), Actors, Error))
				{
					return FAIBridgeResult::Error(Error);
				}
				UEditorActorSubsystem* ActorSubsystem = GetActorSubsystem();
				const int32 Count = Actors.Num();
				if (!ActorSubsystem || !ActorSubsystem->DestroyActors(Actors))
				{
					return FAIBridgeResult::Error(TEXT("Could not delete the actors."));
				}
				AIBridge::RedrawViewports();
				return FAIBridgeResult::Message(FString::Printf(TEXT("Deleted %d actor(s)."), Count));
			}).Destructive();

		Set.AddTool(TEXT("duplicate_actors"),
			TEXT("Duplicates actors, optionally offset from the originals. Returns the copies."),
			FAIBridgeSchema()
				.StrArray(TEXT("actors"), TEXT("Actor labels or names."), true)
				.Vec3(TEXT("offset"), TEXT("Offset [x, y, z] in cm for the copies.")),
			[](const FAIBridgeArgs& Args)
			{
				TArray<AActor*> Actors;
				FString Error;
				UWorld* World = AIBridge::GetEditorWorld();
				if (!AIBridge::FindActors(World, Args.GetStringArray(TEXT("actors")), Actors, Error))
				{
					return FAIBridgeResult::Error(Error);
				}
				FVector Offset = FVector::ZeroVector;
				Args.TryGetVector(TEXT("offset"), Offset);
				UEditorActorSubsystem* ActorSubsystem = GetActorSubsystem();
				const TArray<AActor*> Copies = ActorSubsystem ? ActorSubsystem->DuplicateActors(Actors, World, Offset) : TArray<AActor*>();
				TArray<TSharedPtr<FJsonValue>> Out;
				for (AActor* Copy : Copies)
				{
					Out.Add(MakeShared<FJsonValueObject>(AIBridge::DescribeActor(Copy, false)));
				}
				AIBridge::RedrawViewports();
				return FAIBridgeResult::Success(MakeShared<FJsonValueArray>(Out));
			});

		Set.AddTool(TEXT("update_actor"),
			TEXT("Changes an actor's transform, label, folder, visibility, tags, mobility or attachment. Only the given fields change."),
			FAIBridgeSchema()
				.Str(TEXT("actor"), TEXT("Actor label or name."), true)
				.Vec3(TEXT("location"), TEXT("World location [x, y, z] in cm."))
				.Vec3(TEXT("rotation"), TEXT("Rotation [pitch, yaw, roll] in degrees."))
				.Vec3(TEXT("scale"), TEXT("Scale [x, y, z]."))
				.Bool(TEXT("relative"), TEXT("Treat location and rotation as offsets added to the current values, and scale as a multiplier."))
				.Str(TEXT("label"), TEXT("New Outliner label."))
				.Str(TEXT("folder"), TEXT("Outliner folder. Empty string moves it to the root."))
				.Bool(TEXT("hidden_in_game"), TEXT("Hide while playing."))
				.Bool(TEXT("hidden_in_editor"), TEXT("Hide in the editor viewport."))
				.StrArray(TEXT("tags"), TEXT("Replace the actor's tags with these."))
				.Enum(TEXT("mobility"), { TEXT("Static"), TEXT("Stationary"), TEXT("Movable") }, TEXT("Root component mobility."))
				.Str(TEXT("attach_to"), TEXT("Label of an actor to attach to (keeps the world transform)."))
				.Str(TEXT("attach_socket"), TEXT("Socket on the parent to attach to."))
				.Bool(TEXT("detach"), TEXT("Detach from the current parent.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UWorld* World = nullptr;
				AActor* Actor = FindActorArg(Args, TEXT("actor"), Error, &World);
				if (!Actor)
				{
					return FAIBridgeResult::Error(Error);
				}
				Actor->Modify();
				if (USceneComponent* Root = Actor->GetRootComponent())
				{
					Root->Modify();
				}

				const bool bRelative = Args.GetBool(TEXT("relative"));
				bool bMoved = false;
				FVector Location;
				if (Args.TryGetVector(TEXT("location"), Location))
				{
					Actor->SetActorLocation(bRelative ? Actor->GetActorLocation() + Location : Location, false, nullptr, ETeleportType::TeleportPhysics);
					bMoved = true;
				}
				FRotator Rotation;
				if (Args.TryGetRotator(TEXT("rotation"), Rotation))
				{
					Actor->SetActorRotation(bRelative ? Actor->GetActorRotation() + Rotation : Rotation, ETeleportType::TeleportPhysics);
					bMoved = true;
				}
				FVector Scale;
				if (Args.TryGetVector(TEXT("scale"), Scale))
				{
					Actor->SetActorScale3D(bRelative ? Actor->GetActorScale3D() * Scale : Scale);
					bMoved = true;
				}

				FString Text;
				if (Args.TryGetString(TEXT("label"), Text) && !Text.IsEmpty())
				{
					Actor->SetActorLabel(Text);
				}
				if (Args.TryGetString(TEXT("folder"), Text))
				{
					Actor->SetFolderPath(Text.IsEmpty() ? NAME_None : FName(*Text));
				}
				bool bFlag = false;
				if (Args.TryGetBool(TEXT("hidden_in_game"), bFlag))
				{
					Actor->SetActorHiddenInGame(bFlag);
				}
				if (Args.TryGetBool(TEXT("hidden_in_editor"), bFlag))
				{
					Actor->SetIsTemporarilyHiddenInEditor(bFlag);
				}
				if (Args.Has(TEXT("tags")))
				{
					Actor->Tags.Reset();
					for (const FString& Tag : Args.GetStringArray(TEXT("tags")))
					{
						Actor->Tags.Add(FName(*Tag));
					}
				}
				if (Args.TryGetString(TEXT("mobility"), Text) && !Text.IsEmpty())
				{
					EComponentMobility::Type Mobility;
					if (!ParseMobility(Text, Mobility))
					{
						return FAIBridgeResult::Error(TEXT("mobility must be Static, Stationary or Movable."));
					}
					if (USceneComponent* Root = Actor->GetRootComponent())
					{
						Root->SetMobility(Mobility);
					}
				}
				if (Args.GetBool(TEXT("detach")))
				{
					Actor->DetachFromActor(FDetachmentTransformRules::KeepWorldTransform);
				}
				if (Args.TryGetString(TEXT("attach_to"), Text) && !Text.IsEmpty())
				{
					AActor* Parent = AIBridge::FindActor(World, Text);
					if (!Parent)
					{
						return FAIBridgeResult::Error(FString::Printf(TEXT("Parent actor '%s' not found."), *Text));
					}
					if (!Actor->AttachToActor(Parent, FAttachmentTransformRules::KeepWorldTransform, FName(*Args.GetString(TEXT("attach_socket")))))
					{
						return FAIBridgeResult::Error(TEXT("Attach failed. A Static actor cannot be attached to a Movable or Stationary parent: set mobility to Movable first."));
					}
				}
				if (bMoved)
				{
					Actor->PostEditMove(true);
				}
				AIBridge::RedrawViewports();
				return FAIBridgeResult::Success(AIBridge::DescribeActor(Actor, false));
			});

		Set.AddTool(TEXT("add_component"),
			TEXT("Adds a component to an actor in the level (e.g. PointLightComponent, StaticMeshComponent, BoxComponent, AudioComponent). To change a Blueprint's own components use BlueprintTools.add_component."),
			FAIBridgeSchema()
				.Str(TEXT("actor"), TEXT("Actor label or name."), true)
				.Str(TEXT("class"), TEXT("Component class, e.g. PointLightComponent."), true)
				.Str(TEXT("name"), TEXT("Component name."))
				.Str(TEXT("parent_component"), TEXT("Scene component to attach to. Default: the root."))
				.Vec3(TEXT("location"), TEXT("Relative location [x, y, z] in cm."))
				.Vec3(TEXT("rotation"), TEXT("Relative rotation [pitch, yaw, roll]."))
				.Vec3(TEXT("scale"), TEXT("Relative scale."))
				.Obj(TEXT("properties"), TEXT("Properties to set on the new component.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				AActor* Actor = FindActorArg(Args, TEXT("actor"), Error);
				if (!Actor)
				{
					return FAIBridgeResult::Error(Error);
				}
				UClass* Class = AIBridge::ResolveClass(Args.GetString(TEXT("class")), Error, UActorComponent::StaticClass());
				if (!Class)
				{
					return FAIBridgeResult::Error(Error);
				}
				if (Class->HasAnyClassFlags(CLASS_Abstract))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("%s is abstract."), *Class->GetName()));
				}
				const FString RequestedName = Args.GetString(TEXT("name"));
				// Keep the requested name when it's free; MakeUniqueObjectName would always add a suffix.
				FName Name = RequestedName.IsEmpty() ? NAME_None : FName(*RequestedName);
				if (Name.IsNone() || StaticFindObjectFast(nullptr, Actor, Name) != nullptr)
				{
					Name = MakeUniqueObjectName(Actor, Class, Name.IsNone() ? Class->GetFName() : Name);
				}

				Actor->Modify();
				UActorComponent* Component = NewObject<UActorComponent>(Actor, Class, Name, RF_Transactional);
				if (USceneComponent* Scene = Cast<USceneComponent>(Component))
				{
					USceneComponent* Parent = Actor->GetRootComponent();
					const FString ParentName = Args.GetString(TEXT("parent_component"));
					if (!ParentName.IsEmpty())
					{
						Parent = Cast<USceneComponent>(AIBridge::FindComponent(Actor, ParentName));
						if (!Parent)
						{
							Component->MarkAsGarbage();
							return FAIBridgeResult::Error(FString::Printf(TEXT("Scene component '%s' not found on the actor."), *ParentName));
						}
					}
					if (Parent)
					{
						Scene->SetMobility(Parent->Mobility);
						Scene->SetupAttachment(Parent);
					}
					else
					{
						Actor->SetRootComponent(Scene);
					}
					FVector Vector;
					FRotator Rotator;
					if (Args.TryGetVector(TEXT("location"), Vector))
					{
						Scene->SetRelativeLocation(Vector);
					}
					if (Args.TryGetRotator(TEXT("rotation"), Rotator))
					{
						Scene->SetRelativeRotation(Rotator);
					}
					if (Args.TryGetVector(TEXT("scale"), Vector))
					{
						Scene->SetRelativeScale3D(Vector);
					}
				}
				Actor->AddInstanceComponent(Component);
				Component->OnComponentCreated();
				Component->RegisterComponent();

				const TArray<FString> Errors = ApplyProperties(Component, Args.GetJsonObject(TEXT("properties")));
				if (GEditor)
				{
					GEditor->NoteSelectionChange();
				}
				AIBridge::RedrawViewports();

				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("component"), Component->GetName());
				Out->SetStringField(TEXT("class"), Class->GetName());
				Out->SetStringField(TEXT("path"), Component->GetPathName());
				if (Errors.Num() > 0)
				{
					Out->SetField(TEXT("property_errors"), AIBridge::StringArrayToJson(Errors));
				}
				return FAIBridgeResult::Success(Out);
			});

		Set.AddTool(TEXT("remove_component"),
			TEXT("Removes a component that was added to the actor in the level. Components defined by the actor's class or Blueprint must be removed in the Blueprint."),
			FAIBridgeSchema()
				.Str(TEXT("actor"), TEXT("Actor label or name."), true)
				.Str(TEXT("component"), TEXT("Component name."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				AActor* Actor = FindActorArg(Args, TEXT("actor"), Error);
				if (!Actor)
				{
					return FAIBridgeResult::Error(Error);
				}
				UActorComponent* Component = AIBridge::FindComponent(Actor, Args.GetString(TEXT("component")));
				if (!Component)
				{
					return FAIBridgeResult::Error(TEXT("Component not found. ActorTools.get_actor lists the components."));
				}
				if (!Actor->GetInstanceComponents().Contains(Component))
				{
					return FAIBridgeResult::Error(TEXT("This component comes from the actor's class or Blueprint and cannot be removed from the instance. Edit the Blueprint (BlueprintTools.remove_component) instead."));
				}
				Actor->Modify();
				Component->Modify();
				Actor->RemoveInstanceComponent(Component);
				Component->DestroyComponent(true);
				if (GEditor)
				{
					GEditor->NoteSelectionChange();
				}
				AIBridge::RedrawViewports();
				return FAIBridgeResult::Message(TEXT("Component removed."));
			}).Destructive();

		Set.AddTool(TEXT("raycast"),
			TEXT("Traces a line through the scene and returns the first hit (location, surface normal, actor, component). Useful for placing things on the ground or checking line of sight."),
			FAIBridgeSchema()
				.Vec3(TEXT("start"), TEXT("Start point [x, y, z] in cm."), true)
				.Vec3(TEXT("end"), TEXT("End point. If omitted, traces 100 m along direction (default straight down)."))
				.Vec3(TEXT("direction"), TEXT("Direction to trace when end is omitted. Default [0, 0, -1]."))
				.Num(TEXT("distance"), TEXT("Trace length in cm when end is omitted. Default 10000."))
				.StrArray(TEXT("ignore_actors"), TEXT("Actor labels to ignore."))
				.Bool(TEXT("trace_complex"), TEXT("Trace against per-triangle collision."))
				.Enum(TEXT("world"), { TEXT("editor"), TEXT("pie") }, WorldDesc),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UWorld* World = AIBridge::GetWorld(Args.GetString(TEXT("world")), Error);
				if (!World)
				{
					return FAIBridgeResult::Error(Error);
				}
				FVector Start;
				if (!Args.TryGetVector(TEXT("start"), Start))
				{
					return FAIBridgeResult::Error(TEXT("start must be [x, y, z]."));
				}
				FVector End;
				if (!Args.TryGetVector(TEXT("end"), End))
				{
					FVector Direction(0.0, 0.0, -1.0);
					Args.TryGetVector(TEXT("direction"), Direction);
					End = Start + Direction.GetSafeNormal() * Args.GetNumber(TEXT("distance"), 10000.0);
				}
				FCollisionQueryParams Params(FName(TEXT("AIBridgeRaycast")), Args.GetBool(TEXT("trace_complex")));
				for (const FString& Ref : Args.GetStringArray(TEXT("ignore_actors")))
				{
					if (AActor* Ignored = AIBridge::FindActor(World, Ref))
					{
						Params.AddIgnoredActor(Ignored);
					}
				}
				FHitResult Hit;
				const bool bHit = World->LineTraceSingleByChannel(Hit, Start, End, ECC_Visibility, Params);
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetBoolField(TEXT("hit"), bHit);
				if (bHit)
				{
					Out->SetField(TEXT("location"), AIBridge::VectorToJson(Hit.ImpactPoint));
					Out->SetField(TEXT("normal"), AIBridge::VectorToJson(Hit.ImpactNormal));
					Out->SetNumberField(TEXT("distance"), Hit.Distance);
					if (AActor* HitActor = Hit.GetActor())
					{
						Out->SetStringField(TEXT("actor"), AIBridge::GetActorLabelOrName(HitActor));
					}
					if (UPrimitiveComponent* HitComponent = Hit.GetComponent())
					{
						Out->SetStringField(TEXT("component"), HitComponent->GetName());
					}
				}
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		return Set;
	}

	static FAIBridgeToolset MakeLevelToolset()
	{
		FAIBridgeToolset Set(TEXT("LevelTools"),
			TEXT("Levels (maps): info about the open level and its streaming sublevels, create new levels from templates, open levels, and save them."));

		Set.AddTool(TEXT("get_level_info"),
			TEXT("Describes the open level: name, package, unsaved changes, World Partition, world settings object, game mode override, actor count and streaming sublevels."),
			FAIBridgeSchema(),
			[](const FAIBridgeArgs&)
			{
				UWorld* World = AIBridge::GetEditorWorld();
				if (!World)
				{
					return FAIBridgeResult::Error(TEXT("No level is open."));
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("name"), World->GetMapName());
				Out->SetStringField(TEXT("package"), World->GetOutermost()->GetName());
				Out->SetBoolField(TEXT("unsaved_changes"), World->GetOutermost()->IsDirty());
				Out->SetBoolField(TEXT("world_partition"), World->GetWorldPartition() != nullptr);
				if (AWorldSettings* WorldSettings = World->GetWorldSettings())
				{
					Out->SetStringField(TEXT("world_settings"), WorldSettings->GetPathName());
					if (WorldSettings->DefaultGameMode)
					{
						Out->SetStringField(TEXT("game_mode_override"), WorldSettings->DefaultGameMode->GetPathName());
					}
				}
				int32 ActorCount = 0;
				for (TActorIterator<AActor> It(World); It; ++It)
				{
					++ActorCount;
				}
				Out->SetNumberField(TEXT("actor_count"), ActorCount);
				if (ULevel* Current = World->GetCurrentLevel())
				{
					Out->SetStringField(TEXT("current_level"), Current->GetOutermost()->GetName());
				}
				TArray<TSharedPtr<FJsonValue>> Streaming;
				for (ULevelStreaming* Level : World->GetStreamingLevels())
				{
					if (!Level)
					{
						continue;
					}
					TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
					Entry->SetStringField(TEXT("package"), Level->GetWorldAssetPackageName());
					Entry->SetBoolField(TEXT("loaded"), Level->IsLevelLoaded());
					Entry->SetBoolField(TEXT("visible"), Level->IsLevelVisible());
					Streaming.Add(MakeShared<FJsonValueObject>(Entry));
				}
				Out->SetArrayField(TEXT("streaming_levels"), Streaming);
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("open_level"),
			TEXT("Opens a level in the editor. By default saves modified levels and assets first so nothing is lost."),
			FAIBridgeSchema()
				.Str(TEXT("path"), TEXT("Level asset path, e.g. /Game/Maps/MainMenu."), true)
				.Bool(TEXT("save_first"), TEXT("Save modified levels and assets before switching. Default true.")),
			[](const FAIBridgeArgs& Args)
			{
				if (AIBridge::GetPIEWorld())
				{
					return FAIBridgeResult::Error(TEXT("Stop Play-In-Editor first (PlayTools.stop_play)."));
				}
				ULevelEditorSubsystem* LevelEditor = GEditor->GetEditorSubsystem<ULevelEditorSubsystem>();
				if (!LevelEditor)
				{
					return FAIBridgeResult::Error(TEXT("Level editor subsystem unavailable."));
				}
				if (Args.GetBool(TEXT("save_first"), true))
				{
					UEditorLoadingAndSavingUtils::SaveDirtyPackages(true, true);
				}
				const FString Path = AIBridge::ToPackageName(Args.GetString(TEXT("path")));
				if (!FPackageName::DoesPackageExist(Path))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Level %s does not exist. AssetTools.find_assets with class World lists levels."), *Path));
				}
				if (!LevelEditor->LoadLevel(Path))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Could not open %s."), *Path));
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Opened %s."), *Path));
			}).NoTransaction();

		Set.AddTool(TEXT("new_level"),
			TEXT("Creates a new level, saves it at the given path and opens it. Templates: empty, basic (floor, sky, light), open_world (World Partition), or a level path to copy."),
			FAIBridgeSchema()
				.Str(TEXT("path"), TEXT("Where to save the new level, e.g. /Game/Maps/Arena."), true)
				.Str(TEXT("template"), TEXT("empty (default), basic, open_world, or a level asset path."))
				.Bool(TEXT("save_first"), TEXT("Save modified levels and assets before switching. Default true.")),
			[](const FAIBridgeArgs& Args)
			{
				if (AIBridge::GetPIEWorld())
				{
					return FAIBridgeResult::Error(TEXT("Stop Play-In-Editor first (PlayTools.stop_play)."));
				}
				ULevelEditorSubsystem* LevelEditor = GEditor->GetEditorSubsystem<ULevelEditorSubsystem>();
				if (!LevelEditor)
				{
					return FAIBridgeResult::Error(TEXT("Level editor subsystem unavailable."));
				}
				if (Args.GetBool(TEXT("save_first"), true))
				{
					UEditorLoadingAndSavingUtils::SaveDirtyPackages(true, true);
				}
				const FString Path = AIBridge::ToPackageName(Args.GetString(TEXT("path")));
				if (FPackageName::DoesPackageExist(Path))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("%s already exists. Pick another path or open it with open_level."), *Path));
				}
				const FString Template = Args.GetString(TEXT("template"), TEXT("empty")).TrimStartAndEnd();
				bool bOk = false;
				if (Template.IsEmpty() || Template.Equals(TEXT("empty"), ESearchCase::IgnoreCase))
				{
					bOk = LevelEditor->NewLevel(Path);
				}
				else
				{
					FString TemplatePath = Template;
					if (Template.Equals(TEXT("basic"), ESearchCase::IgnoreCase))
					{
						TemplatePath = TEXT("/Engine/Maps/Templates/Template_Default");
					}
					else if (Template.Equals(TEXT("open_world"), ESearchCase::IgnoreCase))
					{
						TemplatePath = TEXT("/Engine/Maps/Templates/OpenWorld");
					}
					bOk = LevelEditor->NewLevelFromTemplate(Path, AIBridge::ToPackageName(TemplatePath));
				}
				if (!bOk)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Could not create %s (see the editor log)."), *Path));
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Created and opened %s."), *Path));
			}).NoTransaction();

		Set.AddTool(TEXT("save_level"),
			TEXT("Saves the open level. With path, saves it as a new level asset (needed for a level that was never saved). With all=true, saves every modified level."),
			FAIBridgeSchema()
				.Str(TEXT("path"), TEXT("Save as this level asset path, e.g. /Game/Maps/Arena."))
				.Bool(TEXT("all"), TEXT("Save every modified level, not just the current one.")),
			[](const FAIBridgeArgs& Args)
			{
				UWorld* World = AIBridge::GetEditorWorld();
				ULevelEditorSubsystem* LevelEditor = GEditor->GetEditorSubsystem<ULevelEditorSubsystem>();
				if (!World || !LevelEditor)
				{
					return FAIBridgeResult::Error(TEXT("No level is open."));
				}
				const FString Path = Args.GetString(TEXT("path"));
				if (!Path.IsEmpty())
				{
					const FString PackageName = AIBridge::ToPackageName(Path);
					if (!FPackageName::IsValidLongPackageName(PackageName))
					{
						return FAIBridgeResult::Error(FString::Printf(TEXT("'%s' is not a valid level path; use one like /Game/Maps/Arena."), *Path));
					}
					if (!UEditorLoadingAndSavingUtils::SaveMap(World, PackageName))
					{
						return FAIBridgeResult::Error(FString::Printf(TEXT("Could not save the level as %s."), *PackageName));
					}
					return FAIBridgeResult::Message(FString::Printf(TEXT("Saved the level as %s."), *PackageName));
				}
				if (FPackageName::IsTempPackage(World->GetOutermost()->GetName()))
				{
					return FAIBridgeResult::Error(TEXT("This level has never been saved. Give a path, e.g. {\"path\": \"/Game/Maps/MyLevel\"}."));
				}
				const bool bOk = Args.GetBool(TEXT("all")) ? LevelEditor->SaveAllDirtyLevels() : LevelEditor->SaveCurrentLevel();
				return bOk ? FAIBridgeResult::Message(TEXT("Saved.")) : FAIBridgeResult::Error(TEXT("Save failed (is the file read-only or checked out by someone else?)."));
			}).NoTransaction();

		return Set;
	}
}

namespace AIBridgeTools
{
	void RegisterActorTools(FAIBridgeToolRegistry& Registry)
	{
		Registry.RegisterToolset(AIBridgeActorToolsPrivate::MakeActorToolset());
		Registry.RegisterToolset(AIBridgeActorToolsPrivate::MakeLevelToolset());
	}
}
