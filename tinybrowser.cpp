// tinybrowser: a 160x90 frameless, always-on-top browser window (Win32 + WebView2).
//
// The address bar IS the window's start page. It is rendered with NavigateToString
// and talks to the host through chrome.webview.postMessage using one-letter commands,
// so there is no local server, no temporary files and no scripting layer. WebView2
// requires every engine call on the UI thread; this file never touches it elsewhere.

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

namespace {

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
constexpr UINT_PTR kFitTimer = 1;      // one-shot: measure the page after it settles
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

HWND g_window = nullptr;
// The halo's own window: an invisible surface that covers the outside band and answers the cursor.
// It is owned by g_window, so it follows the window's z-order and goes away with it.
HWND g_haloWindow = nullptr;
extern HWND g_stripWindow;  // the floating strip is this window's own surface, declared for the hooks
bool g_picking = false;       // eyedropper armed, waiting for the click
// The colours this window is keying, in the order they were picked. An empty list is the plain
// window; picking a colour that is already here takes it out, so one can go without clearing the rest.
std::vector<COLORREF> g_keyColours;
// The page and zoom the next engine has to reopen with: another container closes and creates the
// engine, and the window keeps its size and its zoom.
std::wstring g_pendingTarget;  // lo que hay que cargar al recrear el motor
bool g_pendingSet = false;     // ... y si hay algo pendiente (la barra es un pendiente vacio)
double g_restoreZoom = 1.0;    // ... y el zoom que tenia la pagina
// Each colour costs a handful of filter primitives and the script travels to the page as one string:
// past this many the filter stops being cheap, and a page never needs more.
constexpr size_t kKeyColourMax = 12;
HCURSOR g_pickCursor = nullptr;
COLORREF g_pickPreview = CLR_INVALID;  // colour shown in the pipette's bulb
POINT g_pickAt = {};          // where the eyedropper was clicked
bool g_blockOverlap = false;  // option: a window never ends up on top of another one
bool g_pushOthers = false;    // option: the window being dragged moves its neighbours aside
// Option: the window lives in the notification area instead of the taskbar. One icon answers for the
// whole app -- the copy that owns Ctrl+Alt+A holds it -- because the taskbar grouped the copies into
// a single button and one icon per window would be worse than the button it replaces.
bool g_trayOnly = true;
// Per window, and on by default: pinned means it stays over every other window, which is what tiny
// has always done. Unpinned it behaves like any window -- it can be covered. It is not an app option:
// each window has its own answer, and a .to carries it.
bool g_pinned = true;
// Per window, like the pin: 0 leaves the rectangle, 1 to 256 is the corner size in layout pixels
// (clamped to half the shorter side), and nothing here depends on the window's size. It is not an
// app option and nothing is written to the options file; a .to carries it.
int g_cornerRadius = 0;
// Per window, like the pin and the corners: a window that no chord may hide. It is not an app option
// and nothing is written to the options file; a .to carries it, and Ctrl+Alt+O flips it.
bool g_noHide = false;
// Per window, like the pin: how opaque the whole composition tree is (20-100), and whether the mouse
// passes through to whatever is behind. Neither is an app option and neither touches the page's
// colour filter, which is what lets a keyed window still change its opacity; a .to carries both.
int g_alpha = 100;
bool g_pass = false;
// A peek is a window born to be dismissed: it closes when it loses focus unless the user keeps it
// with the page's Quedar button. It is not an app option; --peek is how a window is born that way.
bool g_peek = false;
// A peek only closes after it has really held the foreground once: the inactive message that
// arriving on screen produces is not the user walking away.
bool g_peekWasActive = false;
// Option: the floating strip stays where it is after one of its buttons is pressed. On by default;
// with it off the strip goes away on every press, as it did first.
bool g_stripStays = true;
// Option: the strip's X closes the window instead of only the strip. The start window's X always
// closes that window: it has no page underneath and is the bar itself.
bool g_stripCloseWindow = false;
bool g_trayIconAdded = false;  // this copy is the one holding the icon
HICON g_trayIcon = nullptr;    // the small icon the notification area shows
UINT g_taskbarCreated = 0;     // "TaskbarCreated": explorer restarted and wants the icon back
bool g_heldTrayIcon = false;   // this copy held the icon when it was closed
// How far around the picked colour the key still reaches, in 8-bit levels per channel. 0 keys only
// the exact value; the eyedropper reads a screen pixel that may differ by a level or two from what
// the page painted, so some margin is what makes it usable at all.
int g_keyRange = 5;
constexpr int kKeyRangeMax = 40;
// The margin a .to brought with it belongs to that snapshot, not to the app: it stays in this window
// and never reaches the options file the other copies read. Moving the slider is what makes the
// margin the shared one again.
bool g_keyRangeLocal = false;
HHOOK g_keyboardHook = nullptr;
HHOOK g_mouseHook = nullptr;
// The bar is topmost too, and the window being activated sits at the top of that band: a click
// on the bar brings it over this window, and this hook is what puts the window back on top.
HWINEVENTHOOK g_foregroundHook = nullptr;
HWINEVENTHOOK g_minimizeHook = nullptr;
int g_topmostRetries = 0;  // how many more passes KeepOverBar still owes
// Composition hosting: the engine draws into this visual tree instead of a child HWND.
// It is the only mode where a page can have per-pixel alpha, which is what lets a colour be made
// transparent to the desktop. The price is that pointer input has to be forwarded by hand.
// The tree is the modern compositor (Windows.UI.Composition), not DirectComposition: only a
// CompositionGeometricClip can carry the superellipse, and its clip lives in the compositor, so the
// page's zoom never changes the window's curvature. The floating strip keeps its own DComp tree.
ComPtr<ICoreWebView2CompositionController> g_composition;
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
  wuc::CompositionGeometricClip clip{nullptr};
  wuc::CompositionPathGeometry pathGeometry{nullptr};
  winrt::com_ptr<ID2D1Factory> d2dFactory;
  ComPtr<abi::Desktop::IDesktopWindowTarget> target;
};
WinComposition g_wincomp;
// The last client rectangle handed to the engine. Re-sending it on every show made showing ten
// windows crawl: each put_Bounds re-lays out the page under the composition tree. Only a real size
// change (WM_SIZE) or a new engine needs it.
RECT g_engineBounds = {};
bool g_engineBoundsValid = false;
// The screen origin last sent to the engine for its own popups (the link status bubble, dropdowns):
// composition hosting gives the engine no child window to read it from.
POINT g_parentOrigin = {};
bool g_parentOriginValid = false;
HCURSOR g_pageCursor = nullptr;  // what the page wants under the pointer (links, text fields)
ComPtr<ICoreWebView2Controller> g_controller;
ComPtr<ICoreWebView2> g_webview;
// The block a window paints while its first page loads: it lives in the compositor tree, so it
// covers the frame before the engine exists and steps aside when that page finishes.
bool g_startSkeletonShown = false;
// One browser process serves both engines: the window's and the strip's. The environment is kept
// from the first creation and reused, instead of starting a second one on the same profile.
ComPtr<ICoreWebView2Environment> g_environment;
// The profile this window's engine runs in, empty for the Default one. A container is a profile
// inside the same data folder -- cookies, storage, cache and history apart -- and not a second
// browser process. The name is also the profile's folder, so it carries only what a file name takes:
// see SanitiseContainerName.
std::wstring g_container;
// Kept until the create call that asked for it has returned: the engine reads the options after the
// handler ends, and the next engine replaces it.
ComPtr<ICoreWebView2ControllerOptions> g_controllerOptions;
// Resizing and moving the window are driven from HERE, never from the page. The resize lives in a
// narrow band OUTSIDE the visible shape, so the page keeps every click on its own edge and its
// scrollbar; a low level mouse hook is what sees those points before the window underneath, and the
// page is left with nothing to do about window geometry.
std::wstring g_url;
// How many documents this window has really put on screen. The engine's own "can go back" is true as
// soon as a page touches its history while it loads -- WhatsApp Web does -- and going back there is a
// step into the same page, not to anywhere the user has been. From the second document on, going back
// always means a page that was really there.
int g_documents = 0;
std::wstring g_startTarget;  // URL given on the command line, if any
int g_slotIndex = 0;           // --slot N: which section of a composite .to this process shows
RECT g_placedRect = {};        // --place x y width height, when a duplicate asks for its spot
bool g_hasPlacedRect = false;
// Ctrl+Alt+L: this window joins the group that Ctrl+Alt+G saves as one .to. The stamp is the link
// time, so the slots come out in the order the user linked them; the group itself is not persisted.
bool g_linked = false;
ULONGLONG g_linkStamp = 0;
// A save in progress asks every peer for its state; the answers land here, with the stamp that
// orders them the way the windows were linked.
std::vector<std::pair<ULONGLONG, std::wstring>> g_linkReplies;
bool g_collectingLinks = false;
wchar_t g_resizeEdge[3] = {};  // edges being dragged ("", "n", "se", ...), empty when idle
POINT g_lastMove = {};         // pointer position of the previous step: a step is a step, so a
                               // window held back by a neighbour never stores up distance
bool g_dragActive = false;     // a hook-driven drag is in progress
bool g_dragMoves = false;      // ... and it moves the window instead of resizing it (Alt)
// A real Ctrl+click landed on this window, and the page has not answered yet. The engine turns that
// gesture into NewWindowRequested; the flag is what tells a link the user asked for from a page
// calling window.open on its own, and it is spent on the first answer.
bool g_ctrlClickArmed = false;
bool g_ctrlClickPeek = false;  // Ctrl without Shift: the link opens as a peek, not another window
ULONGLONG g_ctrlClickTick = 0;
constexpr ULONGLONG kCtrlClickWindow = 1500;  // milliseconds between the press and its answer
bool g_showingBar = false;     // the document on screen is our own bar, not a page
bool g_setupPanel = false;     // one-shot: the next bar comes up with the setup panel open
bool g_settingsPanel = false;  // ... and the same for the options panel, opened from the strip
bool g_commandsPanel = false;  // ... and for the help panel, likewise
// Which panel is open OVER the page, if any: options, setup or commands. Empty when none. A panel
// lives in the page itself, so opening one does not navigate, and closing it leaves the page exactly
// as it was -- same scroll, same state, no reload.
std::wstring g_pagePanel;
// Ctrl+Alt+W hid this copy, so the next press brings it back instead of hiding another one. Each
// copy keeps its own answer and the chord owner asks for it; nothing is shared between processes.
bool g_hiddenByW = false;
// This window is on its way out. From the press that closes it until the process ends nothing else is
// obeyed: Close() pumps the message queue, so a command dispatched in the middle of the teardown would
// re-enter a window that is being taken apart.
bool g_closing = false;
int g_fitPass = 0;     // measurements taken for the current page
int g_widestSeen = 0;  // widest layout seen for the current page, in CSS pixels
double g_bodyFont = 0.0;  // body font size of the page, in CSS pixels
// Zoom a .to brought in. While it is set the fit keeps its hands off the page: a window restored
// from a snapshot has to keep the zoom it was saved with, not the one its width would imply.
int g_stateZoom = 0;  // thousandths of the factor, 0 when the page is fitted as usual
// The zoom the corner takes its size from: the fit for a fitted page, the saved zoom for a .to and
// 1.0 for the bar. Moving the zoom by hand does not touch it, which is what keeps the curvature a
// property of the window instead of a property of whatever the page is doing.
double g_cornerZoom = 1.0;
// The render is mirrored on these axes; the input is mirrored in SendMouseTo, so the page behaves
// exactly where it is seen. Both are per-window and travel in the .to.
bool g_flipH = false;
bool g_flipV = false;
// Whether the visual currently carries a mirror. Touching TransformMatrix on the WebView2 root when
// there is nothing to mirror stalls the UI thread, so an unflipped window never sets it.
bool g_flipApplied = false;

void ResetFit();  // defined next to the fit helpers below

// Commands the bar page sends over chrome.webview.postMessage:
// 'G'+url navigate, 'B' back, 'F' forward, 'R' reload, 'X' close, 'S' show the bar,
// 'M'+dx+','+dy move the window by that many pixels (dragging).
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
    body.insertBefore(back, body.firstChild);  // inside body: the colour key can still filter it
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
  document.addEventListener("keydown", function (e) {
    if (e.key === "Escape" || e.keyCode === 27) {
      try { window.chrome.webview.postMessage("peek:close"); } catch (e) {}
    }
  }, true);
  document.addEventListener("DOMContentLoaded", cornerBackdrop);
})();)JS";


std::wstring Trim(const std::wstring& text) {
  const size_t first = text.find_first_not_of(L" \t\r\n");
  if (first == std::wstring::npos) {
    return std::wstring();
  }
  return text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
}

