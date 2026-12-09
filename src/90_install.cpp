#include "tiny_internal.h"

std::wstring CurrentExe() {
  wchar_t path[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) {
    return std::wstring();
  }
  return path;
}

// Under the vendor folder, and in a folder of its own: %LOCALAPPDATA%\tinybrowser is the WebView2
// profile, which is logins and cookies, not the program.
std::wstring InstallFolder() {
  wchar_t base[MAX_PATH] = {};
  if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH)) {
    return std::wstring();
  }
  return std::wstring(base) + L"\\Unresolute\\tinybrowser";
}

// Named tiny.exe on purpose: Win+R looks for an executable on the PATH, and this is the name the
// command is meant to have.
std::wstring InstalledExe() {
  const std::wstring folder = InstallFolder();
  return folder.empty() ? std::wstring() : folder + L"\\tiny.exe";
}

bool FileExists(const std::wstring& path) {
  return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool IsInstalled() { return FileExists(InstalledExe()); }

// Ctrl+Alt+0..9, from any program: bring back the snapshot that number kept. No file, nothing.
void OpenShortcut(int number) {
  const std::wstring path = ShortcutPath(number, false);
  if (!FileExists(path)) {
    return;
  }
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  const std::wstring arguments = L"\"" + path + L"\"";
  ShellExecuteW(nullptr, L"open", exe, arguments.c_str(), nullptr, SW_SHOWNORMAL);
}

std::wstring AssociationExe() { return IsInstalled() ? InstalledExe() : CurrentExe(); }

// The version a file reports out of its own resource. The installed copy is a different build, so
// nothing in this process knows its number: it has to be read from where Explorer reads it too.
bool FileVersionOf(const std::wstring& path, DWORDLONG* packed, std::wstring* text) {
  *packed = 0;
  text->clear();
  if (path.empty()) {
    return false;
  }
  DWORD ignored = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
  if (size == 0) {
    return false;
  }
  std::vector<BYTE> data(size, 0);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) {
    return false;
  }
  VS_FIXEDFILEINFO* info = nullptr;
  UINT bytes = 0;
  if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &bytes) || !info ||
      bytes < sizeof(VS_FIXEDFILEINFO)) {
    return false;
  }
  *packed = ((DWORDLONG)info->dwFileVersionMS << 32) | info->dwFileVersionLS;
  wchar_t buffer[64] = {};
  wsprintfW(buffer, L"%u.%u.%u", (unsigned)HIWORD(info->dwFileVersionMS),
            (unsigned)LOWORD(info->dwFileVersionMS), (unsigned)HIWORD(info->dwFileVersionLS));
  *text = buffer;
  return true;
}

// The numbers this build carries, in the same shape the resource reports them.
DWORDLONG CurrentVersionPacked() {
  return ((DWORDLONG)TINY_VERSION_MAJOR << 48) | ((DWORDLONG)TINY_VERSION_MINOR << 32) |
         ((DWORDLONG)TINY_VERSION_PATCH << 16) | (DWORDLONG)TINY_VERSION_BUILD;
}

// The update story in one place: the panel gets a word for its button and a line for the versions,
// chosen by comparing the installed copy's number with this build's. Equal numbers offer a reinstall,
// an older copy an update, and a newer one is named instead of being written over without saying so.
// The bar and the setup panel ask for this on every refresh; the answer only changes when the
// machine's copy does, so the install and uninstall throw the cached one away.
static SetupInfo g_setupInfo;
static bool g_setupInfoValid = false;

static void InvalidateSetupInfo() { g_setupInfoValid = false; }

static SetupInfo ComputeSetupInfo() {
  SetupInfo info;
  info.installed = IsInstalled();
  const std::wstring build = TINY_VERSION_WIDE;
  if (!info.installed) {
    info.action = L"Instalar";
    info.note = L"esta build " + build;
    return info;
  }
  DWORDLONG installed = 0;
  std::wstring installedText;
  if (!FileVersionOf(InstalledExe(), &installed, &installedText)) {
    info.action = L"Instalar";
    info.note = L"instalada sin version";
    return info;
  }
  if (installed == CurrentVersionPacked()) {
    info.action = L"Reinstalar";
    info.note = L"instalada " + installedText;
  } else {
    info.action = installed < CurrentVersionPacked() ? L"Actualizar" : L"Reemplazar";
    info.note = installedText + L" -> " + build;
  }
  return info;
}

