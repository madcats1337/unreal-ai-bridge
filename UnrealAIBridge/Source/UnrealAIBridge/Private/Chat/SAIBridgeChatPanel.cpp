#include "Chat/SAIBridgeChatPanel.h"

#include "AIBridgeSettings.h"
#include "Chat/AIBridgeChatSession.h"
#include "ISettingsModule.h"
#include "Modules/ModuleManager.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/StyleColors.h"
#include "UnrealAIBridgeModule.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AIBridgeChat"

void SAIBridgeChatPanel::Construct(const FArguments& InArgs)
{
	Session = MakeShared<FAIBridgeChatSession>();
	ItemHandle = Session->OnItem.AddSP(this, &SAIBridgeChatPanel::AddItem);

	const FSlateBrush* WhiteBrush = FAppStyle::GetBrush(TEXT("WhiteBrush"));

	ChildSlot
	[
		SNew(SVerticalBox)

		// Header: model, server status, actions.
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(FStyleColors::Header)
			// Measured on the rendered panel: 7 on the left puts the stem of the first letter on the
			// bubbles' left edge below (the diagonal A overshoots it by 1 px); 8 on the right ends the
			// buttons on the bubbles' right edge.
			.Padding(FMargin(7.0f, 6.0f, 8.0f, 6.0f))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SNew(STextBlock)
						.Text(this, &SAIBridgeChatPanel::GetHeaderText)
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SNew(STextBlock)
						.Text(this, &SAIBridgeChatPanel::GetServerText)
						.ColorAndOpacity(this, &SAIBridgeChatPanel::GetServerColor)
						.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
						.ToolTipText(LOCTEXT("ServerTooltip", "Claude Code and other MCP clients connect here. Run AIBridge.GenerateClientConfig ClaudeCode in the console to write .mcp.json next to your .uproject."))
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.0f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("NewChat", "New chat"))
					.ToolTipText(LOCTEXT("NewChatTooltip", "Start a new conversation (changes in the editor stay)."))
					.OnClicked(this, &SAIBridgeChatPanel::OnNewChatClicked)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SButton)
					.Text(LOCTEXT("Settings", "Settings"))
					.ToolTipText(LOCTEXT("SettingsTooltip", "API key, model, effort and MCP server settings."))
					.OnClicked(this, &SAIBridgeChatPanel::OnSettingsClicked)
				]
			]
		]

		// Conversation.
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SNew(SBorder)
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(FStyleColors::Recessed)
			.Padding(FMargin(8.0f))
			[
				SAssignNew(MessageList, SScrollBox)
			]
		]

		// Status line, on the same left edge as the message text.
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(FMargin(18.0f, 4.0f, 10.0f, 0.0f))
		[
			SNew(STextBlock)
			.Text(this, &SAIBridgeChatPanel::GetStatusText)
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Font(FCoreStyle::GetDefaultFontStyle("Italic", 9))
		]

		// Input.
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(FMargin(8.0f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			[
				SNew(SBox)
				.MinDesiredHeight(56.0f)
				.MaxDesiredHeight(200.0f)
				[
					SAssignNew(InputBox, SMultiLineEditableTextBox)
					.HintText(LOCTEXT("InputHint", "Ask Claude to build or change anything in your project...  (Enter to send, Shift+Enter for a new line)"))
					.AutoWrapText(true)
					.OnKeyDownHandler(this, &SAIBridgeChatPanel::OnInputKeyDown)
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Bottom)
			.Padding(FMargin(6.0f, 0.0f, 0.0f, 0.0f))
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SButton)
					.Text(LOCTEXT("Send", "Send"))
					.Visibility(this, &SAIBridgeChatPanel::GetSendVisibility)
					.OnClicked(this, &SAIBridgeChatPanel::OnSendClicked)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SButton)
					.Text(LOCTEXT("Stop", "Stop"))
					.ToolTipText(LOCTEXT("StopTooltip", "Stop after the current step."))
					.Visibility(this, &SAIBridgeChatPanel::GetStopVisibility)
					.OnClicked(this, &SAIBridgeChatPanel::OnStopClicked)
				]
			]
		]
	];

	FAIBridgeChatItem Welcome;
	Welcome.Kind = EAIBridgeChatItemKind::Info;
	Welcome.Text = TEXT("Ask Claude to do anything in this project: build levels, create and wire Blueprints, make materials, tweak any setting, run Python, play-test and look at the result. Changes to levels and assets can be undone with Ctrl+Z; file writes, saves, deleted assets and Python can't.");
	AddItem(Welcome);
}

