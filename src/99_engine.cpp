#include "tiny_internal.h"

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
  // Ctrl+wheel inside the page changes the controller's factor behind the app's back: the shadow
  // follows it, so a later fit is not skipped for a number the engine no longer has.
  EventRegistrationToken zoomToken = {};
  g_controller->add_ZoomFactorChanged(
      Callback<ICoreWebView2ZoomFactorChangedEventHandler>(
          [](ICoreWebView2Controller* sender, IUnknown*) -> HRESULT {
            double zoom = 0.0;
            if (sender && SUCCEEDED(sender->get_ZoomFactor(&zoom))) {
              g_pageZoom = zoom;
            }
            return S_OK;
          })
          .Get(),
      &zoomToken);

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
              } else if (wcsncmp(raw, L"fit:", 4) == 0) {
                const wchar_t* comma = std::wcschr(raw + 4, L',');
                const int width = (int)std::wcstol(raw + 4, nullptr, 10);
                const int font = comma ? (int)std::wcstol(comma + 1, nullptr, 10) : 0;
                FitToWidth(width, font);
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

  EventRegistrationToken startingToken = {};
  g_webview->add_NavigationStarting(
      Callback<ICoreWebView2NavigationStartingEventHandler>(
          [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs*) -> HRESULT {
            // The new document measures itself, so a fit from the old one must not survive; the
            // reset lives here, before the page can post its first fit:, not on NavigationCompleted.
            ResetFit();
            return S_OK;
          })
          .Get(),
      &startingToken);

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
            if (!cancelled && g_showingBar) {
              // The bar document is now live: later refreshes patch it instead of reloading it.
              g_barReady = true;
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
            // The zoom a .to froze is the one of the document it opened: the next one measures
            // itself and fits again (a link, a redirect or a POST do not go through Navigate).
            // A cancelled navigation (a download, an external scheme) is not a document: it does
            // not spend the one-shot, and it drops the frozen zoom instead of applying it to the
            // page still on screen. The engine's own about:blank is the exception.
            if (cancelled && !blank) {
              g_stateZoom = 0;
              g_stateZoomOnce = false;
            } else if (!cancelled) {
              if (g_stateZoomOnce) {
                g_stateZoomOnce = false;
              } else if (g_stateZoom > 0) {
                g_stateZoom = 0;
              }
            }
            RunColourKey();  // un documento nuevo empieza sin filtro
            ApplyPageCorner();  // ... y sin esquinas: el recorte vive en el documento
            StartFit();
            if (g_restoreZoomSet && g_controller) {
              // Solo cuando algo quedo pendiente: el 1.0 por defecto escribia encima del ajuste
              // que StartFit acababa de aplicar en cada navegacion.
              ApplyZoomFactor(g_restoreZoom);
              if (g_restoreZoomFromState) {
                // Un .to congela su zoom (100 % incluido) para este documento; un cambio de
                // contenedor conserva el factor pero deja el ajuste vivo.
                g_stateZoom = (int)(g_restoreZoom * 1000.0 + 0.5);
              }
              g_restoreZoom = 1.0;
              g_restoreZoomSet = false;
              g_restoreZoomFromState = false;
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
                          g_pageZoom = 0.0;  // a new engine starts at its own factor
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