SetupInfo DescribeSetup() {
  if (!g_setupInfoValid) {
    g_setupInfo = ComputeSetupInfo();
    g_setupInfoValid = true;
  }
  return g_setupInfo;
}

std::wstring DesktopShortcutPath() {
  static std::wstring cached;
  static bool valid = false;
  if (valid) {
    return cached;
  }
  wchar_t folder[MAX_PATH] = {};
  if (FAILED(
          SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, SHGFP_TYPE_CURRENT, folder))) {
    return std::wstring();
  }
  cached = std::wstring(folder) + L"\\tiny.lnk";
  valid = true;
  return cached;
}

// Same folder written two ways: case does not matter on Windows, nor does a trailing separator.
bool SamePath(const std::wstring& left, const std::wstring& right) {
  std::wstring a = left;
  std::wstring b = right;
  while (!a.empty() && (a.back() == L'\\' || a.back() == L'/')) a.pop_back();
  while (!b.empty() && (b.back() == L'\\' || b.back() == L'/')) b.pop_back();
  return !a.empty() && lstrcmpiW(a.c_str(), b.c_str()) == 0;
}

// The user's own PATH, exactly as the shell reads it. The type travels along because a REG_EXPAND_SZ
// has to stay one: writing it back as REG_SZ would expand away any %VAR% the user put in there.
bool ReadUserPath(std::wstring* value, DWORD* type) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return false;
  }
  DWORD bytes = 0;
  DWORD kind = REG_SZ;
  if (RegQueryValueExW(key, L"Path", nullptr, &kind, nullptr, &bytes) != ERROR_SUCCESS) {
    RegCloseKey(key);
    return false;
  }
  std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2, 0);
  const LSTATUS status = RegQueryValueExW(key, L"Path", nullptr, &kind,
                                          reinterpret_cast<LPBYTE>(buffer.data()), &bytes);
  RegCloseKey(key);
  if (status != ERROR_SUCCESS) {
    return false;
  }
  *value = buffer.data();
  *type = kind == REG_EXPAND_SZ ? REG_EXPAND_SZ : REG_SZ;
  return true;
}

bool WriteUserPath(const std::wstring& value, DWORD type) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Environment", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                      nullptr) != ERROR_SUCCESS) {
    return false;
  }
  const LSTATUS status =
      RegSetValueExW(key, L"Path", 0, type, reinterpret_cast<const BYTE*>(value.c_str()),
                     (DWORD)((value.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
  if (status != ERROR_SUCCESS) {
    return false;
  }
  // Win+R and every shell started afterwards read the variable when they start: they only see the new
  // value once Windows is told that the environment changed.
  DWORD_PTR ignored = 0;
  SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG,
                      1000, &ignored);
  return true;
}

// The PATH text with exactly one folder added or removed, every other entry left as it was. Empty
// entries go: they mean "the current directory" on the PATH, which is nothing anyone wants, and the
// rebuild is where they tend to pile up.
std::wstring RebuildPath(const std::wstring& path, const std::wstring& entry, bool add) {
  std::wstring rebuilt;
  size_t at = 0;
  while (at <= path.size()) {
    const size_t separator = path.find(L';', at);
    const size_t length = separator == std::wstring::npos ? std::wstring::npos : separator - at;
    const std::wstring item = path.substr(at, length);
    if (!item.empty() && !SamePath(item, entry)) {
      if (!rebuilt.empty()) {
        rebuilt += L';';
      }
      rebuilt += item;
    }
    if (separator == std::wstring::npos) {
      break;
    }
    at = separator + 1;
  }
  if (add) {
    if (!rebuilt.empty()) {
      rebuilt += L';';
    }
    rebuilt += entry;
  }
  return rebuilt;
}

bool SetPathEntry(const std::wstring& entry, bool add) {
  std::wstring path;
  DWORD type = REG_SZ;
  ReadUserPath(&path, &type);
  const std::wstring rebuilt = RebuildPath(path, entry, add);
  if (rebuilt == path) {
    return true;
  }
  return WriteUserPath(rebuilt, type);
}

bool CreateDesktopShortcut() {
  const std::wstring target = InstalledExe();
  const std::wstring path = DesktopShortcutPath();
  if (!FileExists(target) || path.empty()) {
    return false;
  }
  ComPtr<IShellLinkW> link;
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
      !link) {
    return false;
  }
  link->SetPath(target.c_str());
  link->SetWorkingDirectory(InstallFolder().c_str());
  link->SetDescription(TINY_PRODUCT_WIDE);
  link->SetIconLocation(target.c_str(), 0);
  ComPtr<IPersistFile> file;
  if (FAILED(link.As(&file)) || !file) {
    return false;
  }
  return SUCCEEDED(file->Save(path.c_str(), TRUE));
}

