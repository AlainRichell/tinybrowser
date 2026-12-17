// tinybrowser: a 160x90 frameless, always-on-top browser window (Win32 + WebView2).
//
// The address bar IS the window's start page. It is rendered with NavigateToString
// and talks to the host through chrome.webview.postMessage using one-letter commands,
// so there is no local server, no temporary files and no scripting layer. WebView2
// requires every engine call on the UI thread; this file never touches it elsewhere.
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define UNICODE
#define _UNICODE

#include <windows.h>
#include <commdlg.h>
#include <d2d1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dispatcherqueue.h>
#include <objbase.h>
#include <ole2.h>
#include <shlobj.h>
#include <shellapi.h>
#include <windows.graphics.h>
#include <windows.graphics.interop.h>
#include <windows.ui.composition.h>
#include <windows.ui.composition.desktop.h>
#include <windows.ui.composition.interop.h>
#include <windowsx.h>
#include <strsafe.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>
#include <wrl.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>

#include "WebView2.h"
#include "tinyversion.h"


using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
namespace wuc = winrt::Windows::UI::Composition;
namespace abi = ABI::Windows::UI::Composition;


constexpr int  kWidth = 160;      // page size: what a loaded page needs to be readable
constexpr int  kHeight = 90;
// The bar has its own size: at 141 px wide the magnifier button lands exactly on top of the close
// button (measured: 0.0 px apart), and 66 px tall is the two rows of controls plus the room the
// brand line needs under them. Navigating switches the window to the page size and showing the bar
// switches it back here, so the layout the user asked for is the one the start page always has.
constexpr int  kBarWidth = 141;
constexpr int  kBarHeight = 66;
constexpr int  kMinWidth = 60;   // the window can be resized down to this and no further
constexpr int  kMinHeight = 60;
constexpr int  kMargin = 24;   // gap to the right and bottom edges of the desktop
constexpr UINT_PTR kResizeTimer = 2;   // one-shot: re-fit once the resize drag settles
constexpr UINT_PTR kTopmostTimer = 3;  // short retries while the bar takes the foreground
constexpr UINT_PTR kPeekTimer = 4;     // one-shot: close a peek after it really lost the foreground
constexpr UINT kPeekGrace = 150;       // ms the next window gets to become the foreground
constexpr UINT kResizeSettle = 180;    // ms of quiet before that happens
constexpr double kMinZoom = 0.10;
constexpr double kMaxZoom = 1.0;

// Crisp route: the page is drawn one to one into screen pixels, with grey antialiasing
// instead of ClearType fringes, and the zoom is picked so the site's font lands on a whole
// number of physical pixels. A fractional ppem is what leaves the rasterizer unable to fit
// stems to the pixel grid, and a 160 px wide window is exactly where that shows.
constexpr bool kCrispText = true;
constexpr wchar_t kCrispArgs[] = L"--disable-lcd-text --font-render-hinting=full";
// WebView2 reads extra browser arguments from this variable in the host process, which is
// cheaper and less fragile than handing it a custom ICoreWebView2EnvironmentOptions.
constexpr wchar_t kCrispArgsVar[] = L"WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS";
constexpr UINT kHotkeyBar = 1;        // Ctrl+Alt+S
constexpr UINT kHotkeyQuit = 2;       // Ctrl+Alt+X
constexpr UINT kHotkeyDuplicate = 3;  // Ctrl+Alt+D
constexpr UINT kHotkeyBack = 4;       // Ctrl+Alt+Z
constexpr UINT kHotkeyHide = 5;       // Ctrl+Alt+A
constexpr UINT kHotkeyPick = 6;       // Ctrl+Alt+C
constexpr UINT kHotkeyState = 7;      // Ctrl+Alt+G
constexpr UINT kHotkeyOne = 8;        // Ctrl+Alt+W
// Ctrl+Alt+O: this window stays on screen through Ctrl+Alt+A and Ctrl+Alt+W.
constexpr UINT kHotkeyNoHide = 9;
// Ctrl+Alt+H / Ctrl+Alt+V: mirror the render on one axis; the input is mirrored to match.
constexpr UINT kHotkeyFlipH = 23;
constexpr UINT kHotkeyFlipV = 24;
constexpr UINT kHotkeyPass = 26;  // Ctrl+Alt+F: gives the mouse back, opacity untouched
constexpr UINT kHotkeyAlphaUp = 27;    // Ctrl+Alt++: five points more opaque
constexpr UINT kHotkeyAlphaDown = 28;  // Ctrl+Alt+-: five points more transparent
// No chord of its own: the forward button of the mouse is what sends it.
constexpr UINT kHotkeyForward = 20;
// What the hook -- and the close path -- posts to the window: wparam is one of the ids above.
constexpr UINT kHotkeyMessage = WM_APP + 1;
// CTRL+ALT+C is app-wide, so the instance that owns it posts one of these to every copy instead of
// toggling each window on its own: all of them follow the same command on the same press.
constexpr UINT kCommandHideAll = 10;
constexpr UINT kCommandShowAll = 11;
constexpr UINT kCommandSettings = 12;  // a switch changed in another copy
constexpr UINT_PTR kCornerTimer = 5;  // one-shot: one corner rebuild per frame while the slider moves
constexpr UINT kPickTimer = 8;         // keeps the pipette's bulb on the colour under the tip
constexpr UINT kCommandPick = 13;      // the eyedropper was clicked
constexpr UINT kCommandPickCancel = 14;  // ... or given up
constexpr UINT kCommandTrayTake = 15;    // the copy that held the icon is gone: take it over
constexpr UINT kCommandTrayTip = 16;     // a copy started or closed: the tooltip counts again
constexpr UINT kCommandHideOne = 17;     // Ctrl+Alt+W: hide this copy
constexpr UINT kCommandShowOne = 18;     // ... and bring it back
// This window moved to another container: the engine that has to be replaced is the one asking, so
// the teardown waits for the message loop instead of running inside the engine's own callback.
constexpr UINT kCommandContainer = 19;
// The listener found this window still unused: come forward with a fresh start page and the caret in
// the address field, which is what Ctrl+Alt+T gives when it has to open one.
constexpr UINT kCommandReused = 21;
// The press that starts a move or a resize is swallowed by the hook, so Windows never makes that
// window the foreground one; the gesture asks for it explicitly or the per-window chords use another copy.
constexpr UINT kCommandFocus = 29;
// The window hid itself on WM_CLOSE and asks the loop to take the engines down: closing them from
// inside WM_DESTROY is a synchronous, message-pumping call in a window that no longer exists.
constexpr UINT kCommandClosed = 22;
// Ctrl+Alt+Shift+0..9: freeze this window into shortcuts\<digit>.to. One id per digit, so the
// message loop can tell which one was pressed.
constexpr UINT kHotkeySaveShortcut = 30;
// Ctrl+Alt+L: this window joins or leaves the linked group Ctrl+Alt+G saves as one file.
constexpr UINT kHotkeyLink = 25;
// The saving window asks every peer for its state; the answer comes back as WM_COPYDATA, so no
// pointer crosses the process boundary.
constexpr UINT kAskLinkState = WM_APP + 6;
constexpr ULONG_PTR kLinkReplyTag = 0x544C4C52;  // 'TLLR'
// Asked with SendMessage by the copy that owns the chord: the answer is the flag above.
constexpr UINT kAskHiddenByW = WM_APP + 3;
// Asked by the listener before Ctrl+Alt+T opens anything: does this window still have nothing but its
// empty start page? The one that says yes is reused instead of opening another window just like it.
constexpr UINT kAskPristine = WM_APP + 4;
// Asked with SendMessage by the copy that owns Ctrl+Alt+A: may this window be hidden? A No ocultable
// window must not hold the chord in its hide direction, or the copies it did hide never come back.
constexpr UINT kAskNoHide = WM_APP + 5;
// The icon answers on its own message, away from the chords' kHotkeyMessage.
constexpr UINT kTrayMessage = WM_APP + 2;
constexpr UINT kTrayId = 1;  // one icon per window handle, and this app has one


