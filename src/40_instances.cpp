#include "tiny_internal.h"

void ToggleAllInstances();  // defined with the app-wide chord below

// Hiding and showing are commands rather than toggles: every copy of the app obeys the same one on
// the same press, so two of them can never drift into opposite states. A No ocultable window refuses
// here, which is the one place every hide path goes through. `force` is the shell's own hide/show
// cycle (a style change needs one), not a command: the window comes back in the same handler.
bool HideInstance(bool force) {
  if (!force && g_noHide) {
    return false;
  }
  if (!g_window || !IsWindowVisible(g_window)) {
    return false;
  }
  StopPicking();  // the picker holds the capture: it cannot outlive the window being on screen
  if (g_controller) {
    g_controller->put_IsVisible(FALSE);
  }
  ShowWindow(g_window, SW_HIDE);
  // A window nobody sees keeps its timers and scripts alive; suspending the engine stops them
  // until the window comes back. The answer is asynchronous: it only marks what Resume must undo.
  if (g_webview) {
    ComPtr<ICoreWebView2_3> webview3;
    if (SUCCEEDED(g_webview.As(&webview3)) && webview3) {
      webview3->TrySuspend(
          Callback<ICoreWebView2TrySuspendCompletedHandler>(
              [](HRESULT result, BOOL suspended) -> HRESULT {
                g_suspended = SUCCEEDED(result) && suspended;
                // A show that raced the suspend leaves it landing on a visible window, where
                // put_IsVisible(TRUE) does not undo it: the page stays frozen with a stale cursor.
                if (g_suspended && g_window && IsWindowVisible(g_window) && g_webview) {
                  ComPtr<ICoreWebView2_3> again;
                  if (SUCCEEDED(g_webview.As(&again)) && again) {
                    again->Resume();
                  }
                  g_suspended = false;
                }
                return S_OK;
              })
              .Get());
    }
  }
  return true;
}

