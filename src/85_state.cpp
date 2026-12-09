#include "tiny_internal.h"

bool IsStatePath(const std::wstring& text) {
  const size_t length = std::wcslen(kStateFileExtension);
  if (text.size() <= length) {
    return false;
  }
  return lstrcmpiW(text.c_str() + text.size() - length, kStateFileExtension) == 0;
}

// A snapshot may come from a bigger monitor, or from a spot this desktop no longer has: the
// rectangle is pulled back inside the desktop instead of opening a window nothing could reach.
RECT KeepOnDesktop(const RECT& wanted) {
  RECT desktop = {};
  DesktopBounds(&desktop);
  int width = wanted.right - wanted.left;
  int height = wanted.bottom - wanted.top;
  const int desktopWidth = desktop.right - desktop.left;
  const int desktopHeight = desktop.bottom - desktop.top;
  if (width > desktopWidth) width = desktopWidth;
  if (height > desktopHeight) height = desktopHeight;
  if (width < kMinWidth) width = kMinWidth;
  if (height < kMinHeight) height = kMinHeight;
  int left = wanted.left;
  int top = wanted.top;
  if (left + width > desktop.right) left = desktop.right - width;
  if (top + height > desktop.bottom) top = desktop.bottom - height;
  if (left < desktop.left) left = desktop.left;
  if (top < desktop.top) top = desktop.top;
  const RECT clamped = {left, top, left + width, top + height};
  return clamped;
}

// KeyColours is a comma separated list of the same decimal numbers KeyColour has always carried.
void ParseColourList(const wchar_t* text, std::vector<COLORREF>* colours) {
  colours->clear();
  const wchar_t* at = text;
  while (*at && colours->size() < kKeyColourMax) {
    wchar_t* end = nullptr;
    const unsigned long value = std::wcstoul(at, &end, 10);
    if (end == at) {
      break;  // nothing that looks like a number: the rest of the line is not ours
    }
    colours->push_back((COLORREF)value);
    at = end;
    while (*at == L',' || *at == L' ') {
      ++at;
    }
  }
}

bool ReadStateSection(const std::wstring& path, const wchar_t* section, TinyState* state) {
  if (!state || path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return false;
  }
  wchar_t url[2048] = {};
  if (!GetPrivateProfileStringW(section, L"Url", L"", url, ARRAYSIZE(url), path.c_str())) {
    return false;  // no such section: not one of ours
  }
  state->url = url;
  const int left = (int)GetPrivateProfileIntW(section, L"Left", 0, path.c_str());
  const int top = (int)GetPrivateProfileIntW(section, L"Top", 0, path.c_str());
  const int width = (int)GetPrivateProfileIntW(section, L"Width", 0, path.c_str());
  const int height = (int)GetPrivateProfileIntW(section, L"Height", 0, path.c_str());
  state->hasRect = width >= kMinWidth && height >= kMinHeight;
  if (state->hasRect) {
    state->rect.left = left;
    state->rect.top = top;
    state->rect.right = left + width;
    state->rect.bottom = top + height;
  }
  wchar_t colours[512] = {};
  GetPrivateProfileStringW(section, L"KeyColours", L"", colours, ARRAYSIZE(colours), path.c_str());
  ParseColourList(colours, &state->keyColours);
  if (state->keyColours.empty() &&
      GetPrivateProfileIntW(section, L"Keyed", 0, path.c_str()) != 0) {
    // Saved before the list existed: one colour, and nothing else.
    state->keyColours.push_back(
        (COLORREF)GetPrivateProfileIntW(section, L"KeyColour", 0, path.c_str()));
  }
  const int range = (int)GetPrivateProfileIntW(section, L"KeyRange", kKeyRangeMax + 1, path.c_str());
  state->keyRange = range <= kKeyRangeMax ? range : -1;
  // Wider than the fit's own limits on purpose: Ctrl+wheel can zoom a page past 100 %, and a state
  // that cannot remember that would come back looking nothing like it was saved.
  const int zoom = (int)GetPrivateProfileIntW(section, L"Zoom", 0, path.c_str());
  if (zoom >= 50 && zoom <= 5000) {
    state->zoom = zoom;
  }
  // Older snapshots say nothing about the pin: they open pinned, which was the only behaviour then.
  const int pinned = (int)GetPrivateProfileIntW(section, L"Pinned", (UINT)-1, path.c_str());
  state->pinned = (pinned == 0 || pinned == 1) ? pinned : -1;
  // Older snapshots say nothing about the corners: the window opens with the rectangle it had.
  const int radius = (int)GetPrivateProfileIntW(section, L"Radius", (UINT)-1, path.c_str());
  state->radius = (radius >= 0 && radius <= kCornerMax) ? radius : -1;
  // Older snapshots say nothing about hiding: the window keeps its own answer.
  const int noHide = (int)GetPrivateProfileIntW(section, L"NoHide", (UINT)-1, path.c_str());
  state->noHide = (noHide == 0 || noHide == 1) ? noHide : -1;
  // Older snapshots say nothing about the ghost: the window keeps its fade and its mouse.
  const int alpha = (int)GetPrivateProfileIntW(section, L"Alpha", (UINT)-1, path.c_str());
  state->alpha = (alpha >= 20 && alpha <= 100) ? alpha : -1;
  const int pass = (int)GetPrivateProfileIntW(section, L"Pass", (UINT)-1, path.c_str());
  state->pass = (pass == 0 || pass == 1) ? pass : -1;
  const int flip = (int)GetPrivateProfileIntW(section, L"Flip", 0, path.c_str());
  state->flip = (flip >= 0 && flip <= 3) ? flip : 0;
  // A snapshot without Container was taken before containers existed, which is the Default profile. A
  // name a folder would reject is folded the way the panel folds what the user types.
  wchar_t container[128] = {};
  GetPrivateProfileStringW(section, L"Container", L"", container, ARRAYSIZE(container), path.c_str());
  state->container = SanitiseContainerName(container);
  return !state->url.empty();
}