bool StartsWith(const std::wstring& text, const std::wstring& prefix) {
  return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

// The only schemes a link may hand to a new window: a separate process has to be able to load it as
// a page. javascript:, mailto:, blob:, data: and file: stay in the window that had them.
bool IsWebAddress(const wchar_t* text) {
  return text && (_wcsnicmp(text, L"http://", 7) == 0 || _wcsnicmp(text, L"https://", 8) == 0);
}

std::wstring EncodeQuery(const std::wstring& text) {
  int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
  std::string utf8(size, '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &utf8[0], size, nullptr, nullptr);

  const wchar_t* hex = L"0123456789ABCDEF";
  std::wstring encoded;
  for (unsigned char byte : utf8) {
    if (std::isalnum(byte) || byte == '-' || byte == '_' || byte == '.' || byte == '~') {
      encoded += (wchar_t)byte;
    } else {
      encoded += L'%';
      encoded += hex[byte >> 4];
      encoded += hex[byte & 0x0F];
    }
  }
  return encoded;
}

// Bar text to URL: scheme passthrough, http for local hosts, https when the first
// segment looks like a host, otherwise a web search.
std::wstring Normalize(const std::wstring& raw) {
  const std::wstring text = Trim(raw);
  if (text.empty()) {
    return text;
  }
  if (text.find(L"://") != std::wstring::npos || StartsWith(text, L"about:") || StartsWith(text, L"view-source:")) {
    return text;
  }

  const std::wstring host = text.substr(0, text.find(L'/'));
  const bool localHost = StartsWith(host, L"localhost") || StartsWith(host, L"127.0.0.1");
  const bool ipLike = !host.empty() && std::iswdigit(host[0]) && host.find(L'.') != std::wstring::npos;
  if (localHost || ipLike) {
    return L"http://" + text;
  }
  if (host.find(L'.') != std::wstring::npos) {
    return L"https://" + text;
  }
  return std::wstring(kSearchPrefix) + EncodeQuery(text);
}

std::wstring EscapeAttribute(const std::wstring& text) {
  std::wstring escaped;
  for (wchar_t ch : text) {
    switch (ch) {
      case L'&': escaped += L"&amp;"; break;
      case L'<': escaped += L"&lt;"; break;
      case L'>': escaped += L"&gt;"; break;
      case L'"': escaped += L"&quot;"; break;
      default: escaped += ch;
    }
  }
  return escaped;
}

std::wstring UserDataFolder() {
  wchar_t path[MAX_PATH] = {};
  DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", path, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return std::wstring();
  }
  std::wstring folder(path);
  folder += L"\\tinybrowser";
  CreateDirectoryW(folder.c_str(), nullptr);
  return folder;
}

void ResizeIfCanonical(int width, int height);  // defined with the placement helpers below
void SetHaloCursor(int edges);  // the resize cursor over the band outside the window

// Ctrl+wheel zoom is a feature on a page and a nuisance on the bar: it would shrink the bar's
// own controls by hand, which is exactly what we just stopped the fit from doing.
void SetPageZoomControl(bool enabled) {
  if (!g_webview) {
    return;
  }
  ICoreWebView2Settings* settings = nullptr;
  if (SUCCEEDED(g_webview->get_Settings(&settings)) && settings) {
    settings->put_IsZoomControlEnabled(enabled ? TRUE : FALSE);
    settings->Release();
  }
}

// Single-use placeholders in the bar page: the value goes in once and the token disappears.
// Every occurrence: one token can be needed in more than one place (the range shows its value twice).
void ReplaceToken(std::wstring* html, const wchar_t* token, const wchar_t* value) {
  const size_t length = std::wcslen(token);
  const size_t grown = std::wcslen(value);
  for (size_t at = html->find(token); at != std::wstring::npos;
       at = html->find(token, at + grown)) {
    html->replace(at, length, value);
  }
}

// The same, for a value built at run time (a version, a path) instead of a literal.
void ReplaceToken(std::wstring* html, const wchar_t* token, const std::wstring& value) {
  ReplaceToken(html, token, value.c_str());
}

// The setup panel: copy this exe into the user's folder, put that folder on the PATH and point the
// .to association at the copy. The bar asks about the installed copy on every redraw, so the readers
// are here next to it.
// What the setup panel offers and what it can say about the copy this machine holds.
struct SetupInfo {
  bool installed = false;
  std::wstring action;  // the word on the button: install, update, reinstall or replace
  std::wstring note;    // the versions behind that word
};
SetupInfo DescribeSetup();
bool IsInstalled();
bool FileExists(const std::wstring& path);
std::wstring DesktopShortcutPath();
bool EnsureAssociation();
bool CreateDesktopShortcut();
void RemoveDesktopShortcut();
void RemoveAssociation();
void DoInstall();
void DoUninstall();
void ToggleStartSurface();     // Ctrl+Alt+S: the strip over a page, the start page without one
void HideStrip();              // the strip in its own window, shared with WindowProc
void RepositionStripIfShown(); // the strip follows its window, edge and gap included
void RefreshStripAddress();    // the strip's field follows the page while the strip stays open
void RefreshStripHistory();    // ... and so do its back and forward buttons
void ShowPagePanel(const wchar_t* which);  // options over the page, without leaving it
void SetPinned(bool on);       // per window: over every other window, or an ordinary one
void UpdateHaloOverlay();      // the invisible surface that owns the outside band's cursor
void UpdateWindowClip();       // the compositor's superellipse for the engine's visual
void ToggleLinked();           // Ctrl+Alt+L: this window joins or leaves the group a save takes
void UpdateLinkRing();         // the blue ring that marks a linked window
bool CollectLinkedStates(std::vector<std::wstring>* bodies);  // every linked window's slot body
void ApplyFlip();              // the render mirror on the engine's visual
void SetNoHide(bool on);       // per window: Ctrl+Alt+A and Ctrl+Alt+W leave it alone
void NotifyParentOrigin();     // the screen origin the engine needs for its own popups
void ApplyWindowAlpha(int alpha);  // the visual's opacity; the page's colour filter is not touched
void SetAlpha(int alpha);          // per window: 20-100, the ghost's opacity
void SetPass(bool on);             // per window: the mouse goes to whatever is behind
HWND TopWindowAt(POINT point);     // the top-level window the user sees at that point
void ShowStartSkeleton();      // the block painted before the engine has a document
void HideStartSkeleton();      // ... and its exit, once that page says it finished
void DestroyStrip();

// Containers: one WebView2 profile per container inside the one data folder. The window's container
// is a property of the window, like the pin: no option row, no .ini switch, a field in the .to.
std::wstring SanitiseContainerName(const std::wstring& text);
bool SameContainer(const std::wstring& left, const std::wstring& right);
std::vector<std::wstring> ReadContainers();
std::wstring ContainerOptions();
std::wstring ContainerBrand();
COLORREF ContainerColour(const std::wstring& name);
void RememberContainer(const std::wstring& name);
void SwitchContainer(const std::wstring& name);
void TeardownEngine();
void CreateWebView();

// How round this window is right now, in physical pixels. The value is a fixed number of layout
// pixels (0-256), scaled to this window's DPI and clamped to half the shorter side, where the
// corners meet and the rectangle becomes one superellipse. The start bar is capped, because at full
// rounding its address field and buttons would be cut by the same shape the page wants.
constexpr int kBarCornerMax = 10;
// The most the panel offers, in layout pixels. A window can only take half its shorter side, so a
// small one stops at that; the slider still goes all the way and the panel is not rebuilt around
// the size of the window it is showing over.
constexpr int kCornerMax = 256;

int ScaleForDpi(int value, UINT dpi);
UINT WindowDpi(HWND window);

int CornerRadiusPx() {
  if (!g_window || g_cornerRadius <= 0) {
    return 0;
  }
  RECT client = {};
  if (!GetClientRect(g_window, &client)) {
    return 0;
  }
  const int width = client.right - client.left;
  const int height = client.bottom - client.top;
  const int shortest = width < height ? width : height;
  const UINT dpi = WindowDpi(g_window);
  // A fixed size, not a share of the window: resizing it no longer grows or shrinks the corner.
  int radius = ScaleForDpi(g_cornerRadius, dpi);
  const int most = shortest / 2;
  if (radius > most) {
    radius = most;
  }
  const int barMost = ScaleForDpi(kBarCornerMax, dpi);
  if (g_showingBar && radius > barMost) {
    radius = barMost;
  }
  return radius;
}

// The curve the window actually shows. A page that has been fitted is scaled down, and the same
// corner at the fit is what the window looked like before; from there on the compositor keeps it
// where it is, so a manual zoom changes the page and not the outline.
int VisibleCornerRadiusPx() {
  const int radius = CornerRadiusPx();
  if (radius <= 0) {
    return 0;
  }
  const double zoom = g_cornerZoom > 0.0 ? g_cornerZoom : 1.0;
  const int visible = (int)std::lround(radius * zoom);
  return visible < 0 ? 0 : visible;
}

// The corner is a superellipse, not a quarter of a circle: |x/a|^n + |y/b|^n = 1. Its curvature
// falls to zero where it meets the straight edge, so the corner and the side read as one continuous
// curve instead of an arc that starts at full curvature and leaves a seam -- the "squircle" Apple's
// rounded corners are approximated with. Two is an ellipse; the higher the exponent, the fuller and
// tighter the corner looks, and the corner size stays the same at any exponent because a and b do.
constexpr double kCornerExponent = 5.0;

// The curved outline is the compositor's: a CompositionGeometricClip on the visual the engine paints
// into, so it is rasterized with antialiasing and stays put while the page zooms. The page only
// keeps the two things the clip cannot do for it: a painted base for pages that have no background
// of their own, and the edge scrollbar out of the way.
void ApplyPageCorner() {
  UpdateWindowClip();   // the compositor's clip, in DIPs, at the size of the window
  UpdateHaloOverlay();  // the band's inner edge follows the radius, whether or not a page is up
  if (!g_webview) {
    return;
  }
  wchar_t script[128] = {};
  StringCchPrintfW(script, ARRAYSIZE(script),
                   L"window.__tinybrowserCorner&&window.__tinybrowserCorner(%d)",
                   g_cornerRadius);
  g_webview->ExecuteScript(script, nullptr);
}

void ShowBar() {
  if (!g_webview) {
    return;
  }
  std::wstring html(kBarTemplate);
  const size_t at = html.find(L"%URL%");
  if (at != std::wstring::npos) {
    html.replace(at, 5, EscapeAttribute(g_url));
  }
  // Nothing to go back to, reload or duplicate until a page has been loaded: those buttons say so
  // instead of doing nothing or, worse, reloading the bar itself into a blank window.
  const std::wstring disabled = g_url.empty() ? L" disabled" : L"";
  for (size_t slot = html.find(L"%DISABLED%"); slot != std::wstring::npos;
       slot = html.find(L"%DISABLED%", slot)) {
    html.replace(slot, 10, disabled);
    slot += disabled.size();  // every button has its own placeholder, not just the first
  }
  ReplaceToken(&html, L"%CHECKED_OVERLAP%", g_blockOverlap ? L" checked" : L"");
  ReplaceToken(&html, L"%CHECKED_NOHIDE%", g_noHide ? L" checked" : L"");
  ReplaceToken(&html, L"%CHECKED_PUSH%", g_pushOthers ? L" checked" : L"");
  ReplaceToken(&html, L"%CHECKED_TRAY%", g_trayOnly ? L" checked" : L"");
  ReplaceToken(&html, L"%CHECKED_STAYS%", g_stripStays ? L" checked" : L"");
  ReplaceToken(&html, L"%CHECKED_STRIPCLOSE%", g_stripCloseWindow ? L" checked" : L"");
  wchar_t rangeValue[8] = {};
  wsprintfW(rangeValue, L"%d", g_keyRange);
  ReplaceToken(&html, L"%KEY_RANGE%", rangeValue);
  wchar_t corners[8] = {};
  wsprintfW(corners, L"%d", g_cornerRadius);
  ReplaceToken(&html, L"%CORNER_RADIUS%", corners);
  // Which container this window is in: the brand line says it with a dot, and the options panel
  // lists the ones the machine already knows.
  ReplaceToken(&html, L"%CONTAINER_BRAND%", ContainerBrand());
  ReplaceToken(&html, L"%CONTAINER_OPTIONS%", ContainerOptions());
  // Pushing without the rule above it makes no sense, so it is disabled in place, not hidden.
  ReplaceToken(&html, L"%PUSH_DISABLED%", g_blockOverlap ? L"" : L" disabled");
  // The setup panel speaks about the machine, not about this window, so every bar reads the same
  // answer: which button it offers, whether the copy is there and whether the icon exists.
  const SetupInfo setup = DescribeSetup();
  ReplaceToken(&html, L"%SETUP_HIDDEN%", g_setupPanel ? L"" : L" hidden");
  g_setupPanel = false;
  // Opened from the strip, which has no room for a panel: the bar comes up with it already open.
  ReplaceToken(&html, L"%SETTINGS_HIDDEN%", g_settingsPanel ? L"" : L" hidden");
  g_settingsPanel = false;
  ReplaceToken(&html, L"%COMMANDS_HIDDEN%", g_commandsPanel ? L"" : L" hidden");
  g_commandsPanel = false;
  ReplaceToken(&html, L"%SETUP_ACTION%", setup.action);
  ReplaceToken(&html, L"%SETUP_STATUS%", setup.note);
  ReplaceToken(&html, L"%SETUP_REMOVE_DISABLED%", setup.installed ? L"" : L" disabled");
  ReplaceToken(&html, L"%DESKTOP_CHECKED%", FileExists(DesktopShortcutPath()) ? L" checked" : L"");
  ReplaceToken(&html, L"%DESKTOP_DISABLED%", setup.installed ? L"" : L" disabled");
  g_showingBar = true;
  ResetFit();
  ResizeIfCanonical(kBarWidth, kBarHeight);
  if (g_controller) {
    g_cornerZoom = 1.0;
    g_controller->put_ZoomFactor(1.0);  // the bar page is sized for the raw window
    ApplyPageCorner();
  }
  SetPageZoomControl(false);
  HideStartSkeleton();  // el bar no es una pagina: no hay esqueleto que esperar
  g_webview->NavigateToString(html.c_str());
}

void Navigate(const std::wstring& target) {
  if (!g_webview) {
    return;
  }
  const std::wstring url = Normalize(target);
  if (url.empty()) {
    return;
  }
  g_url = url;
  g_showingBar = false;
  g_stateZoom = 0;  // a page that is opened is fitted; only a .to says otherwise
  g_cornerZoom = 1.0;  // the page starts at its raw size and the fit brings the corner down with it
  ResetFit();
  SetPageZoomControl(true);
  ResizeIfCanonical(kWidth, kHeight);  // a page needs the room
  g_webview->Navigate(url.c_str());
}

void RunInPage(const wchar_t* script) {
  if (g_webview) {
    g_webview->ExecuteScript(script, nullptr);
  }
}

// One step in the page's own history, which is what the bar's arrows and the side buttons of a mouse
// do. Nothing to walk while the bar itself is on screen: its document is a single entry, and stepping
// it would leave the start page blank instead of doing nothing.
void StepHistory(bool forward) {
  if (g_url.empty() || g_showingBar) {
    return;
  }
  RunInPage(forward ? L"history.forward()" : L"history.back()");
}

void DuplicateInNewInstance();  // defined with the placement helpers below
void StateChord();  // Ctrl+Alt+G: freezes a page into a .to file, or brings one back
void SaveShortcut(int number);  // Ctrl+Alt+Shift+0..9: the same photograph, to shortcuts\<digit>.to
void SaveStartup();             // the panel: keep this window (or its group) for the login
void OpenStartupFolder();       // ... and show the folder that holds those snapshots

// Windows ships no eyedropper cursor, and a crosshair does not say "pick a colour". This one is
// pixel art in the Graphen style: a black dropper with a one-pixel white outline, no antialiasing,
// a rubber bulb, a wide collar, a tapered glass tube and a short mouthpiece. The picked colour is
// the liquid inside the tube; the tip pixel is the hotspot and stays clear so the pointer rests on
// the colour it is reading.
HCURSOR CreatePickCursor(COLORREF preview, bool hasPreview) {
  const int size = 32;  // Graphen cursors are a strict 32x32 grid; the pixels are not upscaled.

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
  void* pixels = nullptr;
  HDC screen = GetDC(nullptr);
  HBITMAP colour = CreateDIBSection(screen, (BITMAPINFO*)&header, DIB_RGB_COLORS, &pixels,
                                    nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (!colour || !pixels) {
    return nullptr;
  }
  HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);  // all zero: use the colour bitmap

  // The dropper sits on a 45-degree diagonal: a is the distance from the point, b crosses the body.
  const double tipX = 5.5;
  const double tipY = 28.5;
  const double axisX = 0.70710678;
  const double axisY = -0.70710678;
  auto capsule = [](double a, double b, double a0, double a1, double r0, double r1) {
    const double t = a <= a0 ? 0.0 : (a >= a1 ? 1.0 : (a - a0) / (a1 - a0));
    const double centre = a0 + (a1 - a0) * t;
    const double radius = r0 + (r1 - r0) * t;
    return std::hypot(a - centre, b) - radius;
  };
  auto roundedBox = [](double a, double b, double ca, double ha, double hb, double r) {
    const double qa = std::abs(a - ca) - (ha - r);
    const double qb = std::abs(b) - (hb - r);
    return std::hypot(std::max(qa, 0.0), std::max(qb, 0.0)) + std::min(std::max(qa, qb), 0.0) - r;
  };

  const DWORD white = 0xFFFFFFFF;
  const DWORD black = 0xFF000000;
  // An empty dropper holds amber; once the pointer moves it is the colour under the point.
  const DWORD liquid =
      hasPreview ? (0xFF000000 | ((DWORD)GetRValue(preview) << 16) |
                    ((DWORD)GetGValue(preview) << 8) | (DWORD)GetBValue(preview))
                 : 0xFFCA9444;

  bool silhouette[32 * 32] = {};
  bool inner[32 * 32] = {};
  double along[32 * 32] = {};
  for (int y = 0; y < size; ++y) {
    for (int x = 0; x < size; ++x) {
      const double dx = (x + 0.5) - tipX;
      const double dy = (y + 0.5) - tipY;
      const double a = dx * axisX + dy * axisY;
      const double b = dx * -axisY + dy * axisX;
      const int at = y * size + x;
      along[at] = a;
      silhouette[at] = capsule(a, b, 0.0, 3.0, 1.0, 1.0) <= 0.0 ||
                       capsule(a, b, 2.5, 14.5, 1.3, 1.9) <= 0.0 ||
                       roundedBox(a, b, 15.5, 1.25, 4.5, 1.0) <= 0.0 ||
                       std::max(capsule(a, b, 16.5, 23.5, 3.2, 3.2), 16.5 - a) <= 0.0;
      inner[at] = capsule(a, b, 1.0, 13.5, 0.5, 1.2) <= 0.0 && a < 14.0;
    }
  }

  DWORD* buffer = (DWORD*)pixels;
  for (int i = 0; i < size * size; ++i) {
    buffer[i] = 0;
  }
  for (int y = 0; y < size; ++y) {
    for (int x = 0; x < size; ++x) {
      const int at = y * size + x;
      if (inner[at] && along[at] <= 9.0) {
        // The meniscus is one white pixel wide, like the internal lines of the reference set.
        buffer[at] = std::abs(along[at] - 9.0) < 0.45 ? white : liquid;
      } else if (silhouette[at] && !inner[at]) {
        buffer[at] = (std::abs(along[at] - 16.6) < 0.45 || std::abs(along[at] - 14.4) < 0.45)
                         ? white
                         : black;
      } else {
        bool outline = false;
        for (int oy = -1; oy <= 1 && !outline; ++oy) {
          for (int ox = -1; ox <= 1 && !outline; ++ox) {
            if (ox == 0 && oy == 0) {
              continue;
            }
            const int nx = x + ox;
            const int ny = y + oy;
            if (nx >= 0 && nx < size && ny >= 0 && ny < size && silhouette[ny * size + nx]) {
              outline = true;
            }
          }
        }
        buffer[at] = outline ? white : 0;
      }
    }
  }

  // Hand-refined pixels from the pixel editor. They run after the generated art and only these
  // pixels change; the rest of the sprite is untouched.
  struct Refinement {
    unsigned char x, y;
    char code;  // T transparent, W white, B black, L the live liquid
  };
  static const Refinement kRefinements[] = {
      {11, 21, 'L'}, {12, 22, 'L'}, {6, 23, 'W'}, {5, 24, 'W'},
      {7, 24, 'B'},  {6, 25, 'B'},  {7, 25, 'L'}, {8, 26, 'L'},
      {9, 26, 'B'},  {8, 27, 'B'},  {10, 27, 'W'}, {9, 28, 'W'},
  };
  for (const Refinement& r : kRefinements) {
    DWORD refined = 0;
    if (r.code == 'L') {
      refined = liquid;
    } else if (r.code == 'W') {
      refined = white;
    } else if (r.code == 'B') {
      refined = black;
    }
    buffer[r.y * size + r.x] = refined;
  }

  const int hotX = 5;
  const int hotY = 28;
  buffer[hotY * size + hotX] = 0;  // the pixel under the pointer stays clear

  ICONINFO info = {};
  info.fIcon = FALSE;
  info.xHotspot = hotX;
  info.yHotspot = hotY;
  info.hbmMask = mask;
  info.hbmColor = colour;
  HCURSOR cursor = (HCURSOR)CreateIconIndirect(&info);
  DeleteObject(colour);
  DeleteObject(mask);
  return cursor;
}

// The pixel under the tip, read from the desktop itself so it works over any window, not only ours.
COLORREF ScreenPixel(POINT point) {
  HDC screen = GetDC(nullptr);
  const COLORREF colour = GetPixel(screen, point.x, point.y);
  ReleaseDC(nullptr, screen);
  return colour;
}

// The pipette carries the colour it points at in its bulb, rebuilt only when that colour changes.
void RefreshPickPreview(POINT point) {
  const COLORREF colour = ScreenPixel(point);
  if (colour == CLR_INVALID || colour == g_pickPreview) {
    return;
  }
  HCURSOR next = CreatePickCursor(colour, true);
  if (!next) {
    return;
  }
  HCURSOR previous = g_pickCursor;
  g_pickCursor = next;
  g_pickPreview = colour;
  SetCursor(next);
  if (previous) {
    DestroyCursor(previous);
  }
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
      L"style.textContent='html,body{background-color:transparent !important;"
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
void ToggleAllInstances();  // defined with the app-wide chord below

// Hiding and showing are commands rather than toggles: every copy of the app obeys the same one on
// the same press, so two of them can never drift into opposite states. A No ocultable window refuses
// here, which is the one place every hide path goes through. `force` is the shell's own hide/show
// cycle (a style change needs one), not a command: the window comes back in the same handler.
bool HideInstance(bool force = false) {
  if (!force && g_noHide) {
    return false;
  }
  if (!g_window || !IsWindowVisible(g_window)) {
    return false;
  }
  if (g_controller) {
    g_controller->put_IsVisible(FALSE);
  }
  ShowWindow(g_window, SW_HIDE);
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

struct HotkeyChord {
  UINT key;
  UINT id;
};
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
constexpr int kHotkeyCount = 13;

// Only one copy of the app drives Ctrl+Alt+A. The named object is the arbiter: whoever creates it
// owns the chord, and a copy started later takes it over once the previous owner has exited.
constexpr wchar_t kChordOwner[] = L"TinyBrowserChordOwner";
HANDLE g_chordOwner = nullptr;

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
std::vector<HWND> g_instances;

// Ceiling for the drag/push snapshot only, which lives in fixed arrays. Past this many copies a drag
// stops respecting the ones it did not read; a screen this size cannot really hold that many.
constexpr int kMaxInstances = 64;

void CollectInstances() {
  g_instances.clear();
  EnumWindows(
      [](HWND window, LPARAM) -> BOOL {
        wchar_t name[64] = {};
        if (GetClassNameW(window, name, 64) <= 0 || std::wcscmp(name, kWindowClass) != 0) {
          return TRUE;
        }
        g_instances.push_back(window);
        return TRUE;
      },
      0);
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
void SettingsPath(wchar_t* path) {
  path[0] = 0;
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  wchar_t* slash = std::wcsrchr(exe, L'\\');
  if (slash) {
    *(slash + 1) = 0;
  } else {
    exe[0] = 0;
  }
  wsprintfW(path, L"%s%s", exe, kSettingsFile);
}

void LoadSettings() {
  wchar_t path[MAX_PATH] = {};
  SettingsPath(path);
  if (!path[0]) {
    return;
  }
  g_blockOverlap = GetPrivateProfileIntW(kSettingsSection, L"NoOverlap", 0, path) != 0;
  g_pushOthers = GetPrivateProfileIntW(kSettingsSection, L"PushOthers", 0, path) != 0;
  g_trayOnly = GetPrivateProfileIntW(kSettingsSection, L"TrayOnly", 1, path) != 0;
  g_stripStays = GetPrivateProfileIntW(kSettingsSection, L"StripStays", 1, path) != 0;
  g_stripCloseWindow = GetPrivateProfileIntW(kSettingsSection, L"StripCloseWindow", 0, path) != 0;
  // A window that opened a snapshot keeps the margin that .to brought: the file answers for the
  // app, and this window already has its own answer.
  if (!g_keyRangeLocal) {
    const int range = GetPrivateProfileIntW(kSettingsSection, L"KeyRange", 5, path);
    g_keyRange = range < 0 ? 0 : (range > kKeyRangeMax ? kKeyRangeMax : range);
  }
}

void SaveSettings() {
  wchar_t path[MAX_PATH] = {};
  SettingsPath(path);
  if (!path[0]) {
    return;
  }
  wchar_t value[8] = {};
  wsprintfW(value, L"%d", g_blockOverlap ? 1 : 0);
  WritePrivateProfileStringW(kSettingsSection, L"NoOverlap", value, path);
  wsprintfW(value, L"%d", g_pushOthers ? 1 : 0);
  WritePrivateProfileStringW(kSettingsSection, L"PushOthers", value, path);
  wsprintfW(value, L"%d", g_trayOnly ? 1 : 0);
  WritePrivateProfileStringW(kSettingsSection, L"TrayOnly", value, path);
  wsprintfW(value, L"%d", g_stripStays ? 1 : 0);
  WritePrivateProfileStringW(kSettingsSection, L"StripStays", value, path);
  wsprintfW(value, L"%d", g_stripCloseWindow ? 1 : 0);
  WritePrivateProfileStringW(kSettingsSection, L"StripCloseWindow", value, path);
  wsprintfW(value, L"%d", g_keyRange);
  WritePrivateProfileStringW(kSettingsSection, L"KeyRange", value, path);
}

// A container is a WebView2 profile, and a profile is a folder: this reduces what the user types to
// what a file name takes, folding the accents instead of rejecting the word. Everything else is
// dropped, which is why the panel comes back showing the name the window ended up in.
std::wstring SanitiseContainerName(const std::wstring& text) {
  std::wstring kept;
  kept.reserve(text.size());
  for (wchar_t c : text) {
    switch (c) {  // the Spanish vowels and n, with their diacritics, as plain letters
      case 0x00C1: c = L'A'; break;
      case 0x00C9: c = L'E'; break;
      case 0x00CD: c = L'I'; break;
      case 0x00D3: c = L'O'; break;
      case 0x00DA: c = L'U'; break;
      case 0x00DC: c = L'U'; break;
      case 0x00D1: c = L'N'; break;
      case 0x00E1: c = L'a'; break;
      case 0x00E9: c = L'e'; break;
      case 0x00ED: c = L'i'; break;
      case 0x00F3: c = L'o'; break;
      case 0x00FA: c = L'u'; break;
      case 0x00FC: c = L'u'; break;
      case 0x00F1: c = L'n'; break;
      default: break;
    }
    const bool digit = c >= L'0' && c <= L'9';
    const bool letter = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z');
    // The symbols a profile name accepts besides letters, digits and the space.
    const bool symbol = c == L'#' || c == L'@' || c == L'$' || c == L'(' || c == L')' ||
                        c == L'+' || c == L'-' || c == L'_' || c == L'~' || c == L'.';
    if (digit || letter || symbol || c == L' ') {
      kept += c;
    }
  }
  const size_t first = kept.find_first_not_of(L' ');
  if (first == std::wstring::npos) {
    return std::wstring();
  }
  kept.erase(0, first);
  // A file name may not end in a space or a dot, and the folder name is a file name before anything.
  while (!kept.empty() && (kept.back() == L' ' || kept.back() == L'.')) {
    kept.pop_back();
  }
  if (kept.size() > 64) {
    kept.resize(64);
  }
  // "Default" is what the empty name already means, and a container by that name would ask the engine
  // for the same folder under another label: it folds back to no container at all.
  if (lstrcmpiW(kept.c_str(), L"Default") == 0) {
    return std::wstring();
  }
  return kept;
}

// Profile names are file names: Windows matches them without case, so two names that differ only there
// are one container and the engine opens the same folder for both.
bool SameContainer(const std::wstring& left, const std::wstring& right) {
  return lstrcmpiW(left.c_str(), right.c_str()) == 0;
}

// The list of containers names data, not the program: it lives beside the profiles it describes, so
// updating tiny -- which only copies the exe -- or uninstalling it -- which only takes the install
// folder away -- cannot lose it, and every copy of the app (the installed one, a copy on a stick, the
// build in this repository) reads the same list.
std::wstring ContainersPath() {
  const std::wstring folder = UserDataFolder();  // creates the folder if it is not there
  return folder.empty() ? std::wstring() : folder + L"\\" + kContainersFile;
}

// Ten fixed snapshots, shortcuts\0.to ... shortcuts\9.to, beside containers.ini. Opening a number
// that was never saved is not an error, it is a no-op.
std::wstring ShortcutPath(int number, bool createFolder) {
  if (number < 0 || number > 9) {
    return std::wstring();
  }
  const std::wstring folder = UserDataFolder();
  if (folder.empty()) {
    return std::wstring();
  }
  const std::wstring shortcuts = folder + L"\\" + kShortcutsFolder;
  if (createFolder) {
    CreateDirectoryW(shortcuts.c_str(), nullptr);
  }
  wchar_t name[8] = {};
  wsprintfW(name, L"%d.to", number);
  return shortcuts + L"\\" + name;
}

// The folder the listener reads at login. Creating it is the save's business; opening the folder to
// look at it can create it too, so the button never lands on an error.
std::wstring StartupFolder(bool createFolder) {
  const std::wstring folder = UserDataFolder();
  if (folder.empty()) {
    return std::wstring();
  }
  const std::wstring startup = folder + L"\\" + kStartupFolder;
  if (createFolder) {
    CreateDirectoryW(startup.c_str(), nullptr);
  }
  return startup;
}

// A name typed into the panel is remembered as typed; the folder is what the engine creates for it,
// "WV2Profile_" plus the name. That is also how a list that was lost gets rebuilt from the profiles
// themselves. Only folders whose tail comes back unchanged are offered: a recovered name the engine
// would put in another folder would open an empty profile instead of the one on disk.
void AddContainersOnDisk(std::vector<std::wstring>* names) {
  const std::wstring folder = UserDataFolder();
  if (folder.empty()) {
    return;
  }
  WIN32_FIND_DATAW entry = {};
  HANDLE find = FindFirstFileW((folder + L"\\EBWebView\\WV2Profile_*").c_str(), &entry);
  if (find == INVALID_HANDLE_VALUE) {
    return;
  }
  constexpr size_t kPrefix = 11;  // "WV2Profile_"
  std::vector<std::wstring> found;
  do {
    if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
      continue;
    }
    const std::wstring folderName(entry.cFileName);
    if (folderName.size() <= kPrefix) {
      continue;
    }
    const std::wstring tail = folderName.substr(kPrefix);
    const std::wstring name = SanitiseContainerName(tail);
    if (name.empty()) {
      continue;
    }
    std::wstring folded = name;
    CharLowerBuffW(&folded[0], (DWORD)folded.size());
    if (folded != tail) {
      continue;  // a folder this engine would not open under that same name
    }
    bool listed = false;
    for (const std::wstring& had : *names) {
      listed = listed || SameContainer(had, name);
    }
    for (const std::wstring& had : found) {
      listed = listed || SameContainer(had, name);
    }
    if (!listed) {
      found.push_back(name);
    }
  } while (FindNextFileW(find, &entry));
  FindClose(find);
  std::sort(found.begin(), found.end(), [](const std::wstring& a, const std::wstring& b) {
    return lstrcmpiW(a.c_str(), b.c_str()) < 0;
  });
  names->insert(names->end(), found.begin(), found.end());
}

// An INI that begins with a BOM is kept in Unicode by the profile API, and a container name is text
// the user typed: without it, anything outside the local code page comes back as question marks.
void CreateContainersFile(const std::wstring& path) {
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return;  // another copy got there first; the write that follows tells the story
  }
  const unsigned char bom[] = {0xFF, 0xFE};
  DWORD written = 0;
  WriteFile(file, bom, sizeof(bom), &written, nullptr);
  CloseHandle(file);
}

// The list used to live in the options file, next to the exe, so updating from another copy or
// uninstalling took it away while the profiles stayed on disk. This builds the new file once: the rows
// the old section still has, plus the profiles already on disk -- the folders are what exists, and a
// list that was lost that way comes back instead of hiding data. From then on the file is the menu, so
// removing a row still only takes it out of the menu, as it always did.
void MigrateContainersOnce() {
  const std::wstring path = ContainersPath();
  if (path.empty() || FileExists(path)) {
    return;
  }
  std::vector<std::wstring> names;
  wchar_t settings[MAX_PATH] = {};
  SettingsPath(settings);
  if (settings[0]) {
    wchar_t section[8192] = {};
    const DWORD copied =
        GetPrivateProfileSectionW(kContainersSection, section, ARRAYSIZE(section), settings);
    if (copied != 0) {
      for (const wchar_t* at = section; *at; at += std::wcslen(at) + 1) {
        const std::wstring line(at);
        const std::wstring name = SanitiseContainerName(line.substr(0, line.find(L'=')));
        if (!name.empty()) {
          names.push_back(name);
        }
      }
    }
  }
  AddContainersOnDisk(&names);
  if (names.empty()) {
    return;  // nothing to carry over: the file appears with the first container
  }
  CreateContainersFile(path);
  for (const std::wstring& name : names) {
    WritePrivateProfileStringW(kContainersSection, name.c_str(), L"1", path.c_str());
  }
}

std::vector<std::wstring> ReadContainers() {
  std::vector<std::wstring> names;
  const std::wstring path = ContainersPath();
  if (!path.empty()) {
    wchar_t section[8192] = {};
    const DWORD copied =
        GetPrivateProfileSectionW(kContainersSection, section, ARRAYSIZE(section), path.c_str());
    if (copied != 0) {
      for (const wchar_t* at = section; *at; at += std::wcslen(at) + 1) {
        const std::wstring line(at);
        const std::wstring name = SanitiseContainerName(line.substr(0, line.find(L'=')));
        if (name.empty()) {
          continue;
        }
        bool listed = false;
        for (const std::wstring& had : names) {
          listed = listed || SameContainer(had, name);
        }
        if (!listed) {
          names.push_back(name);
        }
      }
    }
  }
  return names;
}

// The value is never read: the key is the name and the line order is the menu's order.
void RememberContainer(const std::wstring& name) {
  if (name.empty()) {
    return;
  }
  const std::wstring path = ContainersPath();
  if (path.empty()) {
    return;
  }
  if (!FileExists(path)) {
    CreateContainersFile(path);
  }
  WritePrivateProfileStringW(kContainersSection, name.c_str(), L"1", path.c_str());
}

// Firefox gives each container a colour, and the dot beside the name is how a window says which jar
// its page is in. Deriving it from the name keeps that answer the same in every window and stores
// nothing.
COLORREF ContainerColour(const std::wstring& name) {
  static const COLORREF palette[] = {
      RGB(0x37, 0xAD, 0xFF), RGB(0x00, 0xC7, 0x9A), RGB(0x51, 0xCD, 0x00), RGB(0xFF, 0xCB, 0x00),
      RGB(0xFF, 0x9F, 0x00), RGB(0xFF, 0x61, 0x3D), RGB(0xFF, 0x4B, 0xDA), RGB(0xAF, 0x51, 0xF5)};
  unsigned hash = 0;
  for (wchar_t c : name) {
    hash = hash * 31u + (unsigned)(c >= L'a' && c <= L'z' ? c - L'a' + L'A' : c);
  }
  return palette[hash % ARRAYSIZE(palette)];
}

// The menu of the options panel, in the file's order. A .to can name a container that was never added
// here -- the engine opens a profile by asking for it -- so the window's own name is listed too,
// instead of the menu pretending the window is in Default.
std::wstring ContainerOptions() {
  std::wstring html = L"<option value=\"\">Default</option>";
  const std::vector<std::wstring> names = ReadContainers();
  bool listed = g_container.empty();
  for (const std::wstring& name : names) {
    const bool here = SameContainer(name, g_container);
    listed = listed || here;
    html += L"<option value=\"" + EscapeAttribute(name) + L"\"" + (here ? L" selected" : L"") +
            L">" + EscapeAttribute(name) + L"</option>";
  }
  if (!listed) {
    html += L"<option value=\"" + EscapeAttribute(g_container) + L"\" selected>" +
            EscapeAttribute(g_container) + L"</option>";
  }
  html += L"<option value=\"*\">Nuevo&hellip;</option>";
  return html;
}

// The brand line of the bar: the dot and the name of the container the window is in. Default is
// named too -- most windows never asked for a container, and that is exactly the case the line has
// to answer instead of staying blank. Its dot is the neutral one: a palette colour would make the
// default jar look like one somebody created.
std::wstring ContainerBrand() {
  const bool isDefault = g_container.empty();
  const COLORREF dot = isDefault ? RGB(0x5b, 0x6b, 0x7d) : ContainerColour(g_container);
  wchar_t colour[16] = {};
  wsprintfW(colour, L"#%02x%02x%02x", GetRValue(dot), GetGValue(dot), GetBValue(dot));
  return L"<span class=\"dot\" style=\"background:" + std::wstring(colour) + L"\"></span>" +
         (isDefault ? std::wstring(L"Default") : EscapeAttribute(g_container)) + L" &middot; ";
}

// A switch is app-wide: the other copies pick it up from the file instead of keeping their own.
void ShareSettings() {
  CollectInstances();
  for (HWND peer : g_instances) {
    if (peer != g_window) {
      PostMessageW(peer, kHotkeyMessage, kCommandSettings, 0);
    }
  }
}

void SetBlockOverlap(bool on) {
  if (g_blockOverlap == on) {
    return;
  }
  g_blockOverlap = on;
  SaveSettings();
  ShareSettings();
}

void SetPushOthers(bool on) {
  if (g_pushOthers == on) {
    return;
  }
  g_pushOthers = on;
  SaveSettings();
  ShareSettings();
}

void SetStripStays(bool on) {
  if (g_stripStays == on) {
    return;
  }
  g_stripStays = on;
  SaveSettings();
  ShareSettings();
}

void SetStripCloseWindow(bool on) {
  if (g_stripCloseWindow == on) {
    return;
  }
  g_stripCloseWindow = on;
  SaveSettings();
  ShareSettings();
}

void SetKeyRange(int value) {
  const int clamped = value < 0 ? 0 : (value > kKeyRangeMax ? kKeyRangeMax : value);
  if (g_keyRange == clamped && !g_keyRangeLocal) {
    return;
  }
  g_keyRange = clamped;
  g_keyRangeLocal = false;  // the slider is the app-wide control, always
  SaveSettings();
  ShareSettings();
  if (!g_keyColours.empty()) {
    RunColourKey();  // this window re-filters with the new margin straight away
  }
}

// The same value, but this window only: no file, no other copy. No re-filter either: both callers
// open a page right after, and the filter is applied again when that page finishes loading.
void UseStateKeyRange(int value) {
  const int clamped = value < 0 ? 0 : (value > kKeyRangeMax ? kKeyRangeMax : value);
  g_keyRange = clamped;
  g_keyRangeLocal = true;
}

// The notification area. One icon answers for the whole app: the copy that owns Ctrl+Alt+A holds it,
// so eight windows still cost one icon -- the same grouping the taskbar did -- and a click does what
// that chord does. Keeping the window out of the taskbar is a style, not a second window: the engine,
// the colour key and the window geometry never learn about it.

enum TrayMenu : UINT {
  kTrayMenuToggle = 1,
  kTrayMenuNew = 2,
  kTrayMenuQuit = 3,
};

// "3 ventanas" is what says the icon is the app and not one of its windows. The count comes from the
// same enumeration the chord uses, so it is always the copies that exist right now.
void FillTrayTip(wchar_t* tip, size_t length) {
  CollectInstances();
  const size_t count = g_instances.size();
  if (count > 1) {
    StringCchPrintfW(tip, length, L"Tiny Browser - %u ventanas", (unsigned)count);
  } else {
    StringCchCopyW(tip, length, L"Tiny Browser");
  }
}

void UpdateTrayTip() {
  if (!g_trayIconAdded || !g_window) {
    return;
  }
  NOTIFYICONDATAW icon = {};
  icon.cbSize = sizeof(icon);
  icon.hWnd = g_window;
  icon.uID = kTrayId;
  icon.uFlags = NIF_TIP;
  FillTrayTip(icon.szTip, ARRAYSIZE(icon.szTip));
  Shell_NotifyIconW(NIM_MODIFY, &icon);
}

// The tooltip counts the copies, so every copy that appears or disappears tells the one holding the
// icon to count again. This copy is skipped: it is already counted, or already gone.
void RefreshTrayCountEverywhere() {
  CollectInstances();
  for (HWND peer : g_instances) {
    if (peer != g_window) {
      PostMessageW(peer, kHotkeyMessage, kCommandTrayTip, 0);
    }
  }
}

void AddTrayIcon() {
  if (!g_window || g_trayIconAdded) {
    return;
  }
  NOTIFYICONDATAW icon = {};
  icon.cbSize = sizeof(icon);
  icon.hWnd = g_window;
  icon.uID = kTrayId;
  icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  icon.uCallbackMessage = kTrayMessage;
  icon.hIcon = g_trayIcon ? g_trayIcon : LoadIconW(nullptr, IDI_APPLICATION);
  FillTrayTip(icon.szTip, ARRAYSIZE(icon.szTip));
  // Add first, modify second: a shell that already knows this icon (an explorer that came back)
  // answers the add with a failure, and the modify is what puts it in place again.
  if (Shell_NotifyIconW(NIM_ADD, &icon) || Shell_NotifyIconW(NIM_MODIFY, &icon)) {
    g_trayIconAdded = true;
  }
}

bool RemoveTrayIcon() {
  if (!g_trayIconAdded) {
    return false;
  }
  NOTIFYICONDATAW icon = {};
  icon.cbSize = sizeof(icon);
  icon.hWnd = g_window;
  icon.uID = kTrayId;
  Shell_NotifyIconW(NIM_DELETE, &icon);
  g_trayIconAdded = false;
  return true;
}

// A copy with no arguments opens on the bar: there is no page to duplicate, and the bar is what a
// brand new window shows.
void LaunchNewWindow() {
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  ShellExecuteW(nullptr, L"open", exe, L"", nullptr, SW_SHOWNORMAL);
}

// The clipboard, when it holds a link, is the "open this without leaving what I am doing" case:
// the peek hotkey reads it and the same tiny opens as a temporary window.
std::wstring ClipboardText() {
  if (!OpenClipboard(nullptr)) {
    return std::wstring();
  }
  std::wstring text;
  if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
    if (const wchar_t* locked = (const wchar_t*)GlobalLock(data)) {
      text.assign(locked);
      if (text.size() > 2048) {
        text.resize(2048);
      }
      GlobalUnlock(data);
    }
  }
  CloseClipboard();
  return Trim(text);
}

void LaunchPeek(const std::wstring& text) {
  if (text.empty()) {
    return;
  }
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  const std::wstring arguments = L"--peek \"" + text + L"\"";
  ShellExecuteW(nullptr, L"open", exe, arguments.c_str(), nullptr, SW_SHOWNORMAL);
}

// A composite .to opens one window per slot: the process that got the file keeps slot0 and starts
// the rest, each with --slot N, so every window applies its own section and its own container.
void LaunchStateSlot(const std::wstring& path, int slot) {
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  const std::wstring arguments = L"--slot " + std::to_wstring(slot) + L" \"" + path + L"\"";
  ShellExecuteW(nullptr, L"open", exe, arguments.c_str(), nullptr, SW_SHOWNORMAL);
}

void CloseEveryInstance() {
  CollectInstances();
  for (HWND peer : g_instances) {
    PostMessageW(peer, WM_CLOSE, 0, 0);
  }
}

void ShowTrayMenu() {
  if (!g_window) {
    return;
  }
  // Same direction as the chord, so a No ocultable copy does not keep the menu saying "Ocultar
  // todas" while everything it could hide is already gone.
  const bool anyVisible = AnyHideableInstanceVisible();
  HMENU menu = CreatePopupMenu();
  if (!menu) {
    return;
  }
  AppendMenuW(menu, MF_STRING, kTrayMenuToggle, anyVisible ? L"Ocultar todas" : L"Mostrar todas");
  AppendMenuW(menu, MF_STRING, kTrayMenuNew, L"Ventana nueva");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kTrayMenuQuit, L"Salir");
  POINT at = {};
  GetCursorPos(&at);
  // The menu belongs to this thread, and handing it the foreground first is what makes a click
  // anywhere else close it instead of leaving it on screen.
  SetForegroundWindow(g_window);
  const UINT chosen = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, at.x,
                                     at.y, 0, g_window, nullptr);
  DestroyMenu(menu);
  PostMessageW(g_window, WM_NULL, 0, 0);
  if (chosen == kTrayMenuToggle) {
    ToggleAllInstances();
    UpdateTrayTip();
  } else if (chosen == kTrayMenuNew) {
    LaunchNewWindow();
  } else if (chosen == kTrayMenuQuit) {
    CloseEveryInstance();
  }
}

