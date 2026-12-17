using UnrealBuildTool;

public class UnrealAIBridge : ModuleRules
{
	public UnrealAIBridge(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"Json",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"ApplicationCore",
			"AssetRegistry",
			"AssetTools",
			"BlueprintGraph",
			"ContentBrowser",
			"DeveloperSettings",
			"EditorFramework",
			"EditorSubsystem",
			"HTTP",
			"HTTPServer",
			"ImageWrapper",
			"InputCore",
			"JsonUtilities",
			"LevelEditor",
			"MaterialEditor",
			"Projects",
			"PythonScriptPlugin",
			"RenderCore",
			"Settings",
			"Slate",
			"SlateCore",
			"Sockets",
			"ToolMenus",
			"UnrealEd",
			"WorkspaceMenuStructure",
		});

		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			PrivateDependencyModuleNames.Add("LiveCoding");
			PrivateDefinitions.Add("AIBRIDGE_WITH_LIVE_CODING=1");
		}
		else
		{
			PrivateDefinitions.Add("AIBRIDGE_WITH_LIVE_CODING=0");
		}
	}
}
