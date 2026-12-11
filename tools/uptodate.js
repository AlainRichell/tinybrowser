// Answers whether tinybrowser.exe is newer than every input, so build.bat can skip vcvars, rc and
// the link. Exit 0 = nothing to do, 1 = build. JScript on cscript: the work is a few dozen file
// dates, so the cost of the check has to be the interpreter's, not PowerShell's.
var fso = new ActiveXObject("Scripting.FileSystemObject");
var root = WScript.Arguments.length > 0 ? String(WScript.Arguments(0)) : "";
if (root.slice(-1) != "\\") {
  root += "\\";
}

var exe = root + "tinybrowser.exe";
if (!fso.FileExists(exe)) {
  WScript.Quit(1);
}
var newest = fso.GetFile(exe).DateLastModified;

function scan(folder, kinds) {
  if (!fso.FolderExists(folder)) {
    return;
  }
  var files = new Enumerator(fso.GetFolder(folder).Files);
  for (; !files.atEnd(); files.moveNext()) {
    var file = files.item();
    if (kinds.test(file.Name) && file.DateLastModified > newest) {
      WScript.Quit(1);
    }
  }
}

scan(root, /\.(cpp|h|rc|ico)$/i);
scan(root + "src", /\.(cpp|h)$/i);

var extra = [root + "build.bat", root + "sdk\\x64\\WebView2LoaderStatic.lib"];
for (var i = 0; i < extra.length; i++) {
  if (fso.FileExists(extra[i]) && fso.GetFile(extra[i]).DateLastModified > newest) {
    WScript.Quit(1);
  }
}
WScript.Quit(0);
