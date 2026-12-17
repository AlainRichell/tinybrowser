#include "tiny_internal.h"

LRESULT CALLBACK LowLevelMouse(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION && g_window) {
    // A hidden window must not eat anything: its rectangle is still there, so the press and hover
    // logic below would swallow clicks over a piece of desktop nobody can see, and a drag that was
    // in progress when it hid would keep moving it.
    if (!IsWindowVisible(g_window)) {
      g_dragActive = false;
      g_dragMoves = false;
      g_resizeEdge[0] = 0;
      return CallNextHookEx(nullptr, code, wparam, lparam);
    }
    const auto* mouse = reinterpret_cast<const MSLLHOOKSTRUCT*>(lparam);
    const POINT point = mouse->pt;
    // In composition hosting the downloads dialog is a window of this process, so the engine's
    // browser process is not the foreground process and Explorer opens the folder or file behind
    // everything. Hand the foreground right over at the click itself: a single grant made when
    // the dialog opens is revoked by the user's very next input.
    if (wparam == WM_LBUTTONDOWN || wparam == WM_LBUTTONUP) {
      const HWND under = WindowFromPoint(point);
      const HWND root = under ? GetAncestor(under, GA_ROOT) : nullptr;
      wchar_t cls[64] = {};
      DWORD pid = 0;
      if (root && root != g_window && root != g_stripWindow &&
          GetWindowThreadProcessId(root, &pid) && pid == GetCurrentProcessId() &&
          GetClassNameW(root, cls, ARRAYSIZE(cls)) && lstrcmpW(cls, L"Chrome_WidgetWin_0") == 0) {
        AllowSetForegroundWindow(ASFW_ANY);
      }
    }
    if (g_picking) {
      // The window holds the capture, so every click on the desktop arrives here: the press is the
      // colour, the right button (or Escape) gives up, and nothing reaches the app below.
      if (wparam == WM_MOUSEMOVE) {
        // The hook runs on every mouse move of the whole system, so it only keeps the cursor shape.
        // The forty-millisecond timer samples the colour and rebuilds the bulb; a full GDI rebuild
        // here added latency to every window on the desktop.
        SetCursor(g_pickCursor);
        return CallNextHookEx(nullptr, code, wparam, lparam);
      }
      if (wparam == WM_LBUTTONDOWN) {
        g_pickAt = point;
        PostMessageW(g_window, kHotkeyMessage, kCommandPick, 0);
        return 1;
      }
      if (wparam == WM_RBUTTONDOWN) {
        PostMessageW(g_window, kHotkeyMessage, kCommandPickCancel, 0);
        return 1;
      }
    }
    // A ghost that is passing clicks through gets its mouse back with Alt+click: the press belongs
    // to the window the user is pointing at, and it must not reach the app behind either.
    if (g_pass && wparam == WM_LBUTTONDOWN) {
      const bool altDown = GetAsyncKeyState(VK_LMENU) < 0 || GetAsyncKeyState(VK_RMENU) < 0;
      if (altDown && InsideWindow(point) && TopWindowAt(point) == g_window) {
        PostMessageW(g_window, kHotkeyMessage, kHotkeyPass, 0);
        return 1;
      }
    }
    // A mouse with the two extra buttons means back and forward in every browser, so they do here
    // too. The pointer decides which window answers -- the same z-order gate the left press uses,
    // because a covered window must not navigate on a click that lands on what is in front -- and the
    // press is swallowed: a windowed engine receives XBUTTON itself and would step twice.
    if (wparam == WM_XBUTTONDOWN || wparam == WM_XBUTTONUP) {
      const HWND under = WindowFromPoint(point);
      const HWND root = under ? GetAncestor(under, GA_ROOT) : nullptr;
      if (!g_picking && (root == g_window || root == g_stripWindow)) {
        if (wparam == WM_XBUTTONDOWN) {
          const WORD extra = HIWORD(mouse->mouseData);
          if (extra == XBUTTON1) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeyBack, 0);
          } else if (extra == XBUTTON2) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeyForward, 0);
          }
        }
        return 1;
      }
    }
    if (wparam == WM_MOUSEMOVE) {
      if (g_dragActive) {
        if (g_dragMoves) {
          MoveTo(point);
        } else {
          ResizeTo(point);
        }
        // The move is passed on instead of being swallowed: swallowing it stopped the system from
        // moving the cursor at all, so the pointer froze at the press while the window chased
        // coordinates the user could not see. Only the press has to be swallowed (a halo press must
        // not reach the window behind); the moves belong to the system.
        return CallNextHookEx(nullptr, code, wparam, lparam);
      }
      // Hover moves are left alone so the page keeps its hover. The resize cursor only exists on
      // the halo; the host sets it itself. Ownership is checked when the edge changes, not on every
      // move: enumerating the copies per move made the hook slow and the resize unreliable.
      static int lastHoverEdge = 0;
      static bool hoverOwned = false;
      const int hover = HaloEdgesAt(point);
      if (hover != lastHoverEdge) {
        lastHoverEdge = hover;
        hoverOwned = hover != 0 && HaloOwnedHere(point);
      }
      if (hover && hoverOwned) {
        SetHaloCursor(hover);
      }
      return CallNextHookEx(nullptr, code, wparam, lparam);
    }
    if (wparam == WM_LBUTTONDOWN) {
      const bool inside = InsideWindow(point);
      const int halo = HaloEdgesAt(point);
      if (!inside && !halo) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
      }
      // Only a press that really lands on this window is its own. A page press must be over the
      // page; a halo press must own the point under the same z-order rule, because the halo lies
      // outside the rectangle and WindowFromPoint answers with whatever is behind.
      if (inside) {
        const HWND pressed = WindowFromPoint(point);
        if (!pressed || GetAncestor(pressed, GA_ROOT) != g_window) {
          return CallNextHookEx(nullptr, code, wparam, lparam);
        }
      } else if (!HaloOwnedHere(point)) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
      }
      // Ctrl+click is the one gesture the page cannot claim for itself: the engine reports it as a
      // new window, and the host is the one that decides where that window goes. Arm on a press on
      // the page; a halo press is a resize, including the first pixel inside the border.
      if (inside && !halo) {
        const bool ctrlDown =
            GetAsyncKeyState(VK_LCONTROL) < 0 || GetAsyncKeyState(VK_RCONTROL) < 0;
        if (ctrlDown) {
          g_ctrlClickArmed = true;
          // No Shift: the short gesture is the peek; Shift makes the window that stays.
          g_ctrlClickPeek = GetAsyncKeyState(VK_SHIFT) >= 0;
          g_ctrlClickTick = GetTickCount64();
        } else {
          g_ctrlClickArmed = false;
          g_ctrlClickPeek = false;
        }
      } else {
        g_ctrlClickArmed = false;
        g_ctrlClickPeek = false;
      }
      // Alt moves the window from ANYWHERE in it -- that is what the README promises -- so with Alt
      // held the edges are not consulted at all. Treating an Alt press on an edge as a resize made
      // the window obey the wrong gesture and snap back when the size hit its minimum. A press on
      // the outside halo has no page in it, so Alt there is still a resize; the first pixel inside
      // the border moves like the rest of the page.
      // The keyboard is asked live: a key-up can be missed (a hook the system drops, a release that
      // never arrives) and a remembered flag would then stick, turning every press into a move and
      // leaving the window with no way to be resized.
      const bool altDown = GetAsyncKeyState(VK_LMENU) < 0 || GetAsyncKeyState(VK_RMENU) < 0;
      const bool moves = altDown && inside;
      if (!halo && !moves) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
      }
      // A gesture that really starts reads the neighbours once; a plain page click does not.
      if (g_blockOverlap) {
        SnapshotNeighbours();
      }
      g_lastMove = point;
      g_dragActive = true;
      g_dragMoves = moves;
      EdgeChars(moves ? 0 : halo);
      // The press is swallowed, so Windows does not activate the window: ask for the foreground from
      // the message loop, or the next per-window chord lands on the copy that kept the focus.
      if (GetForegroundWindow() != g_window) {
        PostMessageW(g_window, kHotkeyMessage, kCommandFocus, 0);
      }
      return 1;  // the page or the window behind never sees this press
    }
    if (wparam == WM_LBUTTONUP && g_dragActive) {
      g_dragActive = false;
      g_dragMoves = false;
      g_resizeEdge[0] = 0;
      UpdateHaloOverlay();  // the gesture is over: the band comes back for the final rectangle
      return 1;
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}