void RemoveDesktopShortcut() {
  const std::wstring path = DesktopShortcutPath();
  if (!path.empty()) {
    DeleteFileW(path.c_str());
  }
}

// Windows keeps the image of a running program open for reading, so the file cannot be written over
// -- but it can be moved. Parking it in the temp folder is what lets an update land while the window
// it belongs to is still open, and what lets the install folder go away on uninstall.
bool ParkCopy(const std::wstring& path) {
  wchar_t temp[MAX_PATH] = {};
  if (path.empty() || !GetTempPathW(MAX_PATH, temp)) {
    return false;
  }
  wchar_t name[64] = {};
  wsprintfW(name, L"tiny-parked-%u.exe", (unsigned)GetCurrentProcessId());
  return MoveFileW(path.c_str(), (std::wstring(temp) + name).c_str()) != 0;
}

// The copy itself; running from the installed exe means there is nothing to copy. The failure code
// travels back so an install that did not land can say why instead of dropping the reason.
bool CopyIntoInstallFolder(DWORD* error) {
  *error = ERROR_SUCCESS;
  const std::wstring folder = InstallFolder();
  const std::wstring target = InstalledExe();
  const std::wstring source = CurrentExe();
  if (folder.empty() || target.empty() || source.empty()) {
    *error = ERROR_PATH_NOT_FOUND;
    return false;
  }
  if (SamePath(source, target)) {
    return true;
  }
  const int created = SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
  if (created != ERROR_SUCCESS && created != ERROR_ALREADY_EXISTS && !FileExists(folder)) {
    *error = (DWORD)created;
    return false;
  }
  if (CopyFileW(source.c_str(), target.c_str(), FALSE)) {
    return true;
  }
  DWORD failure = GetLastError();
  // A copy of this app is running from the target, which is the normal case while updating: move it
  // out of the way and write again. The retry is bounded and spaced because the file can stay busy
  // for a moment after the move (a scanner opening it is the usual reason), and giving up on the
  // first refusal is what makes an update look like it silently did nothing.
  if (failure == ERROR_SHARING_VIOLATION || failure == ERROR_ACCESS_DENIED) {
    if (ParkCopy(target)) {
      for (int attempt = 0; attempt < 4; ++attempt) {
        if (CopyFileW(source.c_str(), target.c_str(), FALSE)) {
          return true;
        }
        failure = GetLastError();
        if (failure != ERROR_SHARING_VIOLATION && failure != ERROR_ACCESS_DENIED) {
          break;  // a refusal that waiting cannot fix
        }
        Sleep(120);
      }
    } else {
      failure = GetLastError();
    }
  }
  *error = failure;
  return false;
}

void WriteUninstallEntry();     // defined with the registry helpers below
void RemoveUninstallEntry();    // ... and so is this one

