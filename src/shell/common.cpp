#include "shell.h"
#include <psapi.h>

std::string Utf8(const std::wstring& s) {
  if (s.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
  std::string o(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), o.data(), n, nullptr, nullptr);
  return o;
}
std::wstring Wide(const char* s, size_t len) {
  if (!len) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s, (int)len, nullptr, 0);
  std::wstring o(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s, (int)len, o.data(), n);
  return o;
}
std::wstring Lower(std::wstring s) {
  if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
  return s;
}
std::wstring KnownFolder(REFKNOWNFOLDERID id) {
  PWSTR p = nullptr;
  std::wstring out;
  if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) out = p;
  CoTaskMemFree(p);
  return out;
}
std::wstring ReadUtf8File(const std::wstring& path) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return {};
  LARGE_INTEGER size{};
  GetFileSizeEx(f, &size);
  std::string buf((size_t)std::min<LONGLONG>(size.QuadPart, 4 << 20), '\0');
  DWORD got = 0;
  ReadFile(f, buf.data(), (DWORD)buf.size(), &got, nullptr);
  CloseHandle(f);
  return Wide(buf.data(), got);
}
std::wstring JsonString(const std::wstring& json, const wchar_t* key) {
  std::wstring k = std::wstring(L"\"") + key + L"\"";
  size_t p = json.find(k);
  if (p == std::wstring::npos) return {};
  p = json.find(L':', p + k.size());
  if (p == std::wstring::npos) return {};
  p = json.find_first_not_of(L" \t\r\n", p + 1);
  if (p == std::wstring::npos) return {};
  if (json[p] != L'"') {
    size_t e = json.find_first_of(L",}\r\n \t", p);
    return json.substr(p, e == std::wstring::npos ? std::wstring::npos : e - p);
  }
  size_t e = json.find(L'"', p + 1);
  return e == std::wstring::npos ? std::wstring() : json.substr(p + 1, e - p - 1);
}

int Switch(const std::wstring& v) {
  std::wstring l = Lower(v);
  if (l == L"on" || l == L"true" || l == L"yes" || l == L"1") return 1;
  if (l == L"off" || l == L"false" || l == L"no" || l == L"0") return 0;
  return -1;
}

ShellSettings LoadShellSettings() {
  ShellSettings s;
  std::wstring json = ReadUtf8File(ShellDataDir() + L"\\settings.json");
  s.bar = Switch(JsonString(json, L"bar")) != 0;
  s.floating = Lower(JsonString(json, L"barStyle")) != L"docked";
  s.allDisplays = Switch(JsonString(json, L"barAllDisplays")) == 1;
  int ah = Switch(JsonString(json, L"autoHide"));
  s.autoHide = ah < 0 ? L"" : ah ? L"on" : L"off";
  s.clock = Switch(JsonString(json, L"clock")) == 1;
  s.quickSettings = Switch(JsonString(json, L"quickSettings")) == 1;
  s.autoUpdate = Switch(JsonString(json, L"autoUpdate")) != 0;
  s.layouts = Switch(JsonString(json, L"windowLayouts")) == 1;
  s.layoutFill = Switch(JsonString(json, L"layoutFill")) == 1;
  s.systemPopups = Switch(JsonString(json, L"systemPopups")) == 1;
  s.layoutHover = Switch(JsonString(json, L"layoutHover")) == 1;
  s.withoutExplorer = Switch(JsonString(json, L"withoutExplorer")) == 1;
  s.filesApp = Switch(JsonString(json, L"filesApp")) == 1;
  return s;
}

