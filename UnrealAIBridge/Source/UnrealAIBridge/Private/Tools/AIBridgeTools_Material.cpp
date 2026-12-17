#include "Tools/AIBridgeToolsets.h"

#include "AIBridgeToolRegistry.h"
#include "Components/PrimitiveComponent.h"
#include "Editor.h"
#include "Engine/StaticMesh.h"
#include "Subsystems/EditorAssetSubsystem.h"
#include "Engine/Texture.h"
#include "GameFramework/Actor.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterface.h"
#include "SceneTypes.h"
#include "Util/AIBridgeReflection.h"
#include "Util/AIBridgeUtils.h"

namespace AIBridgeMaterialToolsPrivate
{
	static UMaterial* LoadMaterial(const FString& Ref, FString& OutError)
	{
		UMaterial* Material = Cast<UMaterial>(AIBridge::LoadAssetByPath(Ref));
		if (!Material)
		{
			FString Ignored;
			Material = Cast<UMaterial>(AIBridge::ResolveObject(Ref, nullptr, Ignored));
		}
		if (!Material)
		{
			OutError = FString::Printf(TEXT("Material '%s' not found (material instances are edited with set_instance_parameters)."), *Ref);
		}
		return Material;
	}

	static UMaterialInstanceConstant* LoadInstance(const FString& Ref, FString& OutError)
	{
		UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(AIBridge::LoadAssetByPath(Ref));
		if (!Instance)
		{
			FString Ignored;
			Instance = Cast<UMaterialInstanceConstant>(AIBridge::ResolveObject(Ref, nullptr, Ignored));
		}
		if (!Instance)
		{
			OutError = FString::Printf(TEXT("Material instance '%s' not found."), *Ref);
		}
		return Instance;
	}

	static UMaterialExpression* FindExpression(UMaterial* Material, const FString& Name)
	{
		for (UMaterialExpression* Expression : Material->GetExpressions())
		{
			if (Expression && (Expression->GetName().Equals(Name, ESearchCase::IgnoreCase) || (!Expression->GetParameterName().IsNone() && Expression->GetParameterName().ToString().Equals(Name, ESearchCase::IgnoreCase))))
			{
				return Expression;
			}
		}
		return nullptr;
	}

	static bool ParseMaterialProperty(const FString& InName, EMaterialProperty& Out)
	{
		static const TMap<FString, FString> Aliases =
		{
			{ TEXT("emissive"), TEXT("MP_EmissiveColor") },
			{ TEXT("ao"), TEXT("MP_AmbientOcclusion") },
			{ TEXT("wpo"), TEXT("MP_WorldPositionOffset") },
			{ TEXT("subsurface"), TEXT("MP_SubsurfaceColor") },
			{ TEXT("diffuse"), TEXT("MP_BaseColor") },
			{ TEXT("albedo"), TEXT("MP_BaseColor") },
		};
		FString Name = InName.Replace(TEXT(" "), TEXT(""));
		if (const FString* Alias = Aliases.Find(Name.ToLower()))
		{
			Name = *Alias;
		}
		if (!Name.StartsWith(TEXT("MP_")))
		{
			Name = TEXT("MP_") + Name;
		}
		const UEnum* Enum = StaticEnum<EMaterialProperty>();
		const int64 Value = Enum ? Enum->GetValueByNameString(Name) : INDEX_NONE;
		if (Value == INDEX_NONE)
		{
			return false;
		}
		Out = static_cast<EMaterialProperty>(Value);
		return true;
	}

	static UClass* ResolveExpressionClass(const FString& Name, FString& OutError)
	{
		FString Ignored;
		if (!Name.StartsWith(TEXT("/")) && !Name.StartsWith(TEXT("MaterialExpression")))
		{
			if (UClass* Class = AIBridge::ResolveClass(TEXT("MaterialExpression") + Name, Ignored, UMaterialExpression::StaticClass()))
			{
				return Class;
			}
		}
		return AIBridge::ResolveClass(Name, OutError, UMaterialExpression::StaticClass());
	}