// The switches are kept in a file next to the exe so every copy starts with the same answers.
constexpr wchar_t kSettingsFile[] = L"tinybrowser.ini";
// The containers are the one thing here that is not a switch: the list names data that lives in the
// user's folder, so it lives there too, beside the profiles it describes.
constexpr wchar_t kContainersFile[] = L"containers.ini";
// The ten snapshots the number chords keep, in a folder of their own beside containers.ini.
constexpr wchar_t kShortcutsFolder[] = L"shortcuts";
// Every .to in here opens when the user logs in: the folder is the list, and the listener opens it.
constexpr wchar_t kStartupFolder[] = L"startup";
constexpr wchar_t kSettingsSection[] = L"options";
// The containers the machine has opened, one key each, in the order the menu shows them. The profile
// itself lives in its folder; this section is only the menu, because WebView2 cannot list profiles.
constexpr wchar_t kContainersSection[] = L"containers";

constexpr wchar_t kTitle[] = L"tinybrowser";
constexpr wchar_t kWindowClass[] = L"TinyBrowserWindow";
constexpr int kIconId = 1;  // resource id of the donut in tinybrowser.rc
constexpr wchar_t kSearchPrefix[] = L"https://www.google.com/search?q=";
constexpr wchar_t kRuntimeUrl[] = L"https://go.microsoft.com/fwlink/p/?LinkId=2124703";
constexpr wchar_t kBootstrapperName[] = L"MicrosoftEdgeWebview2Setup.exe";

extern HWND g_window;
// The halo's own window: an invisible surface that covers the outside band and answers the cursor.
// It is owned by g_window, so it follows the window's z-order and goes away with it.
extern HWND g_haloWindow;
extern HWND g_stripWindow;  // the floating strip is this window's own surface, declared for the hooks
extern bool g_picking;
// The colours this window is keying, in the order they were picked. An empty list is the plain
// window; picking a colour that is already here takes it out, so one can go without clearing the rest.
extern std::vector<COLORREF> g_keyColours;
// The page and zoom the next engine has to reopen with: another container closes and creates the
// engine, and the window keeps its size and its zoom.
extern std::wstring g_pendingTarget;
extern bool g_pendingSet;
extern double g_restoreZoom;
extern double g_pageZoom;  // the factor the engine already has; 0 means "unknown"
extern bool g_restoreZoomSet;  // a .to or a container left a zoom to put back
extern bool g_restoreZoomFromState;  // ... and it is a .to's zoom, not a container switch's
extern bool g_stateZoomOnce;  // the .to's zoom applies to its own document only
// Each colour costs a handful of filter primitives and the script travels to the page as one string:
// past this many the filter stops being cheap, and a page never needs more.
constexpr size_t kKeyColourMax = 12;
extern HCURSOR g_pickCursor;
extern COLORREF g_pickPreview;
extern POINT g_pickAt;
extern bool g_blockOverlap;
extern bool g_pushOthers;
// Option: the window lives in the notification area instead of the taskbar. One icon answers for the
// whole app -- the copy that owns Ctrl+Alt+A holds it -- because the taskbar grouped the copies into
// a single button and one icon per window would be worse than the button it replaces.
extern bool g_trayOnly;
// Per window, and on by default: pinned means it stays over every other window, which is what tiny
// has always done. Unpinned it behaves like any window -- it can be covered. It is not an app option:
// each window has its own answer, and a .to carries it.
extern bool g_pinned;
// Per window, like the pin: 0 leaves the rectangle, 1 to 256 is the corner size in layout pixels
// (clamped to half the shorter side), and nothing here depends on the window's size. It is not an
// app option and nothing is written to the options file; a .to carries it.
extern int g_cornerRadius;
// Per window, like the pin and the corners: a window that no chord may hide. It is not an app option
// and nothing is written to the options file; a .to carries it, and Ctrl+Alt+O flips it.
extern bool g_noHide;
// Per window, like the pin: how opaque the whole composition tree is (20-100), and whether the mouse
// passes through to whatever is behind. Neither is an app option and neither touches the page's
// colour filter, which is what lets a keyed window still change its opacity; a .to carries both.
extern int g_alpha;
extern bool g_pass;
// A peek is a window born to be dismissed: it closes when it loses focus unless the user keeps it
// with the page's Quedar button. It is not an app option; --peek is how a window is born that way.
extern bool g_peek;
// A peek only closes after it has really held the foreground once: the inactive message that
// arriving on screen produces is not the user walking away.
extern bool g_peekWasActive;
// Option: the floating strip stays where it is after one of its buttons is pressed. On by default;
// with it off the strip goes away on every press, as it did first.
extern bool g_stripStays;
// Option: the strip's X closes the window instead of only the strip. The start window's X always
// closes that window: it has no page underneath and is the bar itself.
extern bool g_stripCloseWindow;
extern bool g_trayIconAdded;
extern HICON g_trayIcon;
extern UINT g_taskbarCreated;
extern bool g_heldTrayIcon;
// How far around the picked colour the key still reaches, in 8-bit levels per channel. 0 keys only
// the exact value; the eyedropper reads a screen pixel that may differ by a level or two from what
// the page painted, so some margin is what makes it usable at all.
extern int g_keyRange;
constexpr int kKeyRangeMax = 40;
// The margin a .to brought with it belongs to that snapshot, not to the app: it stays in this window
// and never reaches the options file the other copies read. Moving the slider is what makes the
// margin the shared one again.
extern bool g_keyRangeLocal;
extern HHOOK g_keyboardHook;
extern HHOOK g_mouseHook;
// The bar is topmost too, and the window being activated sits at the top of that band: a click
// on the bar brings it over this window, and this hook is what puts the window back on top.
extern HWINEVENTHOOK g_foregroundHook;
extern HWINEVENTHOOK g_minimizeHook;
extern HWINEVENTHOOK g_dialogHook;
extern int g_topmostRetries;
// Composition hosting: the engine draws into this visual tree instead of a child HWND.
// It is the only mode where a page can have per-pixel alpha, which is what lets a colour be made
// transparent to the desktop. The price is that pointer input has to be forwarded by hand.
// The tree is the modern compositor (Windows.UI.Composition), not DirectComposition: only a
// CompositionGeometricClip can carry the superellipse, and its clip lives in the compositor, so the
// page's zoom never changes the window's curvature. The floating strip keeps its own DComp tree.
extern ComPtr<ICoreWebView2CompositionController> g_composition;
struct WinComposition {
  winrt::Windows::System::DispatcherQueueController dispatcher{nullptr};
  wuc::Compositor compositor{nullptr};
  wuc::ContainerVisual root{nullptr};
  wuc::ContainerVisual webView{nullptr};
  // The block a window paints from its first frame, before the engine has a document to draw in.
  // It covers the window until the first page finishes, so a window being born never opens as a
  // hole on the desktop.
  wuc::ContainerVisual skeleton{nullptr};
  wuc::SpriteVisual skeletonBase{nullptr};
  wuc::SpriteVisual skeletonCard{nullptr};
  float skeletonWidth = -1.0f;  // last size the two clips were built for
  float skeletonHeight = -1.0f;
  // The blue ring around a window in a linked group: a blue sprite clipped to the band between the
  // window's outline and the same outline two pixels in. Hidden by opacity, like the skeleton.
  wuc::SpriteVisual linkRing{nullptr};
  wuc::CompositionGeometricClip linkClip{nullptr};
  float linkWidth = -1.0f;
  float linkHeight = -1.0f;
  float linkRadius = -1.0f;
  float clipWidth = -1.0f;  // last size and radius the window clip was built for
  float clipHeight = -1.0f;
  float clipRadius = -1.0f;
  wuc::CompositionGeometricClip clip{nullptr};
  wuc::CompositionPathGeometry pathGeometry{nullptr};
  winrt::com_ptr<ID2D1Factory> d2dFactory;
  ComPtr<abi::Desktop::IDesktopWindowTarget> target;
};
extern WinComposition g_wincomp;
// The last client rectangle handed to the engine. Re-sending it on every show made showing ten
// windows crawl: each put_Bounds re-lays out the page under the composition tree. Only a real size
// change (WM_SIZE) or a new engine needs it.
extern RECT g_engineBounds;
extern bool g_engineBoundsValid;
// The screen origin last sent to the engine for its own popups (the link status bubble, dropdowns):
// composition hosting gives the engine no child window to read it from.
extern POINT g_parentOrigin;
extern bool g_parentOriginValid;
extern HCURSOR g_pageCursor;
extern ComPtr<ICoreWebView2Controller> g_controller;
extern ComPtr<ICoreWebView2> g_webview;
// The block a window paints while its first page loads: it lives in the compositor tree, so it
// covers the frame before the engine exists and steps aside when that page finishes.
extern bool g_startSkeletonShown;
// One browser process serves both engines: the window's and the strip's. The environment is kept
// from the first creation and reused, instead of starting a second one on the same profile.
extern ComPtr<ICoreWebView2Environment> g_environment;
// The profile this window's engine runs in, empty for the Default one. A container is a profile
// inside the same data folder -- cookies, storage, cache and history apart -- and not a second
// browser process. The name is also the profile's folder, so it carries only what a file name takes:
// see SanitiseContainerName.
extern std::wstring g_container;
// Kept until the create call that asked for it has returned: the engine reads the options after the
// handler ends, and the next engine replaces it.
extern ComPtr<ICoreWebView2ControllerOptions> g_controllerOptions;
// Resizing and moving the window are driven from HERE, never from the page. The resize lives in a
// narrow band OUTSIDE the visible shape, so the page keeps every click on its own edge and its
// scrollbar; a low level mouse hook is what sees those points before the window underneath, and the
// page is left with nothing to do about window geometry.
extern std::wstring g_url;
// How many documents this window has really put on screen. The engine's own "can go back" is true as
// soon as a page touches its history while it loads -- WhatsApp Web does -- and going back there is a
// step into the same page, not to anywhere the user has been. From the second document on, going back
// always means a page that was really there.
extern int g_documents;
extern std::wstring g_startTarget;
extern int g_slotIndex;
extern RECT g_placedRect;
extern bool g_hasPlacedRect;
// Ctrl+Alt+L: this window joins the group that Ctrl+Alt+G saves as one .to. The stamp is the link
// time, so the slots come out in the order the user linked them; the group itself is not persisted.
extern bool g_linked;
extern ULONGLONG g_linkStamp;
// A save in progress asks every peer for its state; the answers land here, with the stamp that
// orders them the way the windows were linked.
extern std::vector<std::pair<ULONGLONG, std::wstring>> g_linkReplies;
// Every peer that answered the ask, linked or not: an unlinked copy answers "0" and counts too,
// otherwise the asker keeps waiting for a reply that already arrived.
extern int g_linkReplyCount;
extern bool g_collectingLinks;
extern wchar_t g_resizeEdge[3];
extern POINT g_lastMove;
                               // window held back by a neighbour never stores up distance
