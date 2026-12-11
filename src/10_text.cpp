#include "tiny_internal.h"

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
const std::vector<std::wstring>& ReadContainers();
std::wstring ContainerOptions();
std::wstring ContainerBrand();
std::wstring JsString(const std::wstring& text);  // the bar refreshes itself in place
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

int ScaleForDpi(int value, UINT dpi);
UINT WindowDpi(HWND window);

int CornerRadiusPx(UINT dpi) {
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

int CornerRadiusPx() {
  return g_window ? CornerRadiusPx(WindowDpi(g_window)) : 0;
}

// The curve the window actually shows. A page that has been fitted is scaled down, and the same
// corner at the fit is what the window looked like before; from there on the compositor keeps it
// where it is, so a manual zoom changes the page and not the outline.
int VisibleCornerRadiusPx(UINT dpi) {
  // The rounding is the one the configuration set, scaled by DPI only: the page's zoom (the fit,
  // a .to or a hand-set factor) changes what is inside the window, never the window's outline.
  return CornerRadiusPx(dpi);
}

int VisibleCornerRadiusPx() {
  return CornerRadiusPx();
}

// One point of the unit superellipse at this angle. The halo region and the compositor clip are
// built from the same formula, so the two shapes cannot drift apart.
void SuperellipseUnit(double angle, double* x, double* y) {
  const double c = std::cos(angle);
  const double s = std::sin(angle);
  const double power = 2.0 / kCornerExponent;
  *x = (c < 0.0 ? -1.0 : 1.0) * std::pow(std::fabs(c), power);
  *y = (s < 0.0 ? -1.0 : 1.0) * std::pow(std::fabs(s), power);
}

// The corner is a superellipse, not a quarter of a circle: |x/a|^n + |y/b|^n = 1. Its curvature
// falls to zero where it meets the straight edge, so the corner and the side read as one continuous
// curve instead of an arc that starts at full curvature and leaves a seam -- the "squircle" Apple's
// rounded corners are approximated with. Two is an ellipse; the higher the exponent, the fuller and
// tighter the corner looks, and the corner size stays the same at any exponent because a and b do.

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

