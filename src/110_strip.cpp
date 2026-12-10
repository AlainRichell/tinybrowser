#include "tiny_internal.h"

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

// Last size handed to the strip engine. The strip is repositioned on every step of the owner's
// drag, but its own document only needs a relayout when the size really changes.
static int g_stripBoundsWidth = -1;
static int g_stripBoundsHeight = -1;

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
  if (g_stripController && (width != g_stripBoundsWidth || height != g_stripBoundsHeight)) {
    RECT bounds = {0, 0, width, height};
    g_stripController->put_Bounds(bounds);
    g_stripBoundsWidth = width;
    g_stripBoundsHeight = height;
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
  g_stripBoundsWidth = -1;
  g_stripBoundsHeight = -1;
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