extern bool g_dragActive;
extern bool g_dragMoves;
// A real Ctrl+click landed on this window, and the page has not answered yet. The engine turns that
// gesture into NewWindowRequested; the flag is what tells a link the user asked for from a page
// calling window.open on its own, and it is spent on the first answer.
extern bool g_ctrlClickArmed;
extern bool g_ctrlClickPeek;
extern ULONGLONG g_ctrlClickTick;
constexpr ULONGLONG kCtrlClickWindow = 1500;  // milliseconds between the press and its answer
extern bool g_showingBar;
extern bool g_barReady;
extern bool g_setupPanel;
extern bool g_settingsPanel;
extern bool g_commandsPanel;
// Which panel is open OVER the page, if any: options, setup or commands. Empty when none. A panel
// lives in the page itself, so opening one does not navigate, and closing it leaves the page exactly
// as it was -- same scroll, same state, no reload.
extern std::wstring g_pagePanel;
// Ctrl+Alt+W hid this copy, so the next press brings it back instead of hiding another one. Each
// copy keeps its own answer and the chord owner asks for it; nothing is shared between processes.
extern bool g_hiddenByW;
extern bool g_suspended;
// This window is on its way out. From the press that closes it until the process ends nothing else is
// obeyed: Close() pumps the message queue, so a command dispatched in the middle of the teardown would
// re-enter a window that is being taken apart.
extern bool g_closing;
extern int g_widestSeen;
extern double g_bodyFont;
// Zoom a .to brought in. While it is set the fit keeps its hands off the page: a window restored
// from a snapshot has to keep the zoom it was saved with, not the one its width would imply.
extern int g_stateZoom;
// The render is mirrored on these axes; the input is mirrored in SendMouseTo, so the page behaves
// exactly where it is seen. Both are per-window and travel in the .to.
extern bool g_flipH;
extern bool g_flipV;
// Whether the visual currently carries a mirror. Touching TransformMatrix on the WebView2 root when
// there is nothing to mirror stalls the UI thread, so an unflipped window never sets it.
extern bool g_flipApplied;

void ResetFit();  // defined next to the fit helpers below

// Commands the bar page sends over chrome.webview.postMessage:
// 'G'+url navigate, 'B' back, 'F' forward, 'R' reload, 'X' close, 'S' show the bar,
// 'M'+dx+','+dy move the window by that many pixels (dragging).
struct SetupInfo {
  bool installed = false;
  std::wstring action;  // the word on the button: install, update, reinstall or replace
  std::wstring note;    // the versions behind that word
};
struct TinyState {
  std::wstring url;
  RECT rect = {};
  bool hasRect = false;
  std::vector<COLORREF> keyColours;
  int keyRange = -1;  // -1: the file carries none, so the option stays as it is
  int zoom = 0;       // thousandths of the factor, 0 when none was saved
  int pinned = -1;    // 0 or 1; -1 when the file is older and says nothing, so it stays pinned
  int radius = -1;    // 0-100; -1 when the file is older and says nothing, so the window stays square
  // 0 or 1; -1 when the file is older and says nothing, so the window keeps whatever it answers.
  int noHide = -1;
  int alpha = -1;  // 20-100; -1 when the file is older and says nothing, so the fade stays as it is
  int pass = -1;   // 0 or 1; -1 when the file is older, so the mouse stays as it is
  int flip = 0;      // bits: 1 horizontal, 2 vertical; older files open unflipped
  std::wstring container;  // empty in the Default profile, and in every file older than containers
};
struct Spot {
  RECT rect;
  int points;
  long long distance;  // squared gap to the window being duplicated, 0 when touching it
  long long balance;   // how far the group would be from a whole rectangle of windows
  long long growth;    // how much area the group would gain
  int side;            // 0 right, 1 down, 2 left, 3 up
};
struct EscapeChoice {
  bool horizontal;
  bool forward;  // right or down
  int travel;
};
struct HotkeyChord {
  UINT key;
  UINT id;
};
enum TrayMenu : UINT {
  kTrayMenuToggle = 1,
  kTrayMenuNew = 2,
  kTrayMenuQuit = 3,
};