// Ctrl+Alt+T has to answer with no window open, so it cannot be one of the chords the app registers
// from a window: those live only as long as the instance does. A hidden listener process owns it
// instead, started at login through a value under Run and taken down by the uninstaller.
//
// RegisterHotKey rather than the low-level hook the other chords use: the hook sits in front of every
// keystroke of the session, and the one thing a global chord must not do is slow the rest of the
// keyboard down. The call also answers whether another program already owns the chord, instead of
// eating the keys silently.
constexpr wchar_t kListenerClass[] = L"TinyBrowserListener";
constexpr wchar_t kListenerOwner[] = L"TinyBrowserListenerOwner";
constexpr wchar_t kListenerRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kListenerRunValue[] = L"TinyBrowserListener";
constexpr int kListenerHotkey = 1;  // the only message this window answers
constexpr UINT kListenerKey = L'T';
// The peek chord is a bonus: another program may own Ctrl+Alt+P and the listener still answers T.
constexpr int kListenerPeekHotkey = 2;
constexpr UINT kListenerPeekKey = L'P';
// Ctrl+Alt+0..9: the ten saved shortcuts. Bonus chords too: one another program already owns just
// does not answer, and the listener still owns the rest.
constexpr int kListenerShortcutHotkey = 3;

// Ctrl+Alt+T is "a window ready to type". When one is already sitting on its empty start page, that
// window is what the chord brings forward: opening a second window with the same empty page only adds
// a window to close. The question is asked of every window of this app, top of the z-order first --
// the one the user saw last -- and answered by the window itself, which is the only one that knows
// whether it ever had an address in it.
bool IsPristineWindow(HWND window) {
  wchar_t name[64] = {};
  if (!GetClassNameW(window, name, ARRAYSIZE(name)) || lstrcmpW(name, kWindowClass) != 0) {
    return false;
  }
  if (!IsWindowVisible(window)) {
    return false;
  }
  DWORD_PTR answer = 0;
  // Bounded: a copy busy in a dialog of its own must not hold the chord for more than a blink.
  if (!SendMessageTimeoutW(window, kAskPristine, 0, 0, SMTO_ABORTIFHUNG, 200, &answer)) {
    return false;
  }
  return answer != 0;
}

HWND PristineWindow() {
  for (HWND window = GetTopWindow(nullptr); window; window = GetWindow(window, GW_HWNDNEXT)) {
    if (IsPristineWindow(window)) {
      return window;
    }
  }
  return nullptr;
}

LRESULT CALLBACK ListenerProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_HOTKEY && (int)wparam == kListenerHotkey) {
    if (const HWND reuse = PristineWindow()) {
      PostMessageW(reuse, kHotkeyMessage, kCommandReused, 0);
    } else {
      LaunchNewWindow();
    }
    return 0;
  }
  if (message == WM_HOTKEY && (int)wparam == kListenerPeekHotkey) {
    LaunchPeek(ClipboardText());
    return 0;
  }
  if (message == WM_HOTKEY && (int)wparam >= kListenerShortcutHotkey &&
      (int)wparam < kListenerShortcutHotkey + 10) {
    OpenShortcut((int)wparam - kListenerShortcutHotkey);
    return 0;
  }
  // The uninstaller asks for this. Closing the window ends the loop below and the process with it.
  if (message == WM_CLOSE || message == WM_DESTROY) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

// The login half: every .to in startup\ opens, in the order Explorer would list them. Each file is a
// whole window (or a group), and the process that gets it fans the group out by itself.
void OpenStartupStates() {
  const std::wstring folder = StartupFolder(false);
  if (folder.empty()) {
    return;
  }
  std::vector<std::wstring> files;
  WIN32_FIND_DATAW found = {};
  HANDLE search = FindFirstFileW((folder + L"\\*.to").c_str(), &found);
  if (search != INVALID_HANDLE_VALUE) {
    do {
      if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        files.push_back(folder + L"\\" + found.cFileName);
      }
    } while (FindNextFileW(search, &found));
    FindClose(search);
  }
  std::sort(files.begin(), files.end(),
            [](const std::wstring& left, const std::wstring& right) {
              return lstrcmpiW(left.c_str(), right.c_str()) < 0;
            });
  for (const std::wstring& file : files) {
    const std::wstring arguments = L"\"" + file + L"\"";
    ShellExecuteW(nullptr, L"open", CurrentExe().c_str(), arguments.c_str(), nullptr, SW_SHOWNORMAL);
  }
}