// Every [slotN] the file carries, in order, up to the first missing one. The [tiny] header has to
// be there: a file with slots but without it is not a tiny object. A file that only carries the old
// [tiny] section, with no slots, is not read either.
bool ReadStates(const std::wstring& path, std::vector<TinyState>* states) {
  if (!states) {
    return false;
  }
  states->clear();
  wchar_t header[16] = {};
  if (GetPrivateProfileStringW(kStateHeader, L"Version", L"", header, ARRAYSIZE(header),
                               path.c_str()) == 0) {
    return false;  // no [tiny] header: not one of ours
  }
  for (int index = 0; index < kMaxSlots; ++index) {
    wchar_t section[16] = {};
    wsprintfW(section, kSlotSectionFormat, index);
    TinyState state;
    if (!ReadStateSection(path, section, &state)) {
      break;
    }
    states->push_back(std::move(state));
  }
  return !states->empty();
}

// One slot as it goes into the file, and as a linked window hands it to the one that saves: the same
// keys Ctrl+Alt+G has always written, without the section header.
std::wstring StateFields(const TinyState& state) {
  std::wstring text = L"Version=1\r\n";
  auto append = [&text](const wchar_t* key, const std::wstring& value) {
    text += key;
    text += L'=';
    text += value;
    text += L"\r\n";
  };
  auto appendNumber = [&append](const wchar_t* key, int value) {
    wchar_t number[16] = {};
    wsprintfW(number, L"%d", value);
    append(key, number);
  };
  append(L"Url", state.url);
  if (state.hasRect) {
    appendNumber(L"Left", (int)state.rect.left);
    appendNumber(L"Top", (int)state.rect.top);
    appendNumber(L"Width", (int)(state.rect.right - state.rect.left));
    appendNumber(L"Height", (int)(state.rect.bottom - state.rect.top));
  }
  if (state.zoom > 0) {
    appendNumber(L"Zoom", state.zoom);
  }
  // Default writes nothing: a window that never asked for a container leaves the key out.
  if (!state.container.empty()) {
    append(L"Container", state.container);
  }
  appendNumber(L"Keyed", state.keyColours.empty() ? 0 : 1);
  if (!state.keyColours.empty()) {
    std::wstring list;
    for (COLORREF colour : state.keyColours) {
      if (!list.empty()) {
        list += L',';
      }
      wchar_t number[16] = {};
      wsprintfW(number, L"%u", (unsigned)colour);
      list += number;
    }
    append(L"KeyColours", list);
  }
  appendNumber(L"KeyRange", state.keyRange);
  appendNumber(L"Pinned", state.pinned == 0 ? 0 : 1);
  // Always written, zero included: a snapshot taken square has to come back square.
  appendNumber(L"Radius", state.radius);
  appendNumber(L"NoHide", state.noHide != 0 ? 1 : 0);
  appendNumber(L"Flip", state.flip);
  // Written always, like the flip: a window saved ghost comes back ghost, and a normal one normal.
  appendNumber(L"Alpha", state.alpha < 0 ? 100 : state.alpha);
  appendNumber(L"Pass", state.pass > 0 ? 1 : 0);
  return text;
}