void OnTrayMessage(LPARAM lparam) {
  const UINT event = LOWORD(lparam);
  if (event == WM_LBUTTONUP) {
    ToggleAllInstances();
    UpdateTrayTip();
  } else if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU) {
    ShowTrayMenu();
  }
}

// The switch is app-wide, so every copy obeys it; the icon is not, and only the copy that owns the
// chord may hold it. That is what keeps one icon when another window turns the option on.
void ApplyTrayMode() {
  if (!g_window) {
    return;
  }
  const LONG_PTR style = GetWindowLongPtrW(g_window, GWL_EXSTYLE);
  // Pinned follows the app's own rule. Unpinned is a normal window and asks for a taskbar button and
  // a place in Alt+Tab whatever the tray option says: with a maximised window over it, that button is
  // the only way back.
  const bool toolWindow = (g_pinned && g_trayOnly) || g_peek;
  LONG_PTR wanted = toolWindow ? (style | WS_EX_TOOLWINDOW) : (style & ~WS_EX_TOOLWINDOW);
  wanted = g_pinned ? (wanted & ~WS_EX_APPWINDOW) : (wanted | WS_EX_APPWINDOW);
  if (wanted != style) {
    SetWindowLongPtrW(g_window, GWL_EXSTYLE, wanted);
    // The shell reads that style when a window shows, so a live switch needs one hide/show cycle.
    // Focus is only taken back when this window was the one in front.
    if (IsWindowVisible(g_window)) {
      const bool wasFocused = GetForegroundWindow() == g_window;
      HideInstance(true);  // the style cycle, not the chord: the gate would leave the shell behind
      ShowInstance(wasFocused);
    }
  }
  if (g_peek) {
    return;  // a peek is temporary: the icon belongs to the windows that stay
  }
  if (!g_trayOnly) {
    RemoveTrayIcon();
    return;
  }
  if (!WeOwnTheChord()) {
    return;
  }
  AddTrayIcon();
  UpdateTrayTip();
}

void SetTrayOnly(bool on) {
  if (g_trayOnly == on) {
    return;
  }
  g_trayOnly = on;
  SaveSettings();
  ShareSettings();
  ApplyTrayMode();
}

bool g_ctrlDown = false;
bool g_altDown = false;
bool g_shiftDown = false;
// Auto-repeat guard per chord. It lives here, not inside the hook, because a window that starts with
// the keys already held has to be told about them (see SeedHotkeyState).
bool g_hotkeyDown[kHotkeyCount] = {};
// The same guard for the ten number chords, which are not in kHotkeys: the listener owns their
// plain form, so the hook only ever sees them with Shift down.
bool g_shortcutDown[10] = {};

// A window born while Ctrl+Alt (and maybe the letter) are already held never sees those keydowns:
// without this, the copy opened by the first Ctrl+Alt+D answers nothing until the user lets go and
// presses the chord again.
void SeedHotkeyState() {
  g_ctrlDown = (GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0 ||
               (GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0;
  g_altDown = (GetAsyncKeyState(VK_LMENU) & 0x8000) != 0 ||
              (GetAsyncKeyState(VK_RMENU) & 0x8000) != 0;
  g_shiftDown = (GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0 ||
                (GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0;
  for (int i = 0; i < kHotkeyCount; ++i) {
    g_hotkeyDown[i] = (GetAsyncKeyState((int)kHotkeys[i].key) & 0x8000) != 0;
  }
  for (int digit = 0; digit < 10; ++digit) {
    g_shortcutDown[digit] = (GetAsyncKeyState(L'0' + digit) & 0x8000) != 0;
  }
}

bool HotkeyChordPressed(UINT key) {
  // Locked here instead of through GetAsyncKeyState, which does not report the injected
  // modifier state reliably while the hook is running.
  if (!g_ctrlDown || !g_altDown) {
    return false;
  }
  for (const HotkeyChord& chord : kHotkeys) {
    if (chord.key == key) {
      return true;
    }
  }
  return false;
}

// With several windows on screen a shortcut has to mean the one you are using. With a single
// window it keeps working from anywhere, which is how it behaved before clones existed.
int g_instanceCount = 0;

bool HotkeysApplyHere() {
  const HWND front = GetForegroundWindow();
  if (front && (front == g_window || IsChild(g_window, front))) {
    return true;
  }
  g_instanceCount = 0;
  EnumWindows(
      [](HWND window, LPARAM) -> BOOL {
        wchar_t name[64] = {};
        if (GetClassNameW(window, name, 64) > 0 && std::wcscmp(name, kWindowClass) == 0) {
          if (++g_instanceCount > 1) {
            return FALSE;  // two is all we need to know
          }
        }
        return TRUE;
      },
      0);
  return g_instanceCount <= 1;
}

bool BarIsAbove() {
  for (HWND window = GetTopWindow(nullptr); window; window = GetWindow(window, GW_HWNDNEXT)) {
    if (!IsWindowVisible(window)) {
      continue;
    }
    if (window == g_window) {
      return false;
    }
    wchar_t name[64] = {};
    if (GetClassNameW(window, name, ARRAYSIZE(name)) &&
        (lstrcmpiW(name, L"Shell_TrayWnd") == 0 ||
         lstrcmpiW(name, L"Shell_SecondaryTrayWnd") == 0)) {
      return true;
    }
  }
  return false;
}


// The bar is topmost too, and the shell reorders it a few milliseconds AFTER it reports the
// activation, so raising at that instant is usually too early and the bar stays in front until
// the next pass. These short passes are what win the race; each one only touches the z-order
// while the bar is really in front, so nothing moves when there is nothing to fix.
void KeepOverBar() {
  // An unpinned window goes behind what is in front, which is exactly what unpinning asked for.
  if (!g_pinned) {
    return;
  }
  // If the shell was quicker than its own event, the bar is already in front and this pass wins
  // right away.
  if (BarIsAbove()) {
    SetWindowPos(g_window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  }
  g_topmostRetries = 8;
  SetTimer(g_window, kTopmostTimer, 15, nullptr);
}

// A click on the bar is the reported case; a click on the desktop reorders the bar the same way,
// without anything of tiny being minimised. Another app, the Start menu and the notification
// panel are not answered, so the system keeps the z-order it gave them.
bool BringsTheBarForward(const wchar_t* name) {
  return lstrcmpiW(name, L"Shell_TrayWnd") == 0 ||
         lstrcmpiW(name, L"Shell_SecondaryTrayWnd") == 0 ||
         lstrcmpiW(name, L"Progman") == 0 || lstrcmpiW(name, L"WorkerW") == 0;
}

void CALLBACK OnForegroundChanged(HWINEVENTHOOK, DWORD event, HWND window, LONG object,
                                  LONG child, DWORD, DWORD) {
  if (event != EVENT_SYSTEM_FOREGROUND || window == nullptr || object != OBJID_WINDOW ||
      child != CHILDID_SELF || g_window == nullptr || !IsWindowVisible(g_window)) {
    return;
  }
  wchar_t name[64] = {};
  if (!GetClassNameW(window, name, ARRAYSIZE(name)) || !BringsTheBarForward(name)) {
    return;
  }
  KeepOverBar();
}

// Win+D minimises every window and the bar ends up in front on that same pass. It is answered
// here too because the desktop's own window is not always the one that takes the foreground.
void CALLBACK OnMinimizeStart(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG child,
                              DWORD, DWORD) {
  if (event != EVENT_SYSTEM_MINIMIZESTART || window == nullptr || object != OBJID_WINDOW ||
      child != CHILDID_SELF || g_window == nullptr || !IsWindowVisible(g_window)) {
    return;
  }
  KeepOverBar();
}

LRESULT CALLBACK LowLevelKeyboard(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION) {
    const auto* key = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
    const bool pressed = wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN;
    if (g_picking && pressed && key->vkCode == VK_ESCAPE) {
      PostMessageW(g_window, kHotkeyMessage, kCommandPickCancel, 0);
      return 1;
    }

    switch (key->vkCode) {
      case VK_LCONTROL:
      case VK_RCONTROL:
      case VK_CONTROL:
        g_ctrlDown = pressed;
        break;
      case VK_LMENU:
      case VK_RMENU:
      case VK_MENU:
        g_altDown = pressed;
        break;
      case VK_LSHIFT:
      case VK_RSHIFT:
      case VK_SHIFT:
        g_shiftDown = pressed;
        break;
      default:
        break;
    }

    // Ctrl+Alt+plus / minus walk the fade five points at a time. Same target rule as the pass: the
    // copy the pointer is on, or the one in front, so a ghost under the cursor fades in place.
    if (key->vkCode == VK_OEM_PLUS || key->vkCode == VK_ADD || key->vkCode == VK_OEM_MINUS ||
        key->vkCode == VK_SUBTRACT) {
      if (!pressed) {
        return CallNextHookEx(nullptr, code, wparam, lparam);
      }
      if (g_ctrlDown && g_altDown) {
        POINT at = {};
        GetCursorPos(&at);
        const HWND under = TopWindowAt(at);
        const bool mine = under == g_window || under == g_stripWindow || under == g_haloWindow ||
                          (under && GetWindow(under, GW_OWNER) == g_window);
        if (IsWindowVisible(g_window) && (mine || GetForegroundWindow() == g_window)) {
          const bool more = key->vkCode == VK_OEM_PLUS || key->vkCode == VK_ADD;
          PostMessageW(g_window, kHotkeyMessage, more ? kHotkeyAlphaUp : kHotkeyAlphaDown, 0);
          return 1;
        }
      }
      return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    // Ctrl+Alt+Shift+0..9 keeps this window as shortcuts\<digit>.to. Only the copy the chord applies
    // to swallows the key; the rest let it through, or the copy in front never sees the press. The
    // digits are not in kHotkeys, so Ctrl+Alt+digit still reaches the listener, which owns it.
    if (key->vkCode >= L'0' && key->vkCode <= L'9') {
      const int digit = (int)(key->vkCode - L'0');
      if (!pressed) {
        g_shortcutDown[digit] = false;
      } else if (g_ctrlDown && g_altDown && g_shiftDown) {
        const bool first = !g_shortcutDown[digit];
        g_shortcutDown[digit] = true;
        if (IsWindowVisible(g_window) && HotkeysApplyHere()) {
          if (first) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeySaveShortcut + (UINT)digit, 0);
          }
          return 1;
        }
      }
      return CallNextHookEx(nullptr, code, wparam, lparam);
    }

    for (int i = 0; i < kHotkeyCount; ++i) {
      const HotkeyChord& chord = kHotkeys[i];
      if (key->vkCode != chord.key) {
        continue;
      }
      if (!pressed) {
        g_hotkeyDown[i] = false;
      } else if (!g_hotkeyDown[i]) {  // ignore auto-repeat
        g_hotkeyDown[i] = true;
        if (!HotkeyChordPressed(chord.key)) {
          break;
        }
        if (chord.id == kHotkeyPick) {
          // Arming belongs to one window: the one in front takes it, and once armed it can still be
          // cancelled from anywhere, because with the mouse captured another app may be in front.
          if (g_picking || HotkeysApplyHere()) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeyPick, 0);
            return 1;
          }
          break;
        }
        if (chord.id == kHotkeyHide) {
          // App-wide, so it no longer depends on which copy is in front. The hook chain stops at
          // the first hook that swallows the key, so a copy that does not own the chord must let it
          // through: swallowing it here would hide the press from the owner and nothing would
          // happen at all.
          if (WeOwnTheChord()) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeyHide, 0);
            return 1;
          }
          break;
        }
        if (chord.id == kHotkeyOne) {
          // One window at a time, but still app-wide: only the owner acts, and it decides from the
          // flags of every copy. Same hook-chain rule as Ctrl+Alt+A -- a copy that does not act has
          // to let the key through or the owner never sees the press.
          if (WeOwnTheChord()) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeyOne, 0);
            return 1;
          }
          break;
        }
        if (chord.id == kHotkeyPass) {
          // Only the copy the pointer is on toggles the pass: with clicks passing through, that is
          // the one the user is pointing at, and it is usually not the foreground window. The strip
          // and the resize band are owned by it, so pointing at them counts as pointing at the window.
          POINT at = {};
          GetCursorPos(&at);
          const HWND under = TopWindowAt(at);
          const bool mine = under == g_window || under == g_stripWindow || under == g_haloWindow ||
                            (under && GetWindow(under, GW_OWNER) == g_window);
          if (IsWindowVisible(g_window) && (mine || GetForegroundWindow() == g_window)) {
            PostMessageW(g_window, kHotkeyMessage, kHotkeyPass, 0);
            return 1;
          }
          break;
        }
        // The per-window chords keep their rule, and a hidden window stays deaf to them: acting on
        // something nobody can see reads as a shortcut that does nothing.
        if (IsWindowVisible(g_window) && HotkeysApplyHere()) {
          // Only post from here: the hook must return fast or Windows drops it.
          PostMessageW(g_window, kHotkeyMessage, chord.id, 0);
          return 1;
        }
      }
      break;
    }
  }
  return CallNextHookEx(nullptr, code, wparam, lparam);
}



// The resize lives mostly OUTSIDE the visible shape: a halo this wide, in layout pixels, plus the
// first pixel inside the edge (kHaloInner), so the border the pointer lands on is grabbable too.
constexpr int kHalo = 4;
// The first layout pixel inside the visible edge is a handle too: that is the pixel the pointer
// lands on when it is "on the border", and the window owns it, so the cursor can stay stable there.
constexpr int kHaloInner = 1;
// How much of the border at a square corner is diagonal, measured along each side from the vertex.
constexpr int kCornerGrab = 30;
// A normal within this slope of an axis is that axis: tan(22.5 degrees), the sectors Windows uses
// for its own sizing borders.
constexpr double kAxisNormal = 0.4142135623730950;

extern HWND g_stripWindow;  // the floating strip is this window's own surface

// The centre of the corner the point belongs to, or false when it is not in a corner square.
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
  const double ax = std::fabs(static_cast<double>(x - centreX)) / radius;
  const double ay = std::fabs(static_cast<double>(y - centreY)) / radius;
  const double q = std::pow(ax, kCornerExponent) + std::pow(ay, kCornerExponent);
  *inside = q <= 1.0;
  const double gx = std::pow(ax, kCornerExponent - 1.0);
  const double gy = std::pow(ay, kCornerExponent - 1.0);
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
  const int radius = VisibleCornerRadiusPx();
  const int halo = ScaleForDpi(kHalo, WindowDpi(g_window));
  const int inner = ScaleForDpi(kHaloInner, WindowDpi(g_window));
  const int grab = ScaleForDpi(kCornerGrab, WindowDpi(g_window));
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
constexpr int kWindowMargin = 2;
constexpr int kWindowGap = kWindowMargin * 2;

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
struct Escape {
  bool horizontal;
  bool forward;  // right or down
  int travel;
};

