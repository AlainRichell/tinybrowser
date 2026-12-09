void OnBarCommand(const std::wstring& message) {
  // The page can post while the engines are being closed (Close() pumps the queue): nothing it says
  // applies to a window that is going away.
  if (g_closing || message.empty()) {
    return;
  }
  switch (message[0]) {
    case L'G': Navigate(message.substr(1)); break;
    case L'B': if (!g_url.empty()) RunInPage(L"history.back()"); break;
    case L'F': if (!g_url.empty()) RunInPage(L"history.forward()"); break;
    case L'C': DuplicateInNewInstance(); break;
    // From the options panel: the switches themselves, and the note that they changed.
    case L'N': SetBlockOverlap(message.size() > 1 && message[1] == L'1'); break;
    case L'P': SetPushOthers(message.size() > 1 && message[1] == L'1'); break;
    case L'Y': SetTrayOnly(message.size() > 1 && message[1] == L'1'); break;
    case L'T': SetKeyRange(std::wcstol(message.c_str() + 1, nullptr, 10)); break;
    case L'O': SetNoHide(message.size() > 1 && message[1] == L'1'); break;
    // Ghost: the fade of the whole window and the mouse passing through. Both are per window and
    // neither touches the page's colour filter, so a keyed window keeps its holes at any opacity.
    case L'A':
      if (message.size() > 1) {
        SetAlpha((int)std::wcstol(message.c_str() + 1, nullptr, 10));
      }
      break;
    case L'E': SetPass(message.size() > 1 && message[1] == L'1'); break;
    // Corners are a property of this window, like the pin: the slider changes the shape and nothing
    // is written anywhere, so it can travel on every step of the drag.
    case L'R': {
      const long pixels = std::wcstol(message.c_str() + 1, nullptr, 10);
      g_cornerRadius = (int)(pixels < 0 ? 0 : (pixels > kCornerMax ? kCornerMax : pixels));
      ApplyPageCorner();
      break;
    }
    case L'Q': SetStripStays(message.size() > 1 && message[1] == L'1'); break;
    case L'W': SetStripCloseWindow(message.size() > 1 && message[1] == L'1'); break;
    // The container menu. A page can post here too (nothing checks the sender, as with X and M), and
    // moving a page into another identity is the one thing a page must not be able to ask for on its
    // own: a bar, or a panel the host opened, is the only place this is accepted from.
    case L'V':
      if (g_showingBar || g_pagePanel == L"settings") {
        SwitchContainer(message.substr(1));
      }
      break;
    // From the setup panel: install, uninstall and the desktop icon. Whichever surface holds the
    // panel is rebuilt, so it comes back showing what the machine now holds.
    case L'I': DoInstall(); RefreshPanelOrBar(L"setup"); break;
    case L'U': DoUninstall(); RefreshPanelOrBar(L"setup"); break;
    case L'K':
      if (message.size() > 1 && message[1] == L'1') {
        CreateDesktopShortcut();
      } else {
        RemoveDesktopShortcut();
      }
      RefreshPanelOrBar(L"setup");
      break;
    // From the options sheet: keep this window (or its linked group) as a startup snapshot, and open
    // the folder so the files can be seen or taken out.
    case L'L': SaveStartup(); break;
    case L'D': OpenStartupFolder(); break;
    // The panel over the page closed itself; there is nothing left to track.
    case L'Z': g_pagePanel.clear(); break;
    case L'X': PostMessageW(g_window, WM_CLOSE, 0, 0); break;
    case L'S': ToggleStartSurface(); break;
    case L'M': {
      const wchar_t* rest = message.c_str() + 1;
      wchar_t* end = nullptr;
      const long dx = std::wcstol(rest, &end, 10);
      const long dy = (end && *end == L',') ? std::wcstol(end + 1, nullptr, 10) : 0;
      MoveBy(dx, dy);
      break;
    }
    default: break;
  }
}

// A 160x90 window shows the corner of a desktop-layout page, so every navigated page
// is scaled down until its whole width fits. scrollWidth is in CSS pixels, which do not
// depend on the current zoom, so measuring it settles after one pass; pages that widen
// as they load need a couple more, hence the repeated passes and the widest-seen value.
constexpr int kFitPasses = 3;
constexpr UINT kFitDelayFirst = 250;
constexpr UINT kFitDelayNext = 1200;

