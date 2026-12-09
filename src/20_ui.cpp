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
    ReplaceToken(&html, L"%SETUP_HIDDEN%", openSetup ? L"" : L" hidden");
    // Opened from the strip, which has no room for a panel: the bar comes up with it already open.
    ReplaceToken(&html, L"%SETTINGS_HIDDEN%", openSettings ? L"" : L" hidden");
    ReplaceToken(&html, L"%COMMANDS_HIDDEN%", openCommands ? L"" : L" hidden");
    ReplaceToken(&html, L"%SETUP_ACTION%", setup.action);
    ReplaceToken(&html, L"%SETUP_STATUS%", setup.note);
    ReplaceToken(&html, L"%SETUP_REMOVE_DISABLED%", setup.installed ? L"" : L" disabled");
    ReplaceToken(&html, L"%DESKTOP_CHECKED%", FileExists(DesktopShortcutPath()) ? L" checked" : L"");
    ReplaceToken(&html, L"%DESKTOP_DISABLED%", setup.installed ? L"" : L" disabled");
    g_webview->NavigateToString(html.c_str());
    g_barReady = false;
  }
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

// Windows ships no eyedropper cursor, and a crosshair does not say "pick a colour". The sprite is a
// literal 32x32 pixel map in the Graphen style: a black dropper with a one-pixel white outline, no
// antialiasing, a rubber bulb, a wide collar, a tapered glass tube and a short mouthpiece. The map is
// the single source of truth; the picked colour is the 'L' liquid and the tip pixel stays clear so the
// pointer rests on the colour it is reading. The DIB, the mask and a base copy of the sprite are made
// once: a colour change copies that base and patches the liquid cells instead of allocating two GDI
// objects and visiting 1024 cells, which is what a rebuild used to cost.