// The hidden half of the app: no engine, no page, no window on screen -- one hotkey and the window
// that receives it. It waits in about 10 MB; the engine an open window loads is the expensive part,
// and this process never touches it.
int RunListener(bool openStartup) {
  // One listener per session. A second one would fail to register the chord and leave anyway; the
  // name makes that answer immediate instead of two processes racing for the same keys.
  HANDLE owner = CreateMutexW(nullptr, FALSE, kListenerOwner);
  if (!owner) {
    return 1;
  }
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(owner);
    return 0;
  }
  WNDCLASSEXW windowClass = {};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = ListenerProc;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpszClassName = kListenerClass;
  if (!RegisterClassExW(&windowClass)) {
    CloseHandle(owner);
    return 1;
  }
  // Never shown, and a normal top-level window rather than a message-only one: the uninstaller has
  // to find it by class name to ask it to quit, and message-only windows are not enumerable.
  HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, kListenerClass, kTitle, WS_POPUP, 0, 0, 0, 0,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!window) {
    CloseHandle(owner);
    return 1;
  }
  // MOD_NOREPEAT: holding the keys opens one window, not one per repeat. A chord another program
  // already owns fails here, and the listener goes away rather than taking the keys from anyone.
  if (!RegisterHotKey(window, kListenerHotkey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, kListenerKey)) {
    DestroyWindow(window);
    CloseHandle(owner);
    return 0;
  }
  // The peek chord is a bonus, not a condition: another app may own Ctrl+Alt+P and the listener
  // still has to answer Ctrl+Alt+T.
  RegisterHotKey(window, kListenerPeekHotkey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, kListenerPeekKey);
  for (int digit = 0; digit < 10; ++digit) {
    RegisterHotKey(window, kListenerShortcutHotkey + digit, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT,
                   L'0' + digit);
  }
  if (openStartup) {
    OpenStartupStates();  // the login entry is the only one that brings the saved windows back
  }
  MSG message = {};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  UnregisterHotKey(window, kListenerHotkey);
  UnregisterHotKey(window, kListenerPeekHotkey);
  CloseHandle(owner);
  return 0;
}

// The login half. It points at the installed copy because that is the one the user asked to have
// installed: updating rewrites the value, so a moved folder never leaves a dead path behind.
void WriteListenerRunValue(bool present) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, kListenerRunKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key,
                      nullptr) != ERROR_SUCCESS) {
    return;
  }
  if (present) {
    const std::wstring command = L"\"" + InstalledExe() + L"\" --listener --startup";
    RegSetValueExW(key, kListenerRunValue, 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(command.c_str()),
                   (DWORD)((command.size() + 1) * sizeof(wchar_t)));
  } else {
    RegDeleteValueW(key, kListenerRunValue);
  }
  RegCloseKey(key);
}

void LaunchListener() {
  const std::wstring exe = InstalledExe();
  if (exe.empty()) {
    return;
  }
  // A listener already running makes this copy leave on the mutex, which is the point: the chord is
  // owned once, by whichever copy got there first.
  ShellExecuteW(nullptr, L"open", exe.c_str(), L"--listener", nullptr, SW_HIDE);
}

// An update and an uninstall both need the listener gone first: it runs from the copy that is about
// to be replaced or deleted, and a running image cannot be deleted.
void StopListener() {
  const HWND window = FindWindowW(kListenerClass, nullptr);
  if (!window) {
    return;
  }
  PostMessageW(window, WM_CLOSE, 0, 0);
  for (int attempt = 0; attempt < 40 && FindWindowW(kListenerClass, nullptr); ++attempt) {
    Sleep(25);
  }
}

