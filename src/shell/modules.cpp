#include "shell.h"
#include <winsock2.h>
#include <iphlpapi.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <netlistmgr.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "dxva2.lib")

namespace {

constexpr UINT WM_MOD_AUDIO = WM_APP + 60, WM_MOD_DEVICE = WM_APP + 61, WM_MOD_NET = WM_APP + 62, WM_MOD_RADIOS = WM_APP + 63,
               WM_MOD_BRIGHT = WM_APP + 64;
constexpr UINT_PTR kClockTimer = 1;
constexpr GUID kBatteryPercent = {0xa7ad8041, 0xb45a, 0x4cae, {0x87, 0xa3, 0xee, 0xcb, 0xb4, 0x68, 0xa9, 0xe1}};
constexpr GUID kPowerSource = {0x5d3e9a59, 0xe9d5, 0x4b00, {0xa6, 0xbd, 0xff, 0x34, 0xff, 0x51, 0x65, 0x48}};

constexpr float kCalW = 320, kCalCell = 40, kQuickW = 360, kPad = 16;

enum class Net { None, Ethernet, Wifi };

template <class I>
struct Poster : I {
  std::atomic<ULONG> refs{1};
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
    if (iid == __uuidof(IUnknown) || iid == __uuidof(I)) {
      *out = static_cast<I*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG n = --refs;
    if (!n) delete this;
    return n;
  }
  virtual ~Poster() = default;
};

struct Mods {
  HWND bar = nullptr, msg = nullptr;
  bool clock = false, quick = false;
  bool quickTemp = false;
  ComPtr<IDWriteTextFormat> fClock, fIcon, fTitle, fText, fSmall, fWeek, fDay, fPanelGlyph, fChevron;
  std::wstring time, date;
  float clockW = 0;
  ComPtr<IMMDeviceEnumerator> mm;
  ComPtr<IAudioEndpointVolume> vol;
  IAudioEndpointVolumeCallback* volCb = nullptr;
  IMMNotificationClient* devCb = nullptr;
  std::atomic<float> level{0};
  std::atomic<bool> muted{false};
  bool audio = false;
  std::wstring device;
  ComPtr<INetworkListManager> nlm;
  ComPtr<IConnectionPoint> nlmPoint;
  INetworkListManagerEvents* netCb = nullptr;
  DWORD nlmCookie = 0;
  Net net = Net::None;
  bool internet = false;
  std::wstring netName;
  bool battery = false, charging = false;
  int batteryPct = 0;
  HPOWERNOTIFY powerNotes[2] = {};
  bool radiosKnown = false;
  RadiosInfo radios;
  int brightness = -1;
  std::atomic<int> brightWanted{-1};
  std::atomic<bool> brightBusy{false};
} m;

struct Panel {
  HWND hwnd = nullptr;
  Surface surface;
  ComPtr<ID2D1SolidColorBrush> br;
  int kind = 0;
  float scale = 1, W = 0, H = 0;
  struct Hot {
    int id;
    D2D1_RECT_F r;
  };
  std::vector<Hot> hots;
  int hover = 0, pressed = 0, sliding = 0;
  D2D1_RECT_F volTrack{}, brightTrack{};
  int year = 0, month = 0;
} pn;

enum PanelId {
  kToday = 1, kPrev, kNext, kWifi = 10, kBluetooth, kNetwork, kMute = 20, kVolume, kSound, kBright = 30, kGear = 40
};

void PostBar(WPARAM wp = 0) {
  if (m.bar) PostMessageW(m.bar, WM_APP_BAR_PAINT, wp, 0);
}

void MakeFonts() {
  if (m.fClock) return;
  IDWriteFactory* dw = BarGfx().dwrite.Get();
  if (!dw) return;
  auto make = [&](const wchar_t* family, DWRITE_FONT_WEIGHT wt, float size, ComPtr<IDWriteTextFormat>& out, DWRITE_TEXT_ALIGNMENT al) {
    dw->CreateTextFormat(family, nullptr, wt, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &out);
    out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    out->SetTextAlignment(al);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    dw->CreateEllipsisTrimmingSign(out.Get(), &sign);
    out->SetTrimming(&trim, sign.Get());
  };
  const auto C = DWRITE_TEXT_ALIGNMENT_CENTER, L = DWRITE_TEXT_ALIGNMENT_LEADING;
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 12, m.fClock, C);
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 15, m.fIcon, C);
  make(L"Segoe UI Variable Display", DWRITE_FONT_WEIGHT_SEMI_BOLD, 14, m.fTitle, L);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 13, m.fText, L);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 12, m.fSmall, L);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 12, m.fWeek, C);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 13, m.fDay, C);
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 16, m.fPanelGlyph, C);
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 11, m.fChevron, C);
}

float TextWidth(const std::wstring& t, IDWriteTextFormat* f) {
  ComPtr<IDWriteTextLayout> tl;
  if (!f || FAILED(BarGfx().dwrite->CreateTextLayout(t.c_str(), (UINT32)t.size(), f, 400, 40, &tl))) return 0;
  DWRITE_TEXT_METRICS mt{};
  tl->GetMetrics(&mt);
  return mt.widthIncludingTrailingWhitespace;
}

