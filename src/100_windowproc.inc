LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  // Explorer restarted: the shell lost every icon it had and asks the apps to put theirs back. Not
  // while closing: the icon goes away with this window.
  if (!g_closing && g_taskbarCreated && message == g_taskbarCreated) {
    g_trayIconAdded = false;
    ApplyTrayMode();
    return 0;
  }
  switch (message) {
    case WM_ERASEBKGND:
      return 1;  // nothing of our own to paint: the composition is the window
    case WM_NCHITTEST: {
      // There is no window region: the shape lives in the compositor, so a press on a clipped
      // corner belongs to whatever is behind the window.
      POINT at = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
      if (!InsideWindow(at)) {
        return HTTRANSPARENT;
      }
      break;
    }
    case WM_SIZE: {
      if (g_controller) {
        RECT bounds = {};
        GetClientRect(window, &bounds);
        g_controller->put_Bounds(bounds);
        g_engineBounds = bounds;
        g_engineBoundsValid = true;
        UpdateWindowClip();  // the compositor's superellipse follows the new client rectangle
        ApplyFlip();         // ... and the mirror keeps the same width and height
        // Re-fitting on every step of a drag re-zooms and re-measures the page at each pixel, which
        // makes the resize crawl and re-rasterise constantly. Wait for the drag to settle instead:
        // until then the page keeps the zoom it already had.
        SetTimer(window, kResizeTimer, kResizeSettle, nullptr);
      }
      return 0;
    }
    // The sizes in this file are layout pixels: on a monitor with another scale Windows suggests the
    // rectangle that keeps them the same, and taking it is what keeps the bar's buttons on screen
    // when the window is dragged to a screen that is not the one it was born on.
    case WM_DPICHANGED: {
      const RECT* suggested = reinterpret_cast<const RECT*>(lparam);
      if (suggested) {
        SetWindowPos(window, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    }
    case WM_TIMER:
      if (wparam == kPickTimer) {
        POINT tip = {};
        if (GetCursorPos(&tip)) {
          RefreshPickPreview(tip);
        }
      } else if (wparam == kFitTimer) {
        KillTimer(window, kFitTimer);
        OnFitTimer();
      } else if (wparam == kTopmostTimer) {
        if (g_pinned && BarIsAbove()) {
          SetWindowPos(g_window, HWND_TOPMOST, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        if (--g_topmostRetries <= 0) {
          KillTimer(window, kTopmostTimer);
        }
      } else if (wparam == kResizeTimer) {
        KillTimer(window, kResizeTimer);
        if (g_controller) {
          // No zoom reset here: the page is measured in CSS pixels, which do not depend on the
          // zoom factor, so a reset only made the content jump to 1:1 and back on every settle.
          StartFit();
        }
      } else if (wparam == kPeekTimer) {
        KillTimer(window, kPeekTimer);
        if (g_peek && !g_closing) {
          const HWND front = GetForegroundWindow();
          const HWND owner = front ? GetWindow(front, GW_OWNER) : nullptr;
          // The strip and page dialogs belong to this window: leaving for them is not leaving.
          if (front != window && owner != window) {
            BeginClose();
          }
        }
      }
      return 0;
    case WM_SHOWWINDOW:
      // A hidden window takes its strip with it: the strip belongs to that window, it is not a
      // window of its own. The halo surface follows the same rule.
      if (!wparam) {
        HideStrip();
      }
      UpdateHaloOverlay();
      break;
    case WM_WINDOWPOSCHANGED:
      RepositionStripIfShown();
      UpdateHaloOverlay();
      NotifyParentOrigin();  // the engine's own popups follow the window, not where it was born
      break;
    case kHotkeyMessage:
      HandleHotkey((UINT)wparam, lparam);
      return 0;
    case kTrayMessage:
      // The menu opens a modal loop of its own; a click on the icon while the engines are going down
      // must not put that on top of the teardown.
      if (!g_closing) {
        OnTrayMessage(lparam);
      }
      return 0;
    case kAskHiddenByW:
      // Synchronous on purpose: SendMessage hands the answer back to the copy that owns the chord,
      // which is the only one that needs it.
      return g_hiddenByW ? 1 : 0;
    // ... and the same for Ctrl+Alt+A: 1 when this copy still lets itself be hidden, 0 when it is
    // No ocultable and must not count towards the chord's direction.
    case kAskNoHide:
      return g_noHide ? 0 : 1;
    // ... and the same for the listener, which asks every window before Ctrl+Alt+T opens another one:
    // an unused window is the start bar on screen with no address ever opened in it.
    case kAskPristine:
      return (IsWindowVisible(window) && g_showingBar && g_url.empty() && !g_picking) ? 1 : 0;
    case kAskLinkState: {
      // A save is collecting the group: answer with this window's section body, or "0" when it is
      // not linked. WM_COPYDATA carries it, so the pointer never crosses a process boundary.
      std::wstring payload = L"0";
      if (g_linked) {
        TinyState state;
        if (BuildState(&state)) {
          wchar_t stamp[32] = {};
          wsprintfW(stamp, L"%I64u", g_linkStamp);
          payload = std::wstring(L"1\n") + stamp + L"\n" + StateFields(state);
        }
      }
      COPYDATASTRUCT copy = {};
      copy.dwData = kLinkReplyTag;
      copy.cbData = (DWORD)((payload.size() + 1) * sizeof(wchar_t));
      copy.lpData = (void*)payload.c_str();
      SendMessageW((HWND)wparam, WM_COPYDATA, (WPARAM)g_window, (LPARAM)&copy);
      return 0;
    }
    case WM_COPYDATA: {
      const auto* copy = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
      if (copy && copy->dwData == kLinkReplyTag && copy->lpData && copy->cbData >= sizeof(wchar_t)) {
        const wchar_t* text = static_cast<const wchar_t*>(copy->lpData);
        const size_t length = copy->cbData / sizeof(wchar_t);
        const std::wstring payload(text, wcsnlen(text, length));
        if (!payload.empty() && payload[0] == L'1') {
          const size_t first = payload.find(L'\n');
          const size_t second =
              first == std::wstring::npos ? std::wstring::npos : payload.find(L'\n', first + 1);
          if (second != std::wstring::npos) {
            const ULONGLONG stamp = std::wcstoull(payload.substr(first + 1, second - first - 1).c_str(),
                                                  nullptr, 10);
            g_linkReplies.push_back({stamp, payload.substr(second + 1)});
          }
        }
        return TRUE;
      }
      break;
    }
    case WM_SETCURSOR:
      if (g_picking && g_pickCursor) {
        SetCursor(g_pickCursor);
        return TRUE;
      }
      // The first pixel inside the border is a resize handle too, and this is the window that owns
      // it: answering here keeps the cursor stable where the page would otherwise put its own.
      {
        POINT at = {};
        if (GetCursorPos(&at)) {
          const int edges = HaloEdgesAt(at);
          if (edges) {
            SetHaloCursor(edges);
            return TRUE;
          }
        }
      }
      if (LOWORD(lparam) == HTCLIENT && g_pageCursor) {
        // No child window to ask any more: the engine publishes the cursor it wants and this is the
        // only place it can be shown, or links and text fields lose their pointer.
        SetCursor(g_pageCursor);
        return TRUE;
      }
      break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MOUSEWHEEL:
    case WM_MOUSELEAVE: {
      static bool tracking = false;
      if (message == WM_MOUSEMOVE && !tracking) {
        TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, window, 0};
        tracking = TrackMouseEvent(&track);
      } else if (message == WM_MOUSELEAVE) {
        tracking = false;
      }
      if (message == WM_LBUTTONDOWN) {
        // A drag that starts in the page can end anywhere: the engine needs the moves outside the
        // window too, or a text selection stops at the border.
        SetCapture(window);
      } else if (message == WM_LBUTTONUP) {
        ReleaseCapture();
      }
      ForwardMouse(message, wparam, lparam);
      return 0;
    }
    case WM_ACTIVATE:
      // Losing the activation to the bar is the same event seen from this side, and it also
      // counts when the bar was already the foreground one.
      if (LOWORD(wparam) == WA_INACTIVE && g_window && IsWindowVisible(g_window)) {
        KeepOverBar();
        if (g_peek && g_peekWasActive && !g_closing) {
          // The strip and the page dialogs are this window's own surface: a peek that leaves for
          // them has not been dismissed. Let the next window become the foreground first.
          SetTimer(window, kPeekTimer, kPeekGrace, nullptr);
        }
      } else if (LOWORD(wparam) == WA_ACTIVE) {
        if (g_peek) {
          g_peekWasActive = true;
        }
        KillTimer(window, kPeekTimer);
      }
      break;
    case WM_SETFOCUS:
      if (g_controller) {
        g_controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
      }
      return 0;
    // Closing is not a DestroyWindow with the engines still up: Close() pumps the queue and the
    // profile is shared, so the teardown waits for the message loop (see BeginClose).
    case WM_CLOSE:
      BeginClose();
      return 0;
    case WM_DESTROY:
      // A destroy that did not come through BeginClose (Windows ending the session) still has to take
      // the engines down here; the flags and the guards work the same way on this path.
      g_closing = true;
      RevokeDragDrop(window);
      g_dropTarget.Reset();
      DestroyStrip();  // the second engine goes with the window it belongs to
      g_heldTrayIcon = RemoveTrayIcon();
      g_webview.Reset();
      if (g_controller) {
        g_controller->Close();
        g_controller.Reset();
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
      if (g_chordOwner) {
        CloseHandle(g_chordOwner);  // frees the name so another copy can take the chord over
        g_chordOwner = nullptr;
      }
      if (g_pickCursor) {
        DestroyCursor(g_pickCursor);
        g_pickCursor = nullptr;
      }
      PostQuitMessage(0);
      return 0;
  }
  // Anything not handled above, and WM_NCCALCSIZE when wparam is not TRUE, is default work.
  return DefWindowProcW(window, message, wparam, lparam);
}

// -------------------------------------------------------------------------------------------------
// The floating strip: what Ctrl+Alt+S opens over a window that already has a page. It is the start
// panel in a single line, living in a window of its own sitting a few pixels above the one that
// asked for it, so the page underneath keeps its place and its size. It is the second engine of the
// process, hosted with composition and a transparent background: that is what lets the line drop to
// half strength when the pointer is elsewhere, with the desktop showing through it.
// -------------------------------------------------------------------------------------------------
constexpr wchar_t kStripClass[] = L"TinyBrowserStrip";
// The measurements the CSS is built with. They live here, and not only in the template, because the
// host is the one that decides how wide the strip is: the two numbers have to be the same one.
constexpr int kStripButton = 18;
constexpr int kStripGapPx = 2;
constexpr int kStripPadding = 3;
constexpr int kStripBorder = 1;
constexpr int kStripUrl = 94;
// Exactly one button plus the bar's own padding and border: the box-sizing is border-box on both
// sides, so a line two pixels shorter than this clips the buttons.
constexpr int kStripHeight = kStripButton + 2 * kStripPadding + 2 * kStripBorder;
constexpr int kStripGap = 4;   // air between the strip and the window it belongs to
constexpr int kStripSide = 4;  // how much narrower than the window it is, at most, on each side

