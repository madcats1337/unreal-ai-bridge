#include "Tools/AIBridgeToolsets.h"

#include "AIBridgeToolRegistry.h"
#include "AssetRegistry/AssetData.h"
#include "ContentBrowserModule.h"
#include "Editor.h"
#include "Engine/World.h"
#include "FileHelpers.h"
#include "Framework/Notifications/NotificationManager.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "IContentBrowserSingleton.h"
#include "IPythonScriptPlugin.h"
#include "Misc/App.h"
#include "Misc/EngineVersion.h"
#include "Misc/OutputDeviceNull.h"
#include "Misc/OutputDevice.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Subsystems/EditorActorSubsystem.h"
#include "UnrealAIBridgeModule.h"
#include "Util/AIBridgeLogCapture.h"
#include "Util/AIBridgeUtils.h"
#include "Widgets/Notifications/SNotificationList.h"

namespace AIBridgeEditorToolsPrivate
{
	/** Collects what a console command prints. (FStringOutputDevice moved headers between engine versions.) */
	class FCommandOutput : public FOutputDevice
	{
	public:
		FString Text;

		virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (Message)
			{
				Text += Message;
				Text += TEXT("\n");
			}
		}
	};

	static TSharedPtr<FJsonValue> LogEntriesToJson(const TArray<FAIBridgeLogCapture::FEntry>& Entries)
	{
		TArray<TSharedPtr<FJsonValue>> Lines;
		for (const FAIBridgeLogCapture::FEntry& Entry : Entries)
		{
			TSharedPtr<FJsonObject> Line = MakeShared<FJsonObject>();
			Line->SetNumberField(TEXT("seq"), static_cast<double>(Entry.Sequence));
			Line->SetStringField(TEXT("verbosity"), FAIBridgeLogCapture::VerbosityToString(Entry.Verbosity));
			Line->SetStringField(TEXT("category"), Entry.Category.ToString());
			Line->SetStringField(TEXT("message"), Entry.Message);
			Lines.Add(MakeShared<FJsonValueObject>(Line));
		}
		return MakeShared<FJsonValueArray>(Lines);
	}

	static FAIBridgeToolset MakeEditorToolset()
	{
		FAIBridgeToolset Set(TEXT("EditorTools"),
			TEXT("General editor state and actions: editor and project info, selection in the level and Content Browser, focusing the viewport, opening asset editors, undo/redo, saving everything, and showing notifications to the user."));

		Set.AddTool(TEXT("get_editor_info"),
			TEXT("Returns the engine version, project name and paths, editor process id, current level, Play-In-Editor state, and which optional features (Python, Live Coding) are available."),
			FAIBridgeSchema(),
			[](const FAIBridgeArgs&)
			{
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("engine_version"), FEngineVersion::Current().ToString());
				Out->SetStringField(TEXT("project_name"), FApp::GetProjectName());
				Out->SetStringField(TEXT("project_file"), FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath()));
				Out->SetStringField(TEXT("project_dir"), AIBridge::GetProjectDir());
				Out->SetStringField(TEXT("engine_dir"), FPaths::ConvertRelativePathToFull(FPaths::EngineDir()));
				Out->SetNumberField(TEXT("process_id"), FPlatformProcess::GetCurrentProcessId());
				if (UWorld* World = AIBridge::GetEditorWorld())
				{
					Out->SetStringField(TEXT("level"), World->GetMapName());
					Out->SetStringField(TEXT("level_path"), World->GetOutermost()->GetName());
				}
				Out->SetBoolField(TEXT("playing"), AIBridge::GetPIEWorld() != nullptr);
				IPythonScriptPlugin* Python = IPythonScriptPlugin::Get();
				Out->SetBoolField(TEXT("python_available"), Python && Python->IsPythonAvailable());
				Out->SetBoolField(TEXT("live_coding_available"), AIBRIDGE_WITH_LIVE_CODING != 0);
				if (FUnrealAIBridgeModule::IsAvailable())
				{
					Out->SetStringField(TEXT("mcp_url"), FUnrealAIBridgeModule::Get().GetServerUrl());
				}
				if (GEditor)
				{
					if (UEditorActorSubsystem* Actors = GEditor->GetEditorSubsystem<UEditorActorSubsystem>())
					{
						Out->SetNumberField(TEXT("selected_actor_count"), Actors->GetSelectedLevelActors().Num());
					}
				}
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("get_selection"),
			TEXT("Returns the actors selected in the level and the assets selected in the Content Browser."),
			FAIBridgeSchema(),
			[](const FAIBridgeArgs&)
			{
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				TArray<TSharedPtr<FJsonValue>> Actors;
				if (UEditorActorSubsystem* ActorSubsystem = GEditor ? GEditor->GetEditorSubsystem<UEditorActorSubsystem>() : nullptr)
				{
					for (AActor* Actor : ActorSubsystem->GetSelectedLevelActors())
					{
						Actors.Add(MakeShared<FJsonValueObject>(AIBridge::DescribeActor(Actor, false)));
					}
				}
				Out->SetArrayField(TEXT("actors"), Actors);

				TArray<FAssetData> SelectedAssets;
				FContentBrowserModule& ContentBrowser = FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));
				ContentBrowser.Get().GetSelectedAssets(SelectedAssets);
				TArray<TSharedPtr<FJsonValue>> Assets;
				for (const FAssetData& Asset : SelectedAssets)
				{
					Assets.Add(MakeShared<FJsonValueObject>(AIBridge::DescribeAsset(Asset)));
				}
				Out->SetArrayField(TEXT("assets"), Assets);
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("select_actors"),
			TEXT("Selects actors in the level (replacing the selection unless add is true). An empty list clears the selection."),
			FAIBridgeSchema()
				.StrArray(TEXT("actors"), TEXT("Actor labels or names."))
				.Bool(TEXT("add"), TEXT("Add to the current selection instead of replacing it.")),
			[](const FAIBridgeArgs& Args)
			{
				UEditorActorSubsystem* ActorSubsystem = GEditor ? GEditor->GetEditorSubsystem<UEditorActorSubsystem>() : nullptr;
				if (!ActorSubsystem)
				{
					return FAIBridgeResult::Error(TEXT("Editor actor subsystem unavailable."));
				}
				const TArray<FString> Refs = Args.GetStringArray(TEXT("actors"));
				TArray<AActor*> Actors;
				if (Refs.Num() > 0)
				{
					FString Error;
					if (!AIBridge::FindActors(AIBridge::GetEditorWorld(), Refs, Actors, Error))
					{
						return FAIBridgeResult::Error(Error);
					}
				}
				if (Args.GetBool(TEXT("add")))
				{
					for (AActor* Actor : Actors)
					{
						ActorSubsystem->SetActorSelectionState(Actor, true);
					}
				}
				else
				{
					ActorSubsystem->SetSelectedLevelActors(Actors);
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("%d actor(s) selected."), ActorSubsystem->GetSelectedLevelActors().Num()));
			}).NoTransaction();

		Set.AddTool(TEXT("select_assets"),
			TEXT("Shows and selects assets in the Content Browser."),
			FAIBridgeSchema().StrArray(TEXT("assets"), TEXT("Asset paths, e.g. /Game/Meshes/SM_Rock."), true),
			[](const FAIBridgeArgs& Args)
			{
				TArray<UObject*> Objects;
				TArray<FString> Missing;
				for (const FString& Path : Args.GetStringArray(TEXT("assets")))
				{
					if (UObject* Asset = AIBridge::LoadAssetByPath(Path))
					{
						Objects.Add(Asset);
					}
					else
					{
						Missing.Add(Path);
					}
				}
				if (Missing.Num() > 0)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Asset(s) not found: %s"), *FString::Join(Missing, TEXT(", "))));
				}
				if (GEditor)
				{
					GEditor->SyncBrowserToObjects(Objects);
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Showing %d asset(s) in the Content Browser."), Objects.Num()));
			}).NoTransaction();

		Set.AddTool(TEXT("focus_actors"),
			TEXT("Moves the level viewport camera to frame the given actors."),
			FAIBridgeSchema().StrArray(TEXT("actors"), TEXT("Actor labels or names."), true),
			[](const FAIBridgeArgs& Args)
			{
				TArray<AActor*> Actors;
				FString Error;
				if (!AIBridge::FindActors(AIBridge::GetEditorWorld(), Args.GetStringArray(TEXT("actors")), Actors, Error))
				{
					return FAIBridgeResult::Error(Error);
				}
				GEditor->MoveViewportCamerasToActor(Actors, false);
				return FAIBridgeResult::Message(TEXT("Viewport moved."));
			}).NoTransaction();

		Set.AddTool(TEXT("open_asset_editor"),
			TEXT("Opens the editor for an asset (Blueprint editor, material editor, etc.) so the user can see it."),
			FAIBridgeSchema().Str(TEXT("asset"), TEXT("Asset path."), true),
			[](const FAIBridgeArgs& Args)
			{
				UObject* Asset = AIBridge::LoadAssetByPath(Args.GetString(TEXT("asset")));
				if (!Asset)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Asset not found: %s"), *Args.GetString(TEXT("asset"))));
				}
				UAssetEditorSubsystem* AssetEditors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				if (!AssetEditors || !AssetEditors->OpenEditorForAsset(Asset))
				{
					return FAIBridgeResult::Error(TEXT("Could not open an editor for this asset."));
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Opened %s."), *Asset->GetPathName()));
			}).NoTransaction();

		Set.AddTool(TEXT("close_asset_editors"),
			TEXT("Closes the editors for one asset, or every open asset editor if no asset is given."),
			FAIBridgeSchema().Str(TEXT("asset"), TEXT("Asset path. Omit to close all asset editors.")),
			[](const FAIBridgeArgs& Args)
			{
				UAssetEditorSubsystem* AssetEditors = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
				if (!AssetEditors)
				{
					return FAIBridgeResult::Error(TEXT("Asset editor subsystem unavailable."));
				}
				const FString Path = Args.GetString(TEXT("asset"));
				if (Path.IsEmpty())
				{
					AssetEditors->CloseAllAssetEditors();
					return FAIBridgeResult::Message(TEXT("Closed all asset editors."));
				}
				UObject* Asset = AIBridge::LoadAssetByPath(Path);
				if (!Asset)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Asset not found: %s"), *Path));
				}
				AssetEditors->CloseAllEditorsForAsset(Asset);
				return FAIBridgeResult::Message(FString::Printf(TEXT("Closed editors for %s."), *Asset->GetPathName()));
			}).NoTransaction();

		Set.AddTool(TEXT("undo"),
			TEXT("Undoes the last editor transactions (AI tool calls are undoable, each as one step)."),
			FAIBridgeSchema().Int(TEXT("count"), TEXT("How many steps to undo. Default 1.")),
			[](const FAIBridgeArgs& Args)
			{
				const int32 Count = FMath::Clamp(Args.GetInt(TEXT("count"), 1), 1, 100);
				int32 Done = 0;
				for (; Done < Count; ++Done)
				{
					if (!GEditor->UndoTransaction())
					{
						break;
					}
				}
				AIBridge::RedrawViewports();
				return FAIBridgeResult::Message(FString::Printf(TEXT("Undid %d step(s)."), Done));
			}).NoTransaction();

		Set.AddTool(TEXT("redo"),
			TEXT("Redoes transactions that were undone."),
			FAIBridgeSchema().Int(TEXT("count"), TEXT("How many steps to redo. Default 1.")),
			[](const FAIBridgeArgs& Args)
			{
				const int32 Count = FMath::Clamp(Args.GetInt(TEXT("count"), 1), 1, 100);
				int32 Done = 0;
				for (; Done < Count; ++Done)
				{
					if (!GEditor->RedoTransaction())
					{
						break;
					}
				}
				AIBridge::RedrawViewports();
				return FAIBridgeResult::Message(FString::Printf(TEXT("Redid %d step(s)."), Done));
			}).NoTransaction();

		Set.AddTool(TEXT("save_all"),
			TEXT("Saves every modified level and asset without prompting."),
			FAIBridgeSchema()
				.Bool(TEXT("levels"), TEXT("Save modified levels. Default true."))
				.Bool(TEXT("assets"), TEXT("Save modified assets. Default true.")),
			[](const FAIBridgeArgs& Args)
			{
				bool bOk = true;
				FString Note;
				if (Args.GetBool(TEXT("assets"), true))
				{
					bOk &= UEditorLoadingAndSavingUtils::SaveDirtyPackages(false, true);
				}
				if (Args.GetBool(TEXT("levels"), true))
				{
					// A level that was never saved has no file name, and there is nobody to ask for one.
					UWorld* World = AIBridge::GetEditorWorld();
					if (World && FPackageName::IsTempPackage(World->GetOutermost()->GetName()))
					{
						Note = TEXT(" The open level has never been saved, so it was skipped: save it with LevelTools.save_level and a path.");
					}
					else
					{
						bOk &= UEditorLoadingAndSavingUtils::SaveDirtyPackages(true, false);
					}
				}
				return bOk
					? FAIBridgeResult::Message(TEXT("Saved.") + Note)
					: FAIBridgeResult::Error(TEXT("Some packages could not be saved (read-only, or checked out by someone else?).") + Note);
			}).NoTransaction();

		Set.AddTool(TEXT("notify"),
			TEXT("Shows a toast notification in the editor, e.g. to tell the user what you finished."),
			FAIBridgeSchema()
				.Str(TEXT("message"), TEXT("Text to show."), true)
				.Enum(TEXT("type"), { TEXT("info"), TEXT("success"), TEXT("error") }, TEXT("Notification style. Default info."))
				.Num(TEXT("seconds"), TEXT("How long it stays on screen. Default 5.")),
			[](const FAIBridgeArgs& Args)
			{
				FNotificationInfo Info(FText::FromString(Args.GetString(TEXT("message"))));
				Info.ExpireDuration = FMath::Clamp(static_cast<float>(Args.GetNumber(TEXT("seconds"), 5.0)), 1.0f, 60.0f);
				Info.bUseLargeFont = false;
				TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info);
				const FString Type = Args.GetString(TEXT("type"), TEXT("info"));
				if (Item.IsValid())
				{
					if (Type == TEXT("success"))
					{
						Item->SetCompletionState(SNotificationItem::CS_Success);
					}
					else if (Type == TEXT("error"))
					{
						Item->SetCompletionState(SNotificationItem::CS_Fail);
					}
				}
				return FAIBridgeResult::Message(TEXT("Shown."));
			}).ReadOnly();

		return Set;
	}

	static FAIBridgeToolset MakeConsoleToolset()
	{
		FAIBridgeToolset Set(TEXT("ConsoleTools"),
			TEXT("The Unreal console: run any console command (stat, show flags, viewmode, r.* settings, cheats during play) and read, write or search console variables."));

		Set.AddTool(TEXT("execute_console_command"),
			TEXT("Runs a console command as if typed into the editor console and returns its output plus anything it logged."),
			FAIBridgeSchema()
				.Str(TEXT("command"), TEXT("The command, e.g. \"stat fps\" or \"r.ScreenPercentage 75\"."), true)
				.Enum(TEXT("world"), { TEXT("editor"), TEXT("pie") }, TEXT("Run in the level editor (default) or in the running game.")),
			[](const FAIBridgeArgs& Args)
			{
				const FString Command = Args.GetString(TEXT("command"));
				if (Command.IsEmpty())
				{
					return FAIBridgeResult::Error(TEXT("command is empty."));
				}
				FString WorldError;
				UWorld* World = AIBridge::GetWorld(Args.GetString(TEXT("world")), WorldError);
				if (!World)
				{
					return FAIBridgeResult::Error(WorldError);
				}

				const uint64 LogStart = FAIBridgeLogCapture::Get().GetNextSequence();
				FString Output;
				bool bHandled = false;
				if (World->WorldType == EWorldType::PIE)
				{
					if (APlayerController* Controller = World->GetFirstPlayerController())
					{
						Output = Controller->ConsoleCommand(Command, true);
						bHandled = true;
					}
				}
				if (!bHandled)
				{
					FCommandOutput Device;
					bHandled = GEditor->Exec(World, *Command, Device);
					Output = Device.Text;
				}

				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetBoolField(TEXT("recognized"), bHandled);
				Out->SetStringField(TEXT("output"), Output.Left(20000));
				const TArray<FAIBridgeLogCapture::FEntry> Logged = FAIBridgeLogCapture::Get().GetEntries(LogStart, ELogVerbosity::Log, 200);
				Out->SetField(TEXT("log"), LogEntriesToJson(Logged));
				return FAIBridgeResult::Success(Out);
			}).NoTransaction();

		Set.AddTool(TEXT("get_console_variable"),
			TEXT("Reads a console variable."),
			FAIBridgeSchema().Str(TEXT("name"), TEXT("Variable name, e.g. r.ScreenPercentage."), true),
			[](const FAIBridgeArgs& Args)
			{
				const FString Name = Args.GetString(TEXT("name"));
				IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(*Name);
				if (!Variable)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("No console variable named %s. find_console_objects searches by name."), *Name));
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("name"), Name);
				Out->SetStringField(TEXT("value"), Variable->GetString());
				Out->SetStringField(TEXT("help"), FString(Variable->GetHelp()).Left(500));
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("set_console_variable"),
			TEXT("Sets a console variable for this editor session."),
			FAIBridgeSchema()
				.Str(TEXT("name"), TEXT("Variable name."), true)
				.Str(TEXT("value"), TEXT("New value."), true),
			[](const FAIBridgeArgs& Args)
			{
				const FString Name = Args.GetString(TEXT("name"));
				IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(*Name);
				if (!Variable)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("No console variable named %s."), *Name));
				}
				Variable->Set(*Args.GetString(TEXT("value")), ECVF_SetByConsole);
				return FAIBridgeResult::Message(FString::Printf(TEXT("%s = %s"), *Name, *Variable->GetString()));
			}).NoTransaction();

		Set.AddTool(TEXT("find_console_objects"),
			TEXT("Searches console commands and variables whose name contains the given text."),
			FAIBridgeSchema()
				.Str(TEXT("contains"), TEXT("Text to search for, e.g. \"Lumen\"."), true)
				.Int(TEXT("limit"), TEXT("Maximum results. Default 50.")),
			[](const FAIBridgeArgs& Args)
			{
				const FString Contains = Args.GetString(TEXT("contains"));
				const int32 Limit = FMath::Clamp(Args.GetInt(TEXT("limit"), 50), 1, 500);
				TArray<TSharedPtr<FJsonValue>> Found;
				IConsoleManager::Get().ForEachConsoleObjectThatContains(FConsoleObjectVisitor::CreateLambda([&Found, Limit](const TCHAR* Name, IConsoleObject* Object)
				{
					if (Found.Num() >= Limit || !Object)
					{
						return;
					}
					TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
					Entry->SetStringField(TEXT("name"), Name);
					const bool bIsVariable = Object->AsVariable() != nullptr;
					Entry->SetStringField(TEXT("kind"), bIsVariable ? TEXT("variable") : TEXT("command"));
					if (bIsVariable)
					{
						Entry->SetStringField(TEXT("value"), Object->AsVariable()->GetString());
					}
					FString Help = Object->GetHelp();
					int32 NewLine = INDEX_NONE;
					if (Help.FindChar(TEXT('\n'), NewLine))
					{
						Help.LeftInline(NewLine);
					}
					Entry->SetStringField(TEXT("help"), Help.Left(200));
					Found.Add(MakeShared<FJsonValueObject>(Entry));
				}), *Contains);
				return FAIBridgeResult::Success(MakeShared<FJsonValueArray>(Found));
			}).ReadOnly();

		return Set;
	}

	static FAIBridgeToolset MakeLogToolset()
	{
		FAIBridgeToolset Set(TEXT("LogTools"),
			TEXT("Reads the editor's Output Log: recent messages filtered by severity, category or text. Use it to check what happened after an action."));

		Set.AddTool(TEXT("get_log"),
			TEXT("Returns recent Output Log lines, oldest first. Each line has a seq number; pass since_seq to read only newer lines."),
			FAIBridgeSchema()
				.Int(TEXT("count"), TEXT("Maximum lines. Default 100."))
				.Enum(TEXT("min_severity"), { TEXT("error"), TEXT("warning"), TEXT("display"), TEXT("log"), TEXT("verbose") }, TEXT("Least severe level to include. Default log."))
				.Str(TEXT("category"), TEXT("Only categories containing this text, e.g. LogBlueprint."))
				.Str(TEXT("contains"), TEXT("Only lines containing this text."))
				.Int(TEXT("since_seq"), TEXT("Only lines with seq greater than or equal to this.")),
			[](const FAIBridgeArgs& Args)
			{
				const int32 Count = FMath::Clamp(Args.GetInt(TEXT("count"), 100), 1, 2000);
				const ELogVerbosity::Type MaxVerbosity = FAIBridgeLogCapture::ParseVerbosity(Args.GetString(TEXT("min_severity"), TEXT("log")), ELogVerbosity::Log);
				const uint64 Since = static_cast<uint64>(FMath::Max(0.0, Args.GetNumber(TEXT("since_seq"), 0.0)));
				const TArray<FAIBridgeLogCapture::FEntry> Entries = FAIBridgeLogCapture::Get().GetEntries(Since, MaxVerbosity, Count, Args.GetString(TEXT("category")), Args.GetString(TEXT("contains")));
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetField(TEXT("lines"), LogEntriesToJson(Entries));
				Out->SetNumberField(TEXT("next_seq"), static_cast<double>(FAIBridgeLogCapture::Get().GetNextSequence()));
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		return Set;
	}
}

namespace AIBridgeTools
{
	void RegisterEditorTools(FAIBridgeToolRegistry& Registry)
	{
		Registry.RegisterToolset(AIBridgeEditorToolsPrivate::MakeEditorToolset());
		Registry.RegisterToolset(AIBridgeEditorToolsPrivate::MakeConsoleToolset());
		Registry.RegisterToolset(AIBridgeEditorToolsPrivate::MakeLogToolset());
	}
}
