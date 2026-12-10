#include "tiny_internal.h"

bool CornerCentre(int x, int y, int width, int height, int radius, int* centreX, int* centreY) {
  *centreX = x < radius ? radius : (x >= width - radius ? width - radius : -1);
  *centreY = y < radius ? radius : (y >= height - radius ? height - radius : -1);
  return *centreX >= 0 && *centreY >= 0;
}

// The window the user sees at a point, walking the real z-order. WindowFromPoint is no use for a
// window with the mouse passed through: it answers with whatever is behind it, which is the point.
HWND TopWindowAt(POINT point) {
  for (HWND window = GetTopWindow(nullptr); window; window = GetWindow(window, GW_HWNDNEXT)) {
    if (!IsWindowVisible(window) || IsIconic(window)) {
      continue;
    }
    RECT rect = {};
    if (!GetWindowRect(window, &rect)) {
      continue;
    }
    if (point.x < rect.left || point.x >= rect.right || point.y < rect.top ||
        point.y >= rect.bottom) {
      continue;
    }
    return window;
  }
  return nullptr;
}

bool InsideWindow(POINT point) {
  RECT rect = {};
  if (!g_window || !GetWindowRect(g_window, &rect)) {
    return false;
  }
  if (point.x < rect.left || point.x >= rect.right || point.y < rect.top || point.y >= rect.bottom) {
    return false;
  }
  // The visible shape, not its bounding box: with rounded corners the clipped corner belongs to
  // whatever is behind, and the mouse hook must not start a gesture from a piece of desktop.
  const int radius = VisibleCornerRadiusPx();
  if (radius <= 0) {
    return true;
  }
  const int x = point.x - rect.left;
  const int y = point.y - rect.top;
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  int centreX = 0, centreY = 0;
  if (!CornerCentre(x, y, width, height, radius, &centreX, &centreY)) {
    return true;
  }
  const double nx = std::fabs(static_cast<double>(x - centreX)) / radius;
  const double ny = std::fabs(static_cast<double>(y - centreY)) / radius;
  return std::pow(nx, kCornerExponent) + std::pow(ny, kCornerExponent) <= 1.0;
}

// How far a point is from the corner curve, in physical pixels, and whether it is inside the
// visible shape. Near the curve the first-order distance to the implicit equation is accurate, and
// the halo is only a handful of pixels wide.
double CornerDistance(int x, int y, int centreX, int centreY, int radius, bool* inside) {
  static_assert(kCornerExponent == 5.0, "CornerDistance unrolls the exponent as five");
  const double ax = std::fabs(static_cast<double>(x - centreX)) / radius;
  const double ay = std::fabs(static_cast<double>(y - centreY)) / radius;
  // pow(ax, 5) and pow(ax, 4) unrolled: this runs on every mouse move over the window.
  const double ax2 = ax * ax;
  const double ay2 = ay * ay;
  const double ax4 = ax2 * ax2;
  const double ay4 = ay2 * ay2;
  const double q = ax4 * ax + ay4 * ay;
  *inside = q <= 1.0;
  const double gx = ax4;
  const double gy = ay4;
  const double gradient = kCornerExponent / radius * std::sqrt(gx * gx + gy * gy);
  return gradient < 1e-9 ? 1e9 : std::fabs(q - 1.0) / gradient;
}

// A point on the rounded border asks for the axis its outward normal points at; only the middle of
// the curve is diagonal. That is what keeps a capsule's short side resizable one axis at a time.
int CornerNormalEdges(int dx, int dy, int radius) {
  const double ax = std::fabs(static_cast<double>(dx)) / radius;
  const double ay = std::fabs(static_cast<double>(dy)) / radius;
  const double gx = std::pow(ax, kCornerExponent - 1.0);
  const double gy = std::pow(ay, kCornerExponent - 1.0);
  if (gy <= kAxisNormal * gx) {
    return dx < 0 ? 4 : 8;
  }
  if (gx <= kAxisNormal * gy) {
    return dy < 0 ? 1 : 2;
  }
  return (dy < 0 ? 1 : 2) | (dx < 0 ? 4 : 8);
}

