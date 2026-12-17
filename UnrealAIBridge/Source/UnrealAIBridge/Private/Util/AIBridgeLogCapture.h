#pragma once

#include "CoreMinimal.h"
#include "Misc/OutputDevice.h"

/** Keeps the most recent editor log lines in memory so tools can return them to the AI. */
class FAIBridgeLogCapture : public FOutputDevice
{
public:
	struct FEntry
	{
		uint64 Sequence = 0;
		double Time = 0.0;
		FName Category;
		ELogVerbosity::Type Verbosity = ELogVerbosity::Log;
		FString Message;
	};

	static FAIBridgeLogCapture& Get();

	void Install();
	void Uninstall();

	/** Sequence number the next captured line will get. */
	uint64 GetNextSequence() const;

	/**
	 * Lines with Sequence >= Since, at or above the given severity (Error is most severe).
	 * Returns at most MaxCount, keeping the most recent.
	 */
	TArray<FEntry> GetEntries(uint64 Since, ELogVerbosity::Type MaxVerbosity, int32 MaxCount, const FString& CategoryFilter = FString(), const FString& Contains = FString()) const;

	static const TCHAR* VerbosityToString(ELogVerbosity::Type Verbosity);
	static ELogVerbosity::Type ParseVerbosity(const FString& Text, ELogVerbosity::Type Default);

	// FOutputDevice
	virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override;
	virtual bool CanBeUsedOnAnyThread() const override { return true; }
	virtual bool CanBeUsedOnMultipleThreads() const override { return true; }

private:
	static constexpr int32 Capacity = 5000;

	mutable FCriticalSection Lock;
	TArray<FEntry> Ring;
	int32 Head = 0;
	uint64 NextSequence = 1;
	bool bInstalled = false;
};