// The bar reports its drag as deltas from the page, so it lands here instead of in the hook.
void MoveBy(long dx, long dy) {
  if ((dx == 0 && dy == 0) || !g_window) {
    return;
  }
  RECT from = {};
  if (!GetWindowRect(g_window, &from)) {
    return;
  }
  int left = from.left + (int)dx;
  int top = from.top + (int)dy;
  int right = left + (from.right - from.left);
  int bottom = top + (from.bottom - from.top);
  ClampToDesktop(&left, &top, &right, &bottom);
  const RECT to = {left, top, right, bottom};
  const RECT target = StepMove(from, to);
  SetWindowPos(g_window, nullptr, target.left, target.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// A panel that lives over the page is rebuilt in place; the one that lives in the bar comes back with
// the bar.
void RefreshPanelOrBar(const wchar_t* which) {
  if (!g_pagePanel.empty()) {
    const std::wstring open = g_pagePanel;
    g_pagePanel.clear();  // so the call below does not read it as a second press
    ShowPagePanel(open.c_str());
    return;
  }
  if (lstrcmpiW(which, L"setup") == 0) {
    g_setupPanel = true;
  } else if (lstrcmpiW(which, L"settings") == 0) {
    g_settingsPanel = true;
  } else {
    g_commandsPanel = true;
  }
  ShowBar();
}

// WebView2's downloads dialog in composition hosting is a Chrome_WidgetWin_0 owned by this window.
// The engine's hidden controller windows are not visible and the strip and the halo are other
// classes, so that class, the owner and the bubble's width are enough to tell it apart.
static HWND g_dialogHost = nullptr;       // host being watched
static HWND g_dialogHiding = nullptr;     // host whose HIDE event below is ours
static HWND g_dialogShowing = nullptr;    // host whose SHOW event below is ours
static HWND g_dialogFixedHost = nullptr;  // host already re-shown at this displaced rect
static RECT g_dialogFixedRect = {};

static bool IsDialogHost(HWND window) {
  if (!window || !g_window || window == g_window) {
    return false;
  }
  wchar_t name[64] = {};
  if (!GetClassNameW(window, name, ARRAYSIZE(name)) || lstrcmpW(name, L"Chrome_WidgetWin_0") != 0) {
    return false;
  }
  if (GetWindow(window, GW_OWNER) != g_window) {
    return false;
  }
  RECT rect = {};
  if (!GetWindowRect(window, &rect)) {
    return false;
  }
  const UINT dpi = WindowDpi(window);
  const int width = (int)(rect.right - rect.left);
  const int expected = ScaleForDpi(388, dpi);
  const int slack = ScaleForDpi(8, dpi);
  return width >= expected - slack && width <= expected + slack &&
         rect.bottom - rect.top >= ScaleForDpi(120, dpi);
}

// The bubble renders clean at its top anchor and when it only moves sideways. Any vertical
// displacement -- WebView2 pulling it up at the bottom edge of the monitor, or a bottom corner
// alignment -- leaves its margins opaque black until the host window is shown again. So every time
// it appears or moves vertically off the anchor, the host is hidden and shown back to back in the
// same event: both calls run before the next frame, the menu is already in place, and no black
// state is ever composited.
static bool AtDialogAnchor(HWND window, const RECT& rect) {
  RECT owner = {};
  if (!GetWindowRect(g_window, &owner)) {
    return true;
  }
  const UINT dpi = WindowDpi(window);
  const int anchorTop = owner.top - ScaleForDpi(4, dpi);
  const int slack = ScaleForDpi(6, dpi);
  return rect.top >= anchorTop - slack && rect.top <= anchorTop + slack;
}

void CALLBACK OnOwnWindowEvent(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child,
                               DWORD, DWORD) {
  if (g_closing || !g_window || !window || object != OBJID_WINDOW || child != CHILDID_SELF) {
    return;
  }
  if (event == EVENT_OBJECT_HIDE) {
    if (window == g_dialogHiding) {
      g_dialogHiding = nullptr;  // the hide we asked for
    } else if (window == g_dialogHost) {
      g_dialogHost = nullptr;
      if (g_dialogFixedHost == window) {
        g_dialogFixedHost = nullptr;
      }
    }
    return;
  }
  if (event == EVENT_OBJECT_DESTROY) {
    if (g_dialogHiding == window) g_dialogHiding = nullptr;
    if (g_dialogShowing == window) g_dialogShowing = nullptr;
    if (g_dialogHost == window) g_dialogHost = nullptr;
    if (g_dialogFixedHost == window) g_dialogFixedHost = nullptr;
    return;
  }
  if (event != EVENT_OBJECT_SHOW && event != EVENT_OBJECT_LOCATIONCHANGE) {
    return;
  }
  if (event == EVENT_OBJECT_SHOW) {
    if (window == g_dialogShowing) {
      g_dialogShowing = nullptr;  // the show we asked for
      return;
    }
    if (!IsDialogHost(window) || !IsWindowVisible(window)) {
      return;
    }
    g_dialogHost = window;
  } else if (window != g_dialogHost) {
    if (!IsDialogHost(window) || !IsWindowVisible(window)) {
      return;
    }
    g_dialogHost = window;
  }
  RECT rect = {};
  if (!GetWindowRect(window, &rect)) {
    return;
  }
  const bool anchored = AtDialogAnchor(window, rect);
  if (anchored && window != g_dialogFixedHost) {
    return;  // an anchored bubble that never moved comes out clean
  }
  if (window == g_dialogFixedHost && SameRect(rect, g_dialogFixedRect)) {
    return;  // already re-shown at this exact spot
  }
  g_dialogFixedHost = anchored ? nullptr : window;
  g_dialogFixedRect = anchored ? RECT{} : rect;
  g_dialogHiding = window;
  ShowWindow(window, SW_HIDE);
  g_dialogShowing = window;
  ShowWindow(window, SW_SHOWNA);
}