// A square (or barely rounded) corner keeps the diagonal for the first kCornerGrab pixels along
// each side, outside the window; the rest of the side is axial. One side per axis, nearest first,
// so two corner zones meeting on a small window never cancel the width and the height at once.
int CornerStraightEdges(int x, int y, int width, int height) {
  return (y * 2 < height ? 1 : 2) | (x * 2 < width ? 4 : 8);
}

int StraightCornerSide(int x, int y, int width, int height, bool vertical) {
  // The side the diagonal turns towards when the 30 px reach is added on this axis.
  if (vertical) {
    return x * 2 < width ? 4 : 8;
  }
  return y * 2 < height ? 1 : 2;
}

// The resize edge a point asks for, or zero when the point is not on the halo. The band is outside
// the visible shape, plus the first layout pixel inside it: the outside part keeps the page's
// scrollbar and links free, and the inside pixel is the visible border the pointer lands on, where
// the window itself owns the cursor and can show it without the desktop overwriting it.
int HaloEdgesAt(POINT point) {
  if (!g_window) {
    return 0;
  }
  RECT rect = {};
  if (!GetWindowRect(g_window, &rect)) {
    return 0;
  }
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  const int x = point.x - rect.left;
  const int y = point.y - rect.top;
  const bool outLeft = x < 0;
  const bool outRight = x >= width;
  const bool outTop = y < 0;
  const bool outBottom = y >= height;
  const bool outside = outLeft || outRight || outTop || outBottom;
  // One DPI read per move instead of one per scale: the hook asks this on every mouse move.
  const UINT dpi = WindowDpi(g_window);
  const int radius = VisibleCornerRadiusPx(dpi);
  const int halo = ScaleForDpi(kHalo, dpi);
  const int inner = ScaleForDpi(kHaloInner, dpi);
  const int grab = ScaleForDpi(kCornerGrab, dpi);
  int centreX = 0, centreY = 0;
  const bool inCorner =
      radius > 0 && CornerCentre(x, y, width, height, radius, &centreX, &centreY);
  if (inCorner) {
    bool insideCurve = false;
    const double distance = CornerDistance(x, y, centreX, centreY, radius, &insideCurve);
    const int limit = insideCurve ? inner : halo;
    if (distance > limit) {
      return 0;
    }
    return radius >= grab ? CornerNormalEdges(x - centreX, y - centreY, radius)
                          : CornerStraightEdges(x, y, width, height);
  }
  if (!outside) {
    // Only the first layout pixel inside the visible edge is a handle; the rest of the page owns
    // the point.
    int edges = 0;
    if (y < inner) {
      edges |= 1;
    }
    if (height - y <= inner) {
      edges |= 2;
    }
    if (x < inner) {
      edges |= 4;
    }
    if (width - x <= inner) {
      edges |= 8;
    }
    if (!edges) {
      return 0;
    }
    if (radius < grab) {
      if ((edges & (1 | 2)) && (x < grab || width - x < grab)) {
        edges |= StraightCornerSide(x, y, width, height, true);
      }
      if ((edges & (4 | 8)) && (y < grab || height - y < grab)) {
        edges |= StraightCornerSide(x, y, width, height, false);
      }
    }
    return edges;
  }
  // Outside the rectangle and clear of the corner squares: the shape here is a straight side.
  int distance = 0;
  int edges = 0;
  if (outLeft) {
    const int offset = rect.left - point.x;
    if (offset > distance) distance = offset;
    edges |= 4;
  }
  if (outRight) {
    const int offset = point.x - rect.right + 1;
    if (offset > distance) distance = offset;
    edges |= 8;
  }
  if (outTop) {
    const int offset = rect.top - point.y;
    if (offset > distance) distance = offset;
    edges |= 1;
  }
  if (outBottom) {
    const int offset = point.y - rect.bottom + 1;
    if (offset > distance) distance = offset;
    edges |= 2;
  }
  if (distance > halo) {
    return 0;
  }
  if (radius < grab) {
    if ((outTop || outBottom) && (x < grab || width - x < grab)) {
      edges |= StraightCornerSide(x, y, width, height, true);
    }
    if ((outLeft || outRight) && (y < grab || height - y < grab)) {
      edges |= StraightCornerSide(x, y, width, height, false);
    }
  }
  return edges;
}

