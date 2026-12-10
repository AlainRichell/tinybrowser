#include "tiny_internal.h"

void SetHaloCursor(int edges) {
  if (!edges) {
    return;
  }
  static const HCURSOR vertical = LoadCursor(nullptr, IDC_SIZENS);
  static const HCURSOR horizontal = LoadCursor(nullptr, IDC_SIZEWE);
  static const HCURSOR downRight = LoadCursor(nullptr, IDC_SIZENWSE);
  static const HCURSOR downLeft = LoadCursor(nullptr, IDC_SIZENESW);
  const bool northSouth = (edges & 1) || (edges & 2);
  const bool eastWest = (edges & 4) || (edges & 8);
  HCURSOR cursor = nullptr;
  if (northSouth && eastWest) {
    const bool mainDiagonal = ((edges & 1) && (edges & 4)) || ((edges & 2) && (edges & 8));
    cursor = mainDiagonal ? downRight : downLeft;
  } else if (northSouth) {
    cursor = vertical;
  } else if (eastWest) {
    cursor = horizontal;
  }
  if (cursor) {
    SetCursor(cursor);
  }
}

constexpr wchar_t kHaloClass[] = L"TinyBrowserHalo";

// The region the halo already carries. Show/hide and move do not change the shape, and rebuilding
// the 196-point polygon plus SetWindowRgn on every toggle is what made the chord crawl.
struct HaloShape {
  int width = 0;
  int height = 0;
  int radius = 0;
  int halo = 0;
  UINT dpi = 0;
  bool valid = false;
};
struct HaloShape g_haloShape;

// Last frame the overlay was actually moved and shaped for: window rect, pin, z-order neighbour
// and corner size. The overlay is refreshed on every window position event, and most of those
// (ApplyPageCorner, ShowBar, the topmost timer) leave all of it unchanged.
static bool g_haloFrameValid = false;
static bool g_haloFramePinned = false;
static HWND g_haloFrameAbove = nullptr;
static int g_haloFrameWidth = 0;
static int g_haloFrameHeight = 0;
static int g_haloFrameRadius = 0;
static int g_haloFrameHalo = 0;

// The visible shape as a polygon, in the coordinates of the window that asks for it. The compositor
// clips the engine's visual to the same superellipse, so the overlay's inner edge and the visible
// edge are the same curve.
std::vector<POINT> VisibleShapePoints(int left, int top, int width, int height, int radius) {
  std::vector<POINT> points;
  if (width <= 0 || height <= 0) {
    return points;
  }
  const int most = (width < height ? width : height) / 2;
  if (radius > most) {
    radius = most;
  }
  if (radius <= 0) {
    points.push_back({left, top});
    points.push_back({left + width, top});
    points.push_back({left + width, top + height});
    points.push_back({left, top + height});
    return points;
  }
  constexpr int steps = 48;
  points.reserve(4 * (steps + 1));
  auto arc = [&](double centreX, double centreY, double from, double to) {
    for (int i = 0; i <= steps; ++i) {
      const double angle = from + (to - from) * i / steps;
      double ux = 0.0;
      double uy = 0.0;
      SuperellipseUnit(angle, &ux, &uy);
      points.push_back({static_cast<LONG>(std::lround(centreX + radius * ux)),
                        static_cast<LONG>(std::lround(centreY + radius * uy))});
    }
  };
  constexpr double pi = 3.14159265358979323846;
  arc(left + radius, top + radius, pi, 1.5 * pi);                    // top-left: left -> top
  arc(left + width - radius, top + radius, 1.5 * pi, 2.0 * pi);      // top-right: top -> right
  arc(left + width - radius, top + height - radius, 0.0, 0.5 * pi);  // bottom-right: right -> bottom
  arc(left + radius, top + height - radius, 0.5 * pi, pi);           // bottom-left: bottom -> left
  return points;
}

