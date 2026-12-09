#include "tiny_internal.h"

long long Area(const RECT& rect) {
  return (long long)(rect.right - rect.left) * (long long)(rect.bottom - rect.top);
}

// A duplicate is born on the screen: the taskbar is not part of tiny's arithmetic, so the whole
// monitor the spot lands on counts as room -- a window dragged over the taskbar still has its sides
// free, and refusing every side there opens nothing at all.
RECT MonitorAreaNear(const POINT& point) {
  MONITORINFO info = {};
  info.cbSize = sizeof(info);
  if (GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &info)) {
    return info.rcMonitor;
  }
  RECT desktop = {};
  DesktopBounds(&desktop);
  return desktop;
}

long long GapTo(const RECT& a, const RECT& b) {
  const long long gapX = a.left > b.right ? a.left - b.right : (b.left > a.right ? b.left - a.right : 0);
  const long long gapY = a.top > b.bottom ? a.top - b.bottom : (b.top > a.bottom ? b.top - a.bottom : 0);
  return gapX * gapX + gapY * gapY;
}

// Points first (that is the hole), then the spot closest to the window being duplicated, then the
// one that leaves the group closest to a whole rectangle of windows, then the least added area,
// and the side order last so the same layout always gives the same window. Distance before balance
// matters: growing beside the window you duplicated is what the user asked for, and a row only
// keeps growing when no closer spot makes the group more of a rectangle.
bool PreferSpot(const Spot& a, const Spot& b) {
  if (a.points != b.points) return a.points > b.points;
  if (a.distance != b.distance) return a.distance < b.distance;
  if (a.balance != b.balance) return a.balance < b.balance;
  if (a.growth != b.growth) return a.growth < b.growth;
  return a.side < b.side;
}

// Walks every open copy, one candidate per side, and keeps the best one. `gap` is the air left
// around the new window; at 0 it may sit flush but never on top. False when the screen has no room
// left beside any copy.
bool FindDuplicateSpot(RECT* spot, int gap) {
  RECT source = {};
  if (!g_window || !GetWindowRect(g_window, &source)) {
    return false;
  }
  const int width = source.right - source.left;
  const int height = source.bottom - source.top;

  CollectInstances();
  std::vector<RECT> windows;
  windows.reserve(g_instances.size());
  RECT group = {};  // what the open copies cover between them
  for (HWND peer : g_instances) {
    RECT rect = {};
    if (!GetWindowRect(peer, &rect)) {
      continue;
    }
    windows.push_back(rect);
    if (windows.size() == 1) {
      group = rect;
      continue;
    }
    if (rect.left < group.left) group.left = rect.left;
    if (rect.top < group.top) group.top = rect.top;
    if (rect.right > group.right) group.right = rect.right;
    if (rect.bottom > group.bottom) group.bottom = rect.bottom;
  }
  if (windows.empty()) {
    return false;
  }

  const long long groupArea = Area(group);
  // One window plus its share of the gap is the grid cell the rectangle test counts in.
  const long long cellWidth = (long long)width + gap;
  const long long cellHeight = (long long)height + gap;
  std::vector<Spot> spots;
  spots.reserve(windows.size() * kSides);
  for (const RECT& peer : windows) {
    const RECT sides[kSides] = {
        {peer.right + gap, peer.top, peer.right + gap + width, peer.top + height},
        {peer.left, peer.bottom + gap, peer.left + width, peer.bottom + gap + height},
        {peer.left - gap - width, peer.top, peer.left - gap, peer.top + height},
        {peer.left, peer.top - gap - height, peer.left + width, peer.top - gap},
    };
    for (int side = 0; side < kSides; ++side) {
      const RECT& candidate = sides[side];
      const POINT middle = {(candidate.left + candidate.right) / 2,
                            (candidate.top + candidate.bottom) / 2};
      const RECT area = MonitorAreaNear(middle);
      if (candidate.left < area.left || candidate.top < area.top ||
          candidate.right > area.right || candidate.bottom > area.bottom) {
        continue;  // off the screen: no space on that side
      }
      bool blocked = false;
      for (const RECT& other : windows) {
        // The reserve includes the gap on every side, so the new window never lands on another one
        // and never ends up closer than that either.
        const RECT reserved = {other.left - gap, other.top - gap, other.right + gap,
                               other.bottom + gap};
        if (Overlaps(candidate, reserved)) {
          blocked = true;  // the ghost area hit a window, so that side does not count
          break;
        }
      }
      if (blocked) {
        continue;
      }
      Spot entry = {};
      entry.rect = candidate;
      entry.side = side;
      RECT grown = {candidate.left < group.left ? candidate.left : group.left,
                    candidate.top < group.top ? candidate.top : group.top,
                    candidate.right > group.right ? candidate.right : group.right,
                    candidate.bottom > group.bottom ? candidate.bottom : group.bottom};
      entry.growth = Area(grown) - groupArea;
      const long long grownWidth = grown.right - grown.left + gap;
      const long long grownHeight = grown.bottom - grown.top + gap;
      // Zero when the bounding box is exactly N cells wide by M tall; the smaller the residue, the
      // closer the group is to a filled rectangle instead of a long row or column.
      entry.balance = grownWidth * cellHeight - grownHeight * cellWidth;
      if (entry.balance < 0) {
        entry.balance = -entry.balance;
      }
      entry.distance = GapTo(candidate, source);
      spots.push_back(entry);
    }
  }
  if (spots.empty()) {
    return false;
  }

  for (size_t i = 0; i < spots.size(); ++i) {
    for (size_t j = 0; j < spots.size(); ++j) {
      if (i != j && Overlaps(spots[i].rect, spots[j].rect)) {
        ++spots[i].points;
      }
    }
  }

  size_t best = 0;
  for (size_t i = 1; i < spots.size(); ++i) {
    if (PreferSpot(spots[i], spots[best])) {
      best = i;
    }
  }
  *spot = spots[best].rect;
  return true;
}