SAIBridgeChatPanel::~SAIBridgeChatPanel()
{
	if (Session.IsValid())
	{
		Session->OnItem.Remove(ItemHandle);
		Session->Cancel();
	}
}

void SAIBridgeChatPanel::AddItem(const FAIBridgeChatItem& Item)
{
	if (!MessageList.IsValid())
	{
		return;
	}

	const FSlateBrush* WhiteBrush = FAppStyle::GetBrush(TEXT("WhiteBrush"));
	TSharedPtr<SWidget> Content;

	switch (Item.Kind)
	{
	case EAIBridgeChatItemKind::User:
	case EAIBridgeChatItemKind::Assistant:
	{
		const bool bUser = Item.Kind == EAIBridgeChatItemKind::User;
		Content = SNew(SBorder)
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(bUser ? FStyleColors::Header : FStyleColors::Panel)
			.Padding(FMargin(10.0f, 8.0f))
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 0.0f, 0.0f, 4.0f)
				[
					SNew(STextBlock)
					.Text(bUser ? LOCTEXT("You", "You") : LOCTEXT("Claude", "Claude"))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(bUser ? FSlateColor::UseSubduedForeground() : FStyleColors::AccentBlue)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SMultiLineEditableText)
					.Text(FText::FromString(Item.Text))
					.IsReadOnly(true)
					.AutoWrapText(true)
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
				]
			];
		break;
	}
	case EAIBridgeChatItemKind::Progress:
	case EAIBridgeChatItemKind::Info:
	{
		Content = SNew(SBox)
			.Padding(FMargin(10.0f, 2.0f))
			[
				SNew(STextBlock)
				.Text(FText::FromString(Item.Text))
				.AutoWrapText(true)
				.Font(FCoreStyle::GetDefaultFontStyle("Italic", 9))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			];
		break;
	}
	case EAIBridgeChatItemKind::Error:
	{
		Content = SNew(SBorder)
			.BorderImage(WhiteBrush)
			.BorderBackgroundColor(FStyleColors::Panel)
			.Padding(FMargin(10.0f, 6.0f))
			[
				SNew(STextBlock)
				.Text(FText::FromString(Item.Text))
				.AutoWrapText(true)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
				.ColorAndOpacity(FStyleColors::Error)
			];
		break;
	}
	case EAIBridgeChatItemKind::ToolCall:
	case EAIBridgeChatItemKind::ToolResult:
	{
		const bool bCall = Item.Kind == EAIBridgeChatItemKind::ToolCall;
		const FString Header = bCall ? FString::Printf(TEXT("Tool  %s"), *Item.Text) : (Item.bIsError ? TEXT("Failed: ") : TEXT("Result: ")) + Item.Text;
		const FSlateColor HeaderColor = bCall ? FSlateColor::UseForeground() : (Item.bIsError ? FStyleColors::Error : FStyleColors::Success);
		// Measured on the rendered panel (the caret is a 16 px image with its ink 5 px in):
		// - a call's caret starts on the message text's left edge; its result is indented so the
		//   result's caret sits under the call's label;
		// - "T" has its stem 3 px into the glyph and "R"/"F" 1 px, so calls get 2 px less space
		//   after the caret: both read as a 9 px gap at mid-height, where the caret is;
		// - the expanded body starts under the row's label.
		const float RowIndent = bCall ? 6.0f : 18.0f;
		const float CaretGap = bCall ? 1.0f : 3.0f;
		Content = SNew(SBox)
			.Padding(FMargin(RowIndent, 1.0f, 10.0f, 1.0f))
			[
				SNew(SExpandableArea)
				.InitiallyCollapsed(true)
				.BorderBackgroundColor(FLinearColor::Transparent)
				.BodyBorderBackgroundColor(FLinearColor::Transparent)
				.HeaderPadding(FMargin(0.0f, 1.0f))
				.AreaTitlePadding(FMargin(0.0f, 0.0f, CaretGap, 0.0f))
				.HeaderContent()
				[
					SNew(STextBlock)
					.Text(FText::FromString(Header))
					.Font(FCoreStyle::GetDefaultFontStyle("Mono", 9))
					.ColorAndOpacity(HeaderColor)
					.AutoWrapText(true)
				]
				.BodyContent()
				[
					SNew(SBox)
					.Padding(FMargin(16.0f + CaretGap - 1.0f, 2.0f, 4.0f, 6.0f))
					[
						SNew(SMultiLineEditableText)
						.Text(FText::FromString(Item.Detail.IsEmpty() ? Item.Text : Item.Detail))
						.IsReadOnly(true)
						.AutoWrapText(true)
						.Font(FCoreStyle::GetDefaultFontStyle("Mono", 8))
					]
				]
			];
		break;
	}
	default:
		return;
	}

	MessageList->AddSlot()
	.Padding(FMargin(0.0f, 3.0f))
	[
		Content.ToSharedRef()
	];
	MessageList->ScrollToEnd();
}

