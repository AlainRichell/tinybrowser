#include "tiny_internal.h"

void SettingsPath(wchar_t* path) {
  path[0] = 0;
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  wchar_t* slash = std::wcsrchr(exe, L'\\');
  if (slash) {
    *(slash + 1) = 0;
  } else {
    exe[0] = 0;
  }
  wsprintfW(path, L"%s%s", exe, kSettingsFile);
}

void LoadSettings() {
  wchar_t path[MAX_PATH] = {};
  SettingsPath(path);
  if (!path[0]) {
    return;
  }
  // Defaults, as the per-key reads had them; the section below overrides what is actually in the
  // file. One section read instead of one file parse per key: this runs on every start and on
  // every settings change another copy makes.
  g_blockOverlap = false;
  g_pushOthers = false;
  g_trayOnly = true;
  g_stripStays = true;
  g_stripCloseWindow = false;
  int range = 5;
  wchar_t section[4096] = {};
  if (GetPrivateProfileSectionW(kSettingsSection, section, ARRAYSIZE(section), path) != 0) {
    for (const wchar_t* at = section; *at; at += std::wcslen(at) + 1) {
      const std::wstring line(at);
      const size_t equals = line.find(L'=');
      if (equals == std::wstring::npos) {
        continue;
      }
      const wchar_t* value = line.c_str() + equals + 1;
      const std::wstring key = line.substr(0, equals);
      if (_wcsicmp(key.c_str(), L"NoOverlap") == 0) {
        g_blockOverlap = std::wcstol(value, nullptr, 10) != 0;
      } else if (_wcsicmp(key.c_str(), L"PushOthers") == 0) {
        g_pushOthers = std::wcstol(value, nullptr, 10) != 0;
      } else if (_wcsicmp(key.c_str(), L"TrayOnly") == 0) {
        g_trayOnly = std::wcstol(value, nullptr, 10) != 0;
      } else if (_wcsicmp(key.c_str(), L"StripStays") == 0) {
        g_stripStays = std::wcstol(value, nullptr, 10) != 0;
      } else if (_wcsicmp(key.c_str(), L"StripCloseWindow") == 0) {
        g_stripCloseWindow = std::wcstol(value, nullptr, 10) != 0;
      } else if (_wcsicmp(key.c_str(), L"KeyRange") == 0) {
        range = (int)std::wcstol(value, nullptr, 10);
      }
    }
  }
  // A window that opened a snapshot keeps the margin that .to brought: the file answers for the
  // app, and this window already has its own answer.
  if (!g_keyRangeLocal) {
    g_keyRange = range < 0 ? 0 : (range > kKeyRangeMax ? kKeyRangeMax : range);
  }
}

void SaveSettings() {
  wchar_t path[MAX_PATH] = {};
  SettingsPath(path);
  if (!path[0]) {
    return;
  }
  wchar_t value[8] = {};
  wsprintfW(value, L"%d", g_blockOverlap ? 1 : 0);
  WritePrivateProfileStringW(kSettingsSection, L"NoOverlap", value, path);
  wsprintfW(value, L"%d", g_pushOthers ? 1 : 0);
  WritePrivateProfileStringW(kSettingsSection, L"PushOthers", value, path);
  wsprintfW(value, L"%d", g_trayOnly ? 1 : 0);
  WritePrivateProfileStringW(kSettingsSection, L"TrayOnly", value, path);
  wsprintfW(value, L"%d", g_stripStays ? 1 : 0);
  WritePrivateProfileStringW(kSettingsSection, L"StripStays", value, path);
  wsprintfW(value, L"%d", g_stripCloseWindow ? 1 : 0);
  WritePrivateProfileStringW(kSettingsSection, L"StripCloseWindow", value, path);
  // A margin a .to brought is that window's, not the app's: it never becomes the app-wide value.
  if (!g_keyRangeLocal) {
    wsprintfW(value, L"%d", g_keyRange);
    WritePrivateProfileStringW(kSettingsSection, L"KeyRange", value, path);
  }
}

