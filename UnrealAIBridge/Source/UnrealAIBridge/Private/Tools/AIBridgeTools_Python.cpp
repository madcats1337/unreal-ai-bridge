#include "Tools/AIBridgeToolsets.h"

#include "AIBridgeToolRegistry.h"
#include "IPythonScriptPlugin.h"
#include "PythonScriptTypes.h"

namespace AIBridgePythonToolsPrivate
{
	static FAIBridgeToolset MakePythonToolset()
	{
		FAIBridgeToolset Set(TEXT("PythonTools"),
			TEXT("Runs Python inside the editor with the full unreal module: anything the editor's Python API can do (Sequencer, UMG, Niagara, landscape, foliage, data tables, batch asset work, editor utilities). Tools are also callable from Python via unreal.AIBridgeScriptLibrary.call_tool(toolset, tool, json_args)."));

		Set.AddTool(TEXT("execute_python"),
			TEXT("Executes Python code in the editor and returns its printed output, errors and (in evaluate mode) the value. Variables persist between calls. Use print() to return data."),
			FAIBridgeSchema()
				.Str(TEXT("code"), TEXT("Python source. A path to a .py file also works in file mode."), true)
				.Enum(TEXT("mode"), { TEXT("file"), TEXT("statement"), TEXT("evaluate") }, TEXT("file (default): run as a script; statement: run one statement and print its result; evaluate: evaluate one expression and return its value.")),
			[](const FAIBridgeArgs& Args)
			{
				IPythonScriptPlugin* Python = IPythonScriptPlugin::Get();
				if (!Python || !Python->IsPythonAvailable())
				{
					return FAIBridgeResult::Error(TEXT("Python is not available. Enable the Python Editor Script Plugin (Edit > Plugins) and restart the editor."));
				}
				const FString Code = Args.GetString(TEXT("code"));
				if (Code.TrimStartAndEnd().IsEmpty())
				{
					return FAIBridgeResult::Error(TEXT("code is empty."));
				}

				FPythonCommandEx Command;
				Command.Command = Code;
				Command.Flags = EPythonCommandFlags::Unattended;
				Command.FileExecutionScope = EPythonFileExecutionScope::Public;
				const FString Mode = Args.GetString(TEXT("mode"), TEXT("file")).ToLower();
				if (Mode == TEXT("statement"))
				{
					Command.ExecutionMode = EPythonCommandExecutionMode::ExecuteStatement;
				}
				else if (Mode == TEXT("evaluate"))
				{
					Command.ExecutionMode = EPythonCommandExecutionMode::EvaluateStatement;
				}
				else
				{
					Command.ExecutionMode = EPythonCommandExecutionMode::ExecuteFile;
				}

				const bool bOk = Python->ExecPythonCommandEx(Command);

				TArray<FString> Lines;
				for (const FPythonLogOutputEntry& Entry : Command.LogOutput)
				{
					if (Entry.Type == EPythonLogOutputType::Error)
					{
						Lines.Add(TEXT("[error] ") + Entry.Output);
					}
					else if (Entry.Type == EPythonLogOutputType::Warning)
					{
						Lines.Add(TEXT("[warning] ") + Entry.Output);
					}
					else
					{
						Lines.Add(Entry.Output);
					}
				}

				TSharedPtr<FJsonObject> Out = MakeShared<FJsonObject>();
				Out->SetBoolField(TEXT("success"), bOk);
				Out->SetStringField(TEXT("output"), FString::Join(Lines, TEXT("\n")));
				if (!Command.CommandResult.IsEmpty())
				{
					Out->SetStringField(TEXT("result"), Command.CommandResult);
				}
				FAIBridgeResult Result = FAIBridgeResult::Success(Out);
				Result.bIsError = !bOk;
				return Result;
			}).NoTransaction();

		return Set;
	}
}

namespace AIBridgeTools
{
	void RegisterPythonTools(FAIBridgeToolRegistry& Registry)
	{
		Registry.RegisterToolset(AIBridgePythonToolsPrivate::MakePythonToolset());
	}
}