bool SAIBridgeChatPanel::SubmitPrompt(const FString& Text)
{
	const FString Trimmed = Text.TrimStartAndEnd();
	if (Trimmed.IsEmpty() || !Session.IsValid() || Session->IsBusy())
	{
		return false;
	}
	Session->Send(Trimmed);
	return true;
}

void SAIBridgeChatPanel::SendInput()
{
	if (!InputBox.IsValid() || !Session.IsValid() || Session->IsBusy())
	{
		return;
	}
	const FString Text = InputBox->GetText().ToString().TrimStartAndEnd();
	if (Text.IsEmpty())
	{
		return;
	}
	InputBox->SetText(FText::GetEmpty());
	Session->Send(Text);
}

FReply SAIBridgeChatPanel::OnSendClicked()
{
	SendInput();
	return FReply::Handled();
}

FReply SAIBridgeChatPanel::OnStopClicked()
{
	if (Session.IsValid())
	{
		Session->Cancel();
	}
	return FReply::Handled();
}

FReply SAIBridgeChatPanel::OnNewChatClicked()
{
	if (Session.IsValid())
	{
		Session->Reset();
	}
	if (MessageList.IsValid())
	{
		MessageList->ClearChildren();
	}
	FAIBridgeChatItem Item;
	Item.Kind = EAIBridgeChatItemKind::Info;
	Item.Text = TEXT("New conversation.");
	AddItem(Item);
	return FReply::Handled();
}

FReply SAIBridgeChatPanel::OnSettingsClicked()
{
	if (ISettingsModule* SettingsModule = FModuleManager::GetModulePtr<ISettingsModule>(TEXT("Settings")))
	{
		SettingsModule->ShowViewer(TEXT("Editor"), TEXT("Plugins"), TEXT("UnrealAIBridge"));
	}
	return FReply::Handled();
}

FReply SAIBridgeChatPanel::OnInputKeyDown(const FGeometry& Geometry, const FKeyEvent& KeyEvent)
{
	if (KeyEvent.GetKey() == EKeys::Enter && !KeyEvent.IsShiftDown())
	{
		SendInput();
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

FText SAIBridgeChatPanel::GetStatusText() const
{
	return Session.IsValid() ? FText::FromString(Session->GetStatus()) : FText::GetEmpty();
}

FText SAIBridgeChatPanel::GetHeaderText() const
{
	const UAIBridgeSettings* Settings = UAIBridgeSettings::Get();
	return FText::FromString(FString::Printf(TEXT("AI Assistant  -  %s, %s effort"), Settings ? *Settings->Model : TEXT("Claude"), Settings ? *Settings->GetEffortString() : TEXT("medium")));
}

FText SAIBridgeChatPanel::GetServerText() const
{
	if (FUnrealAIBridgeModule::IsAvailable() && FUnrealAIBridgeModule::Get().IsServerRunning())
	{
		return FText::FromString(FString::Printf(TEXT("MCP server on %s"), *FUnrealAIBridgeModule::Get().GetServerUrl()));
	}
	return LOCTEXT("ServerOff", "MCP server off (console: AIBridge.StartServer)");
}

FSlateColor SAIBridgeChatPanel::GetServerColor() const
{
	return (FUnrealAIBridgeModule::IsAvailable() && FUnrealAIBridgeModule::Get().IsServerRunning()) ? FStyleColors::Success : FSlateColor::UseSubduedForeground();
}

EVisibility SAIBridgeChatPanel::GetSendVisibility() const
{
	return (Session.IsValid() && Session->IsBusy()) ? EVisibility::Collapsed : EVisibility::Visible;
}

EVisibility SAIBridgeChatPanel::GetStopVisibility() const
{
	return (Session.IsValid() && Session->IsBusy()) ? EVisibility::Visible : EVisibility::Collapsed;
}

#undef LOCTEXT_NAMESPACE