	static TSharedPtr<FJsonObject> DescribeExpression(UMaterial* Material, UMaterialExpression* Expression)
	{
		TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("name"), Expression->GetName());
		FString ClassName = Expression->GetClass()->GetName();
		ClassName.RemoveFromStart(TEXT("MaterialExpression"));
		Out->SetStringField(TEXT("class"), ClassName);
		Out->SetNumberField(TEXT("x"), Expression->MaterialExpressionEditorX);
		Out->SetNumberField(TEXT("y"), Expression->MaterialExpressionEditorY);
		if (!Expression->GetParameterName().IsNone())
		{
			Out->SetStringField(TEXT("parameter_name"), Expression->GetParameterName().ToString());
		}
		if (!Expression->Desc.IsEmpty())
		{
			Out->SetStringField(TEXT("desc"), Expression->Desc);
		}

		TArray<FString> OutputNames;
		for (const FExpressionOutput& Output : Expression->GetOutputs())
		{
			OutputNames.Add(Output.OutputName.IsNone() ? FString() : Output.OutputName.ToString());
		}
		Out->SetField(TEXT("outputs"), AIBridge::StringArrayToJson(OutputNames));

		const TArray<FString> InputNames = UMaterialEditingLibrary::GetMaterialExpressionInputNames(Expression);
		const TArray<UMaterialExpression*> InputNodes = UMaterialEditingLibrary::GetInputsForMaterialExpression(Material, Expression);
		TArray<TSharedPtr<FJsonValue>> Inputs;
		for (int32 Index = 0; Index < InputNames.Num(); ++Index)
		{
			TSharedPtr<FJsonObject> Input = MakeShared<FJsonObject>();
			Input->SetStringField(TEXT("name"), InputNames[Index]);
			UMaterialExpression* Source = InputNodes.IsValidIndex(Index) ? InputNodes[Index] : nullptr;
			if (Source)
			{
				FString SourceOutput;
				UMaterialEditingLibrary::GetInputNodeOutputNameForMaterialExpression(Expression, Source, SourceOutput);
				Input->SetStringField(TEXT("from"), Source->GetName());
				Input->SetStringField(TEXT("from_output"), SourceOutput);
			}
			Inputs.Add(MakeShared<FJsonValueObject>(Input));
		}
		Out->SetArrayField(TEXT("inputs"), Inputs);
		return Out;
	}

	static bool JsonToLinearColor(const TSharedPtr<FJsonValue>& Value, FLinearColor& Out)
	{
		if (!Value.IsValid())
		{
			return false;
		}
		if (Value->Type == EJson::Array)
		{
			const TArray<TSharedPtr<FJsonValue>>& Items = Value->AsArray();
			double C[4] = { 0.0, 0.0, 0.0, 1.0 };
			for (int32 Index = 0; Index < FMath::Min(4, Items.Num()); ++Index)
			{
				if (!FAIBridgeArgs::JsonToNumber(Items[Index], C[Index]))
				{
					return false;
				}
			}
			Out = FLinearColor(C[0], C[1], C[2], C[3]);
			return Items.Num() >= 3;
		}
		if (Value->Type == EJson::Object)
		{
			const TSharedPtr<FJsonObject> Obj = Value->AsObject();
			double R = 0, G = 0, B = 0, A = 1;
			Obj->TryGetNumberField(TEXT("R"), R);
			Obj->TryGetNumberField(TEXT("G"), G);
			Obj->TryGetNumberField(TEXT("B"), B);
			Obj->TryGetNumberField(TEXT("A"), A);
			Out = FLinearColor(R, G, B, A);
			return true;
		}
		if (Value->Type == EJson::String)
		{
			return Out.InitFromString(Value->AsString());
		}
		return false;
	}

	static FAIBridgeToolset MakeMaterialToolset()
	{
		FAIBridgeToolset Set(TEXT("MaterialTools"),
			TEXT("Materials and material instances: read a material's node graph and outputs, add/connect/delete expression nodes, wire them to material outputs (BaseColor, Roughness, Normal, Emissive...), recompile, read and set material instance parameters, and assign materials to actors or meshes. Create materials and instances with AssetTools.create_asset."));

		Set.AddTool(TEXT("get_material"),
			TEXT("Describes a material's expression graph (nodes, their inputs and what feeds them) and which node drives each material output; or, for a material instance, its parent and parameter values."),
			FAIBridgeSchema().Str(TEXT("material"), TEXT("Material or material instance path."), true),
			[](const FAIBridgeArgs& Args)
			{
				const FString Ref = Args.GetString(TEXT("material"));
				UObject* Object = AIBridge::LoadAssetByPath(Ref);
				if (UMaterialInstanceConstant* Instance = Cast<UMaterialInstanceConstant>(Object))
				{
					TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
					Out->SetStringField(TEXT("path"), Instance->GetPathName());
					Out->SetStringField(TEXT("parent"), Instance->Parent ? Instance->Parent->GetPathName() : TEXT("None"));
					TSharedPtr<FJsonObject> Scalars = MakeShared<FJsonObject>();
					TSharedPtr<FJsonObject> Vectors = MakeShared<FJsonObject>();
					TSharedPtr<FJsonObject> Textures = MakeShared<FJsonObject>();
					TSharedPtr<FJsonObject> Switches = MakeShared<FJsonObject>();
					TArray<FName> Names;
					UMaterialEditingLibrary::GetScalarParameterNames(Instance, Names);
					for (const FName& Name : Names)
					{
						Scalars->SetNumberField(Name.ToString(), UMaterialEditingLibrary::GetMaterialInstanceScalarParameterValue(Instance, Name));
					}
					Names.Reset();
					UMaterialEditingLibrary::GetVectorParameterNames(Instance, Names);
					for (const FName& Name : Names)
					{
						const FLinearColor Color = UMaterialEditingLibrary::GetMaterialInstanceVectorParameterValue(Instance, Name);
						TArray<TSharedPtr<FJsonValue>> Rgba = { MakeShared<FJsonValueNumber>(Color.R), MakeShared<FJsonValueNumber>(Color.G), MakeShared<FJsonValueNumber>(Color.B), MakeShared<FJsonValueNumber>(Color.A) };
						Vectors->SetArrayField(Name.ToString(), Rgba);
					}
					Names.Reset();
					UMaterialEditingLibrary::GetTextureParameterNames(Instance, Names);
					for (const FName& Name : Names)
					{
						UTexture* Texture = UMaterialEditingLibrary::GetMaterialInstanceTextureParameterValue(Instance, Name);
						Textures->SetStringField(Name.ToString(), Texture ? Texture->GetPathName() : TEXT("None"));
					}
					Names.Reset();
					UMaterialEditingLibrary::GetStaticSwitchParameterNames(Instance, Names);
					for (const FName& Name : Names)
					{
						Switches->SetBoolField(Name.ToString(), UMaterialEditingLibrary::GetMaterialInstanceStaticSwitchParameterValue(Instance, Name));
					}
					Out->SetObjectField(TEXT("scalar_parameters"), Scalars);
					Out->SetObjectField(TEXT("vector_parameters"), Vectors);
					Out->SetObjectField(TEXT("texture_parameters"), Textures);
					Out->SetObjectField(TEXT("static_switch_parameters"), Switches);
					return FAIBridgeResult::Success(Out);
				}

				FString Error;
				UMaterial* Material = Cast<UMaterial>(Object);
				if (!Material)
				{
					Material = LoadMaterial(Ref, Error);
				}
				if (!Material)
				{
					return FAIBridgeResult::Error(Error);
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetStringField(TEXT("path"), Material->GetPathName());
				for (const TCHAR* PropertyName : { TEXT("MaterialDomain"), TEXT("BlendMode"), TEXT("TwoSided"), TEXT("ShadingModel") })
				{
					AIBridgeReflection::FPropertyTarget Target;
					FString Ignored;
					if (AIBridgeReflection::ResolvePropertyPath(Material, PropertyName, Target, Ignored))
					{
						Out->SetField(PropertyName, AIBridgeReflection::ValueToJson(Target.Property, Target.ValuePtr));
					}
				}
				TArray<TSharedPtr<FJsonValue>> Expressions;
				for (UMaterialExpression* Expression : Material->GetExpressions())
				{
					if (Expression)
					{
						Expressions.Add(MakeShared<FJsonValueObject>(DescribeExpression(Material, Expression)));
					}
				}
				Out->SetArrayField(TEXT("expressions"), Expressions);

				TSharedPtr<FJsonObject> Outputs = MakeShared<FJsonObject>();
				const EMaterialProperty Properties[] = { MP_BaseColor, MP_Metallic, MP_Specular, MP_Roughness, MP_Anisotropy, MP_EmissiveColor, MP_Opacity, MP_OpacityMask, MP_Normal, MP_Tangent, MP_WorldPositionOffset, MP_SubsurfaceColor, MP_AmbientOcclusion, MP_Refraction, MP_PixelDepthOffset };
				const UEnum* PropertyEnum = StaticEnum<EMaterialProperty>();
				for (const EMaterialProperty Property : Properties)
				{
					if (UMaterialExpression* Source = UMaterialEditingLibrary::GetMaterialPropertyInputNode(Material, Property))
					{
						const FString OutputName = UMaterialEditingLibrary::GetMaterialPropertyInputNodeOutputName(Material, Property);
						FString Key = PropertyEnum ? PropertyEnum->GetNameStringByValue(static_cast<int64>(Property)) : FString::FromInt(static_cast<int32>(Property));
						Key.RemoveFromStart(TEXT("MP_"));
						Outputs->SetStringField(Key, OutputName.IsEmpty() ? Source->GetName() : FString::Printf(TEXT("%s:%s"), *Source->GetName(), *OutputName));
					}
				}
				Out->SetObjectField(TEXT("material_outputs"), Outputs);
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("add_expression"),
			TEXT("Adds an expression node to a material. Class names may omit the MaterialExpression prefix: Constant, Constant3Vector, ScalarParameter, VectorParameter, TextureSample, TextureSampleParameter2D, TextureCoordinate, Multiply, Add, Lerp, Fresnel, Panner, Time, Sine, Power, Clamp, OneMinus, ComponentMask, AppendVector, WorldPosition, Noise..."),
			FAIBridgeSchema()
				.Str(TEXT("material"), TEXT("Material path."), true)
				.Str(TEXT("class"), TEXT("Expression class."), true)
				.Int(TEXT("x"), TEXT("Node X position (outputs are on the right; the material result node sits at 0, so use negative x)."))
				.Int(TEXT("y"), TEXT("Node Y position."))
				.Obj(TEXT("properties"), TEXT("Node properties, e.g. {\"ParameterName\": \"Tint\", \"DefaultValue\": [1,0,0,1]} or {\"Constant\": [0.2,0.4,0.8]} or {\"Texture\": \"/Game/T_Rock\"}.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UMaterial* Material = LoadMaterial(Args.GetString(TEXT("material")), Error);
				if (!Material)
				{
					return FAIBridgeResult::Error(Error);
				}
				UClass* Class = ResolveExpressionClass(Args.GetString(TEXT("class")), Error);
				if (!Class)
				{
					return FAIBridgeResult::Error(Error);
				}
				Material->Modify();
				UMaterialExpression* Expression = UMaterialEditingLibrary::CreateMaterialExpression(Material, Class, Args.GetInt(TEXT("x"), -400), Args.GetInt(TEXT("y"), 0));
				if (!Expression)
				{
					return FAIBridgeResult::Error(TEXT("Could not create the expression."));
				}
				TArray<FString> Errors;
				if (const TSharedPtr<FJsonObject> Properties = Args.GetJsonObject(TEXT("properties")))
				{
					for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Properties->Values)
					{
						FString SetError;
						if (!AIBridgeReflection::SetPropertyByPath(Expression, Pair.Key, Pair.Value, SetError))
						{
							Errors.Add(FString::Printf(TEXT("%s: %s"), *Pair.Key, *SetError));
						}
					}
				}
				Material->MarkPackageDirty();
				TSharedPtr<FJsonObject> Out = DescribeExpression(Material, Expression);
				if (Errors.Num() > 0)
				{
					Out->SetField(TEXT("property_errors"), AIBridge::StringArrayToJson(Errors));
				}
				return FAIBridgeResult::Success(Out);
			});

		Set.AddTool(TEXT("connect_expressions"),
			TEXT("Connects an output of one expression to an input of another. Empty output/input names mean the first one. Texture samples output RGB, R, G, B, A; Lerp inputs are A, B, Alpha."),
			FAIBridgeSchema()
				.Str(TEXT("material"), TEXT("Material path."), true)
				.Str(TEXT("from"), TEXT("Source expression name (or parameter name)."), true)
				.Str(TEXT("from_output"), TEXT("Source output name. Empty for the first."))
				.Str(TEXT("to"), TEXT("Target expression name."), true)
				.Str(TEXT("to_input"), TEXT("Target input name. Empty for the first.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UMaterial* Material = LoadMaterial(Args.GetString(TEXT("material")), Error);
				if (!Material)
				{
					return FAIBridgeResult::Error(Error);
				}
				UMaterialExpression* From = FindExpression(Material, Args.GetString(TEXT("from")));
				UMaterialExpression* To = FindExpression(Material, Args.GetString(TEXT("to")));
				if (!From || !To)
				{
					return FAIBridgeResult::Error(TEXT("Expression not found. get_material lists the node names."));
				}
				Material->Modify();
				if (!UMaterialEditingLibrary::ConnectMaterialExpressions(From, Args.GetString(TEXT("from_output")), To, Args.GetString(TEXT("to_input"))))
				{
					return FAIBridgeResult::Error(TEXT("Connection failed: check the output and input names with get_material."));
				}
				Material->MarkPackageDirty();
				return FAIBridgeResult::Message(TEXT("Connected. Call recompile_material when done editing."));
			});

		Set.AddTool(TEXT("connect_to_output"),
			TEXT("Connects an expression output to a material output: BaseColor, Metallic, Specular, Roughness, Anisotropy, EmissiveColor, Opacity, OpacityMask, Normal, Tangent, WorldPositionOffset, SubsurfaceColor, AmbientOcclusion, Refraction, PixelDepthOffset."),
			FAIBridgeSchema()
				.Str(TEXT("material"), TEXT("Material path."), true)
				.Str(TEXT("from"), TEXT("Source expression name."), true)
				.Str(TEXT("from_output"), TEXT("Source output name. Empty for the first."))
				.Str(TEXT("output"), TEXT("Material output, e.g. BaseColor."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UMaterial* Material = LoadMaterial(Args.GetString(TEXT("material")), Error);
				if (!Material)
				{
					return FAIBridgeResult::Error(Error);
				}
				UMaterialExpression* From = FindExpression(Material, Args.GetString(TEXT("from")));
				if (!From)
				{
					return FAIBridgeResult::Error(TEXT("Expression not found. get_material lists the node names."));
				}
				EMaterialProperty Property;
				if (!ParseMaterialProperty(Args.GetString(TEXT("output")), Property))
				{
					return FAIBridgeResult::Error(TEXT("Unknown material output."));
				}
				Material->Modify();
				if (!UMaterialEditingLibrary::ConnectMaterialProperty(From, Args.GetString(TEXT("from_output")), Property))
				{
					return FAIBridgeResult::Error(TEXT("Connection failed (does this output exist for the material's domain and shading model?)."));
				}
				Material->MarkPackageDirty();
				return FAIBridgeResult::Message(TEXT("Connected. Call recompile_material when done editing."));
			});

		Set.AddTool(TEXT("delete_expression"),
			TEXT("Deletes an expression node from a material."),
			FAIBridgeSchema()
				.Str(TEXT("material"), TEXT("Material path."), true)
				.Str(TEXT("expression"), TEXT("Expression name."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UMaterial* Material = LoadMaterial(Args.GetString(TEXT("material")), Error);
				if (!Material)
				{
					return FAIBridgeResult::Error(Error);
				}
				UMaterialExpression* Expression = FindExpression(Material, Args.GetString(TEXT("expression")));
				if (!Expression)
				{
					return FAIBridgeResult::Error(TEXT("Expression not found."));
				}
				Material->Modify();
				UMaterialEditingLibrary::DeleteMaterialExpression(Material, Expression);
				Material->MarkPackageDirty();
				return FAIBridgeResult::Message(TEXT("Deleted."));
			}).Destructive();

		Set.AddTool(TEXT("recompile_material"),
			TEXT("Recompiles a material after graph edits so the changes show up, optionally tidying the node layout first."),
			FAIBridgeSchema()
				.Str(TEXT("material"), TEXT("Material path."), true)
				.Bool(TEXT("layout"), TEXT("Arrange the nodes automatically first."))
				.Bool(TEXT("save"), TEXT("Save afterwards. Default true.")),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UMaterial* Material = LoadMaterial(Args.GetString(TEXT("material")), Error);
				if (!Material)
				{
					return FAIBridgeResult::Error(Error);
				}
				if (Args.GetBool(TEXT("layout")))
				{
					UMaterialEditingLibrary::LayoutMaterialExpressions(Material);
				}
				UMaterialEditingLibrary::RecompileMaterial(Material);
				if (Args.GetBool(TEXT("save"), true) && GEditor)
				{
					if (UEditorAssetSubsystem* Assets = GEditor->GetEditorSubsystem<UEditorAssetSubsystem>())
					{
						Assets->SaveLoadedAsset(Material, false);
					}
				}
				return FAIBridgeResult::Message(TEXT("Recompiled."));
			}).NoTransaction();

		Set.AddTool(TEXT("set_instance_parameters"),
			TEXT("Sets parameters on a material instance. Types are detected from the parent: scalars take numbers, vectors [r, g, b, a] (0-1, may exceed 1 for HDR), textures an asset path, static switches true/false."),
			FAIBridgeSchema()
				.Str(TEXT("instance"), TEXT("Material instance path."), true)
				.Obj(TEXT("parameters"), TEXT("Map of parameter name to value, e.g. {\"Roughness\": 0.3, \"Tint\": [1, 0.5, 0, 1]}."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UMaterialInstanceConstant* Instance = LoadInstance(Args.GetString(TEXT("instance")), Error);
				if (!Instance)
				{
					return FAIBridgeResult::Error(Error);
				}
				const TSharedPtr<FJsonObject> Parameters = Args.GetJsonObject(TEXT("parameters"));
				if (!Parameters.IsValid())
				{
					return FAIBridgeResult::Error(TEXT("parameters must be an object."));
				}
				TArray<FName> Scalars, Vectors, Textures, Switches;
				UMaterialEditingLibrary::GetScalarParameterNames(Instance, Scalars);
				UMaterialEditingLibrary::GetVectorParameterNames(Instance, Vectors);
				UMaterialEditingLibrary::GetTextureParameterNames(Instance, Textures);
				UMaterialEditingLibrary::GetStaticSwitchParameterNames(Instance, Switches);

				Instance->Modify();
				TArray<FString> Applied, Errors;
				for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Parameters->Values)
				{
					const FName Name(*Pair.Key);
					bool bOk = false;
					if (Scalars.Contains(Name))
					{
						double Number = 0.0;
						bOk = FAIBridgeArgs::JsonToNumber(Pair.Value, Number) && UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(Instance, Name, static_cast<float>(Number));
					}
					else if (Vectors.Contains(Name))
					{
						FLinearColor Color;
						bOk = JsonToLinearColor(Pair.Value, Color) && UMaterialEditingLibrary::SetMaterialInstanceVectorParameterValue(Instance, Name, Color);
					}
					else if (Textures.Contains(Name))
					{
						UTexture* Texture = Cast<UTexture>(AIBridge::LoadAssetByPath(Pair.Value.IsValid() ? Pair.Value->AsString() : FString()));
						bOk = Texture && UMaterialEditingLibrary::SetMaterialInstanceTextureParameterValue(Instance, Name, Texture);
					}
					else if (Switches.Contains(Name))
					{
						bool bValue = false;
						bOk = Pair.Value.IsValid() && Pair.Value->TryGetBool(bValue) && UMaterialEditingLibrary::SetMaterialInstanceStaticSwitchParameterValue(Instance, Name, bValue);
					}
					else
					{
						Errors.Add(FString::Printf(TEXT("%s: no such parameter on the parent material"), *Pair.Key));
						continue;
					}
					(bOk ? Applied : Errors).Add(bOk ? Pair.Key : FString::Printf(TEXT("%s: could not set (wrong value type?)"), *Pair.Key));
				}
				UMaterialEditingLibrary::UpdateMaterialInstance(Instance);
				Instance->MarkPackageDirty();

				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetField(TEXT("applied"), AIBridge::StringArrayToJson(Applied));
				if (Errors.Num() > 0)
				{
					Out->SetField(TEXT("errors"), AIBridge::StringArrayToJson(Errors));
				}
				FAIBridgeResult Result = FAIBridgeResult::Success(Out);
				Result.bIsError = Applied.Num() == 0;
				return Result;
			});

		Set.AddTool(TEXT("set_instance_parent"),
			TEXT("Changes the parent material of a material instance."),
			FAIBridgeSchema()
				.Str(TEXT("instance"), TEXT("Material instance path."), true)
				.Str(TEXT("parent"), TEXT("New parent material or instance path."), true),
			[](const FAIBridgeArgs& Args)
			{
				FString Error;
				UMaterialInstanceConstant* Instance = LoadInstance(Args.GetString(TEXT("instance")), Error);
				if (!Instance)
				{
					return FAIBridgeResult::Error(Error);
				}
				UMaterialInterface* Parent = Cast<UMaterialInterface>(AIBridge::LoadAssetByPath(Args.GetString(TEXT("parent"))));
				if (!Parent)
				{
					return FAIBridgeResult::Error(TEXT("Parent material not found."));
				}
				Instance->Modify();
				UMaterialEditingLibrary::SetMaterialInstanceParent(Instance, Parent);
				UMaterialEditingLibrary::UpdateMaterialInstance(Instance);
				Instance->MarkPackageDirty();
				return FAIBridgeResult::Message(TEXT("Parent set."));
			});

		Set.AddTool(TEXT("assign_material"),
			TEXT("Assigns a material to a material slot of an actor's mesh component, or of a static mesh asset."),
			FAIBridgeSchema()
				.Str(TEXT("material"), TEXT("Material or material instance path."), true)
				.Str(TEXT("actor"), TEXT("Actor label (use this or mesh)."))
				.Str(TEXT("component"), TEXT("Component of the actor. Default: the first mesh component."))
				.Str(TEXT("mesh"), TEXT("Static mesh asset path, to change the mesh's own default material."))
				.Any(TEXT("slot"), TEXT("Material slot index or slot name. Default 0.")),
			[](const FAIBridgeArgs& Args)
			{
				UMaterialInterface* Material = Cast<UMaterialInterface>(AIBridge::LoadAssetByPath(Args.GetString(TEXT("material"))));
				if (!Material)
				{
					return FAIBridgeResult::Error(TEXT("Material not found."));
				}
				const FString SlotText = Args.GetString(TEXT("slot"), TEXT("0"));
				const bool bSlotIsIndex = SlotText.IsNumeric();
				const int32 SlotIndex = bSlotIsIndex ? FCString::Atoi(*SlotText) : INDEX_NONE;

				const FString MeshPath = Args.GetString(TEXT("mesh"));
				if (!MeshPath.IsEmpty())
				{
					UStaticMesh* Mesh = Cast<UStaticMesh>(AIBridge::LoadAssetByPath(MeshPath));
					if (!Mesh)
					{
						return FAIBridgeResult::Error(TEXT("Static mesh not found."));
					}
					const int32 Index = bSlotIsIndex ? SlotIndex : Mesh->GetMaterialIndex(FName(*SlotText));
					if (Index < 0 || Index >= Mesh->GetStaticMaterials().Num())
					{
						return FAIBridgeResult::Error(FString::Printf(TEXT("The mesh has %d material slot(s)."), Mesh->GetStaticMaterials().Num()));
					}
					Mesh->Modify();
					Mesh->SetMaterial(Index, Material);
					Mesh->MarkPackageDirty();
					return FAIBridgeResult::Message(FString::Printf(TEXT("Set slot %d of %s."), Index, *Mesh->GetName()));
				}

				FString Error;
				AActor* Actor = AIBridge::FindActor(AIBridge::GetEditorWorld(), Args.GetString(TEXT("actor")));
				if (!Actor)
				{
					return FAIBridgeResult::Error(TEXT("Give actor (a label in the level) or mesh (an asset path)."));
				}
				UPrimitiveComponent* Component = nullptr;
				const FString ComponentName = Args.GetString(TEXT("component"));
				if (!ComponentName.IsEmpty())
				{
					Component = Cast<UPrimitiveComponent>(AIBridge::FindComponent(Actor, ComponentName));
				}
				else
				{
					TInlineComponentArray<UPrimitiveComponent*> Primitives(Actor);
					for (UPrimitiveComponent* Primitive : Primitives)
					{
						if (Primitive && Primitive->GetNumMaterials() > 0)
						{
							Component = Primitive;
							break;
						}
					}
				}
				if (!Component)
				{
					return FAIBridgeResult::Error(TEXT("No mesh component with material slots found on the actor."));
				}
				const int32 Index = bSlotIsIndex ? SlotIndex : Component->GetMaterialIndex(FName(*SlotText));
				if (Index < 0 || Index >= Component->GetNumMaterials())
				{
					return FAIBridgeResult::Error(FString::Printf(TEXT("%s has %d material slot(s)."), *Component->GetName(), Component->GetNumMaterials()));
				}
				Component->Modify();
				Component->SetMaterial(Index, Material);
				AIBridge::RedrawViewports();
				return FAIBridgeResult::Message(FString::Printf(TEXT("Set slot %d of %s on %s."), Index, *Component->GetName(), *AIBridge::GetActorLabelOrName(Actor)));
			});

		return Set;
	}
}

namespace AIBridgeTools
{
	void RegisterMaterialTools(FAIBridgeToolRegistry& Registry)
	{
		Registry.RegisterToolset(AIBridgeMaterialToolsPrivate::MakeMaterialToolset());
	}
}
