#include "Tools/AIBridgeToolsets.h"

#include "AIBridgeSettings.h"
#include "AIBridgeToolRegistry.h"
#include "Editor.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "IAssetViewport.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Kismet/GameplayStatics.h"
#include "LevelEditor.h"
#include "LevelEditorViewport.h"
#include "Misc/Base64.h"
#include "Modules/ModuleManager.h"
#include "PlayInEditorDataTypes.h"
#include "SLevelViewport.h"
#include "Slate/SceneViewport.h"
#include "Subsystems/UnrealEditorSubsystem.h"
#include "UnrealClient.h"
#include "Util/AIBridgeUtils.h"
#include "Widgets/SWindow.h"

namespace AIBridgeViewportToolsPrivate
{
	static TSharedPtr<SLevelViewport> GetLevelViewport()
	{
		FLevelEditorModule& LevelEditor = FModuleManager::LoadModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
		return LevelEditor.GetFirstActiveLevelViewport();
	}

	static void Downscale(const TArray<FColor>& Source, int32 Width, int32 Height, int32 NewWidth, int32 NewHeight, TArray<FColor>& Out)
	{
		Out.SetNumUninitialized(NewWidth * NewHeight);
		const double ScaleX = static_cast<double>(Width) / NewWidth;
		const double ScaleY = static_cast<double>(Height) / NewHeight;
		for (int32 Y = 0; Y < NewHeight; ++Y)
		{
			const int32 Y0 = FMath::Clamp(FMath::FloorToInt(Y * ScaleY), 0, Height - 1);
			const int32 Y1 = FMath::Clamp(FMath::Max(Y0 + 1, FMath::FloorToInt((Y + 1) * ScaleY)), 1, Height);
			for (int32 X = 0; X < NewWidth; ++X)
			{
				const int32 X0 = FMath::Clamp(FMath::FloorToInt(X * ScaleX), 0, Width - 1);
				const int32 X1 = FMath::Clamp(FMath::Max(X0 + 1, FMath::FloorToInt((X + 1) * ScaleX)), 1, Width);
				uint32 R = 0, G = 0, B = 0, Count = 0;
				for (int32 SY = Y0; SY < Y1; ++SY)
				{
					for (int32 SX = X0; SX < X1; ++SX)
					{
						const FColor& Pixel = Source[SY * Width + SX];
						R += Pixel.R;
						G += Pixel.G;
						B += Pixel.B;
						++Count;
					}
				}
				Count = FMath::Max(Count, 1u);
				Out[Y * NewWidth + X] = FColor(static_cast<uint8>(R / Count), static_cast<uint8>(G / Count), static_cast<uint8>(B / Count), 255);
			}
		}
	}

	/** Renders a whole editor window (main frame, asset editor, dialog) into OutPixels. */
	static bool CaptureEditorWindow(const FString& TitleFilter, TArray<FColor>& OutPixels, int32& OutWidth, int32& OutHeight, FString& OutWindowTitle, TArray<FString>& OutTitles, FString& OutError)
	{
		if (!FSlateApplication::IsInitialized())
		{
			OutError = TEXT("The editor UI is not running.");
			return false;
		}

		TArray<TSharedRef<SWindow>> Windows;
		FSlateApplication::Get().GetAllVisibleWindowsOrdered(Windows);
		TArray<FString>& Titles = OutTitles;
		TSharedPtr<SWindow> Target;
		for (const TSharedRef<SWindow>& Window : Windows)
		{
			const FString Title = Window->GetTitle().ToString();
			if (Window->GetType() != EWindowType::Normal || Window->IsWindowMinimized() || Title.IsEmpty())
			{
				continue;
			}
			Titles.Add(Title);
			if (!TitleFilter.IsEmpty() && Title.Contains(TitleFilter))
			{
				Target = Window; // Windows come back to front: keep the front-most match.
			}
		}
		if (TitleFilter.IsEmpty())
		{
			Target = FGlobalTabmanager::Get()->GetRootWindow();
		}
		if (!Target.IsValid())
		{
			OutError = TitleFilter.IsEmpty()
				? FString(TEXT("The main editor window is not open."))
				: FString::Printf(TEXT("No open window has '%s' in its title. Open windows: %s"), *TitleFilter, *FString::Join(Titles, TEXT(", ")));
			return false;
		}
		if (Target->IsWindowMinimized())
		{
			OutError = TEXT("That window is minimized, so there is nothing to capture.");
			return false;
		}

		FIntVector Size(0, 0, 0);
		if (!FSlateApplication::Get().TakeScreenshot(Target.ToSharedRef(), OutPixels, Size) || Size.X <= 0 || Size.Y <= 0 || OutPixels.Num() < Size.X * Size.Y)
		{
			OutError = TEXT("Could not capture the window (the editor may be running without rendering).");
			return false;
		}
		OutPixels.SetNum(Size.X * Size.Y);
		OutWidth = Size.X;
		OutHeight = Size.Y;
		OutWindowTitle = Target->GetTitle().ToString();
		return true;
	}