Escape ChooseEscape(const RECT& rect, const RECT& mover, int forcedAxis) {
  const int overlapX = (rect.right < mover.right ? rect.right : mover.right) -
                       (rect.left > mover.left ? rect.left : mover.left);
  const int overlapY = (rect.bottom < mover.bottom ? rect.bottom : mover.bottom) -
                       (rect.top > mover.top ? rect.top : mover.top);
  Escape escape = {};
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

RECT AfterEscape(const RECT& rect, const Escape& escape) {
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
      const Escape shortest = ChooseEscape(pending[i], movers[m], -1);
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
    SetWindowPos(neighbour.window, nullptr, pending[i].left, pending[i].top, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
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
    if (g_picking) {
      // The window holds the capture, so every click on the desktop arrives here: the press is the
      // colour, the right button (or Escape) gives up, and nothing reaches the app below.
      if (wparam == WM_MOUSEMOVE) {
        RefreshPickPreview(point);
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
      return 1;  // the page or the window behind never sees this press
    }
    if (wparam == WM_LBUTTONUP && g_dragActive) {
      g_dragActive = false;
      g_dragMoves = false;
      g_resizeEdge[0] = 0;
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
HaloShape g_haloShape;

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
  const double exponent = 2.0 / kCornerExponent;
  constexpr int steps = 48;
  points.reserve(4 * (steps + 1));
  auto arc = [&](double centreX, double centreY, double from, double to) {
    for (int i = 0; i <= steps; ++i) {
      const double angle = from + (to - from) * i / steps;
      const double c = std::cos(angle);
      const double s = std::sin(angle);
      const double x = centreX + radius * (c < 0 ? -1 : 1) * std::pow(std::fabs(c), exponent);
      const double y = centreY + radius * (s < 0 ? -1 : 1) * std::pow(std::fabs(s), exponent);
      points.push_back({static_cast<LONG>(std::lround(x)), static_cast<LONG>(std::lround(y))});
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
    if (g_haloWindow) {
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
      ShowWindow(g_haloWindow, SW_HIDE);
      return;
    }
    g_haloShape = HaloShape{width, height, radius, halo, dpi, true};
  }
  if (!IsWindowVisible(g_haloWindow)) {
    ShowWindow(g_haloWindow, SW_SHOWNOACTIVATE);
  }
}


void ResetFit() {
  g_fitPass = 0;
  g_widestSeen = 0;
  g_bodyFont = 0.0;
}

void StartFit() {
  // The bar is laid out for the raw window: fitting it would scale its own controls along with
  // the name of the field, which is not what a browser chrome should do when it grows.
  if (g_showingBar) {
    return;
  }
  ResetFit();
  if (g_stateZoom > 0) {
    // Restored from a .to: the zoom in the file is the whole point, so the page is not measured.
    // It holds while the window is resized too, and the fit takes over again the next time an
    // address is opened. The corner takes the same zoom, which is the one the snapshot had.
    if (g_controller) {
      g_cornerZoom = g_stateZoom / 1000.0;
      g_controller->put_ZoomFactor(g_cornerZoom);
      ApplyPageCorner();
    }
    return;
  }
  SetTimer(g_window, kFitTimer, kFitDelayFirst, nullptr);
}
void OnFitTimer() {
  FitPageWidth();
  if (++g_fitPass < kFitPasses) {
    SetTimer(g_window, kFitTimer, kFitDelayNext, nullptr);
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
constexpr wchar_t kStateHeader[] = L"tiny";
constexpr wchar_t kSlotSectionFormat[] = L"slot%d";
constexpr int kMaxSlots = 16;
constexpr wchar_t kStateFileExtension[] = L".to";
constexpr wchar_t kStateProgId[] = L"TinyBrowser.to";
// The id this app wrote before the product had a name. Registry key names are case-insensitive, so
// this is the same key as the one above and only the text of these two strings differs: an older
// install's `.to` value still says this one, so it has to count as ours when re-taking the extension.
constexpr wchar_t kLegacyStateProgId[] = L"tinybrowser.to";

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

bool IsStatePath(const std::wstring& text) {
  const size_t length = std::wcslen(kStateFileExtension);
  if (text.size() <= length) {
    return false;
  }
  return lstrcmpiW(text.c_str() + text.size() - length, kStateFileExtension) == 0;
}

// A snapshot may come from a bigger monitor, or from a spot this desktop no longer has: the
// rectangle is pulled back inside the desktop instead of opening a window nothing could reach.
RECT KeepOnDesktop(const RECT& wanted) {
  RECT desktop = {};
  DesktopBounds(&desktop);
  int width = wanted.right - wanted.left;
  int height = wanted.bottom - wanted.top;
  const int desktopWidth = desktop.right - desktop.left;
  const int desktopHeight = desktop.bottom - desktop.top;
  if (width > desktopWidth) width = desktopWidth;
  if (height > desktopHeight) height = desktopHeight;
  if (width < kMinWidth) width = kMinWidth;
  if (height < kMinHeight) height = kMinHeight;
  int left = wanted.left;
  int top = wanted.top;
  if (left + width > desktop.right) left = desktop.right - width;
  if (top + height > desktop.bottom) top = desktop.bottom - height;
  if (left < desktop.left) left = desktop.left;
  if (top < desktop.top) top = desktop.top;
  const RECT clamped = {left, top, left + width, top + height};
  return clamped;
}

// KeyColours is a comma separated list of the same decimal numbers KeyColour has always carried.
void ParseColourList(const wchar_t* text, std::vector<COLORREF>* colours) {
  colours->clear();
  const wchar_t* at = text;
  while (*at && colours->size() < kKeyColourMax) {
    wchar_t* end = nullptr;
    const unsigned long value = std::wcstoul(at, &end, 10);
    if (end == at) {
      break;  // nothing that looks like a number: the rest of the line is not ours
    }
    colours->push_back((COLORREF)value);
    at = end;
    while (*at == L',' || *at == L' ') {
      ++at;
    }
  }
}

bool ReadStateSection(const std::wstring& path, const wchar_t* section, TinyState* state) {
  if (!state || path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return false;
  }
  wchar_t url[2048] = {};
  if (!GetPrivateProfileStringW(section, L"Url", L"", url, ARRAYSIZE(url), path.c_str())) {
    return false;  // no such section: not one of ours
  }
  state->url = url;
  const int left = (int)GetPrivateProfileIntW(section, L"Left", 0, path.c_str());
  const int top = (int)GetPrivateProfileIntW(section, L"Top", 0, path.c_str());
  const int width = (int)GetPrivateProfileIntW(section, L"Width", 0, path.c_str());
  const int height = (int)GetPrivateProfileIntW(section, L"Height", 0, path.c_str());
  state->hasRect = width >= kMinWidth && height >= kMinHeight;
  if (state->hasRect) {
    state->rect.left = left;
    state->rect.top = top;
    state->rect.right = left + width;
    state->rect.bottom = top + height;
  }
  wchar_t colours[512] = {};
  GetPrivateProfileStringW(section, L"KeyColours", L"", colours, ARRAYSIZE(colours), path.c_str());
  ParseColourList(colours, &state->keyColours);
  if (state->keyColours.empty() &&
      GetPrivateProfileIntW(section, L"Keyed", 0, path.c_str()) != 0) {
    // Saved before the list existed: one colour, and nothing else.
    state->keyColours.push_back(
        (COLORREF)GetPrivateProfileIntW(section, L"KeyColour", 0, path.c_str()));
  }
  const int range = (int)GetPrivateProfileIntW(section, L"KeyRange", kKeyRangeMax + 1, path.c_str());
  state->keyRange = range <= kKeyRangeMax ? range : -1;
  // Wider than the fit's own limits on purpose: Ctrl+wheel can zoom a page past 100 %, and a state
  // that cannot remember that would come back looking nothing like it was saved.
  const int zoom = (int)GetPrivateProfileIntW(section, L"Zoom", 0, path.c_str());
  if (zoom >= 50 && zoom <= 5000) {
    state->zoom = zoom;
  }
  // Older snapshots say nothing about the pin: they open pinned, which was the only behaviour then.
  const int pinned = (int)GetPrivateProfileIntW(section, L"Pinned", (UINT)-1, path.c_str());
  state->pinned = (pinned == 0 || pinned == 1) ? pinned : -1;
  // Older snapshots say nothing about the corners: the window opens with the rectangle it had.
  const int radius = (int)GetPrivateProfileIntW(section, L"Radius", (UINT)-1, path.c_str());
  state->radius = (radius >= 0 && radius <= kCornerMax) ? radius : -1;
  // Older snapshots say nothing about hiding: the window keeps its own answer.
  const int noHide = (int)GetPrivateProfileIntW(section, L"NoHide", (UINT)-1, path.c_str());
  state->noHide = (noHide == 0 || noHide == 1) ? noHide : -1;
  // Older snapshots say nothing about the ghost: the window keeps its fade and its mouse.
  const int alpha = (int)GetPrivateProfileIntW(section, L"Alpha", (UINT)-1, path.c_str());
  state->alpha = (alpha >= 20 && alpha <= 100) ? alpha : -1;
  const int pass = (int)GetPrivateProfileIntW(section, L"Pass", (UINT)-1, path.c_str());
  state->pass = (pass == 0 || pass == 1) ? pass : -1;
  const int flip = (int)GetPrivateProfileIntW(section, L"Flip", 0, path.c_str());
  state->flip = (flip >= 0 && flip <= 3) ? flip : 0;
  // A snapshot without Container was taken before containers existed, which is the Default profile. A
  // name a folder would reject is folded the way the panel folds what the user types.
  wchar_t container[128] = {};
  GetPrivateProfileStringW(section, L"Container", L"", container, ARRAYSIZE(container), path.c_str());
  state->container = SanitiseContainerName(container);
  return !state->url.empty();
}

// Every [slotN] the file carries, in order, up to the first missing one. The [tiny] header has to
// be there: a file with slots but without it is not a tiny object. A file that only carries the old
// [tiny] section, with no slots, is not read either.
bool ReadStates(const std::wstring& path, std::vector<TinyState>* states) {
  if (!states) {
    return false;
  }
  states->clear();
  wchar_t header[16] = {};
  if (GetPrivateProfileStringW(kStateHeader, L"Version", L"", header, ARRAYSIZE(header),
                               path.c_str()) == 0) {
    return false;  // no [tiny] header: not one of ours
  }
  for (int index = 0; index < kMaxSlots; ++index) {
    wchar_t section[16] = {};
    wsprintfW(section, kSlotSectionFormat, index);
    TinyState state;
    if (!ReadStateSection(path, section, &state)) {
      break;
    }
    states->push_back(std::move(state));
  }
  return !states->empty();
}

// One slot as it goes into the file, and as a linked window hands it to the one that saves: the same
// keys Ctrl+Alt+G has always written, without the section header.
std::wstring StateFields(const TinyState& state) {
  std::wstring text = L"Version=1\r\n";
  auto append = [&text](const wchar_t* key, const std::wstring& value) {
    text += key;
    text += L'=';
    text += value;
    text += L"\r\n";
  };
  auto appendNumber = [&append](const wchar_t* key, int value) {
    wchar_t number[16] = {};
    wsprintfW(number, L"%d", value);
    append(key, number);
  };
  append(L"Url", state.url);
  if (state.hasRect) {
    appendNumber(L"Left", (int)state.rect.left);
    appendNumber(L"Top", (int)state.rect.top);
    appendNumber(L"Width", (int)(state.rect.right - state.rect.left));
    appendNumber(L"Height", (int)(state.rect.bottom - state.rect.top));
  }
  if (state.zoom > 0) {
    appendNumber(L"Zoom", state.zoom);
  }
  // Default writes nothing: a window that never asked for a container leaves the key out.
  if (!state.container.empty()) {
    append(L"Container", state.container);
  }
  appendNumber(L"Keyed", state.keyColours.empty() ? 0 : 1);
  if (!state.keyColours.empty()) {
    std::wstring list;
    for (COLORREF colour : state.keyColours) {
      if (!list.empty()) {
        list += L',';
      }
      wchar_t number[16] = {};
      wsprintfW(number, L"%u", (unsigned)colour);
      list += number;
    }
    append(L"KeyColours", list);
  }
  appendNumber(L"KeyRange", state.keyRange);
  appendNumber(L"Pinned", state.pinned == 0 ? 0 : 1);
  // Always written, zero included: a snapshot taken square has to come back square.
  appendNumber(L"Radius", state.radius);
  appendNumber(L"NoHide", state.noHide != 0 ? 1 : 0);
  appendNumber(L"Flip", state.flip);
  // Written always, like the flip: a window saved ghost comes back ghost, and a normal one normal.
  appendNumber(L"Alpha", state.alpha < 0 ? 100 : state.alpha);
  appendNumber(L"Pass", state.pass > 0 ? 1 : 0);
  return text;
}

// The file is written whole: a key the snapshot does not carry cannot survive from an older save.
// Unicode with a BOM because that is what the profile calls read back as wide text; the file is
// written here, not key by key, so a slot that came from another window lands exactly as it was.
bool WriteStateBodies(const std::wstring& path, const std::vector<std::wstring>& bodies) {
  if (path.empty() || bodies.empty()) {
    return false;
  }
  std::wstring text;
  text += L'\uFEFF';
  // The header names the file before any slot: a tiny object, not another .ini with the same keys.
  text += L'[';
  text += kStateHeader;
  text += L"]\r\nVersion=1\r\n\r\n";
  for (size_t index = 0; index < bodies.size(); ++index) {
    wchar_t section[16] = {};
    wsprintfW(section, kSlotSectionFormat, (int)index);
    text += L'[';
    text += section;
    text += L"]\r\n";
    text += bodies[index];
    if (!text.empty() && text.back() != L'\n') {
      text += L"\r\n";
    }
    text += L"\r\n";
  }
  DeleteFileW(path.c_str());
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD written = 0;
  const DWORD bytes = (DWORD)(text.size() * sizeof(wchar_t));
  const BOOL ok = WriteFile(file, text.c_str(), bytes, &written, nullptr);
  CloseHandle(file);
  if (!ok || written != bytes) {
    return false;
  }
  return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool WriteState(const std::wstring& path, const TinyState& state) {
  return WriteStateBodies(path, {StateFields(state)});
}

// The folder the last .to came from, kept for this run only: which file is in use is the file's
// own business, and the options file is not the place to remember it.
std::wstring g_stateFolder;

void RememberStateFolder(const std::wstring& path) {
  const size_t slash = path.find_last_of(static_cast<wchar_t>(92));
  if (slash != std::wstring::npos) {
    g_stateFolder = path.substr(0, slash);
  }
}

// The suggested name is the site's own, so a folder of them reads as the sites it holds.
std::wstring NameFromUrl(const std::wstring& url) {
  size_t start = url.find(L"://");
  start = start == std::wstring::npos ? 0 : start + 3;
  const size_t end = url.find_first_of(L"/?#", start);
  std::wstring name =
      url.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
  if (name.compare(0, 4, L"www.") == 0) {
    name = name.substr(4);
  }
  for (size_t i = 0; i < name.size(); ++i) {
    const wchar_t ch = name[i];
    // What Windows refuses in a file name, the path separator included.
    if (ch < 32 || ch == L':' || ch == L'*' || ch == L'?' || ch == L'"' || ch == L'<' ||
        ch == L'>' || ch == L'|' || ch == L'/' || ch == static_cast<wchar_t>(92)) {
      name[i] = L'_';
    }
  }
  if (name.empty()) {
    name = L"tiny";
  }
  name += kStateFileExtension;
  return name;
}

bool AskStateToSave(wchar_t* path, DWORD size, const std::wstring& suggested,
                    const std::wstring& folder) {
  lstrcpynW(path, suggested.c_str(), (int)size);
  OPENFILENAMEW dialog = {};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = g_window;
  dialog.lpstrFilter = L"tiny object (*.to)\0*.to\0Todos los archivos\0*.*\0";
  dialog.lpstrFile = path;
  dialog.nMaxFile = size;
  dialog.lpstrDefExt = L"to";
  dialog.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
  dialog.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  // The file dialog is an ordinary window and this one is always on top: it steps down while the
  // dialog is open, or it would sit over the very fields being typed in.
  SetWindowPos(g_window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  const BOOL picked = GetSaveFileNameW(&dialog);
  SetWindowPos(g_window, g_pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  return picked == TRUE;
}

bool AskStateToOpen(wchar_t* path, DWORD size, const std::wstring& folder) {
  path[0] = 0;
  OPENFILENAMEW dialog = {};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = g_window;
  dialog.lpstrFilter = L"tiny object (*.to)\0*.to\0Todos los archivos\0*.*\0";
  dialog.lpstrFile = path;
  dialog.nMaxFile = size;
  dialog.lpstrDefExt = L"to";
  dialog.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  // The file dialog is an ordinary window and this one is always on top: it steps down while the
  // dialog is open, or it would sit over the very fields being typed in.
  SetWindowPos(g_window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  const BOOL picked = GetOpenFileNameW(&dialog);
  SetWindowPos(g_window, g_pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  return picked == TRUE;
}

// Installing is copying this exe into the user's own folder, putting that folder on the PATH so the
// command exists, and pointing the .to association at the copy. Every write goes to HKCU or to the
// user's profile, so none of it needs admin rights and none of it touches other accounts.
std::wstring CurrentExe() {
  wchar_t path[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) {
    return std::wstring();
  }
  return path;
}

// Under the vendor folder, and in a folder of its own: %LOCALAPPDATA%\tinybrowser is the WebView2
// profile, which is logins and cookies, not the program.
std::wstring InstallFolder() {
  wchar_t base[MAX_PATH] = {};
  if (!GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH)) {
    return std::wstring();
  }
  return std::wstring(base) + L"\\Unresolute\\tinybrowser";
}

// Named tiny.exe on purpose: Win+R looks for an executable on the PATH, and this is the name the
// command is meant to have.
std::wstring InstalledExe() {
  const std::wstring folder = InstallFolder();
  return folder.empty() ? std::wstring() : folder + L"\\tiny.exe";
}

bool FileExists(const std::wstring& path) {
  return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool IsInstalled() { return FileExists(InstalledExe()); }

// Ctrl+Alt+0..9, from any program: bring back the snapshot that number kept. No file, nothing.
void OpenShortcut(int number) {
  const std::wstring path = ShortcutPath(number, false);
  if (!FileExists(path)) {
    return;
  }
  wchar_t exe[MAX_PATH] = {};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) {
    return;
  }
  const std::wstring arguments = L"\"" + path + L"\"";
  ShellExecuteW(nullptr, L"open", exe, arguments.c_str(), nullptr, SW_SHOWNORMAL);
}

std::wstring AssociationExe() { return IsInstalled() ? InstalledExe() : CurrentExe(); }

// The version a file reports out of its own resource. The installed copy is a different build, so
// nothing in this process knows its number: it has to be read from where Explorer reads it too.
bool FileVersionOf(const std::wstring& path, DWORDLONG* packed, std::wstring* text) {
  *packed = 0;
  text->clear();
  if (path.empty()) {
    return false;
  }
  DWORD ignored = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
  if (size == 0) {
    return false;
  }
  std::vector<BYTE> data(size, 0);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) {
    return false;
  }
  VS_FIXEDFILEINFO* info = nullptr;
  UINT bytes = 0;
  if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &bytes) || !info ||
      bytes < sizeof(VS_FIXEDFILEINFO)) {
    return false;
  }
  *packed = ((DWORDLONG)info->dwFileVersionMS << 32) | info->dwFileVersionLS;
  wchar_t buffer[64] = {};
  wsprintfW(buffer, L"%u.%u.%u", (unsigned)HIWORD(info->dwFileVersionMS),
            (unsigned)LOWORD(info->dwFileVersionMS), (unsigned)HIWORD(info->dwFileVersionLS));
  *text = buffer;
  return true;
}

// The numbers this build carries, in the same shape the resource reports them.
DWORDLONG CurrentVersionPacked() {
  return ((DWORDLONG)TINY_VERSION_MAJOR << 48) | ((DWORDLONG)TINY_VERSION_MINOR << 32) |
         ((DWORDLONG)TINY_VERSION_PATCH << 16) | (DWORDLONG)TINY_VERSION_BUILD;
}

// The update story in one place: the panel gets a word for its button and a line for the versions,
// chosen by comparing the installed copy's number with this build's. Equal numbers offer a reinstall,
// an older copy an update, and a newer one is named instead of being written over without saying so.
SetupInfo DescribeSetup() {
  SetupInfo info;
  info.installed = IsInstalled();
  const std::wstring build = TINY_VERSION_WIDE;
  if (!info.installed) {
    info.action = L"Instalar";
    info.note = L"esta build " + build;
    return info;
  }
  DWORDLONG installed = 0;
  std::wstring installedText;
  if (!FileVersionOf(InstalledExe(), &installed, &installedText)) {
    info.action = L"Instalar";
    info.note = L"instalada sin version";
    return info;
  }
  if (installed == CurrentVersionPacked()) {
    info.action = L"Reinstalar";
    info.note = L"instalada " + installedText;
  } else {
    info.action = installed < CurrentVersionPacked() ? L"Actualizar" : L"Reemplazar";
    info.note = installedText + L" -> " + build;
  }
  return info;
}

std::wstring DesktopShortcutPath() {
  wchar_t folder[MAX_PATH] = {};
  if (FAILED(
          SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, SHGFP_TYPE_CURRENT, folder))) {
    return std::wstring();
  }
  return std::wstring(folder) + L"\\tiny.lnk";
}

// Same folder written two ways: case does not matter on Windows, nor does a trailing separator.
bool SamePath(const std::wstring& left, const std::wstring& right) {
  std::wstring a = left;
  std::wstring b = right;
  while (!a.empty() && (a.back() == L'\\' || a.back() == L'/')) a.pop_back();
  while (!b.empty() && (b.back() == L'\\' || b.back() == L'/')) b.pop_back();
  return !a.empty() && lstrcmpiW(a.c_str(), b.c_str()) == 0;
}

// The user's own PATH, exactly as the shell reads it. The type travels along because a REG_EXPAND_SZ
// has to stay one: writing it back as REG_SZ would expand away any %VAR% the user put in there.
bool ReadUserPath(std::wstring* value, DWORD* type) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return false;
  }
  DWORD bytes = 0;
  DWORD kind = REG_SZ;
  if (RegQueryValueExW(key, L"Path", nullptr, &kind, nullptr, &bytes) != ERROR_SUCCESS) {
    RegCloseKey(key);
    return false;
  }
  std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 2, 0);
  const LSTATUS status = RegQueryValueExW(key, L"Path", nullptr, &kind,
                                          reinterpret_cast<LPBYTE>(buffer.data()), &bytes);
  RegCloseKey(key);
  if (status != ERROR_SUCCESS) {
    return false;
  }
  *value = buffer.data();
  *type = kind == REG_EXPAND_SZ ? REG_EXPAND_SZ : REG_SZ;
  return true;
}

bool WriteUserPath(const std::wstring& value, DWORD type) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Environment", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key,
                      nullptr) != ERROR_SUCCESS) {
    return false;
  }
  const LSTATUS status =
      RegSetValueExW(key, L"Path", 0, type, reinterpret_cast<const BYTE*>(value.c_str()),
                     (DWORD)((value.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
  if (status != ERROR_SUCCESS) {
    return false;
  }
  // Win+R and every shell started afterwards read the variable when they start: they only see the new
  // value once Windows is told that the environment changed.
  DWORD_PTR ignored = 0;
  SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment", SMTO_ABORTIFHUNG,
                      1000, &ignored);
  return true;
}

// The PATH text with exactly one folder added or removed, every other entry left as it was. Empty
// entries go: they mean "the current directory" on the PATH, which is nothing anyone wants, and the
// rebuild is where they tend to pile up.
std::wstring RebuildPath(const std::wstring& path, const std::wstring& entry, bool add) {
  std::wstring rebuilt;
  size_t at = 0;
  while (at <= path.size()) {
    const size_t separator = path.find(L';', at);
    const size_t length = separator == std::wstring::npos ? std::wstring::npos : separator - at;
    const std::wstring item = path.substr(at, length);
    if (!item.empty() && !SamePath(item, entry)) {
      if (!rebuilt.empty()) {
        rebuilt += L';';
      }
      rebuilt += item;
    }
    if (separator == std::wstring::npos) {
      break;
    }
    at = separator + 1;
  }
  if (add) {
    if (!rebuilt.empty()) {
      rebuilt += L';';
    }
    rebuilt += entry;
  }
  return rebuilt;
}

bool SetPathEntry(const std::wstring& entry, bool add) {
  std::wstring path;
  DWORD type = REG_SZ;
  ReadUserPath(&path, &type);
  const std::wstring rebuilt = RebuildPath(path, entry, add);
  if (rebuilt == path) {
    return true;
  }
  return WriteUserPath(rebuilt, type);
}

bool CreateDesktopShortcut() {
  const std::wstring target = InstalledExe();
  const std::wstring path = DesktopShortcutPath();
  if (!FileExists(target) || path.empty()) {
    return false;
  }
  ComPtr<IShellLinkW> link;
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) ||
      !link) {
    return false;
  }
  link->SetPath(target.c_str());
  link->SetWorkingDirectory(InstallFolder().c_str());
  link->SetDescription(TINY_PRODUCT_WIDE);
  link->SetIconLocation(target.c_str(), 0);
  ComPtr<IPersistFile> file;
  if (FAILED(link.As(&file)) || !file) {
    return false;
  }
  return SUCCEEDED(file->Save(path.c_str(), TRUE));
}

void RemoveDesktopShortcut() {
  const std::wstring path = DesktopShortcutPath();
  if (!path.empty()) {
    DeleteFileW(path.c_str());
  }
}

// Windows keeps the image of a running program open for reading, so the file cannot be written over
// -- but it can be moved. Parking it in the temp folder is what lets an update land while the window
// it belongs to is still open, and what lets the install folder go away on uninstall.
bool ParkCopy(const std::wstring& path) {
  wchar_t temp[MAX_PATH] = {};
  if (path.empty() || !GetTempPathW(MAX_PATH, temp)) {
    return false;
  }
  wchar_t name[64] = {};
  wsprintfW(name, L"tiny-parked-%u.exe", (unsigned)GetCurrentProcessId());
  return MoveFileW(path.c_str(), (std::wstring(temp) + name).c_str()) != 0;
}

// The copy itself; running from the installed exe means there is nothing to copy. The failure code
// travels back so an install that did not land can say why instead of dropping the reason.
bool CopyIntoInstallFolder(DWORD* error) {
  *error = ERROR_SUCCESS;
  const std::wstring folder = InstallFolder();
  const std::wstring target = InstalledExe();
  const std::wstring source = CurrentExe();
  if (folder.empty() || target.empty() || source.empty()) {
    *error = ERROR_PATH_NOT_FOUND;
    return false;
  }
  if (SamePath(source, target)) {
    return true;
  }
  const int created = SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
  if (created != ERROR_SUCCESS && created != ERROR_ALREADY_EXISTS && !FileExists(folder)) {
    *error = (DWORD)created;
    return false;
  }
  if (CopyFileW(source.c_str(), target.c_str(), FALSE)) {
    return true;
  }
  DWORD failure = GetLastError();
  // A copy of this app is running from the target, which is the normal case while updating: move it
  // out of the way and write again. The retry is bounded and spaced because the file can stay busy
  // for a moment after the move (a scanner opening it is the usual reason), and giving up on the
  // first refusal is what makes an update look like it silently did nothing.
  if (failure == ERROR_SHARING_VIOLATION || failure == ERROR_ACCESS_DENIED) {
    if (ParkCopy(target)) {
      for (int attempt = 0; attempt < 4; ++attempt) {
        if (CopyFileW(source.c_str(), target.c_str(), FALSE)) {
          return true;
        }
        failure = GetLastError();
        if (failure != ERROR_SHARING_VIOLATION && failure != ERROR_ACCESS_DENIED) {
          break;  // a refusal that waiting cannot fix
        }
        Sleep(120);
      }
    } else {
      failure = GetLastError();
    }
  }
  *error = failure;
  return false;
}

void WriteUninstallEntry();     // defined with the registry helpers below
void RemoveUninstallEntry();    // ... and so is this one

// Ctrl+Alt+T has to answer with no window open, so it cannot be one of the chords the app registers
// from a window: those live only as long as the instance does. A hidden listener process owns it
// instead, started at login through a value under Run and taken down by the uninstaller.
//
// RegisterHotKey rather than the low-level hook the other chords use: the hook sits in front of every
// keystroke of the session, and the one thing a global chord must not do is slow the rest of the
// keyboard down. The call also answers whether another program already owns the chord, instead of
// eating the keys silently.
constexpr wchar_t kListenerClass[] = L"TinyBrowserListener";
constexpr wchar_t kListenerOwner[] = L"TinyBrowserListenerOwner";
constexpr wchar_t kListenerRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kListenerRunValue[] = L"TinyBrowserListener";
constexpr int kListenerHotkey = 1;  // the only message this window answers
constexpr UINT kListenerKey = L'T';
// The peek chord is a bonus: another program may own Ctrl+Alt+P and the listener still answers T.
constexpr int kListenerPeekHotkey = 2;
constexpr UINT kListenerPeekKey = L'P';
// Ctrl+Alt+0..9: the ten saved shortcuts. Bonus chords too: one another program already owns just
// does not answer, and the listener still owns the rest.
constexpr int kListenerShortcutHotkey = 3;

// Ctrl+Alt+T is "a window ready to type". When one is already sitting on its empty start page, that
// window is what the chord brings forward: opening a second window with the same empty page only adds
// a window to close. The question is asked of every window of this app, top of the z-order first --
// the one the user saw last -- and answered by the window itself, which is the only one that knows
// whether it ever had an address in it.
bool IsPristineWindow(HWND window) {
  wchar_t name[64] = {};
  if (!GetClassNameW(window, name, ARRAYSIZE(name)) || lstrcmpW(name, kWindowClass) != 0) {
    return false;
  }
  if (!IsWindowVisible(window)) {
    return false;
  }
  DWORD_PTR answer = 0;
  // Bounded: a copy busy in a dialog of its own must not hold the chord for more than a blink.
  if (!SendMessageTimeoutW(window, kAskPristine, 0, 0, SMTO_ABORTIFHUNG, 200, &answer)) {
    return false;
  }
  return answer != 0;
}

HWND PristineWindow() {
  for (HWND window = GetTopWindow(nullptr); window; window = GetWindow(window, GW_HWNDNEXT)) {
    if (IsPristineWindow(window)) {
      return window;
    }
  }
  return nullptr;
}

LRESULT CALLBACK ListenerProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_HOTKEY && (int)wparam == kListenerHotkey) {
    if (const HWND reuse = PristineWindow()) {
      PostMessageW(reuse, kHotkeyMessage, kCommandReused, 0);
    } else {
      LaunchNewWindow();
    }
    return 0;
  }
  if (message == WM_HOTKEY && (int)wparam == kListenerPeekHotkey) {
    LaunchPeek(ClipboardText());
    return 0;
  }
  if (message == WM_HOTKEY && (int)wparam >= kListenerShortcutHotkey &&
      (int)wparam < kListenerShortcutHotkey + 10) {
    OpenShortcut((int)wparam - kListenerShortcutHotkey);
    return 0;
  }
  // The uninstaller asks for this. Closing the window ends the loop below and the process with it.
  if (message == WM_CLOSE || message == WM_DESTROY) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

// The login half: every .to in startup\ opens, in the order Explorer would list them. Each file is a
// whole window (or a group), and the process that gets it fans the group out by itself.
void OpenStartupStates() {
  const std::wstring folder = StartupFolder(false);
  if (folder.empty()) {
    return;
  }
  std::vector<std::wstring> files;
  WIN32_FIND_DATAW found = {};
  HANDLE search = FindFirstFileW((folder + L"\\*.to").c_str(), &found);
  if (search != INVALID_HANDLE_VALUE) {
    do {
      if ((found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        files.push_back(folder + L"\\" + found.cFileName);
      }
    } while (FindNextFileW(search, &found));
    FindClose(search);
  }
  std::sort(files.begin(), files.end(),
            [](const std::wstring& left, const std::wstring& right) {
              return lstrcmpiW(left.c_str(), right.c_str()) < 0;
            });
  for (const std::wstring& file : files) {
    const std::wstring arguments = L"\"" + file + L"\"";
    ShellExecuteW(nullptr, L"open", CurrentExe().c_str(), arguments.c_str(), nullptr, SW_SHOWNORMAL);
  }
}

// The hidden half of the app: no engine, no page, no window on screen -- one hotkey and the window
// that receives it. It waits in about 10 MB; the engine an open window loads is the expensive part,
// and this process never touches it.
int RunListener(bool openStartup) {
  // One listener per session. A second one would fail to register the chord and leave anyway; the
  // name makes that answer immediate instead of two processes racing for the same keys.
  HANDLE owner = CreateMutexW(nullptr, FALSE, kListenerOwner);
  if (!owner) {
    return 1;
  }
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    CloseHandle(owner);
    return 0;
  }
  WNDCLASSEXW windowClass = {};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = ListenerProc;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpszClassName = kListenerClass;
  if (!RegisterClassExW(&windowClass)) {
    CloseHandle(owner);
    return 1;
  }
  // Never shown, and a normal top-level window rather than a message-only one: the uninstaller has
  // to find it by class name to ask it to quit, and message-only windows are not enumerable.
  HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, kListenerClass, kTitle, WS_POPUP, 0, 0, 0, 0,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!window) {
    CloseHandle(owner);
    return 1;
  }
  // MOD_NOREPEAT: holding the keys opens one window, not one per repeat. A chord another program
  // already owns fails here, and the listener goes away rather than taking the keys from anyone.
  if (!RegisterHotKey(window, kListenerHotkey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, kListenerKey)) {
    DestroyWindow(window);
    CloseHandle(owner);
    return 0;
  }
  // The peek chord is a bonus, not a condition: another app may own Ctrl+Alt+P and the listener
  // still has to answer Ctrl+Alt+T.
  RegisterHotKey(window, kListenerPeekHotkey, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, kListenerPeekKey);
  for (int digit = 0; digit < 10; ++digit) {
    RegisterHotKey(window, kListenerShortcutHotkey + digit, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT,
                   L'0' + digit);
  }
  if (openStartup) {
    OpenStartupStates();  // the login entry is the only one that brings the saved windows back
  }
  MSG message = {};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  UnregisterHotKey(window, kListenerHotkey);
  UnregisterHotKey(window, kListenerPeekHotkey);
  CloseHandle(owner);
  return 0;
}

// The login half. It points at the installed copy because that is the one the user asked to have
// installed: updating rewrites the value, so a moved folder never leaves a dead path behind.
void WriteListenerRunValue(bool present) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, kListenerRunKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key,
                      nullptr) != ERROR_SUCCESS) {
    return;
  }
  if (present) {
    const std::wstring command = L"\"" + InstalledExe() + L"\" --listener --startup";
    RegSetValueExW(key, kListenerRunValue, 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(command.c_str()),
                   (DWORD)((command.size() + 1) * sizeof(wchar_t)));
  } else {
    RegDeleteValueW(key, kListenerRunValue);
  }
  RegCloseKey(key);
}