void SaveShellSettings(const ShellSettings& s) {
  auto onOff = [](bool v) { return v ? L"\"on\"" : L"\"off\""; };
  std::wstring j = L"{\n  \"bar\": " + std::wstring(onOff(s.bar)) + L",\n  \"barStyle\": \"" + (s.floating ? L"floating" : L"docked") + L"\"";
  if (!s.autoHide.empty()) j += L",\n  \"autoHide\": \"" + s.autoHide + L"\"";
  j += L",\n  \"barAllDisplays\": " + std::wstring(onOff(s.allDisplays));
  j += L",\n  \"clock\": " + std::wstring(onOff(s.clock)) + L",\n  \"quickSettings\": " + onOff(s.quickSettings) +
       L",\n  \"autoUpdate\": " + onOff(s.autoUpdate) + L",\n  \"windowLayouts\": " + onOff(s.layouts) +
       L",\n  \"layoutFill\": " + onOff(s.layoutFill) + L",\n  \"systemPopups\": " + onOff(s.systemPopups) +
         L",\n  \"withoutExplorer\": " + onOff(s.withoutExplorer) + L",\n  \"layoutHover\": " + onOff(s.layoutHover) + L",\n  \"filesApp\": " + onOff(s.filesApp) + L"\n}\n";
  WriteUtf8File(ShellDataDir() + L"\\settings.json", j);
}

D2D1_COLOR_F Rgba(uint32_t rgb, float a) {
  return D2D1::ColorF(((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a);
}

Theme g_theme;

std::wstring BrowserDataDir() { return KnownFolder(FOLDERID_LocalAppData) + L"\\Umbra"; }

Theme LoadTheme() {
  Theme t;
  std::wstring json = ReadUtf8File(BrowserDataDir() + L"\\settings.json");
  std::wstring a = JsonString(json, L"accent");
  if (a.size() == 7 && a[0] == L'#') {
    wchar_t* end = nullptr;
    unsigned long v = wcstoul(a.c_str() + 1, &end, 16);
    if (end && !*end) t.accent = (uint32_t)v;
  }
  std::wstring b = JsonString(json, L"backdrop");
  if (b == L"mica" || b == L"micaalt" || b == L"acrylic" || b == L"solid") t.backdrop = b;
  return t;
}

void WatchTheme(HWND hwnd) {
  std::wstring dir = BrowserDataDir();
  HANDLE h = FindFirstChangeNotificationW(dir.c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
  if (h == INVALID_HANDLE_VALUE) return;
  while (WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0) {
    Sleep(100);
    PostMessageW(hwnd, WM_APP_THEME, 0, 0);
    if (!FindNextChangeNotification(h)) break;
  }
  FindCloseChangeNotification(h);
}

std::wstring ShellDataDir() {
  std::wstring dir = KnownFolder(FOLDERID_LocalAppData) + L"\\Umbra Shell";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

namespace {
std::wstring g_startup;
ULONGLONG FileTimeMs(const FILETIME& f) { return (((ULONGLONG)f.dwHighDateTime << 32) | f.dwLowDateTime) / 10000; }
ULONGLONG ProcessStartMs(DWORD pid) {
  HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  FILETIME c{}, x{}, k{}, u{};
  ULONGLONG ms = p && GetProcessTimes(p, &c, &x, &k, &u) ? FileTimeMs(c) : 0;
  if (p) CloseHandle(p);
  return ms;
}
}

void StartupMark(const wchar_t* what, bool flush) {
  static const ULONGLONG self = ProcessStartMs(GetCurrentProcessId());
  static bool done = false;
  if (done) return;
  FILETIME now;
  GetSystemTimePreciseAsFileTime(&now);
  wchar_t line[200];
  if (g_startup.empty()) {
    SYSTEMTIME st;
    FILETIME local;
    FILETIME created{(DWORD)(self * 10000), (DWORD)((self * 10000) >> 32)};
    FileTimeToLocalFileTime(&created, &local);
    FileTimeToSystemTime(&local, &st);
    swprintf_s(line, L"started %02d:%02d:%02d.%03d, %.1f s after the system started\r\n", st.wHour, st.wMinute, st.wSecond,
               st.wMilliseconds, (GetTickCount64() - (FileTimeMs(now) - self)) / 1000.0);
    g_startup = line;
  }
  ULONGLONG explorer = 0;
  if (HWND tray = ExplorerTray()) {
    DWORD pid = 0;
    GetWindowThreadProcessId(tray, &pid);
    explorer = ProcessStartMs(pid);
  }
  PROCESS_MEMORY_COUNTERS_EX pm{sizeof pm};
  GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
  swprintf_s(line, L"%6llu ms  %5.1f MB  %s", FileTimeMs(now) - self, pm.PrivateUsage / 1048576.0, what);
  g_startup += line;
  static ULONGLONG shown = 0;
  if (explorer && explorer != shown) {
    shown = explorer;
    swprintf_s(line, L"  (Explorer started %+.2f s from Umbra)", ((double)explorer - (double)self) / 1000.0);
    g_startup += line;
  }
  g_startup += L"\r\n";
  if (flush) {
    WriteUtf8File(ShellDataDir() + L"\\startup.log", g_startup);
    done = true;
  }
}

bool WriteUtf8File(const std::wstring& path, const std::wstring& text) {
  std::string bytes = Utf8(text);
  std::wstring tmp = path + L".tmp";
  HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD put = 0;
  bool ok = WriteFile(f, bytes.data(), (DWORD)bytes.size(), &put, nullptr) && put == bytes.size();
  CloseHandle(f);
  return ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

void ApplyBackdrop(HWND hwnd, bool rounded) {
  BOOL dark = TRUE;
  DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
  int corner = rounded ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
  DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof corner);
  COLORREF border = RGB(46, 46, 54);
  DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof border);
  int backdrop = g_theme.backdrop == L"solid" ? DWMSBT_NONE : g_theme.backdrop == L"acrylic" ? DWMSBT_TRANSIENTWINDOW
               : g_theme.backdrop == L"micaalt" ? DWMSBT_TABBEDWINDOW : DWMSBT_MAINWINDOW;
  DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof backdrop);
  MARGINS m = g_theme.backdrop == L"solid" ? MARGINS{0, 0, 0, 0} : MARGINS{-1, -1, -1, -1};
  DwmExtendFrameIntoClientArea(hwnd, &m);
}

static const bool g_gpu = GetEnvironmentVariableW(L"UMBRA_SHELL_GPU", nullptr, 0) > 0;
static const bool g_paintLog = GetEnvironmentVariableW(L"UMBRA_SHELL_PERF", nullptr, 0) > 0;
static LARGE_INTEGER g_paintStart;

bool Gfx::Ensure() {
  if (!wic && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
  if (!dwrite && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dwrite.GetAddressOf()))) return false;
  if (device) return true;
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
  const D3D_DRIVER_TYPE first = g_gpu ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_WARP;
  const D3D_DRIVER_TYPE second = g_gpu ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE;
  if (FAILED(D3D11CreateDevice(nullptr, first, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &d3d, nullptr, nullptr)) &&
      FAILED(D3D11CreateDevice(nullptr, second, nullptr, flags, nullptr, 0, D3D11_SDK_VERSION, &d3d, nullptr, nullptr)))
    return false;
  d3d.As(&dxgi);
  D2D1_FACTORY_OPTIONS fo{};
  if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) ||
      FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo, (void**)d2d.ReleaseAndGetAddressOf())) ||
      FAILED(d2d->CreateDevice(dxgi.Get(), &device)) || FAILED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&dcomp)))) {
    Reset();
    return false;
  }
  return true;
}

