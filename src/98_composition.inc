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