std::wstring FormatDate(const SYSTEMTIME& st, DWORD flags, const wchar_t* format = nullptr) {
  wchar_t out[96] = {};
  GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, format ? 0 : flags, &st, format, out, 96, nullptr);
  return out;
}

void ClockUpdate() {
  if (!m.clock || !m.msg) return;
  SYSTEMTIME st;
  GetLocalTime(&st);
  wchar_t t[64] = {};
  GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, t, 64);
  m.time = t;
  m.date = FormatDate(st, DATE_SHORTDATE);
  MakeFonts();
  m.clockW = std::max(TextWidth(m.time, m.fClock.Get()), TextWidth(m.date, m.fClock.Get())) + 20;
  SetTimer(m.msg, kClockTimer, (60 - st.wSecond) * 1000 - st.wMilliseconds + 30, nullptr);
  PostBar();
}

int Weekday(int y, int mo, int d) {
  static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  if (mo < 3) y -= 1;
  return (y + y / 4 - y / 100 + y / 400 + t[mo - 1] + d) % 7;
}
int DaysIn(int y, int mo) {
  static const int d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  return mo == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) ? 29 : d[mo - 1];
}
int FirstWeekday() {
  wchar_t v[4] = {};
  GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_IFIRSTDAYOFWEEK, v, 4);
  return (_wtoi(v) + 1) % 7;
}

struct VolumeCallback : Poster<IAudioEndpointVolumeCallback> {
  HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA d) override {
    m.level = d->fMasterVolume;
    m.muted = d->bMuted != FALSE;
    if (HWND h = m.msg) PostMessageW(h, WM_MOD_AUDIO, 0, 0);
    return S_OK;
  }
};

struct DeviceCallback : Poster<IMMNotificationClient> {
  HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
    if (flow == eRender && role == eConsole)
      if (HWND h = m.msg) PostMessageW(h, WM_MOD_DEVICE, 0, 0);
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
};

void AudioUnbind() {
  if (m.vol && m.volCb) m.vol->UnregisterControlChangeNotify(m.volCb);
  m.vol.Reset();
  m.audio = false;
}

void AudioBind() {
  AudioUnbind();
  ComPtr<IMMDevice> dev;
  if (!m.mm || FAILED(m.mm->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
      FAILED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, nullptr, (void**)m.vol.GetAddressOf())))
    return;
  float l = 0;
  BOOL mu = FALSE;
  m.vol->GetMasterVolumeLevelScalar(&l);
  m.vol->GetMute(&mu);
  m.level = l;
  m.muted = mu != FALSE;
  m.vol->RegisterControlChangeNotify(m.volCb);
  m.audio = true;
  m.device.clear();
  ComPtr<IPropertyStore> ps;
  if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) m.device = v.pwszVal;
    PropVariantClear(&v);
  }
}

void SetVolume(float v) {
  if (!m.vol) return;
  v = std::clamp(v, 0.f, 1.f);
  m.level = v;
  m.vol->SetMasterVolumeLevelScalar(v, nullptr);
  if (m.muted && v > 0) m.vol->SetMute(FALSE, nullptr);
}

struct NetCallback : Poster<INetworkListManagerEvents> {
  HRESULT STDMETHODCALLTYPE ConnectivityChanged(NLM_CONNECTIVITY) override {
    if (HWND h = m.msg) PostMessageW(h, WM_MOD_NET, 0, 0);
    return S_OK;
  }
};

void NetUpdate() {
  if (!m.nlm) return;
  NLM_CONNECTIVITY c = NLM_CONNECTIVITY_DISCONNECTED;
  m.nlm->GetConnectivity(&c);
  m.internet = (c & (NLM_CONNECTIVITY_IPV4_INTERNET | NLM_CONNECTIVITY_IPV6_INTERNET)) != 0;
  bool wifi = false, wired = false;
  ULONG size = 16 << 10;
  std::vector<BYTE> buf(size);
  auto* aa = (IP_ADAPTER_ADDRESSES*)buf.data();
  const ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  ULONG r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, aa, &size);
  if (r == ERROR_BUFFER_OVERFLOW) {
    buf.resize(size);
    aa = (IP_ADAPTER_ADDRESSES*)buf.data();
    r = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, aa, &size);
  }
  if (r == NO_ERROR)
    for (auto* a = aa; a; a = a->Next) {
      if (a->OperStatus != IfOperStatusUp || !a->FirstGatewayAddress) continue;
      if (a->IfType == IF_TYPE_IEEE80211) wifi = true;
      else if (a->IfType == IF_TYPE_ETHERNET_CSMACD) wired = true;
    }
  m.net = c == NLM_CONNECTIVITY_DISCONNECTED ? Net::None : wifi && !wired ? Net::Wifi : Net::Ethernet;
  m.netName.clear();
  ComPtr<IEnumNetworks> nets;
  if (SUCCEEDED(m.nlm->GetNetworks(NLM_ENUM_NETWORK_CONNECTED, &nets))) {
    ComPtr<INetwork> n;
    if (nets->Next(1, &n, nullptr) == S_OK) {
      BSTR name = nullptr;
      if (SUCCEEDED(n->GetName(&name)) && name) m.netName = name;
      SysFreeString(name);
    }
  }
}

