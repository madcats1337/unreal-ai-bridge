#include "Tools/AIBridgeToolsets.h"

#include "AIBridgeToolRegistry.h"
#include "Containers/Ticker.h"
#include "Engine/DeveloperSettings.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Interfaces/IProjectManager.h"
#include "ISettingsCategory.h"
#include "ISettingsContainer.h"
#include "ISettingsModule.h"
#include "ISettingsSection.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "UObject/UObjectHash.h"
#include "UnrealEdMisc.h"
#include "Util/AIBridgeLogCapture.h"
#include "Util/AIBridgeUtils.h"

#if AIBRIDGE_WITH_LIVE_CODING
#include "ILiveCodingModule.h"
#endif

namespace AIBridgeProjectToolsPrivate
{
	static FString RelativeToProject(const FString& Absolute)
	{
		FString Relative = Absolute;
		FPaths::MakePathRelativeTo(Relative, *AIBridge::GetProjectDir());
		return Relative;
	}

	static bool IsSkippedDirectory(const FString& Path)
	{
		static const TCHAR* Skipped[] = { TEXT("/Intermediate/"), TEXT("/Saved/"), TEXT("/DerivedDataCache/"), TEXT("/Binaries/"), TEXT("/.git/"), TEXT("/.vs/") };
		for (const TCHAR* Dir : Skipped)
		{
			if (Path.Contains(Dir))
			{
				return true;
			}
		}
		return false;
	}

