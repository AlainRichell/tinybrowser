#include "tiny_internal.h"

void ApplyState(const TinyState& state) {
  if (!g_window || !g_webview || state.url.empty()) {
    return;
  }
  ShowStartSkeleton();  // the file opens a page: the window covers itself while it loads
  if (state.radius >= 0) {
    g_cornerRadius = state.radius;  // the shape is part of what the file froze
    ApplyPageCorner();
  }
  g_flipH = (state.flip & 1) != 0;  // the mirror is part of the window the file froze too
  g_flipV = (state.flip & 2) != 0;
  ApplyFlip();
  if (state.keyRange >= 0) {
    UseStateKeyRange(state.keyRange);
  }
  g_keyColours = state.keyColours;
  if (state.pinned >= 0) {
    SetPinned(state.pinned != 0);  // the snapshot's pin, not the one this window had
  }
  if (state.noHide >= 0) {
    SetNoHide(state.noHide != 0);  // ... and its answer to hiding
  }
  if (state.alpha >= 0) {
    SetAlpha(state.alpha);  // the fade the snapshot froze
  }
  if (state.pass >= 0) {
    SetPass(state.pass != 0);  // ... and whether its mouse passed through
  }
  // The page lives inside the container, so a snapshot taken in another one is loaded by a new
  // engine: it travels as the pending target, the same path the engine already uses when it is
  // recreated -- and the keyed colours above are what that engine is created with.
  const bool otherContainer = !SameContainer(g_container, state.container);
  if (otherContainer) {
    g_container = state.container;
    RememberContainer(g_container);  // a .to can name a container this machine never opened
    g_pendingTarget = state.url;
    g_pendingSet = true;
    g_restoreZoom = state.zoom > 0 ? state.zoom / 1000.0 : 1.0;
    g_restoreZoomSet = state.zoom > 0;  // a .to without Zoom leaves the new engine to the fit
    g_restoreZoomFromState = state.zoom > 0;
    g_documents = 0;
    TeardownEngine();
    ShowStartSkeleton();  // el teardown se llevo el arbol: la ventana se cubre otra vez
    CreateWebView();
  } else {
    Navigate(state.url);
    g_stateZoom = state.zoom;  // after Navigate, which clears it: this page keeps the zoom it had
    g_stateZoomOnce = true;
  }
  if (state.hasRect) {
    const RECT rect = KeepOnDesktop(state.rect);
    SetWindowPos(g_window, nullptr, rect.left, rect.top, rect.right - rect.left,
                 rect.bottom - rect.top, SWP_NOZORDER | SWP_NOACTIVATE);
  }
}

// Everything a .to keeps about this window. The number chords and Ctrl+Alt+G both photograph the
// same thing; the bar has nothing to photograph, which is why this can say no.
bool BuildState(TinyState* state) {
  if (!g_window || g_showingBar || g_url.empty()) {
    return false;  // there is no page to photograph
  }
  state->url = g_url;
  RECT rect = {};
  if (GetWindowRect(g_window, &rect)) {
    state->rect = rect;
    state->hasRect = true;
  }
  state->keyColours = g_keyColours;
  state->keyRange = g_keyRange;
  state->pinned = g_pinned ? 1 : 0;
  state->radius = g_cornerRadius;
  state->noHide = g_noHide ? 1 : 0;
  state->flip = (g_flipH ? 1 : 0) | (g_flipV ? 2 : 0);
  state->alpha = g_alpha;
  state->pass = g_pass ? 1 : 0;
  state->container = g_container;  // the copy comes back in the jar it was photographed in
  if (g_controller) {
    double zoom = 1.0;
    if (SUCCEEDED(g_controller->get_ZoomFactor(&zoom))) {
      state->zoom = (int)(zoom * 1000.0 + 0.5);
    }
  }
  return true;
}