std::wstring NetLabel() {
  if (m.net == Net::None) return L"Not connected";
  if (m.net == Net::Wifi) return m.netName.empty() ? L"Wi-Fi" : m.netName;
  return L"Ethernet";
}

std::wstring NetText() {
  if (m.net == Net::None) return L"Not connected";
  return NetLabel() + (m.internet ? L"  \u00B7  Connected to the internet" : L"  \u00B7  No internet");
}

void BatteryUpdate() {
  SYSTEM_POWER_STATUS ps{};
  m.battery = GetSystemPowerStatus(&ps) && !(ps.BatteryFlag & 128) && ps.BatteryFlag != 255 && ps.BatteryLifePercent <= 100;
  m.batteryPct = m.battery ? ps.BatteryLifePercent : 0;
  m.charging = ps.ACLineStatus == 1;
}

std::vector<std::pair<wchar_t, float>> QuickGlyphs() {
  std::vector<std::pair<wchar_t, float>> g;
  if (m.net == Net::None) g.push_back({L'', 1.f});
  else if (m.net == Net::Wifi) g.push_back({L'', m.internet ? 1.f : 0.5f});
  else g.push_back({m.internet ? L'' : L'', 1.f});
  if (m.audio) {
    float l = m.level;
    g.push_back({m.muted || l <= 0.001f ? L'' : l < 0.34f ? L'' : l < 0.67f ? L'' : L'', 1.f});
  }
  if (m.battery) g.push_back({(wchar_t)((m.charging ? 0xEBAB : 0xEBA0) + std::min(10, m.batteryPct / 10)), 1.f});
  return g;
}

template <class F>
void EachMonitor(F f) {
  EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR mon, HDC, LPRECT, LPARAM lp) -> BOOL {
    DWORD n = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(mon, &n) || !n) return TRUE;
    std::vector<PHYSICAL_MONITOR> pms(n);
    if (GetPhysicalMonitorsFromHMONITOR(mon, n, pms.data())) {
      for (PHYSICAL_MONITOR& pm : pms) (*(F*)lp)(pm.hPhysicalMonitor);
      DestroyPhysicalMonitors(n, pms.data());
    }
    return TRUE;
  }, (LPARAM)&f);
}

void BrightnessProbe() {
  std::thread([] {
    int found = -1;
    EachMonitor([&](HANDLE h) {
      DWORD lo = 0, cur = 0, hi = 0;
      if (found < 0 && GetMonitorBrightness(h, &lo, &cur, &hi) && hi > lo) found = (int)((cur - lo) * 100 / (hi - lo));
    });
    if (HWND h = m.msg) PostMessageW(h, WM_MOD_BRIGHT, (WPARAM)(found + 1), 0);
  }).detach();
}

void BrightnessSet(int v) {
  m.brightness = v;
  m.brightWanted = v;
  if (m.brightBusy.exchange(true)) return;
  std::thread([] {
    for (int v; (v = m.brightWanted.exchange(-1)) >= 0;) {
      EachMonitor([&](HANDLE h) {
        DWORD lo = 0, cur = 0, hi = 0;
        if (GetMonitorBrightness(h, &lo, &cur, &hi) && hi > lo) SetMonitorBrightness(h, lo + (hi - lo) * v / 100);
      });
    }
    m.brightBusy = false;
  }).detach();
}

void RadiosProbe() {
  std::thread([] {
    auto* r = new RadiosInfo(RadiosQuery());
    HWND h = m.msg;
    if (!h || !PostMessageW(h, WM_MOD_RADIOS, 0, (LPARAM)r)) delete r;
  }).detach();
}

void RadioToggle(bool wifi) {
  bool on = !(wifi ? m.radios.wifiOn : m.radios.bluetoothOn);
  (wifi ? m.radios.wifiOn : m.radios.bluetoothOn) = on;
  std::thread([wifi, on] {
    RadioSet(wifi, on);
    auto* r = new RadiosInfo(RadiosQuery());
    HWND h = m.msg;
    if (!h || !PostMessageW(h, WM_MOD_RADIOS, 0, (LPARAM)r)) delete r;
  }).detach();
}

void PanelPaint();
void PanelClose();

float QuickHeight() {
  float y = kPad;
  y += 72 + 16;
  if (m.audio) y += 22 + 36 + 10;
  if (m.brightness >= 0) y += 22 + 36 + 10;
  if (m.battery) y += 26;
  return y + 1 + 48;
}

float CalendarHeight() { return 52 + 44 + 26 + 6 * kCalCell + 12; }