void DoInstall() {
  InvalidateSetupInfo();
  // The listener runs from the very copy this install is about to overwrite, so it goes down first:
  // that is what keeps the file free, and it stops the chord from staying in a copy parked in %TEMP%.
  StopListener();
  DWORD error = ERROR_SUCCESS;
  if (!CopyIntoInstallFolder(&error)) {
    wchar_t text[256] = {};
    wsprintfW(text, L"No pude copiar tiny.exe a tu carpeta de usuario.\n\nError %u.",
              (unsigned)error);
    MessageBoxW(nullptr, text, kTitle, MB_OK | MB_ICONERROR);
    return;
  }
  SetPathEntry(InstallFolder(), true);
  EnsureAssociation();  // now it points at the copy, which is what a double click should open
  if (FileExists(DesktopShortcutPath())) {
    CreateDesktopShortcut();  // a shortcut already on the desktop follows the copy, not the old path
  }
  WriteUninstallEntry();  // Settings shows the version that was just written
  // The chord answers from the next login through this value, and right now through the copy it
  // starts. Both are written here so installing is the only thing the user ever does.
  WriteListenerRunValue(true);
  LaunchListener();
}

// Uninstalling takes away everything installing put there. The WebView2 profile stays: it is the
// logins and cookies of every page you opened, not part of the program.
void DoUninstall() {
  InvalidateSetupInfo();
  // Before anything else: nothing should answer Ctrl+Alt+T once the app is gone, and the copy the
  // listener runs from is the one deleted below.
  WriteListenerRunValue(false);
  StopListener();
  SetPathEntry(InstallFolder(), false);
  RemoveDesktopShortcut();
  RemoveAssociation();
  RemoveUninstallEntry();
  const std::wstring target = InstalledExe();
  if (SamePath(CurrentExe(), target)) {
    ParkCopy(target);  // the running image cannot be deleted, only moved out of the way
  } else if (!DeleteFileW(target.c_str())) {
    const DWORD failure = GetLastError();
    // Another copy may be the running image even when this one is not: it cannot be deleted
    // either, so it is parked the same way instead of leaving the folder behind.
    if (failure == ERROR_SHARING_VIOLATION || failure == ERROR_ACCESS_DENIED) {
      ParkCopy(target);
    }
  }
  // The options file lives next to the exe, and the folder only goes away when it is empty:
  // forgetting it is what made an uninstall leave everything in place and report it as stuck.
  const std::wstring folder = InstallFolder();
  const std::wstring settings = folder + L"\\" + kSettingsFile;
  if (FileExists(settings)) {
    DeleteFileW(settings.c_str());
  }
  // The folder only goes away when it is empty, which is the check that catches a copy still in use.
  // A file that was just deleted can stay pending for a moment while its last handle closes, and to
  // RemoveDirectoryW that is simply "not empty": give it a few tries before calling it stuck.
  bool removed = !FileExists(folder);
  for (int attempt = 0; !removed && attempt < 6; ++attempt) {
    removed = RemoveDirectoryW(folder.c_str()) != 0;
    if (!removed) {
      Sleep(120);
    }
  }
  if (!removed) {
    wchar_t text[MAX_PATH + 128] = {};
    wsprintfW(text, L"No pude borrar la carpeta instalada.\n\nQuedo en:\n%s", folder.c_str());
    MessageBoxW(nullptr, text, kTitle, MB_OK | MB_ICONWARNING);
    return;
  }
  // And the vendor folder goes too once nothing else lives in it: an uninstall leaves no trail.
  const size_t slash = folder.find_last_of(L'\\');
  if (slash != std::wstring::npos) {
    RemoveDirectoryW(folder.substr(0, slash).c_str());
  }
}

// Asked by Settings > Installed apps: the same work as the panel button, with no window around it.
// It deletes a running program's folder, so it asks first.
int UninstallFromCommandLine() {
  if (!IsInstalled()) {
    MessageBoxW(nullptr, L"Tiny Browser no esta instalado en este equipo.", kTitle,
                MB_OK | MB_ICONINFORMATION);
    return 0;
  }
  if (MessageBoxW(nullptr, L"Quitar Tiny Browser de este equipo?", kTitle,
                  MB_YESNO | MB_ICONQUESTION) != IDYES) {
    return 0;
  }
  DoUninstall();
  return 0;
}