// Ctrl+Alt+G on a page: freeze this window into a file.
// The linked windows answer with their state over WM_COPYDATA; this window adds its own. The slots
// come out in link order, which is what the stamps are for. A peer that does not answer in time is
// simply not in the file.
bool CollectLinkedStates(std::vector<std::wstring>* bodies) {
  if (!bodies || g_collectingLinks) {
    return false;
  }
  bodies->clear();
  CollectInstances();
  std::vector<HWND> peers;
  for (HWND window : g_instances) {
    if (window != g_window) {
      peers.push_back(window);
    }
  }
  g_linkReplies.clear();
  g_linkReplyCount = 0;
  g_collectingLinks = true;
  int expected = 0;
  for (HWND peer : peers) {
    if (PostMessageW(peer, kAskLinkState, (WPARAM)g_window, 0)) {
      ++expected;  // a peer destroyed before the post never answers: do not wait for it
    }
  }
  const ULONGLONG deadline = GetTickCount64() + 700;
  // Every peer answers, linked or not: a "0" is an answer too. Counting only the linked ones made
  // this wait out the whole deadline whenever any copy was unlinked, with the UI thread asleep.
  while (g_linkReplyCount < expected && GetTickCount64() < deadline) {
    MSG message = {};
    PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);  // lets the sent answers land here
    Sleep(2);
  }
  g_collectingLinks = false;
  TinyState mine;
  if (!BuildState(&mine)) {
    return false;
  }
  std::vector<std::pair<ULONGLONG, std::wstring>> slots;
  slots.push_back({g_linkStamp, StateFields(mine)});
  for (const auto& reply : g_linkReplies) {
    slots.push_back(reply);
  }
  std::sort(slots.begin(), slots.end(),
            [](const std::pair<ULONGLONG, std::wstring>& left,
               const std::pair<ULONGLONG, std::wstring>& right) {
              return left.first < right.first;
            });
  for (const auto& slot : slots) {
    bodies->push_back(slot.second);
  }
  return true;
}

// Ctrl+Alt+G on a page: freeze this window into a file. A linked window takes its whole group with
// it, one [slotN] per window; an unlinked one writes the single slot it always did.
void SaveState() {
  TinyState state;
  if (!BuildState(&state)) {
    return;
  }
  std::vector<std::wstring> bodies;
  if (g_linked) {
    if (!CollectLinkedStates(&bodies)) {
      bodies.push_back(StateFields(state));
    }
  } else {
    bodies.push_back(StateFields(state));
  }
  wchar_t path[MAX_PATH * 2] = {};
  if (!AskStateToSave(path, ARRAYSIZE(path), NameFromUrl(g_url), g_stateFolder)) {
    return;
  }
  if (!IsStatePath(path)) {
    StringCchCatW(path, ARRAYSIZE(path), kStateFileExtension);
  }
  if (WriteStateBodies(path, bodies)) {
    RememberStateFolder(path);
    EnsureAssociation();  // a file nothing can open is half a feature
  }
}

// Ctrl+Alt+Shift+0..9: the same photograph, straight into shortcuts\<digit>.to, silently.
void SaveShortcut(int number) {
  TinyState state;
  if (!BuildState(&state)) {
    return;
  }
  const std::wstring path = ShortcutPath(number, true);
  if (!path.empty()) {
    WriteState(path, state);
  }
}

// The panel's "Guardar al inicio": the same snapshot Ctrl+Alt+G takes, straight into the startup
// folder under the site's name. A linked window takes its whole group, like the dialog does.
void SaveStartup() {
  TinyState state;
  if (!BuildState(&state)) {
    return;
  }
  std::vector<std::wstring> bodies;
  if (g_linked) {
    if (!CollectLinkedStates(&bodies)) {
      bodies.push_back(StateFields(state));
    }
  } else {
    bodies.push_back(StateFields(state));
  }
  const std::wstring folder = StartupFolder(true);
  if (folder.empty()) {
    return;
  }
  WriteStateBodies(folder + L"\\" + NameFromUrl(g_url), bodies);
}

void OpenStartupFolder() {
  const std::wstring folder = StartupFolder(true);
  if (!folder.empty()) {
    ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  }
}

// One chord, two meanings: a page can be photographed, the bar has nothing to photograph, so there
// it asks which file to bring back -- the same files Explorer opens by double click.
void StateChord() {
  if (!g_window) {
    return;
  }
  if (!g_showingBar) {
    SaveState();
    return;
  }
  wchar_t picked[MAX_PATH * 2] = {};
  if (!AskStateToOpen(picked, ARRAYSIZE(picked), g_stateFolder)) {
    return;
  }
  std::vector<TinyState> states;
  if (ReadStates(picked, &states) && !states.empty()) {
    ApplyState(states[0]);
    RememberStateFolder(picked);
    for (size_t index = 1; index < states.size(); ++index) {
      LaunchStateSlot(picked, (int)index);
    }
  }
}

// Where the next duplicate goes. Each open copy reserves one window-sized "ghost" area on each of
// its four sides, plus the gap: an area that runs into another copy means that side has no room and
// is dropped,
// and when the areas of two different copies land on the same spot it means both have room to grow
// there -- the spot earns a point per extra area, so the hole in an L-shape wins over making a row
// longer. Ties go to the spot nearest the window being duplicated, then to the one that leaves the
// group closest to a whole rectangle, and the side order last, so the same layout always gives the
// same answer.
//
// Where the points run out (a plain row has no hole in it) distance alone would keep extending that
// row for ever, because every spot beside it is equally near: the rectangle test is what starts a
// second row instead. Simulated from one window, the nine duplicates that follow make 11, an L, a
// full 2x2, 2x3, 3x3 -- never a row of four.