// Only one copy comes back holding the keyboard (`focus`); several windows activating at once
// would fight over the foreground and leave none of them ready to type.
void ShowInstance(bool focus) {
  if (!g_window) {
    return;
  }
  g_hiddenByW = false;  // visible again: W has nothing left to bring back
  ShowWindow(g_window, SW_SHOWNA);
  if (g_pinned) {
    SetWindowPos(g_window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  }
  if (g_controller) {
    // The engine was painting a window nobody could see: handing it the bounds again made it draw
    // on the way back, but re-sending an unchanged rectangle now re-lays out the page under the
    // WinRT tree. Only a real size change (WM_SIZE) or a new engine re-sends it; the visibility
    // flip is what brings the last frame back.
    RECT bounds = {};
    GetClientRect(g_window, &bounds);
    const bool changed =
        !g_engineBoundsValid || bounds.left != g_engineBounds.left ||
        bounds.top != g_engineBounds.top || bounds.right != g_engineBounds.right ||
        bounds.bottom != g_engineBounds.bottom;
    if (changed) {
      g_controller->put_Bounds(bounds);
      g_engineBounds = bounds;
      g_engineBoundsValid = true;
    }
    g_controller->put_IsVisible(TRUE);
    // Ask the engine, not a remembered flag: a TrySuspend still in flight has not reported yet
    // and would otherwise leave the page suspended on screen.
    ComPtr<ICoreWebView2_3> webview3;
    BOOL suspended = FALSE;
    if (g_webview && SUCCEEDED(g_webview.As(&webview3)) && webview3 &&
        SUCCEEDED(webview3->get_IsSuspended(&suspended)) && suspended) {
      webview3->Resume();
    }
    g_suspended = false;
  }
  if (!focus) {
    return;
  }
  if (!SetForegroundWindow(g_window)) {
    // Windows only hands the foreground to the process that owns the current input, and the chord
    // was typed while another app had it. Borrowing that thread's input state is what gets the
    // window back in front, ready to type, instead of showing up behind the keyboard focus.
    const HWND front = GetForegroundWindow();
    const DWORD frontThread = front ? GetWindowThreadProcessId(front, nullptr) : 0;
    const DWORD ourThread = GetCurrentThreadId();
    if (frontThread && frontThread != ourThread && AttachThreadInput(frontThread, ourThread, TRUE)) {
      SetForegroundWindow(g_window);
      AttachThreadInput(frontThread, ourThread, FALSE);
    }
  }
  SetFocus(g_window);
  if (g_controller) {
    g_controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
  }
}

// Closing a window closes two engines, and neither may be closed from inside WM_DESTROY: Close() is
// synchronous and pumps the message queue, so whatever it dispatches lands on a window that no longer
// exists -- and the profile is one, so a stall there freezes every other tiny window too (WebView2 runs
// a single browser process per user data folder, whatever the number of windows using it).
// The press therefore hides the window at once -- which is what the user reads as "closed" -- and the
// engines go down from the message loop, one turn later, with the window still alive.
void BeginClose() {
  if (g_closing || !g_window) {
    return;
  }
  g_closing = true;
  StopPicking();  // the pipette holds the capture and draws its own cursor over the whole desktop
  HideStrip();
  ShowWindow(g_window, SW_HIDE);
  PostMessageW(g_window, kHotkeyMessage, kCommandClosed, 0);
}

void HandleHotkey(UINT id, LPARAM data) {
  // On the way out, only the teardown itself is answered.
  if (g_closing && id != kCommandClosed) {
    return;
  }
  if (id == kHotkeyBar) {
    ToggleStartSurface();
  } else if (id == kHotkeyQuit) {
    PostMessageW(g_window, WM_CLOSE, 0, 0);
  } else if (id == kHotkeyDuplicate) {
    DuplicateInNewInstance();
  } else if (id == kHotkeyState) {
    StateChord();
  } else if (id == kHotkeyBack) {
    StepHistory(false);
  } else if (id == kHotkeyForward) {
    StepHistory(true);
  } else if (id == kHotkeyHide) {
    ToggleAllInstances();
  } else if (id == kHotkeyOne) {
    ToggleOneInstance();
  } else if (id == kHotkeyNoHide) {
    SetNoHide(!g_noHide);
  } else if (id == kHotkeyFlipH) {
    g_flipH = !g_flipH;
    ApplyFlip();
  } else if (id == kHotkeyFlipV) {
    g_flipV = !g_flipV;
    ApplyFlip();
  } else if (id == kHotkeyLink) {
    ToggleLinked();
  } else if (id >= kHotkeySaveShortcut && id < kHotkeySaveShortcut + 10) {
    SaveShortcut((int)(id - kHotkeySaveShortcut));
  } else if (id == kCommandHideAll) {
    HideInstance();
  } else if (id == kCommandShowAll) {
    ShowInstance(data != 0);
  } else if (id == kCommandHideOne) {
    // Only when it really went away: the next W brings this one back, not another. A No ocultable
    // window stays visible and keeps W free for the window it did hide.
    g_hiddenByW = HideInstance();
  } else if (id == kCommandShowOne) {
    ShowInstance(data != 0);
  } else if (id == kCommandFocus) {
    // A move or a resize asks to be foreground like a plain click would have made it: the per-window
    // chords read the foreground, and the swallowed press never gave it to this window.
    ShowInstance(true);
  } else if (id == kCommandReused) {
    // Ctrl+Alt+T found this window unused, so it is this window that answers the chord: it comes
    // forward and shows the same start page a window that has just been created shows, with the caret
    // in the address field and nothing else touched.
    ShowInstance(true);
    ShowBar();
  } else if (id == kCommandSettings) {
    LoadSettings();  // another copy changed a switch: take its answer from the file
    ApplyTrayMode();
    if (!g_keyColours.empty()) {
      RunColourKey();
    }
  } else if (id == kCommandTrayTake) {
    ApplyTrayMode();  // the icon is free: this copy may be the one to adopt it
  } else if (id == kCommandTrayTip) {
    UpdateTrayTip();
  } else if (id == kCommandContainer) {
    // The engine is replaced here and never inside its own callback, which is where the request comes
    // from. Window, size and zoom stay; the page is reloaded by the new profile.
    if (g_controller) {
      g_controller->get_ZoomFactor(&g_restoreZoom);
      g_restoreZoomSet = true;
      g_restoreZoomFromState = false;  // the fit's factor: it must not become a frozen zoom
      g_pendingTarget = g_url;
      g_pendingSet = true;
      g_documents = 0;
      TeardownEngine();
      if (!g_pendingTarget.empty()) {
        ShowStartSkeleton();  // the page is reloaded in the new profile: cover the wait
      }
      CreateWebView();
    }
  } else if (id == kHotkeyPass) {
    const bool wasPassing = g_pass;
    if (!wasPassing && !g_pagePanel.empty()) {
      // The sheet lives in the page and would be unclickable once the mouse leaves: close it first.
      if (g_webview) {
        g_webview->ExecuteScript(
            L"(function(){var p=document.getElementById('tiny-panel');if(p){p.remove();}})();",
            nullptr);
      }
      g_pagePanel.clear();
    }
    SetPass(!wasPassing);
    if (wasPassing) {
      ShowInstance(true);
    }
  } else if (id == kHotkeyAlphaUp) {
    SetAlpha(g_alpha + 5);
  } else if (id == kHotkeyAlphaDown) {
    SetAlpha(g_alpha - 5);
  } else if (id == kHotkeyPick) {
    TogglePicking();
  } else if (id == kCommandPick) {
    // The screen pixel under the click, read from the desktop so it works over any window. The
    // cursor steps out of the way first: its tip sits exactly on the pixel being read.
    ShowCursor(FALSE);
    const COLORREF picked = ScreenPixel(g_pickAt);
    ShowCursor(TRUE);
    if (picked != CLR_INVALID) {
      ApplyColourKey(picked);
    }
    // Still armed, and still holding the capture: the next click takes another colour. Leaving is
    // Escape or the right button, and it keeps everything picked so far.
    if (g_picking && g_pickCursor) {
      SetCursor(g_pickCursor);
    }
  } else if (id == kCommandPickCancel) {
    StopPicking();
  } else if (id == kCommandClosed) {
    // The engines, in the order the window stops needing them: the strip's first (it is the second
    // controller of the same environment), then the page's, and only then the window, whose WM_DESTROY
    // finds nothing engine-shaped left to do.
    DestroyStrip();
    g_webview.Reset();
    if (g_controller) {
      g_controller->Close();
      g_controller.Reset();
    }
    DestroyWindow(g_window);
  }
}

// Global shortcuts through a low-level keyboard hook: RegisterHotKey registered fine but
// never fired for this window, and the hook is what every global-shortcut tool uses.
// Virtual-key codes for letters are the uppercase character values: 'S' = 0x53, 'X' = 0x58,
// 'D' = 0x44, 'Z' = 0x5A, 'C' = 0x43, 'W' = 0x57. Registering the lowercase values is accepted but
// never matches.


// Only one copy of the app drives Ctrl+Alt+A. The named object is the arbiter: whoever creates it
// owns the chord, and a copy started later takes it over once the previous owner has exited.
constexpr wchar_t kChordOwner[] = L"TinyBrowserChordOwner";

bool WeOwnTheChord() {
  if (g_chordOwner) {
    return true;
  }
  HANDLE created = CreateMutexW(nullptr, FALSE, kChordOwner);
  if (!created) {
    return false;
  }
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(created);
    return false;
  }
  g_chordOwner = created;
  return true;
}