void PanelPlace(POINT anchor) {
  pn.scale = GetDpiForWindow(m.bar ? m.bar : pn.hwnd) / 96.f;
  pn.W = pn.kind == kModClock ? kCalW : kQuickW;
  pn.H = pn.kind == kModClock ? CalendarHeight() : QuickHeight();
  int w = (int)std::lround(pn.W * pn.scale), h = (int)std::lround(pn.H * pn.scale);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTOPRIMARY), &mi);
  int x = std::clamp((int)anchor.x - w / 2, (int)mi.rcWork.left + 8, (int)mi.rcWork.right - 8 - w);
  SetWindowPos(pn.hwnd, HWND_TOPMOST, x, anchor.y - h, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void PanelResize() {
  if (!pn.kind) return;
  float h = pn.kind == kModClock ? CalendarHeight() : QuickHeight();
  if (h == pn.H) return;
  RECT r;
  GetWindowRect(pn.hwnd, &r);
  pn.H = h;
  int hp = (int)std::lround(h * pn.scale);
  SetWindowPos(pn.hwnd, nullptr, r.left, r.bottom - hp, r.right - r.left, hp, SWP_NOACTIVATE | SWP_NOZORDER);
}

void PanelOpen(int kind, POINT anchor) {
  if (!pn.hwnd) return;
  pn.kind = kind;
  pn.hover = pn.pressed = pn.sliding = 0;
  if (kind == kModClock) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    pn.year = st.wYear;
    pn.month = st.wMonth;
  } else {
    RadiosProbe();
    BrightnessProbe();
  }
  pn.surface.enter = 10;
  PanelPlace(anchor);
  ForceForeground(pn.hwnd);
  PanelPaint();
}

void QuickStop();

void PanelClose() {
  if (!pn.kind) return;
  pn.kind = 0;
  ShowWindow(pn.hwnd, SW_HIDE);
  pn.surface.Reset();
  pn.br.Reset();
  pn.hots.clear();
  PostBar(1);
  if (m.quickTemp) {
    QuickStop();
    m.quickTemp = false;
  }
}

