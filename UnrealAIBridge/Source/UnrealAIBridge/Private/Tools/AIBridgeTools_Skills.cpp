#include "Tools/AIBridgeToolsets.h"

#include "AIBridgeToolRegistry.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Util/AIBridgeUtils.h"

namespace AIBridgeSkillToolsPrivate
{
	struct FSkill
	{
		FString Name;
		FString Description;
		FString Instructions;
		FString Path;
		FString Source;
	};

	static FString ProjectSkillsDir()
	{
		return AIBridge::GetProjectDir() + TEXT("AgentSkills");
	}

	static bool IsValidSkillName(const FString& Name)
	{
		if (Name.IsEmpty() || Name.Len() > 64)
		{
			return false;
		}
		for (const TCHAR Char : Name)
		{
			if (!FChar::IsAlnum(Char) && Char != TEXT('-') && Char != TEXT('_'))
			{
				return false;
			}
		}
		return true;
	}

	static FString Unquote(const FString& In)
	{
		FString Out = In.TrimStartAndEnd();
		if (Out.Len() >= 2 && ((Out.StartsWith(TEXT("\"")) && Out.EndsWith(TEXT("\""))) || (Out.StartsWith(TEXT("'")) && Out.EndsWith(TEXT("'")))))
		{
			Out = Out.Mid(1, Out.Len() - 2).Replace(TEXT("\\\""), TEXT("\""));
		}
		return Out;
	}