// Every open copy, hidden ones included -- a hidden window is still a window, and it is exactly
// the one that has to come back. Whether it is visible is asked where the answer is needed, in the
// same pass that decides, so the decision does not change halfway through hiding or showing them.
//
// No fixed size on purpose: with a ceiling the copies past it simply vanished from the layout, and
// the duplicate search went on to place windows on top of the ones it could not see.

// Ceiling for the drag/push snapshot only, which lives in fixed arrays. Past this many copies a drag
// stops respecting the ones it did not read; a screen this size cannot really hold that many.

void CollectInstances() {
  g_instances.clear();
  // The class is what defines an instance, and the system already indexes the top-level windows by
  // it: walking the class chain skips the rest of the desktop, which is where the old EnumWindows
  // spent its time. Hidden windows are included, as before.
  for (HWND window = FindWindowExW(nullptr, nullptr, kWindowClass, nullptr); window;
       window = FindWindowExW(nullptr, window, kWindowClass, nullptr)) {
    g_instances.push_back(window);
  }
}

// Whether Ctrl+Alt+A may still hide a copy. This window answers from its own flag; any other one
// answers over a message, because every window is a process of its own. A peer that does not answer
// counts as hideable: it is the peer itself that refuses the command, and this only picks which of
// the two commands the press means.
bool InstanceMayHide(HWND peer) {
  if (peer == g_window) {
    return !g_noHide;
  }
  DWORD_PTR answer = 0;
  if (SendMessageTimeoutW(peer, kAskNoHide, 0, 0, SMTO_ABORTIFHUNG, 300, &answer) && answer == 0) {
    return false;
  }
  return true;
}