// A container is a WebView2 profile, and a profile is a folder: this reduces what the user types to
// what a file name takes, folding the accents instead of rejecting the word. Everything else is
// dropped, which is why the panel comes back showing the name the window ended up in.
std::wstring SanitiseContainerName(const std::wstring& text) {
  std::wstring kept;
  kept.reserve(text.size());
  for (wchar_t c : text) {
    switch (c) {  // the Spanish vowels and n, with their diacritics, as plain letters
      case 0x00C1: c = L'A'; break;
      case 0x00C9: c = L'E'; break;
      case 0x00CD: c = L'I'; break;
      case 0x00D3: c = L'O'; break;
      case 0x00DA: c = L'U'; break;
      case 0x00DC: c = L'U'; break;
      case 0x00D1: c = L'N'; break;
      case 0x00E1: c = L'a'; break;
      case 0x00E9: c = L'e'; break;
      case 0x00ED: c = L'i'; break;
      case 0x00F3: c = L'o'; break;
      case 0x00FA: c = L'u'; break;
      case 0x00FC: c = L'u'; break;
      case 0x00F1: c = L'n'; break;
      default: break;
    }
    const bool digit = c >= L'0' && c <= L'9';
    const bool letter = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
    // The symbols a profile name accepts besides letters, digits and the space.
    const bool symbol = c == L'#' || c == L'@' || c == L'$' || c == L'(' || c == L')' ||
                        c == L'+' || c == L'-' || c == L'_' || c == L'~' || c == L'.';
    if (digit || letter || symbol || c == L' ') {
      kept += c;
    }
  }
  const size_t first = kept.find_first_not_of(L' ');
  if (first == std::wstring::npos) {
    return std::wstring();
  }
  kept.erase(0, first);
  // A file name may not end in a space or a dot, and the folder name is a file name before anything.
  while (!kept.empty() && (kept.back() == L' ' || kept.back() == L'.')) {
    kept.pop_back();
  }
  if (kept.size() > 64) {
    kept.resize(64);
  }
  // "Default" is what the empty name already means, and a container by that name would ask the engine
  // for the same folder under another label: it folds back to no container at all.
  if (lstrcmpiW(kept.c_str(), L"Default") == 0) {
    return std::wstring();
  }
  return kept;
}

// Profile names are file names: Windows matches them without case, so two names that differ only there
// are one container and the engine opens the same folder for both.
bool SameContainer(const std::wstring& left, const std::wstring& right) {
  return lstrcmpiW(left.c_str(), right.c_str()) == 0;
}

// The list of containers names data, not the program: it lives beside the profiles it describes, so
// updating tiny -- which only copies the exe -- or uninstalling it -- which only takes the install
// folder away -- cannot lose it, and every copy of the app (the installed one, a copy on a stick, the
// build in this repository) reads the same list.
std::wstring ContainersPath() {
  const std::wstring folder = UserDataFolder();  // creates the folder if it is not there
  return folder.empty() ? std::wstring() : folder + L"\\" + kContainersFile;
}

// Ten fixed snapshots, shortcuts\0.to ... shortcuts\9.to, beside containers.ini. Opening a number
// that was never saved is not an error, it is a no-op.
std::wstring ShortcutPath(int number, bool createFolder) {
  if (number < 0 || number > 9) {
    return std::wstring();
  }
  const std::wstring folder = UserDataFolder();
  if (folder.empty()) {
    return std::wstring();
  }
  const std::wstring shortcuts = folder + L"\\" + kShortcutsFolder;
  if (createFolder) {
    CreateDirectoryW(shortcuts.c_str(), nullptr);
  }
  wchar_t name[8] = {};
  wsprintfW(name, L"%d.to", number);
  return shortcuts + L"\\" + name;
}

