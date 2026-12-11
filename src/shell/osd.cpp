#include "shell.h"
#include <mmdeviceapi.h>
#include <endpointvolume.h>

namespace {

constexpr UINT_PTR kHideTimer = 1;
constexpr UINT kShowMs = 1600;
constexpr float kW = 248, kH = 48;

struct Osd {
  HWND hwnd = nullptr;
  Surface surface;
  ComPtr<ID2D1SolidColorBrush> br;
  ComPtr<IDWriteTextFormat> glyph, text;
  ComPtr<IAudioEndpointVolume> vol;
  float scale = 1, level = 0;
  bool shown = false, muted = false;
} o;

bool Bind() {
  if (o.vol) return true;
  ComPtr<IMMDeviceEnumerator> mm;
  ComPtr<IMMDevice> dev;
  return SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&mm))) &&
         SUCCEEDED(mm->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
         SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, nullptr, (void**)o.vol.GetAddressOf()));
}

void Paint() {
  if (!o.shown) return;
  Gfx& gfx = BarGfx();
  ID2D1DeviceContext* dc = o.surface.Begin(gfx, o.scale);
  if (!dc) return;
  if (!o.br) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &o.br);
  if (!o.glyph && gfx.dwrite) {
    gfx.dwrite->CreateTextFormat(L"Segoe Fluent Icons", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 18,
                                 L"", &o.glyph);
    gfx.dwrite->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 13, L"", &o.text);
    for (IDWriteTextFormat* f : {o.glyph.Get(), o.text.Get()}) {
      if (!f) continue;
      f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
      f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
  }
  ID2D1SolidColorBrush* br = o.br.Get();
  const bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x18181f) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    br->SetColor(Rgba(0x14141a, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, kW, kH), br);
  }
  const int pct = (int)std::lround(o.level * 100);
  const wchar_t g = o.muted ? L'\uE74F' : pct == 0 ? L'\uE992' : pct < 34 ? L'\uE993' : pct < 67 ? L'\uE994' : L'\uE995';
  br->SetColor(Rgba(0xececf1));
  if (o.glyph) dc->DrawTextW(&g, 1, o.glyph.Get(), D2D1::RectF(8, 0, 48, kH), br);
  const float x0 = 50, x1 = kW - 56, y = kH / 2;
  br->SetColor(Rgba(0xffffff, 0.18f));
  dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y - 2, x1, y + 2), 2, 2), br);
  if (!o.muted && pct > 0) {
    br->SetColor(Rgba(g_theme.accent));
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y - 2, x0 + (x1 - x0) * o.level, y + 2), 2, 2), br);
  }
  const std::wstring t = std::to_wstring(pct);
  br->SetColor(o.muted ? Rgba(0x9a9aa6) : Rgba(0xececf1));
  if (o.text) dc->DrawTextW(t.c_str(), (UINT32)t.size(), o.text.Get(), D2D1::RectF(kW - 52, 0, kW - 8, kH), br);
  if (!o.surface.End()) {
    o.surface.Reset();
    o.br.Reset();
  }
}

void Hide() {
  if (!o.shown) return;
  o.shown = false;
  KillTimer(o.hwnd, kHideTimer);
  ShowWindow(o.hwnd, SW_HIDE);
  o.surface.Reset();
  o.br.Reset();
  o.glyph.Reset();
  o.text.Reset();
  o.vol.Reset();
}

void Show() {
  POINT pt;
  GetCursorPos(&pt);
  MONITORINFO mi{sizeof mi};
  HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
  GetMonitorInfoW(mon, &mi);
  RECT bar{};
  int bottom = mi.rcWork.bottom;
  if (BarSearchAnchor(&bar) && MonitorFromRect(&bar, MONITOR_DEFAULTTONULL) == mon) bottom = std::min(bottom, (int)bar.top);
  UINT dpi = GetDpiForWindow(o.hwnd);
  o.scale = (dpi ? dpi : 96) / 96.f;
  const int w = (int)std::lround(kW * o.scale), h = (int)std::lround(kH * o.scale), gap = (int)std::lround(12 * o.scale);
  SetWindowPos(o.hwnd, HWND_TOPMOST, (mi.rcWork.left + mi.rcWork.right - w) / 2, bottom - gap - h, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (!o.shown) o.surface.enter = 6;
  o.shown = true;
  Paint();
  SetTimer(o.hwnd, kHideTimer, kShowMs, nullptr);
}

LRESULT CALLBACK OsdProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_TIMER:
      if (wp == kHideTimer) Hide();
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_NCHITTEST:
      return HTTRANSPARENT;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}

void VolumeKey(int key) {
  if (!o.hwnd) {
    WNDCLASSEXW wc{sizeof wc};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = OsdProc;
    wc.lpszClassName = L"UmbraVolume";
    RegisterClassExW(&wc);
    o.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP, L"UmbraVolume", L"Umbra volume",
                             WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, wc.hInstance, nullptr);
    if (!o.hwnd) return;
    o.surface.hwnd = o.hwnd;
    ApplyBackdrop(o.hwnd, true);
  }
  if (!Bind()) return;
  float l = 0;
  BOOL mu = FALSE;
  o.vol->GetMasterVolumeLevelScalar(&l);
  o.vol->GetMute(&mu);
  if (key == VK_VOLUME_MUTE) {
    mu = !mu;
    o.vol->SetMute(mu, nullptr);
  } else {
    l = std::clamp(std::round(l * 50 + (key == VK_VOLUME_UP ? 1 : -1)) / 50, 0.f, 1.f);
    o.vol->SetMasterVolumeLevelScalar(l, nullptr);
    if (mu && key == VK_VOLUME_UP) {
      mu = FALSE;
      o.vol->SetMute(FALSE, nullptr);
    }
  }
  o.level = l;
  o.muted = mu != FALSE;
  Show();
}

void VolumeApplyTheme() {
  if (o.hwnd) ApplyBackdrop(o.hwnd, true);
}
