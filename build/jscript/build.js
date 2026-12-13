// Run with cscript //nologo build\jscript\build.js [debug|release] [path-to-x64-gcc.exe] [path-to-windres.exe]
var fso = new ActiveXObject("Scripting.FileSystemObject");
var shell = new ActiveXObject("WScript.Shell");
var root = fso.GetParentFolderName(fso.GetParentFolderName(
    fso.GetParentFolderName(WScript.ScriptFullName)));
shell.CurrentDirectory = root;

function quote(value) {
    return '"' + value + '"';
}

var mode = WScript.Arguments.length ? WScript.Arguments.Item(0) : "debug";
if (mode != "debug" && mode != "release") WScript.Quit(2);
var gcc = WScript.Arguments.length > 1 ? WScript.Arguments.Item(1) : "gcc";
var windres = WScript.Arguments.length > 2 ? WScript.Arguments.Item(2) : "windres";
if (!fso.FolderExists("dist")) {
    fso.CreateFolder("dist");
}

var output = mode == "release" ? "dist\\miniTask.exe" : "dist\\miniTask-debug.exe";
var iconObject = "build\\jscript\\miniTask-icon-x64.o";
var resourceCommand = quote(windres) + " -i resources\\minitask.rc -o " +
    quote(iconObject) + " -O coff";
WScript.Echo(resourceCommand);
var resourceCompiler = shell.Exec(resourceCommand);
var resourceErrors = resourceCompiler.StdErr.ReadAll();
var resourceOutput = resourceCompiler.StdOut.ReadAll();
if (resourceErrors) WScript.StdErr.Write(resourceErrors);
if (resourceOutput) WScript.Echo(resourceOutput);
if (resourceCompiler.ExitCode) WScript.Quit(resourceCompiler.ExitCode);

var flags = "-m64 -std=c11 -Os -Wall -Wextra -ffunction-sections" +
    " -fno-stack-protector -nostdlib -mwindows -Wl,--gc-sections,-e,miniTaskStart" +
    " -Wl,-Map,dist\\miniTask.map" +
    (mode == "release" ? " -s" : " -DMINITASK_DIAGNOSTICS");
var command = quote(gcc) + " " + flags + " -o " + quote(output) +
    " src\\minitask.c " + quote(iconObject) +
    " -lkernel32 -luser32 -lshell32 -lgdi32 -ladvapi32 -lsetupapi";
WScript.Echo(command);
var compiler = shell.Exec(command);
var errors = compiler.StdErr.ReadAll();
var stdout = compiler.StdOut.ReadAll();
if (errors) WScript.StdErr.Write(errors);
if (stdout) WScript.Echo(stdout);
if (compiler.ExitCode) WScript.Quit(compiler.ExitCode);
var bytes = fso.GetFile(output).Size;
WScript.Echo(output + ": " + bytes + " bytes");
if (mode == "debug" && bytes >= 100000) WScript.Quit(1);
if (mode == "release" && bytes >= 20000) WScript.Quit(1);