struct Draw {
  ID2D1DeviceContext* dc;
  ID2D1SolidColorBrush* br;
  void Fill(D2D1_RECT_F r, float rad, D2D1_COLOR_F c) {
    br->SetColor(c);
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), br);
  }
  void Text(const std::wstring& t, IDWriteTextFormat* f, D2D1_RECT_F r, D2D1_COLOR_F c) {
    br->SetColor(c);
    dc->DrawTextW(t.c_str(), (UINT32)t.size(), f, r, br);
  }
  void Circle(float x, float y, float rad, D2D1_COLOR_F c) {
    br->SetColor(c);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), rad, rad), br);
  }
  D2D1_RECT_F Hot(int id, D2D1_RECT_F r) {
    pn.hots.push_back({id, r});
    return r;
  }
  bool IsHot(int id) const { return pn.hover == id; }

  void Slider(int id, D2D1_RECT_F track, float v, bool dim = false) {
    const float y = (track.top + track.bottom) / 2, x0 = track.left + 9, x1 = track.right - 9, x = x0 + (x1 - x0) * v;
    const D2D1_COLOR_F fill = dim ? Rgba(0x8a8a98) : Rgba(g_theme.accent);
    Fill(D2D1::RectF(x0, y - 2, x1, y + 2), 2, Rgba(0xffffff, 0.22f));
    Fill(D2D1::RectF(x0, y - 2, x, y + 2), 2, fill);
    Circle(x, y, 9.5f, Rgba(0x45454f));
    Circle(x, y, pn.sliding == id ? 4.5f : IsHot(id) ? 6.5f : 5.5f, fill);
  }

  void Calendar() {
    SYSTEMTIME now;
    GetLocalTime(&now);
    const float W = kCalW;
    Text(FormatDate(now, DATE_LONGDATE), m.fTitle.Get(), Hot(kToday, D2D1::RectF(kPad, 10, W - kPad, 42)),
         IsHot(kToday) ? Rgba(g_theme.accent) : Rgba(0xececf1));
    Fill(D2D1::RectF(0, 52, W, 53), 0, Rgba(0xffffff, 0.07f));
    SYSTEMTIME first{};
    first.wYear = (WORD)pn.year;
    first.wMonth = (WORD)pn.month;
    first.wDay = 1;
    Text(FormatDate(first, 0, L"MMMM yyyy"), m.fText.Get(), D2D1::RectF(kPad + 2, 58, W - 90, 90), Rgba(0xececf1));
    const struct { int id; wchar_t g; float x; } nav[] = {{kPrev, L'', W - kPad - 68}, {kNext, L'', W - kPad - 32}};
    for (const auto& n : nav) {
      D2D1_RECT_F r = Hot(n.id, D2D1::RectF(n.x, 58, n.x + 32, 90));
      if (IsHot(n.id)) Fill(r, 6, Rgba(0xffffff, 0.07f));
      Text(std::wstring(1, n.g), m.fChevron.Get(), r, Rgba(0xc9c9d3));
    }
    const int fw = FirstWeekday();
    const float cw = (W - 2 * kPad) / 7, top = 96;
    for (int c = 0; c < 7; ++c) {
      int dow = (fw + c) % 7;
      wchar_t name[16] = {};
      GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SSHORTESTDAYNAME1 + (dow + 6) % 7, name, 16);
      Text(name, m.fWeek.Get(), D2D1::RectF(kPad + c * cw, top, kPad + (c + 1) * cw, top + 26), Rgba(0x8a8a98));
    }
    const int offset = (Weekday(pn.year, pn.month, 1) - fw + 7) % 7, days = DaysIn(pn.year, pn.month);
    const int pm = pn.month == 1 ? 12 : pn.month - 1, py = pn.month == 1 ? pn.year - 1 : pn.year, prevDays = DaysIn(py, pm);
    for (int i = 0; i < 42; ++i) {
      int d = i - offset + 1;
      bool inMonth = d >= 1 && d <= days;
      int shown = d < 1 ? prevDays + d : d > days ? d - days : d;
      float x = kPad + (i % 7) * cw, y = top + 26 + (i / 7) * kCalCell;
      D2D1_RECT_F r = D2D1::RectF(x, y, x + cw, y + kCalCell);
      bool today = inMonth && pn.year == now.wYear && pn.month == now.wMonth && d == now.wDay;
      float cx = x + cw / 2, cy = y + kCalCell / 2;
      if (today) Circle(cx, cy, 16, Rgba(g_theme.accent));
      Text(std::to_wstring(shown), m.fDay.Get(), r, today ? Rgba(0xffffff) : inMonth ? Rgba(0xececf1) : Rgba(0xffffff, 0.3f));
    }
  }

  void Tile(int id, wchar_t glyph, const std::wstring& label, bool on, D2D1_RECT_F r) {
    Hot(id, r);
    bool hot = IsHot(id);
    Fill(r, 8, on ? Rgba(g_theme.accent, hot ? 0.88f : 1.f) : Rgba(0xffffff, hot ? 0.10f : 0.06f));
    Text(std::wstring(1, glyph), m.fPanelGlyph.Get(), D2D1::RectF(r.left, r.top + 10, r.right, r.top + 36), on ? Rgba(0xffffff) : Rgba(0xd8d8e0));
    Text(label, m.fWeek.Get(), D2D1::RectF(r.left + 8, r.top + 40, r.right - 8, r.bottom - 8), on ? Rgba(0xffffff) : Rgba(0xd8d8e0));
  }

  void Quick() {
    const float W = kQuickW;
    float y = kPad;
    std::vector<int> tiles;
    if (m.radiosKnown && m.radios.wifi) tiles.push_back(kWifi);
    if (m.radiosKnown && m.radios.bluetooth) tiles.push_back(kBluetooth);
    tiles.push_back(kNetwork);
    const float tw = (W - 2 * kPad - 2 * 8) / 3;
    for (size_t i = 0; i < tiles.size(); ++i) {
      D2D1_RECT_F r = D2D1::RectF(kPad + i * (tw + 8), y, kPad + i * (tw + 8) + tw, y + 72);
      if (tiles[i] == kWifi) Tile(kWifi, L'', L"Wi-Fi", m.radios.wifiOn, r);
      if (tiles[i] == kBluetooth) Tile(kBluetooth, L'', L"Bluetooth", m.radios.bluetoothOn, r);
      if (tiles[i] == kNetwork) Tile(kNetwork, QuickGlyphs()[0].first, NetLabel(), false, r);
    }
    y += 72 + 16;

    if (m.audio) {
      D2D1_RECT_F name = Hot(kSound, D2D1::RectF(kPad + 2, y, W - kPad, y + 20));
      Text(m.device.empty() ? L"Sound" : m.device, m.fSmall.Get(), name, IsHot(kSound) ? Rgba(g_theme.accent) : Rgba(0x9a9aa8));
      y += 22;
      D2D1_RECT_F mute = Hot(kMute, D2D1::RectF(kPad - 4, y + 2, kPad + 28, y + 34));
      if (IsHot(kMute)) Fill(mute, 6, Rgba(0xffffff, 0.08f));
      float l = m.level;
      wchar_t g = m.muted || l <= 0.001f ? L'' : l < 0.34f ? L'' : l < 0.67f ? L'' : L'';
      Text(std::wstring(1, g), m.fPanelGlyph.Get(), mute, Rgba(0xececf1));
      pn.volTrack = Hot(kVolume, D2D1::RectF(kPad + 36, y, W - kPad - 44, y + 36));
      Slider(kVolume, pn.volTrack, l, m.muted);
      Text(std::to_wstring((int)std::lround(l * 100)), m.fText.Get(), D2D1::RectF(W - kPad - 34, y, W - kPad, y + 36), Rgba(0xc9c9d3));
      y += 36 + 10;
    }
    if (m.brightness >= 0) {
      Text(L"Brightness", m.fSmall.Get(), D2D1::RectF(kPad + 2, y, W - kPad, y + 20), Rgba(0x9a9aa8));
      y += 22;
      Text(L"", m.fPanelGlyph.Get(), D2D1::RectF(kPad - 4, y + 2, kPad + 28, y + 34), Rgba(0xececf1));
      pn.brightTrack = Hot(kBright, D2D1::RectF(kPad + 36, y, W - kPad - 44, y + 36));
      Slider(kBright, pn.brightTrack, m.brightness / 100.f);
      Text(std::to_wstring(m.brightness), m.fText.Get(), D2D1::RectF(W - kPad - 34, y, W - kPad, y + 36), Rgba(0xc9c9d3));
      y += 36 + 10;
    }
    if (m.battery) {
      std::wstring t = L"Battery " + std::to_wstring(m.batteryPct) + L"%" + (m.charging ? L"  ·  plugged in" : L"");
      Text(t, m.fText.Get(), D2D1::RectF(kPad + 2, y, W - kPad, y + 22), Rgba(0xc9c9d3));
      y += 26;
    }
    Fill(D2D1::RectF(0, y, W, y + 1), 0, Rgba(0xffffff, 0.07f));
    y += 1;
    Text(NetText(), m.fSmall.Get(), D2D1::RectF(kPad + 2, y, W - 60, y + 48), Rgba(0x9a9aa8));
    D2D1_RECT_F gear = Hot(kGear, D2D1::RectF(W - kPad - 32, y + 8, W - kPad, y + 40));
    if (IsHot(kGear)) Fill(gear, 6, Rgba(0xffffff, 0.08f));
    Text(L"", m.fPanelGlyph.Get(), gear, Rgba(0xc9c9d3));
  }
};

