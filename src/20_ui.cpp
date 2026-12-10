#include "tiny_internal.h"

// The bar is a document, not a page: it loads once and later refreshes patch the values it shows.
// Re-navigating on every switch reloaded the whole 141x66 document (and re-ran its script) each time
// a checkbox in its own options panel changed.
void UpdateBarScript(bool openSetup, bool openSettings, bool openCommands) {
  const SetupInfo setup = DescribeSetup();
  const bool desktop = FileExists(DesktopShortcutPath());
  std::wstring js;
  js.reserve(1024);
  js += L"(function(){var $=function(i){return document.getElementById(i);};";
  js += L"$('url').value=" + JsString(g_url) + L";";
  const wchar_t* canGo = g_url.empty() ? L"true" : L"false";
  js += std::wstring(L"$('back').disabled=") + canGo + L";$('fwd').disabled=" + canGo + L";";
  js += std::wstring(L"$('nooverlap').checked=") + (g_blockOverlap ? L"true" : L"false") + L";";
  js += std::wstring(L"$('push').checked=") + (g_pushOthers ? L"true" : L"false") + L";";
  js += std::wstring(L"$('push').disabled=") + (g_blockOverlap ? L"false" : L"true") + L";";
  js += std::wstring(L"$('trayonly').checked=") + (g_trayOnly ? L"true" : L"false") + L";";
  js += std::wstring(L"$('stripstays').checked=") + (g_stripStays ? L"true" : L"false") + L";";
  js += std::wstring(L"$('stripclose').checked=") + (g_stripCloseWindow ? L"true" : L"false") + L";";
  js += std::wstring(L"$('nohide').checked=") + (g_noHide ? L"true" : L"false") + L";";
  js += L"$('keyrange').value=" + std::to_wstring(g_keyRange) +
        L";$('keyrangevalue').textContent=" + JsString(std::to_wstring(g_keyRange)) + L";";
  js += L"$('corner').value=" + std::to_wstring(g_cornerRadius) +
        L";$('cornervalue').textContent=" + JsString(std::to_wstring(g_cornerRadius)) + L";";
  js += L"$('container').innerHTML=" + JsString(ContainerOptions()) + L";";
  js += L"$('brand').innerHTML=" + JsString(ContainerBrand()) + L"+'tinybrowser 2026';";
  js += std::wstring(L"$('settings').hidden=") + (openSettings ? L"false" : L"true") + L";";
  js += std::wstring(L"$('commands').hidden=") + (openCommands ? L"false" : L"true") + L";";
  js += std::wstring(L"$('setup').hidden=") + (openSetup ? L"false" : L"true") + L";";
  js += L"$('setupaction').textContent=" + JsString(setup.action) + L";";
  js += std::wstring(L"$('setupremove').disabled=") + (setup.installed ? L"false" : L"true") + L";";
  js += std::wstring(L"$('desktopicon').checked=") + (desktop ? L"true" : L"false") + L";";
  js += std::wstring(L"$('desktopicon').disabled=") + (setup.installed ? L"false" : L"true") + L";";
  js += L"var note=document.querySelector('#setup .note');if(note){note.textContent=" +
        JsString(setup.note) + L";}";
  js += L"var u=$('url');u.focus();u.select();";
  js += L"})();";
  g_webview->ExecuteScript(js.c_str(), nullptr);
}