constexpr int kCornerMax = 256;
constexpr double kCornerExponent = 5.0;
constexpr int kMaxInstances = 64;
constexpr int kHotkeyCount = 13;
constexpr int kHalo = 4;
constexpr int kHaloInner = 1;
constexpr int kCornerGrab = 30;
constexpr double kAxisNormal = 0.4142135623730950;
constexpr int kWindowMargin = 2;
constexpr int kWindowGap = kWindowMargin * 2;
constexpr wchar_t kStateHeader[] = L"tiny";
constexpr wchar_t kSlotSectionFormat[] = L"slot%d";
constexpr int kMaxSlots = 16;
constexpr wchar_t kStateFileExtension[] = L".to";
constexpr wchar_t kStateProgId[] = L"TinyBrowser.to";
constexpr wchar_t kLegacyStateProgId[] = L"tinybrowser.to";
constexpr int kSides = 4;
constexpr wchar_t kStripClass[] = L"TinyBrowserStrip";
constexpr int kStripButton = 18;
constexpr int kStripGapPx = 2;
constexpr int kStripPadding = 3;
constexpr int kStripBorder = 1;
constexpr int kStripUrl = 94;
constexpr int kStripHeight = kStripButton + 2 * kStripPadding + 2 * kStripBorder;
constexpr int kStripGap = 4;   // air between the strip and the window it belongs to
constexpr int kStripSide = 4;  // how much narrower than the window it is, at most, on each side
constexpr UINT kHotkeyKeyS = L'S';
constexpr UINT kHotkeyKeyX = L'X';
constexpr UINT kHotkeyKeyD = L'D';
constexpr UINT kHotkeyKeyZ = L'Z';
constexpr UINT kHotkeyKeyC = L'C';
constexpr UINT kHotkeyKeyA = L'A';
constexpr UINT kHotkeyKeyG = L'G';
constexpr UINT kHotkeyKeyW = L'W';
constexpr UINT kHotkeyKeyO = L'O';
constexpr UINT kHotkeyKeyH = L'H';
constexpr UINT kHotkeyKeyV = L'V';
constexpr UINT kHotkeyKeyL = L'L';
constexpr UINT kHotkeyKeyF = L'F';
constexpr HotkeyChord kHotkeys[] = {
    {kHotkeyKeyS, kHotkeyBar},
    {kHotkeyKeyX, kHotkeyQuit},
    {kHotkeyKeyD, kHotkeyDuplicate},
    {kHotkeyKeyZ, kHotkeyBack},
    {kHotkeyKeyC, kHotkeyPick},
    {kHotkeyKeyA, kHotkeyHide},
    {kHotkeyKeyG, kHotkeyState},
    {kHotkeyKeyW, kHotkeyOne},
    {kHotkeyKeyO, kHotkeyNoHide},
    {kHotkeyKeyH, kHotkeyFlipH},
    {kHotkeyKeyV, kHotkeyFlipV},
    {kHotkeyKeyL, kHotkeyLink},
    {kHotkeyKeyF, kHotkeyPass},
};

extern HANDLE g_chordOwner;
extern std::vector<HWND> g_instances;
extern bool g_ctrlDown;
extern bool g_altDown;
extern bool g_shiftDown;
extern bool g_hotkeyDown[kHotkeyCount];
extern bool g_shortcutDown[10];
extern std::wstring g_stateFolder;
extern HWND g_stripWindow;

// ---- function prototypes (one real TU per module) ----
bool HideInstance(bool force = false);
void SetPageZoomControl(bool enabled);
constexpr wchar_t kBarTemplate[] = LR"HTML(<!doctype html>
<html><head><meta charset="utf-8"><style>
  :root{color-scheme:dark}
  *{box-sizing:border-box;margin:0;padding:0;font-family:"Segoe UI",sans-serif}
  html,body{height:100%;background:#0f141b;color:#d7e1ea;overflow:hidden}
  body{display:flex;flex-direction:column;gap:3px;padding:3px;user-select:none;cursor:default}
  .row{display:flex;gap:3px;align-items:center}
  #url{flex:1;min-width:0;height:20px;padding:0 4px;font-size:11px;color:#eaf2f8;background:#060a0f;border:1px solid #2b3644;border-radius:4px}
  #url:focus{outline:none;border-color:#4a90c2}
  button{flex:0 0 20px;height:20px;font-size:11px;line-height:1;cursor:pointer;color:#9db2c6;background:#1a2330;border:1px solid #2b3644;border-radius:4px}
  button:hover{color:#fff;background:#253141}
  #go{display:inline-flex;align-items:center;justify-content:center}
  button:disabled{color:#46586a;background:#141c26;border-color:#1e2833;cursor:default}
  button:disabled:hover{color:#46586a;background:#141c26}
  kbd{color:#9db2c6;background:#1a2330;border-radius:3px;padding:0 3px;font:inherit}
  #brand{position:absolute;right:5px;bottom:4px;font-size:9px;letter-spacing:.3px;color:#33455a;
    white-space:nowrap}
  #brand .dot{display:inline-block;width:6px;height:6px;border-radius:50%;margin-right:3px;
    vertical-align:1px}
  #commands{position:absolute;left:3px;right:3px;top:3px;bottom:3px;z-index:5;padding:4px 6px;
    background:#0c1219;border:1px solid #2b3644;border-radius:4px;font-size:10px;line-height:1.25;
    color:#9db2c6;overflow:auto}
  #commands[hidden]{display:none}
  #commands .k{display:inline-block;min-width:58px;color:#7fb3d5}
  #closepanel{font-size:9px;color:#5b6b7d;margin-top:1px}
  #options{display:inline-flex;align-items:center;justify-content:center}
  #settings{position:absolute;left:3px;right:3px;top:3px;bottom:3px;z-index:6;padding:2px 5px;
    background:#0c1219;border:1px solid #2b3644;border-radius:4px;font-size:10px;line-height:1;
    color:#9db2c6;overflow:auto}
  #settings[hidden]{display:none}
  #settings .title{display:flex;align-items:center;gap:4px;color:#7fb3d5;margin-bottom:1px}
  #settings select{flex:0 1 auto;min-width:0;max-width:78px;height:13px;font:inherit;
    font-size:9px;color:#eaf2f8;background:#060a0f;border:1px solid #2b3644;border-radius:3px;
    cursor:pointer}
  #settings select:focus{outline:none;border-color:#4a90c2}
  #settings #containernew{flex:1 1 auto;min-width:0;height:13px;padding:0 3px;font:inherit;
    font-size:9px;color:#eaf2f8;background:#060a0f;border:1px solid #4a90c2;border-radius:3px}
  #settings #containernew:focus{outline:none}
  #settings label{display:flex;align-items:center;gap:4px;margin:0;cursor:pointer}
  #settings input[type=checkbox]{flex:0 0 auto;width:11px;height:11px;margin:0;
    accent-color:#4a90c2;cursor:pointer}
  #settings input[type=checkbox]:disabled{cursor:default}
  #settings .range{display:flex;align-items:center;justify-content:space-between;cursor:default}
  #settings input[type=range]{display:block;width:100%;height:10px;margin:0;padding:0;
    -webkit-appearance:none;appearance:none;background:transparent;cursor:pointer}
  #settings input[type=range]::-webkit-slider-runnable-track{height:4px;border-radius:2px;
    background:#2b3644}
  #settings input[type=range]::-webkit-slider-thumb{-webkit-appearance:none;appearance:none;
    width:9px;height:9px;margin-top:-2.5px;border-radius:50%;background:#4a90c2}
  #settings .value{flex:0 0 20px;text-align:right;color:#7fb3d5}
  #settings .inline{cursor:default}
  #settings .inline input[type=range]{flex:1 1 auto;width:auto;min-width:0}
  #closepanel2{font-size:9px;color:#5b6b7d;margin-top:1px}
  #setup{position:absolute;left:3px;right:3px;top:3px;bottom:3px;z-index:7;padding:3px 5px;
    background:#0c1219;border:1px solid #2b3644;border-radius:4px;font-size:10px;line-height:1.1;
    color:#9db2c6;overflow:hidden}
  #setup[hidden]{display:none}
  #setup .title{color:#7fb3d5;margin-bottom:3px}
  #setup .actions{display:flex;gap:3px;margin-bottom:3px}
  #setup button{flex:none;width:100%;height:18px;margin-bottom:3px;font-size:10px}
  #setup .actions button{flex:1 1 0;width:auto;min-width:0;margin:0;padding:0 2px;overflow:hidden;
    white-space:nowrap;text-overflow:ellipsis}
  #setup label{display:flex;align-items:center;gap:4px;margin:0;cursor:pointer}
  #setup input[type=checkbox]{flex:0 0 auto;width:11px;height:11px;margin:0;
    accent-color:#4a90c2;cursor:pointer}
  #setup input[type=checkbox]:disabled{cursor:default}
  #setup .note{color:#5b6b7d;margin-top:3px;white-space:nowrap;overflow:hidden;
    text-overflow:ellipsis}