// The file is written whole: a key the snapshot does not carry cannot survive from an older save.
// Unicode with a BOM because that is what the profile calls read back as wide text; the file is
// written here, not key by key, so a slot that came from another window lands exactly as it was.
bool WriteStateBodies(const std::wstring& path, const std::vector<std::wstring>& bodies) {
  if (path.empty() || bodies.empty()) {
    return false;
  }
  std::wstring text;
  text += L'\uFEFF';
  // The header names the file before any slot: a tiny object, not another .ini with the same keys.
  text += L'[';
  text += kStateHeader;
  text += L"]\r\nVersion=1\r\n\r\n";
  for (size_t index = 0; index < bodies.size(); ++index) {
    wchar_t section[16] = {};
    wsprintfW(section, kSlotSectionFormat, (int)index);
    text += L'[';
    text += section;
    text += L"]\r\n";
    text += bodies[index];
    if (!text.empty() && text.back() != L'\n') {
      text += L"\r\n";
    }
    text += L"\r\n";
  }
  DeleteFileW(path.c_str());
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD written = 0;
  const DWORD bytes = (DWORD)(text.size() * sizeof(wchar_t));
  const BOOL ok = WriteFile(file, text.c_str(), bytes, &written, nullptr);
  CloseHandle(file);
  if (!ok || written != bytes) {
    return false;
  }
  return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool WriteState(const std::wstring& path, const TinyState& state) {
  return WriteStateBodies(path, {StateFields(state)});
}

// The folder the last .to came from, kept for this run only: which file is in use is the file's
// own business, and the options file is not the place to remember it.

void RememberStateFolder(const std::wstring& path) {
  const size_t slash = path.find_last_of(static_cast<wchar_t>(92));
  if (slash != std::wstring::npos) {
    g_stateFolder = path.substr(0, slash);
  }
}

// The suggested name is the site's own, so a folder of them reads as the sites it holds.
std::wstring NameFromUrl(const std::wstring& url) {
  size_t start = url.find(L"://");
  start = start == std::wstring::npos ? 0 : start + 3;
  const size_t end = url.find_first_of(L"/?#", start);
  std::wstring name =
      url.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
  if (name.compare(0, 4, L"www.") == 0) {
    name = name.substr(4);
  }
  for (size_t i = 0; i < name.size(); ++i) {
    const wchar_t ch = name[i];
    // What Windows refuses in a file name, the path separator included.
    if (ch < 32 || ch == L':' || ch == L'*' || ch == L'?' || ch == L'"' || ch == L'<' ||
        ch == L'>' || ch == L'|' || ch == L'/' || ch == static_cast<wchar_t>(92)) {
      name[i] = L'_';
    }
  }
  if (name.empty()) {
    name = L"tiny";
  }
  name += kStateFileExtension;
  return name;
}

bool AskStateToSave(wchar_t* path, DWORD size, const std::wstring& suggested,
                    const std::wstring& folder) {
  lstrcpynW(path, suggested.c_str(), (int)size);
  OPENFILENAMEW dialog = {};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = g_window;
  dialog.lpstrFilter = L"tiny object (*.to)\0*.to\0Todos los archivos\0*.*\0";
  dialog.lpstrFile = path;
  dialog.nMaxFile = size;
  dialog.lpstrDefExt = L"to";
  dialog.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
  dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  // The file dialog is an ordinary window and this one is always on top: it steps down while the
  // dialog is open, or it would sit over the very fields being typed in.
  SetWindowPos(g_window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  const BOOL picked = GetSaveFileNameW(&dialog);
  SetWindowPos(g_window, g_pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  return picked == TRUE;
}

bool AskStateToOpen(wchar_t* path, DWORD size, const std::wstring& folder) {
  path[0] = 0;
  OPENFILENAMEW dialog = {};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = g_window;
  dialog.lpstrFilter = L"tiny object (*.to)\0*.to\0Todos los archivos\0*.*\0";
  dialog.lpstrFile = path;
  dialog.nMaxFile = size;
  dialog.lpstrDefExt = L"to";
  dialog.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  // The file dialog is an ordinary window and this one is always on top: it steps down while the
  // dialog is open, or it would sit over the very fields being typed in.
  SetWindowPos(g_window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  const BOOL picked = GetOpenFileNameW(&dialog);
  SetWindowPos(g_window, g_pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  return picked == TRUE;
}

// Installing is copying this exe into the user's own folder, putting that folder on the PATH so the
// command exists, and pointing the .to association at the copy. Every write goes to HKCU or to the
// user's profile, so none of it needs admin rights and none of it touches other accounts.
