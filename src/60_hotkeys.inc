void SeedHotkeyState() {
  g_ctrlDown = (GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0 ||
               (GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0;
  g_altDown = (GetAsyncKeyState(VK_LMENU) & 0x8000) != 0 ||
              (GetAsyncKeyState(VK_RMENU) & 0x8000) != 0;
  g_shiftDown = (GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0 ||
                (GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0;
  for (int i = 0; i < kHotkeyCount; ++i) {
    g_hotkeyDown[i] = (GetAsyncKeyState((int)kHotkeys[i].key) & 0x8000) != 0;
  }
  for (int digit = 0; digit < 10; ++digit) {
    g_shortcutDown[digit] = (GetAsyncKeyState(L'0' + digit) & 0x8000) != 0;
  }
}

bool HotkeyChordPressed(UINT key) {
  // Locked here instead of through GetAsyncKeyState, which does not report the injected
  // modifier state reliably while the hook is running.
  if (!g_ctrlDown || !g_altDown) {
    return false;
  }
  for (const HotkeyChord& chord : kHotkeys) {
    if (chord.key == key) {
      return true;
    }
  }
  return false;
}

// With several windows on screen a shortcut has to mean the one you are using. With a single
// window it keeps working from anywhere, which is how it behaved before clones existed.
int g_instanceCount = 0;

bool HotkeysApplyHere() {
  const HWND front = GetForegroundWindow();
  if (front && (front == g_window || IsChild(g_window, front))) {
    return true;
  }
  g_instanceCount = 0;
  EnumWindows(
      [](HWND window, LPARAM) -> BOOL {
        wchar_t name[64] = {};
        if (GetClassNameW(window, name, 64) > 0 && std::wcscmp(name, kWindowClass) == 0) {
          if (++g_instanceCount > 1) {
            return FALSE;  // two is all we need to know
          }
        }
        return TRUE;
      },
      0);
  return g_instanceCount <= 1;
}

bool BarIsAbove() {
  for (HWND window = GetTopWindow(nullptr); window; window = GetWindow(window, GW_HWNDNEXT)) {
    if (!IsWindowVisible(window)) {
      continue;
    }
    if (window == g_window) {
      return false;
    }
    wchar_t name[64] = {};
    if (GetClassNameW(window, name, ARRAYSIZE(name)) &&
        (lstrcmpiW(name, L"Shell_TrayWnd") == 0 ||
         lstrcmpiW(name, L"Shell_SecondaryTrayWnd") == 0)) {
      return true;
    }
  }
  return false;
}


// The bar is topmost too, and the shell reorders it a few milliseconds AFTER it reports the
// activation, so raising at that instant is usually too early and the bar stays in front until
// the next pass. These short passes are what win the race; each one only touches the z-order
// while the bar is really in front, so nothing moves when there is nothing to fix.
void KeepOverBar() {
  // An unpinned window goes behind what is in front, which is exactly what unpinning asked for.
  if (!g_pinned) {
    return;
  }
  // If the shell was quicker than its own event, the bar is already in front and this pass wins
  // right away.
  if (BarIsAbove()) {
    SetWindowPos(g_window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  }
  g_topmostRetries = 8;
  SetTimer(g_window, kTopmostTimer, 15, nullptr);
}

// A click on the bar is the reported case; a click on the desktop reorders the bar the same way,
// without anything of tiny being minimised. Another app, the Start menu and the notification
// panel are not answered, so the system keeps the z-order it gave them.
bool BringsTheBarForward(const wchar_t* name) {
  return lstrcmpiW(name, L"Shell_TrayWnd") == 0 ||
         lstrcmpiW(name, L"Shell_SecondaryTrayWnd") == 0 ||
         lstrcmpiW(name, L"Progman") == 0 || lstrcmpiW(name, L"WorkerW") == 0;
}

void CALLBACK OnForegroundChanged(HWINEVENTHOOK, DWORD event, HWND window, LONG object,
                                  LONG child, DWORD, DWORD) {
  if (event != EVENT_SYSTEM_FOREGROUND || window == nullptr || object != OBJID_WINDOW ||
      child != CHILDID_SELF || g_window == nullptr || !IsWindowVisible(g_window)) {
    return;
  }
  wchar_t name[64] = {};
  if (!GetClassNameW(window, name, ARRAYSIZE(name)) || !BringsTheBarForward(name)) {
    return;
  }
  KeepOverBar();
}

// Win+D minimises every window and the bar ends up in front on that same pass. It is answered
// here too because the desktop's own window is not always the one that takes the foreground.
void CALLBACK OnMinimizeStart(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child,
                              DWORD, DWORD) {
  if (event != EVENT_SYSTEM_MINIMIZESTART || window == nullptr || object != OBJID_WINDOW ||
      child != CHILDID_SELF || g_window == nullptr || !IsWindowVisible(g_window)) {
    return;
  }
  KeepOverBar();
}

LRESULT CALLBACK LowLevelKeyboard(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION) {
    const auto* key = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
    const bool pressed = wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN;
    if (g_picking && pressed && key->vkCode == VK_ESCAPE) {
      PostMessageW(g_window, kHotkeyMessage, kCommandPickCancel, 0);
      return 1;
    }

    switch (key->vkCode) {
      case VK_LCONTROL:
      case VK_RCONTROL:
      case VK_CONTROL:
        g_ctrlDown = pressed;
        break;
      case VK_LMENU:
      case VK_RMENU:
      case VK_MENU:
        g_altDown = pressed;
        break;
      case VK_LSHIFT:
      case VK_RSHIFT:
      case VK_SHIFT:
        g_shiftDown = pressed;
        break;
      default:
        break;
    }

    // Ctrl+Alt+plus / minus walk the fade five points at a time. Same target rule as the pass: the
    // copy the pointer is on, or the one in front, so a ghost under the cursor fades in place.
    if (key->vkCode == VK_OEM_PLUS || key->vkCode == VK_ADD || key->vkCode == VK_OEM_MINUS ||
        key->vkCode == VK_SUBTRACT) {
      if (!pressed) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
      }
      if (g_ctrlDown && g_altDown) {
        POINT at = {};
        GetCursorPos(&at);
        const HWND under = TopWindowAt(at);
        const bool mine = under == g_window || under == g_stripWindow || under == g_haloWindow ||
                          (under && GetWindow(under, GW_OWNER) == g_window);
        if (IsWindowVisible(g_window) && (mine || GetForegroundWindow() == g_window)) {
          const bool more = key->vkCode == VK_OEM_PLUS || key->vkCode == VK_ADD;
          PostMessageW(g_window, kHotkeyMessage, more ? kHotkeyAlphaUp : kHotkeyAlphaDown, 0);
          return 1;
        }
      }
      return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    // Ctrl+Alt+Shift+0..9 keeps this window as shortcuts\<digit>.to. Only the copy the chord applies
    // to swallows the key; the rest let it through, or the copy in front never sees the press. The
    // digits are not in kHotkeys, so Ctrl+Alt+digit still reaches the listener, which owns it.
    if (key->vkCode >= L'0' && key->vkCode <= L'9') {
      const int digit = (int)(key->vkCode - L'0');
      if (!pressed) {
        g_shortcutDown[digit] = false;
      } else if (g_ctrlDown && g_altDown && g_shiftDown) {
        const bool first = !g_shortcutDown[digit];
        g_shortcutDown[digit] = true;
        if (IsWindowVisible(g_window) && HotkeysApplyHere()) {
          if (first) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeySaveShortcut + (UINT)digit, 0);
          }
          return 1;
        }
      }
      return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    for (int i = 0; i < kHotkeyCount; ++i) {
      const HotkeyChord& chord = kHotkeys[i];
      if (key->vkCode != chord.key) {
        continue;
      }
      if (!pressed) {
        g_hotkeyDown[i] = false;
      } else if (!g_hotkeyDown[i]) {  // ignore auto-repeat
        g_hotkeyDown[i] = true;
        if (!HotkeyChordPressed(chord.key)) {
          break;
        }
        if (chord.id == kHotkeyPick) {
          // Arming belongs to one window: the one in front takes it, and once armed it can still be
          // cancelled from anywhere, because with the mouse captured another app may be in front.
          if (g_picking || HotkeysApplyHere()) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeyPick, 0);
            return 1;
          }
          break;
        }
        if (chord.id == kHotkeyHide) {
          // App-wide, so it no longer depends on which copy is in front. The hook chain stops at
          // the first hook that swallows the key, so a copy that does not own the chord must let it
          // through: swallowing it here would hide the press from the owner and nothing would
          // happen at all.
          if (WeOwnTheChord()) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeyHide, 0);
            return 1;
          }
          break;
        }
        if (chord.id == kHotkeyOne) {
          // One window at a time, but still app-wide: only the owner acts, and it decides from the
          // flags of every copy. Same hook-chain rule as Ctrl+Alt+A -- a copy that does not act has
          // to let the key through or the owner never sees the press.
          if (WeOwnTheChord()) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeyOne, 0);
            return 1;
          }
          break;
        }
        if (chord.id == kHotkeyPass) {
          // Only the copy the pointer is on toggles the pass: with clicks passing through, that is
          // the one the user is pointing at, and it is usually not the foreground window. The strip
          // and the resize band are owned by it, so pointing at them counts as pointing at the window.
          POINT at = {};
          GetCursorPos(&at);
          const HWND under = TopWindowAt(at);
          const bool mine = under == g_window || under == g_stripWindow || under == g_haloWindow ||
                            (under && GetWindow(under, GW_OWNER) == g_window);
          if (IsWindowVisible(g_window) && (mine || GetForegroundWindow() == g_window)) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeyPass, 0);
            return 1;
          }
          break;
        }
        // The per-window chords keep their rule, and a hidden window stays deaf to them: acting on
        // something nobody can see reads as a shortcut that does nothing.
        if (IsWindowVisible(g_window) && HotkeysApplyHere()) {
          // Only post from here: the hook must return fast or Windows drops it.
          PostMessageW(g_window, kHotkeyMessage, chord.id, 0);
          return 1;
        }
      }
      break;
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}



// The resize lives mostly OUTSIDE the visible shape: a halo this wide, in layout pixels, plus the
// first pixel inside the edge (kHaloInner), so the border the pointer lands on is grabbable too.
constexpr int kHalo = 4;
// The first layout pixel inside the visible edge is a handle too: that is the pixel the pointer
// lands on when it is "on the border", and the window owns it, so the cursor can stay stable there.
constexpr int kHaloInner = 1;
// How much of the border at a square corner is diagonal, measured along each side from the vertex.
constexpr int kCornerGrab = 30;
// A normal within this slope of an axis is that axis: tan(22.5 degrees), the sectors Windows uses
// for its own sizing borders.
constexpr double kAxisNormal = 0.4142135623730950;

extern HWND g_stripWindow;  // the floating strip is this window's own surface

// The centre of the corner the point belongs to, or false when it is not in a corner square.