void LaunchListener() {
  const std::wstring exe = InstalledExe();
  if (exe.empty()) {
    return;
  }
  // A listener already running makes this copy leave on the mutex, which is the point: the chord is
  // owned once, by whichever copy got there first.
  ShellExecuteW(nullptr, L"open", exe.c_str(), L"--listener", nullptr, SW_HIDE);
}

// An update and an uninstall both need the listener gone first: it runs from the copy that is about
// to be replaced or deleted, and a running image cannot be deleted.
void StopListener() {
  const HWND window = FindWindowW(kListenerClass, nullptr);
  if (!window) {
    return;
  }
  PostMessageW(window, WM_CLOSE, 0, 0);
  for (int attempt = 0; attempt < 40 && FindWindowW(kListenerClass, nullptr); ++attempt) {
    Sleep(25);
  }
}

void DoInstall() {
  // The listener runs from the very copy this install is about to overwrite, so it goes down first:
  // that is what keeps the file free, and it stops the chord from staying in a copy parked in %TEMP%.
  StopListener();
  DWORD error = ERROR_SUCCESS;
  if (!CopyIntoInstallFolder(&error)) {
    wchar_t text[256] = {};
    wsprintfW(text, L"No pude copiar tiny.exe a tu carpeta de usuario.\n\nError %u.",
              (unsigned)error);
    MessageBoxW(nullptr, text, kTitle, MB_OK | MB_ICONERROR);
    return;
  }
  SetPathEntry(InstallFolder(), true);
  EnsureAssociation();  // now it points at the copy, which is what a double click should open
  if (FileExists(DesktopShortcutPath())) {
    CreateDesktopShortcut();  // a shortcut already on the desktop follows the copy, not the old path
  }
  WriteUninstallEntry();  // Settings shows the version that was just written
  // The chord answers from the next login through this value, and right now through the copy it
  // starts. Both are written here so installing is the only thing the user ever does.
  WriteListenerRunValue(true);
  LaunchListener();
}

// Uninstalling takes away everything installing put there. The WebView2 profile stays: it is the
// logins and cookies of every page you opened, not part of the program.
void DoUninstall() {
  // Before anything else: nothing should answer Ctrl+Alt+T once the app is gone, and the copy the
  // listener runs from is the one deleted below.
  WriteListenerRunValue(false);
  StopListener();
  SetPathEntry(InstallFolder(), false);
  RemoveDesktopShortcut();
  RemoveAssociation();
  RemoveUninstallEntry();
  const std::wstring target = InstalledExe();
  if (SamePath(CurrentExe(), target)) {
    ParkCopy(target);  // the running image cannot be deleted, only moved out of the way
  } else if (!DeleteFileW(target.c_str())) {
    const DWORD failure = GetLastError();
    // Another copy may be the running image even when this one is not: it cannot be deleted
    // either, so it is parked the same way instead of leaving the folder behind.
    if (failure == ERROR_SHARING_VIOLATION || failure == ERROR_ACCESS_DENIED) {
      ParkCopy(target);
    }
  }
  // The options file lives next to the exe, and the folder only goes away when it is empty:
  // forgetting it is what made an uninstall leave everything in place and report it as stuck.
  const std::wstring folder = InstallFolder();
  const std::wstring settings = folder + L"\\" + kSettingsFile;
  if (FileExists(settings)) {
    DeleteFileW(settings.c_str());
  }
  // The folder only goes away when it is empty, which is the check that catches a copy still in use.
  // A file that was just deleted can stay pending for a moment while its last handle closes, and to
  // RemoveDirectoryW that is simply "not empty": give it a few tries before calling it stuck.
  bool removed = !FileExists(folder);
  for (int attempt = 0; !removed && attempt < 6; ++attempt) {
    removed = RemoveDirectoryW(folder.c_str()) != 0;
    if (!removed) {
      Sleep(120);
    }
  }
  if (!removed) {
    wchar_t text[MAX_PATH + 128] = {};
    wsprintfW(text, L"No pude borrar la carpeta instalada.\n\nQuedo en:\n%s", folder.c_str());
    MessageBoxW(nullptr, text, kTitle, MB_OK | MB_ICONWARNING);
    return;
  }
  // And the vendor folder goes too once nothing else lives in it: an uninstall leaves no trail.
  const size_t slash = folder.find_last_of(L'\\');
  if (slash != std::wstring::npos) {
    RemoveDirectoryW(folder.substr(0, slash).c_str());
  }
}

// Asked by Settings > Installed apps: the same work as the panel button, with no window around it.
// It deletes a running program's folder, so it asks first.
int UninstallFromCommandLine() {
  if (!IsInstalled()) {
    MessageBoxW(nullptr, L"Tiny Browser no esta instalado en este equipo.", kTitle,
                MB_OK | MB_ICONINFORMATION);
    return 0;
  }
  if (MessageBoxW(nullptr, L"Quitar Tiny Browser de este equipo?", kTitle,
                  MB_YESNO | MB_ICONQUESTION) != IDYES) {
    return 0;
  }
  DoUninstall();
  return 0;
}

// Both ids count as ours: the current one and the one this app wrote before the product had a name.
// The `.to` value is text, so it is compared case-sensitively and both spellings matter; the keys the
// ids name are case-insensitive, which is why there is nothing to migrate and nothing to delete.
bool IsOurProgId(const wchar_t* owner) {
  return std::wcscmp(owner, kStateProgId) == 0 || std::wcscmp(owner, kLegacyStateProgId) == 0;
}

// Only what is ours: a .to that belongs to another program is left alone, exactly as when taking it.
void RemoveAssociation() {
  const std::wstring classes = L"Software\\Classes\\";
  HKEY key = nullptr;
  wchar_t owner[128] = {};
  DWORD bytes = sizeof(owner);
  if (RegOpenKeyExW(HKEY_CURRENT_USER, (classes + L".to").c_str(), 0, KEY_READ, &key) ==
      ERROR_SUCCESS) {
    if (RegQueryValueExW(key, nullptr, nullptr, nullptr, reinterpret_cast<LPBYTE>(owner), &bytes) ==
            ERROR_SUCCESS &&
        IsOurProgId(owner)) {
      RegDeleteKeyW(HKEY_CURRENT_USER, (classes + L".to").c_str());
    }
    RegCloseKey(key);
  }
  RegDeleteTreeW(HKEY_CURRENT_USER, (classes + kStateProgId).c_str());
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

// Whether the extension is still free. Nothing there means it is; another program's progid means it
// is not ours to take.
bool ExtensionIsFree(HKEY root, const wchar_t* subkey) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return true;
  }
  wchar_t owner[128] = {};
  DWORD bytes = sizeof(owner);
  const LSTATUS status =
      RegQueryValueExW(key, nullptr, nullptr, nullptr, reinterpret_cast<LPBYTE>(owner), &bytes);
  RegCloseKey(key);
  return status != ERROR_SUCCESS || IsOurProgId(owner);
}

void SetKeyDefault(HKEY root, const std::wstring& subkey, const std::wstring& value) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) !=
      ERROR_SUCCESS) {
    return;
  }
  RegSetValueExW(key, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                 (DWORD)((value.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
}

// Whether the default value already holds what is about to be written. Every window start runs the
// association check, so an unchanged registry must not look like a change to the shell.
bool KeyDefaultIs(HKEY root, const std::wstring& subkey, const std::wstring& value) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(root, subkey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return false;
  }
  wchar_t current[MAX_PATH * 2] = {};
  DWORD bytes = sizeof(current);
  DWORD type = 0;
  const LSTATUS status = RegQueryValueExW(key, nullptr, nullptr, &type,
                                          reinterpret_cast<LPBYTE>(current), &bytes);
  RegCloseKey(key);
  return status == ERROR_SUCCESS && type == REG_SZ && value == current;
}

void SetKeyString(HKEY root, const std::wstring& subkey, const wchar_t* name,
                  const std::wstring& value) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) !=
      ERROR_SUCCESS) {
    return;
  }
  RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                 (DWORD)((value.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
}

void SetKeyDword(HKEY root, const std::wstring& subkey, const wchar_t* name, DWORD value) {
  HKEY key = nullptr;
  if (RegCreateKeyExW(root, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) !=
      ERROR_SUCCESS) {
    return;
  }
  RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
  RegCloseKey(key);
}

// The line Settings > Installed apps shows: the name, the version of the copy that is there and the
// way out. Rewritten on every install and at every start, because the version travels with the exe
// and this is the only place Windows can read it from.
constexpr wchar_t kUninstallKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\TinyBrowser";

// Reading the version back is cheaper than rewriting eight values on every start, and a start is
// the only moment this line could have gone stale (a new copy, a new version).
bool UninstallEntryIsCurrent() {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kUninstallKey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
    return false;
  }
  wchar_t value[64] = {};
  DWORD bytes = sizeof(value);
  const LSTATUS status = RegQueryValueExW(key, L"DisplayVersion", nullptr, nullptr,
                                          reinterpret_cast<LPBYTE>(value), &bytes);
  RegCloseKey(key);
  return status == ERROR_SUCCESS && std::wcscmp(value, TINY_VERSION_WIDE) == 0;
}

void WriteUninstallEntry() {
  if (!IsInstalled() || UninstallEntryIsCurrent()) {
    return;
  }
  const std::wstring exe = InstalledExe();
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayName", TINY_PRODUCT_WIDE);
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayVersion", TINY_VERSION_WIDE);
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"Publisher", TINY_VENDOR_WIDE);
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"DisplayIcon", exe + L",0");
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"InstallLocation", InstallFolder());
  SetKeyString(HKEY_CURRENT_USER, kUninstallKey, L"UninstallString",
               L"\"" + exe + L"\" --uninstall");
  SetKeyDword(HKEY_CURRENT_USER, kUninstallKey, L"NoModify", 1);
  SetKeyDword(HKEY_CURRENT_USER, kUninstallKey, L"NoRepair", 1);
  WIN32_FILE_ATTRIBUTE_DATA data = {};
  if (GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &data)) {
    const DWORDLONG bytes = ((DWORDLONG)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    SetKeyDword(HKEY_CURRENT_USER, kUninstallKey, L"EstimatedSize", (DWORD)(bytes / 1024));
  }
}

void RemoveUninstallEntry() { RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallKey); }

// Double-clicking a .to in Explorer has to open it with this app, which takes a per-user
// association: no admin rights and nothing system-wide. An extension another program already owns
// is left alone instead of taken over, and the machine-wide view is checked as well because that is
// the one Explorer ends up obeying.
bool EnsureAssociation() {
  if (!ExtensionIsFree(HKEY_CURRENT_USER, L"Software\\Classes\\.to") ||
      !ExtensionIsFree(HKEY_CLASSES_ROOT, L".to")) {
    return false;
  }
  // The installed copy when there is one: a double click has to open that, not whichever copy of the
  // program happens to be running.
  const std::wstring executable = AssociationExe();
  if (executable.empty()) {
    return false;
  }
  const std::wstring classes = L"Software\\Classes\\";
  // Resource id 2, the document icon: a .to has to look like a file, not like the browser that
  // opens it.
  const std::wstring icon = L"\"" + executable + L"\",-2";
  const std::wstring command = L"\"" + executable + L"\" \"%1\"";
  // Only real changes notify the shell. Every start and every duplicate runs this check, and an
  // ASSOCCHANGED on each one makes Explorer reload icons, so the desktop flickers as with F5.
  bool changed = false;
  if (!KeyDefaultIs(HKEY_CURRENT_USER, classes + L".to", kStateProgId)) {
    SetKeyDefault(HKEY_CURRENT_USER, classes + L".to", kStateProgId);
    changed = true;
  }
  if (!KeyDefaultIs(HKEY_CURRENT_USER, classes + kStateProgId, TINY_TYPE_WIDE)) {
    SetKeyDefault(HKEY_CURRENT_USER, classes + kStateProgId, TINY_TYPE_WIDE);
    changed = true;
  }
  if (!KeyDefaultIs(HKEY_CURRENT_USER, classes + kStateProgId + L"\\DefaultIcon", icon)) {
    SetKeyDefault(HKEY_CURRENT_USER, classes + kStateProgId + L"\\DefaultIcon", icon);
    changed = true;
  }
  if (!KeyDefaultIs(HKEY_CURRENT_USER, classes + kStateProgId + L"\\shell\\open\\command", command)) {
    SetKeyDefault(HKEY_CURRENT_USER, classes + kStateProgId + L"\\shell\\open\\command", command);
    changed = true;
  }
  // Nothing is deleted here for the old id: "tinybrowser.to" and "TinyBrowser.to" are the same key,
  // so a sweep would erase the ProgId (and its open command) that was just written.
  if (changed) {
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  }
  return true;
}

// Everything the file holds, in the order the window can take it: the margin first (this window only,
// which is what the file was saved with), then the page, then the rectangle -- opening a page may
// resize the window on its own -- and the zoom last, because the fit applies it once the page
// finishes opening.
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
    g_documents = 0;
    TeardownEngine();
    ShowStartSkeleton();  // el teardown se llevo el arbol: la ventana se cubre otra vez
    CreateWebView();
  } else {
    Navigate(state.url);
    g_stateZoom = state.zoom;  // after Navigate, which clears it: this page keeps the zoom it had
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
  g_collectingLinks = true;
  for (HWND peer : peers) {
    PostMessageW(peer, kAskLinkState, (WPARAM)g_window, 0);
  }
  const ULONGLONG deadline = GetTickCount64() + 700;
  while ((int)g_linkReplies.size() < (int)peers.size() && GetTickCount64() < deadline) {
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
struct Spot {
  RECT rect;
  int points;
  long long distance;  // squared gap to the window being duplicated, 0 when touching it
  long long balance;   // how far the group would be from a whole rectangle of windows
  long long growth;    // how much area the group would gain
  int side;            // 0 right, 1 down, 2 left, 3 up
};

constexpr int kSides = 4;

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
void OpenNewInstance(const std::wstring& url, bool carryKey, bool peek = false) {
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


void ReportMissingRuntime() {
  const std::wstring bootstrapper = std::wstring(L".\\") + kBootstrapperName;
  const bool hasBootstrapper = GetFileAttributesW(bootstrapper.c_str()) != INVALID_FILE_ATTRIBUTES;

  // The window is useless without the runtime, so ask before doing anything else.
  const int answer = MessageBoxW(
      nullptr,
      L"Falta el runtime de Microsoft Edge WebView2.\n\n"
      L"\u00BFQuieres instalarlo ahora?",
      kTitle, MB_ICONWARNING | MB_YESNO);

  if (answer != IDYES) {
    return;
  }
  if (hasBootstrapper) {
    ShellExecuteW(nullptr, L"open", bootstrapper.c_str(), L"/silent", nullptr, SW_SHOWNORMAL);
  } else {
    ShellExecuteW(nullptr, L"open", kRuntimeUrl, nullptr, nullptr, SW_SHOWNORMAL);
  }
}

// A startup that fails has to say what failed and where: on the spot, since there is no log
// file to send anyone to.
void ReportFailure(const wchar_t* what, HRESULT result) {
  wchar_t text[256] = {};
  wsprintfW(text, L"%s fallo (0x%08X).\n\ntinybrowser no pudo iniciar el motor de WebView2.",
            what, (unsigned)result);
  MessageBoxW(nullptr, text, kTitle, MB_OK | MB_ICONERROR);
}

// The device first, and one message only if both drivers fail: a hardware attempt that falls back to
// software is not an error worth interrupting anyone for, and the pair of codes is what says why.
// E_OUTOFMEMORY is the answer of a machine that already holds dozens of copies of this engine: the
// driver has no room for one more device, and no retry makes room for it.
bool CreateD3DDevice(ComPtr<ID3D11Device>* device) {
  const D3D_DRIVER_TYPE drivers[] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP};
  HRESULT results[2] = {};
  for (int i = 0; i < 2; ++i) {
    ComPtr<ID3D11Device> attempt;
    results[i] = D3D11CreateDevice(nullptr, drivers[i], nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   nullptr, 0, D3D11_SDK_VERSION, &attempt, nullptr, nullptr);
    if (SUCCEEDED(results[i]) && attempt) {
      *device = attempt;
      return true;
    }
  }
  wchar_t text[512] = {};
  wsprintfW(text,
            L"tinybrowser no pudo iniciar el motor de WebView2.\n\n"
            L"Crear el dispositivo grafico fallo con la placa (0x%08X) y por software (0x%08X).\n\n%s",
            (unsigned)results[0], (unsigned)results[1],
            results[0] == E_OUTOFMEMORY || results[1] == E_OUTOFMEMORY
                ? L"La maquina se quedo sin memoria para el motor grafico: cierra algunas ventanas de "
                  L"tinybrowser y vuelve a intentar."
                : L"");
  MessageBoxW(nullptr, text, kTitle, MB_OK | MB_ICONERROR);
  return false;
}

// A composition-hosted engine paints into the host's visual tree and has no window of its own: the
// OLE drop target is the host's job. The windowed controller registers its own, which is why drag and
// drop worked there and silently stopped working in composition -- these four calls are the whole
// bridge, and without them the engine rejects every file dragged onto the window.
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

// Registered once, on the window itself; the controller it forwards to changes with the engine.
ComPtr<DropTarget> g_dropTarget;

// Builds the DComp tree the strip paints into. The window does not use it any more: its tree is
// Windows.UI.Composition, the only one with a geometric clip. The strip is a straight rectangle and
// keeps the cheaper tree.
bool BuildCompositionTree(HWND window, ICoreWebView2CompositionController* composition,
                          ComPtr<IDCompositionDevice>* device, ComPtr<IDCompositionTarget>* target,
                          ComPtr<IDCompositionVisual>* visual) {
  ComPtr<ID3D11Device> d3dDevice;
  if (!CreateD3DDevice(&d3dDevice)) {
    return false;
  }
  HRESULT result = S_OK;
  ComPtr<IDXGIDevice> dxgiDevice;
  result = d3dDevice.As(&dxgiDevice);
  if (FAILED(result) || !dxgiDevice) {
    ReportFailure(L"IDXGIDevice", result);
    return false;
  }
  result = DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(device->ReleaseAndGetAddressOf()));
  if (FAILED(result) || !*device) {
    ReportFailure(L"DCompositionCreateDevice", result);
    return false;
  }
  result = (*device)->CreateTargetForHwnd(window, TRUE, target->ReleaseAndGetAddressOf());
  if (FAILED(result) || !*target) {
    ReportFailure(L"IDCompositionDevice::CreateTargetForHwnd", result);
    return false;
  }
  result = (*device)->CreateVisual(visual->ReleaseAndGetAddressOf());
  if (FAILED(result) || !*visual) {
    ReportFailure(L"IDCompositionDevice::CreateVisual", result);
    return false;
  }
  result = (*target)->SetRoot(visual->Get());
  if (FAILED(result)) {
    ReportFailure(L"IDCompositionTarget::SetRoot", result);
    return false;
  }
  result = composition->put_RootVisualTarget(visual->Get());
  if (FAILED(result)) {
    ReportFailure(L"put_RootVisualTarget", result);
    return false;
  }
  result = (*device)->Commit();
  if (FAILED(result)) {
    ReportFailure(L"IDCompositionDevice::Commit", result);
    return false;
  }
  return true;
}

// The D2D geometry wrapped in the interface CompositionPath takes. The compositor only accepts a
// path through this bridge; the geometry it hands back is the D2D figure itself.
struct GeoSource : winrt::implements<GeoSource, winrt::Windows::Graphics::IGeometrySource2D,
                                     ABI::Windows::Graphics::IGeometrySource2DInterop> {
  explicit GeoSource(winrt::com_ptr<ID2D1Geometry> const& geometry) : geometry_(geometry) {}
  IFACEMETHODIMP GetGeometry(ID2D1Geometry** value) override {
    geometry_.copy_to(value);
    return S_OK;
  }
  IFACEMETHODIMP TryGetGeometryUsingFactory(ID2D1Factory*, ID2D1Geometry** result) override {
    *result = nullptr;
    return E_NOTIMPL;
  }

 private:
  winrt::com_ptr<ID2D1Geometry> geometry_;
};

// The same superellipse as the rest of the file, as a filled D2D figure in DIPs. It is the shape the
// compositor clips with; nothing here depends on the page.
void WindowOutlinePoints(std::vector<D2D1_POINT_2F>* points, float width, float height,
                         float radius) {
  if (radius <= 0.0f) {
    points->push_back(D2D1::Point2F(0.0f, 0.0f));
    points->push_back(D2D1::Point2F(width, 0.0f));
    points->push_back(D2D1::Point2F(width, height));
    points->push_back(D2D1::Point2F(0.0f, height));
    return;
  }
  const int steps = 48;
  const double half = 3.14159265358979323846 / 2.0;
  const double power = 2.0 / kCornerExponent;
  auto arc = [&](double centreX, double centreY, double dx, double dy, double from, double to) {
    for (int i = 0; i <= steps; ++i) {
      const double angle = from + (to - from) * i / steps;
      const double c = (std::max)(0.0, std::cos(angle));
      const double s = (std::max)(0.0, std::sin(angle));
      points->push_back(D2D1::Point2F(
          (float)(centreX + dx * radius * std::pow(c, power)),
          (float)(centreY + dy * radius * std::pow(s, power))));
    }
  };
  arc(radius, radius, -1, -1, 0, half);
  arc(width - radius, radius, 1, -1, half, 0);
  arc(width - radius, height - radius, 1, 1, 0, half);
  arc(radius, height - radius, -1, 1, half, 0);
}

void AddWindowFigure(ID2D1GeometrySink* sink, const std::vector<D2D1_POINT_2F>& points) {
  if (points.empty()) {
    return;
  }
  sink->BeginFigure(points.front(), D2D1_FIGURE_BEGIN_FILLED);
  for (size_t i = 1; i < points.size(); ++i) {
    sink->AddLine(points[i]);
  }
  sink->EndFigure(D2D1_FIGURE_END_CLOSED);
}

void BuildWindowClipFigure(ID2D1GeometrySink* sink, float width, float height, float radius) {
  std::vector<D2D1_POINT_2F> points;
  WindowOutlinePoints(&points, width, height, radius);
  AddWindowFigure(sink, points);
}

// The skeleton is one card with the window's margin and a ring cut out of it. The ring is a real
// hole in the card: the base behind it (the dark blue of the margin) shows through, so the block
// never punches a window to the desktop.
void AddSkeletonRect(ID2D1GeometrySink* sink, float width, float height, float radius) {
  const float corner = (std::max)(0.0f, (std::min)(radius, (std::min)(width, height) / 2.0f));
  std::vector<D2D1_POINT_2F> points;
  if (corner <= 0.0f) {
    points = {D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(width, 0.0f),
              D2D1::Point2F(width, height), D2D1::Point2F(0.0f, height)};
  } else {
    // Quarter circles sampled as short lines: the clip only lives while the block is up, and a
    // polygonal corner avoids the degenerate arcs a tiny radius can produce.
    const int steps = 8;
    const double half = 3.14159265358979323846 / 2.0;
    auto arc = [&](float centreX, float centreY, double from) {
      for (int i = 0; i <= steps; ++i) {
        const double angle = from + half * i / steps;
        points.push_back(D2D1::Point2F((float)(centreX + corner * std::cos(angle)),
                                       (float)(centreY + corner * std::sin(angle))));
      }
    };
    arc(width - corner, corner, -half);  // top-right
    arc(width - corner, height - corner, 0.0);  // bottom-right
    arc(corner, height - corner, half);  // bottom-left
    arc(corner, corner, 3.0 * half);  // top-left
  }
  sink->BeginFigure(points.front(), D2D1_FIGURE_BEGIN_FILLED);
  for (size_t i = 1; i < points.size(); ++i) {
    sink->AddLine(points[i]);
  }
  sink->EndFigure(D2D1_FIGURE_END_CLOSED);
}

void AddSkeletonCircle(ID2D1GeometrySink* sink, float centreX, float centreY, float radius,
                       bool clockwise) {
  const int steps = 64;
  const double turn = 6.28318530717958647692 * (clockwise ? 1.0 : -1.0);
  for (int i = 0; i <= steps; ++i) {
    const double angle = turn * i / steps;
    const D2D1_POINT_2F point = D2D1::Point2F((float)(centreX + radius * std::cos(angle)),
                                              (float)(centreY + radius * std::sin(angle)));
    if (i == 0) {
      sink->BeginFigure(point, D2D1_FIGURE_BEGIN_FILLED);
    } else {
      sink->AddLine(point);
    }
  }
  sink->EndFigure(D2D1_FIGURE_END_CLOSED);
}

// The block, with the ring excluded and the disk inside it painted again. The circles go in
// opposite directions, so the result is the same under either fill rule.
winrt::com_ptr<ID2D1Geometry> BuildSkeletonClip(float width, float height, float corner,
                                                float outer, float inner) {
  winrt::com_ptr<ID2D1PathGeometry> geometry;
  if (!g_wincomp.d2dFactory ||
      FAILED(g_wincomp.d2dFactory->CreatePathGeometry(geometry.put()))) {
    return nullptr;
  }
  winrt::com_ptr<ID2D1GeometrySink> sink;
  if (FAILED(geometry->Open(sink.put()))) {
    return nullptr;
  }
  sink->SetFillMode(D2D1_FILL_MODE_WINDING);
  AddSkeletonRect(sink.get(), width, height, corner);
  AddSkeletonCircle(sink.get(), width / 2.0f, height / 2.0f, outer, false);
  AddSkeletonCircle(sink.get(), width / 2.0f, height / 2.0f, inner, true);
  if (FAILED(sink->Close())) {
    return nullptr;
  }
  return geometry;
}

// The band a linked window shows: the window outline and the same outline inset by the ring's
// thickness, wound the other way so the fill rule leaves only the band.
winrt::com_ptr<ID2D1Geometry> BuildLinkRing(float width, float height, float radius,
                                            float thickness) {
  if (!g_wincomp.d2dFactory) {
    return nullptr;
  }
  winrt::com_ptr<ID2D1PathGeometry> geometry;
  if (FAILED(g_wincomp.d2dFactory->CreatePathGeometry(geometry.put()))) {
    return nullptr;
  }
  winrt::com_ptr<ID2D1GeometrySink> sink;
  if (FAILED(geometry->Open(sink.put()))) {
    return nullptr;
  }
  sink->SetFillMode(D2D1_FILL_MODE_WINDING);
  std::vector<D2D1_POINT_2F> outer;
  WindowOutlinePoints(&outer, width, height, radius);
  AddWindowFigure(sink.get(), outer);
  const float inset = (std::min)(thickness, (std::min)(width, height) / 2.0f);
  std::vector<D2D1_POINT_2F> inner;
  WindowOutlinePoints(&inner, (std::max)(1.0f, width - 2.0f * inset),
                      (std::max)(1.0f, height - 2.0f * inset),
                      (std::max)(0.0f, radius - inset));
  for (auto& point : inner) {
    point.x += inset;
    point.y += inset;
  }
  std::reverse(inner.begin(), inner.end());
  AddWindowFigure(sink.get(), inner);
  if (FAILED(sink->Close())) {
    return nullptr;
  }
  return geometry;
}

// The host's block is one card with the window's margin; it lives inside the window clip, so the
// corners it shows are the window's shape and not a square painted over them.
void LayoutStartSkeleton(float width, float height) {
  if (!g_wincomp.skeleton || !g_startSkeletonShown || !g_wincomp.compositor) {
    return;
  }
  // A resize rebuilds the two clips; while the block is hidden none of this runs.
  if (width == g_wincomp.skeletonWidth && height == g_wincomp.skeletonHeight) {
    return;
  }
  g_wincomp.skeletonWidth = width;
  g_wincomp.skeletonHeight = height;
  const float margin = 8.0f;
  const float cardWidth = (std::max)(1.0f, width - 2.0f * margin);
  const float cardHeight = (std::max)(1.0f, height - 2.0f * margin);
  g_wincomp.skeleton.Size({width, height});
  g_wincomp.skeletonBase.Size({width, height});
  g_wincomp.skeletonCard.Size({cardWidth, cardHeight});
  g_wincomp.skeletonCard.Offset({margin, margin, 0.0f});
  // La dona mide dos tercios del lado corto del bloque, con un tope de 72 px de diametro; su hueco
  // es la mitad del grosor: radio interior = exterior/3.
  const float shortest = (std::min)(cardWidth, cardHeight);
  const float outer = (std::min)(shortest * 2.0f / 3.0f, 72.0f) / 2.0f;
  const float inner = outer / 3.0f;
  const auto makeClip = [](winrt::com_ptr<ID2D1Geometry> const& geometry) {
    if (!geometry) {
      return wuc::CompositionGeometricClip{nullptr};
    }
    const auto path = wuc::CompositionPath(winrt::make<GeoSource>(geometry));
    return g_wincomp.compositor.CreateGeometricClip(
        g_wincomp.compositor.CreatePathGeometry(path));
  };
  const auto cardClip = makeClip(BuildSkeletonClip(cardWidth, cardHeight, 6.0f, outer, inner));
  if (cardClip) {
    g_wincomp.skeletonCard.Clip(cardClip);
  }
}

// The window's superellipse, applied to the container the engine paints into: in DIPs, fixed, and
// outside the page's zoom. The radius is the visible one, so a fitted page keeps the corner it had.
void UpdateWindowClip() {
  if (!g_wincomp.webView || !g_wincomp.compositor) {
    return;
  }
  RECT client = {};
  if (!GetClientRect(g_window, &client)) {
    return;
  }
  const double scale = (double)WindowDpi(g_window) / 96.0;
  const float width = (float)((client.right - client.left) / scale);
  const float height = (float)((client.bottom - client.top) / scale);
  g_wincomp.webView.Size({width, height});
  LayoutStartSkeleton(width, height);
  const int radiusPx = VisibleCornerRadiusPx();
  if (radiusPx <= 0 || !g_wincomp.d2dFactory) {
    g_wincomp.webView.Clip(nullptr);
    g_wincomp.clip = nullptr;
    g_wincomp.pathGeometry = nullptr;
    if (g_wincomp.skeleton) {
      g_wincomp.skeleton.Clip(nullptr);
    }
    UpdateLinkRing();
    return;
  }
  const float radius = (float)(radiusPx / scale);
  winrt::com_ptr<ID2D1PathGeometry> geometry;
  if (FAILED(g_wincomp.d2dFactory->CreatePathGeometry(geometry.put()))) {
    return;
  }
  winrt::com_ptr<ID2D1GeometrySink> sink;
  if (FAILED(geometry->Open(sink.put()))) {
    return;
  }
  BuildWindowClipFigure(sink.get(), width, height, radius);
  if (FAILED(sink->Close())) {
    return;
  }
  auto path = wuc::CompositionPath(winrt::make<GeoSource>(geometry.as<ID2D1Geometry>()));
  g_wincomp.pathGeometry = g_wincomp.compositor.CreatePathGeometry(path);
  g_wincomp.clip = g_wincomp.compositor.CreateGeometricClip(g_wincomp.pathGeometry);
  g_wincomp.webView.Clip(g_wincomp.clip);
  if (g_wincomp.skeleton) {
    g_wincomp.skeleton.Clip(g_wincomp.clip);  // la misma superelipse que la pagina
  }
  UpdateLinkRing();
}

// The blue a linked window wears. Two layout pixels inside the shape: the page keeps every pixel it
// had except the border the ring covers, which is what "marked" means on a window with no frame.
constexpr float kLinkRingThickness = 2.0f;

// A linked window wears the ring inside its shape. The ring is one blue sprite clipped to the band;
// like the skeleton, hiding it is opacity zero, because the visual collection has no remove.
void UpdateLinkRing() {
  if (!g_wincomp.compositor || !g_wincomp.root) {
    return;
  }
  if (!g_linked) {
    if (g_wincomp.linkRing) {
      g_wincomp.linkRing.Opacity(0.0f);
    }
    return;
  }
  if (!g_wincomp.linkRing) {
    g_wincomp.linkRing = g_wincomp.compositor.CreateSpriteVisual();
    const auto blue = winrt::Windows::UI::ColorHelper::FromArgb(255, 47, 129, 247);
    g_wincomp.linkRing.Brush(g_wincomp.compositor.CreateColorBrush(blue));
    g_wincomp.root.Children().InsertAtTop(g_wincomp.linkRing);
  }
  RECT client = {};
  if (!GetClientRect(g_window, &client)) {
    return;
  }
  const double scale = (double)WindowDpi(g_window) / 96.0;
  const float width = (float)((client.right - client.left) / scale);
  const float height = (float)((client.bottom - client.top) / scale);
  const float radius = (float)(VisibleCornerRadiusPx() / scale);
  g_wincomp.linkRing.Size({width, height});
  if (width != g_wincomp.linkWidth || height != g_wincomp.linkHeight ||
      radius != g_wincomp.linkRadius) {
    g_wincomp.linkWidth = width;
    g_wincomp.linkHeight = height;
    g_wincomp.linkRadius = radius;
    g_wincomp.linkClip = nullptr;
    const auto geometry = BuildLinkRing(width, height, radius, kLinkRingThickness);
    if (geometry) {
      const auto path = wuc::CompositionPath(winrt::make<GeoSource>(geometry));
      g_wincomp.linkClip = g_wincomp.compositor.CreateGeometricClip(
          g_wincomp.compositor.CreatePathGeometry(path));
      g_wincomp.linkRing.Clip(g_wincomp.linkClip);
    }
  }
  g_wincomp.linkRing.Opacity(1.0f);
}

// Ctrl+Alt+L: the window joins or leaves the group the next Ctrl+Alt+G saves. The bar has no page to
// put in a slot, so there is nothing to link there.
void ToggleLinked() {
  if (!g_window || g_showingBar || g_url.empty() || g_closing) {
    return;
  }
  g_linked = !g_linked;
  g_linkStamp = g_linked ? GetTickCount64() : 0;
  UpdateLinkRing();
}

// Mirrors the engine's visual around the window. The clip is the same superellipse on both axes, so
// the outline does not change; the input is mirrored in SendMouseTo and the drop target so the page
// still answers exactly where it is seen.
void ApplyFlip() {
  if (!g_wincomp.webView) {
    return;
  }
  if (!g_flipH && !g_flipV && !g_flipApplied) {
    return;  // the engine starts unmirrored; touching the root for an identity matrix stalls it
  }
  RECT client = {};
  if (!GetClientRect(g_window, &client)) {
    return;
  }
  const double scale = (double)WindowDpi(g_window) / 96.0;
  const float width = (float)((client.right - client.left) / scale);
  const float height = (float)((client.bottom - client.top) / scale);
  winrt::Windows::Foundation::Numerics::float4x4 matrix = {};
  matrix.m11 = g_flipH ? -1.0f : 1.0f;
  matrix.m22 = g_flipV ? -1.0f : 1.0f;
  matrix.m33 = 1.0f;
  matrix.m44 = 1.0f;
  matrix.m41 = g_flipH ? width : 0.0f;
  matrix.m42 = g_flipV ? height : 0.0f;
  g_wincomp.webView.TransformMatrix(matrix);
  g_flipApplied = g_flipH || g_flipV;
}

// The tree a window paints into. It can exist before the engine: a window born with a page needs a
// block on screen from its first frame, and the engine's visual hangs from the same tree when the
// controller arrives.
bool CreateCompositionTree() {
  if (g_wincomp.root) {
    return true;
  }
  try {
    DispatcherQueueOptions options{sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT,
                                   DQTAT_COM_STA};
    ABI::Windows::System::IDispatcherQueueController* rawDispatcher = nullptr;
    HRESULT result = CreateDispatcherQueueController(options, &rawDispatcher);
    if (FAILED(result) || !rawDispatcher) {
      ReportFailure(L"CreateDispatcherQueueController", result);
      return false;
    }
    winrt::attach_abi(g_wincomp.dispatcher, rawDispatcher);
    g_wincomp.compositor = wuc::Compositor();
    auto interop = g_wincomp.compositor.as<abi::Desktop::ICompositorDesktopInterop>();
    if (!interop) {
      ReportFailure(L"ICompositorDesktopInterop", E_NOINTERFACE);
      return false;
    }
    result = interop->CreateDesktopWindowTarget(g_window, FALSE,
                                                g_wincomp.target.ReleaseAndGetAddressOf());
    if (FAILED(result) || !g_wincomp.target) {
      ReportFailure(L"CreateDesktopWindowTarget", result);
      return false;
    }
    g_wincomp.root = g_wincomp.compositor.CreateContainerVisual();
    ComPtr<ABI::Windows::UI::Composition::ICompositionTarget> compositionTarget;
    result = g_wincomp.target.As(&compositionTarget);
    if (FAILED(result) || !compositionTarget) {
      ReportFailure(L"IDesktopWindowTarget::ICompositionTarget", result);
      return false;
    }
    result = compositionTarget->put_Root(
        reinterpret_cast<ABI::Windows::UI::Composition::IVisual*>(winrt::get_abi(g_wincomp.root)));
    if (FAILED(result)) {
      ReportFailure(L"ICompositionTarget::put_Root", result);
      return false;
    }
    g_wincomp.webView = g_wincomp.compositor.CreateContainerVisual();
    g_wincomp.root.Children().InsertAtTop(g_wincomp.webView);
    // The whole window's fade is one number on the root; the page's keyed holes keep their alpha 0.
    g_wincomp.root.Opacity((g_picking ? 100 : g_alpha) / 100.0f);
    result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, g_wincomp.d2dFactory.put());
    if (FAILED(result)) {
      ReportFailure(L"D2D1CreateFactory", result);
      return false;
    }
    return true;
  } catch (const winrt::hresult_error& error) {
    ReportFailure(L"Windows.UI.Composition", error.code());
    return false;
  }
}