void PanelPaint() {
  if (!pn.kind || !pn.hwnd) return;
  Gfx& gfx = BarGfx();
  ID2D1DeviceContext* dc = pn.surface.Begin(gfx, pn.scale);
  if (!dc) return;
  if (!pn.br) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &pn.br);
  MakeFonts();
  const bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x18181f) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    pn.br->SetColor(Rgba(0x14141a, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, pn.W, pn.H), pn.br.Get());
  }
  pn.hots.clear();
  Draw d{dc, pn.br.Get()};
  if (pn.kind == kModClock) d.Calendar();
  else d.Quick();
  if (!pn.surface.End()) {
    pn.surface.Reset();
    pn.br.Reset();
  }
}

int PanelHit(float x, float y) {
  for (const Panel::Hot& h : pn.hots)
    if (x >= h.r.left && x < h.r.right && y >= h.r.top && y < h.r.bottom) return h.id;
  return 0;
}

float SliderValue(const D2D1_RECT_F& t, float x) { return std::clamp((x - t.left - 9) / (t.right - t.left - 18), 0.f, 1.f); }

void Slide(int id, float x) {
  if (id == kVolume) SetVolume(SliderValue(pn.volTrack, x));
  if (id == kBright) BrightnessSet((int)std::lround(SliderValue(pn.brightTrack, x) * 100));
  PanelPaint();
  PostBar();
}

void ShowMonth(int dir) {
  pn.month += dir;
  if (pn.month < 1) { pn.month = 12; --pn.year; }
  if (pn.month > 12) { pn.month = 1; ++pn.year; }
  PanelPaint();
}

void PanelActivate(int id) {
  switch (id) {
    case kToday: {
      SYSTEMTIME st;
      GetLocalTime(&st);
      pn.year = st.wYear;
      pn.month = st.wMonth;
      PanelPaint();
      break;
    }
    case kPrev: ShowMonth(-1); break;
    case kNext: ShowMonth(1); break;
    case kWifi: RadioToggle(true); PanelPaint(); break;
    case kBluetooth: RadioToggle(false); PanelPaint(); break;
    case kNetwork:
      PanelClose();
      ShellExecuteW(nullptr, nullptr, L"ms-availablenetworks:", nullptr, nullptr, SW_SHOWNORMAL);
      break;
    case kMute:
      if (m.vol) m.vol->SetMute(!m.muted, nullptr);
      break;
    case kSound:
      PanelClose();
      ShellExecuteW(nullptr, nullptr, L"ms-settings:sound", nullptr, nullptr, SW_SHOWNORMAL);
      break;
    case kGear:
      PanelClose();
      ShellExecuteW(nullptr, nullptr, L"ms-settings:", nullptr, nullptr, SW_SHOWNORMAL);
      break;
  }
}

void Wheel(int delta, float y) {
  if (pn.kind == kModClock) {
    ShowMonth(delta > 0 ? -1 : 1);
  } else if (m.brightness >= 0 && y >= pn.brightTrack.top - 24 && y < pn.brightTrack.bottom) {
    BrightnessSet(std::clamp(m.brightness + (delta > 0 ? 2 : -2), 0, 100));
    PanelPaint();
  } else {
    SetVolume(m.level + (delta > 0 ? 0.02f : -0.02f));
    PanelPaint();
    PostBar();
  }
}

