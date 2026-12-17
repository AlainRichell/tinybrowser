#include "tiny_internal.h"

HCURSOR CreatePickCursor(COLORREF preview, bool hasPreview) {
  const int size = 32;  // Graphen cursors are a strict 32x32 grid; the pixels are not upscaled.

  // '.' clear, '#' black, 'W' white, 'L' live liquid. This is the sprite: editing a pixel is editing
  // one character. The distance-field rasterizer and its override table that used to generate it
  // are gone.
  static constexpr char kDropper[32][33] = {
      "................................",
      "................................",
      "................................",
      "................................",
      "................................",
      "................................",
      "................................",
      "................................",
      "...................WWWWWW.......",
      "..................WW####WW......",
      ".................WW######W......",
      "................WW#######W......",
      "...............WW########W......",
      "............WWWW#########W......",
      "............W#WW########WW......",
      "............WW#WW######WW.......",
      "............WWW#WW####WW........",
      "............WWWW#WW##WW.........",
      "...........WW#WWW#WWWW..........",
      "..........WW#WWWWW#WW...........",
      ".........WW#WWW#WWW#W...........",
      "........WW#LWW#WWWWWW...........",
      ".......WW#LLL#WW................",
      "......WW#LLL#WW.................",
      ".....WW#LLL#WW..................",
      ".....W#LLL#WW...................",
      "....WW#LL#WW....................",
      "...WW#L##WW.....................",
      "...W#.#WWW......................",
      "...WW#WW........................",
      "....WWW.........................",
      "................................",
  };

  struct Scratch {
    HBITMAP colour = nullptr;
    HBITMAP mask = nullptr;
    void* pixels = nullptr;
    DWORD base[32 * 32] = {};
    int liquidAt[32 * 32] = {};
    int liquidCount = 0;
    bool ready = false;
  };
  static Scratch scratch;

  if (!scratch.ready) {
    BITMAPV5HEADER header = {};
    header.bV5Size = sizeof(header);
    header.bV5Width = size;
    header.bV5Height = -size;
    header.bV5Planes = 1;
    header.bV5BitCount = 32;
    header.bV5Compression = BI_BITFIELDS;
    header.bV5RedMask = 0x00FF0000;
    header.bV5GreenMask = 0x0000FF00;
    header.bV5BlueMask = 0x000000FF;
    header.bV5AlphaMask = 0xFF000000;
    HDC screen = GetDC(nullptr);
    scratch.colour = CreateDIBSection(screen, (BITMAPINFO*)&header, DIB_RGB_COLORS,
                                      &scratch.pixels, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!scratch.colour || !scratch.pixels) {
      if (scratch.colour) {
        DeleteObject(scratch.colour);
      }
      scratch.colour = nullptr;
      scratch.pixels = nullptr;
      return nullptr;
    }
    scratch.mask = CreateBitmap(size, size, 1, 1, nullptr);  // all zero: use the colour bitmap
    if (!scratch.mask) {
      DeleteObject(scratch.colour);
      scratch.colour = nullptr;
      scratch.pixels = nullptr;
      return nullptr;
    }

    const DWORD white = 0xFFFFFFFF;
    const DWORD black = 0xFF000000;
    for (int y = 0; y < size; ++y) {
      for (int x = 0; x < size; ++x) {
        const int i = y * size + x;
        const char c = kDropper[y][x];
        if (c == '#') {
          scratch.base[i] = black;
        } else if (c == 'W') {
          scratch.base[i] = white;
        } else if (c == 'L') {
          scratch.base[i] = 0;
          scratch.liquidAt[scratch.liquidCount++] = i;
        }
      }
    }
    scratch.base[28 * size + 5] = 0;
    scratch.ready = true;
  }

  // An empty dropper holds amber; once the pointer moves it is the colour under the point.
  const DWORD liquid =
      hasPreview ? (0xFF000000 | ((DWORD)GetRValue(preview) << 16) |
                    ((DWORD)GetGValue(preview) << 8) | (DWORD)GetBValue(preview))
                 : 0xFFCA9444;

  DWORD* buffer = (DWORD*)scratch.pixels;
  CopyMemory(buffer, scratch.base, sizeof(scratch.base));
  for (int i = 0; i < scratch.liquidCount; ++i) {
    buffer[scratch.liquidAt[i]] = liquid;
  }
  const int hotX = 5;
  const int hotY = 28;
  buffer[hotY * size + hotX] = 0;  // the pixel under the pointer stays clear

  ICONINFO info = {};
  info.fIcon = FALSE;
  info.xHotspot = hotX;
  info.yHotspot = hotY;
  info.hbmMask = scratch.mask;
  info.hbmColor = scratch.colour;
  // CreateIconIndirect copies both bitmaps, so the scratch stays reusable for the next colour.
  return (HCURSOR)CreateIconIndirect(&info);
}