// Both ids count as ours: the current one and the one this app wrote before the product had a name.
// The `.to` value is text, so it is compared case-sensitively and both spellings matter; the keys the
// ids name are case-insensitive, which is why there is nothing to migrate and nothing to delete.
bool IsOurProgId(const wchar_t* owner) {
  return std::wcscmp(owner, kStateProgId) == 0 || std::wcscmp(owner, kLegacyStateProgId) == 0;
}

// Only what is ours: a .to that belongs to another program is left alone, exactly as when taking it.
void RemoveAssociation() {
  const std::wstring classes = L"Software\\Classes\\";
  HKEY key = nullptr;
  wchar_t owner[128] = {};
  DWORD bytes = sizeof(owner);
  if (RegOpenKeyExW(HKEY_CURRENT_USER, (classes + L".to").c_str(), 0, KEY_READ, &key) ==
      ERROR_SUCCESS) {
    if (RegQueryValueExW(key, nullptr, nullptr, nullptr, reinterpret_cast<LPBYTE>(owner), &bytes) ==
            ERROR_SUCCESS &&
        IsOurProgId(owner)) {
      RegDeleteKeyW(HKEY_CURRENT_USER, (classes + L".to").c_str());
    }
    RegCloseKey(key);
  }
  RegDeleteTreeW(HKEY_CURRENT_USER, (classes + kStateProgId).c_str());
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

// Whether the extension is still free. Nothing there means it is; another program's progid means it
// is not ours to take.
bool ExtensionIsFree(HKEY root, const wchar_t* subkey) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return true;
  }
  wchar_t owner[128] = {};
  DWORD bytes = sizeof(owner);
  const LSTATUS status =
      RegQueryValueExW(key, nullptr, nullptr, nullptr, reinterpret_cast<LPBYTE>(owner), &bytes);
  RegCloseKey(key);
  return status != ERROR_SUCCESS || IsOurProgId(owner);
}

void SetKeyDefault(HKEY root, const std::wstring& subkey, const std::wstring& value) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) !=
      ERROR_SUCCESS) {
    return;
  }
  RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                 (DWORD)((value.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
}

// Whether the default value already holds what is about to be written. Every window start runs the
// association check, so an unchanged registry must not look like a change to the shell.
bool KeyDefaultIs(HKEY root, const std::wstring& subkey, const std::wstring& value) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(root, subkey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return false;
  }
  wchar_t current[MAX_PATH * 2] = {};
  DWORD bytes = sizeof(current);
  DWORD type = 0;
  const LSTATUS status = RegQueryValueExW(key, nullptr, nullptr, &type,
                                          reinterpret_cast<LPBYTE>(current), &bytes);
  RegCloseKey(key);
  return status == ERROR_SUCCESS && type == REG_SZ && value == current;
}

void SetKeyString(HKEY root, const std::wstring& subkey, const wchar_t* name,
                  const std::wstring& value) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) !=
      ERROR_SUCCESS) {
    return;
  }
  RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                 (DWORD)((value.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
}

void SetKeyDword(HKEY root, const std::wstring& subkey, const wchar_t* name, DWORD value) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) !=
      ERROR_SUCCESS) {
    return;
  }
  RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
  RegCloseKey(key);
}

// The line Settings > Installed apps shows: the name, the version of the copy that is there and the
// way out. Rewritten on every install and at every start, because the version travels with the exe
// and this is the only place Windows can read it from.
constexpr wchar_t kUninstallKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\TinyBrowser";

// Reading the version back is cheaper than rewriting eight values on every start, and a start is
// the only moment this line could have gone stale (a new copy, a new version).
bool UninstallEntryIsCurrent() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kUninstallKey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return false;
  }
  wchar_t value[64] = {};
  DWORD bytes = sizeof(value);
  const LSTATUS status = RegQueryValueExW(key, L"DisplayVersion", nullptr, nullptr,
                                          reinterpret_cast<LPBYTE>(value), &bytes);
  RegCloseKey(key);
  return status == ERROR_SUCCESS && std::wcscmp(value, TINY_VERSION_WIDE) == 0;
}