// The direction Ctrl+Alt+A (and the icon) takes. A No ocultable window is visible for ever, so
// counting it in the raw "any copy visible" test would pin the chord to "hide" and the copies it did
// hide could never come back.
bool AnyHideableInstanceVisible() {
  CollectInstances();
  for (HWND peer : g_instances) {
    if (IsWindowVisible(peer) && InstanceMayHide(peer)) {
      return true;
    }
  }
  return false;
}

// Ctrl+Alt+A acts on the whole app: one press hides every copy, the next brings every copy back.
// The direction comes from what is on screen at that moment -- any hideable copy visible means hide,
// none means show -- so a mixed state repairs itself instead of each window flipping its own.
void ToggleAllInstances() {
  if (!g_window) {
    return;
  }
  const UINT command = AnyHideableInstanceVisible() ? kCommandHideAll : kCommandShowAll;
  for (HWND peer : g_instances) {
    const LPARAM focus = (command == kCommandShowAll && peer == g_window) ? 1 : 0;
    PostMessageW(peer, kHotkeyMessage, command, focus);
  }
  UpdateTrayTip();
}

// Ctrl+Alt+W is one window at a time: it hides the copy being used, and the next press brings that
// same copy back instead of hiding another one. The memory is the flag above, asked over a message,
// so it does not travel with the chord when that changes hands.
void ToggleOneInstance() {
  if (!g_window) {
    return;
  }
  CollectInstances();
  HWND hidden = nullptr;
  for (HWND peer : g_instances) {
    if (peer == g_window) {
      if (g_hiddenByW) {
        hidden = g_window;
      }
      continue;
    }
    DWORD_PTR answer = 0;
    if (SendMessageTimeoutW(peer, kAskHiddenByW, 0, 0, SMTO_ABORTIFHUNG, 300, &answer) &&
        answer != 0) {
      hidden = peer;
      break;
    }
  }
  if (hidden) {
    // Back from anywhere: the press is the user asking for that window, keyboard included.
    PostMessageW(hidden, kHotkeyMessage, kCommandShowOne, 1);
    return;
  }
  // Nothing hidden by W: hide the copy in use, and only that one. With another program in front
  // there is no "the one in use" to hide, so the press does nothing.
  const HWND front = GetForegroundWindow();
  for (HWND peer : g_instances) {
    if (front && (peer == front || IsChild(peer, front))) {
      PostMessageW(peer, kHotkeyMessage, kCommandHideOne, 0);
      return;
    }
  }
}

// The file sits beside the exe. Writing it can fail (a read-only folder) and that is fine: the
// switches then simply last for the session.