// The pixel under the tip, read from the desktop itself so it works over any window, not only ours.
// The screen DC is opened once: GetPixel is the cost, and the picker asks for a colour forty times
// a second while it is armed.
COLORREF ScreenPixel(POINT point) {
  static HDC screen = GetDC(nullptr);
  if (!screen) {
    return CLR_INVALID;
  }
  return GetPixel(screen, point.x, point.y);
}

// The pipette carries the colour it points at in its bulb, rebuilt only when that colour changes.
// The last sixteen exact colours are kept as cursors: moving over flat UI or text comes back to the
// same colour constantly, and a hit is a lookup instead of a GDI create. Consecutive repeats are
// caught earlier by g_pickPreview; this covers the non-consecutive ones.
void RefreshPickPreview(POINT point) {
  const COLORREF colour = ScreenPixel(point);
  if (colour == CLR_INVALID || colour == g_pickPreview) {
    return;
  }

  struct PickCacheEntry {
    COLORREF colour;
    HCURSOR cursor;
  };
  static PickCacheEntry cache[16] = {};
  static int cached = 0;
  static int oldest = 0;
  for (int i = 0; i < cached; ++i) {
    if (cache[i].colour == colour) {
      g_pickCursor = cache[i].cursor;
      g_pickPreview = colour;
      SetCursor(cache[i].cursor);
      return;
    }
  }

  HCURSOR next = CreatePickCursor(colour, true);
  if (!next) {
    return;
  }
  g_pickPreview = colour;
  if (cached < (int)ARRAYSIZE(cache)) {
    cache[cached].colour = colour;
    cache[cached].cursor = next;
    ++cached;
  } else {
    if (cache[oldest].cursor && cache[oldest].cursor != g_pickCursor) {
      DestroyCursor(cache[oldest].cursor);
    }
    cache[oldest].colour = colour;
    cache[oldest].cursor = next;
    oldest = (oldest + 1) % (int)ARRAYSIZE(cache);
  }
  g_pickCursor = next;
  SetCursor(next);
}

// The engine's own background: opaque normally, transparent while a colour is keyed, because that
// is what the composition shows through the page's uncovered pixels.
void SetEngineBackground(bool transparent) {
  if (!g_controller) {
    return;
  }
  ICoreWebView2Controller2* controller2 = nullptr;
  if (SUCCEEDED(g_controller->QueryInterface(__uuidof(ICoreWebView2Controller2),
                                             reinterpret_cast<void**>(&controller2))) &&
      controller2) {
    // Alpha 0 is what the composition shows the desktop through; in windowed hosting it was ignored.
    const COREWEBVIEW2_COLOR background =
        transparent ? COREWEBVIEW2_COLOR{0, 0, 0, 0} : COREWEBVIEW2_COLOR{255, 15, 20, 27};
    controller2->put_DefaultBackgroundColor(background);
    controller2->Release();
  }
}