// The modern compositor hosts the engine: a DesktopWindowTarget, a container for the page and one
// geometric clip. The strip keeps DirectComposition, which is all it needs for a straight rectangle.
bool StartComposition() {
  if (!CreateCompositionTree()) {
    return false;
  }
  try {
    HRESULT result = g_composition->put_RootVisualTarget(
        reinterpret_cast<IUnknown*>(winrt::get_abi(g_wincomp.webView)));
    if (FAILED(result)) {
      ReportFailure(L"put_RootVisualTarget", result);
      return false;
    }
    UpdateWindowClip();
    ApplyFlip();
    return true;
  } catch (const winrt::hresult_error& error) {
    ReportFailure(L"Windows.UI.Composition", error.code());
    return false;
  }
}

// Painted from the first frame, before the engine has a document: one dark card with the window's
// margin, rounded corners and a ring cut out of it. It stays until the first page finishes, so a
// window being born never opens as a hole on the desktop.
void ShowStartSkeleton() {
  if (!g_window || !CreateCompositionTree()) {
    return;
  }
  try {
    if (!g_wincomp.skeleton) {
      g_wincomp.skeleton = g_wincomp.compositor.CreateContainerVisual();
      g_wincomp.skeletonBase = g_wincomp.compositor.CreateSpriteVisual();
      g_wincomp.skeletonCard = g_wincomp.compositor.CreateSpriteVisual();
      const auto base = winrt::Windows::UI::ColorHelper::FromArgb(255, 15, 20, 27);
      const auto card = winrt::Windows::UI::ColorHelper::FromArgb(255, 19, 28, 38);
      g_wincomp.skeletonBase.Brush(g_wincomp.compositor.CreateColorBrush(base));
      g_wincomp.skeletonCard.Brush(g_wincomp.compositor.CreateColorBrush(card));
      // El bloque respira mientras la pagina carga.
      wuc::ScalarKeyFrameAnimation pulse =
          g_wincomp.compositor.CreateScalarKeyFrameAnimation();
      pulse.InsertKeyFrame(0.0f, 0.72f);
      pulse.InsertKeyFrame(0.5f, 1.0f);
      pulse.InsertKeyFrame(1.0f, 0.72f);
      pulse.Duration(std::chrono::milliseconds(1200));
      pulse.IterationBehavior(wuc::AnimationIterationBehavior::Forever);
      g_wincomp.skeletonCard.StartAnimation(L"Opacity", pulse);
      g_wincomp.skeleton.Children().InsertAtTop(g_wincomp.skeletonBase);
      g_wincomp.skeleton.Children().InsertAtTop(g_wincomp.skeletonCard);
      g_wincomp.root.Children().InsertAtTop(g_wincomp.skeleton);
    }
    g_startSkeletonShown = true;
    g_wincomp.skeleton.Opacity(1.0f);
    UpdateWindowClip();  // tamano, la superelipse de la ventana y el calado de la dona
  } catch (const winrt::hresult_error& error) {
    ReportFailure(L"Windows.UI.Composition", error.code());
  }
}

void HideStartSkeleton() {
  if (!g_startSkeletonShown || !g_wincomp.skeleton) {
    return;
  }
  g_startSkeletonShown = false;
  try {
    g_wincomp.skeleton.Opacity(0.0f);  // se queda en el arbol: apagado no pinta ni recibe nada
  } catch (const winrt::hresult_error&) {
  }
}

// Lo comun a los dos motores: enganchar la pagina, sus eventos y lo que haya que cargar.
void AttachWebView() {
  g_controller->get_CoreWebView2(&g_webview);
  // En hosting con ventana tambien se acepta un arrastre externo; en composicion el motor lo
  // rechaza igual (bug abierto de WebView2), pero la propiedad se pone en los dos.
  ComPtr<ICoreWebView2Controller4> controller4;
  if (SUCCEEDED(g_controller.As(&controller4)) && controller4) {
    controller4->put_AllowExternalDrop(TRUE);
  }

  RECT bounds = {};
  GetClientRect(g_window, &bounds);
  g_controller->put_Bounds(bounds);
  g_engineBounds = bounds;
  g_engineBoundsValid = true;
  g_controller->put_IsVisible(TRUE);
  NotifyParentOrigin();  // a new engine starts with the window where it is right now
  if (g_composition) {
    // El arbol al que pinta el motor. Solo el modo de composicion lo necesita.
    if (!StartComposition()) {
      PostMessageW(g_window, WM_CLOSE, 0, 0);
      return;
    }
    if (g_dropTarget) {
      g_dropTarget->SetController(g_composition.Get());  // the OLE bridge forwards here
    }
    EventRegistrationToken cursorToken = {};
    g_composition->add_CursorChanged(
        Callback<ICoreWebView2CursorChangedEventHandler>(
            [](ICoreWebView2CompositionController* sender, IUnknown*) -> HRESULT {
              HCURSOR cursor = nullptr;
              if (sender && SUCCEEDED(sender->get_Cursor(&cursor)) && cursor) {
                g_pageCursor = cursor;
              }
              return S_OK;
            })
            .Get(),
        &cursorToken);
  }
  // The window is composition-hosted, so the engine's own background is transparent: what shows
  // through is the desktop, at the keyed pixels and at the rounded corners. A page that paints no
  // background gets the dark one from the page script, which is what this used to be.
  SetEngineBackground(true);
  g_controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);

  EventRegistrationToken messageToken = {};
  g_webview->add_WebMessageReceived(
      Callback<ICoreWebView2WebMessageReceivedEventHandler>(
          [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
            LPWSTR raw = nullptr;
            if (SUCCEEDED(args->TryGetWebMessageAsString(&raw)) && raw) {
              if (lstrcmpW(raw, L"peek:close") == 0) {
                if (g_peek) {
                  BeginClose();
                }
              } else {
                OnBarCommand(raw);
              }
              CoTaskMemFree(raw);
            }
            return S_OK;
          })
          .Get(),
      &messageToken);

  EventRegistrationToken blankToken = {};
  g_webview->add_NewWindowRequested(
      Callback<ICoreWebView2NewWindowRequestedEventHandler>(
          [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
            LPWSTR uri = nullptr;
            // Ctrl+click is the peek; Ctrl+Shift+click is the one that becomes another window. A
            // page that calls window.open on its own finds the flag empty, so it keeps today's
            // behaviour: the page changes in place.
            const bool ctrlClick =
                g_ctrlClickArmed && GetTickCount64() - g_ctrlClickTick <= kCtrlClickWindow;
            const bool peek = ctrlClick && g_ctrlClickPeek;
            g_ctrlClickArmed = false;  // one window per real gesture
            g_ctrlClickPeek = false;
            if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
              if (ctrlClick) {
                // A link the user asked for: another window. A non-web scheme is not another page
                // (mailto:, blob:, javascript:), so it is left to the engine instead of replacing
                // this window.
                if (IsWebAddress(uri)) {
                  OpenNewInstance(uri, false, peek);  // same size, place, container and corners
                }
              } else {
                Navigate(uri);
              }
              CoTaskMemFree(uri);
            }
            args->put_Handled(TRUE);
            return S_OK;
          })
          .Get(),
      &blankToken);

  EventRegistrationToken navigatedToken = {};
  g_webview->add_NavigationCompleted(
      Callback<ICoreWebView2NavigationCompletedEventHandler>(
          [](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
            std::wstring landed;
            if (sender) {
              LPWSTR source = nullptr;
              if (SUCCEEDED(sender->get_Source(&source)) && source) {
                landed = source;
                CoTaskMemFree(source);
              }
            }
            // El documento vacio con el que nace el motor tambien "completa" y no es la pagina
            // que el esqueleto tapa: si se toma por ella, el esqueleto se retira antes de que la
            // pagina llegue.
            const bool blank = landed.empty() || landed == L"about:blank";
            // Una navegacion cancelada no es la pagina: la que sigue sigue tapada por el esqueleto.
            COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
            const bool cancelled =
                args && SUCCEEDED(args->get_WebErrorStatus(&status)) &&
                status == COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED;
            if (!cancelled && (g_showingBar || !blank)) {
              // La pagina (o el bar, que no es una pagina) ya esta: el bloque se va.
              HideStartSkeleton();
            }
            if (!g_showingBar && !landed.empty()) {
              g_url = landed;
              ++g_documents;  // a page really landed: from here on, back means somewhere real
              // The strip may be sitting over this page: its field says where the page went.
              RefreshStripAddress();
              RefreshStripHistory();
              // A new document means the panel that lived in the old one is gone with it.
              g_pagePanel.clear();
            }
            RunColourKey();  // un documento nuevo empieza sin filtro
            ApplyPageCorner();  // ... y sin esquinas: el recorte vive en el documento
            StartFit();
            if (g_restoreZoom > 0.0 && g_controller) {
              // El zoom que tenia la pagina antes de recrear el motor: el ajuste lo recalcula
              // igual, pero si se habia cambiado a mano no se pierde.
              g_controller->put_ZoomFactor(g_restoreZoom);
              g_cornerZoom = g_restoreZoom;
              ApplyPageCorner();
              g_restoreZoom = 1.0;
            }
            return S_OK;
          })
          .Get(),
      &navigatedToken);

  auto startFirstNavigation = []() {
    if (g_pendingSet) {
      g_pendingSet = false;
      const std::wstring target = g_pendingTarget;
      g_pendingTarget.clear();
      if (target.empty()) {
        ShowBar();
      } else {
        Navigate(target);
      }
      return;
    }
    if (g_startTarget.empty()) {
      ShowBar();
    } else {
      const int stateZoom = g_stateZoom;  // Navigate lo pierde
      Navigate(g_startTarget);
      g_stateZoom = stateZoom;  // ... y un .to conserva el suyo
    }
  };
  g_webview->AddScriptToExecuteOnDocumentCreated(kPageScript, nullptr);
  startFirstNavigation();
}

void CreateWebView() {
  const std::wstring folder = UserDataFolder();
  if (kCrispText) {
    SetEnvironmentVariableW(kCrispArgsVar, kCrispArgs);
  }
  const HRESULT started = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, folder.empty() ? nullptr : folder.c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
          [](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
            if (FAILED(result) || !environment) {
              if (result == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) {
                ReportMissingRuntime();  // solo este codigo significa que falta el runtime
              } else {
                ReportFailure(L"CreateCoreWebView2EnvironmentWithOptions", result);
              }
              PostMessageW(g_window, WM_CLOSE, 0, 0);
              return S_OK;
            }
            g_environment = environment;  // the strip reuses it rather than opening a second one
            // The container this window asked for, as a profile inside the same data folder: asking
            // for the name is what opens it, or creates it the first time.
            ComPtr<ICoreWebView2ControllerOptions> options;
            ComPtr<ICoreWebView2Environment10> environment10;
            if (!g_container.empty()) {
              if (FAILED(environment->QueryInterface(IID_PPV_ARGS(&environment10))) ||
                  !environment10) {
                ReportFailure(L"ICoreWebView2Environment10", (HRESULT)E_NOINTERFACE);
                PostMessageW(g_window, WM_CLOSE, 0, 0);
                return S_OK;
              }
              HRESULT made = environment10->CreateCoreWebView2ControllerOptions(&options);
              if (SUCCEEDED(made)) {
                made = options->put_ProfileName(g_container.c_str());
              }
              if (FAILED(made) || !options) {
                // Never retried without options: that would open the page in the shared profile,
                // which is exactly the session a container exists to keep apart.
                ReportFailure(L"CreateCoreWebView2ControllerOptions", made);
                PostMessageW(g_window, WM_CLOSE, 0, 0);
                return S_OK;
              }
              g_controllerOptions = options;  // the create call below reads it after this returns
            }

            ComPtr<ICoreWebView2Environment3> environment3;
            if (FAILED(environment->QueryInterface(IID_PPV_ARGS(&environment3))) || !environment3) {
              ReportFailure(L"ICoreWebView2Environment3", E_NOINTERFACE);
              PostMessageW(g_window, WM_CLOSE, 0, 0);
              return S_OK;
            }
            const ComPtr<ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>
                composed =
                    Callback<ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
                        [](HRESULT controllerResult,
                           ICoreWebView2CompositionController* composition) -> HRESULT {
                          if (FAILED(controllerResult) || !composition) {
                            ReportFailure(L"CreateCoreWebView2CompositionController",
                                          controllerResult);
                            PostMessageW(g_window, WM_CLOSE, 0, 0);
                            return S_OK;
                          }
                          g_composition = composition;
                          // El controlador de composicion tambien responde a la API del controlador
                          // -- bounds, visibilidad, zoom, foco -- asi que el resto del archivo no
                          // cambia.
                          if (FAILED(composition->QueryInterface(IID_PPV_ARGS(&g_controller))) ||
                              !g_controller) {
                            ReportFailure(L"ICoreWebView2Controller", (HRESULT)E_NOINTERFACE);
                            PostMessageW(g_window, WM_CLOSE, 0, 0);
                            return S_OK;
                          }
                          AttachWebView();
                          return S_OK;
                        });
            const HRESULT composedStarted =
                options ? environment10->CreateCoreWebView2CompositionControllerWithOptions(
                              g_window, options.Get(), composed.Get())
                        : environment3->CreateCoreWebView2CompositionController(g_window,
                                                                               composed.Get());
            if (FAILED(composedStarted)) {
              ReportFailure(L"CreateCoreWebView2CompositionController", composedStarted);
              PostMessageW(g_window, WM_CLOSE, 0, 0);
            }
            return S_OK;
          })
          .Get());

  if (FAILED(started)) {
    if (started == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) {
      ReportMissingRuntime();  // solo este codigo significa que falta el runtime
    } else {
      ReportFailure(L"CreateCoreWebView2EnvironmentWithOptions", started);
    }
    PostMessageW(g_window, WM_CLOSE, 0, 0);
  }
}

// The engine lives inside the window: replacing it -- another container -- is closing this one and
// creating the next, which loads whatever g_pendingTarget carries.
void TeardownEngine() {
  if (g_dropTarget) {
    g_dropTarget->SetController(nullptr);  // the controller dies with the engine
  }
  g_webview.Reset();
  if (g_controller) {
    g_controller->Close();
    g_controller.Reset();
  }
  g_composition.Reset();
  g_wincomp = WinComposition{};
  g_engineBoundsValid = false;
  g_parentOriginValid = false;  // the new engine has to be told where the window is
  g_flipApplied = false;
  g_startSkeletonShown = false;
  g_pageCursor = nullptr;
}

// Another container is another profile: the page lives inside the engine, so it is closed and opened
// again -- the same shape as Firefox's "reopen in container". Window, size and zoom stay, and the
// cookies the page had in the container it leaves stay there.
void SwitchContainer(const std::wstring& name) {
  const std::wstring wanted = SanitiseContainerName(name);
  if (SameContainer(g_container, wanted)) {
    return;
  }
  g_container = wanted;
  RememberContainer(wanted);  // the menu every copy shows comes from the options file
  if (!g_window) {
    return;
  }
  if (g_showingBar) {
    g_settingsPanel = true;  // the panel that asked comes back, showing the answer it got
  }
  if (!g_controller) {
    return;  // the engine is still starting, and no panel is reachable before it exists
  }
  // The engine is never replaced from here: this runs inside the engine's own message handler, so the
  // teardown is a command the message loop runs right afterwards.
  PostMessageW(g_window, kHotkeyMessage, kCommandContainer, 0);
}