void Gfx::Reset() {
  dcomp.Reset();
  device.Reset();
  d2d.Reset();
  factory.Reset();
  dxgi.Reset();
  d3d.Reset();
}

ID2D1DeviceContext* Surface::Begin(Gfx& gfx, float scale) {
  if (!gfx.Ensure()) return nullptr;
  RECT r;
  GetClientRect(hwnd, &r);
  int cw = std::max<int>(r.right, 8), ch = std::max<int>(r.bottom, 8);
  if (!swap) {
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = cw;
    sd.Height = ch;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    if (FAILED(gfx.factory->CreateSwapChainForComposition(gfx.d3d.Get(), &sd, nullptr, &swap)) ||
        FAILED(gfx.device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc)) ||
        FAILED(gfx.dcomp->CreateTargetForHwnd(hwnd, TRUE, &ctarget)) || FAILED(gfx.dcomp->CreateVisual(&visual))) {
      Reset();
      return nullptr;
    }
    dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    visual->SetContent(swap.Get());
    ctarget->SetRoot(visual.Get());
    gfx.dcomp->Commit();
    w = cw;
    h = ch;
  } else if (cw != w || ch != h) {
    dc->SetTarget(nullptr);
    target.Reset();
    swap->ResizeBuffers(2, cw, ch, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
    w = cw;
    h = ch;
  }
  if (!target) {
    ComPtr<IDXGISurface> surface;
    swap->GetBuffer(0, IID_PPV_ARGS(&surface));
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                         D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                                                         96 * scale, 96 * scale);
    if (FAILED(dc->CreateBitmapFromDxgiSurface(surface.Get(), &bp, &target))) return nullptr;
  }
  if (enter >= 0 && visual) {
    const float rise = enter * scale;
    enter = -1;
    const double T = 0.16;
    auto ease = [&](IDCompositionAnimation* a, float from, float to) {
      const double d = to - from;
      a->AddCubic(0, from, (float)(3 * d / T), (float)(-3 * d / (T * T)), (float)(d / (T * T * T)));
      a->End(T, to);
    };
    ComPtr<IDCompositionAnimation> fade, move;
    ComPtr<IDCompositionEffectGroup> fx;
    if (SUCCEEDED(gfx.dcomp->CreateAnimation(&fade)) && SUCCEEDED(gfx.dcomp->CreateEffectGroup(&fx))) {
      ease(fade.Get(), 0, 1);
      fx->SetOpacity(fade.Get());
      visual->SetEffect(fx.Get());
    }
    if (rise > 0 && SUCCEEDED(gfx.dcomp->CreateAnimation(&move))) {
      ease(move.Get(), rise, 0);
      visual->SetOffsetY(move.Get());
    }
    gfx.dcomp->Commit();
  }
  dc->SetTarget(target.Get());
  dc->SetDpi(96 * scale, 96 * scale);
  if (g_paintLog) QueryPerformanceCounter(&g_paintStart);
  dc->BeginDraw();
  return dc.Get();
}