// The folder the listener reads at login. Creating it is the save's business; opening the folder to
// look at it can create it too, so the button never lands on an error.
std::wstring StartupFolder(bool createFolder) {
  const std::wstring folder = UserDataFolder();
  if (folder.empty()) {
    return std::wstring();
  }
  const std::wstring startup = folder + L"\\" + kStartupFolder;
  if (createFolder) {
    CreateDirectoryW(startup.c_str(), nullptr);
  }
  return startup;
}

// A name typed into the panel is remembered as typed; the folder is what the engine creates for it,
// "WV2Profile_" plus the name. That is also how a list that was lost gets rebuilt from the profiles
// themselves. Only folders whose tail comes back unchanged are offered: a recovered name the engine
// would put in another folder would open an empty profile instead of the one on disk.
void AddContainersOnDisk(std::vector<std::wstring>* names) {
  const std::wstring folder = UserDataFolder();
  if (folder.empty()) {
    return;
  }
  WIN32_FIND_DATAW entry = {};
  HANDLE find = FindFirstFileW((folder + L"\\EBWebView\\WV2Profile_*").c_str(), &entry);
  if (find == INVALID_HANDLE_VALUE) {
    return;
  }
  constexpr size_t kPrefix = 11;  // "WV2Profile_"
  std::vector<std::wstring> found;
  do {
    if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
      continue;
    }
    const std::wstring folderName(entry.cFileName);
    if (folderName.size() <= kPrefix) {
      continue;
    }
    const std::wstring tail = folderName.substr(kPrefix);
    const std::wstring name = SanitiseContainerName(tail);
    if (name.empty()) {
      continue;
    }
    std::wstring folded = name;
    CharLowerBuffW(&folded[0], (DWORD)folded.size());
    if (folded != tail) {
      continue;  // a folder this engine would not open under that same name
    }
    bool listed = false;
    for (const std::wstring& had : *names) {
      listed = listed || SameContainer(had, name);
    }
    for (const std::wstring& had : found) {
      listed = listed || SameContainer(had, name);
    }
    if (!listed) {
      found.push_back(name);
    }
  } while (FindNextFileW(find, &entry));
  FindClose(find);
  std::sort(found.begin(), found.end(), [](const std::wstring& a, const std::wstring& b) {
    return lstrcmpiW(a.c_str(), b.c_str()) < 0;
  });
  names->insert(names->end(), found.begin(), found.end());
}

// An INI that begins with a BOM is kept in Unicode by the profile API, and a container name is text
// the user typed: without it, anything outside the local code page comes back as question marks.
void CreateContainersFile(const std::wstring& path) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;  // another copy got there first; the write that follows tells the story
  }
  const unsigned char bom[] = {0xFF, 0xFE};
  DWORD written = 0;
  WriteFile(file, bom, sizeof(bom), &written, nullptr);
  CloseHandle(file);
}

// The list used to live in the options file, next to the exe, so updating from another copy or
// uninstalling took it away while the profiles stayed on disk. This builds the new file once: the rows
// the old section still has, plus the profiles already on disk -- the folders are what exists, and a
// list that was lost that way comes back instead of hiding data. From then on the file is the menu, so
// removing a row still only takes it out of the menu, as it always did.
static void InvalidateContainers();

void MigrateContainersOnce() {
  const std::wstring path = ContainersPath();
  if (path.empty() || FileExists(path)) {
    return;
  }
  std::vector<std::wstring> names;
  wchar_t settings[MAX_PATH] = {};
  SettingsPath(settings);
  if (settings[0]) {
    wchar_t section[8192] = {};
    const DWORD copied =
        GetPrivateProfileSectionW(kContainersSection, section, ARRAYSIZE(section), settings);
    if (copied != 0) {
      for (const wchar_t* at = section; *at; at += std::wcslen(at) + 1) {
        const std::wstring line(at);
        const std::wstring name = SanitiseContainerName(line.substr(0, line.find(L'=')));
        if (!name.empty()) {
          names.push_back(name);
        }
      }
    }
  }
  AddContainersOnDisk(&names);
  if (names.empty()) {
    return;  // nothing to carry over: the file appears with the first container
  }
  CreateContainersFile(path);
  for (const std::wstring& name : names) {
    WritePrivateProfileStringW(kContainersSection, name.c_str(), L"1", path.c_str());
  }
  InvalidateContainers();
}

