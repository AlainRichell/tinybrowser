void FillTrayTip(wchar_t* tip, size_t length) {
  CollectInstances();
  const size_t count = g_instances.size();
  if (count > 1) {
    StringCchPrintfW(tip, length, L"Tiny Browser - %u ventanas", (unsigned)count);
  } else {
    StringCchCopyW(tip, length, L"Tiny Browser");
  }
}

void UpdateTrayTip() {
  if (!g_trayIconAdded || !g_window) {
    return;
  }
  NOTIFYICONDATAW icon = {};
  icon.cbSize = sizeof(icon);
  icon.hWnd = g_window;
  icon.uID = kTrayId;
  icon.uFlags = NIF_TIP;
  FillTrayTip(icon.szTip, ARRAYSIZE(icon.szTip));
  Shell_NotifyIconW(NIM_MODIFY, &icon);
}

// The tooltip counts the copies, so every copy that appears or disappears tells the one holding the
// icon to count again. This copy is skipped: it is already counted, or already gone.
void RefreshTrayCountEverywhere() {
  CollectInstances();
  for (HWND peer : g_instances) {
    if (peer != g_window) {
      PostMessageW(peer, kHotkeyMessage, kCommandTrayTip, 0);
    }
  }
}

void AddTrayIcon() {
  if (!g_window || g_trayIconAdded) {
    return;
  }
  NOTIFYICONDATAW icon = {};
  icon.cbSize = sizeof(icon);
  icon.hWnd = g_window;
  icon.uID = kTrayId;
  icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  icon.uCallbackMessage = kTrayMessage;
  icon.hIcon = g_trayIcon ? g_trayIcon : LoadIconW(nullptr, IDI_APPLICATION);
  FillTrayTip(icon.szTip, ARRAYSIZE(icon.szTip));
  // Add first, modify second: a shell that already knows this icon (an explorer that came back)
  // answers the add with a failure, and the modify is what puts it in place again.
  if (Shell_NotifyIconW(NIM_ADD, &icon) || Shell_NotifyIconW(NIM_MODIFY, &icon)) {
    g_trayIconAdded = true;
  }
}

bool RemoveTrayIcon() {
  if (!g_trayIconAdded) {
    return false;
  }
  NOTIFYICONDATAW icon = {};
  icon.cbSize = sizeof(icon);
  icon.hWnd = g_window;
  icon.uID = kTrayId;
  Shell_NotifyIconW(NIM_DELETE, &icon);
  g_trayIconAdded = false;
  return true;
}

// A copy with no arguments opens on the bar: there is no page to duplicate, and the bar is what a
// brand new window shows.
void LaunchNewWindow() {
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  ShellExecuteW(nullptr, L"open", exe, L"", nullptr, SW_SHOWNORMAL);
}

// The clipboard, when it holds a link, is the "open this without leaving what I am doing" case:
// the peek hotkey reads it and the same tiny opens as a temporary window.
std::wstring ClipboardText() {
  if (!OpenClipboard(nullptr)) {
    return std::wstring();
  }
  std::wstring text;
  if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
    if (const wchar_t* locked = (const wchar_t*)GlobalLock(data)) {
      text.assign(locked);
      if (text.size() > 2048) {
        text.resize(2048);
      }
      GlobalUnlock(data);
    }
  }
  CloseClipboard();
  return Trim(text);
}

void LaunchPeek(const std::wstring& text) {
  if (text.empty()) {
    return;
  }
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  const std::wstring arguments = L"--peek \"" + text + L"\"";
  ShellExecuteW(nullptr, L"open", exe, arguments.c_str(), nullptr, SW_SHOWNORMAL);
}

// A composite .to opens one window per slot: the process that got the file keeps slot0 and starts
// the rest, each with --slot N, so every window applies its own section and its own container.
void LaunchStateSlot(const std::wstring& path, int slot) {
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  const std::wstring arguments = L"--slot " + std::to_wstring(slot) + L" \"" + path + L"\"";
  ShellExecuteW(nullptr, L"open", exe, arguments.c_str(), nullptr, SW_SHOWNORMAL);
}

void CloseEveryInstance() {
  CollectInstances();
  for (HWND peer : g_instances) {
    PostMessageW(peer, WM_CLOSE, 0, 0);
  }
}