</style></head><body>
<div class="row"><input id="url" type="text" spellcheck="false" autocomplete="off" placeholder="url o busqueda" value="%URL%"><button id="go" title="Go"><svg width="12" height="12" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"><circle cx="6.8" cy="6.8" r="5"/><path d="M10.1 10.1 15 15"/></svg></button></div>
<div class="row"><button id="back" title="Back"%DISABLED%>&#8249;</button><button id="fwd" title="Forward"%DISABLED%>&#8250;</button><button id="setupbtn" title="Instalar tinybrowser"><svg width="12" height="12" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><path d="M8 2v6.5"/><path d="M5 5.8 8 8.8 11 5.8"/><path d="M2.5 11.5v2h11v-2"/></svg></button><button id="options" title="Opciones"><svg width="12" height="12" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"><path d="M2 4h12M2 8h12M2 12h12"/><path d="M6 2v4M10 6v4M5 10v4"/></svg></button><button id="help" title="Comandos y atajos">?</button><button id="close" title="Close (Ctrl+Alt+X)">&#10005;</button></div>
<div id="brand">%CONTAINER_BRAND%tinybrowser 2026</div>
<div id="commands"%COMMANDS_HIDDEN%>
<div><span class="k">Ctrl+Alt+S</span> barra</div>
<div><span class="k">Ctrl+Alt+D</span> duplicar</div>
<div><span class="k">Ctrl+Alt+G</span> guardar / cargar</div>
<div><span class="k">Ctrl+Alt+Z</span> atr&aacute;s</div>
<div><span class="k">Ctrl+Alt+A</span> ocultar</div>
<div><span class="k">Ctrl+Alt+W</span> ocultar una</div>
<div><span class="k">Ctrl+Alt+O</span> no ocultable</div>
<div><span class="k">Ctrl+Alt+C</span> gotero</div>
<div><span class="k">Ctrl+Alt+F</span> pasar el rat&oacute;n (switch)</div>
<div><span class="k">Ctrl+Alt++ / -</span> opacidad &plusmn;5</div>
<div><span class="k">Ctrl+Alt+X</span> cerrar</div>
<div><span class="k">Alt+arrastrar</span> mover</div>
<div id="closepanel">clic para cerrar</div>
</div>
)HTML" LR"HTML(
<div id="settings"%SETTINGS_HIDDEN%>
<div class="title">Contenedor<select id="container" title="Contenedor">%CONTAINER_OPTIONS%</select><input id="containernew" type="text" maxlength="24" spellcheck="false" autocomplete="off" placeholder="nombre" hidden></div>
<label class="inline" title="Solo esta ventana"><span>Esquinas</span><input type="range" id="corner" min="0" max="256" step="1" value="%CORNER_RADIUS%"><span class="value" id="cornervalue">%CORNER_RADIUS%</span></label>
<label title="Ctrl+Alt+A y Ctrl+Alt+W no la ocultan (Ctrl+Alt+O)"><input type="checkbox" id="nohide"%CHECKED_NOHIDE%><span>No ocultable</span></label>
<label><input type="checkbox" id="nooverlap"%CHECKED_OVERLAP%><span>No solapar ventanas</span></label>
<label><input type="checkbox" id="push"%CHECKED_PUSH%%PUSH_DISABLED%><span>Al arrastrar, empujar otras</span></label>
<label><input type="checkbox" id="trayonly"%CHECKED_TRAY%><span>Solo en notificaciones</span></label>
<label><input type="checkbox" id="stripstays"%CHECKED_STAYS%><span>La tira queda abierta</span></label>
<label><input type="checkbox" id="stripclose"%CHECKED_STRIPCLOSE%><span>La X de la tira cierra la ventana</span></label>
<label class="range"><span>Rango del color</span><span class="value" id="keyrangevalue">%KEY_RANGE%</span></label>
<input type="range" id="keyrange" min="0" max="40" step="1" value="%KEY_RANGE%">
</div>
<div id="setup"%SETUP_HIDDEN%>
<div class="title">Instalaci&oacute;n</div>
<div class="actions"><button id="setupaction" data-cmd="I">%SETUP_ACTION%</button><button id="setupremove" data-cmd="U"%SETUP_REMOVE_DISABLED% title="Desinstalar del equipo">Quitar</button></div>
<label><input type="checkbox" id="desktopicon"%DESKTOP_CHECKED%%DESKTOP_DISABLED%><span>Icono en el escritorio</span></label>
<div class="note">%SETUP_STATUS%</div>
</div>
)HTML" LR"HTML(
<script>
(function () {
  function send(message) { try { window.chrome.webview.postMessage(message); } catch (e) { } }
  function submit() {
    var value = document.getElementById("url").value.trim();
    if (value) { send("G" + value); }
  }
  document.getElementById("go").onclick = submit;
  document.getElementById("url").onkeydown = function (e) {
    if (e.key === "Enter") { e.preventDefault(); submit(); }
  };
  document.getElementById("back").onclick = function () { send("B"); };
  document.getElementById("fwd").onclick = function () { send("F"); };
  document.getElementById("close").onclick = function () { send("X"); };

  // Both panels cover the whole bar, so they fit at any window size, and only one is open at once.
  var commands = document.getElementById("commands");
  var settings = document.getElementById("settings");
  document.getElementById("help").onclick = function () {
    settings.hidden = true;
    setupPanel.hidden = true;
    commands.hidden = !commands.hidden;
  };
  commands.onclick = function () { commands.hidden = true; };
  document.getElementById("options").onclick = function () {
    commands.hidden = true;
    setupPanel.hidden = true;
    settings.hidden = !settings.hidden;
  };
  settings.onclick = function (e) {
    // Only the empty area closes it: a click on a switch or its label must reach the checkbox.
    if (e.target === settings) { settings.hidden = true; }
  };
  document.addEventListener("keydown", function (e) {
    if (e.key === "Escape") {
      commands.hidden = true;
      settings.hidden = true;
      setupPanel.hidden = true;
    }
  }, true);

  // The switches belong to the host: the page only reports the new value. Pushing needs the rule
  // above it to mean anything, so it stays disabled in its place while that one is off.
  var noOverlap = document.getElementById("nooverlap");
  var pushOthers = document.getElementById("push");
  noOverlap.onchange = function () {
    send("N" + (noOverlap.checked ? "1" : "0"));
    pushOthers.disabled = !noOverlap.checked;
  };
  pushOthers.onchange = function () { send("P" + (pushOthers.checked ? "1" : "0")); };
  var trayOnly = document.getElementById("trayonly");
  trayOnly.onchange = function () { send("Y" + (trayOnly.checked ? "1" : "0")); };
  var stripStays = document.getElementById("stripstays");
  stripStays.onchange = function () { send("Q" + (stripStays.checked ? "1" : "0")); };
  var stripClose = document.getElementById("stripclose");
  stripClose.onchange = function () { send("W" + (stripClose.checked ? "1" : "0")); };
  // The range only travels on release: dragging would otherwise rewrite the settings file and
  // re-filter every window on each pixel of the slider.
  var keyRange = document.getElementById("keyrange");
  var keyRangeValue = document.getElementById("keyrangevalue");
  keyRange.oninput = function () { keyRangeValue.textContent = keyRange.value; };
  keyRange.onchange = function () { send("T" + keyRange.value); };
  // The corners travel on every step: no file is written and the window only reshapes itself, so the
  // slider can be seen while it moves.
  var corner = document.getElementById("corner");
  var cornerValue = document.getElementById("cornervalue");
  corner.oninput = function () {
    cornerValue.textContent = corner.value;
    send("R" + corner.value);
  };
  // Per window, like the corners: Ctrl+Alt+O does the same from anywhere.
  var noHide = document.getElementById("nohide");
  noHide.onchange = function () { send("O" + (noHide.checked ? "1" : "0")); };

  // The container menu is the list the host keeps in the options file; a name that is not there yet
  // is typed on the same line, so the panel never grows and no dialog is needed.
  var container = document.getElementById("container");
  var containerNew = document.getElementById("containernew");
  function leaveNewName() {
    containerNew.hidden = true;
    container.hidden = false;
    containerNew.value = "";
  }
  container.onchange = function () {
    if (container.value !== "*") { send("V" + container.value); return; }
    container.hidden = true;
    containerNew.hidden = false;
    containerNew.focus();
  };
  containerNew.onkeydown = function (e) {
    if (e.key === "Enter") {
      e.preventDefault();
      var name = containerNew.value.trim();
      if (name) { send("V" + name); return; }
      leaveNewName();
    } else if (e.key === "Escape") {
      leaveNewName();
    }
  };
  containerNew.onblur = leaveNewName;

  // The setup panel: the host does the work (copy the exe, the PATH, the .to association) and rebuilds
  // the bar afterwards, so every label here shows the state the machine is really in.
  var setupPanel = document.getElementById("setup");
  document.getElementById("setupbtn").onclick = function () {
    commands.hidden = true;
    settings.hidden = true;
    setupPanel.hidden = !setupPanel.hidden;
  };
  setupPanel.onclick = function (e) {
    if (e.target === setupPanel) { setupPanel.hidden = true; }
  };
  var setupAction = document.getElementById("setupaction");
  setupAction.onclick = function () { send(setupAction.getAttribute("data-cmd")); };
  document.getElementById("setupremove").onclick = function () { send("U"); };
  document.getElementById("desktopicon").onchange = function () {
    send("K" + (this.checked ? "1" : "0"));
  };

  // The engine swallows mouse input before it reaches the host window, so dragging has to
  // start inside the page: the bar reports pixel deltas and the host moves itself. Anything that
  // is not a control or a panel is a handle, so the empty room of the line -- the brand, the gaps
  // between buttons -- moves the window, like the title bar of a normal window.
  function startDrag(element) {
    element.addEventListener("mousedown", function (e) {
      if (e.button !== 0) { return; }
      if (e.target && e.target.closest &&
          e.target.closest("button, input, select, label, a, #settings, #commands, #setup")) {
        return;
      }
      e.preventDefault();
      var lastX = e.screenX;
      var lastY = e.screenY;
      function move(ev) {
        send("M" + (ev.screenX - lastX) + "," + (ev.screenY - lastY));
        lastX = ev.screenX;
        lastY = ev.screenY;
      }
      function stop() {
        document.removeEventListener("mousemove", move, true);
        document.removeEventListener("mouseup", stop, true);
      }
      document.addEventListener("mousemove", move, true);
      document.addEventListener("mouseup", stop, true);
    });
  }
  startDrag(document.body);

  var input = document.getElementById("url");
  input.focus();
  input.select();
})();
</script></body></html>
)HTML";