	static bool ParseSkillFile(const FString& FilePath, const FString& Source, FSkill& Out)
	{
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *FilePath))
		{
			return false;
		}
		Text.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
		Out.Path = FilePath;
		Out.Source = Source;
		Out.Name = FPaths::GetCleanFilename(FPaths::GetPath(FilePath));
		Out.Instructions = Text;

		if (Text.StartsWith(TEXT("---\n")))
		{
			const int32 End = Text.Find(TEXT("\n---"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 4);
			if (End != INDEX_NONE)
			{
				const FString Header = Text.Mid(4, End - 4);
				int32 BodyStart = End + 4;
				if (Text.IsValidIndex(BodyStart) && Text[BodyStart] == TEXT('\n'))
				{
					++BodyStart;
				}
				Out.Instructions = Text.Mid(BodyStart).TrimStartAndEnd();
				TArray<FString> Lines;
				Header.ParseIntoArrayLines(Lines);
				for (const FString& Line : Lines)
				{
					FString Key, Value;
					if (Line.Split(TEXT(":"), &Key, &Value))
					{
						Key = Key.TrimStartAndEnd().ToLower();
						if (Key == TEXT("name"))
						{
							Out.Name = Unquote(Value);
						}
						else if (Key == TEXT("description"))
						{
							Out.Description = Unquote(Value);
						}
					}
				}
			}
		}
		return true;
	}

	static TArray<FSkill> DiscoverSkills()
	{
		TArray<TPair<FString, FString>> Roots;
		Roots.Emplace(ProjectSkillsDir(), TEXT("project"));
		for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPlugins())
		{
			const FString Dir = FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("AgentSkills"));
			if (IFileManager::Get().DirectoryExists(*Dir))
			{
				Roots.Emplace(Dir, FString::Printf(TEXT("plugin:%s"), *Plugin->GetName()));
			}
		}

		TArray<FSkill> Skills;
		for (const TPair<FString, FString>& Root : Roots)
		{
			if (!IFileManager::Get().DirectoryExists(*Root.Key))
			{
				continue;
			}
			TArray<FString> Files;
			IFileManager::Get().FindFilesRecursive(Files, *Root.Key, TEXT("SKILL.md"), true, false);
			Files.Sort();
			for (const FString& File : Files)
			{
				FSkill Skill;
				if (ParseSkillFile(File, Root.Value, Skill))
				{
					Skills.Add(MoveTemp(Skill));
				}
			}
		}
		return Skills;
	}

	static FString ComposeSkillFile(const FString& Name, const FString& Description, const FString& Instructions)
	{
		return FString::Printf(TEXT("---\nname: %s\ndescription: \"%s\"\n---\n\n%s\n"), *Name, *Description.Replace(TEXT("\""), TEXT("\\\"")).Replace(TEXT("\n"), TEXT(" ")), *Instructions.TrimStartAndEnd());
	}

	static FAIBridgeToolset MakeSkillToolset()
	{
		FAIBridgeToolset Set(TEXT("AgentSkillToolset"),
			TEXT("Project Agent Skills: named instructions that capture this project's conventions and workflows (naming, folder layout, how things are built here). Check ListSkills when starting unfamiliar work and follow any skill that applies. Skills are SKILL.md files in <Project>/AgentSkills/<name>/ and in plugins' AgentSkills folders."));

		Set.AddTool(TEXT("ListSkills"),
			TEXT("Lists the available skills with their descriptions."),
			FAIBridgeSchema(),
			[](const FAIBridgeArgs&)
			{
				TArray<TSharedPtr<FJsonValue>> Out;
				for (const FSkill& Skill : DiscoverSkills())
				{
					TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
					Entry->SetStringField(TEXT("name"), Skill.Name);
					Entry->SetStringField(TEXT("description"), Skill.Description);
					Entry->SetStringField(TEXT("source"), Skill.Source);
					Out.Add(MakeShared<FJsonValueObject>(Entry));
				}
				return FAIBridgeResult::Success(MakeShared<FJsonValueArray>(Out));
			}).ReadOnly();

		Set.AddTool(TEXT("GetSkills"),
			TEXT("Returns the full instructions of one or more skills."),
			FAIBridgeSchema().StrArray(TEXT("names"), TEXT("Skill names from ListSkills."), true),
			[](const FAIBridgeArgs& Args)
			{
				TArray<FString> Names = Args.GetStringArray(TEXT("names"));
				if (Names.Num() == 0)
				{
					Names = Args.GetStringArray(TEXT("name"));
				}
				const TArray<FSkill> Skills = DiscoverSkills();
				TArray<TSharedPtr<FJsonValue>> Out;
				TArray<FString> Missing;
				for (const FString& Name : Names)
				{
					const FSkill* Found = Skills.FindByPredicate([&Name](const FSkill& Skill) { return Skill.Name.Equals(Name, ESearchCase::IgnoreCase); });
					if (!Found)
					{
						Missing.Add(Name);
						continue;
					}
					TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
					Entry->SetStringField(TEXT("name"), Found->Name);
					Entry->SetStringField(TEXT("description"), Found->Description);
					Entry->SetStringField(TEXT("instructions"), Found->Instructions);
					Entry->SetStringField(TEXT("source"), Found->Source);
					Out.Add(MakeShared<FJsonValueObject>(Entry));
				}
				if (Out.Num() == 0)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Skill(s) not found: %s. ListSkills shows the names."), *FString::Join(Missing, TEXT(", "))));
				}
				return FAIBridgeResult::Success(MakeShared<FJsonValueArray>(Out));
			}).ReadOnly();

		Set.AddTool(TEXT("CreateSkill"),
			TEXT("Creates a project skill in <Project>/AgentSkills/<name>/SKILL.md (version-control friendly)."),
			FAIBridgeSchema()
				.Str(TEXT("name"), TEXT("Skill name: letters, digits, - and _."), true)
				.Str(TEXT("description"), TEXT("One or two sentences: what the skill covers and when it applies."), true)
				.Str(TEXT("instructions"), TEXT("The guidance itself (Markdown)."), true),
			[](const FAIBridgeArgs& Args)
			{
				const FString Name = Args.GetString(TEXT("name"));
				if (!IsValidSkillName(Name))
				{
					return FAIBridgeResult::Error(TEXT("name may only contain letters, digits, - and _ (max 64)."));
				}
				if (DiscoverSkills().ContainsByPredicate([&Name](const FSkill& Skill) { return Skill.Name.Equals(Name, ESearchCase::IgnoreCase); }))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("A skill named %s already exists. Use UpdateSkill."), *Name));
				}
				const FString Path = ProjectSkillsDir() / Name / TEXT("SKILL.md");
				IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
				if (!FFileHelper::SaveStringToFile(ComposeSkillFile(Name, Args.GetString(TEXT("description")), Args.GetString(TEXT("instructions"))), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Could not write %s."), *Path));
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Created %s"), *Path));
			}).NoTransaction();

		Set.AddTool(TEXT("UpdateSkill"),
			TEXT("Changes a skill's description and/or instructions."),
			FAIBridgeSchema()
				.Str(TEXT("name"), TEXT("Skill name."), true)
				.Str(TEXT("description"), TEXT("New description."))
				.Str(TEXT("instructions"), TEXT("New instructions.")),
			[](const FAIBridgeArgs& Args)
			{
				const FString Name = Args.GetString(TEXT("name"));
				const TArray<FSkill> Skills = DiscoverSkills();
				const FSkill* Found = Skills.FindByPredicate([&Name](const FSkill& Skill) { return Skill.Name.Equals(Name, ESearchCase::IgnoreCase); });
				if (!Found)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("No skill named %s."), *Name));
				}
				const FString Description = Args.Has(TEXT("description")) ? Args.GetString(TEXT("description")) : Found->Description;
				const FString Instructions = Args.Has(TEXT("instructions")) ? Args.GetString(TEXT("instructions")) : Found->Instructions;
				if (!FFileHelper::SaveStringToFile(ComposeSkillFile(Found->Name, Description, Instructions), *Found->Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Could not write %s."), *Found->Path));
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Updated %s"), *Found->Path));
			}).NoTransaction();

		Set.AddTool(TEXT("DeleteSkill"),
			TEXT("Deletes a project skill (skills shipped in plugins cannot be deleted here)."),
			FAIBridgeSchema().Str(TEXT("name"), TEXT("Skill name."), true),
			[](const FAIBridgeArgs& Args)
			{
				const FString Name = Args.GetString(TEXT("name"));
				const TArray<FSkill> Skills = DiscoverSkills();
				const FSkill* Found = Skills.FindByPredicate([&Name](const FSkill& Skill) { return Skill.Name.Equals(Name, ESearchCase::IgnoreCase) && Skill.Source == TEXT("project"); });
				if (!Found)
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("No project skill named %s."), *Name));
				}
				const FString Directory = FPaths::GetPath(Found->Path);
				if (!IFileManager::Get().DeleteDirectory(*Directory, false, true))
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("Could not delete %s."), *Directory));
				}
				return FAIBridgeResult::Message(FString::Printf(TEXT("Deleted %s"), *Directory));
			}).NoTransaction().Destructive();

		return Set;
	}
}

namespace AIBridgeTools
{
	void RegisterSkillTools(FAIBridgeToolRegistry& Registry)
	{
		Registry.RegisterToolset(AIBridgeSkillToolsPrivate::MakeSkillToolset());
	}
}