// A convex polygon moved outward by offset, one vertex at a time along the bisector of its two
// edge normals. The dense corner samples make the difference from the true offset sub-pixel.
std::vector<POINT> OffsetShape(const std::vector<POINT>& points, int offset) {
  std::vector<POINT> result;
  const int count = static_cast<int>(points.size());
  if (count < 3) {
    return result;
  }
  result.reserve(count);
  for (int i = 0; i < count; ++i) {
    const POINT& previous = points[(i + count - 1) % count];
    const POINT& current = points[i];
    const POINT& next = points[(i + 1) % count];
    const double dx1 = current.x - previous.x;
    const double dy1 = current.y - previous.y;
    const double dx2 = next.x - current.x;
    const double dy2 = next.y - current.y;
    const double len1 = std::sqrt(dx1 * dx1 + dy1 * dy1);
    const double len2 = std::sqrt(dx2 * dx2 + dy2 * dy2);
    double nx = 0.0;
    double ny = 0.0;
    if (len1 > 1e-9) {
      nx += dy1 / len1;   // outward normal of a clockwise polygon
      ny += -dx1 / len1;
    }
    if (len2 > 1e-9) {
      nx += dy2 / len2;
      ny += -dx2 / len2;
    }
    const double len = std::sqrt(nx * nx + ny * ny);
    if (len < 1e-9) {
      result.push_back(current);
      continue;
    }
    result.push_back({current.x + static_cast<LONG>(std::lround(offset * nx / len)),
                      current.y + static_cast<LONG>(std::lround(offset * ny / len))});
  }
  return result;
}

// The outside band's own window. The resize area is outside this window's rectangle, so the
// desktop (or whatever is behind) is the window under the pointer there and answers WM_SETCURSOR
// with its own arrow. This surface, owned by the window and clipped to the band with a window
// region, is the window under the pointer instead: it answers with the resize cursor and the
// desktop never gets a say. It is layered at alpha 1/255 so it is invisible but still hit-tested
// (alpha 0 would be click-through), and WS_EX_NOACTIVATE keeps a click on it from stealing focus.
LRESULT CALLBACK HaloProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_NCHITTEST:
      // The window region is exactly the halo; every point that reaches the window is a resize
      // point. Returning HTTRANSPARENT here would have to cross processes for the desktop and is
      // not guaranteed to, so the region carries the shape instead.
      return HTCLIENT;
    case WM_SETCURSOR: {
      if (g_picking) {
        if (g_pickCursor) {
          SetCursor(g_pickCursor);
        }
        return TRUE;
      }
      POINT at = {};
      if (GetCursorPos(&at)) {
        const int edges = HaloEdgesAt(at);
        if (edges) {
          SetHaloCursor(edges);
          return TRUE;
        }
      }
      break;
    }
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT paint = {};
      BeginPaint(window, &paint);
      EndPaint(window, &paint);
      return 0;
    }
    case WM_NCDESTROY:
      if (g_haloWindow == window) {
        g_haloWindow = nullptr;
      }
      break;
    default:
      break;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

