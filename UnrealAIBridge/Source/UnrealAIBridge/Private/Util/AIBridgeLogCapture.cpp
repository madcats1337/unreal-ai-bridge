#include "Util/AIBridgeLogCapture.h"

#include "Algo/Reverse.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeLock.h"
#include "HAL/PlatformTime.h"

FAIBridgeLogCapture& FAIBridgeLogCapture::Get()
{
	static FAIBridgeLogCapture* Instance = new FAIBridgeLogCapture();
	return *Instance;
}

void FAIBridgeLogCapture::Install()
{
	if (!bInstalled && GLog)
	{
		{
			FScopeLock ScopeLock(&Lock);
			Ring.Reserve(Capacity);
		}
		GLog->AddOutputDevice(this);
		bInstalled = true;
	}
}

void FAIBridgeLogCapture::Uninstall()
{
	if (bInstalled && GLog)
	{
		GLog->RemoveOutputDevice(this);
	}
	bInstalled = false;
}

uint64 FAIBridgeLogCapture::GetNextSequence() const
{
	FScopeLock ScopeLock(&Lock);
	return NextSequence;
}

void FAIBridgeLogCapture::Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category)
{
	if (!Message)
	{
		return;
	}

	FEntry Entry;
	Entry.Time = FPlatformTime::Seconds();
	Entry.Category = Category;
	Entry.Verbosity = static_cast<ELogVerbosity::Type>(Verbosity & ELogVerbosity::VerbosityMask);
	Entry.Message = Message;
	if (Entry.Message.Len() > 4000)
	{
		Entry.Message = Entry.Message.Left(4000) + TEXT(" ...");
	}

	FScopeLock ScopeLock(&Lock);
	Entry.Sequence = NextSequence++;
	if (Ring.Num() < Capacity)
	{
		Ring.Add(MoveTemp(Entry));
	}
	else
	{
		Ring[Head] = MoveTemp(Entry);
		Head = (Head + 1) % Capacity;
	}
}

TArray<FAIBridgeLogCapture::FEntry> FAIBridgeLogCapture::GetEntries(uint64 Since, ELogVerbosity::Type MaxVerbosity, int32 MaxCount, const FString& CategoryFilter, const FString& Contains) const
{
	TArray<FEntry> Out;
	if (MaxCount <= 0)
	{
		return Out;
	}

	FScopeLock ScopeLock(&Lock);
	const int32 Count = Ring.Num();
	// Walk newest to oldest so we keep the most recent MaxCount lines.
	for (int32 Offset = 0; Offset < Count && Out.Num() < MaxCount; ++Offset)
	{
		const int32 Index = (Count < Capacity) ? (Count - 1 - Offset) : ((Head - 1 - Offset + Capacity * 2) % Capacity);
		const FEntry& Entry = Ring[Index];
		if (Entry.Sequence < Since)
		{
			break;
		}
		if (Entry.Verbosity > MaxVerbosity)
		{
			continue;
		}
		if (!CategoryFilter.IsEmpty() && !Entry.Category.ToString().Contains(CategoryFilter))
		{
			continue;
		}
		if (!Contains.IsEmpty() && !Entry.Message.Contains(Contains))
		{
			continue;
		}
		Out.Add(Entry);
	}
	Algo::Reverse(Out);
	return Out;
}

const TCHAR* FAIBridgeLogCapture::VerbosityToString(ELogVerbosity::Type Verbosity)
{
	switch (Verbosity & ELogVerbosity::VerbosityMask)
	{
	case ELogVerbosity::Fatal: return TEXT("Fatal");
	case ELogVerbosity::Error: return TEXT("Error");
	case ELogVerbosity::Warning: return TEXT("Warning");
	case ELogVerbosity::Display: return TEXT("Display");
	case ELogVerbosity::Log: return TEXT("Log");
	case ELogVerbosity::Verbose: return TEXT("Verbose");
	case ELogVerbosity::VeryVerbose: return TEXT("VeryVerbose");
	default: return TEXT("Log");
	}
}

ELogVerbosity::Type FAIBridgeLogCapture::ParseVerbosity(const FString& Text, ELogVerbosity::Type Default)
{
	if (Text.Equals(TEXT("error"), ESearchCase::IgnoreCase)) return ELogVerbosity::Error;
	if (Text.Equals(TEXT("warning"), ESearchCase::IgnoreCase)) return ELogVerbosity::Warning;
	if (Text.Equals(TEXT("display"), ESearchCase::IgnoreCase)) return ELogVerbosity::Display;
	if (Text.Equals(TEXT("log"), ESearchCase::IgnoreCase)) return ELogVerbosity::Log;
	if (Text.Equals(TEXT("verbose"), ESearchCase::IgnoreCase)) return ELogVerbosity::Verbose;
	if (Text.Equals(TEXT("all"), ESearchCase::IgnoreCase) || Text.Equals(TEXT("veryverbose"), ESearchCase::IgnoreCase)) return ELogVerbosity::VeryVerbose;
	return Default;
}