// Document-start script for every page: keep the bar reachable and stop target=_blank from asking
// for a popup window the host does not have. Window geometry is the HOST's job, not the page's:
// resizing lives in the halo outside the page, so the page keeps its own mouse and its own cursor.
constexpr wchar_t kPageScript[] = LR"JS((function () {
  function post(message) {
    try { window.chrome.webview.postMessage(message); } catch (err) { }
  }
  document.addEventListener("click", function (e) {
    var link = e.target && e.target.closest ? e.target.closest("a") : null;
    // A plain click on target=_blank stays in this window. Ctrl+click is the peek and
    // Ctrl+Shift+click another tiny window, so the host's NewWindowRequested handler has to see
    // both: rewriting the target here would turn them into an ordinary navigation.
    if (link && !e.ctrlKey && (link.target || "").toLowerCase() === "_blank") {
      link.target = "_self";
    }
  }, true);
  document.addEventListener("keydown", function (e) {
    if (e.ctrlKey && e.altKey && (e.key === "s" || e.key === "S")) {
      e.preventDefault();
      post("S");
    }
  }, true);
)JS" LR"JS(
  // The compositor clips the window's outline; the page only keeps the base colour and the edge
  // scrollbar. The base is needed because a page with no background of its own must not show the
  // desktop through its content, and the scrollbar would be cut by the corner curve.
  var cornerBack = null;
  function cornerBackdrop() {
    var html = document.documentElement, body = document.body;
    if (!body || cornerBack) { return; }
    function clear(c) { return !c || c === "transparent" || /rgba\(0, 0, 0, 0\)/.test(c); }
    var hs = window.getComputedStyle(html), bs = window.getComputedStyle(body);
    var source = (!clear(hs.backgroundColor) || hs.backgroundImage !== "none") ? hs : bs;
    var painted = !clear(source.backgroundColor) || source.backgroundImage !== "none";
    var back = document.createElement("div");
    back.id = "tiny-corner-backdrop";
    var css = "position:fixed;left:0;top:0;right:0;bottom:0;z-index:-1;pointer-events:none;" +
              "background-color:" + (clear(source.backgroundColor) ? "transparent" : source.backgroundColor) + ";";
    if (source.backgroundImage !== "none") {
      css += "background-image:" + source.backgroundImage + ";background-size:" + source.backgroundSize +
             ";background-position:" + source.backgroundPosition +
             ";background-repeat:" + source.backgroundRepeat + ";background-attachment:fixed;";
    }
    if (!painted) { css += "background-color:#0f141b;"; }  // what the engine used to paint behind
    back.style.cssText = css;
    body.insertBefore(back, body.firstChild);  // inside body: the colour key style clears it too
    html.style.background = "none";
    body.style.background = "none";
    cornerBack = back;
  }
  var cornerStyle = null;
  function cornerScrollbar(on) {
    if (on) {
      if (!cornerStyle) {
        cornerStyle = document.createElement("style");
        cornerStyle.id = "tiny-corner-scroll";
      }
      if (!cornerStyle.isConnected) { document.documentElement.appendChild(cornerStyle); }
      var css = "html{scrollbar-width:none !important}" +
                "html::-webkit-scrollbar,html ::-webkit-scrollbar{width:0 !important;" +
                "height:0 !important;display:none !important}";
      if (cornerStyle.textContent !== css) { cornerStyle.textContent = css; }
    } else if (cornerStyle) {
      cornerStyle.remove();
    }
  }
  window.__tinybrowserCorner = function (radius) {
    cornerScrollbar((radius || 0) > 0);
    cornerBackdrop();
  };
  // The page reports its content width to the host; the host zooms to fit. A ResizeObserver on
  // the root and the body is the event: the old 250/1200 ms passes measured every element three
  // times in a row.
  var fitPending = false;
  function postFit() {
    if (fitPending) { return; }
    fitPending = true;
    requestAnimationFrame(function () {
      fitPending = false;
      var d = document.documentElement, b = document.body;
      var w = Math.max(d ? d.scrollWidth : 0, b ? b.scrollWidth : 0);
      if (w <= 0) { return; }
      var f = b ? Math.round((parseFloat(getComputedStyle(b).fontSize) || 0) * 100) : 0;
      post("fit:" + w + "," + f);
    });
  }
  if (window.ResizeObserver) {
    var fitObserver = new ResizeObserver(postFit);
    if (document.documentElement) { fitObserver.observe(document.documentElement); }
    document.addEventListener("DOMContentLoaded", function () {
      if (document.body) { fitObserver.observe(document.body); }
      postFit();
    });
    postFit();
  } else {
    document.addEventListener("DOMContentLoaded", postFit);
  }
  document.addEventListener("keydown", function (e) {
    if (e.key === "Escape" || e.keyCode === 27) {
      try { window.chrome.webview.postMessage("peek:close"); } catch (e) {}
    }
  }, true);
  document.addEventListener("DOMContentLoaded", cornerBackdrop);
})();)JS";