// A new window somewhere else: it opens the address it is given in the first gap the group layout
// leaves free, in this window's size, carrying the container and the corners. A duplicate also
// carries what the window was showing -- the colours it had keyed and, when the margin came from a
// .to, that margin too; a link opens clean. The address goes last, quoted.
void OpenNewInstance(const std::wstring& url, bool carryKey, bool peek) {
  if (!g_window || url.empty()) {
    return;
  }
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  RECT rect = {};
  if (!GetWindowRect(g_window, &rect)) {
    return;
  }
  // The gap is air, not a rule: if the screen only allows a flush spot, that is still better than
  // nothing, and if no free spot exists at all nothing is opened -- a copy never covers another one.
  RECT spot = {};
  if (!FindDuplicateSpot(&spot, kWindowGap) && !FindDuplicateSpot(&spot, 0)) {
    return;
  }
  wchar_t numbers[128] = {};
  wsprintfW(numbers, L"--place %d %d %d %d", spot.left, spot.top, spot.right - spot.left,
            spot.bottom - spot.top);
  std::wstring arguments(numbers);
  if (carryKey && !g_keyColours.empty()) {
    arguments += L" --key ";
    for (size_t i = 0; i < g_keyColours.size(); ++i) {
      wchar_t colour[16] = {};
      wsprintfW(colour, i ? L",%u" : L"%u", (unsigned)g_keyColours[i]);
      arguments += colour;
    }
  }
  // Only when it is not the app-wide one: otherwise the copy reads the same number from the options
  // file, and marking it local would freeze it there for no reason.
  if (carryKey && g_keyRangeLocal) {
    wchar_t range[16] = {};
    wsprintfW(range, L" --range %d", g_keyRange);
    arguments += range;
  }
  // A copy belongs in the container its original is in: leaving it out would drop the copy in Default,
  // which is the shared jar this window was moved out of.
  if (!g_container.empty()) {
    arguments += L" --container \"" + g_container + L"\"";
  }
  // The shape belongs to the window, so the copy is born with the same corners.
  if (g_cornerRadius > 0) {
    wchar_t corners[16] = {};
    wsprintfW(corners, L" --radius %d", g_cornerRadius);
    arguments += corners;
  }
  // The mirror is a property of the window too: a copy opens the same way round.
  if (g_flipH) {
    arguments += L" --flip-h";
  }
  if (g_flipV) {
    arguments += L" --flip-v";
  }
  // A copy is a copy of this window, so it keeps the answer to hiding too; a link opened from it is
  // a new window and does not.
  if (carryKey && g_noHide) {
    arguments += L" --nohide";
  }
  // Ghost travels with the copy: the fade and the pass are properties of the window it copies. A
  // peek is a glance born to be dismissed, so it stays a normal, interactive window.
  if (!peek) {
    if (g_alpha < 100) {
      wchar_t fade[16] = {};
      wsprintfW(fade, L" --alpha %d", g_alpha);
      arguments += fade;
    }
    if (g_pass) {
      arguments += L" --pass";
    }
  }
  // Shift+Ctrl+click asks for the link without keeping it: the window is born as a peek.
  if (peek) {
    arguments += L" --peek";
  }
  arguments += L" \"" + url + L"\"";
  ShellExecuteW(nullptr, L"open", exe, arguments.c_str(), nullptr, SW_SHOWNORMAL);
}

// Ctrl+Alt+D: the same page, with the colours and the margin it was showing.
void DuplicateInNewInstance() {
  if (g_url.empty()) {
    return;
  }
  OpenNewInstance(g_url, true);
}