// The bar document, with every %TOKEN% resolved in one sweep: the template is 15 KB and the old
// path scanned the whole thing once per token, nineteen times, before the engine parsed it. Each
// value replaces every occurrence of its token, as ReplaceToken did.
static std::wstring BuildBarHtml(const std::wstring& url, bool openSetup, bool openSettings,
                                 bool openCommands) {
  const std::wstring disabled = url.empty() ? L" disabled" : L"";
  const std::wstring checked = L" checked";
  const std::wstring none;
  wchar_t rangeValue[8] = {};
  wsprintfW(rangeValue, L"%d", g_keyRange);
  wchar_t corners[8] = {};
  wsprintfW(corners, L"%d", g_cornerRadius);
  const SetupInfo setup = DescribeSetup();
  const bool desktop = FileExists(DesktopShortcutPath());
  const std::vector<std::pair<const wchar_t*, std::wstring>> values = {
      {L"%URL%", EscapeAttribute(url)},
      {L"%DISABLED%", disabled},
      {L"%CHECKED_OVERLAP%", g_blockOverlap ? checked : none},
      {L"%CHECKED_NOHIDE%", g_noHide ? checked : none},
      {L"%CHECKED_PUSH%", g_pushOthers ? checked : none},
      {L"%CHECKED_TRAY%", g_trayOnly ? checked : none},
      {L"%CHECKED_STAYS%", g_stripStays ? checked : none},
      {L"%CHECKED_STRIPCLOSE%", g_stripCloseWindow ? checked : none},
      {L"%KEY_RANGE%", rangeValue},
      {L"%CORNER_RADIUS%", corners},
      {L"%CONTAINER_BRAND%", ContainerBrand()},
      {L"%CONTAINER_OPTIONS%", ContainerOptions()},
      {L"%PUSH_DISABLED%", g_blockOverlap ? none : disabled},
      {L"%SETUP_HIDDEN%", openSetup ? none : std::wstring(L" hidden")},
      {L"%SETTINGS_HIDDEN%", openSettings ? none : std::wstring(L" hidden")},
      {L"%COMMANDS_HIDDEN%", openCommands ? none : std::wstring(L" hidden")},
      {L"%SETUP_ACTION%", setup.action},
      {L"%SETUP_STATUS%", setup.note},
      {L"%SETUP_REMOVE_DISABLED%", setup.installed ? none : disabled},
      {L"%DESKTOP_CHECKED%", desktop ? checked : none},
      {L"%DESKTOP_DISABLED%", setup.installed ? none : disabled},
  };
  std::size_t growth = 0;
  for (const auto& entry : values) {
    growth += entry.second.size();
  }
  std::wstring html;
  html.reserve(std::wcslen(kBarTemplate) + growth + 64);
  const wchar_t* at = kBarTemplate;
  while (*at) {
    const wchar_t* open = std::wcschr(at, L'%');
    if (!open) {
      html.append(at);
      break;
    }
    html.append(at, open - at);
    bool matched = false;
    for (const auto& entry : values) {
      const std::size_t length = std::wcslen(entry.first);
      if (std::wcsncmp(open, entry.first, length) == 0) {
        html += entry.second;
        at = open + length;
        matched = true;
        break;
      }
    }
    if (!matched) {
      html += L'%';
      at = open + 1;
    }
  }
  return html;
}

void ShowBar() {
  if (!g_webview) {
    return;
  }
  const bool openSetup = g_setupPanel;
  const bool openSettings = g_settingsPanel;
  const bool openCommands = g_commandsPanel;
  g_setupPanel = false;
  g_settingsPanel = false;
  g_commandsPanel = false;
  if (g_barReady) {
    UpdateBarScript(openSetup, openSettings, openCommands);
  } else {
    const std::wstring html = BuildBarHtml(g_url, openSetup, openSettings, openCommands);
    g_webview->NavigateToString(html.c_str());
    g_barReady = false;
  }
  g_showingBar = true;
  ResetFit();
  ResizeIfCanonical(kBarWidth, kBarHeight);
  if (g_controller) {
    ApplyZoomFactor(1.0);  // the bar page is sized for the raw window
    ApplyPageCorner();     // a new document: its rounded base goes with it
  }
  SetPageZoomControl(false);
  HideStartSkeleton();  // el bar no es una pagina: no hay esqueleto que esperar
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
  g_barReady = false;
  g_stateZoom = 0;  // a page that is opened is fitted; only a .to says otherwise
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

// Windows ships no eyedropper cursor, and a crosshair does not say "pick a colour". The sprite is a
// literal 32x32 pixel map in the Graphen style: a black dropper with a one-pixel white outline, no
// antialiasing, a rubber bulb, a wide collar, a tapered glass tube and a short mouthpiece. The map is
// the single source of truth; the picked colour is the 'L' liquid and the tip pixel stays clear so the
// pointer rests on the colour it is reading. The DIB, the mask and a base copy of the sprite are made
// once: a colour change copies that base and patches the liquid cells instead of allocating two GDI
// objects and visiting 1024 cells, which is what a rebuild used to cost.