// Whether the pointer, in this window's halo, belongs to this copy. Outside the rectangle
// WindowFromPoint answers with whatever is behind, so the z-order rule of the left press still
// applies: a copy that is behind what the pointer is on does not answer. When two haloes cross, the
// closest copy owns the point; letting both answer would resize whichever hook Windows ran first.
bool WindowIsAbove(HWND a, HWND b) {
  for (HWND window = GetTopWindow(nullptr); window; window = GetWindow(window, GW_HWNDNEXT)) {
    if (!IsWindowVisible(window)) {
      continue;
    }
    if (window == a) {
      return true;
    }
    if (window == b) {
      return false;
    }
  }
  return false;
}

int RectDistance(HWND window, POINT point) {
  RECT rect = {};
  if (!GetWindowRect(window, &rect)) {
    return 1 << 30;
  }
  int dx = 0, dy = 0;
  if (point.x < rect.left) {
    dx = rect.left - point.x;
  } else if (point.x >= rect.right) {
    dx = point.x - rect.right + 1;
  }
  if (point.y < rect.top) {
    dy = rect.top - point.y;
  } else if (point.y >= rect.bottom) {
    dy = point.y - rect.bottom + 1;
  }
  return dx > dy ? dx : dy;
}

bool HaloOwnedHere(POINT point) {
  const HWND under = WindowFromPoint(point);
  if (!under) {
    return false;
  }
  const HWND root = GetAncestor(under, GA_ROOT);
  if (!root) {
    return false;
  }
  if (root == g_window) {
    return true;
  }
  if (root == g_haloWindow) {
    // The outside band's own surface: it only exists while this copy is above what is behind it, so
    // the point really belongs to this window's halo and not to another app.
    return true;
  }
  if (root == g_stripWindow) {
    return false;  // the strip is another surface of this copy, with its own clicks
  }
  wchar_t name[64] = {};
  const bool anotherCopy =
      GetClassNameW(root, name, ARRAYSIZE(name)) > 0 && std::wcscmp(name, kWindowClass) == 0;
  if (anotherCopy) {
    return false;  // its page is what the pointer is on; its own hook decides
  }
  if (!WindowIsAbove(g_window, root)) {
    return false;  // this copy is behind what the pointer is on
  }
  CollectInstances();
  int closest = 1 << 30;
  HWND owner = nullptr;
  for (HWND peer : g_instances) {
    if (!IsWindowVisible(peer)) {
      continue;
    }
    // A copy behind the window under the pointer is not visible there and does not compete.
    if (peer != g_window && !WindowIsAbove(peer, root)) {
      continue;
    }
    const int distance = RectDistance(peer, point);
    if (distance < closest || (distance == closest && owner && WindowIsAbove(peer, owner))) {
      closest = distance;
      owner = peer;
    }
  }
  return owner == g_window;
}

// The under window (the desktop, or whatever is behind the halo) resets the cursor with its own
// WM_SETCURSOR, so a single SetCursor from the mouse hook does not last. The overlay window owns
// that point instead: it is the window under the pointer, so its WM_SETCURSOR is the one that
// decides, and it sets the same cursor the hook does. No timer and no per-move enumeration.
void EdgeChars(int edges) {
  g_resizeEdge[0] = 0;
  g_resizeEdge[1] = 0;
  g_resizeEdge[2] = 0;
  int at = 0;
  if (edges & 1) g_resizeEdge[at++] = L'n';
  if (edges & 2) g_resizeEdge[at++] = L's';
  if (edges & 4) g_resizeEdge[at++] = L'w';
  if (edges & 8) g_resizeEdge[at++] = L'e';
}


// The window is measured in physical pixels and the engine lays its page out in CSS pixels scaled by
// the monitor, so the sizes in this file are layout pixels and are converted here: on a 125 % screen
// a 141 px window would only get 113 px of layout and the bar's button row would be cut off. The bar
// is a fixed interface, so its layout is the same on every monitor.
int ScaleForDpi(int value, UINT dpi) {
  // Rounded up: a window a fraction of a pixel short of the bar's 141 cuts its last button, and that
  // layout has nothing to spare.
  return (int)(((long long)value * (dpi ? dpi : 96) + 95) / 96);
}
int UnscaleForDpi(int value, UINT dpi) {
  return (int)(((long long)value * 96) / (dpi ? dpi : 96));  // rounded down: it is a width to fit in
}
// The DPI a window is drawn at. Before there is one (the creation) this is the system's, which is the
// monitor the window is placed on; 96 is the answer when Windows cannot tell.
UINT WindowDpi(HWND window) {
  const UINT dpi = window ? GetDpiForWindow(window) : GetDpiForSystem();
  return dpi ? dpi : 96;
}