// A picked colour stops painting, and so does the page's own base: with composition hosting those
// pixels come out with alpha 0 and the desktop is what shows there. The key is one SVG filter with a
// mask per picked colour, multiplied together -- a pixel disappears when it matches ANY of them,
// which is exactly what multiplying gives (a 0 anywhere makes the whole product 0). Flat backgrounds
// are exact; a photo or a canvas of that colour is not reachable from CSS and stays as it is.
std::wstring BuildColourKeyScript() {
  std::wstring svg =
      L"<svg xmlns='http://www.w3.org/2000/svg'><filter id='k' color-interpolation-filters='sRGB'>";
  // The margin, in levels per channel, becomes the threshold of every mask: a pixel whose distance
  // to the picked colour adds up to less than this disappears along with it.
  const double threshold = g_keyRange * 3.0 / 255.0;
  // feFuncA is alpha = slope*alpha + intercept, so the threshold has to come back multiplied by the
  // slope: alpha reaches 0 exactly at the picked margin and is 1 a few levels past it.
  const double cutoff = -25.0 * threshold;
  wchar_t part[1024] = {};
  for (size_t i = 0; i < g_keyColours.size(); ++i) {
    const unsigned index = (unsigned)i;
    const double r = GetRValue(g_keyColours[i]) / 255.0;
    const double g = GetGValue(g_keyColours[i]) / 255.0;
    const double b = GetBValue(g_keyColours[i]) / 255.0;
    // Absolute difference per channel: one transfer keeps the positive side of source minus colour,
    // the other the positive side of colour minus source, and the screen blend adds the halves.
    // It reads no pixels, so it reaches animated GIFs, videos, canvas and images from another origin.
    StringCchPrintfW(part, ARRAYSIZE(part),
                     L"<feComponentTransfer in='SourceGraphic' result='hi%u'>"
                     L"<feFuncR type='linear' slope='1' intercept='%.6f'/>"
                     L"<feFuncG type='linear' slope='1' intercept='%.6f'/>"
                     L"<feFuncB type='linear' slope='1' intercept='%.6f'/>"
                     L"</feComponentTransfer>",
                     index, -r, -g, -b);
    svg += part;
    StringCchPrintfW(part, ARRAYSIZE(part),
                     L"<feComponentTransfer in='SourceGraphic' result='lo%u'>"
                     L"<feFuncR type='linear' slope='-1' intercept='%.6f'/>"
                     L"<feFuncG type='linear' slope='-1' intercept='%.6f'/>"
                     L"<feFuncB type='linear' slope='-1' intercept='%.6f'/>"
                     L"</feComponentTransfer>",
                     index, r, g, b);
    svg += part;
    StringCchPrintfW(part, ARRAYSIZE(part),
                     L"<feBlend in='hi%u' in2='lo%u' mode='screen' result='diff%u'/>", index, index,
                     index);
    svg += part;
    // The three channels added into the alpha of one value: the distance of that pixel to this
    // colour, on its own, before the threshold.
    StringCchPrintfW(part, ARRAYSIZE(part),
                     L"<feColorMatrix in='diff%u' type='matrix' "
                     L"values='1 0 0 0 0  0 1 0 0 0  0 0 1 0 0  1 1 1 0 0' result='sum%u'/>",
                     index, index);
    svg += part;
    StringCchPrintfW(part, ARRAYSIZE(part),
                     L"<feComponentTransfer in='sum%u' result='mask%u'>"
                     L"<feFuncA type='linear' slope='25' intercept='%.6f'/></feComponentTransfer>",
                     index, index, cutoff);
    svg += part;
  }
  // One mask per colour, chained through feComposite's product term: alpha comes out as the product
  // of the two masks and its colour does not matter, because the last step takes the page's own
  // colours and only this alpha.
  std::wstring mask = L"mask0";
  for (size_t i = 1; i < g_keyColours.size(); ++i) {
    wchar_t next[16] = {};
    StringCchPrintfW(next, ARRAYSIZE(next), L"acc%u", (unsigned)i);
    StringCchPrintfW(part, ARRAYSIZE(part),
                     L"<feComposite in='%s' in2='mask%u' operator='arithmetic' "
                     L"k1='1' k2='0' k3='0' k4='0' result='%s'/>",
                     mask.c_str(), (unsigned)i, next);
    svg += part;
    mask = next;
  }
  StringCchPrintfW(part, ARRAYSIZE(part),
                   L"<feComposite in='SourceGraphic' in2='%s' operator='in'/></filter></svg>",
                   mask.c_str());
  svg += part;

  // The filter travels inside a data URL: a filter living in a page element is not resolved when
  // this script is injected from the host, and the page then renders as if it had no filter at all.
  // The SVG goes in as a double quoted JS string, so nothing in it may use double quotes.
  std::wstring script =
      L"(function(){"
      L"if(window.__tinyKeyRestore){window.__tinyKeyRestore();}"
      L"var svg=\"";
  script += svg;
  script +=
      L"\";"
      L"var keyUrl='url(\"data:image/svg+xml;charset=utf-8,'+encodeURIComponent(svg)+'#k\")';"
      // On the root, so the hole goes all the way down: every pixel of those colours anywhere in the
      // page disappears, whatever element it belonged to, and the page's own base goes too, so what
      // shows through is the desktop and not the backdrop of whatever sat behind the picture.
      // On the body, not on <html>: filtering the root brings the viewport's scrollbars back, because
      // they are painted outside the filtered subtree.
      L"var rootEl=document.body;"
      L"var previousFilter=rootEl?rootEl.style.filter:'';"
      L"if(rootEl){rootEl.style.setProperty('filter',keyUrl,'important');}"
      L"var style=document.createElement('style');style.id='__tiny_key_style';"
      // The corner backdrop would re-add the page background under the image's antialiased edge,
      // and the key filter leaves those mixed pixels as a dark rim; keep it transparent like html/body.
      L"style.textContent='html,body,#tiny-corner-backdrop{background-color:transparent !important;"
      L"background-image:none !important;scrollbar-width:none !important}"
      L"::-webkit-scrollbar{display:none !important;width:0 !important;height:0 !important}';"
      L"document.documentElement.appendChild(style);"
      L"window.__tinyKeyRestore=function(){style.remove();"
      L"if(rootEl){rootEl.style.filter=previousFilter;}"
      L"window.__tinyKeyRestore=null;};"
      L"})()";
  return script;
}

