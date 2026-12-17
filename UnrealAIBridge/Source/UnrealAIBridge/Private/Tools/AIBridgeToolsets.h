#pragma once

#include "CoreMinimal.h"

class FAIBridgeToolRegistry;

/** Registration functions for the built-in toolsets. */
namespace AIBridgeTools
{
	/** EditorTools, ConsoleTools, LogTools */
	void RegisterEditorTools(FAIBridgeToolRegistry& Registry);
	/** ObjectTools */
	void RegisterObjectTools(FAIBridgeToolRegistry& Registry);
	/** ActorTools, LevelTools */
	void RegisterActorTools(FAIBridgeToolRegistry& Registry);
	/** AssetTools */
	void RegisterAssetTools(FAIBridgeToolRegistry& Registry);
	/** BlueprintTools */
	void RegisterBlueprintTools(FAIBridgeToolRegistry& Registry);
	/** MaterialTools */
	void RegisterMaterialTools(FAIBridgeToolRegistry& Registry);
	/** ViewportTools, PlayTools */
	void RegisterViewportTools(FAIBridgeToolRegistry& Registry);
	/** PythonTools */
	void RegisterPythonTools(FAIBridgeToolRegistry& Registry);
	/** ProjectTools, LiveCodingToolset */
	void RegisterProjectTools(FAIBridgeToolRegistry& Registry);
	/** AgentSkillToolset */
	void RegisterSkillTools(FAIBridgeToolRegistry& Registry);

	inline void RegisterAll(FAIBridgeToolRegistry& Registry)
	{
		RegisterEditorTools(Registry);
		RegisterObjectTools(Registry);
		RegisterActorTools(Registry);
		RegisterAssetTools(Registry);
		RegisterBlueprintTools(Registry);
		RegisterMaterialTools(Registry);
		RegisterViewportTools(Registry);
		RegisterPythonTools(Registry);
		RegisterProjectTools(Registry);
		RegisterSkillTools(Registry);
	}
}
