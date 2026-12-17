#include "tiny_internal.h"

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int showCommand) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  // Explorer can restart while the app runs; it asks every window with this message to put its
  // notification icon back.
  g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  const std::wstring arguments = Trim(commandLine ? commandLine : L"");
  // What Settings > Installed apps runs: no window, no engine, and nothing restated on the way out.
  if (lstrcmpiW(arguments.c_str(), L"--uninstall") == 0) {
    return UninstallFromCommandLine();
  }
  // The login entry and the install panel both run this one: no window, no engine, no options read.
  // Only the login entry carries --startup; an update restarts the listener without reopening the
  // startup snapshots.
  if (lstrcmpiW(arguments.c_str(), L"--listener") == 0 ||
      lstrcmpiW(arguments.c_str(), L"--listener --startup") == 0) {
    return RunListener(lstrcmpiW(arguments.c_str(), L"--listener --startup") == 0);
  }
  LoadSettings();
  // The container list moved to the user's data folder: import the rows the old options file still
  // has before anything reads the list or adds to it.
  MigrateContainersOnce();
  // The association records the path of the exe that wrote it, so it is restated on every start:
  // after moving the exe, double-clicking one of those files still opens this build.
  EnsureAssociation();
  WriteUninstallEntry();  // the version Settings shows follows the copy that is installed
  // Options in front of the address, all optional: --place x y width height (the spot a duplicate was
  // given), --key (the colours it had keyed, as the same decimal list the .to files use), --range (its
  // margin, only when that one was not the app-wide value), --radius (the corners it had, 0-100),
  // --container (the profile it runs in, quoted because a name may carry a space) and --nohide (it
  // must stay on screen when the hide chords are pressed).
  std::wstring rest = arguments;
  while (StartsWith(rest, L"--")) {
    const size_t gap = rest.find(L' ');
    if (gap == std::wstring::npos) {
      break;  // an option with no value: whatever is left is the address
    }
    const std::wstring option = rest.substr(0, gap);
    rest = Trim(rest.substr(gap + 1));
    if (option == L"--place") {
      const wchar_t* at = rest.c_str();
      long values[4] = {};
      for (int i = 0; i < 4; ++i) {
        wchar_t* end = nullptr;
        values[i] = std::wcstol(at, &end, 10);
        if (end == at) {
          break;
        }
        at = end;
      }
      g_placedRect.left = (int)values[0];
      g_placedRect.top = (int)values[1];
      g_placedRect.right = (int)(values[0] + values[2]);
      g_placedRect.bottom = (int)(values[1] + values[3]);
      g_hasPlacedRect = values[2] > 0 && values[3] > 0;
      rest = Trim(rest.substr((size_t)(at - rest.c_str())));
    } else if (option == L"--key") {
      const size_t end = rest.find(L' ');
      const std::wstring list = end == std::wstring::npos ? rest : rest.substr(0, end);
      ParseColourList(list.c_str(), &g_keyColours);
      rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
    } else if (option == L"--range") {
      const long value = std::wcstol(rest.c_str(), nullptr, 10);
      g_keyRange = (int)(value < 0 ? 0 : (value > kKeyRangeMax ? kKeyRangeMax : value));
      g_keyRangeLocal = true;  // the margin of the window that was duplicated, not this one's
      const size_t end = rest.find(L' ');
      rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
    } else if (option == L"--radius") {
      const long value = std::wcstol(rest.c_str(), nullptr, 10);
      g_cornerRadius = (int)(value < 0 ? 0 : (value > kCornerMax ? kCornerMax : value));
      const size_t end = rest.find(L' ');
      rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
    } else if (option == L"--nohide") {
      g_noHide = true;  // a duplicate of a window that may not be hidden
    } else if (option == L"--alpha") {
      const long value = std::wcstol(rest.c_str(), nullptr, 10);
      g_alpha = (int)(value < 20 ? 20 : (value > 100 ? 100 : value));
      const size_t end = rest.find(L' ');
      rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
    } else if (option == L"--pass") {
      g_pass = true;  // a duplicate of a window that was passing clicks through
    } else if (option == L"--peek") {
      g_peek = true;  // a temporary window: it closes when it loses focus
    } else if (option == L"--flip-h") {
      g_flipH = true;  // no value: it is a switch like --nohide
    } else if (option == L"--flip-v") {
      g_flipV = true;
    } else if (option == L"--container") {
      // Quoted by whoever sends it, because a container name may carry a space.
      std::wstring name;
      if (!rest.empty() && rest.front() == L'"') {
        const size_t close = rest.find(L'"', 1);
        name = rest.substr(1, close == std::wstring::npos ? std::wstring::npos : close - 1);
        rest = close == std::wstring::npos ? std::wstring() : Trim(rest.substr(close + 1));
      } else {
        const size_t end = rest.find(L' ');
        name = end == std::wstring::npos ? rest : rest.substr(0, end);
        rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
      }
      g_container = SanitiseContainerName(name);
    } else if (option == L"--slot") {
      // A composite .to opens one process per window: this one shows section N of the file.
      g_slotIndex = (int)std::wcstol(rest.c_str(), nullptr, 10);
      const size_t end = rest.find(L' ');
      rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
    } else {
      break;
    }
  }
  g_startTarget = Trim(rest);
  if (g_startTarget.size() >= 2 && g_startTarget.front() == L'"' && g_startTarget.back() == L'"') {
    g_startTarget = g_startTarget.substr(1, g_startTarget.size() - 2);
  }
  // Explorer hands a double-clicked .to over as the only argument, and it is a snapshot rather
  // than an address: opening it is what the file is for.
  if (IsStatePath(g_startTarget)) {
    std::vector<TinyState> states;
    if (ReadStates(g_startTarget, &states)) {
      const std::wstring statePath = g_startTarget;
      const int wanted = g_slotIndex > 0 ? g_slotIndex : 0;
      if (wanted >= (int)states.size()) {
        g_startTarget.clear();  // the file changed under a child: it opens as a bar instead
      } else {
        const TinyState& state = states[wanted];
        g_startTarget = state.url;
        if (state.hasRect) {
          g_placedRect = KeepOnDesktop(state.rect);
          g_hasPlacedRect = true;
        }
        g_stateZoom = state.zoom;
        g_stateZoomOnce = true;
        g_keyColours = state.keyColours;
        // The window is created in the container the file carries, so the engine it starts with is
        // already that profile and nothing has to be reloaded afterwards.
        g_container = state.container;
        if (state.pinned >= 0) {
          g_pinned = state.pinned != 0;  // the window is created with the pin the file carries
        }
        if (state.radius >= 0) {
          g_cornerRadius = state.radius;  // ... and with the shape it carries
        }
        g_flipH = (state.flip & 1) != 0;  // ... and the mirror it carries
        g_flipV = (state.flip & 2) != 0;
        if (state.noHide >= 0) {
          g_noHide = state.noHide != 0;  // ... and its answer to hiding
        }
        if (state.alpha >= 0) {
          g_alpha = state.alpha;  // ... and the fade it carries
        }
        if (state.pass >= 0) {
          g_pass = state.pass != 0;  // ... and whether its mouse passed through
        }
        if (state.keyRange >= 0) {
          UseStateKeyRange(state.keyRange);  // the snapshot's margin, not the app's
        }
        RememberStateFolder(statePath);
        // Slot0 is the process Explorer, the listener or a number chord started: it brings the rest
        // of the group with it, one process per section.
        if (wanted == 0) {
          for (size_t index = 1; index < states.size(); ++index) {
            LaunchStateSlot(statePath, (int)index);
          }
        }
      }
    } else {
      g_startTarget.clear();  // unreadable: the bar, not a search for a path
    }
  }
  // The page is known from the command line, long before the engine exists. Remembering it here is
  // what lets Ctrl+Alt+D work in the first second of a new window instead of waiting for that page
  // to finish opening: the duplicate only needs to know which address to copy.
  if (!g_startTarget.empty()) {
    g_url = Normalize(g_startTarget);
  }
  // A window opened straight into a container -- by --container or by a .to -- puts that name in the
  // menu, so the other windows pick it from their panel instead of retyping it.
  RememberContainer(g_container);

  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(com)) {
    return 1;
  }
  OleInitialize(nullptr);  // the drop target is OLE, not plain COM; a failure only costs drag and drop

  const HICON iconBig = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(kIconId), IMAGE_ICON,
                                          GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
  const HICON iconSmall = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(kIconId), IMAGE_ICON,
                                            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
  g_trayIcon = iconSmall;  // the notification area shows the small one

  WNDCLASSEXW windowClass = {};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = WindowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.lpszClassName = kWindowClass;
  // No background brush: with composition hosting the window has no surface of its own, and a
  // brush here is exactly what would sit between the engine's transparent pixels and the desktop.
  windowClass.hbrBackground = nullptr;
  windowClass.hIcon = iconBig;
  windowClass.hIconSm = iconSmall;
  if (!RegisterClassExW(&windowClass)) {
    return 1;
  }

  const bool startsOnPage = !g_startTarget.empty();
  int x = 0;
  int y = 0;
  const UINT dpi = WindowDpi(nullptr);
  int width = ScaleForDpi(startsOnPage ? kWidth : kBarWidth, dpi);
  int height = ScaleForDpi(startsOnPage ? kHeight : kBarHeight, dpi);
  if (g_hasPlacedRect) {
    x = g_placedRect.left;
    y = g_placedRect.top;
    width = g_placedRect.right - g_placedRect.left;
    height = g_placedRect.bottom - g_placedRect.top;
  } else {
    DefaultPlacement(width, height, &x, &y);
  }
  // No redirection bitmap: the window owns no GDI surface, so what shows is exactly the composition
  // tree, alpha included. Without this the page could never be see-through to the desktop.
  // WS_EX_TOOLWINDOW is what keeps the button out of the taskbar (and out of Alt+Tab): the same
  // window, the same engine, only without a shell entry of its own.
  // La ventana se compone del arbol de DirectComposition en todos los casos: es lo que permite que
  // la pagina dibuje sus esquinas con alfa -- y el drag and drop de archivos llega por el IDropTarget
  // del host, que reenvia al motor.
  // A .to can open unpinned: then the window is born as a normal window, with its taskbar button.
  const bool toolWindow = (g_pinned && g_trayOnly) || g_peek;
  const DWORD exStyle = (g_pinned ? WS_EX_TOPMOST : WS_EX_APPWINDOW) |
                        (toolWindow ? WS_EX_TOOLWINDOW : 0) | WS_EX_NOREDIRECTIONBITMAP |
                        (g_pass ? (WS_EX_TRANSPARENT | WS_EX_LAYERED) : 0);
  g_window = CreateWindowExW(
      exStyle, kWindowClass, kTitle, WS_POPUP,
      x, y, width, height,
      nullptr, nullptr, instance, nullptr);
  if (!g_window) {
    return 1;
  }
  if (g_pass) {
    SetLayeredWindowAttributes(g_window, 0, 255, LWA_ALPHA);
  }
  // The OLE drop target is the host's, because the engine has no window of its own here.
  g_dropTarget.Attach(new DropTarget(g_window));
  RegisterDragDrop(g_window, g_dropTarget.Get());

  // WM_SETICON as well as the class icons: the taskbar reads the message, the class icons
  // only cover the window itself.
  SendMessageW(g_window, WM_SETICON, ICON_BIG, (LPARAM)iconBig);
  SendMessageW(g_window, WM_SETICON, ICON_SMALL, (LPARAM)iconSmall);

  // Both hooks have to be installed on the thread that runs the message loop.
  SeedHotkeyState();
  g_keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboard, GetModuleHandleW(nullptr), 0);
  g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, LowLevelMouse, GetModuleHandleW(nullptr), 0);
  // Out-of-context: the callback comes back on this thread's message loop, so no DLL is
  // involved. The bar's window is the only one the callback acts on.
  g_foregroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                     OnForegroundChanged, 0, 0,
                                     WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  g_minimizeHook = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND,
                                   nullptr, OnMinimizeStart, 0, 0,
                                   WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  // Own process on purpose: the downloads dialog is a window of this process under composition
  // hosting, and when WebView2 displaces it vertically its margins come out black.
  g_dialogHook = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_LOCATIONCHANGE, nullptr,
                                 OnOwnWindowEvent, GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);

  // A window that opens with a page paints its block from the first frame, before WebView2 exists.
  if (startsOnPage) {
    ShowStartSkeleton();
  }
  ShowWindow(g_window, showCommand);
  FitAndPlace();
  UpdateHaloOverlay();
  // Opened by hand, the app should be ready to type in: the window comes forward and keeps the
  // keyboard focus, and the engine is reminded of it once the controller exists.
  if (g_peek) {
    // A peek is dismissed by losing the foreground, so it has to own it first. ShowInstance's
    // attach trick is what wins it when the window that had it belongs to another process.
    ShowInstance(true);
  } else {
    SetForegroundWindow(g_window);
    SetFocus(g_window);
  }
  // The icon replaces the taskbar button, so it is there from the first frame.
  ApplyTrayMode();
  RefreshTrayCountEverywhere();
  CreateWebView();

  MSG message = {};
  while (GetMessageW(&message, nullptr, 0, 0)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }

  if (g_keyboardHook) {
    UnhookWindowsHookEx(g_keyboardHook);
    g_keyboardHook = nullptr;
  }
  if (g_mouseHook) {
    UnhookWindowsHookEx(g_mouseHook);
    g_mouseHook = nullptr;
  }
  if (g_foregroundHook) {
    UnhookWinEvent(g_foregroundHook);
    g_foregroundHook = nullptr;
  }
  if (g_minimizeHook) {
    UnhookWinEvent(g_minimizeHook);
    g_minimizeHook = nullptr;
  }
  if (g_dialogHook) {
    UnhookWinEvent(g_dialogHook);
    g_dialogHook = nullptr;
  }

  // The window is gone, so the copies left are the whole app: one of them adopts the icon if this
  // one held it, and the tooltip counts again either way.
  CollectInstances();
  for (HWND peer : g_instances) {
    PostMessageW(peer, kHotkeyMessage, g_heldTrayIcon ? kCommandTrayTake : kCommandTrayTip, 0);
  }

  CoUninitialize();
  return 0;
}