	static FAIBridgeToolset MakeProjectToolset()
	{
		FAIBridgeToolset Set(TEXT("ProjectTools"),
			TEXT("The project on disk and its configuration: list, read and write files (C++ source, config .ini, Python, text), list and enable plugins, find project/editor settings objects (then edit them with ObjectTools.set_properties and save_config), and restart the editor."));

		Set.AddTool(TEXT("list_files"),
			TEXT("Lists files and folders under a project folder. Paths are relative to the project folder."),
			FAIBridgeSchema()
				.Str(TEXT("path"), TEXT("Folder relative to the project, e.g. Source or Config. Default: the project folder."))
				.Str(TEXT("pattern"), TEXT("File name wildcard, e.g. *.cpp. Default *."))
				.Bool(TEXT("recursive"), TEXT("Include subfolders (skips Intermediate, Saved, Binaries, DerivedDataCache)."))
				.Int(TEXT("limit"), TEXT("Maximum entries. Default 500.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Directory, Error;
				if (!AIBridge::ResolveFilePath(Args.GetString(TEXT("path")), Directory, Error))
				{
					return FAIBridgeResult::Error(Error);
				}
				if (!IFileManager::Get().DirectoryExists(*Directory))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Folder not found: %s"), *Directory));
				}
				const FString Pattern = Args.GetString(TEXT("pattern"), TEXT("*"));
				const int32 Limit = FMath::Clamp(Args.GetInt(TEXT("limit"), 500), 1, 10000);
				const bool bInsideSkipped = IsSkippedDirectory(Directory + TEXT("/"));

				TArray<FString> Files;
				TArray<FString> Folders;
				if (Args.GetBool(TEXT("recursive")))
				{
					IFileManager::Get().FindFilesRecursive(Files, *Directory, *Pattern, true, false);
					if (!bInsideSkipped)
					{
						Files.RemoveAll([](const FString& File) { return IsSkippedDirectory(File); });
					}
				}
				else
				{
					TArray<FString> Names;
					IFileManager::Get().FindFiles(Names, *(Directory / Pattern), true, false);
					for (const FString& Name : Names)
					{
						Files.Add(Directory / Name);
					}
					Names.Reset();
					IFileManager::Get().FindFiles(Names, *(Directory / TEXT("*")), false, true);
					for (const FString& Name : Names)
					{
						Folders.Add(RelativeToProject(Directory / Name) + TEXT("/"));
					}
				}
				Files.Sort();
				TArray<FString> Relative;
				for (const FString& File : Files)
				{
					if (Relative.Num() >= Limit)
					{
						break;
					}
					Relative.Add(RelativeToProject(File));
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("folder"), Directory);
				if (Folders.Num() > 0)
				{
					Out->SetField(TEXT("folders"), AIBridge::StringArrayToJson(Folders));
				}
				Out->SetField(TEXT("files"), AIBridge::StringArrayToJson(Relative));
				Out->SetNumberField(TEXT("total_files"), Files.Num());
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("read_file"),
			TEXT("Reads a text file (relative to the project folder or absolute). Returns numbered lines."),
			FAIBridgeSchema()
				.Str(TEXT("path"), TEXT("File path."), true)
				.Int(TEXT("start_line"), TEXT("First line to return (1-based). Default 1."))
				.Int(TEXT("max_lines"), TEXT("Maximum lines. Default 2000.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Path, Error;
				if (!AIBridge::ResolveFilePath(Args.GetString(TEXT("path")), Path, Error))
				{
					return FAIBridgeResult::Error(Error);
				}
				if (IFileManager::Get().FileSize(*Path) > 8 * 1024 * 1024)
				{
					return FAIBridgeResult::Error(TEXT("File is larger than 8 MB."));
				}
				FString Text;
				if (!FFileHelper::LoadFileToString(Text, *Path))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Could not read %s."), *Path));
				}
				TArray<FString> Lines;
				Text.ParseIntoArrayLines(Lines, false);
				const int32 Start = FMath::Max(1, Args.GetInt(TEXT("start_line"), 1));
				const int32 Max = FMath::Clamp(Args.GetInt(TEXT("max_lines"), 2000), 1, 20000);
				FString Out = FString::Printf(TEXT("%s (%d lines)\n"), *Path, Lines.Num());
				for (int32 Index = Start - 1; Index < Lines.Num() && Index < Start - 1 + Max; ++Index)
				{
					Out += FString::Printf(TEXT("%6d\t%s\n"), Index + 1, *Lines[Index]);
				}
				return FAIBridgeResult::Message(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("write_file"),
			TEXT("Writes a text file (UTF-8), creating folders as needed. Use for C++ source, config .ini files, Python scripts and the like (not .uasset/.umap). After C++ changes call LiveCodingToolset.CompileLiveCoding."),
			FAIBridgeSchema()
				.Str(TEXT("path"), TEXT("File path relative to the project folder, or absolute."), true)
				.Str(TEXT("content"), TEXT("Full file content."), true)
				.Bool(TEXT("append"), TEXT("Append instead of overwriting.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Path, Error;
				if (!AIBridge::ResolveFilePath(Args.GetString(TEXT("path")), Path, Error))
				{
					return FAIBridgeResult::Error(Error);
				}
				const FString Extension = FPaths::GetExtension(Path).ToLower();
				if (Extension == TEXT("uasset") || Extension == TEXT("umap"))
				{
					return FAIBridgeResult::Error(TEXT("Binary asset files cannot be written as text. Use the asset tools."));
				}
				IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
				const bool bAppend = Args.GetBool(TEXT("append"));
				const FString Content = Args.GetString(TEXT("content"));
				if (!FFileHelper::SaveStringToFile(Content, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), bAppend ? FILEWRITE_Append : FILEWRITE_None))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Could not write %s (read-only or locked?)."), *Path));
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Wrote %d characters to %s"), Content.Len(), *Path));
			}).NoTransaction().Destructive();

		Set.AddTool(TEXT("list_plugins"),
			TEXT("Lists engine and project plugins with whether they are enabled."),
			FAIBridgeSchema()
				.Str(TEXT("contains"), TEXT("Only plugins whose name or friendly name contains this text."))
				.Bool(TEXT("enabled_only"), TEXT("Only enabled plugins.")),
			[](const FAIBridgeArgs& Args)
			{
				const FString Contains = Args.GetString(TEXT("contains"));
				const bool bEnabledOnly = Args.GetBool(TEXT("enabled_only"));
				TArray<TSharedRef<IPlugin>> Plugins = IPluginManager::Get().GetDiscoveredPlugins();
				Plugins.Sort([](const TSharedRef<IPlugin>& A, const TSharedRef<IPlugin>& B) { return A->GetName() < B->GetName(); });
				TArray<TSharedPtr<FJsonValue>> Out;
				for (const TSharedRef<IPlugin>& Plugin : Plugins)
				{
					const FPluginDescriptor& Descriptor = Plugin->GetDescriptor();
					if (bEnabledOnly && !Plugin->IsEnabled())
					{
						continue;
					}
					if (!Contains.IsEmpty() && !Plugin->GetName().Contains(Contains) && !Descriptor.FriendlyName.Contains(Contains))
					{
						continue;
					}
					TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
					Entry->SetStringField(TEXT("name"), Plugin->GetName());
					Entry->SetStringField(TEXT("friendly_name"), Descriptor.FriendlyName);
					Entry->SetBoolField(TEXT("enabled"), Plugin->IsEnabled());
					Entry->SetStringField(TEXT("category"), Descriptor.Category);
					Entry->SetStringField(TEXT("location"), Plugin->GetLoadedFrom() == EPluginLoadedFrom::Project ? TEXT("project") : TEXT("engine"));
					Out.Add(MakeShared<FJsonValueObject>(Entry));
				}
				return FAIBridgeResult::Success(MakeShared<FJsonValueArray>(Out));
			}).ReadOnly();

		Set.AddTool(TEXT("set_plugin_enabled"),
			TEXT("Enables or disables a plugin in the .uproject. Takes effect after an editor restart (restart_editor)."),
			FAIBridgeSchema()
				.Str(TEXT("name"), TEXT("Plugin name (not the friendly name)."), true)
				.Bool(TEXT("enabled"), TEXT("true to enable, false to disable."), true),
			[](const FAIBridgeArgs& Args)
			{
				const FString Name = Args.GetString(TEXT("name"));
				if (!IPluginManager::Get().FindPlugin(Name).IsValid())
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("No plugin named %s. list_plugins shows the names."), *Name));
				}
				FText FailReason;
				if (!IProjectManager::Get().SetPluginEnabled(Name, Args.GetBool(TEXT("enabled"), true), FailReason))
				{
					return FAIBridgeResult::Error(FailReason.ToString());
				}
				if (!IProjectManager::Get().SaveCurrentProjectToDisk(FailReason))
				{
					return FAIBridgeResult::Error(FailReason.ToString());
				}
				return FAIBridgeResult::Message(TEXT("Saved to the .uproject. Restart the editor for it to take effect."));
			}).NoTransaction();

		Set.AddTool(TEXT("list_settings"),
			TEXT("Lists project and editor settings objects (Project Settings and Editor Preferences pages) with the object path to read or change them with ObjectTools (use save_config=true to persist)."),
			FAIBridgeSchema().Str(TEXT("contains"), TEXT("Only settings whose class, section or category contains this text, e.g. Maps, Input, Rendering.")),
			[](const FAIBridgeArgs& Args)
			{
				const FString Contains = Args.GetString(TEXT("contains"));
				ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>(TEXT("Settings"));
				if (!SettingsModule)
				{
					return FAIBridgeResult::Error(TEXT("The Settings module is not loaded."));
				}

				// Walk the pages the Settings module shows, which covers classes that aren't UDeveloperSettings (e.g. Maps & Modes).
				TArray<TSharedPtr<FJsonValue>> Out;
				TArray<FName> ContainerNames;
				SettingsModule->GetContainerNames(ContainerNames);
				for (const FName& ContainerName : ContainerNames)
				{
					TSharedPtr<ISettingsContainer> Container = SettingsModule->GetContainer(ContainerName);
					if (!Container.IsValid())
					{
						continue;
					}
					const FString ContainerText = ContainerName == TEXT("Project") ? TEXT("Project Settings") : (ContainerName == TEXT("Editor") ? TEXT("Editor Preferences") : Container->GetDisplayName().ToString());
					TArray<TSharedPtr<ISettingsCategory>> Categories;
					Container->GetCategories(Categories);
					for (const TSharedPtr<ISettingsCategory>& Category : Categories)
					{
						if (!Category.IsValid())
						{
							continue;
						}
						TArray<TSharedPtr<ISettingsSection>> Sections;
						Category->GetSections(Sections, true);
						for (const TSharedPtr<ISettingsSection>& Section : Sections)
						{
							UObject* Settings = Section.IsValid() ? Section->GetSettingsObject().Get() : nullptr;
							if (!Settings)
							{
								continue;
							}
							const FString Page = FString::Printf(TEXT("%s > %s > %s"), *ContainerText, *Category->GetDisplayName().ToString(), *Section->GetDisplayName().ToString());
							UClass* Class = Settings->GetClass();
							if (!Contains.IsEmpty() && !Page.Contains(Contains) && !Class->GetName().Contains(Contains))
							{
								continue;
							}
							TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
							Entry->SetStringField(TEXT("page"), Page);
							Entry->SetStringField(TEXT("class"), Class->GetName());
							Entry->SetStringField(TEXT("object"), Settings->GetPathName());
							Entry->SetStringField(TEXT("config"), Class->ClassConfigName.ToString());
							Entry->SetStringField(TEXT("saved_to"), Class->HasAnyClassFlags(CLASS_DefaultConfig) ? TEXT("project (Config/Default*.ini, shared)") : TEXT("per user (Saved/Config)"));
							Out.Add(MakeShared<FJsonValueObject>(Entry));
						}
					}
				}
				return FAIBridgeResult::Success(MakeShared<FJsonValueArray>(Out));
			}).ReadOnly();

		Set.AddTool(TEXT("restart_editor"),
			TEXT("Saves everything and restarts the editor (needed after enabling plugins or adding new C++ classes). The MCP connection drops until the editor is back."),
			FAIBridgeSchema().Bool(TEXT("save"), TEXT("Save modified levels and assets first. Default true.")),
			[](const FAIBridgeArgs& Args)
			{
				if (Args.GetBool(TEXT("save"), true))
				{
					UEditorLoadingAndSavingUtils::SaveDirtyPackages(true, true);
				}
				// Give the response time to reach the client before the editor goes away.
				FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
				{
					FUnrealEdMisc::Get().RestartEditor(false);
					return false;
				}), 1.5f);
				return FAIBridgeResult::Message(TEXT("The editor will restart in a moment."));
			}).NoTransaction().Destructive();

		return Set;
	}

	static FAIBridgeToolset MakeLiveCodingToolset()
	{
		FAIBridgeToolset Set(TEXT("LiveCodingToolset"),
			TEXT("Rebuilds the project's C++ code from inside the running editor with Live Coding and reports the compiler output. Use after editing C++ files."));

		Set.AddTool(TEXT("CompileLiveCoding"),
			TEXT("Compiles changed C++ code with Live Coding and patches it into the running editor. Blocks until the compile finishes and returns the result and the Live Coding log. New UCLASSes, UPROPERTY changes and constructor changes may still need an editor restart."),
			FAIBridgeSchema(),
			[](const FAIBridgeArgs&)
			{
#if AIBRIDGE_WITH_LIVE_CODING
				ILiveCodingModule* LiveCoding = FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME);
				if (!LiveCoding)
				{
					return FAIBridgeResult::Error(TEXT("Live Coding is not available in this editor."));
				}
				if (!LiveCoding->IsEnabledForSession())
				{
					if (!LiveCoding->CanEnableForSession())
					{
						return FAIBridgeResult::Error(TEXT("Live Coding cannot be enabled in this session (is another editor using it, or is it turned off in Editor Preferences > Live Coding?)."));
					}
					LiveCoding->EnableForSession(true);
				}
				if (LiveCoding->IsCompiling())
				{
					return FAIBridgeResult::Error(TEXT("A Live Coding compile is already running."));
				}

				const uint64 LogStart = FAIBridgeLogCapture::Get().GetNextSequence();
				ELiveCodingCompileResult CompileResult = ELiveCodingCompileResult::NotStarted;
				LiveCoding->Compile(ELiveCodingCompileFlags::WaitForCompletion, &CompileResult);

				FString ResultText;
				bool bFailed = true;
				switch (CompileResult)
				{
				case ELiveCodingCompileResult::Success: ResultText = TEXT("success"); bFailed = false; break;
				case ELiveCodingCompileResult::NoChanges: ResultText = TEXT("no_changes"); bFailed = false; break;
				case ELiveCodingCompileResult::InProgress: ResultText = TEXT("in_progress"); bFailed = false; break;
				case ELiveCodingCompileResult::CompileStillActive: ResultText = TEXT("previous_compile_still_running"); break;
				case ELiveCodingCompileResult::NotStarted: ResultText = TEXT("not_started"); break;
				case ELiveCodingCompileResult::Failure: ResultText = TEXT("failure"); break;
				case ELiveCodingCompileResult::Cancelled: ResultText = TEXT("cancelled"); break;
				default: ResultText = TEXT("unknown"); break;
				}

				TArray<FString> LogLines;
				for (const FAIBridgeLogCapture::FEntry& Entry : FAIBridgeLogCapture::Get().GetEntries(LogStart, ELogVerbosity::Log, 300, TEXT("LiveCoding")))
				{
					LogLines.Add(Entry.Message);
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("result"), ResultText);
				Out->SetField(TEXT("log"), AIBridge::StringArrayToJson(LogLines));
				FAIBridgeResult Result = FAIBridgeResult::Success(Out);
				Result.bIsError = bFailed;
				return Result;
#else
				return FAIBridgeResult::Error(TEXT("Live Coding is only available on Windows."));
#endif
			}).NoTransaction();

		Set.AddTool(TEXT("GetLiveCodingStatus"),
			TEXT("Reports whether Live Coding is enabled, started, and compiling."),
			FAIBridgeSchema(),
			[](const FAIBridgeArgs&)
			{
#if AIBRIDGE_WITH_LIVE_CODING
				ILiveCodingModule* LiveCoding = FModuleManager::GetModulePtr<ILiveCodingModule>(LIVE_CODING_MODULE_NAME);
				if (!LiveCoding)
				{
					return FAIBridgeResult::Error(TEXT("Live Coding is not available in this editor."));
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetBoolField(TEXT("enabled_by_default"), LiveCoding->IsEnabledByDefault());
				Out->SetBoolField(TEXT("enabled_for_session"), LiveCoding->IsEnabledForSession());
				Out->SetBoolField(TEXT("can_enable"), LiveCoding->CanEnableForSession());
				Out->SetBoolField(TEXT("started"), LiveCoding->HasStarted());
				Out->SetBoolField(TEXT("compiling"), LiveCoding->IsCompiling());
				return FAIBridgeResult::Success(Out);
#else
				return FAIBridgeResult::Error(TEXT("Live Coding is only available on Windows."));
#endif
			}).ReadOnly();

		return Set;
	}
}

namespace AIBridgeTools
{
	void RegisterProjectTools(FAIBridgeToolRegistry& Registry)
	{
		Registry.RegisterToolset(AIBridgeProjectToolsPrivate::MakeProjectToolset());
		Registry.RegisterToolset(AIBridgeProjectToolsPrivate::MakeLiveCodingToolset());
	}
}