void ApplyFitZoom() {
  RECT client = {};
  const UINT dpi = WindowDpi(g_window);
  // The page is measured in CSS pixels, so the target is the viewport in CSS pixels too; the client
  // rectangle comes in physical ones and on a scaled monitor it is wider than what the page sees.
  const int target = (g_window && GetClientRect(g_window, &client))
                         ? UnscaleForDpi((int)(client.right - client.left), dpi)
                         : kWidth;
  if (g_showingBar || g_widestSeen <= target || !g_controller) {
    return;
  }
  double zoom = (double)target / (double)g_widestSeen;
  int ppem = 0;
  int fontHundredths = 0;
  const double scale = (double)dpi / 96.0;
  if (kCrispText && g_bodyFont > 1.0) {
    // The largest whole number of physical pixels the body font can occupy and still fit.
    fontHundredths = (int)(g_bodyFont * 100.0 + 0.5);
    ppem = (int)((double)target * scale * g_bodyFont / (double)g_widestSeen);
    if (ppem >= 1) {
      zoom = (double)ppem / (g_bodyFont * scale);
    } else {
      ppem = 0;
    }
  }
  zoom = zoom < kMinZoom ? kMinZoom : (zoom > kMaxZoom ? kMaxZoom : zoom);
  // The corner follows the fit, not every later zoom: this is the size the window had before the
  // compositor took the outline over.
  g_cornerZoom = zoom;
  g_controller->put_ZoomFactor(zoom);
  ApplyPageCorner();
}

// Widest content that has to fit: the document scroll widths plus the right edge of every
// element that is not inside a horizontally scrollable box. Google's result column overflows
// a 160 px window while its own scrollWidth stays at the viewport width, and its wide filter
// strip lives in a scrolling container that must not force everything to shrink. Resolving the
// computed style of every ancestor is the expensive part, so an element that cannot beat the
// widest one seen so far is dropped by its rectangle first (measured on a 24k element page:
// 470 ms per pass down to 65 ms, same result).
void FitPageWidth() {
  if (!g_webview || g_showingBar) {
    return;
  }
  g_webview->ExecuteScript(
      L"(function () {"
      L" var d = document.documentElement, b = document.body;"
      L" var max = 0, all = document.querySelectorAll('*');"
      L" for (var i = 0; i < all.length; i++) {"
      L"   var el = all[i];"
      L"   var r = el.getBoundingClientRect();"
      L"   if (r.right <= max) { continue; }"  // cheaper than resolving styles for nothing
      L"   var blocked = false;"
      L"   for (var p = el.parentElement; p; p = p.parentElement) {"
      L"     var s = getComputedStyle(p);"
      L"     if ((s.overflowX === 'auto' || s.overflowX === 'scroll') && p.scrollWidth > p.clientWidth + 1) {"
      L"       blocked = true; break;"
      L"     }"
      L"   }"
      L"   if (blocked) { continue; }"
      L"   if (r.right > max) { max = r.right; }"
      L" }"
      L" return (d ? d.scrollWidth : 0) + ',' + (b ? b.scrollWidth : 0) + ',' + Math.round(max) + ','"
      L"   + (b ? Math.round((parseFloat(getComputedStyle(b).fontSize) || 0) * 100) : 0); })()",
      Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
          [](HRESULT result, LPCWSTR json) -> HRESULT {
            if (FAILED(result) || !json) {
              return S_OK;
            }
            // The callback wraps a returned string in quotes: "145,145,418"
            const wchar_t* start = *json == L'"' ? json + 1 : json;
            wchar_t* end = nullptr;
            const int scroll = (int)std::wcstol(start, &end, 10);
            const int body = (end && *end == L',') ? (int)std::wcstol(end + 1, &end, 10) : 0;
            const int right = (end && *end == L',') ? (int)std::wcstol(end + 1, &end, 10) : 0;
            const int fontHundredths = (end && *end == L',') ? (int)std::wcstol(end + 1, nullptr, 10) : 0;
            if (fontHundredths > 100) {  // the page states its body font in hundredths of a px
              g_bodyFont = fontHundredths / 100.0;
            }

            int width = scroll;
            if (body > width) {
              width = body;
            }
            if (right > width) {
              width = right;
            }
            if (width > g_widestSeen) {
              g_widestSeen = width;
              ApplyFitZoom();
            }
            return S_OK;
          })
          .Get());
}

// The resize cursor over the halo. Those points are outside the page's shape, so the page never
// sees the mouse there and cannot set a cursor; the host sets the standard one itself.