// The options panel and the bar rebuild the list on every refresh; the file only changes when a
// container is remembered or the startup migration writes it. Another copy writes the same file,
// so the cache is keyed by the file's last write and not only by this process's own writes.
static std::vector<std::wstring> g_containersCache;
static bool g_containersValid = false;
static bool g_containersHadFile = false;
static ULARGE_INTEGER g_containersStamp = {};

static void InvalidateContainers() { g_containersValid = false; }

const std::vector<std::wstring>& ReadContainers() {
  // The folder does not change while the process lives: resolving it again meant a
  // GetEnvironmentVariableW and a CreateDirectoryW on every cache hit.
  static std::wstring cachedPath;
  if (cachedPath.empty()) {
    cachedPath = ContainersPath();
  }
  const std::wstring& path = cachedPath;
  bool hasFile = false;
  ULARGE_INTEGER stamp = {};
  if (!path.empty()) {
    WIN32_FILE_ATTRIBUTE_DATA file = {};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &file)) {
      hasFile = true;
      stamp.LowPart = file.ftLastWriteTime.dwLowDateTime;
      stamp.HighPart = file.ftLastWriteTime.dwHighDateTime;
    }
  }
  if (g_containersValid && hasFile == g_containersHadFile &&
      (!hasFile || stamp.QuadPart == g_containersStamp.QuadPart)) {
    return g_containersCache;
  }
  std::vector<std::wstring> names;
  if (hasFile) {
    wchar_t section[8192] = {};
    const DWORD copied =
        GetPrivateProfileSectionW(kContainersSection, section, ARRAYSIZE(section), path.c_str());
    if (copied != 0) {
      for (const wchar_t* at = section; *at; at += std::wcslen(at) + 1) {
        const std::wstring line(at);
        const std::wstring name = SanitiseContainerName(line.substr(0, line.find(L'=')));
        if (name.empty()) {
          continue;
        }
        bool listed = false;
        for (const std::wstring& had : names) {
          listed = listed || SameContainer(had, name);
        }
        if (!listed) {
          names.push_back(name);
        }
      }
    }
  }
  g_containersCache = std::move(names);
  g_containersValid = true;
  g_containersHadFile = hasFile;
  g_containersStamp = stamp;
  return g_containersCache;
}

// The value is never read: the key is the name and the line order is the menu's order.
void RememberContainer(const std::wstring& name) {
  if (name.empty()) {
    return;
  }
  const std::wstring path = ContainersPath();
  if (path.empty()) {
    return;
  }
  if (!FileExists(path)) {
    CreateContainersFile(path);
  }
  WritePrivateProfileStringW(kContainersSection, name.c_str(), L"1", path.c_str());
  InvalidateContainers();
}

// Firefox gives each container a colour, and the dot beside the name is how a window says which jar
// its page is in. Deriving it from the name keeps that answer the same in every window and stores
// nothing.
COLORREF ContainerColour(const std::wstring& name) {
  static const COLORREF palette[] = {
      RGB(0x37, 0xAD, 0xFF), RGB(0x00, 0xC7, 0x9A), RGB(0x51, 0xCD, 0x00), RGB(0xFF, 0xCB, 0x00),
      RGB(0xFF, 0x9F, 0x00), RGB(0xFF, 0x61, 0x3D), RGB(0xFF, 0x4B, 0xDA), RGB(0xAF, 0x51, 0xF5)};
  unsigned hash = 0;
  for (wchar_t c : name) {
    hash = hash * 31u + (unsigned)(c >= L'a' && c <= L'z' ? c - L'a' + L'A' : c);
  }
  return palette[hash % ARRAYSIZE(palette)];
}

