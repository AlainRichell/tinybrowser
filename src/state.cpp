#include "tiny_internal.h"

HWND g_window = nullptr;
HWND g_haloWindow = nullptr;
std::vector<COLORREF> g_keyColours;
HCURSOR g_pickCursor = nullptr;
bool g_trayOnly = true;
bool g_pinned = true;
int g_cornerRadius = 0;
bool g_noHide = false;
int g_alpha = 100;
bool g_pass = false;
bool g_peek = false;
bool g_peekWasActive = false;
bool g_stripStays = true;
bool g_stripCloseWindow = false;
int g_keyRange = 5;
bool g_keyRangeLocal = false;
HHOOK g_keyboardHook = nullptr;
HHOOK g_mouseHook = nullptr;
HWINEVENTHOOK g_foregroundHook = nullptr;
HWINEVENTHOOK g_minimizeHook = nullptr;
HWINEVENTHOOK g_dialogHook = nullptr;
ComPtr<ICoreWebView2CompositionController> g_composition;
WinComposition g_wincomp;
RECT g_engineBounds = {};
bool g_engineBoundsValid = false;
POINT g_parentOrigin = {};
bool g_parentOriginValid = false;
ComPtr<ICoreWebView2Controller> g_controller;
ComPtr<ICoreWebView2> g_webview;
bool g_startSkeletonShown = false;
ComPtr<ICoreWebView2Environment> g_environment;
std::wstring g_container;
ComPtr<ICoreWebView2ControllerOptions> g_controllerOptions;
std::wstring g_url;
int g_documents = 0;
bool g_hasPlacedRect = false;
bool g_linked = false;
ULONGLONG g_linkStamp = 0;
std::vector<std::pair<ULONGLONG, std::wstring>> g_linkReplies;
int g_linkReplyCount = 0;
bool g_collectingLinks = false;
bool g_ctrlClickArmed = false;
ULONGLONG g_ctrlClickTick = 0;
std::wstring g_pagePanel;
bool g_hiddenByW = false;
bool g_suspended = false;
bool g_closing = false;
bool g_flipH = false;
bool g_flipV = false;
bool g_flipApplied = false;

HANDLE g_chordOwner = nullptr;
std::vector<HWND> g_instances;
bool g_ctrlDown = false;
bool g_altDown = false;
bool g_shiftDown = false;
bool g_hotkeyDown[kHotkeyCount] = {};
bool g_shortcutDown[10] = {};
std::wstring g_stateFolder;
ComPtr<DropTarget> g_dropTarget;

bool g_picking = false;       // eyedropper armed, waiting for the click
std::wstring g_pendingTarget;  // lo que hay que cargar al recrear el motor
bool g_pendingSet = false;     // ... y si hay algo pendiente (la barra es un pendiente vacio)
double g_restoreZoom = 1.0;    // ... y el zoom que tenia la pagina
double g_pageZoom = 0.0;       // 0 = unknown: the next write always reaches the engine
bool g_restoreZoomSet = false; // 1.0 is the default, not a zoom to restore
bool g_restoreZoomFromState = false;
bool g_stateZoomOnce = false;
COLORREF g_pickPreview = CLR_INVALID;  // colour shown in the pipette's bulb
POINT g_pickAt = {};          // where the eyedropper was clicked
bool g_blockOverlap = false;  // option: a window never ends up on top of another one
bool g_pushOthers = false;    // option: the window being dragged moves its neighbours aside
bool g_trayIconAdded = false;  // this copy is the one holding the icon
HICON g_trayIcon = nullptr;    // the small icon the notification area shows
UINT g_taskbarCreated = 0;     // "TaskbarCreated": explorer restarted and wants the icon back
bool g_heldTrayIcon = false;   // this copy held the icon when it was closed
int g_topmostRetries = 0;  // how many more passes KeepOverBar still owes
HCURSOR g_pageCursor = nullptr;  // what the page wants under the pointer (links, text fields)
std::wstring g_startTarget;  // URL given on the command line, if any
int g_slotIndex = 0;           // --slot N: which section of a composite .to this process shows
RECT g_placedRect = {};        // --place x y width height, when a duplicate asks for its spot
wchar_t g_resizeEdge[3] = {};  // edges being dragged ("", "n", "se", ...), empty when idle
POINT g_lastMove = {};         // pointer position of the previous step: a step is a step, so a
bool g_dragActive = false;     // a hook-driven drag is in progress
bool g_dragMoves = false;      // ... and it moves the window instead of resizing it (Alt)
bool g_ctrlClickPeek = false;  // Ctrl without Shift: the link opens as a peek, not another window
bool g_showingBar = false;     // the document on screen is our own bar, not a page
bool g_barReady = false;       // the bar document finished loading: refreshes can patch it in place
bool g_setupPanel = false;     // one-shot: the next bar comes up with the setup panel open
bool g_settingsPanel = false;  // ... and the same for the options panel, opened from the strip
bool g_commandsPanel = false;  // ... and for the help panel, likewise
int g_widestSeen = 0;  // widest layout seen for the current page, in CSS pixels
double g_bodyFont = 0.0;  // body font size of the page, in CSS pixels
int g_stateZoom = 0;  // thousandths of the factor, 0 when the page is fitted as usual