void UpdateHaloOverlay() {
  if (!g_window) {
    if (g_haloWindow) {
      ShowWindow(g_haloWindow, SW_HIDE);
    }
    return;
  }
  const bool visible =
      IsWindowVisible(g_window) && !IsIconic(g_window) && !g_closing && !g_pass;
  if (!visible) {
    g_haloFrameValid = false;
    if (g_haloWindow) {
      ShowWindow(g_haloWindow, SW_HIDE);
    }
    return;
  }
  if (g_dragActive) {
    // The band is invisible (alpha 1) and the press already owns the cursor: while the window is
    // dragged or resized it is parked instead of being moved and reshaped on every step.
    g_haloFrameValid = false;
    if (g_haloWindow && IsWindowVisible(g_haloWindow)) {
      ShowWindow(g_haloWindow, SW_HIDE);
    }
    return;
  }
  if (!g_haloWindow) {
    WNDCLASSEXW windowClass = {};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = HaloProc;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.hCursor = nullptr;  // the band's cursor is set by HaloProc, never a class arrow
    windowClass.hbrBackground = nullptr;
    windowClass.lpszClassName = kHaloClass;
    RegisterClassExW(&windowClass);
    g_haloWindow = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED, kHaloClass,
                                   L"", WS_POPUP, 0, 0, 10, 10, g_window, nullptr,
                                   GetModuleHandleW(nullptr), nullptr);
    if (!g_haloWindow) {
      return;
    }
    SetLayeredWindowAttributes(g_haloWindow, 0, 1, LWA_ALPHA);
  }
  RECT rect = {};
  if (!GetWindowRect(g_window, &rect)) {
    return;
  }
  const int halo = ScaleForDpi(kHalo, WindowDpi(g_window));
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  const int outerWidth = width + 2 * halo;
  const int outerHeight = height + 2 * halo;
  const int radius = VisibleCornerRadiusPx();
  const UINT dpi = WindowDpi(g_window);
  // The band sits directly above its window and below whatever covers the window: inserting it at
  // the top of the band would leave it floating over every app while the window itself is behind
  // one. Its topmost state follows the window's pin, so the band never outranks a window that
  // outranks its owner.
  HWND above = GetWindow(g_window, GW_HWNDPREV);
  if (above == g_haloWindow) {
    above = GetWindow(g_haloWindow, GW_HWNDPREV);
  }
  if (g_haloFrameValid && g_haloFramePinned == g_pinned && g_haloFrameAbove == above &&
      g_haloFrameWidth == width && g_haloFrameHeight == height && g_haloFrameRadius == radius &&
      g_haloFrameHalo == halo && g_haloWindow && IsWindowVisible(g_haloWindow)) {
    return;
  }
  HWND insertAfter = HWND_TOP;
  if (g_pinned) {
    SetWindowPos(g_haloWindow, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    insertAfter = above ? above : HWND_TOPMOST;
  } else {
    SetWindowPos(g_haloWindow, HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (above && (GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) {
      insertAfter = above;
    }
  }
  SetWindowPos(g_haloWindow, insertAfter, rect.left - halo, rect.top - halo, outerWidth,
               outerHeight, SWP_NOACTIVATE);
  const bool sameShape = g_haloShape.valid && g_haloShape.width == width &&
                         g_haloShape.height == height && g_haloShape.radius == radius &&
                         g_haloShape.halo == halo && g_haloShape.dpi == dpi;
  if (!sameShape) {
    HRGN outer = nullptr;
    HRGN inner = nullptr;
    bool shaped = false;
    const std::vector<POINT> innerPoints = VisibleShapePoints(halo, halo, width, height, radius);
    if (innerPoints.size() >= 3) {
      const std::vector<POINT> outerPoints = OffsetShape(innerPoints, halo);
      if (outerPoints.size() >= 3) {
        inner = CreatePolygonRgn(innerPoints.data(), static_cast<int>(innerPoints.size()), WINDING);
        outer = CreatePolygonRgn(outerPoints.data(), static_cast<int>(outerPoints.size()), WINDING);
        if (outer && inner && CombineRgn(outer, outer, inner, RGN_DIFF) != ERROR) {
          shaped = SetWindowRgn(g_haloWindow, outer, TRUE) != 0;
          if (shaped) {
            outer = nullptr;  // the system owns it once SetWindowRgn succeeds
          }
        }
      }
    }
    if (outer) {
      DeleteObject(outer);
    }
    if (inner) {
      DeleteObject(inner);
    }
    if (!shaped) {
      // Without the ring the window would cover the page and eat its clicks: better no band at all.
      g_haloShape.valid = false;
      g_haloFrameValid = false;
      ShowWindow(g_haloWindow, SW_HIDE);
      return;
    }
    g_haloShape = HaloShape{width, height, radius, halo, dpi, true};
  }
  if (!IsWindowVisible(g_haloWindow)) {
    ShowWindow(g_haloWindow, SW_SHOWNOACTIVATE);
  }
  g_haloFrameValid = true;
  g_haloFramePinned = g_pinned;
  g_haloFrameAbove = above;
  g_haloFrameWidth = width;
  g_haloFrameHeight = height;
  g_haloFrameRadius = radius;
  g_haloFrameHalo = halo;
}


void ResetFit() {
  g_widestSeen = 0;
  g_bodyFont = 0.0;
}

void StartFit() {
  // The bar is laid out for the raw window: fitting it would scale its own controls along with
  // the name of the field, which is not what a browser chrome should do when it grows.
  if (g_showingBar) {
    return;
  }
  if (g_stateZoom > 0) {
    // Restored from a .to: the zoom in the file is the whole point, so the page is not measured.
    // It holds while the window is resized too, and the fit takes over again the next time an
    // address is opened. The corner keeps its configured rounding.
    if (g_controller) {
      // Only the factor: the resize refreshed the clip and the band, and the corner is the
      // configured radius, not something the zoom moves.
      ApplyZoomFactor(g_stateZoom / 1000.0);
    }
    return;
  }
  // The page's ResizeObserver posts its content width as soon as it lays out, and the fit was
  // already applied from that message; here it is re-applied only to pick up a new client width
  // (a resize settle). The scan is the fallback for a document that never reported.
  if (g_widestSeen > 0) {
    ApplyFitZoom();
  } else {
    FitPageWidth();
  }
}
// Bottom right of the desktop, above the taskbar: the work area is what the shell leaves free.
void DefaultPlacement(int width, int height, int* x, int* y) {
  RECT work = {};
  if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
    work.right = GetSystemMetrics(SM_CXSCREEN);
    work.bottom = GetSystemMetrics(SM_CYSCREEN);
  }
  *x = work.right - width - kMargin;
  *y = work.bottom - height - kMargin;
}

// The window lives at one of two sizes: the bar's and the page's. A window the user resized by
// hand matches neither, and is left alone, so switching between the two never undoes a manual
// resize. Both are named in layout pixels; the window takes them in physical ones.
void ResizeIfCanonical(int layoutWidth, int layoutHeight) {
  if (!g_window) {
    return;
  }
  RECT rect = {};
  if (!GetWindowRect(g_window, &rect)) {
    return;
  }
  const UINT dpi = WindowDpi(g_window);
  const int width = ScaleForDpi(layoutWidth, dpi);
  const int height = ScaleForDpi(layoutHeight, dpi);
  const int currentWidth = rect.right - rect.left;
  const int currentHeight = rect.bottom - rect.top;
  const bool canonical =
      (currentWidth == ScaleForDpi(kBarWidth, dpi) && currentHeight == ScaleForDpi(kBarHeight, dpi)) ||
      (currentWidth == ScaleForDpi(kWidth, dpi) && currentHeight == ScaleForDpi(kHeight, dpi));
  if (!canonical || (currentWidth == width && currentHeight == height)) {
    return;
  }
  // Keeps the switch on the desktop, not on the work area: a window the user placed over the
  // taskbar stays where he put it while it changes size.
  RECT desktop = {};
  DesktopBounds(&desktop);
  int left = rect.left;
  int top = rect.top;
  if (left + width > desktop.right) {
    left = desktop.right - width;
  }
  if (top + height > desktop.bottom) {
    top = desktop.bottom - height;
  }
  if (left < desktop.left) {
    left = desktop.left;
  }
  if (top < desktop.top) {
    top = desktop.top;
  }
  SetWindowPos(g_window, nullptr, left, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void FitAndPlace() {
  if (g_hasPlacedRect) {
    SetWindowPos(g_window, nullptr, g_placedRect.left, g_placedRect.top,
                 g_placedRect.right - g_placedRect.left, g_placedRect.bottom - g_placedRect.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    return;
  }
  // The window is created at the right size: this only re-states its corner.
  RECT rect = {};
  GetWindowRect(g_window, &rect);
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  int x = 0;
  int y = 0;
  DefaultPlacement(width, height, &x, &y);
  SetWindowPos(g_window, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

// A .to file ("Tiny Browser snapshot") is one window frozen in a file: the page it shows, the rectangle it
// occupies, the zoom it is drawn at and the colours it made transparent. Plain key=value text,
// written with the same profile calls as the options file, so there is no parser here and it can be
// read in Notepad.
// Every window a snapshot holds is a [slotN] section, slot0 first, after the [tiny] header that
// names the file: that header is how a .to says it is a tiny object and not any other .ini.
// The id this app wrote before the product had a name. Registry key names are case-insensitive, so
// this is the same key as the one above and only the text of these two strings differs: an older
// install's `.to` value still says this one, so it has to count as ours when re-taking the extension.