	static FAIBridgeToolset MakeViewportToolset()
	{
		FAIBridgeToolset Set(TEXT("ViewportTools"),
			TEXT("See what the user sees: screenshot of the level viewport or the running game (returned as an image), and read or move the level viewport camera to look at anything."));

		Set.AddTool(TEXT("take_screenshot"),
			TEXT("Captures the level viewport, the running game, or a whole editor window (source=editor: Blueprint graphs, material editor, panels, dialogs) and returns it as an image so you can check your work visually. Combine with set_camera to look from any angle."),
			FAIBridgeSchema()
				.Enum(TEXT("source"), { TEXT("auto"), TEXT("level"), TEXT("pie"), TEXT("editor") }, TEXT("auto (default) captures the game while playing, otherwise the level viewport. editor captures the whole main editor window (or the one named by window)."))
				.Str(TEXT("window"), TEXT("With source=editor: capture the open window whose title contains this text, e.g. an asset editor in its own window. The result lists the open windows."))
				.Int(TEXT("max_width"), TEXT("Scale down to at most this width in pixels. Default from settings (1280)."))
				.Enum(TEXT("format"), { TEXT("jpeg"), TEXT("png") }, TEXT("Image format. Default jpeg.")),
			[](const FAIBridgeArgs& Args)
			{
				const FString Source = Args.GetString(TEXT("source"), TEXT("auto")).ToLower();
				TArray<FColor> Pixels;
				int32 Width = 0;
				int32 Height = 0;
				FString UsedSource;
				FString WindowTitle;
				TArray<FString> WindowTitles;
				if (Source == TEXT("editor"))
				{
					FString Error;
					if (!CaptureEditorWindow(Args.GetString(TEXT("window")), Pixels, Width, Height, WindowTitle, WindowTitles, Error))
					{
						return FAIBridgeResult::Error(Error);
					}
					UsedSource = TEXT("editor");
				}
				else
				{
					FViewport* Viewport = nullptr;
					if ((Source == TEXT("auto") || Source == TEXT("pie")) && GEditor->PlayWorld)
					{
						Viewport = GEditor->GetPIEViewport();
						UsedSource = TEXT("pie");
					}
					if (!Viewport)
					{
						if (Source == TEXT("pie"))
						{
							return FAIBridgeResult::Error(TEXT("Play-In-Editor is not running."));
						}
						if (TSharedPtr<SLevelViewport> LevelViewport = GetLevelViewport())
						{
							Viewport = LevelViewport->GetActiveViewport();
							UsedSource = TEXT("level");
						}
					}
					if (!Viewport)
					{
						Viewport = GEditor->GetActiveViewport();
					}
					if (!Viewport || Viewport->GetSizeXY().X <= 0 || Viewport->GetSizeXY().Y <= 0)
					{
						return FAIBridgeResult::Error(TEXT("No visible viewport to capture (is the level editor open and not minimized?)."));
					}

					// The editor stops redrawing in the background; render a fresh frame first.
					if (Viewport->GetClient())
					{
						Viewport->Invalidate();
						Viewport->Draw();
					}

					if (!Viewport->ReadPixels(Pixels) || Pixels.Num() == 0)
					{
						return FAIBridgeResult::Error(TEXT("Could not read the viewport pixels."));
					}
					Width = Viewport->GetSizeXY().X;
					Height = Viewport->GetSizeXY().Y;
					if (Pixels.Num() != Width * Height)
					{
						return FAIBridgeResult::Error(TEXT("Unexpected viewport pixel count."));
					}
				}
				for (FColor& Pixel : Pixels)
				{
					Pixel.A = 255;
				}

				const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
				const int32 MaxWidth = FMath::Clamp(Args.GetInt(TEXT("max_width"), Settings ? Settings->ScreenshotMaxWidth : 1280), 64, 4096);
				if (Width > MaxWidth)
				{
					const int32 NewWidth = MaxWidth;
					const int32 NewHeight = FMath::Max(1, FMath::RoundToInt(static_cast<double>(Height) * NewWidth / Width));
					TArray<FColor> Scaled;
					Downscale(Pixels, Width, Height, NewWidth, NewHeight, Scaled);
					Pixels = MoveTemp(Scaled);
					Width = NewWidth;
					Height = NewHeight;
				}

				const bool bPng = Args.GetString(TEXT("format"), TEXT("jpeg")).Equals(TEXT("png"), ESearchCase::IgnoreCase);
				IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
				TSharedPtr<IImageWrapper> Wrapper = ImageWrapperModule.CreateImageWrapper(bPng ? EImageFormat::PNG : EImageFormat::JPEG);
				if (!Wrapper.IsValid() || !Wrapper->SetRaw(Pixels.GetData(), static_cast<int64>(Pixels.Num()) * sizeof(FColor), Width, Height, ERGBFormat::BGRA, 8))
				{
					return FAIBridgeResult::Error(TEXT("Image encoding failed."));
				}
				const TArray64<uint8> Compressed = Wrapper->GetCompressed(bPng ? 0 : 85);
				const FString Base64 = FBase64::Encode(Compressed.GetData(), static_cast<uint32>(Compressed.Num()));

				TSharedPtr<FJsonObject> Info = MakeShared<FJsonObject>();
				Info->SetStringField(TEXT("source"), UsedSource.IsEmpty() ? TEXT("active") : UsedSource);
				Info->SetNumberField(TEXT("width"), Width);
				Info->SetNumberField(TEXT("height"), Height);
				if (UsedSource == TEXT("editor"))
				{
					Info->SetStringField(TEXT("window"), WindowTitle);
					TArray<TSharedPtr<FJsonValue>> TitleValues;
					for (const FString& Title : WindowTitles)
					{
						TitleValues.Add(MakeShared<FJsonValueString>(Title));
					}
					Info->SetArrayField(TEXT("windows"), TitleValues);
				}
				if (UsedSource == TEXT("level"))
				{
					if (UUnrealEditorSubsystem* EditorSubsystem = GEditor->GetEditorSubsystem<UUnrealEditorSubsystem>())
					{
						FVector Location;
						FRotator Rotation;
						if (EditorSubsystem->GetLevelViewportCameraInfo(Location, Rotation))
						{
							Info->SetField(TEXT("camera_location"), AIBridge::VectorToJson(Location));
							Info->SetField(TEXT("camera_rotation"), AIBridge::RotatorToJson(Rotation));
						}
					}
				}
				FAIBridgeResult Result = FAIBridgeResult::Success(Info);
				Result.AddImage(Base64, bPng ? TEXT("image/png") : TEXT("image/jpeg"));
				return Result;
			}).ReadOnly();

		Set.AddTool(TEXT("get_camera"),
			TEXT("Returns the level viewport camera location, rotation and field of view."),
			FAIBridgeSchema(),
			[](const FAIBridgeArgs&)
			{
				UUnrealEditorSubsystem* EditorSubsystem = GEditor->GetEditorSubsystem<UUnrealEditorSubsystem>();
				FVector Location;
				FRotator Rotation;
				if (!EditorSubsystem || !EditorSubsystem->GetLevelViewportCameraInfo(Location, Rotation))
				{
					return FAIBridgeResult::Error(TEXT("No level viewport."));
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetField(TEXT("location"), AIBridge::VectorToJson(Location));
				Out->SetField(TEXT("rotation"), AIBridge::RotatorToJson(Rotation));
				if (TSharedPtr<SLevelViewport> LevelViewport = GetLevelViewport())
				{
					Out->SetNumberField(TEXT("fov"), LevelViewport->GetLevelViewportClient().ViewFOV);
				}
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("set_camera"),
			TEXT("Moves the level viewport camera. Give a location and either a rotation or a point/actor to look at."),
			FAIBridgeSchema()
				.Vec3(TEXT("location"), TEXT("Camera location [x, y, z] in cm. Default: the current location."))
				.Vec3(TEXT("rotation"), TEXT("Camera rotation [pitch, yaw, roll] in degrees."))
				.Any(TEXT("look_at"), TEXT("A point [x, y, z] or an actor label to aim at."))
				.Num(TEXT("fov"), TEXT("Horizontal field of view in degrees.")),
			[](const FAIBridgeArgs& Args)
			{
				UUnrealEditorSubsystem* EditorSubsystem = GEditor->GetEditorSubsystem<UUnrealEditorSubsystem>();
				FVector Location;
				FRotator Rotation;
				if (!EditorSubsystem || !EditorSubsystem->GetLevelViewportCameraInfo(Location, Rotation))
				{
					return FAIBridgeResult::Error(TEXT("No level viewport."));
				}
				Args.TryGetVector(TEXT("location"), Location);
				Args.TryGetRotator(TEXT("rotation"), Rotation);
				if (Args.Has(TEXT("look_at")))
				{
					FVector Target;
					if (!FAIBridgeArgs::JsonToVector(Args.GetValue(TEXT("look_at")), Target))
					{
						AActor* Actor = AIBridge::FindActor(AIBridge::GetEditorWorld(), Args.GetString(TEXT("look_at")));
						if (!Actor)
						{
							return FAIBridgeResult::Error(TEXT("look_at must be [x, y, z] or an actor label."));
						}
						FVector Extent;
						Actor->GetActorBounds(false, Target, Extent);
					}
					Rotation = (Target - Location).Rotation();
				}
				EditorSubsystem->SetLevelViewportCameraInfo(Location, Rotation);
				if (TSharedPtr<SLevelViewport> LevelViewport = GetLevelViewport())
				{
					FLevelEditorViewportClient& Client = LevelViewport->GetLevelViewportClient();
					double Fov = 0.0;
					if (Args.TryGetNumber(TEXT("fov"), Fov))
					{
						Client.ViewFOV = FMath::Clamp(static_cast<float>(Fov), 5.0f, 170.0f);
					}
					Client.Invalidate();
				}
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetField(TEXT("location"), AIBridge::VectorToJson(Location));
				Out->SetField(TEXT("rotation"), AIBridge::RotatorToJson(Rotation));
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		return Set;
	}

	static FAIBridgeToolset MakePlayToolset()
	{
		FAIBridgeToolset Set(TEXT("PlayTools"),
			TEXT("Play-In-Editor: start the game in the viewport, in a new window or as Simulate, stop it, pause it, and read the play state (player pawn, game mode). Inspect or change the running game with the world=pie option of ActorTools, ObjectTools and ConsoleTools."));

		Set.AddTool(TEXT("start_play"),
			TEXT("Starts Play-In-Editor. The player spawns at the PlayerStart (at the world origin if the level has none) unless from_camera or location says otherwise. It begins on the next frame: check get_play_state before acting on the game."),
			FAIBridgeSchema()
				.Enum(TEXT("mode"), { TEXT("viewport"), TEXT("new_window"), TEXT("simulate") }, TEXT("Where to play. Default viewport."))
				.Bool(TEXT("from_camera"), TEXT("Spawn the player at the level viewport camera, like Play From Here."))
				.Vec3(TEXT("location"), TEXT("Spawn the player at this location instead."))
				.Vec3(TEXT("rotation"), TEXT("With location: the player's starting rotation [pitch, yaw, roll].")),
			[](const FAIBridgeArgs& Args)
			{
				if (GEditor->PlayWorld || GEditor->IsPlaySessionInProgress())
				{
					return FAIBridgeResult::Error(TEXT("A play session is already running. stop_play first."));
				}
				const FString Mode = Args.GetString(TEXT("mode"), TEXT("viewport")).ToLower();
				FRequestPlaySessionParams Params;
				if (Mode == TEXT("simulate"))
				{
					Params.WorldType = EPlaySessionWorldType::SimulateInEditor;
				}
				FVector StartLocation;
				FRotator StartRotation = FRotator::ZeroRotator;
				if (Args.TryGetVector(TEXT("location"), StartLocation))
				{
					Args.TryGetRotator(TEXT("rotation"), StartRotation);
					Params.StartLocation = StartLocation;
					Params.StartRotation = StartRotation;
				}
				else if (Args.GetBool(TEXT("from_camera")))
				{
					UUnrealEditorSubsystem* EditorSubsystem = GEditor->GetEditorSubsystem<UUnrealEditorSubsystem>();
					if (!EditorSubsystem || !EditorSubsystem->GetLevelViewportCameraInfo(StartLocation, StartRotation))
					{
						return FAIBridgeResult::Error(TEXT("No level viewport camera to start from."));
					}
					Params.StartLocation = StartLocation;
					Params.StartRotation = StartRotation;
				}
				if (Mode != TEXT("new_window"))
				{
					FLevelEditorModule& LevelEditor = FModuleManager::LoadModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
					TSharedPtr<IAssetViewport> ActiveViewport = LevelEditor.GetFirstActiveViewport();
					if (ActiveViewport.IsValid())
					{
						Params.DestinationSlateViewport = TWeakPtr<IAssetViewport>(ActiveViewport);
					}
				}
				GEditor->RequestPlaySession(Params);
				return FAIBridgeResult::Message(TEXT("Play requested; it starts on the next frame."));
			}).NoTransaction();

		Set.AddTool(TEXT("stop_play"),
			TEXT("Stops Play-In-Editor."),
			FAIBridgeSchema(),
			[](const FAIBridgeArgs&)
			{
				if (!GEditor->PlayWorld && !GEditor->IsPlaySessionInProgress())
				{
					return FAIBridgeResult::Message(TEXT("Not playing."));
				}
				GEditor->RequestEndPlayMap();
				return FAIBridgeResult::Message(TEXT("Stop requested."));
			}).NoTransaction();

		Set.AddTool(TEXT("get_play_state"),
			TEXT("Reports whether the game is running or simulating, whether it is paused, the game mode, and the player pawn's location."),
			FAIBridgeSchema(),
			[](const FAIBridgeArgs&)
			{
				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				UWorld* PlayWorld = GEditor->PlayWorld;
				Out->SetBoolField(TEXT("playing"), PlayWorld != nullptr);
				Out->SetBoolField(TEXT("starting"), GEditor->IsPlaySessionRequestQueued());
				Out->SetBoolField(TEXT("simulating"), GEditor->IsSimulateInEditorInProgress());
				if (PlayWorld)
				{
					Out->SetBoolField(TEXT("paused"), PlayWorld->IsPaused());
					Out->SetNumberField(TEXT("time_seconds"), PlayWorld->GetTimeSeconds());
					if (AGameModeBase* GameMode = PlayWorld->GetAuthGameMode())
					{
						Out->SetStringField(TEXT("game_mode"), GameMode->GetClass()->GetName());
					}
					if (APlayerController* Controller = PlayWorld->GetFirstPlayerController())
					{
						if (APawn* Pawn = Controller->GetPawn())
						{
							Out->SetStringField(TEXT("player_pawn"), AIBridge::GetActorLabelOrName(Pawn));
							Out->SetStringField(TEXT("player_pawn_class"), Pawn->GetClass()->GetName());
							Out->SetField(TEXT("player_location"), AIBridge::VectorToJson(Pawn->GetActorLocation()));
							Out->SetField(TEXT("player_rotation"), AIBridge::RotatorToJson(Pawn->GetActorRotation()));
						}
					}
				}
				return FAIBridgeResult::Success(Out);
			}).ReadOnly();

		Set.AddTool(TEXT("pause_play"),
			TEXT("Pauses or resumes the running game."),
			FAIBridgeSchema().Bool(TEXT("paused"), TEXT("true to pause, false to resume."), true),
			[](const FAIBridgeArgs& Args)
			{
				UWorld* PlayWorld = GEditor->PlayWorld;
				if (!PlayWorld)
				{
					return FAIBridgeResult::Error(TEXT("Not playing."));
				}
				const bool bPaused = Args.GetBool(TEXT("paused"), true);
				UGameplayStatics::SetGamePaused(PlayWorld, bPaused);
				return FAIBridgeResult::Message(bPaused ? TEXT("Paused.") : TEXT("Resumed."));
			}).NoTransaction();

		return Set;
	}
}

namespace AIBridgeTools
{
	void RegisterViewportTools(FAIBridgeToolRegistry& Registry)
	{
		Registry.RegisterToolset(AIBridgeViewportToolsPrivate::MakeViewportToolset());
		Registry.RegisterToolset(AIBridgeViewportToolsPrivate::MakePlayToolset());
	}
}