void RunColourKey() {
  if (!g_webview || g_keyColours.empty()) {
    return;
  }
  const std::wstring script = BuildColourKeyScript();
  g_webview->ExecuteScript(script.c_str(), nullptr);
}

void ClearColourKey();

// Keying a colour only hides it in the page: the window is already composition-hosted, so there is
// no hosting to switch and the page is not reloaded.
void ClearColourKey() {
  g_keyColours.clear();
  if (g_webview) {
    g_webview->ExecuteScript(
        L"if (window.__tinyKeyRestore) { window.__tinyKeyRestore(); }", nullptr);
  }
}

// A second pickup adds to the key instead of replacing it, and picking a colour that is already
// keyed takes it out: that is the only way to drop one without clearing the others.
void ApplyColourKey(COLORREF colour) {
  const auto known = std::find(g_keyColours.begin(), g_keyColours.end(), colour);
  if (known != g_keyColours.end()) {
    g_keyColours.erase(known);
  } else if (g_keyColours.size() < kKeyColourMax) {
    g_keyColours.push_back(colour);
  }
  if (g_keyColours.empty()) {
    ClearColourKey();
    return;
  }
  RunColourKey();
}

void StopPicking() {
  if (!g_picking) {
    return;
  }
  g_picking = false;
  KillTimer(g_window, kPickTimer);
  ReleaseCapture();
  SetCursor(LoadCursorW(nullptr, IDC_ARROW));
  ApplyWindowAlpha(g_alpha);
}

// Ctrl+Alt+C: armed -> stop picking, keying -> clear every colour, otherwise arm the eyedropper.
void TogglePicking() {
  if (!g_window) {
    return;
  }
  if (g_picking) {
    StopPicking();
    return;
  }
  if (!g_keyColours.empty()) {
    ClearColourKey();
    return;
  }
  g_picking = true;
  ApplyWindowAlpha(100);  // the colour under the tip has to be the page's, not the desktop mixed in
  POINT tip = {};
  GetCursorPos(&tip);
  g_pickPreview = CLR_INVALID;
  RefreshPickPreview(tip);
  if (!g_pickCursor) {
    g_pickCursor = CreatePickCursor(0, false);
  }
  SetCapture(g_window);
  SetCursor(g_pickCursor);
  // The bulb follows the pointer on a timer: the low-level hook only sees real device moves, and a
  // cursor moved by something else would leave the preview showing an old colour.
  SetTimer(g_window, kPickTimer, 40, nullptr);
}
void LoadSettings();            // defined with the other instance-wide helpers below
void ApplyTrayMode();           // the icon follows this copy and the app-wide switch
void UpdateTrayTip();
void ToggleOneInstance();       // Ctrl+Alt+W, below the all-or-nothing chord

// Ctrl+Alt+A and the notification icon are the two ways in and out of hiding: a hidden window
// leaves the taskbar and the z-order, so nothing else on screen could bring it back.