// The menu of the options panel, in the file's order. A .to can name a container that was never added
// here -- the engine opens a profile by asking for it -- so the window's own name is listed too,
// instead of the menu pretending the window is in Default.
std::wstring ContainerOptions() {
  std::wstring html = L"<option value=\"\">Default</option>";
  const std::vector<std::wstring>& names = ReadContainers();
  bool listed = g_container.empty();
  for (const std::wstring& name : names) {
    const bool here = SameContainer(name, g_container);
    listed = listed || here;
    html += L"<option value=\"" + EscapeAttribute(name) + L"\"" + (here ? L" selected" : L"") +
            L">" + EscapeAttribute(name) + L"</option>";
  }
  if (!listed) {
    html += L"<option value=\"" + EscapeAttribute(g_container) + L"\" selected>" +
            EscapeAttribute(g_container) + L"</option>";
  }
  html += L"<option value=\"*\">Nuevo&hellip;</option>";
  return html;
}

// The brand line of the bar: the dot and the name of the container the window is in. Default is
// named too -- most windows never asked for a container, and that is exactly the case the line has
// to answer instead of staying blank. Its dot is the neutral one: a palette colour would make the
// default jar look like one somebody created.
std::wstring ContainerBrand() {
  const bool isDefault = g_container.empty();
  const COLORREF dot = isDefault ? RGB(0x5b, 0x6b, 0x7d) : ContainerColour(g_container);
  wchar_t colour[16] = {};
  wsprintfW(colour, L"#%02x%02x%02x", GetRValue(dot), GetGValue(dot), GetBValue(dot));
  return L"<span class=\"dot\" style=\"background:" + std::wstring(colour) + L"\"></span>" +
         (isDefault ? std::wstring(L"Default") : EscapeAttribute(g_container)) + L" &middot; ";
}

// A switch is app-wide: the other copies pick it up from the file instead of keeping their own.
void ShareSettings() {
  CollectInstances();
  for (HWND peer : g_instances) {
    if (peer != g_window) {
      PostMessageW(peer, kHotkeyMessage, kCommandSettings, 0);
    }
  }
}

void SetBlockOverlap(bool on) {
  if (g_blockOverlap == on) {
    return;
  }
  g_blockOverlap = on;
  SaveSettings();
  ShareSettings();
}

void SetPushOthers(bool on) {
  if (g_pushOthers == on) {
    return;
  }
  g_pushOthers = on;
  SaveSettings();
  ShareSettings();
}

void SetStripStays(bool on) {
  if (g_stripStays == on) {
    return;
  }
  g_stripStays = on;
  SaveSettings();
  ShareSettings();
}

void SetStripCloseWindow(bool on) {
  if (g_stripCloseWindow == on) {
    return;
  }
  g_stripCloseWindow = on;
  SaveSettings();
  ShareSettings();
}

void SetKeyRange(int value) {
  const int clamped = value < 0 ? 0 : (value > kKeyRangeMax ? kKeyRangeMax : value);
  if (g_keyRange == clamped && !g_keyRangeLocal) {
    return;
  }
  g_keyRange = clamped;
  g_keyRangeLocal = false;  // the slider is the app-wide control, always
  SaveSettings();
  ShareSettings();
  if (!g_keyColours.empty()) {
    RunColourKey();  // this window re-filters with the new margin straight away
  }
}

// The same value, but this window only: no file, no other copy. No re-filter either: both callers
// open a page right after, and the filter is applied again when that page finishes loading.
void UseStateKeyRange(int value) {
  const int clamped = value < 0 ? 0 : (value > kKeyRangeMax ? kKeyRangeMax : value);
  g_keyRange = clamped;
  g_keyRangeLocal = true;
}

// The notification area. One icon answers for the whole app: the copy that owns Ctrl+Alt+A holds it,
// so eight windows still cost one icon -- the same grouping the taskbar did -- and a click does what
// that chord does. Keeping the window out of the taskbar is a style, not a second window: the engine,
// the colour key and the window geometry never learn about it.


// "3 ventanas" is what says the icon is the app and not one of its windows. The count comes from the
// same enumeration the chord uses, so it is always the copies that exist right now.