// Without a child window there is nobody else to deliver pointer input: every mouse message is
// translated into the engine's own vocabulary, in client coordinates.
// Pointer input in composition hosting has to be handed to the engine by the host: there is no
// child HWND to receive it. Shared by the window and by the strip, each with its own controller.
void SendMouseTo(ICoreWebView2CompositionController* composition, HWND window, UINT message,
                 WPARAM wparam, LPARAM lparam) {
  if (!composition) {
    return;
  }
  POINT point = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
  COREWEBVIEW2_MOUSE_EVENT_KIND kind = COREWEBVIEW2_MOUSE_EVENT_KIND_MOVE;
  UINT32 keys = COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_NONE;
  UINT32 data = 0;
  switch (message) {
    case WM_MOUSEMOVE:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_MOVE;
      break;
    case WM_LBUTTONDOWN:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_LEFT_BUTTON_DOWN;
      keys = COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_LEFT_BUTTON;
      break;
    case WM_LBUTTONUP:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_LEFT_BUTTON_UP;
      break;
    case WM_LBUTTONDBLCLK:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_LEFT_BUTTON_DOUBLE_CLICK;
      keys = COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_LEFT_BUTTON;
      break;
    case WM_RBUTTONDOWN:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_RIGHT_BUTTON_DOWN;
      keys = COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_RIGHT_BUTTON;
      break;
    case WM_RBUTTONUP:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_RIGHT_BUTTON_UP;
      break;
    case WM_MBUTTONDOWN:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_MIDDLE_BUTTON_DOWN;
      keys = COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_MIDDLE_BUTTON;
      break;
    case WM_MBUTTONUP:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_MIDDLE_BUTTON_UP;
      break;
    case WM_MOUSEWHEEL: {
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_WHEEL;
      data = (UINT32)(SHORT)HIWORD(wparam);
      POINT screen = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
      ScreenToClient(window, &screen);
      point = screen;
      break;
    }
    case WM_MOUSELEAVE:
      kind = COREWEBVIEW2_MOUSE_EVENT_KIND_LEAVE;
      point = {0, 0};
      break;
    default:
      return;
  }
  // The visual is mirrored on the flipped axes; the engine must hit-test the page at the point the
  // user is actually looking at. The strip is a separate engine and is never flipped.
  if (window == g_window) {
    RECT client = {};
    if (GetClientRect(window, &client)) {
      if (g_flipH) {
        point.x = client.right - 1 - point.x;
      }
      if (g_flipV) {
        point.y = client.bottom - 1 - point.y;
      }
    }
  }
  // The buttons held have to travel with EVERY event, not only with the press: a move that does
  // not say the left button is still down is read as a plain hover, which is why dragging over
  // text selected nothing. Shift and Control go too, so extending a selection works.
  if (wparam & MK_LBUTTON) {
    keys |= COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_LEFT_BUTTON;
  }
  if (wparam & MK_RBUTTON) {
    keys |= COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_RIGHT_BUTTON;
  }
  if (wparam & MK_MBUTTON) {
    keys |= COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_MIDDLE_BUTTON;
  }
  if (wparam & MK_SHIFT) {
    keys |= COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_SHIFT;
  }
  if (wparam & MK_CONTROL) {
    keys |= COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS_CONTROL;
  }
  composition->SendMouseInput(kind, (COREWEBVIEW2_MOUSE_EVENT_VIRTUAL_KEYS)keys, data, point);
}

void ForwardMouse(UINT message, WPARAM wparam, LPARAM lparam) {
  SendMouseTo(g_composition.Get(), g_window, message, wparam, lparam);
}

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

constexpr wchar_t kStripTemplate[] = LR"HTML(<!doctype html>
<html><head><meta charset="utf-8"><style>
  :root{color-scheme:dark}
  *{box-sizing:border-box;margin:0;padding:0;font-family:"Segoe UI",sans-serif}
  html,body{height:100%;background:transparent;overflow:hidden;color:#d7e1ea}
  body{user-select:none;cursor:default}
  #bar{display:flex;align-items:center;gap:%GAP%px;height:100%;padding:%PAD%px;overflow-x:auto;
    overflow-y:hidden;background:#0f141b;border:1px solid #2b3644;border-radius:6px;
    opacity:.55;transition:opacity .14s ease}
  #bar:hover{opacity:1}
  #bar::-webkit-scrollbar{width:0;height:0}
  /* The address field is the first thing to fall: the line exists for the buttons. It and Go start
     hidden, and the host shows them only when the window is wide enough to hold them. */
  #url{flex:0 0 %URLW%px;min-width:0;height:%BTN%px;padding:0 4px;font-size:11px;color:#eaf2f8;background:#060a0f;
    border:1px solid #2b3644;border-radius:4px;user-select:text;display:none}
  #url:focus{outline:none;border-color:#4a90c2}
  button{flex:0 0 %BTN%px;height:%BTN%px;font-size:11px;line-height:1;cursor:pointer;color:#9db2c6;
    background:#1a2330;border:1px solid #2b3644;border-radius:4px}
  button:hover{color:#fff;background:#253141}
  button:disabled{color:#46586a;background:#141c26;border-color:#1e2833;cursor:default}
  #pin.on{color:#eaf2f8;background:#2c4152;border-color:#4a90c2}
  #go{display:none;align-items:center;justify-content:center}
</style></head><body><div id="bar"><input id="url" type="text" spellcheck="false" autocomplete="off" placeholder="url o busqueda" value="%URL%"><button id="go" title="Go"><svg width="12" height="12" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"><circle cx="6.8" cy="6.8" r="5"/><path d="M10.1 10.1 15 15"/></svg></button><button id="back" title="Back"%DISABLED%>&#8249;</button><button id="fwd" title="Forward"%DISABLED%>&#8250;</button><button id="setupbtn" title="Instalar tinybrowser"><svg width="12" height="12" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"><path d="M8 2v6.5"/><path d="M5 5.8 8 8.8 11 5.8"/><path d="M2.5 11.5v2h11v-2"/></svg></button><button id="options" title="Opciones"><svg width="12" height="12" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"><path d="M2 4h12M2 8h12M2 12h12"/><path d="M6 2v4M10 6v4M5 10v4"/></svg></button><button id="help" title="Comandos y atajos">?</button><button id="pin" title="Fijar: siempre encima"><svg width="12" height="12" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M12 17v5"/><path d="M9 10.76a2 2 0 0 1-1.11 1.79l-1.78.9A2 2 0 0 0 5 15.24V16a1 1 0 0 0 1 1h12a1 1 0 0 0 1-1v-.76a2 2 0 0 0-1.11-1.79l-1.78-.9A2 2 0 0 1 15 10.76V7a1 1 0 0 1 1-1 2 2 0 0 0 0-4H8a2 2 0 0 0 0 4 1 1 0 0 1 1 1z"/></svg></button><button id="close" title="Cerrar">&#10005;</button></div>
<script>
(function () {
  function send(message) { try { window.chrome.webview.postMessage(message); } catch (e) { } }
  var url = document.getElementById("url");
  function submit() {
    var value = url.value.trim();
    if (value) { send("G" + value); }
  }
  document.getElementById("go").onclick = submit;
  url.onkeydown = function (e) { if (e.key === "Enter") { e.preventDefault(); submit(); } };
  document.getElementById("back").onclick = function () { send("B"); };
  document.getElementById("fwd").onclick = function () { send("F"); };
  document.getElementById("setupbtn").onclick = function () { send("L"); };
  document.getElementById("options").onclick = function () { send("O"); };
  document.getElementById("help").onclick = function () { send("H"); };
  document.getElementById("pin").onclick = function () { send("J"); };
  document.getElementById("close").onclick = function () { send("X"); };
  // One line has nothing to scroll vertically, so the wheel walks it sideways instead.
  var bar = document.getElementById("bar");
  bar.addEventListener("wheel", function (e) {
    bar.scrollLeft += (e.deltaY || e.deltaX);
    e.preventDefault();
  }, { passive: false });
  url.focus();
  url.select();
})();
</script></body></html>)HTML";

HWND g_stripWindow = nullptr;
HWND g_stripOwner = nullptr;  // the window the strip is nailed above
bool g_stripShown = false;
bool g_stripPendingShow = false;  // asked for before its engine finished loading
ComPtr<ICoreWebView2Controller> g_stripController;
ComPtr<ICoreWebView2> g_stripWebview;
ComPtr<ICoreWebView2CompositionController> g_stripComposition;
ComPtr<IDCompositionDevice> g_stripDevice;
ComPtr<IDCompositionTarget> g_stripTarget;
ComPtr<IDCompositionVisual> g_stripRoot;
HCURSOR g_stripCursor = nullptr;
bool g_stripFieldShown = false;  // whether the page is currently showing the address field

void ShowStrip();  // used by the engine's own first page, defined below with the rest

// A JavaScript string literal: an address can hold quotes and backslashes, and the strip is updated
// in place instead of being rebuilt on every show.
std::wstring JsLiteral(const std::wstring& text) {
  std::wstring out = L"'";
  for (wchar_t c : text) {
    if (c == L'\\' || c == L'\'') {
      out += L'\\';
    }
    if (c == L'\r' || c == L'\n') {
      continue;
    }
    out += c;
  }
  out += L'\'';
  return out;
}

// The strip can stay open across a navigation, so its field has to follow the page -- a link clicked
// in the page changes it too. The field is left alone while it has the caret: that is someone typing.
void RefreshStripAddress() {
  if (!g_stripShown || !g_stripWebview) {
    return;
  }
  const std::wstring script =
      L"(function(){var el=document.getElementById('url');"
      L"if(el&&el.style.display!=='none'&&document.activeElement!==el){el.value=" +
      JsLiteral(g_url) + L";}})();";
  g_stripWebview->ExecuteScript(script.c_str(), nullptr);
}

// Whether there is anywhere to go: the engine knows, and the strip's two arrows say so instead of
// promising a step that would do nothing.
void RefreshStripHistory() {
  if (!g_stripShown || !g_stripWebview || !g_webview) {
    return;
  }
  BOOL back = FALSE;
  BOOL forward = FALSE;
  g_webview->get_CanGoBack(&back);
  g_webview->get_CanGoForward(&forward);
  // The first document of a window has nothing behind it, whatever the page did with its own history
  // while it loaded.
  if (g_documents < 2) {
    back = FALSE;
  }
  const std::wstring script =
      std::wstring(
          L"(function(){var b=document.getElementById('back');var f=document.getElementById('fwd');") +
      L"if(b){b.disabled=" + std::wstring(back ? L"false" : L"true") +
      L";}if(f){f.disabled=" + std::wstring(forward ? L"false" : L"true") + L";}})();";
  g_stripWebview->ExecuteScript(script.c_str(), nullptr);
}

// The pin says whether this window is over everything else. The button follows the state; the state
// never follows the button.
void RefreshStripPin() {
  if (!g_stripShown || !g_stripWebview) {
    return;
  }
  const std::wstring script = std::wstring(
      L"(function(){var b=document.getElementById('pin');if(b){b.className=") +
      (g_pinned ? L"'on';b.title='Fijada: siempre encima'" : L"'off';b.title='Sin fijar: una ventana normal'") +
      L";}})();";
  g_stripWebview->ExecuteScript(script.c_str(), nullptr);
}

std::wstring BuildStripHtml() {
  std::wstring html(kStripTemplate);
  ReplaceToken(&html, L"%URL%", EscapeAttribute(g_url));
  const std::wstring disabled = g_url.empty() ? L" disabled" : L"";
  for (size_t slot = html.find(L"%DISABLED%"); slot != std::wstring::npos;
       slot = html.find(L"%DISABLED%", slot)) {
    html.replace(slot, 10, disabled);
    slot += disabled.size();
  }
  // The same numbers the width is computed with, so the line and the window can never disagree.
  wchar_t number[16] = {};
  wsprintfW(number, L"%d", kStripButton);
  ReplaceToken(&html, L"%BTN%", number);
  wsprintfW(number, L"%d", kStripGapPx);
  ReplaceToken(&html, L"%GAP%", number);
  wsprintfW(number, L"%d", kStripPadding);
  ReplaceToken(&html, L"%PAD%", number);
  wsprintfW(number, L"%d", kStripUrl);
  ReplaceToken(&html, L"%URLW%", number);
  return html;
}

// A JavaScript double-quoted string literal: the panel travels as HTML inside the page.
std::wstring JsString(const std::wstring& text) {
  std::wstring out = L"\"";
  for (wchar_t c : text) {
    if (c == L'\\' || c == L'"') {
      out += L'\\';
    }
    if (c == L'\r' || c == L'\n') {
      continue;
    }
    out += c;
  }
  out += L'"';
  return out;
}

constexpr wchar_t kPanelStyle[] = LR"CSS(<style>
#tiny-panel{position:fixed;inset:0;z-index:2147483647;box-sizing:border-box;overflow:auto;
  background:rgba(9,13,19,.95);color:#9db2c6;font:10px/1.2 "Segoe UI",sans-serif;padding:3px 6px}
#tiny-panel .title{color:#7fb3d5;margin-bottom:2px}
#tiny-panel .close{position:absolute;right:5px;top:3px;padding:0 3px}
#tiny-panel label{display:flex;align-items:center;gap:4px;margin:0;cursor:pointer}
#tiny-panel input[type=checkbox]{width:11px;height:11px;margin:0;accent-color:#4a90c2}
#tiny-panel .range{display:flex;justify-content:space-between;cursor:default}
#tiny-panel input[type=range]{display:block;width:100%;height:10px;margin:0;accent-color:#4a90c2}
#tiny-panel .value{color:#7fb3d5}
#tiny-panel .inline{cursor:default}
#tiny-panel .inline input[type=range]{flex:1 1 auto;width:auto;min-width:0}
#tiny-panel button{font:inherit;color:#9db2c6;background:#1a2330;border:1px solid #2b3644;
  border-radius:4px;padding:1px 4px;cursor:pointer}
#tiny-panel button:disabled{color:#46586a;background:#141c26;border-color:#1e2833;cursor:default}
#tiny-panel select{font:inherit;color:#eaf2f8;background:#060a0f;border:1px solid #2b3644;
  border-radius:3px;max-width:110px}
#tiny-panel select:focus{outline:none;border-color:#4a90c2}
#tiny-panel input[type=text]{font:inherit;color:#eaf2f8;background:#060a0f;border:1px solid #4a90c2;
  border-radius:3px;width:90px}
#tiny-panel input[type=text]:focus{outline:none}
#tiny-panel .cont{display:flex;align-items:center;gap:4px}
#tiny-panel .actions{display:flex;gap:3px;margin:2px 0}
#tiny-panel .actions button{flex:1 1 0;min-width:0;overflow:hidden;white-space:nowrap;text-overflow:ellipsis}
#tiny-panel .wide{display:block;width:100%;height:18px;margin-top:3px;font-size:10px}
#tiny-panel .note{margin-top:3px;color:#5b6b7d}
#tiny-panel .k{display:inline-block;min-width:58px;color:#7fb3d5}
</style>)CSS";

std::wstring BuildPagePanelHtml(const std::wstring& which) {
  wchar_t range[8] = {};
  wsprintfW(range, L"%d", g_keyRange);
  wchar_t corners[8] = {};
  wsprintfW(corners, L"%d", g_cornerRadius);
  wchar_t alpha[8] = {};
  wsprintfW(alpha, L"%d", g_alpha);
  std::wstring html(kPanelStyle);
  if (which == L"settings") {
    html += L"<div class='title'>Opciones<button class='close' data-cmd='Z'>&#10005;</button></div>";
    // Same row as the bar's panel, and the same per-window meaning.
    html += std::wstring(
                L"<label class='inline' title='Solo esta ventana'><span>Esquinas</span>"
                L"<input type='range' id='tp-corner' min='0' max='256' step='1' value='") +
            corners + L"'><span class='value' id='tp-cornerval'>" + corners + L"</span></label>";
    // Ghost: the fade covers the whole window, keyed holes included in the multiply, and the pass is
    // the mouse going to whatever is behind. Two rows, two independent per-window properties.
    html += std::wstring(L"<label class='range'><span>Opacidad</span>"
                         L"<span class='value' id='tp-alphaval'>") +
            alpha + L"</span></label>";
    html += std::wstring(L"<input type='range' id='tp-alpha' min='20' max='100' step='5' value='") +
            alpha + L"'>";
    html += std::wstring(L"<label><input type='checkbox' id='tp-pass'") +
            (g_pass ? L" checked" : L"") + L"><span>Dejar pasar el mouse</span></label>";
    // Per window, like the corners: the same flag Ctrl+Alt+O flips.
    html += std::wstring(L"<label><input type='checkbox' data-on='O1' data-off='O0'") +
            (g_noHide ? L" checked" : L"") + L"><span>No ocultable</span></label>";
    // The same row the bar's panel has: the machine's menu, and a name typed in its place. Changing it
    // from here reloads the page, because the page is what lives in the container.
    html += std::wstring(L"<label class='cont'><span>Contenedor</span><select id='tp-container'>") +
            ContainerOptions() +
            L"</select><input type='text' id='tp-containernew' maxlength='24' placeholder='nombre' "
            L"hidden></label>";
    html += std::wstring(L"<label><input type='checkbox' id='tp-nooverlap' data-on='N1' data-off='N0'") +
            (g_blockOverlap ? L" checked" : L"") + L"><span>No solapar ventanas</span></label>";
    html += std::wstring(L"<label><input type='checkbox' id='tp-push' data-on='P1' data-off='P0'") +
            (g_pushOthers ? L" checked" : L"") + (g_blockOverlap ? L"" : L" disabled") +
            L"><span>Al arrastrar, empujar otras</span></label>";
    html += std::wstring(L"<label><input type='checkbox' data-on='Y1' data-off='Y0'") +
            (g_trayOnly ? L" checked" : L"") + L"><span>Solo en notificaciones</span></label>";
    html += std::wstring(L"<label><input type='checkbox' data-on='Q1' data-off='Q0'") +
            (g_stripStays ? L" checked" : L"") + L"><span>La tira queda abierta</span></label>";
    html += std::wstring(L"<label><input type='checkbox' data-on='W1' data-off='W0'") +
            (g_stripCloseWindow ? L" checked" : L"") +
            L"><span>La X de la tira cierra la ventana</span></label>";
    html += L"<button class='wide' data-cmd='L'>Guardar al inicio</button>"
            L"<button class='wide' data-cmd='D'>Abrir carpeta</button>";
    html +=
        std::wstring(
            L"<label class='range'><span>Rango del color</span><span class='value' id='tp-rangeval'>") +
        range + L"</span></label>";
    html += std::wstring(L"<input type='range' min='0' max='40' step='1' value='") + range +
            L"' data-on='T'>";
    return html;
  }
  if (which == L"setup") {
    const SetupInfo setup = DescribeSetup();
    html +=
        L"<div class='title'>Instalaci&oacute;n<button class='close' data-cmd='Z'>&#10005;</button></div>";
    html += L"<div class='actions'><button data-cmd='I'>" + EscapeAttribute(setup.action) +
            L"</button><button data-cmd='U'" + std::wstring(setup.installed ? L"" : L" disabled") +
            L">Quitar</button></div>";
    html += std::wstring(L"<label><input type='checkbox' data-on='K1' data-off='K0'") +
            (FileExists(DesktopShortcutPath()) ? L" checked" : L"") +
            (setup.installed ? L"" : L" disabled") + L"><span>Icono en el escritorio</span></label>";
    html += L"<div class='note'>" + EscapeAttribute(setup.note) + L"</div>";
    return html;
  }
  html += L"<div class='title'>Comandos<button class='close' data-cmd='Z'>&#10005;</button></div>";
  html += L"<div><span class='k'>Ctrl+Alt+S</span>barra</div>";
  html += L"<div><span class='k'>Ctrl+Alt+T</span>ventana nueva</div>";
  html += L"<div><span class='k'>Ctrl+Alt+D</span>duplicar</div>";
  html += L"<div><span class='k'>Ctrl+Alt+G</span>guardar / cargar</div>";
  html += L"<div><span class='k'>Ctrl+Alt+L</span>linkear la ventana</div>";
  html += L"<div><span class='k'>Ctrl+Alt+0&hellip;9</span>abrir atajo</div>";
  html += L"<div><span class='k'>Ctrl+Alt+May&uacute;s+0&hellip;9</span>guardar atajo</div>";
  html += L"<div><span class='k'>Ctrl+Alt+Z</span>atr&aacute;s</div>";
  html += L"<div><span class='k'>Ctrl+Alt+A</span>ocultar</div>";
  html += L"<div><span class='k'>Ctrl+Alt+W</span>ocultar una</div>";
  html += L"<div><span class='k'>Ctrl+Alt+O</span>no ocultable</div>";
  html += L"<div><span class='k'>Ctrl+Alt+C</span>gotero</div>";
  html += L"<div><span class='k'>Ctrl+Alt+F</span>pasar el rat&oacute;n (switch)</div>";
  html += L"<div><span class='k'>Ctrl+Alt++ / -</span>opacidad &plusmn;5</div>";
  html += L"<div><span class='k'>Ctrl+Alt+X</span>cerrar</div>";
  html += L"<div><span class='k'>Alt+arrastrar</span>mover</div>";
  return html;
}

// Opens one of the panels as a layer over the page the window is showing. The page is not touched:
// no navigation, no reload, and closing the panel leaves it exactly where it was. Over the start page
// there is nothing to preserve, so there the bar's own panels are used.
void ShowPagePanel(const wchar_t* which) {
  if (!g_webview) {
    return;
  }
  if (g_pass) {
    SetPass(false);  // the sheet lives in the page: passing clicks through it could not be used
  }
  if (g_showingBar) {
    if (lstrcmpiW(which, L"settings") == 0) {
      g_settingsPanel = true;
    } else if (lstrcmpiW(which, L"setup") == 0) {
      g_setupPanel = true;
    } else {
      g_commandsPanel = true;
    }
    ShowBar();
    return;
  }
  // The same button twice is a switch, like the chord.
  if (g_pagePanel == which) {
    RunInPage(L"(function(){var p=document.getElementById('tiny-panel');if(p){p.remove();}})();");
    g_pagePanel.clear();
    return;
  }
  g_pagePanel = which;
  const std::wstring html = BuildPagePanelHtml(g_pagePanel);
  const std::wstring script =
      L"(function(){"
      L"var old=document.getElementById('tiny-panel');if(old){old.remove();}"
      L"var d=document.createElement('div');d.id='tiny-panel';d.innerHTML=" +
      JsString(html) +
      L";"
      L"function post(m){try{window.chrome.webview.postMessage(m);}catch(e){}}"
      L"function close(){var p=document.getElementById('tiny-panel');if(p){p.remove();}post('Z');}"
      L"(document.body||document.documentElement).appendChild(d);"
      L"d.querySelectorAll('[data-on]').forEach(function(el){"
      L"el.onchange=function(){post(el.type==='checkbox'?(el.checked?el.dataset.on:el.dataset.off)"
      L":el.dataset.on+el.value);};"
      L"if(el.type==='range'){el.oninput=function(){var v=document.getElementById('tp-rangeval');"
      L"if(v){v.textContent=el.value;}};}});"
      L"d.querySelectorAll('[data-cmd]').forEach(function(el){el.onclick=function(){"
      L"var c=el.dataset.cmd;if(c==='Z'){close();}else{post(c);if(c==='L'){close();}};}});"
      // The corners travel on every step, like the bar's slider: no file, only the shape.
      L"var cr=d.querySelector('#tp-corner');"
      L"if(cr){cr.oninput=function(){post('R'+cr.value);"
      L"var v=document.getElementById('tp-cornerval');if(v){v.textContent=cr.value;}};}"
      // Ghost travels on every step, like the corners, and turning the pass on closes the sheet: it
      // lives in the page, and with clicks passing through its next press would go to the app behind.
      L"var al=d.querySelector('#tp-alpha');"
      L"if(al){al.oninput=function(){post('A'+al.value);"
      L"var v=document.getElementById('tp-alphaval');if(v){v.textContent=al.value;}};}"
      L"var ps=d.querySelector('#tp-pass');"
      L"if(ps){ps.onchange=function(){post(ps.checked?'E1':'E0');if(ps.checked){close();}};}"
      // The container row: the bar's rule, typed in place, no dialog, and a page that changes
      // container is reloaded by the host -- this panel goes away with it.
      L"var cs=d.querySelector('#tp-container'),cn=d.querySelector('#tp-containernew');"
      L"if(cs&&cn){"
      L"cs.onchange=function(){if(cs.value!=='*'){post('V'+cs.value);return;}"
      L"cs.hidden=true;cn.hidden=false;cn.focus();};"
      L"cn.onkeydown=function(e){if(e.key==='Enter'){e.preventDefault();var v=cn.value.trim();"
      L"if(v){post('V'+v);return;}cn.hidden=true;cs.hidden=false;}"
      L"else if(e.key==='Escape'){cn.hidden=true;cs.hidden=false;cn.value='';}};"
      L"cn.onblur=function(){cn.hidden=true;cs.hidden=false;cn.value='';};}"
      // Pushing without the rule above it makes no sense: it is disabled in place, not hidden.
      L"var n=d.querySelector('#tp-nooverlap'),p=d.querySelector('#tp-push');"
      L"if(n&&p){n.onchange=function(){p.disabled=!n.checked;post(n.checked?'N1':'N0');};}"
      L"d.addEventListener('click',function(e){if(e.target===d){close();}});"
      L"document.addEventListener('keydown',function(e){if(e.key==='Escape'){var q="
      L"document.getElementById('tiny-panel');if(q){q.remove();post('Z');}}},true);"
      L"})();";
  g_webview->ExecuteScript(script.c_str(), nullptr);
}

// The strip answers with the same commands as the bar. The panels open over the page instead of
// replacing it, so asking for one never takes the page away; and nothing closes the strip except the
// chord and the X.
void OnStripCommand(const std::wstring& message) {
  if (g_closing || message.empty()) {
    return;
  }
  switch (message[0]) {
    // The strip stays where it is unless the option says otherwise: the page changes underneath it,
    // which is the point of having it over a page at all.
    case L'G':
      if (!g_stripStays) {
        HideStrip();
      }
      Navigate(message.substr(1));
      break;
    case L'B':
      if (!g_url.empty()) {
        if (!g_stripStays) {
          HideStrip();
        }
        RunInPage(L"history.back()");
      }
      break;
    case L'F':
      if (!g_url.empty()) {
        if (!g_stripStays) {
          HideStrip();
        }
        RunInPage(L"history.forward()");
      }
      break;
    case L'X':
      HideStrip();
      // Option: the X closes the strip alone (the default) or the whole window.
      if (g_stripCloseWindow) {
        PostMessageW(g_window, WM_CLOSE, 0, 0);
      }
      break;
    // The pin: this window stops being always-on-top, or becomes it again.
    case L'J':
      SetPinned(!g_pinned);
      break;
    // The same panels as the bar, over the page: nothing is navigated, so closing one leaves the page
    // exactly where it was. They do not close the strip either.
    case L'O':
      ShowPagePanel(L"settings");
      break;
    case L'L':
      ShowPagePanel(L"setup");
      break;
    case L'H':
      ShowPagePanel(L"commands");
      break;
    default:
      break;
  }
}

// As wide as what it holds, never wider than its window allows: the buttons set the width, and the
// address field is the first thing to fall -- the line exists for them, and Go only exists to send
// what that field says.
int StripWidthFor(HWND owner, bool* withUrl) {
  *withUrl = false;
  RECT rect = {};
  if (!owner || !GetWindowRect(owner, &rect)) {
    return 0;
  }
  // The owner is measured in physical pixels and the line is laid out in CSS ones: the width this
  // answers with is a layout width, and the side margin belongs to that same scale.
  const int maxWidth =
      UnscaleForDpi((int)(rect.right - rect.left), WindowDpi(owner)) - kStripSide * 2;
  constexpr int kPlainButtons = 7;  // back, forward, install, options, help, pin, close
  const int plain = kPlainButtons * kStripButton + (kPlainButtons - 1) * kStripGapPx +
                    2 * kStripPadding + 2 * kStripBorder;
  const int full = plain + kStripUrl + kStripButton + 2 * kStripGapPx;  // ... with Go and the field
  *withUrl = full <= maxWidth;
  const int wanted = *withUrl ? full : plain;
  return wanted < maxWidth ? wanted : maxWidth;
}