LRESULT CALLBACK PanelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  const float x = GET_X_LPARAM(lp) / pn.scale, y = GET_Y_LPARAM(lp) / pn.scale;
  switch (msg) {
    case WM_ACTIVATE:
      if (LOWORD(wp) == WA_INACTIVE) PanelClose();
      return 0;
    case WM_MOUSEMOVE: {
      if (pn.sliding) { Slide(pn.sliding, x); return 0; }
      int h = PanelHit(x, y);
      if (h != pn.hover) { pn.hover = h; PanelPaint(); }
      TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd, 0};
      TrackMouseEvent(&tme);
      return 0;
    }
    case WM_MOUSELEAVE:
      if (!pn.sliding && pn.hover) { pn.hover = 0; PanelPaint(); }
      return 0;
    case WM_LBUTTONDOWN:
      pn.pressed = PanelHit(x, y);
      if (pn.pressed == kVolume || pn.pressed == kBright) {
        pn.sliding = pn.pressed;
        SetCapture(hwnd);
        Slide(pn.sliding, x);
      }
      return 0;
    case WM_LBUTTONUP:
      if (pn.sliding) {
        pn.sliding = 0;
        ReleaseCapture();
        PanelPaint();
      } else if (int h = PanelHit(x, y); h && h == pn.pressed) {
        PanelActivate(h);
      }
      pn.pressed = 0;
      return 0;
    case WM_CAPTURECHANGED:
      pn.sliding = 0;
      return 0;
    case WM_MOUSEWHEEL: {
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd, &p);
      Wheel(GET_WHEEL_DELTA_WPARAM(wp), p.y / pn.scale);
      return 0;
    }
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) PanelClose();
      else if (pn.kind == kModClock && (wp == VK_PRIOR || wp == VK_LEFT || wp == VK_UP)) ShowMonth(-1);
      else if (pn.kind == kModClock && (wp == VK_NEXT || wp == VK_RIGHT || wp == VK_DOWN)) ShowMonth(1);
      else if (pn.kind == kModClock && wp == VK_HOME) PanelActivate(kToday);
      else if (pn.kind == kModQuick && (wp == VK_UP || wp == VK_RIGHT)) Wheel(1, 0);
      else if (pn.kind == kModQuick && (wp == VK_DOWN || wp == VK_LEFT)) Wheel(-1, 0);
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_ACTIVATE;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK MsgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_TIMER:
      if (wp == kClockTimer) ClockUpdate();
      return 0;
    case WM_MOD_AUDIO:
      PostBar();
      if (pn.kind == kModQuick && !pn.sliding) PanelPaint();
      return 0;
    case WM_MOD_DEVICE:
      AudioBind();
      PostBar();
      if (pn.kind == kModQuick) { PanelResize(); PanelPaint(); }
      return 0;
    case WM_MOD_NET:
      NetUpdate();
      PostBar();
      if (pn.kind == kModQuick) PanelPaint();
      return 0;
    case WM_MOD_RADIOS: {
      std::unique_ptr<RadiosInfo> r((RadiosInfo*)lp);
      m.radios = *r;
      m.radiosKnown = true;
      if (pn.kind == kModQuick) PanelPaint();
      return 0;
    }
    case WM_MOD_BRIGHT:
      if (!m.brightBusy) m.brightness = (int)wp - 1;
      if (pn.kind == kModQuick) { PanelResize(); PanelPaint(); }
      return 0;
    case WM_POWERBROADCAST:
      if (wp == PBT_POWERSETTINGCHANGE || wp == PBT_APMPOWERSTATUSCHANGE) {
        BatteryUpdate();
        PostBar();
      }
      return TRUE;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void QuickStart() {
  m.quick = true;
  if (!m.volCb) m.volCb = new VolumeCallback;
  if (!m.devCb) m.devCb = new DeviceCallback;
  if (!m.netCb) m.netCb = new NetCallback;
  if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m.mm)))) {
    m.mm->RegisterEndpointNotificationCallback(m.devCb);
    AudioBind();
  }
  if (SUCCEEDED(CoCreateInstance(__uuidof(NetworkListManager), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&m.nlm)))) {
    ComPtr<IConnectionPointContainer> cpc;
    if (SUCCEEDED(m.nlm.As(&cpc)) && SUCCEEDED(cpc->FindConnectionPoint(__uuidof(INetworkListManagerEvents), &m.nlmPoint)))
      m.nlmPoint->Advise(m.netCb, &m.nlmCookie);
    NetUpdate();
  }
  BatteryUpdate();
  if (m.battery) {
    m.powerNotes[0] = RegisterPowerSettingNotification(m.msg, &kBatteryPercent, DEVICE_NOTIFY_WINDOW_HANDLE);
    m.powerNotes[1] = RegisterPowerSettingNotification(m.msg, &kPowerSource, DEVICE_NOTIFY_WINDOW_HANDLE);
  }
  PostBar();
}

void QuickStop() {
  if (!m.quick) return;
  m.quick = false;
  if (pn.kind == kModQuick) PanelClose();
  AudioUnbind();
  if (m.mm && m.devCb) m.mm->UnregisterEndpointNotificationCallback(m.devCb);
  m.mm.Reset();
  if (m.nlmPoint && m.nlmCookie) m.nlmPoint->Unadvise(m.nlmCookie);
  m.nlmCookie = 0;
  m.nlmPoint.Reset();
  m.nlm.Reset();
  for (HPOWERNOTIFY& h : m.powerNotes) {
    if (h) UnregisterPowerSettingNotification(h);
    h = nullptr;
  }
  for (IUnknown** cb : {(IUnknown**)&m.volCb, (IUnknown**)&m.devCb, (IUnknown**)&m.netCb}) {
    if (*cb) (*cb)->Release();
    *cb = nullptr;
  }
  m.radiosKnown = false;
  m.brightness = -1;
}

void EnsureWindows() {
  if (m.msg) return;
  HINSTANCE inst = GetModuleHandleW(nullptr);
  {
    WNDCLASSEXW wc{sizeof wc};
    wc.hInstance = inst;
    wc.lpfnWndProc = MsgProc;
    wc.lpszClassName = L"UmbraBarModules";
    RegisterClassExW(&wc);
    wc.lpfnWndProc = PanelProc;
    wc.lpszClassName = L"UmbraBarPanel";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    m.msg = CreateWindowExW(0, L"UmbraBarModules", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
    pn.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP, L"UmbraBarPanel", L"Umbra panel", WS_POPUP, 0, 0,
                              10, 10, nullptr, nullptr, inst, nullptr);
    pn.surface.hwnd = pn.hwnd;
    ApplyBackdrop(pn.hwnd, true);
  }
}

}

