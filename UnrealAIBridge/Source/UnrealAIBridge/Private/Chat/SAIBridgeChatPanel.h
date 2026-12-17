#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class FAIBridgeChatSession;
class SMultiLineEditableTextBox;
class SScrollBox;
struct FAIBridgeChatItem;

/** The AI Assistant tab: a chat with Claude that can use every AI Bridge tool. */
class SAIBridgeChatPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAIBridgeChatPanel) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SAIBridgeChatPanel() override;

	/** Sends a message as if the user typed it. Returns false while Claude is still answering. */
	bool SubmitPrompt(const FString& Text);

private:
	void AddItem(const FAIBridgeChatItem& Item);
	void SendInput();

	FReply OnSendClicked();
	FReply OnStopClicked();
	FReply OnNewChatClicked();
	FReply OnSettingsClicked();
	FReply OnInputKeyDown(const FGeometry& Geometry, const FKeyEvent& KeyEvent);

	FText GetStatusText() const;
	FText GetHeaderText() const;
	FText GetServerText() const;
	FSlateColor GetServerColor() const;
	EVisibility GetSendVisibility() const;
	EVisibility GetStopVisibility() const;

	TSharedPtr<FAIBridgeChatSession> Session;
	TSharedPtr<SScrollBox> MessageList;
	TSharedPtr<SMultiLineEditableTextBox> InputBox;
	FDelegateHandle ItemHandle;
};