void ShowTrayMenu() {
  if (!g_window) {
    return;
  }
  // Same direction as the chord, so a No ocultable copy does not keep the menu saying "Ocultar
  // todas" while everything it could hide is already gone.
  const bool anyVisible = AnyHideableInstanceVisible();
  HMENU menu = CreatePopupMenu();
  if (!menu) {
    return;
  }
  AppendMenuW(menu, MF_STRING, kTrayMenuToggle, anyVisible ? L"Ocultar todas" : L"Mostrar todas");
  AppendMenuW(menu, MF_STRING, kTrayMenuNew, L"Ventana nueva");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kTrayMenuQuit, L"Salir");
  POINT at = {};
  GetCursorPos(&at);
  // The menu belongs to this thread, and handing it the foreground first is what makes a click
  // anywhere else close it instead of leaving it on screen.
  SetForegroundWindow(g_window);
  const UINT chosen = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, at.x,
                                     at.y, 0, g_window, nullptr);
  DestroyMenu(menu);
  PostMessageW(g_window, WM_NULL, 0, 0);
  if (chosen == kTrayMenuToggle) {
    ToggleAllInstances();
    UpdateTrayTip();
  } else if (chosen == kTrayMenuNew) {
    LaunchNewWindow();
  } else if (chosen == kTrayMenuQuit) {
    CloseEveryInstance();
  }
}

void OnTrayMessage(LPARAM lparam) {
  const UINT event = LOWORD(lparam);
  if (event == WM_LBUTTONUP) {
    ToggleAllInstances();
    UpdateTrayTip();
  } else if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU) {
    ShowTrayMenu();
  }
}

// The switch is app-wide, so every copy obeys it; the icon is not, and only the copy that owns the
// chord may hold it. That is what keeps one icon when another window turns the option on.
void ApplyTrayMode() {
  if (!g_window) {
    return;
  }
  const LONG_PTR style = GetWindowLongPtrW(g_window, GWL_EXSTYLE);
  // Pinned follows the app's own rule. Unpinned is a normal window and asks for a taskbar button and
  // a place in Alt+Tab whatever the tray option says: with a maximised window over it, that button is
  // the only way back.
  const bool toolWindow = (g_pinned && g_trayOnly) || g_peek;
  LONG_PTR wanted = toolWindow ? (style | WS_EX_TOOLWINDOW) : (style & ~WS_EX_TOOLWINDOW);
  wanted = g_pinned ? (wanted & ~WS_EX_APPWINDOW) : (wanted | WS_EX_APPWINDOW);
  if (wanted != style) {
    SetWindowLongPtrW(g_window, GWL_EXSTYLE, wanted);
    // The shell reads that style when a window shows, so a live switch needs one hide/show cycle.
    // Focus is only taken back when this window was the one in front.
    if (IsWindowVisible(g_window)) {
      const bool wasFocused = GetForegroundWindow() == g_window;
      HideInstance(true);  // the style cycle, not the chord: the gate would leave the shell behind
      ShowInstance(wasFocused);
    }
  }
  if (g_peek) {
    return;  // a peek is temporary: the icon belongs to the windows that stay
  }
  if (!g_trayOnly) {
    RemoveTrayIcon();
    return;
  }
  if (!WeOwnTheChord()) {
    return;
  }
  AddTrayIcon();
  UpdateTrayTip();
}

void SetTrayOnly(bool on) {
  if (g_trayOnly == on) {
    return;
  }
  g_trayOnly = on;
  SaveSettings();
  ShareSettings();
  ApplyTrayMode();
}

bool g_ctrlDown = false;
bool g_altDown = false;
bool g_shiftDown = false;
// Auto-repeat guard per chord. It lives here, not inside the hook, because a window that starts with
// the keys already held has to be told about them (see SeedHotkeyState).
bool g_hotkeyDown[kHotkeyCount] = {};
// The same guard for the ten number chords, which are not in kHotkeys: the listener owns their
// plain form, so the hook only ever sees them with Shift down.
bool g_shortcutDown[10] = {};

// A window born while Ctrl+Alt (and maybe the letter) are already held never sees those keydowns:
// without this, the copy opened by the first Ctrl+Alt+D answers nothing until the user lets go and
// presses the chord again.