void ModulesSync(HWND bar, const ShellSettings& s) {
  m.bar = bar;
  const bool any = bar && (s.clock || s.quickSettings);
  if (any) EnsureWindows();
  const bool clock = any && s.clock, quick = any && s.quickSettings;
  if (clock && !m.clock) {
    m.clock = true;
    ClockUpdate();
  } else if (!clock && m.clock) {
    m.clock = false;
    if (m.msg) KillTimer(m.msg, kClockTimer);
    if (pn.kind == kModClock) PanelClose();
  }
  if (quick) m.quickTemp = false;
  if (quick && !m.quick) QuickStart();
  else if (!quick && m.quick && !m.quickTemp) QuickStop();
  if (!any && m.msg && !m.quickTemp) {
    PanelClose();
    DestroyWindow(pn.hwnd);
    pn = Panel{};
    DestroyWindow(m.msg);
    m.msg = nullptr;
    m.fClock.Reset(); m.fIcon.Reset(); m.fTitle.Reset(); m.fText.Reset();
    m.fSmall.Reset(); m.fWeek.Reset(); m.fDay.Reset(); m.fPanelGlyph.Reset(); m.fChevron.Reset();
  }
}

void ModulesShutdown() { ModulesSync(nullptr, ShellSettings{}); }

std::vector<ModuleSlot> ModulesSlots() {
  std::vector<ModuleSlot> s;
  if (m.quick && !m.quickTemp) s.push_back({kModQuick, std::max(40.f, QuickGlyphs().size() * 20.f + 16)});
  if (m.clock) s.push_back({kModClock, std::max(40.f, m.clockW)});
  return s;
}

void ModulePaint(int id, ID2D1DeviceContext* dc, ID2D1SolidColorBrush* br, D2D1_RECT_F r, bool hot) {
  MakeFonts();
  const bool open = pn.kind == id;
  if (hot || open) {
    br->SetColor(Rgba(0xffffff, open ? 0.08f : 0.06f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, 10, 10), br);
  }
  if (id == kModClock) {
    const float mid = (r.top + r.bottom) / 2;
    br->SetColor(Rgba(0xececf1));
    dc->DrawTextW(m.time.c_str(), (UINT32)m.time.size(), m.fClock.Get(), D2D1::RectF(r.left, mid - 18, r.right, mid), br);
    br->SetColor(Rgba(0xc9c9d3));
    dc->DrawTextW(m.date.c_str(), (UINT32)m.date.size(), m.fClock.Get(), D2D1::RectF(r.left, mid - 1, r.right, mid + 17), br);
  } else if (id == kModQuick) {
    auto glyphs = QuickGlyphs();
    float x = (r.left + r.right) / 2 - glyphs.size() * 10.f;
    for (auto& [g, a] : glyphs) {
      br->SetColor(Rgba(0xe4e4ea, a));
      dc->DrawTextW(&g, 1, m.fIcon.Get(), D2D1::RectF(x, r.top, x + 20, r.bottom), br);
      x += 20;
    }
  }
}

std::wstring ModuleTip(int id) {
  if (id == kModClock) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    return FormatDate(st, DATE_LONGDATE);
  }
  if (id == kModQuick) {
    std::wstring t = NetText();
    if (m.audio) t += L"  ·  " + (m.muted ? std::wstring(L"Muted") : L"Volume " + std::to_wstring((int)std::lround(m.level * 100)) + L"%");
    if (m.battery) t += L"  ·  Battery " + std::to_wstring(m.batteryPct) + L"%";
    return t;
  }
  return {};
}

void ModuleClick(int id, POINT anchor) {
  if (pn.kind == id) PanelClose();
  else {
    PanelClose();
    PanelOpen(id, anchor);
  }
}

void ModuleWheel(int id, int delta) {
  if (id != kModQuick || !m.vol) return;
  SetVolume(m.level + (delta > 0 ? 0.02f : -0.02f));
  PostBar();
}

bool ModulePanelOpen() { return pn.kind != 0; }
void ModulesClosePanel() { PanelClose(); }
void ModulesTimeChanged() { ClockUpdate(); }

void ModulesApplyTheme() {
  if (!pn.hwnd) return;
  ApplyBackdrop(pn.hwnd, true);
  PanelPaint();
}

void ModulesQuickPanel() {
  if (pn.kind == kModQuick) {
    PanelClose();
    return;
  }
  EnsureWindows();
  if (!pn.hwnd) return;
  if (!m.quick) {
    m.quickTemp = true;
    QuickStart();
  }
  PanelClose();
  POINT pt;
  GetCursorPos(&pt);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
  RECT bar{};
  LONG bottom = mi.rcWork.bottom;
  if (BarSearchAnchor(&bar)) bottom = std::min(bottom, bar.top);
  const float s = GetDpiForWindow(pn.hwnd) / 96.f;
  PanelOpen(kModQuick, {mi.rcWork.right - (LONG)std::lround((kQuickW / 2 + 12) * s), bottom - (LONG)std::lround(12 * s)});
}