void WriteUninstallEntry() {
  if (!IsInstalled() || UninstallEntryIsCurrent()) {
    return;
  }
  const std::wstring exe = InstalledExe();
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayName", TINY_PRODUCT_WIDE);
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion", TINY_VERSION_WIDE);
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"Publisher", TINY_VENDOR_WIDE);
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayIcon", exe + L",0");
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation", InstallFolder());
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"UninstallString",
               L"\"" + exe + L"\" --uninstall");
  SetKeyDword(HKEY_CURRENT_USER, kUninstallKey, L"NoModify", 1);
  SetKeyDword(HKEY_CURRENT_USER, kUninstallKey, L"NoRepair", 1);
  WIN32_FILE_ATTRIBUTE_DATA data = {};
  if (GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &data)) {
    const DWORDLONG bytes = ((DWORDLONG)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    SetKeyDword(HKEY_CURRENT_USER, kUninstallKey, L"EstimatedSize", (DWORD)(bytes / 1024));
  }
}

void RemoveUninstallEntry() { RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey); }

// Double-clicking a .to in Explorer has to open it with this app, which takes a per-user
// association: no admin rights and nothing system-wide. An extension another program already owns
// is left alone instead of taken over, and the machine-wide view is checked as well because that is
// the one Explorer ends up obeying.
bool EnsureAssociation() {
  if (!ExtensionIsFree(HKEY_CURRENT_USER, L"Software\\Classes\\.to") ||
      !ExtensionIsFree(HKEY_CLASSES_ROOT, L".to")) {
    return false;
  }
  // The installed copy when there is one: a double click has to open that, not whichever copy of the
  // program happens to be running.
  const std::wstring executable = AssociationExe();
  if (executable.empty()) {
    return false;
  }
  const std::wstring classes = L"Software\\Classes\\";
  // Resource id 2, the document icon: a .to has to look like a file, not like the browser that
  // opens it.
  const std::wstring icon = L"\"" + executable + L"\",-2";
  const std::wstring command = L"\"" + executable + L"\" \"%1\"";
  // Only real changes notify the shell. Every start and every duplicate runs this check, and an
  // ASSOCCHANGED on each one makes Explorer reload icons, so the desktop flickers as with F5.
  bool changed = false;
  if (!KeyDefaultIs(HKEY_CURRENT_USER, classes + L".to", kStateProgId)) {
    SetKeyDefault(HKEY_CURRENT_USER, classes + L".to", kStateProgId);
    changed = true;
  }
  if (!KeyDefaultIs(HKEY_CURRENT_USER, classes + kStateProgId, TINY_TYPE_WIDE)) {
    SetKeyDefault(HKEY_CURRENT_USER, classes + kStateProgId, TINY_TYPE_WIDE);
    changed = true;
  }
  if (!KeyDefaultIs(HKEY_CURRENT_USER, classes + kStateProgId + L"\\DefaultIcon", icon)) {
    SetKeyDefault(HKEY_CURRENT_USER, classes + kStateProgId + L"\\DefaultIcon", icon);
    changed = true;
  }
  if (!KeyDefaultIs(HKEY_CURRENT_USER, classes + kStateProgId + L"\\shell\\open\\command", command)) {
    SetKeyDefault(HKEY_CURRENT_USER, classes + kStateProgId + L"\\shell\\open\\command", command);
    changed = true;
  }
  // Nothing is deleted here for the old id: "tinybrowser.to" and "TinyBrowser.to" are the same key,
  // so a sweep would erase the ProgId (and its open command) that was just written.
  if (changed) {
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  }
  return true;
}

// Everything the file holds, in the order the window can take it: the margin first (this window only,
// which is what the file was saved with), then the page, then the rectangle -- opening a page may
// resize the window on its own -- and the zoom last, because the fit applies it once the page
// finishes opening.