void ApplyStripField(bool visible) {
  if (!g_stripWebview) {
    return;
  }
  const wchar_t* script =
      visible
          ? L"(function(){var u=document.getElementById('url');var b=document.getElementById('go');"
            L"u.style.display='block';b.style.display='inline-flex';u.focus();u.select();})();"
          : L"(function(){var u=document.getElementById('url');var b=document.getElementById('go');"
            L"u.style.display='none';b.style.display='none';})();";
  g_stripWebview->ExecuteScript(script, nullptr);
}

// Centred on the window, one gap above its top edge -- or below it when the screen has no room up
// there. The owner goes as the window to insert after, so the strip travels with its window in the
// z-order instead of being left behind when the window comes forward.
void PlaceStrip() {
  if (!g_stripWindow || !g_stripOwner || !IsWindow(g_stripOwner)) {
    return;
  }
  RECT owner = {};
  if (!GetWindowRect(g_stripOwner, &owner)) {
    return;
  }
  bool withUrl = false;
  const int layoutWidth = StripWidthFor(g_stripOwner, &withUrl);
  if (layoutWidth <= 0) {
    return;
  }
  // Only when the answer changes: a window that moves asks this dozens of times per gesture, and
  // the document has nothing to do with any of it.
  if (g_stripFieldShown != withUrl) {
    g_stripFieldShown = withUrl;
    ApplyStripField(withUrl);
  }
  const UINT dpi = WindowDpi(g_stripOwner);
  const int width = ScaleForDpi(layoutWidth, dpi);
  const int height = ScaleForDpi(kStripHeight, dpi);
  const int gap = ScaleForDpi(kStripGap, dpi);
  const int ownerWidth = owner.right - owner.left;
  int left = owner.left + (ownerWidth - width) / 2;
  int top = owner.top - height - gap;
  MONITORINFO info = {sizeof(info)};
  if (GetMonitorInfoW(MonitorFromWindow(g_stripOwner, MONITOR_DEFAULTTONEAREST), &info)) {
    if (top < info.rcWork.top) {
      top = owner.bottom + gap;
    }
    if (left + width > info.rcWork.right) {
      left = info.rcWork.right - width;
    }
    if (left < info.rcWork.left) {
      left = info.rcWork.left;
    }
    if (top + height > info.rcWork.bottom) {
      top = info.rcWork.bottom - height;
    }
    if (top < info.rcWork.top) {
      top = info.rcWork.top;
    }
  }
  SetWindowPos(g_stripWindow, g_stripOwner, left, top, width, height, SWP_NOACTIVATE);
  if (g_stripController) {
    RECT bounds = {0, 0, width, height};
    g_stripController->put_Bounds(bounds);
  }
}

void HideStrip() {
  g_stripPendingShow = false;
  if (!g_stripShown) {
    return;
  }
  g_stripShown = false;
  if (g_stripWindow) {
    ShowWindow(g_stripWindow, SW_HIDE);
  }
}

// Pinned is over every other window, which is what tiny has always been; unpinned is an ordinary
// window that anything may cover. The strip is part of this window and follows it in the z-order, or
// it would be a toolbar floating over applications its window is behind.
void ApplyPinned() {
  if (!g_window) {
    return;
  }
  // Changing the style needs one hide/show cycle of the window, and the strip goes with it. It is put
  // back when it was open -- unless the option says a press closes it, which is exactly this press.
  const bool stripWasShown = g_stripShown;
  // The taskbar button goes with the state: pinned is the widget that lives in the tray, unpinned is
  // a window like any other.
  ApplyTrayMode();
  SetWindowPos(g_window, g_pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  if (g_stripWindow) {
    SetWindowPos(g_stripWindow, g_pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    PlaceStrip();  // ... and back directly above its window
  }
  if (stripWasShown && g_stripStays && !g_stripShown) {
    ShowStrip();
  }
  RefreshStripPin();
  UpdateHaloOverlay();  // the band is topmost only while its window is
}

void SetPinned(bool on) {
  if (g_pinned == on) {
    return;
  }
  g_pinned = on;
  ApplyPinned();
}

// Ctrl+Alt+O and the Opciones row. Nothing to re-apply: the flag is read where hiding is decided.
void SetNoHide(bool on) {
  g_noHide = on;
}
// The engine caches the screen origin of its window to place its own popups (the link status bubble,
// dropdowns, the find bar). Composition hosting gives it no child window to ask, so the host tells it
// on every real move; a repeated origin is not sent twice.
void NotifyParentOrigin() {
  if (!g_controller || !g_window) {
    return;
  }
  RECT rect = {};
  if (!GetWindowRect(g_window, &rect)) {
    return;
  }
  if (g_parentOriginValid && rect.left == g_parentOrigin.x && rect.top == g_parentOrigin.y) {
    return;
  }
  g_parentOrigin.x = rect.left;
  g_parentOrigin.y = rect.top;
  g_parentOriginValid = true;
  g_controller->NotifyParentWindowPositionChanged();
}
// The alpha lives on the composition root, so the page's colour filter -- which sets alpha 0 on the
// picked pixels -- is multiplied, not replaced: a keyed window keeps its holes and the rest fades.
void ApplyWindowAlpha(int alpha) {
  if (!g_wincomp.root) {
    return;
  }
  g_wincomp.root.Opacity(alpha / 100.0f);
}

void SetAlpha(int alpha) {
  if (alpha < 20) {
    alpha = 20;
  }
  if (alpha > 100) {
    alpha = 100;
  }
  if (g_alpha == alpha) {
    return;
  }
  g_alpha = alpha;
  if (!g_picking) {
    ApplyWindowAlpha(g_alpha);  // the pipette reads the page, not the fade
  }
}

// The mouse goes through to whatever is behind. The resize band is its own window, so it goes with
// the pass; the strip is the window's own control and stays usable.
void SetPass(bool on) {
  if (g_pass == on || !g_window) {
    return;
  }
  g_pass = on;
  LONG_PTR style = GetWindowLongPtrW(g_window, GWL_EXSTYLE);
  // The layered bit is what makes a top-level window transparent to the mouse; the transparent bit
  // alone is a painting-order hint, and returning HTTRANSPARENT from WM_NCHITTEST only crosses
  // windows of the same thread. The alpha stays 255: it is the hit test that should be invisible,
  // not the content (the fade lives on the composition root).
  style = on ? (style | WS_EX_TRANSPARENT | WS_EX_LAYERED)
             : (style & ~(WS_EX_TRANSPARENT | WS_EX_LAYERED));
  SetWindowLongPtrW(g_window, GWL_EXSTYLE, style);
  if (on) {
    SetLayeredWindowAttributes(g_window, 0, 255, LWA_ALPHA);
  }
  SetWindowPos(g_window, nullptr, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  UpdateHaloOverlay();
}
// The window moved, resized or came forward: the strip is nailed to its top edge.
void RepositionStripIfShown() {
  if (g_stripShown) {
    PlaceStrip();
  }
}

void DestroyStrip() {
  g_stripShown = false;
  g_stripPendingShow = false;
  g_stripWebview.Reset();
  if (g_stripController) {
    g_stripController->Close();
    g_stripController.Reset();
  }
  g_stripComposition.Reset();
  g_stripRoot.Reset();
  g_stripTarget.Reset();
  g_stripDevice.Reset();
  if (g_stripWindow) {
    DestroyWindow(g_stripWindow);
    g_stripWindow = nullptr;
  }
}

LRESULT CALLBACK StripProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_SETFOCUS:
      if (g_stripController) {
        g_stripController->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
      }
      return 0;
    case WM_SETCURSOR:
      if (LOWORD(lparam) == HTCLIENT && g_stripCursor) {
        SetCursor(g_stripCursor);
        return TRUE;
      }
      break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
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
      SendMouseTo(g_stripComposition.Get(), window, message, wparam, lparam);
      return 0;
    }
    // Closing the strip is hiding it: the engine is kept for the next press.
    case WM_CLOSE:
      HideStrip();
      return 0;
    default:
      break;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

void CreateStripController(ICoreWebView2Environment* environment) {
  ComPtr<ICoreWebView2Environment3> environment3;
  if (FAILED(environment->QueryInterface(IID_PPV_ARGS(&environment3))) || !environment3) {
    return;
  }
  environment3->CreateCoreWebView2CompositionController(
      g_stripWindow,
      Callback<ICoreWebView2CreateCoreWebView2CompositionControllerCompletedHandler>(
          [](HRESULT result, ICoreWebView2CompositionController* composition) -> HRESULT {
            if (FAILED(result) || !composition || !g_stripWindow) {
              return S_OK;
            }
            g_stripComposition = composition;
            if (FAILED(composition->QueryInterface(IID_PPV_ARGS(&g_stripController))) ||
                !g_stripController) {
              return S_OK;
            }
            if (!BuildCompositionTree(g_stripWindow, composition, &g_stripDevice, &g_stripTarget,
                                      &g_stripRoot)) {
              return S_OK;
            }
            g_stripController->get_CoreWebView2(&g_stripWebview);
            RECT bounds = {};
            GetClientRect(g_stripWindow, &bounds);
            g_stripController->put_Bounds(bounds);
            g_stripController->put_IsVisible(TRUE);
            // Alpha 0 behind the line: what the CSS draws with less than full opacity lets the
            // desktop through, which is the whole point of the fade.
            ComPtr<ICoreWebView2Controller2> controller2;
            if (SUCCEEDED(g_stripController.As(&controller2)) && controller2) {
              controller2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{0, 0, 0, 0});
            }
            EventRegistrationToken cursorToken = {};
            g_stripComposition->add_CursorChanged(
                Callback<ICoreWebView2CursorChangedEventHandler>(
                    [](ICoreWebView2CompositionController* sender, IUnknown*) -> HRESULT {
                      HCURSOR cursor = nullptr;
                      if (sender && SUCCEEDED(sender->get_Cursor(&cursor)) && cursor) {
                        g_stripCursor = cursor;
                      }
                      return S_OK;
                    })
                    .Get(),
                &cursorToken);
            EventRegistrationToken messageToken = {};
            g_stripWebview->add_WebMessageReceived(
                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                    [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                      LPWSTR raw = nullptr;
                      if (SUCCEEDED(args->TryGetWebMessageAsString(&raw)) && raw) {
                        OnStripCommand(raw);
                        CoTaskMemFree(raw);
                      }
                      return S_OK;
                    })
                    .Get(),
                &messageToken);
            EventRegistrationToken loadedToken = {};
            g_stripWebview->add_NavigationCompleted(
                Callback<ICoreWebView2NavigationCompletedEventHandler>(
                    [](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                      if (g_stripPendingShow) {
                        g_stripPendingShow = false;
                        ShowStrip();  // the press that started the engine is still waiting for it
                      }
                      return S_OK;
                    })
                    .Get(),
                &loadedToken);
            const std::wstring html = BuildStripHtml();
            g_stripWebview->NavigateToString(html.c_str());
            return S_OK;
          })
          .Get());
}

void CreateStripEngine() {
  if (!g_stripWindow) {
    return;
  }
  if (g_environment) {
    CreateStripController(g_environment.Get());
    return;
  }
  const std::wstring folder = UserDataFolder();
  CreateCoreWebView2EnvironmentWithOptions(
      nullptr, folder.empty() ? nullptr : folder.c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
          [](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
            if (SUCCEEDED(result) && environment) {
              g_environment = environment;
              CreateStripController(environment);
            }
            return S_OK;
          })
          .Get());
}

void CreateStripWindow() {
  if (g_stripWindow) {
    return;
  }
  WNDCLASSEXW windowClass = {};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = StripProc;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.lpszClassName = kStripClass;
  windowClass.hbrBackground = nullptr;
  RegisterClassExW(&windowClass);
  // No redirection bitmap: the engine's pixels reach the desktop compositor directly, which is what
  // makes a half-opacity line actually see-through. WS_EX_TOOLWINDOW keeps it out of the taskbar
  // and out of Alt+Tab -- it is part of the window it belongs to, not a window of its own. Topmost
  // only while the window it belongs to is.
  g_stripWindow = CreateWindowExW(WS_EX_TOOLWINDOW | (g_pinned ? WS_EX_TOPMOST : 0) |
                                      WS_EX_NOREDIRECTIONBITMAP,
                                  kStripClass, kTitle, WS_POPUP, 0, 0, 10,
                                  ScaleForDpi(kStripHeight, WindowDpi(g_window)), nullptr,
                                  nullptr, GetModuleHandleW(nullptr), nullptr);
  if (!g_stripWindow) {
    return;
  }
  CreateStripEngine();
}

void ShowStrip() {
  if (!g_window) {
    return;
  }
  if (!g_stripWindow) {
    CreateStripWindow();
  }
  if (!g_stripWindow) {
    return;
  }
  g_stripOwner = g_window;
  if (!g_stripController) {
    g_stripPendingShow = true;  // the engine is still starting; its first page shows the strip
    return;
  }
  PlaceStrip();
  // The address is refreshed in place: the strip is one engine kept warm, not a page rebuilt on
  // every press.
  if (g_stripWebview) {
    const std::wstring script =
        L"(function(){var el=document.getElementById('url');if(el){el.value=" + JsLiteral(g_url) +
        L";el.select();}})();";
    g_stripWebview->ExecuteScript(script.c_str(), nullptr);
  }
  ShowWindow(g_stripWindow, SW_SHOWNOACTIVATE);
  g_stripShown = true;
  RefreshStripHistory();  // the page may have moved while the strip was hidden
  RefreshStripPin();      // ... and so may the window's own pin
}

// Ctrl+Alt+S is a switch on the strip. A window with no page has nothing to put it over, so that one
// keeps the start page it always had.
void ToggleStrip() {
  if (g_stripShown || g_stripPendingShow) {
    HideStrip();
    return;
  }
  ShowStrip();
}

void ToggleStartSurface() {
  if (g_url.empty() || g_showingBar) {
    HideStrip();
    ShowBar();
    return;
  }
  ToggleStrip();
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int showCommand) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  // Explorer can restart while the app runs; it asks every window with this message to put its
  // notification icon back.
  g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  const std::wstring arguments = Trim(commandLine ? commandLine : L"");
  // What Settings > Installed apps runs: no window, no engine, and nothing restated on the way out.
  if (lstrcmpiW(arguments.c_str(), L"--uninstall") == 0) {
    return UninstallFromCommandLine();
  }
  // The login entry and the install panel both run this one: no window, no engine, no options read.
  // Only the login entry carries --startup; an update restarts the listener without reopening the
  // startup snapshots.
  if (lstrcmpiW(arguments.c_str(), L"--listener") == 0 ||
      lstrcmpiW(arguments.c_str(), L"--listener --startup") == 0) {
    return RunListener(lstrcmpiW(arguments.c_str(), L"--listener --startup") == 0);
  }
  LoadSettings();
  // The container list moved to the user's data folder: import the rows the old options file still
  // has before anything reads the list or adds to it.
  MigrateContainersOnce();
  // The association records the path of the exe that wrote it, so it is restated on every start:
  // after moving the exe, double-clicking one of those files still opens this build.
  EnsureAssociation();
  WriteUninstallEntry();  // the version Settings shows follows the copy that is installed
  // Options in front of the address, all optional: --place x y width height (the spot a duplicate was
  // given), --key (the colours it had keyed, as the same decimal list the .to files use), --range (its
  // margin, only when that one was not the app-wide value), --radius (the corners it had, 0-100),
  // --container (the profile it runs in, quoted because a name may carry a space) and --nohide (it
  // must stay on screen when the hide chords are pressed).
  std::wstring rest = arguments;
  while (StartsWith(rest, L"--")) {
    const size_t gap = rest.find(L' ');
    if (gap == std::wstring::npos) {
      break;  // an option with no value: whatever is left is the address
    }
    const std::wstring option = rest.substr(0, gap);
    rest = Trim(rest.substr(gap + 1));
    if (option == L"--place") {
      const wchar_t* at = rest.c_str();
      long values[4] = {};
      for (int i = 0; i < 4; ++i) {
        wchar_t* end = nullptr;
        values[i] = std::wcstol(at, &end, 10);
        if (end == at) {
          break;
        }
        at = end;
      }
      g_placedRect.left = (int)values[0];
      g_placedRect.top = (int)values[1];
      g_placedRect.right = (int)(values[0] + values[2]);
      g_placedRect.bottom = (int)(values[1] + values[3]);
      g_hasPlacedRect = values[2] > 0 && values[3] > 0;
      rest = Trim(rest.substr((size_t)(at - rest.c_str())));
    } else if (option == L"--key") {
      const size_t end = rest.find(L' ');
      const std::wstring list = end == std::wstring::npos ? rest : rest.substr(0, end);
      ParseColourList(list.c_str(), &g_keyColours);
      rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
    } else if (option == L"--range") {
      const long value = std::wcstol(rest.c_str(), nullptr, 10);
      g_keyRange = (int)(value < 0 ? 0 : (value > kKeyRangeMax ? kKeyRangeMax : value));
      g_keyRangeLocal = true;  // the margin of the window that was duplicated, not this one's
      const size_t end = rest.find(L' ');
      rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
    } else if (option == L"--radius") {
      const long value = std::wcstol(rest.c_str(), nullptr, 10);
      g_cornerRadius = (int)(value < 0 ? 0 : (value > kCornerMax ? kCornerMax : value));
      const size_t end = rest.find(L' ');
      rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
    } else if (option == L"--nohide") {
      g_noHide = true;  // a duplicate of a window that may not be hidden
    } else if (option == L"--alpha") {
      const long value = std::wcstol(rest.c_str(), nullptr, 10);
      g_alpha = (int)(value < 20 ? 20 : (value > 100 ? 100 : value));
      const size_t end = rest.find(L' ');
      rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
    } else if (option == L"--pass") {
      g_pass = true;  // a duplicate of a window that was passing clicks through
    } else if (option == L"--peek") {
      g_peek = true;  // a temporary window: it closes when it loses focus
    } else if (option == L"--flip-h") {
      g_flipH = true;  // no value: it is a switch like --nohide
    } else if (option == L"--flip-v") {
      g_flipV = true;
    } else if (option == L"--container") {
      // Quoted by whoever sends it, because a container name may carry a space.
      std::wstring name;
      if (!rest.empty() && rest.front() == L'"') {
        const size_t close = rest.find(L'"', 1);
        name = rest.substr(1, close == std::wstring::npos ? std::wstring::npos : close - 1);
        rest = close == std::wstring::npos ? std::wstring() : Trim(rest.substr(close + 1));
      } else {
        const size_t end = rest.find(L' ');
        name = end == std::wstring::npos ? rest : rest.substr(0, end);
        rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
      }
      g_container = SanitiseContainerName(name);
    } else if (option == L"--slot") {
      // A composite .to opens one process per window: this one shows section N of the file.
      g_slotIndex = (int)std::wcstol(rest.c_str(), nullptr, 10);
      const size_t end = rest.find(L' ');
      rest = end == std::wstring::npos ? std::wstring() : Trim(rest.substr(end + 1));
    } else {
      break;
    }
  }
  g_startTarget = Trim(rest);
  if (g_startTarget.size() >= 2 && g_startTarget.front() == L'"' && g_startTarget.back() == L'"') {
    g_startTarget = g_startTarget.substr(1, g_startTarget.size() - 2);
  }
  // Explorer hands a double-clicked .to over as the only argument, and it is a snapshot rather
  // than an address: opening it is what the file is for.
  if (IsStatePath(g_startTarget)) {
    std::vector<TinyState> states;
    if (ReadStates(g_startTarget, &states)) {
      const std::wstring statePath = g_startTarget;
      const int wanted = g_slotIndex > 0 ? g_slotIndex : 0;
      if (wanted >= (int)states.size()) {
        g_startTarget.clear();  // the file changed under a child: it opens as a bar instead
      } else {
        const TinyState& state = states[wanted];
        g_startTarget = state.url;
        if (state.hasRect) {
          g_placedRect = KeepOnDesktop(state.rect);
          g_hasPlacedRect = true;
        }
        g_stateZoom = state.zoom;
        g_keyColours = state.keyColours;
        // The window is created in the container the file carries, so the engine it starts with is
        // already that profile and nothing has to be reloaded afterwards.
        g_container = state.container;
        if (state.pinned >= 0) {
          g_pinned = state.pinned != 0;  // the window is created with the pin the file carries
        }
        if (state.radius >= 0) {
          g_cornerRadius = state.radius;  // ... and with the shape it carries
        }
        g_flipH = (state.flip & 1) != 0;  // ... and the mirror it carries
        g_flipV = (state.flip & 2) != 0;
        if (state.noHide >= 0) {
          g_noHide = state.noHide != 0;  // ... and its answer to hiding
        }
        if (state.alpha >= 0) {
          g_alpha = state.alpha;  // ... and the fade it carries
        }
        if (state.pass >= 0) {
          g_pass = state.pass != 0;  // ... and whether its mouse passed through
        }
        if (state.keyRange >= 0) {
          UseStateKeyRange(state.keyRange);  // the snapshot's margin, not the app's
        }
        RememberStateFolder(statePath);
        // Slot0 is the process Explorer, the listener or a number chord started: it brings the rest
        // of the group with it, one process per section.
        if (wanted == 0) {
          for (size_t index = 1; index < states.size(); ++index) {
            LaunchStateSlot(statePath, (int)index);
          }
        }
      }
    } else {
      g_startTarget.clear();  // unreadable: the bar, not a search for a path
    }
  }
  // The page is known from the command line, long before the engine exists. Remembering it here is
  // what lets Ctrl+Alt+D work in the first second of a new window instead of waiting for that page
  // to finish opening: the duplicate only needs to know which address to copy.
  if (!g_startTarget.empty()) {
    g_url = Normalize(g_startTarget);
  }
  // A window opened straight into a container -- by --container or by a .to -- puts that name in the
  // menu, so the other windows pick it from their panel instead of retyping it.
  RememberContainer(g_container);

  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(com)) {
    return 1;
  }
  OleInitialize(nullptr);  // the drop target is OLE, not plain COM; a failure only costs drag and drop

  const HICON iconBig = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(kIconId), IMAGE_ICON,
                                          GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
  const HICON iconSmall = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(kIconId), IMAGE_ICON,
                                            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
  g_trayIcon = iconSmall;  // the notification area shows the small one

  WNDCLASSEXW windowClass = {};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = WindowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.lpszClassName = kWindowClass;
  // No background brush: with composition hosting the window has no surface of its own, and a
  // brush here is exactly what would sit between the engine's transparent pixels and the desktop.
  windowClass.hbrBackground = nullptr;
  windowClass.hIcon = iconBig;
  windowClass.hIconSm = iconSmall;
  if (!RegisterClassExW(&windowClass)) {
    return 1;
  }

  const bool startsOnPage = !g_startTarget.empty();
  int x = 0;
  int y = 0;
  const UINT dpi = WindowDpi(nullptr);
  int width = ScaleForDpi(startsOnPage ? kWidth : kBarWidth, dpi);
  int height = ScaleForDpi(startsOnPage ? kHeight : kBarHeight, dpi);
  if (g_hasPlacedRect) {
    x = g_placedRect.left;
    y = g_placedRect.top;
    width = g_placedRect.right - g_placedRect.left;
    height = g_placedRect.bottom - g_placedRect.top;
  } else {
    DefaultPlacement(width, height, &x, &y);
  }
  // No redirection bitmap: the window owns no GDI surface, so what shows is exactly the composition
  // tree, alpha included. Without this the page could never be see-through to the desktop.
  // WS_EX_TOOLWINDOW is what keeps the button out of the taskbar (and out of Alt+Tab): the same
  // window, the same engine, only without a shell entry of its own.
  // La ventana se compone del arbol de DirectComposition en todos los casos: es lo que permite que
  // la pagina dibuje sus esquinas con alfa -- y el drag and drop de archivos llega por el IDropTarget
  // del host, que reenvia al motor.
  // A .to can open unpinned: then the window is born as a normal window, with its taskbar button.
  const bool toolWindow = (g_pinned && g_trayOnly) || g_peek;
  const DWORD exStyle = (g_pinned ? WS_EX_TOPMOST : WS_EX_APPWINDOW) |
                        (toolWindow ? WS_EX_TOOLWINDOW : 0) | WS_EX_NOREDIRECTIONBITMAP |
                        (g_pass ? (WS_EX_TRANSPARENT | WS_EX_LAYERED) : 0);
  g_window = CreateWindowExW(
      exStyle, kWindowClass, kTitle, WS_POPUP,
      x, y, width, height,
      nullptr, nullptr, instance, nullptr);
  if (!g_window) {
    return 1;
  }
  if (g_pass) {
    SetLayeredWindowAttributes(g_window, 0, 255, LWA_ALPHA);
  }
  // The OLE drop target is the host's, because the engine has no window of its own here.
  g_dropTarget.Attach(new DropTarget(g_window));
  RegisterDragDrop(g_window, g_dropTarget.Get());

  // WM_SETICON as well as the class icons: the taskbar reads the message, the class icons
  // only cover the window itself.
  SendMessageW(g_window, WM_SETICON, ICON_BIG, (LPARAM)iconBig);
  SendMessageW(g_window, WM_SETICON, ICON_SMALL, (LPARAM)iconSmall);

  // Both hooks have to be installed on the thread that runs the message loop.
  SeedHotkeyState();
  g_keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboard, GetModuleHandleW(nullptr), 0);
  g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, LowLevelMouse, GetModuleHandleW(nullptr), 0);
  // Out-of-context: the callback comes back on this thread's message loop, so no DLL is
  // involved. The bar's window is the only one the callback acts on.
  g_foregroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                     OnForegroundChanged, 0, 0,
                                     WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  g_minimizeHook = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND,
                                   nullptr, OnMinimizeStart, 0, 0,
                                   WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

  // A window that opens with a page paints its block from the first frame, before WebView2 exists.
  if (startsOnPage) {
    ShowStartSkeleton();
  }
  ShowWindow(g_window, showCommand);
  FitAndPlace();
  UpdateHaloOverlay();
  // Opened by hand, the app should be ready to type in: the window comes forward and keeps the
  // keyboard focus, and the engine is reminded of it once the controller exists.
  if (g_peek) {
    // A peek is dismissed by losing the foreground, so it has to own it first. ShowInstance's
    // attach trick is what wins it when the window that had it belongs to another process.
    ShowInstance(true);
  } else {
    SetForegroundWindow(g_window);
    SetFocus(g_window);
  }
  // The icon replaces the taskbar button, so it is there from the first frame.
  ApplyTrayMode();
  RefreshTrayCountEverywhere();
  CreateWebView();

  MSG message = {};
  while (GetMessageW(&message, nullptr, 0, 0)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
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

  // The window is gone, so the copies left are the whole app: one of them adopts the icon if this
  // one held it, and the tooltip counts again either way.
  CollectInstances();
  for (HWND peer : g_instances) {
    PostMessageW(peer, kHotkeyMessage, g_heldTrayIcon ? kCommandTrayTake : kCommandTrayTip, 0);
  }

  CoUninitialize();
  return 0;
}