HWND g_launcherHwnd = nullptr;
void Drew() {
  HWND h = g_launcherHwnd;
  if (!h) return;
  if (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) SetTimer(h, kTrimTimer, 5000, nullptr);
  else PostMessageW(h, WM_APP_DREW, 0, 0);
}

bool Surface::End() {
  HRESULT hr = dc->EndDraw();
  if (hr == D2DERR_RECREATE_TARGET) return false;
  swap->Present(0, 0);
  Drew();
  if (g_paintLog) {
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, 64);
    std::wstring path = KnownFolder(FOLDERID_LocalAppData) + L"\\Umbra Shell\\perf.log";
    FILE* file = nullptr;
    if (!_wfopen_s(&file, path.c_str(), L"a") && file) {
      fwprintf(file, L"paint %s %dx%d %.2f ms\n", cls, w, h, 1000.0 * (t.QuadPart - g_paintStart.QuadPart) / f.QuadPart);
      fclose(file);
    }
  }
  return true;
}

void Surface::Reset() {
  if (dc) dc->SetTarget(nullptr);
  target.Reset();
  dc.Reset();
  visual.Reset();
  ctarget.Reset();
  swap.Reset();
  w = h = 0;
}

ComPtr<ID2D1Bitmap> BitmapFromWic(ID2D1DeviceContext* dc, IWICImagingFactory* wic, IWICBitmapSource* src) {
  ComPtr<IWICFormatConverter> conv;
  ComPtr<ID2D1Bitmap> bmp;
  if (dc && src && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
      SUCCEEDED(conv->Initialize(src, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
    dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
  return bmp;
}

ComPtr<IWICBitmap> ShellIconBitmap(IWICImagingFactory* wic, const std::wstring& parse, int px) {
  ComPtr<IWICBitmap> wb;
  ComPtr<IShellItemImageFactory> factory;
  if (parse.empty() || FAILED(SHCreateItemFromParsingName(parse.c_str(), nullptr, IID_PPV_ARGS(&factory)))) return wb;
  HBITMAP hb = nullptr;
  if (SUCCEEDED(factory->GetImage(SIZE{px, px}, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hb)) && hb) {
    wic->CreateBitmapFromHBITMAP(hb, nullptr, WICBitmapUseAlpha, &wb);
    DeleteObject(hb);
  }
  return wb;
}

ComPtr<ID2D1Bitmap> LoadShellIcon(ID2D1DeviceContext* dc, IWICImagingFactory* wic, const std::wstring& parse, int px) {
  ComPtr<IWICBitmap> wb = ShellIconBitmap(wic, parse, px);
  return wb ? BitmapFromWic(dc, wic, wb.Get()) : nullptr;
}

D2D1_RECT_F IconInk(IWICImagingFactory* wic, IWICBitmapSource* src) {
  D2D1_RECT_F all = D2D1::RectF(0, 0, 1, 1);
  ComPtr<IWICFormatConverter> conv;
  UINT w = 0, h = 0;
  if (!src || FAILED(src->GetSize(&w, &h)) || !w || !h || w > 512 || h > 512 || FAILED(wic->CreateFormatConverter(&conv)) ||
      FAILED(conv->Initialize(src, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
    return all;
  std::vector<BYTE> px((size_t)w * h * 4);
  if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()))) return all;
  UINT l = w, t = h, r = 0, bt = 0;
  for (UINT y = 0; y < h; y++)
    for (UINT x = 0; x < w; x++)
      if (px[((size_t)y * w + x) * 4 + 3] > 24) { l = std::min(l, x); r = std::max(r, x + 1); t = std::min(t, y); bt = std::max(bt, y + 1); }
  if (r <= l || bt <= t) return all;
  return D2D1::RectF((float)l / w, (float)t / h, (float)r / w, (float)bt / h);
}

void DrawIconInk(ID2D1DeviceContext* dc, ID2D1Bitmap* bmp, const D2D1_RECT_F& ink, const D2D1_RECT_F& box) {
  const D2D1_SIZE_F sz = bmp->GetSize();
  const float iw = ink.right - ink.left, ih = ink.bottom - ink.top;
  const float side = std::max({iw, ih, 0.75f});
  const float k = (box.right - box.left) / side, cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2;
  const D2D1_RECT_F src = D2D1::RectF(ink.left * sz.width, ink.top * sz.height, ink.right * sz.width, ink.bottom * sz.height);
  dc->DrawBitmap(bmp, D2D1::RectF(cx - iw * k / 2, cy - ih * k / 2, cx + iw * k / 2, cy + ih * k / 2), 1.f,
                 D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, &src);
}

ComPtr<IWICBitmapSource> LoadPng(IWICImagingFactory* wic, const std::wstring& path) {
  ComPtr<IWICBitmapDecoder> dec;
  ComPtr<IWICBitmapFrameDecode> frame;
  if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) ||
      FAILED(dec->GetFrame(0, &frame)))
    return nullptr;
  return frame;
}

bool SavePng(IWICImagingFactory* wic, IWICBitmapSource* src, const std::wstring& path) {
  std::wstring tmp = path + L".tmp";
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> enc;
  ComPtr<IWICBitmapFrameEncode> frame;
  UINT w = 0, h = 0;
  src->GetSize(&w, &h);
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
  bool ok = SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(tmp.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
            SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
            SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&fmt)) &&
            SUCCEEDED(frame->WriteSource(src, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
  frame.Reset();
  enc.Reset();
  stream.Reset();
  ok = ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
  if (!ok) DeleteFileW(tmp.c_str());
  return ok;
}

ComPtr<ID2D1Bitmap> BitmapFromIcon(ID2D1DeviceContext* dc, IWICImagingFactory* wic, HICON icon) {
  ComPtr<IWICBitmap> wb;
  if (!icon || !dc || FAILED(wic->CreateBitmapFromHICON(icon, &wb))) return nullptr;
  return BitmapFromWic(dc, wic, wb.Get());
}