std::wstring Trim(const std::wstring& text);
bool StartsWith(const std::wstring& text, const std::wstring& prefix);
bool IsWebAddress(const wchar_t* text);
std::wstring EncodeQuery(const std::wstring& text);
std::wstring Normalize(const std::wstring& raw);
std::wstring EscapeAttribute(const std::wstring& text);
std::wstring UserDataFolder();
void ReplaceToken(std::wstring* html, const wchar_t* token, const wchar_t* value);
void ReplaceToken(std::wstring* html, const wchar_t* token, const std::wstring& value);
int CornerRadiusPx();
int CornerRadiusPx(UINT dpi);
int VisibleCornerRadiusPx();
int VisibleCornerRadiusPx(UINT dpi);
void SuperellipseUnit(double angle, double* x, double* y);
void ApplyPageCorner();
void UpdateBarScript(bool openSetup, bool openSettings, bool openCommands);
void ShowBar();
void Navigate(const std::wstring& target);
void RunInPage(const wchar_t* script);
void StepHistory(bool forward);
HCURSOR CreatePickCursor(COLORREF preview, bool hasPreview);
COLORREF ScreenPixel(POINT point);
void RefreshPickPreview(POINT point);
void SetEngineBackground(bool transparent);
std::wstring BuildColourKeyScript();
void RunColourKey();
void ClearColourKey();
void ApplyColourKey(COLORREF colour);
void StopPicking();
void TogglePicking();
void ShowInstance(bool focus);
void BeginClose();
void HandleHotkey(UINT id, LPARAM data);
bool WeOwnTheChord();
void CollectInstances();
bool InstanceMayHide(HWND peer);
bool AnyHideableInstanceVisible();
void ToggleAllInstances();
void ToggleOneInstance();
void SettingsPath(wchar_t* path);
void LoadSettings();
void SaveSettings();
std::wstring SanitiseContainerName(const std::wstring& text);
bool SameContainer(const std::wstring& left, const std::wstring& right);
std::wstring ContainersPath();
std::wstring ShortcutPath(int number, bool createFolder);
std::wstring StartupFolder(bool createFolder);
void AddContainersOnDisk(std::vector<std::wstring>* names);
void CreateContainersFile(const std::wstring& path);
void MigrateContainersOnce();
const std::vector<std::wstring>& ReadContainers();
void RememberContainer(const std::wstring& name);
COLORREF ContainerColour(const std::wstring& name);
std::wstring ContainerOptions();
std::wstring ContainerBrand();
void ShareSettings();
void SetBlockOverlap(bool on);
void SetPushOthers(bool on);
void SetStripStays(bool on);
void SetStripCloseWindow(bool on);
void SetKeyRange(int value);
void UseStateKeyRange(int value);
void FillTrayTip(wchar_t* tip, size_t length);
void UpdateTrayTip();
void RefreshTrayCountEverywhere();
void AddTrayIcon();
bool RemoveTrayIcon();
void LaunchNewWindow();
std::wstring ClipboardText();
void LaunchPeek(const std::wstring& text);
void LaunchStateSlot(const std::wstring& path, int slot);
void CloseEveryInstance();
void ShowTrayMenu();
void OnTrayMessage(LPARAM lparam);
void ApplyTrayMode();
void SetTrayOnly(bool on);
void SeedHotkeyState();
bool HotkeyChordPressed(UINT key);
bool HotkeysApplyHere();
bool BarIsAbove();
void KeepOverBar();
bool BringsTheBarForward(const wchar_t* name);
void CALLBACK OnForegroundChanged(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child, DWORD, DWORD);
void CALLBACK OnMinimizeStart(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child, DWORD, DWORD);
void CALLBACK OnOwnWindowEvent(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child, DWORD, DWORD);
LRESULT CALLBACK LowLevelKeyboard(int code, WPARAM wparam, LPARAM lparam);
bool CornerCentre(int x, int y, int width, int height, int radius, int* centreX, int* centreY);
HWND TopWindowAt(POINT point);
bool InsideWindow(POINT point);
double CornerDistance(int x, int y, int centreX, int centreY, int radius, bool* inside);
int CornerNormalEdges(int dx, int dy, int radius);
int CornerStraightEdges(int x, int y, int width, int height);
int StraightCornerSide(int x, int y, int width, int height, bool vertical);
int HaloEdgesAt(POINT point);
bool WindowIsAbove(HWND a, HWND b);
int RectDistance(HWND window, POINT point);
bool HaloOwnedHere(POINT point);
void EdgeChars(int edges);
int ScaleForDpi(int value, UINT dpi);
int UnscaleForDpi(int value, UINT dpi);
UINT WindowDpi(HWND window);
void DesktopBounds(RECT* desktop);
bool Overlaps(const RECT& a, const RECT& b);
bool SameRect(const RECT& a, const RECT& b);
bool InsideDesktop(const RECT& rect);
void SnapshotNeighbours();
RECT ConstrainMove(const RECT& from, const RECT& to);
RECT ConstrainResize(const RECT& from, const RECT& to);
EscapeChoice ChooseEscape(const RECT& rect, const RECT& mover, int forcedAxis);
RECT AfterEscape(const RECT& rect, const EscapeChoice& escape);
bool PushNeighbours(const RECT& target);
RECT StepMove(const RECT& from, const RECT& to);
RECT StepResize(const RECT& from, const RECT& to);
void ClampToDesktop(int* left, int* top, int* right, int* bottom);
void ResizeTo(POINT point);
void MoveTo(POINT point);
LRESULT CALLBACK LowLevelMouse(int code, WPARAM wparam, LPARAM lparam);
void MoveBy(long dx, long dy);
void RefreshPanelOrBar(const wchar_t* which);
void OnBarCommand(const std::wstring& message);
void ApplyZoomFactor(double zoom);
void ApplyFitZoom();
void FitPageWidth();
void FitToWidth(int width, int fontHundredths);
void SetHaloCursor(int edges);
std::vector<POINT> VisibleShapePoints(int left, int top, int width, int height, int radius);
std::vector<POINT> OffsetShape(const std::vector<POINT>& points, int offset);
LRESULT CALLBACK HaloProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
void UpdateHaloOverlay();
void ResetFit();
void StartFit();
void DefaultPlacement(int width, int height, int* x, int* y);
void ResizeIfCanonical(int layoutWidth, int layoutHeight);
void FitAndPlace();
bool IsStatePath(const std::wstring& text);
RECT KeepOnDesktop(const RECT& wanted);
void ParseColourList(const wchar_t* text, std::vector<COLORREF>* colours);
bool ReadStateSection(const std::wstring& path, const wchar_t* section, TinyState* state);
bool ReadStates(const std::wstring& path, std::vector<TinyState>* states);
std::wstring StateFields(const TinyState& state);
bool WriteStateBodies(const std::wstring& path, const std::vector<std::wstring>& bodies);
bool WriteState(const std::wstring& path, const TinyState& state);
void RememberStateFolder(const std::wstring& path);
std::wstring NameFromUrl(const std::wstring& url);
bool AskStateToSave(wchar_t* path, DWORD size, const std::wstring& suggested, const std::wstring& folder);
bool AskStateToOpen(wchar_t* path, DWORD size, const std::wstring& folder);
std::wstring CurrentExe();
std::wstring InstallFolder();
std::wstring InstalledExe();
bool FileExists(const std::wstring& path);
bool IsInstalled();
void OpenShortcut(int number);
std::wstring AssociationExe();
bool FileVersionOf(const std::wstring& path, DWORDLONG* packed, std::wstring* text);
DWORDLONG CurrentVersionPacked();
SetupInfo DescribeSetup();
std::wstring DesktopShortcutPath();
bool SamePath(const std::wstring& left, const std::wstring& right);
bool ReadUserPath(std::wstring* value, DWORD* type);
bool WriteUserPath(const std::wstring& value, DWORD type);
std::wstring RebuildPath(const std::wstring& path, const std::wstring& entry, bool add);
bool SetPathEntry(const std::wstring& entry, bool add);
bool CreateDesktopShortcut();
void RemoveDesktopShortcut();
bool ParkCopy(const std::wstring& path);
bool CopyIntoInstallFolder(DWORD* error);
bool IsPristineWindow(HWND window);
HWND PristineWindow();
LRESULT CALLBACK ListenerProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
void OpenStartupStates();
int RunListener(bool openStartup);
void WriteListenerRunValue(bool present);
void LaunchListener();
void StopListener();
void DoInstall();
void DoUninstall();
int UninstallFromCommandLine();
bool IsOurProgId(const wchar_t* owner);
void RemoveAssociation();
bool ExtensionIsFree(HKEY root, const wchar_t* subkey);
void SetKeyDefault(HKEY root, const std::wstring& subkey, const std::wstring& value);
bool KeyDefaultIs(HKEY root, const std::wstring& subkey, const std::wstring& value);
void SetKeyString(HKEY root, const std::wstring& subkey, const wchar_t* name, const std::wstring& value);
void SetKeyDword(HKEY root, const std::wstring& subkey, const wchar_t* name, DWORD value);
bool UninstallEntryIsCurrent();
void WriteUninstallEntry();
void RemoveUninstallEntry();
bool EnsureAssociation();
void ApplyState(const TinyState& state);
bool BuildState(TinyState* state);
bool CollectLinkedStates(std::vector<std::wstring>* bodies);
void SaveState();
void SaveShortcut(int number);
void SaveStartup();
void OpenStartupFolder();
void StateChord();
long long Area(const RECT& rect);
RECT MonitorAreaNear(const POINT& point);
long long GapTo(const RECT& a, const RECT& b);
bool PreferSpot(const Spot& a, const Spot& b);
bool FindDuplicateSpot(RECT* spot, int gap);
void OpenNewInstance(const std::wstring& url, bool carryKey, bool peek = false);
void DuplicateInNewInstance();
void ReportMissingRuntime();
void ReportFailure(const wchar_t* what, HRESULT result);
bool CreateD3DDevice(ComPtr<ID3D11Device>* device);
bool BuildCompositionTree(HWND window, ICoreWebView2CompositionController* composition, ComPtr<IDCompositionDevice>* device, ComPtr<IDCompositionTarget>* target, ComPtr<IDCompositionVisual>* visual);
void WindowOutlinePoints(std::vector<D2D1_POINT_2F>* points, float width, float height, float radius);
void AddWindowFigure(ID2D1GeometrySink* sink, const std::vector<D2D1_POINT_2F>& points);
void BuildWindowClipFigure(ID2D1GeometrySink* sink, float width, float height, float radius);
void AddSkeletonRect(ID2D1GeometrySink* sink, float width, float height, float radius);
void AddSkeletonCircle(ID2D1GeometrySink* sink, float centreX, float centreY, float radius, bool clockwise);
winrt::com_ptr<ID2D1Geometry> BuildSkeletonClip(float width, float height, float corner, float outer, float inner);
winrt::com_ptr<ID2D1Geometry> BuildLinkRing(float width, float height, float radius, float thickness);
void LayoutStartSkeleton(float width, float height);
void UpdateWindowClip();
void UpdateLinkRing();
void ToggleLinked();
void ApplyFlip();
bool CreateCompositionTree();
bool StartComposition();
void ShowStartSkeleton();
void HideStartSkeleton();
void AttachWebView();
void CreateWebView();
void TeardownEngine();
void SwitchContainer(const std::wstring& name);
void SendMouseTo(ICoreWebView2CompositionController* composition, HWND window, UINT message, WPARAM wparam, LPARAM lparam);
void ForwardMouse(UINT message, WPARAM wparam, LPARAM lparam);
LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
void RefreshStripAddress();
void RefreshStripHistory();
void RefreshStripPin();
std::wstring BuildStripHtml();
std::wstring JsString(const std::wstring& text);
std::wstring BuildPagePanelHtml(const std::wstring& which);
void ShowPagePanel(const wchar_t* which);
void OnStripCommand(const std::wstring& message);
int StripWidthFor(HWND owner, bool* withUrl);
void ApplyStripField(bool visible);
void PlaceStrip();
void HideStrip();
void ApplyPinned();
void SetPinned(bool on);
void SetNoHide(bool on);
void NotifyParentOrigin();
void ApplyWindowAlpha(int alpha);
void SetAlpha(int alpha);
void SetPass(bool on);
void RepositionStripIfShown();
void DestroyStrip();
LRESULT CALLBACK StripProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
void CreateStripController(ICoreWebView2Environment* environment);
void CreateStripEngine();
void CreateStripWindow();
void ShowStrip();
void ToggleStrip();
void ToggleStartSurface();
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int showCommand);