// The whole desktop, taskbar and any second monitor included. The work area is what the *default*
// placement uses to open above the taskbar; a move or a resize is not limited by it, because this
// window is topmost and covering the taskbar is a placement the user asks for.
void DesktopBounds(RECT* desktop) {
  const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
  const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
  desktop->left = left;
  desktop->top = top;
  desktop->right = left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
  desktop->bottom = top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
}

// Air each window keeps on its own sides: two of them therefore end up 4 px apart, and touching is
// only what is left when the screen has no room for the gap.

// True when the rectangles share more than an edge, on both axes.
bool Overlaps(const RECT& a, const RECT& b) {
  return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
}

bool SameRect(const RECT& a, const RECT& b) {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

bool InsideDesktop(const RECT& rect) {
  RECT desktop = {};
  DesktopBounds(&desktop);
  return rect.left >= desktop.left && rect.top >= desktop.top && rect.right <= desktop.right &&
         rect.bottom <= desktop.bottom;
}

// The other copies, read once when a gesture starts: while one window is being dragged the others do
// not move on their own, so asking Windows again on every pixel would be pure overhead.
struct Neighbour {
  HWND window;
  RECT rect;
  bool wasOverlapping;  // already on top of us before the option existed: that one is never fought
};

Neighbour g_neighbours[kMaxInstances] = {};
int g_neighbourCount = 0;

void SnapshotNeighbours() {
  g_neighbourCount = 0;
  RECT self = {};
  if (!GetWindowRect(g_window, &self)) {
    return;
  }
  CollectInstances();
  for (HWND peer : g_instances) {
    if (g_neighbourCount >= kMaxInstances) {
      break;
    }
    if (peer == g_window || !IsWindowVisible(peer)) {
      continue;
    }
    RECT rect = {};
    if (!GetWindowRect(peer, &rect)) {
      continue;
    }
    Neighbour& neighbour = g_neighbours[g_neighbourCount++];
    neighbour.window = peer;
    neighbour.rect = rect;
    neighbour.wasOverlapping = Overlaps(rect, self);
  }
}

// Slides along what it runs into instead of stopping dead: the axis that reaches a neighbour stops at
// the gap while the other one keeps going, which is what lets a diagonal drag glide along the
// neighbour. `from` is always a free position, so only what lies ahead of the movement matters.
RECT ConstrainMove(const RECT& from, const RECT& to) {
  const int width = from.right - from.left;
  const int height = from.bottom - from.top;
  RECT result = to;

  if (to.left > from.left) {  // moving right
    for (int i = 0; i < g_neighbourCount; ++i) {
      const Neighbour& n = g_neighbours[i];
      if (n.wasOverlapping || n.rect.left < from.right) continue;  // behind us: not in the way
      if (n.rect.top >= to.bottom || n.rect.bottom <= to.top) continue;  // another row
      const int limit = n.rect.left - kWindowGap;
      if (result.right > limit) {
        result.right = limit;
        result.left = limit - width;
      }
    }
    if (result.left < from.left) {  // the gap leaves no room to advance at all
      result.left = from.left;
      result.right = from.right;
    }
  } else if (to.left < from.left) {  // moving left
    for (int i = 0; i < g_neighbourCount; ++i) {
      const Neighbour& n = g_neighbours[i];
      if (n.wasOverlapping || n.rect.right > from.left) continue;
      if (n.rect.top >= to.bottom || n.rect.bottom <= to.top) continue;
      const int limit = n.rect.right + kWindowGap;
      if (result.left < limit) {
        result.left = limit;
        result.right = limit + width;
      }
    }
    if (result.right > from.right) {
      result.left = from.left;
      result.right = from.right;
    }
  }

  if (to.top > from.top) {  // moving down
    for (int i = 0; i < g_neighbourCount; ++i) {
      const Neighbour& n = g_neighbours[i];
      if (n.wasOverlapping || n.rect.top < from.bottom) continue;
      if (n.rect.right <= result.left || n.rect.left >= result.right) continue;  // another column
      const int limit = n.rect.top - kWindowGap;
      if (result.bottom > limit) {
        result.bottom = limit;
        result.top = limit - height;
      }
    }
    if (result.top < from.top) {
      result.top = from.top;
      result.bottom = from.bottom;
    }
  } else if (to.top < from.top) {  // moving up
    for (int i = 0; i < g_neighbourCount; ++i) {
      const Neighbour& n = g_neighbours[i];
      if (n.wasOverlapping || n.rect.bottom > from.top) continue;
      if (n.rect.right <= result.left || n.rect.left >= result.right) continue;
      const int limit = n.rect.bottom + kWindowGap;
      if (result.top < limit) {
        result.top = limit;
        result.bottom = limit + height;
      }
    }
    if (result.bottom > from.bottom) {
      result.top = from.top;
      result.bottom = from.bottom;
    }
  }

  // Whatever the clamps did, never land on a neighbour that was clear before the gesture.
  for (int i = 0; i < g_neighbourCount; ++i) {
    if (!g_neighbours[i].wasOverlapping && Overlaps(result, g_neighbours[i].rect)) {
      return from;
    }
  }
  return result;
}

// A resize only stops the edges being dragged; the opposite ones belong to the anchor and stay put.
RECT ConstrainResize(const RECT& from, const RECT& to) {
  RECT result = to;
  const bool east = std::wcschr(g_resizeEdge, L'e') != nullptr;
  const bool west = std::wcschr(g_resizeEdge, L'w') != nullptr;
  const bool south = std::wcschr(g_resizeEdge, L's') != nullptr;
  const bool north = std::wcschr(g_resizeEdge, L'n') != nullptr;
  for (int i = 0; i < g_neighbourCount; ++i) {
    const Neighbour& n = g_neighbours[i];
    if (n.wasOverlapping) continue;
    const bool sameRows = n.rect.top < result.bottom && result.top < n.rect.bottom;
    const bool sameColumns = n.rect.left < result.right && result.left < n.rect.right;
    if (east && sameRows && n.rect.left >= from.right) {
      const int limit = n.rect.left - kWindowGap;
      if (result.right > limit) result.right = limit;
    }
    if (west && sameRows && n.rect.right <= from.left) {
      const int limit = n.rect.right + kWindowGap;
      if (result.left < limit) result.left = limit;
    }
    if (south && sameColumns && n.rect.top >= from.bottom) {
      const int limit = n.rect.top - kWindowGap;
      if (result.bottom > limit) result.bottom = limit;
    }
    if (north && sameColumns && n.rect.bottom <= from.top) {
      const int limit = n.rect.bottom + kWindowGap;
      if (result.top < limit) result.top = limit;
    }
  }
  if (result.right - result.left < kMinWidth || result.bottom - result.top < kMinHeight) {
    return from;
  }
  return result;
}

// Which way a window that gets hit should go, and how far. The direction does not come from the
// mouse: it comes from where the two windows are on screen -- the pushed one leaves by the side it
// is already on -- and the axis is the one that needs the least travel, so a corner contact is a
// nudge instead of a shove. Both are right angles, never diagonals.

EscapeChoice ChooseEscape(const RECT& rect, const RECT& mover, int forcedAxis) {
  const int overlapX = (rect.right < mover.right ? rect.right : mover.right) -
                       (rect.left > mover.left ? rect.left : mover.left);
  const int overlapY = (rect.bottom < mover.bottom ? rect.bottom : mover.bottom) -
                       (rect.top > mover.top ? rect.top : mover.top);
  EscapeChoice escape = {};
  escape.horizontal = forcedAxis >= 0 ? forcedAxis == 1 : overlapX <= overlapY;
  const int rectCentreX = (rect.left + rect.right) / 2;
  const int rectCentreY = (rect.top + rect.bottom) / 2;
  if (escape.horizontal) {
    const int moverCentreX = (mover.left + mover.right) / 2;
    escape.forward = rectCentreX != moverCentreX
                         ? rectCentreX > moverCentreX
                         : mover.right - rect.left <= rect.right - mover.left;
    escape.travel = escape.forward ? mover.right + kWindowGap - rect.left
                                   : rect.right - (mover.left - kWindowGap);
  } else {
    const int moverCentreY = (mover.top + mover.bottom) / 2;
    escape.forward = rectCentreY != moverCentreY
                         ? rectCentreY > moverCentreY
                         : mover.bottom - rect.top <= rect.bottom - mover.top;
    escape.travel = escape.forward ? mover.bottom + kWindowGap - rect.top
                                   : rect.bottom - (mover.top - kWindowGap);
  }
  return escape;
}

RECT AfterEscape(const RECT& rect, const EscapeChoice& escape) {
  RECT moved = rect;
  const int shift = escape.forward ? escape.travel : -escape.travel;
  if (escape.horizontal) {
    moved.left += shift;
    moved.right += shift;
  } else {
    moved.top += shift;
    moved.bottom += shift;
  }
  return moved;
}

// Moves the neighbours out of the way of a rect that has to stay clear, following the collision
// graph: every window it moves becomes a mover in turn, and each contact is resolved by its own
// pair of positions. Nothing is written until the whole chain leaves the destination clear, so a
// push that cannot finish changes nothing and the caller simply stops.
bool PushNeighbours(const RECT& target) {
  int index[kMaxInstances] = {};
  RECT pending[kMaxInstances] = {};
  int count = 0;
  for (int i = 0; i < g_neighbourCount; ++i) {
    if (g_neighbours[i].wasOverlapping) continue;
    index[count] = i;
    pending[count] = g_neighbours[i].rect;
    ++count;
  }

  RECT movers[kMaxInstances + 1] = {};
  int owner[kMaxInstances + 1] = {};
  int moverCount = 1;
  movers[0] = target;
  owner[0] = -1;  // the window being dragged belongs to nobody

  for (int m = 0; m < moverCount; ++m) {
    for (int i = 0; i < count; ++i) {
      if (owner[m] == i) continue;
      if (!Overlaps(pending[i], movers[m])) continue;
      const EscapeChoice shortest = ChooseEscape(pending[i], movers[m], -1);
      RECT moved = AfterEscape(pending[i], shortest);
      if (!InsideDesktop(moved)) {
        // The shortest way out has no room here; the other axis may still have some.
        moved = AfterEscape(pending[i], ChooseEscape(pending[i], movers[m], shortest.horizontal ? 0 : 1));
        if (!InsideDesktop(moved)) {
          return false;
        }
      }
      pending[i] = moved;
      if (moverCount <= kMaxInstances) {
        movers[moverCount] = moved;
        owner[moverCount] = i;
        ++moverCount;
      }
    }
  }

  // The destination must end up clear of every one of them, and none of them may land on another.
  for (int i = 0; i < count; ++i) {
    if (Overlaps(target, pending[i])) {
      return false;
    }
    for (int j = i + 1; j < count; ++j) {
      if (Overlaps(pending[i], pending[j])) {
        return false;
      }
    }
  }

  for (int i = 0; i < count; ++i) {
    Neighbour& neighbour = g_neighbours[index[i]];
    if (SameRect(neighbour.rect, pending[i])) continue;
    neighbour.rect = pending[i];  // the snapshot follows, so the next step starts from the truth
    // Each neighbour lives in its own process: without the async flag this call blocks the drag
    // until that process handles the move. Posted, every step returns at once.
    SetWindowPos(neighbour.window, nullptr, pending[i].left, pending[i].top, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
  }
  return true;
}

// Where a moved window really ends up: as asked when the rule is off, stopping at the gap when it is
// on, and shoving the neighbour aside when pushing is on and the screen leaves room for it.
RECT StepMove(const RECT& from, const RECT& to) {
  if (!g_blockOverlap) {
    return to;
  }
  const RECT allowed = ConstrainMove(from, to);
  if (SameRect(allowed, to) || !g_pushOthers) {
    return allowed;
  }
  return PushNeighbours(to) ? to : allowed;
}

RECT StepResize(const RECT& from, const RECT& to) {
  if (!g_blockOverlap) {
    return to;
  }
  const RECT allowed = ConstrainResize(from, to);
  if (SameRect(allowed, to) || !g_pushOthers) {
    return allowed;
  }
  return PushNeighbours(to) ? to : allowed;
}

// Keeps a moved or dragged rectangle inside the desktop: past the edge it is invisible, which read
// as "the resize does nothing", and a frameless window has no title bar to pull back.
void ClampToDesktop(int* left, int* top, int* right, int* bottom) {
  RECT desktop = {};
  DesktopBounds(&desktop);
  const int width = *right - *left;
  const int height = *bottom - *top;
  if (*right > desktop.right) {
    *right = desktop.right;
    *left = *right - width;
  }
  if (*bottom > desktop.bottom) {
    *bottom = desktop.bottom;
    *top = *bottom - height;
  }
  if (*left < desktop.left) {
    *left = desktop.left;
    *right = *left + width;
  }
  if (*top < desktop.top) {
    *top = desktop.top;
    *bottom = *top + height;
  }
}

void ResizeTo(POINT point) {
  RECT from = {};
  if (!GetWindowRect(g_window, &from)) {
    return;
  }
  const int dx = point.x - g_lastMove.x;
  const int dy = point.y - g_lastMove.y;
  g_lastMove = point;
  int left = from.left;
  int top = from.top;
  int right = from.right;
  int bottom = from.bottom;
  if (std::wcschr(g_resizeEdge, L'e')) right += dx;
  if (std::wcschr(g_resizeEdge, L'w')) left += dx;
  if (std::wcschr(g_resizeEdge, L's')) bottom += dy;
  if (std::wcschr(g_resizeEdge, L'n')) top += dy;
  // A dragged edge stops at the desktop edge and the opposite edge does not move: growing past the
  // screen showed no change on screen, which read as the resize doing nothing. The taskbar is not a
  // limit -- the window is topmost, so the strip over it is visible.
  RECT desktop = {};
  DesktopBounds(&desktop);
  if (std::wcschr(g_resizeEdge, L'e') && right > desktop.right) right = desktop.right;
  if (std::wcschr(g_resizeEdge, L's') && bottom > desktop.bottom) bottom = desktop.bottom;
  if (std::wcschr(g_resizeEdge, L'w') && left < desktop.left) left = desktop.left;
  if (std::wcschr(g_resizeEdge, L'n') && top < desktop.top) top = desktop.top;
  int width = right - left;
  int height = bottom - top;
  // At the minimum the dragged edge stops while the opposite one stays where it was. The floor is a
  // layout size like the two canonical ones, so it comes out the same on every monitor.
  const UINT dpi = WindowDpi(g_window);
  const int minWidth = ScaleForDpi(kMinWidth, dpi);
  const int minHeight = ScaleForDpi(kMinHeight, dpi);
  if (width < minWidth) {
    width = minWidth;
    if (std::wcschr(g_resizeEdge, L'w')) {
      left = right - width;
    }
  }
  if (height < minHeight) {
    height = minHeight;
    if (std::wcschr(g_resizeEdge, L'n')) {
      top = bottom - height;
    }
  }
  const RECT to = {left, top, left + width, top + height};
  const RECT target = StepResize(from, to);
  SetWindowPos(g_window, nullptr, target.left, target.top, target.right - target.left,
               target.bottom - target.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

// One pointer delta per step. Anchoring the rectangle to the press would hand the whole distance
// travelled while the window was held back to a single step the moment it came free, and everything
// it pushed along the way jumped that far at once -- the "teleport" seen near a corner.
void MoveTo(POINT point) {
  RECT from = {};
  if (!GetWindowRect(g_window, &from)) {
    return;
  }
  const int stepX = point.x - g_lastMove.x;
  const int stepY = point.y - g_lastMove.y;
  g_lastMove = point;
  int left = from.left + stepX;
  int top = from.top + stepY;
  int right = left + (from.right - from.left);
  int bottom = top + (from.bottom - from.top);
  ClampToDesktop(&left, &top, &right, &bottom);
  const RECT to = {left, top, right, bottom};
  const RECT target = StepMove(from, to);
  SetWindowPos(g_window, nullptr, target.left, target.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// The hook sees the mouse before the page does, and swallowing a press in the halo is what makes
// the band outside the window behave like a border: the page never sees it, and during a drag
// nothing else on the system reacts.
// The strip's window lives with the rest of the strip, further down: the hook has to recognise it as
// this window's own surface, because the extra buttons work over the strip too.