class DropTarget : public IDropTarget {
 public:
  explicit DropTarget(HWND window) : window_(window) {}

  void SetController(ICoreWebView2CompositionController* composition) {
    controller_.Reset();
    if (composition) {
      composition->QueryInterface(IID_PPV_ARGS(&controller_));
    }
  }

  // IUnknown: OLE's registration and the window both hold this object.
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
    if (!out) {
      return E_POINTER;
    }
    if (riid == IID_IUnknown || riid == IID_IDropTarget) {
      *out = static_cast<IDropTarget*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&references_); }
  ULONG STDMETHODCALLTYPE Release() override {
    const LONG left = InterlockedDecrement(&references_);
    if (left == 0) {
      delete this;
    }
    return (ULONG)left;
  }

  // IDropTarget: points arrive in screen coordinates and the engine wants them in the window's.
  HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL at,
                                      DWORD* effect) override {
    if (!controller_) {
      return S_OK;
    }
    const POINT point = ClientPoint(at);
    return controller_->DragEnter(data, keys, point, effect);
  }
  HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL at, DWORD* effect) override {
    if (!controller_) {
      return S_OK;
    }
    const POINT point = ClientPoint(at);
    return controller_->DragOver(keys, point, effect);
  }
  HRESULT STDMETHODCALLTYPE DragLeave() override {
    return controller_ ? controller_->DragLeave() : S_OK;
  }
  HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL at, DWORD* effect) override {
    if (!controller_) {
      return S_OK;
    }
    const POINT point = ClientPoint(at);
    return controller_->Drop(data, keys, point, effect);
  }

 private:
  POINT ClientPoint(POINTL at) const {
    POINT point = {at.x, at.y};
    ScreenToClient(window_, &point);
    if (window_ == g_window) {
      RECT client = {};
      if (GetClientRect(window_, &client)) {
        if (g_flipH) {
          point.x = client.right - 1 - point.x;
        }
        if (g_flipV) {
          point.y = client.bottom - 1 - point.y;
        }
      }
    }
    return point;
  }

  HWND window_ = nullptr;
  LONG references_ = 1;
  ComPtr<ICoreWebView2CompositionController3> controller_;
};

extern ComPtr<DropTarget> g_dropTarget;

