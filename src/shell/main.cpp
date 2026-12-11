#include "shell.h"

namespace {

constexpr wchar_t kClass[] = L"UmbraLauncher";
constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\umbra-index";
constexpr UINT_PTR kReleaseTimer = 1;
constexpr UINT kReleaseAfterMs = 30000;
constexpr UINT_PTR kSearchTimer = 2;
constexpr UINT kSearchDelayMs = 100;
constexpr ULONG_PTR kTestKeyMark = 0x554D4254;

constexpr float kWidth = 680, kSearchH = 66, kRowH = 46, kHeaderH = 28, kFooterH = 40, kRadius = 20;
constexpr size_t kMaxFiles = 6, kMaxApps = 3, kMaxSettings = 2;

enum class Kind { App, File, Folder, Setting, Calc, Header, Hint };

struct Item {
  Kind kind;
  std::wstring name, sub, target;
  double score = 0;
  bool selectable() const { return kind != Kind::Header && kind != Kind::Hint; }
};

struct AppEntry {
  std::wstring name, lower, id;
};
std::mutex g_appsLock;
std::vector<AppEntry> g_apps;

struct Setting {
  const wchar_t* name;
  const wchar_t* uri;
  const wchar_t* words;
};
const Setting kSettings[] = {
    {L"Display", L"ms-settings:display", L"screen monitor resolution scale brightness hdr"},
    {L"Sound", L"ms-settings:sound", L"audio volume speakers microphone output input"},
    {L"Bluetooth & devices", L"ms-settings:bluetooth", L"bluetooth devices pair headphones"},
    {L"Wi-Fi", L"ms-settings:network-wifi", L"wifi wireless network"},
    {L"Network & internet", L"ms-settings:network", L"network ethernet internet vpn proxy dns"},
    {L"Windows Update", L"ms-settings:windowsupdate", L"update updates patch"},
    {L"Windows Security", L"windowsdefender:", L"security defender antivirus virus firewall"},
    {L"Apps", L"ms-settings:appsfeatures", L"apps uninstall programs installed"},
    {L"Default apps", L"ms-settings:defaultapps", L"default apps browser"},
    {L"Startup apps", L"ms-settings:startupapps", L"startup apps logon"},
    {L"Personalization", L"ms-settings:personalization", L"personalize theme wallpaper"},
    {L"Background", L"ms-settings:personalization-background", L"wallpaper background desktop"},
    {L"Colors", L"ms-settings:colors", L"colors accent dark mode light mode"},
    {L"Night light", L"ms-settings:nightlight", L"night light blue light"},
    {L"Power", L"ms-settings:powersleep", L"power sleep battery energy"},
    {L"Storage", L"ms-settings:storagesense", L"storage disk space cleanup"},
    {L"Mouse", L"ms-settings:mousetouchpad", L"mouse pointer cursor touchpad"},
    {L"Keyboard", L"ms-settings:typing", L"keyboard typing"},
    {L"Printers & scanners", L"ms-settings:printers", L"printer scanner print"},
    {L"Accounts", L"ms-settings:yourinfo", L"account user profile sign-in"},
    {L"Family", L"ms-settings:family-group", L"family kids parental"},
    {L"Date & time", L"ms-settings:dateandtime", L"date time clock timezone"},
    {L"Privacy & security", L"ms-settings:privacy", L"privacy permissions camera location"},
    {L"Gaming", L"ms-settings:gaming", L"gaming game mode game bar"},
    {L"Accessibility", L"ms-settings:easeofaccess", L"accessibility narrator magnifier contrast"},
    {L"About this PC", L"ms-settings:about", L"about pc system specs rename"},
    {L"Environment variables", L"rundll32.exe:sysdm.cpl,EditEnvironmentVariables", L"environment variables path"},
    {L"Control Panel", L"control.exe", L"control panel"},
    {L"Umbra Shell settings", L"umbra:settings", L"umbra shell bar taskbar launcher auto-hide clock quick settings"},
};

double MatchScore(const std::wstring& lowerName, const std::wstring& q) {
  if (q.empty()) return -1;
  size_t p = lowerName.find(q);
  double len = (double)std::min<size_t>(lowerName.size(), 80);
  if (p == 0) return (lowerName.size() == q.size() ? 1100 : 1000) - len;
  if (p != std::wstring::npos) {
    wchar_t prev = lowerName[p - 1];
    return (prev == L' ' || prev == L'-' || prev == L'_' || prev == L'.' || prev == L'(' ? 800 : 600) - len;
  }
  std::wstring initials;
  bool start = true;
  for (wchar_t c : lowerName) {
    if (start && iswalnum(c)) initials += c;
    start = !iswalnum(c);
  }
  return q.size() >= 2 && initials.rfind(q, 0) == 0 ? 700 - len : -1;
}

struct Calc {
  const wchar_t* p;
  bool ok = true;
  void ws() { while (*p == L' ') ++p; }
  double prim() {
    ws();
    if (*p == L'(') { ++p; double v = expr(); ws(); if (*p == L')') ++p; else ok = false; return v; }
    if (*p == L'-') { ++p; return -prim(); }
    if (*p == L'+') { ++p; return prim(); }
    wchar_t* end = nullptr;
    double v = wcstod(p, &end);
    if (end == p) { ok = false; return 0; }
    p = end;
    ws();
    if (*p == L'%') { ++p; v /= 100; }
    return v;
  }
  double power() { double b = prim(); ws(); if (*p == L'^') { ++p; return std::pow(b, power()); } return b; }
  double term() {
    double v = power();
    for (;;) {
      ws();
      if (*p == L'*' || *p == L'x' || *p == L'\u00d7') { ++p; v *= power(); }
      else if (*p == L'/' || *p == L'\u00f7') { ++p; v /= power(); }
      else return v;
    }
  }
  double expr() {
    double v = term();
    for (;;) {
      ws();
      if (*p == L'+') { ++p; v += term(); }
      else if (*p == L'-') { ++p; v -= term(); }
      else return v;
    }
  }
};
bool Calculate(const std::wstring& q, std::wstring& out) {
  bool digit = false, op = false;
  for (wchar_t c : q) {
    if (iswdigit(c)) digit = true;
    else if (wcschr(L"+-*/^%x\u00d7\u00f7", c)) op = true;
    else if (!wcschr(L" .()", c)) return false;
  }
  if (!digit || !op) return false;
  Calc c{q.c_str()};
  double v = c.expr();
  c.ws();
  if (!c.ok || *c.p || !std::isfinite(v)) return false;
  wchar_t buf[64];
  swprintf_s(buf, L"%.12g", v);
  out = buf;
  return true;
}

struct Use {
  std::wstring kind, target, name;
  int count = 0;
  int64_t last = 0;
};
std::vector<Use> g_history;
std::wstring HistoryPath() { return KnownFolder(FOLDERID_LocalAppData) + L"\\Umbra Shell\\history.tsv"; }

void LoadHistory() {
  std::wstring text = ReadUtf8File(HistoryPath());
  size_t at = 0;
  while (at < text.size()) {
    size_t nl = text.find(L'\n', at);
    std::wstring line = text.substr(at, nl == std::wstring::npos ? std::wstring::npos : nl - at);
    at = nl == std::wstring::npos ? text.size() : nl + 1;
    std::vector<std::wstring> f;
    for (size_t s = 0;;) {
      size_t t = line.find(L'\t', s);
      f.push_back(line.substr(s, t == std::wstring::npos ? std::wstring::npos : t - s));
      if (t == std::wstring::npos) break;
      s = t + 1;
    }
    if (f.size() == 5) g_history.push_back({f[0], f[3], f[4], _wtoi(f[1].c_str()), _wtoi64(f[2].c_str())});
  }
}
void SaveHistory() {
  std::wstring dir = KnownFolder(FOLDERID_LocalAppData) + L"\\Umbra Shell";
  CreateDirectoryW(dir.c_str(), nullptr);
  std::sort(g_history.begin(), g_history.end(), [](const Use& a, const Use& b) { return a.last > b.last; });
  if (g_history.size() > 500) g_history.resize(500);
  std::wstring out;
  for (const Use& u : g_history)
    out += u.kind + L"\t" + std::to_wstring(u.count) + L"\t" + std::to_wstring(u.last) + L"\t" + u.target + L"\t" + u.name + L"\n";
  std::string bytes = Utf8(out);
  std::wstring tmp = HistoryPath() + L".tmp";
  HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  DWORD put = 0;
  WriteFile(f, bytes.data(), (DWORD)bytes.size(), &put, nullptr);
  CloseHandle(f);
  MoveFileExW(tmp.c_str(), HistoryPath().c_str(), MOVEFILE_REPLACE_EXISTING);
}
void Remember(const Item& it) {
  std::wstring kind = it.kind == Kind::App ? L"app" : it.kind == Kind::Setting ? L"setting" : it.kind == Kind::Folder ? L"folder" : L"file";
  for (Use& u : g_history)
    if (u.target == it.target) { u.count++; u.last = time(nullptr); SaveHistory(); return; }
  g_history.push_back({kind, it.target, it.name, 1, (int64_t)time(nullptr)});
  SaveHistory();
}
double Boost(const std::wstring& target) {
  for (const Use& u : g_history) {
    if (u.target != target) continue;
    double days = (double)(time(nullptr) - u.last) / 86400.0;
    return 60.0 * std::log2(1.0 + u.count) * (days < 7 ? 1.0 : days < 30 ? 0.6 : 0.3);
  }
  return 0;
}

struct FileHit {
  std::wstring path;
  bool dir;
  int score;
};
struct FileAnswer {
  uint32_t seq;
  std::wstring query;
  std::vector<FileHit> hits;
};

std::mutex g_queryLock;
std::wstring g_pendingQuery;
uint32_t g_pendingSeq = 0;
HANDLE g_queryEvent = nullptr;
bool g_searchWaiting = false;
struct OpenWhenReady { bool open = false, folder = false, admin = false; } g_openWhenReady;
std::atomic<int> g_indexState{0};
std::atomic<bool> g_forget{false};

bool IsRealIndex(HANDLE pipe) {
  PSID owner = nullptr;
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &sd) != ERROR_SUCCESS)
    return false;
  bool system = owner && (IsWellKnownSid(owner, WinLocalSystemSid) || IsWellKnownSid(owner, WinBuiltinAdministratorsSid));
  LocalFree(sd);
  ULONG session = 1;
  return system && GetNamedPipeServerSessionId(pipe, &session) && session == 0;
}

void IndexWorker(HWND hwnd) {
  HANDLE pipe = INVALID_HANDLE_VALUE;
  std::vector<char> buf(512 * 1024);
  for (;;) {
    WaitForSingleObject(g_queryEvent, INFINITE);
    if (g_forget.exchange(false)) {
      if (pipe != INVALID_HANDLE_VALUE) {
        DWORD put = 0, got = 0;
        if (!WriteFile(pipe, "F1", 2, &put, nullptr) || !ReadFile(pipe, buf.data(), 4, &got, nullptr)) {
          CloseHandle(pipe);
          pipe = INVALID_HANDLE_VALUE;
        }
      }
      continue;
    }
    std::wstring q;
    uint32_t seq;
    {
      std::lock_guard<std::mutex> l(g_queryLock);
      q = g_pendingQuery;
      seq = g_pendingSeq;
    }
    auto* ans = new FileAnswer{seq, q, {}};
    for (int attempt = 0; attempt < 2 && !q.empty(); ++attempt) {
      if (pipe == INVALID_HANDLE_VALUE) {
        pipe = CreateFileW(kPipeName, FILE_GENERIC_READ | FILE_WRITE_DATA, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) { g_indexState = 2; break; }
        if (!IsRealIndex(pipe)) { CloseHandle(pipe); pipe = INVALID_HANDLE_VALUE; g_indexState = 2; break; }
      }
      std::string req = "Q1";
      uint16_t want = 12;
      req.append((const char*)&want, 2);
      req += Utf8(q);
      DWORD put = 0, got = 0;
      if (!WriteFile(pipe, req.data(), (DWORD)req.size(), &put, nullptr) ||
          !ReadFile(pipe, buf.data(), (DWORD)buf.size(), &got, nullptr) || got < 4) {
        CloseHandle(pipe);
        pipe = INVALID_HANDLE_VALUE;
        continue;
      }
      g_indexState = 1;
      uint32_t count;
      memcpy(&count, buf.data(), 4);
      size_t at = 4;
      for (uint32_t i = 0; i < count && at + 7 <= got; ++i) {
        bool dir = buf[at] != 0;
        int32_t sc;
        uint16_t n;
        memcpy(&sc, &buf[at + 1], 4);
        memcpy(&n, &buf[at + 5], 2);
        at += 7;
        if (at + n > got) break;
        ans->hits.push_back({Wide(&buf[at], n), dir, sc});
        at += n;
      }
      break;
    }
    if (!PostMessageW(hwnd, WM_APP_FILES, 0, (LPARAM)ans)) delete ans;
  }
}

void LoadApps(HWND hwnd) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  std::vector<AppEntry> apps;
  ComPtr<IShellItem> folder;
  ComPtr<IEnumShellItems> en;
  if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder))) &&
      SUCCEEDED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&en)))) {
    ComPtr<IShellItem> item;
    while (en->Next(1, &item, nullptr) == S_OK) {
      PWSTR name = nullptr, id = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && SUCCEEDED(item->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &id)))
        apps.push_back({name, Lower(name), id});
      CoTaskMemFree(name);
      CoTaskMemFree(id);
      item.Reset();
    }
  }
  {
    std::lock_guard<std::mutex> l(g_appsLock);
    g_apps.swap(apps);
  }
  PostMessageW(hwnd, WM_APP_APPS, 0, 0);
  CoUninitialize();
}

HWND g_hwnd = nullptr;
bool g_winHeld = false, g_winCombo = false;

constexpr ULONG_PTR kReplayMark = 0x554D4252;
bool g_winSent = false;
std::atomic<bool> g_switching{false}, g_eatAltUp{false};
WORD g_winVk = VK_LWIN;

void SendKey(WORD vk, WORD scan, bool up, bool extended) {
  INPUT in{};
  in.type = INPUT_KEYBOARD;
  in.ki.wVk = vk;
  in.ki.wScan = scan;
  in.ki.dwFlags = (up ? KEYEVENTF_KEYUP : 0) | (extended ? KEYEVENTF_EXTENDEDKEY : 0);
  in.ki.dwExtraInfo = kReplayMark;
  SendInput(1, &in, sizeof in);
}

LRESULT CALLBACK KeyboardHook(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION) {
    auto* k = (KBDLLHOOKSTRUCT*)lp;
    if (k->dwExtraInfo != kReplayMark) {
      bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
      const DWORD vk = k->vkCode;
      const bool alt = vk == VK_LMENU || vk == VK_RMENU || vk == VK_MENU;
      if (vk == VK_TAB && (k->flags & LLKHF_ALTDOWN) && !g_winHeld && GetAsyncKeyState(VK_CONTROL) >= 0) {
        if (down) {
          g_switching = true;
          g_eatAltUp = false;
          PostMessageW(g_hwnd, WM_APP_SWITCH, GetAsyncKeyState(VK_SHIFT) < 0 ? kSwitchPrev : kSwitchNext, 0);
        }
        return 1;
      }
      if (g_switching) {
        if (alt && !down) {
          g_switching = false;
          PostMessageW(g_hwnd, WM_APP_SWITCH, kSwitchCommit, vk);
          return 1;
        }
        int action = vk == VK_ESCAPE ? kSwitchCancel : vk == VK_RETURN ? kSwitchCommit : vk == VK_DELETE ? kSwitchClose
                   : vk == VK_LEFT ? kSwitchLeft : vk == VK_RIGHT ? kSwitchRight : vk == VK_UP ? kSwitchUp : vk == VK_DOWN ? kSwitchDown : 0;
        if (action) {
          if (down) {
            if (action == kSwitchCancel || action == kSwitchCommit) {
              g_switching = false;
              g_eatAltUp = true;
            }
            PostMessageW(g_hwnd, WM_APP_SWITCH, action, 0);
          }
          return 1;
        }
      }
      if (g_layoutPicking && !g_winHeld) {
        const int action = vk == VK_LEFT ? kLayLeft : vk == VK_RIGHT ? kLayRight : vk == VK_UP ? kLayUp : vk == VK_DOWN ? kLayDown
                         : vk == VK_RETURN ? kLayEnter : vk == VK_ESCAPE ? kLayEsc
                         : vk == VK_TAB ? (GetAsyncKeyState(VK_SHIFT) < 0 ? kLayLeft : kLayRight) : 0;
        if (action) {
          if (down) PostMessageW(g_hwnd, WM_APP_LAYOUT, action, 0);
          return 1;
        }
      }
      if (g_systemKeys && (vk == VK_VOLUME_MUTE || vk == VK_VOLUME_DOWN || vk == VK_VOLUME_UP)) {
        if (down) PostMessageW(g_hwnd, WM_APP_VOLUME, vk, 0);
        return 1;
      }
      if (alt && !down && g_eatAltUp.exchange(false)) {
        SwitcherReleaseAlt((WORD)vk);
        return 1;
      }
      bool win = k->vkCode == VK_LWIN || k->vkCode == VK_RWIN;
      if (win && down) {
        if (!g_winHeld) {
          g_winHeld = true;
          g_winCombo = g_winSent = false;
          g_winVk = (WORD)k->vkCode;
        }
        if (!g_winSent) return 1;
      } else if (win) {
        bool alone = g_winHeld && !g_winCombo;
        bool sent = g_winSent;
        g_winHeld = g_winCombo = g_winSent = false;
        if (alone) {
          PostMessageW(g_hwnd, WM_APP_WINUP, k->vkCode, 0);
          return 1;
        }
        if (!sent) return 1;
      } else if (g_winHeld && g_layoutKeys && (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN || vk == 'Z') &&
                 GetAsyncKeyState(VK_SHIFT) >= 0 && GetAsyncKeyState(VK_CONTROL) >= 0 && GetAsyncKeyState(VK_MENU) >= 0) {
        if (down) {
          g_winCombo = true;
          const int action = vk == VK_LEFT ? kLayWinLeft : vk == VK_RIGHT ? kLayWinRight : vk == VK_UP ? kLayWinUp : vk == VK_DOWN ? kLayWinDown : kLayWinZ;
          PostMessageW(g_hwnd, WM_APP_LAYOUT, action, 0);
        }
        return 1;
      } else if (g_winHeld && GetAsyncKeyState(VK_CONTROL) >= 0 && GetAsyncKeyState(VK_MENU) >= 0 &&
                 SystemOwnsWinKey(vk, GetAsyncKeyState(VK_SHIFT) < 0)) {
        if (down) {
          g_winCombo = true;
          PostMessageW(g_hwnd, WM_APP_WINKEY, vk, GetAsyncKeyState(VK_SHIFT) < 0);
        }
        return 1;
      } else if (down && g_winHeld && !g_winCombo) {
        g_winCombo = true;
        if (k->vkCode == 'L') {
          PostMessageW(g_hwnd, WM_APP_LOCK, 0, 0);
          return 1;
        }
        g_winSent = true;
        SendKey(g_winVk, (WORD)MapVirtualKeyW(g_winVk, MAPVK_VK_TO_VSC), false, true);
        SendKey((WORD)k->vkCode, (WORD)k->scanCode, false, (k->flags & LLKHF_EXTENDED) != 0);
        return 1;
      }
    }
  }
  return CallNextHookEx(nullptr, code, wp, lp);
}

}

void SwitcherHookDone() {
  g_switching = false;
  g_eatAltUp = true;
}

void SwitcherReleaseAlt(WORD altVk) {
  SendKey(0xE8, 0, false, false);
  SendKey(0xE8, 0, true, false);
  SendKey(altVk, (WORD)MapVirtualKeyW(altVk, MAPVK_VK_TO_VSC), true, altVk == VK_RMENU);
}

namespace {

constexpr UINT WM_APP_REHOOK = WM_APP + 40;
std::atomic<DWORD> g_hookThread{0};

LRESULT CALLBACK MouseHook(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION && wp == WM_MOUSEMOVE && g_layoutHover && !g_hoverPosted.exchange(true)) PostMessageW(g_hwnd, WM_APP_HOVER, 0, 0);
  return CallNextHookEx(nullptr, code, wp, lp);
}

void HookThread() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  MSG m;
  PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE);
  g_hookThread = GetCurrentThreadId();
  HHOOK h = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, GetModuleHandleW(nullptr), 0), mouse = nullptr;
  auto mouseHook = [&] {
    if (mouse) UnhookWindowsHookEx(mouse);
    mouse = g_layoutHover ? SetWindowsHookExW(WH_MOUSE_LL, MouseHook, GetModuleHandleW(nullptr), 0) : nullptr;
  };
  mouseHook();
  SetTimer(nullptr, 0, 5000, nullptr);
  while (GetMessageW(&m, nullptr, 0, 0) > 0) {
    if (m.message == WM_TIMER && (g_winHeld || g_switching)) continue;
    if (m.message != WM_APP_REHOOK && m.message != WM_TIMER) continue;
    mouseHook();
    if (h) UnhookWindowsHookEx(h);
    if (m.message == WM_APP_REHOOK) g_winHeld = g_winCombo = g_winSent = false;
    h = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHook, GetModuleHandleW(nullptr), 0);
  }
  if (h) UnhookWindowsHookEx(h);
  if (mouse) UnhookWindowsHookEx(mouse);
}

struct Launcher {
  HWND hwnd = nullptr;
  float scale = 1;
  int heightPx = 0;
  int anchorBottom = 0;
  bool visible = false;

  ComPtr<ID3D11Device> d3d;
  ComPtr<IDXGISwapChain1> swap;
  ComPtr<ID2D1Factory1> d2dFactory;
  ComPtr<ID2D1Device> d2dDevice;
  ComPtr<ID2D1DeviceContext> dc;
  ComPtr<ID2D1Bitmap1> target;
  ComPtr<IDCompositionDevice> dcomp;
  ComPtr<IDCompositionTarget> dcompTarget;
  ComPtr<IDCompositionVisual> visual;
  ComPtr<IDWriteFactory> dwrite;
  ComPtr<IWICImagingFactory> wic;
  ComPtr<IDWriteTextFormat> fInput, fName, fSub, fHeader, fFooter, fKey, fIcon, fIconSmall;
  ComPtr<ID2D1SolidColorBrush> brush;
  std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap>> icons;

  std::wstring query;
  size_t caret = 0;
  bool allSelected = false;
  std::vector<Item> items;
  int selected = 0;
  int hover = -1;
  uint32_t seq = 0;
  std::wstring filesQuery;
  std::vector<FileHit> files;
  std::wstring drives;

  bool CreateDevice();
  void ReleaseDevice();
  void ResizeTo(int h);
  void Rebuild();
  void Paint();
  void Show();
  void Hide();
  void Activate(int index, bool openFolder, bool asAdmin, bool copyPath);
  void ApplyTheme();
  ID2D1Bitmap* IconFor(const Item& it);
  float LayoutHeight() const;
  int ItemAt(float y) const;
} g;

bool Launcher::CreateDevice() {
  if (dc) return true;
  Gfx& gfx = BarGfx();
  if (!gfx.Ensure()) return false;
  d3d = gfx.d3d;
  d2dFactory = gfx.d2d;
  d2dDevice = gfx.device;
  dcomp = gfx.dcomp;
  RECT r;
  GetClientRect(hwnd, &r);
  DXGI_SWAP_CHAIN_DESC1 sd{};
  sd.Width = std::max<LONG>(r.right, 8);
  sd.Height = std::max<LONG>(r.bottom, 8);
  sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sd.SampleDesc.Count = 1;
  sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sd.BufferCount = 2;
  sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
  sd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
  if (FAILED(gfx.factory->CreateSwapChainForComposition(d3d.Get(), &sd, nullptr, &swap))) return false;
  if (FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc))) return false;
  dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush);
  dcomp->CreateTargetForHwnd(hwnd, TRUE, &dcompTarget);
  dcomp->CreateVisual(&visual);
  visual->SetContent(swap.Get());
  dcompTarget->SetRoot(visual.Get());
  dcomp->Commit();
  icons.clear();
  return true;
}

void Launcher::ReleaseDevice() {
  icons.clear();
  target.Reset();
  brush.Reset();
  dc.Reset();
  d2dDevice.Reset();
  d2dFactory.Reset();
  visual.Reset();
  dcompTarget.Reset();
  dcomp.Reset();
  swap.Reset();
  d3d.Reset();
}

void Launcher::ResizeTo(int h) {
  if (h == heightPx && target) return;
  heightPx = h;
  RECT wr;
  GetWindowRect(hwnd, &wr);
  int w = (int)std::lround(kWidth * scale);
  SetWindowPos(hwnd, nullptr, wr.left, anchorBottom ? anchorBottom - h : wr.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
  if (!swap) return;
  dc->SetTarget(nullptr);
  target.Reset();
  swap->ResizeBuffers(2, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
}

float Launcher::LayoutHeight() const {
  float h = kSearchH + 1 + 8;
  for (const Item& it : items) h += it.kind == Kind::Header ? kHeaderH : kRowH;
  if (items.empty()) h += kRowH;
  return h + 8 + kFooterH;
}

int Launcher::ItemAt(float y) const {
  float top = kSearchH + 1 + 8;
  for (int i = 0; i < (int)items.size(); ++i) {
    float h = items[i].kind == Kind::Header ? kHeaderH : kRowH;
    if (y >= top && y < top + h) return items[i].selectable() ? i : -1;
    top += h;
  }
  return -1;
}

std::wstring ParentForDisplay(const std::wstring& path) {
  size_t slash = path.find_last_of(L'\\');
  std::wstring parent = slash == std::wstring::npos ? path : path.substr(0, slash);
  std::wstring out;
  for (wchar_t c : parent) {
    if (c == L'\\') out += L"  \u203a  ";
    else out += c;
  }
  return out;
}

void Launcher::Rebuild() {
  std::wstring q = Lower(query);
  while (!q.empty() && q.back() == L' ') q.pop_back();
  while (!q.empty() && q.front() == L' ') q.erase(q.begin());
  items.clear();

  if (q.empty()) {
    std::vector<const Use*> recent;
    for (const Use& u : g_history) recent.push_back(&u);
    std::sort(recent.begin(), recent.end(), [](const Use* a, const Use* b) { return a->last > b->last; });
    if (recent.empty()) {
      items.push_back({Kind::Hint, L"Type to search every file, app and setting", L"", L""});
    } else {
      items.push_back({Kind::Header, L"RECENT", L"", L""});
      for (size_t i = 0; i < recent.size() && i < 6; ++i) {
        const Use* u = recent[i];
        Kind k = u->kind == L"app" ? Kind::App : u->kind == L"setting" ? Kind::Setting : u->kind == L"folder" ? Kind::Folder : Kind::File;
        std::wstring sub = k == Kind::App ? L"App" : k == Kind::Setting ? L"Settings" : ParentForDisplay(u->target);
        items.push_back({k, u->name, sub, u->target});
      }
    }
  } else {
    std::wstring value;
    if (Calculate(q, value)) {
      items.push_back({Kind::Header, L"CALCULATOR", L"", L""});
      items.push_back({Kind::Calc, value, query + L" =", value});
    }
    std::vector<Item> apps;
    {
      std::lock_guard<std::mutex> l(g_appsLock);
      for (const AppEntry& a : g_apps) {
        double s = MatchScore(a.lower, q);
        if (s < 0) continue;
        if (a.lower.find(L"uninstall") != std::wstring::npos) s -= 400;
        apps.push_back({Kind::App, a.name, L"App", a.id, s + Boost(a.id)});
      }
    }
    std::sort(apps.begin(), apps.end(), [](const Item& a, const Item& b) { return a.score > b.score; });
    if (apps.size() > kMaxApps) apps.resize(kMaxApps);

    std::vector<Item> sets;
    for (const Setting& st : kSettings) {
      double s = std::max(MatchScore(Lower(st.name), q), MatchScore(st.words, q) - 200);
      if (s >= 0) sets.push_back({Kind::Setting, st.name, L"Settings", st.uri, s + Boost(st.uri)});
    }
    std::sort(sets.begin(), sets.end(), [](const Item& a, const Item& b) { return a.score > b.score; });
    if (sets.size() > kMaxSettings) sets.resize(kMaxSettings);

    std::vector<Item> fl;
    for (const FileHit& f : files) {
      size_t slash = f.path.find_last_of(L'\\');
      std::wstring name = slash == std::wstring::npos ? f.path : f.path.substr(slash + 1);
      if (filesQuery != q && Lower(name).find(q) == std::wstring::npos) continue;
      fl.push_back({f.dir ? Kind::Folder : Kind::File, name, ParentForDisplay(f.path), f.path, f.score + Boost(f.path)});
    }
    std::stable_sort(fl.begin(), fl.end(), [](const Item& a, const Item& b) { return a.score > b.score; });
    if (fl.size() > kMaxFiles) fl.resize(kMaxFiles);

    if (!apps.empty()) { items.push_back({Kind::Header, L"APPS", L"", L""}); items.insert(items.end(), apps.begin(), apps.end()); }
    if (!fl.empty()) { items.push_back({Kind::Header, L"FILES", L"", L""}); items.insert(items.end(), fl.begin(), fl.end()); }
    if (!sets.empty()) { items.push_back({Kind::Header, L"SETTINGS", L"", L""}); items.insert(items.end(), sets.begin(), sets.end()); }
    if (items.empty()) items.push_back({Kind::Hint, L"No files, apps or settings match \u201c" + query + L"\u201d", L"", L""});
  }
  selected = -1;
  for (int i = 0; i < (int)items.size(); ++i) if (items[i].selectable()) { selected = i; break; }
  hover = -1;
}

ID2D1Bitmap* Launcher::IconFor(const Item& it) {
  if (it.kind == Kind::Setting || it.kind == Kind::Calc || !dc) return nullptr;
  std::wstring key, parse;
  if (it.kind == Kind::App) { key = L"app:" + it.target; parse = L"shell:AppsFolder\\" + it.target; }
  else if (it.kind == Kind::Folder) { key = L"folder"; parse = it.target; }
  else {
    size_t dot = it.target.find_last_of(L'.');
    std::wstring ext = dot == std::wstring::npos ? L"" : Lower(it.target.substr(dot));
    bool own = ext == L".exe" || ext == L".lnk" || ext == L".ico" || ext == L".url" || ext == L".appref-ms";
    key = own ? L"file:" + it.target : L"ext:" + ext;
    parse = it.target;
  }
  auto found = icons.find(key);
  if (found != icons.end()) return found->second.Get();
  ComPtr<ID2D1Bitmap> bmp;
  ComPtr<IShellItemImageFactory> factory;
  if (SUCCEEDED(SHCreateItemFromParsingName(parse.c_str(), nullptr, IID_PPV_ARGS(&factory)))) {
    int px = (int)std::lround(32 * scale);
    HBITMAP hb = nullptr;
    if (SUCCEEDED(factory->GetImage(SIZE{px, px}, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hb)) && hb) {
      ComPtr<IWICBitmap> wb;
      ComPtr<IWICFormatConverter> conv;
      if (SUCCEEDED(wic->CreateBitmapFromHBITMAP(hb, nullptr, WICBitmapUseAlpha, &wb)) &&
          SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
          SUCCEEDED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
      DeleteObject(hb);
    }
  }
  icons[key] = bmp;
  return bmp.Get();
}

void Launcher::Paint() {
  if (!visible || !CreateDevice()) return;
  int want = (int)std::lround(LayoutHeight() * scale);
  ResizeTo(want);
  if (!target) {
    ComPtr<IDXGISurface> surface;
    swap->GetBuffer(0, IID_PPV_ARGS(&surface));
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                         D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                                                         96 * scale, 96 * scale);
    dc->CreateBitmapFromDxgiSurface(surface.Get(), &bp, &target);
  }
  dc->SetTarget(target.Get());
  dc->SetDpi(96 * scale, 96 * scale);
  dc->BeginDraw();
  const float W = kWidth, H = LayoutHeight();
  bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x18181f) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    brush->SetColor(Rgba(0x14141a, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, W, H), brush.Get());
  }

  brush->SetColor(Rgba(0x8a8a98));
  dc->DrawTextW(L"\uE721", 1, fIcon.Get(), D2D1::RectF(22, 0, 46, kSearchH), brush.Get());
  const float textX = 56, textR = W - 76;
  ComPtr<IDWriteTextLayout> layout;
  std::wstring shown = query.empty() ? L"Search files, apps and settings" : query;
  dwrite->CreateTextLayout(shown.c_str(), (UINT32)shown.size(), fInput.Get(), 4000, kSearchH, &layout);
  float caretX = 0, cy = 0;
  DWRITE_HIT_TEST_METRICS hm{};
  if (!query.empty()) layout->HitTestTextPosition((UINT32)caret, FALSE, &caretX, &cy, &hm);
  float scroll = std::max(0.f, caretX - (textR - textX));
  dc->PushAxisAlignedClip(D2D1::RectF(textX, 0, textR, kSearchH), D2D1_ANTIALIAS_MODE_ALIASED);
  if (allSelected && !query.empty()) {
    DWRITE_TEXT_METRICS tm;
    layout->GetMetrics(&tm);
    brush->SetColor(Rgba(g_theme.accent, 0.35f));
    dc->FillRectangle(D2D1::RectF(textX - scroll, kSearchH / 2 - 14, textX - scroll + tm.width, kSearchH / 2 + 14), brush.Get());
  }
  brush->SetColor(query.empty() ? Rgba(0x6f6f7c) : Rgba(0xf4f4f8));
  dc->DrawTextLayout(D2D1::Point2F(textX - scroll, 0), layout.Get(), brush.Get());
  brush->SetColor(Rgba(g_theme.accent));
  dc->FillRectangle(D2D1::RectF(textX - scroll + caretX, kSearchH / 2 - 13, textX - scroll + caretX + 2, kSearchH / 2 + 13), brush.Get());
  dc->PopAxisAlignedClip();
  brush->SetColor(Rgba(0xffffff, 0.1f));
  dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(W - 60, kSearchH / 2 - 11, W - 22, kSearchH / 2 + 11), 6, 6), brush.Get(), 1);
  brush->SetColor(Rgba(0x8a8a98));
  dc->DrawTextW(L"Esc", 3, fKey.Get(), D2D1::RectF(W - 60, 0, W - 22, kSearchH), brush.Get());
  brush->SetColor(Rgba(0xffffff, 0.06f));
  dc->FillRectangle(D2D1::RectF(0, kSearchH, W, kSearchH + 1), brush.Get());

  float y = kSearchH + 1 + 8;
  for (int i = 0; i < (int)items.size(); ++i) {
    const Item& it = items[i];
    if (it.kind == Kind::Header) {
      brush->SetColor(Rgba(0x8a8a98));
      ComPtr<IDWriteTextLayout> hl;
      dwrite->CreateTextLayout(it.name.c_str(), (UINT32)it.name.size(), fHeader.Get(), W - 48, kHeaderH - 6, &hl);
      ComPtr<IDWriteTextLayout1> hl1;
      if (SUCCEEDED(hl.As(&hl1))) hl1->SetCharacterSpacing(0, 0.66f, 0, DWRITE_TEXT_RANGE{0, (UINT32)it.name.size()});
      dc->DrawTextLayout(D2D1::Point2F(24, y + 8), hl.Get(), brush.Get());
      y += kHeaderH;
      continue;
    }
    D2D1_RECT_F row = D2D1::RectF(10, y, W - 10, y + kRowH);
    if (it.kind == Kind::Hint) {
      brush->SetColor(Rgba(0x8a8a98));
      dc->DrawTextW(it.name.c_str(), (UINT32)it.name.size(), fSub.Get(), D2D1::RectF(24, y, W - 24, y + kRowH), brush.Get());
      y += kRowH;
      continue;
    }
    if (i == selected) {
      brush->SetColor(Rgba(0xffffff, 0.07f));
      dc->FillRoundedRectangle(D2D1::RoundedRect(row, 12, 12), brush.Get());
      brush->SetColor(Rgba(0xffffff, 0.06f));
      dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(row.left + .5f, row.top + .5f, row.right - .5f, row.bottom - .5f), 12, 12), brush.Get(), 1);
    }
    D2D1_RECT_F ic = D2D1::RectF(24, y + 8, 54, y + 38);
    if (it.kind == Kind::Setting || it.kind == Kind::Calc) {
      brush->SetColor(it.kind == Kind::Setting ? Rgba(0x55555f) : Rgba(0xffffff, 0.08f));
      dc->FillRoundedRectangle(D2D1::RoundedRect(ic, 9, 9), brush.Get());
      brush->SetColor(Rgba(0xf4f4f8));
      const wchar_t* glyph = it.kind == Kind::Setting ? L"\uE713" : L"\uE8EF";
      dc->DrawTextW(glyph, 1, fIconSmall.Get(), ic, brush.Get());
    } else if (ID2D1Bitmap* b = IconFor(it)) {
      dc->DrawBitmap(b, ic, 1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    } else {
      brush->SetColor(Rgba(g_theme.accent, 0.8f));
      dc->FillRoundedRectangle(D2D1::RoundedRect(ic, 9, 9), brush.Get());
    }
    float right = W - 24;
    if (i == selected) {
      const wchar_t* act = it.kind == Kind::Calc ? L"Copy  \u21b5" : L"Open  \u21b5";
      brush->SetColor(Rgba(0xa7a7b4));
      dc->DrawTextW(act, (UINT32)wcslen(act), fFooter.Get(), D2D1::RectF(W - 110, y, W - 24, y + kRowH), brush.Get());
      right = W - 112;
    }
    brush->SetColor(Rgba(0xf4f4f8));
    dc->DrawTextW(it.name.c_str(), (UINT32)it.name.size(), fName.Get(), D2D1::RectF(66, y + 5, right, y + 25), brush.Get());
    brush->SetColor(Rgba(0x8a8a98));
    dc->DrawTextW(it.sub.c_str(), (UINT32)it.sub.size(), fSub.Get(), D2D1::RectF(66, y + 24, right, y + 42), brush.Get());
    y += kRowH;
  }

  float fy = H - kFooterH;
  brush->SetColor(Rgba(0xffffff, 0.06f));
  dc->FillRectangle(D2D1::RectF(0, fy, W, fy + 1), brush.Get());
  brush->SetColor(Rgba(0x8a8a98));
  const wchar_t* keys = L"\u2191\u2193 move    \u21b5 open    Ctrl \u21b5 open folder    Ctrl C copy path";
  dc->DrawTextW(keys, (UINT32)wcslen(keys), fFooter.Get(), D2D1::RectF(20, fy, W - 200, fy + kFooterH), brush.Get());
  int state = g_indexState.load();
  std::wstring status = state == 2 ? L"File index not running" : L"Every file on " + drives;
  ComPtr<IDWriteTextLayout> sl;
  dwrite->CreateTextLayout(status.c_str(), (UINT32)status.size(), fFooter.Get(), 400, kFooterH, &sl);
  DWRITE_TEXT_METRICS sm;
  sl->GetMetrics(&sm);
  float sx = W - 20 - sm.widthIncludingTrailingWhitespace;
  dc->DrawTextLayout(D2D1::Point2F(sx, fy), sl.Get(), brush.Get());
  brush->SetColor(state == 2 ? Rgba(0xf0a35c) : Rgba(0x7ee2a8));
  dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sx - 10, fy + kFooterH / 2), 3.5f, 3.5f), brush.Get());

  HRESULT hr = dc->EndDraw();
  if (hr == D2DERR_RECREATE_TARGET) {
    ReleaseDevice();
    Gfx& gfx = BarGfx();
    if (gfx.d3d && gfx.d3d->GetDeviceRemovedReason() != S_OK) gfx.Reset();
    return;
  }
  swap->Present(1, 0);
  Drew();
}

void Launcher::ApplyTheme() {
  g_theme = LoadTheme();
  ApplyBackdrop(hwnd, true);
  if (visible) Paint();
}

bool g_perf = false;
double NowMs() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return 1000.0 * t.QuadPart / f.QuadPart;
}
void PerfLog(const wchar_t* what, double ms, bool cold) {
  if (!g_perf) return;
  std::wstring path = KnownFolder(FOLDERID_LocalAppData) + L"\\Umbra Shell\\perf.log";
  FILE* f = nullptr;
  if (_wfopen_s(&f, path.c_str(), L"a") || !f) return;
  fwprintf(f, L"%s %.1f ms%s\n", what, ms, cold ? L" (device created)" : L"");
  fclose(f);
}

void Launcher::Show() {
  double t0 = NowMs();
  bool cold = !dc;
  KillTimer(hwnd, kReleaseTimer);
  HWND fg = GetForegroundWindow();
  RECT anchor{};
  bool anchored = BarSearchAnchor(&anchor);
  HMONITOR mon = anchored ? MonitorFromRect(&anchor, MONITOR_DEFAULTTOPRIMARY) : MonitorFromWindow(fg ? fg : hwnd, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(mon, &mi);
  UINT dpiX = 96, dpiY = 96;
  using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
  if (HMODULE shcore = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
    if (auto fn = (GetDpiForMonitorFn)GetProcAddress(shcore, "GetDpiForMonitor")) fn(mon, 0, &dpiX, &dpiY);
  float newScale = dpiX / 96.f;
  if (newScale != scale) { scale = newScale; icons.clear(); }
  query.clear();
  caret = 0;
  allSelected = false;
  files.clear();
  filesQuery.clear();
  Rebuild();
  int w = (int)std::lround(kWidth * scale), h = (int)std::lround(LayoutHeight() * scale);
  int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2;
  int y = mi.rcWork.top + (int)((mi.rcWork.bottom - mi.rcWork.top) * 0.16);
  anchorBottom = 0;
  if (anchored) {
    anchorBottom = anchor.top - (int)std::lround(8 * scale);
    y = anchorBottom - h;
  }
  SetWindowPos(hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
  heightPx = 0;
  visible = true;
  ShowWindow(hwnd, SW_SHOW);
  SetForegroundWindow(hwnd);
  if (GetForegroundWindow() != hwnd) {
    INPUT alt[2] = {};
    alt[0].type = alt[1].type = INPUT_KEYBOARD;
    alt[0].ki.wVk = alt[1].ki.wVk = VK_MENU;
    alt[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &alt[0], sizeof(INPUT));
    SetForegroundWindow(hwnd);
    SendInput(1, &alt[1], sizeof(INPUT));
  }
  Paint();
  PerfLog(L"open", NowMs() - t0, cold);
  BarLauncherChanged();
}

void Launcher::Hide() {
  if (!visible) return;
  visible = false;
  KillTimer(hwnd, kSearchTimer);
  g_searchWaiting = false;
  g_openWhenReady = {};
  ShowWindow(hwnd, SW_HIDE);
  BarLauncherChanged();
  SetTimer(hwnd, kReleaseTimer, kReleaseAfterMs, nullptr);
  if (g_indexState == 1) {
    g_forget = true;
    SetEvent(g_queryEvent);
  }
}

void CopyText(HWND hwnd, const std::wstring& text) {
  if (!OpenClipboard(hwnd)) return;
  EmptyClipboard();
  size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
    memcpy(GlobalLock(h), text.c_str(), bytes);
    GlobalUnlock(h);
    if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
  }
  CloseClipboard();
}

void Launcher::Activate(int index, bool openFolder, bool asAdmin, bool copyPath) {
  if (index < 0 || index >= (int)items.size() || !items[index].selectable()) return;
  Item it = items[index];
  Hide();
  if (it.kind == Kind::Calc || copyPath) {
    CopyText(hwnd, it.kind == Kind::App ? it.name : it.target);
    return;
  }
  if (g_filesApp && (it.kind == Kind::Folder || (openFolder && it.kind == Kind::File))) {
    FilesOpen(it.target);
  } else if (openFolder && (it.kind == Kind::File || it.kind == Kind::Folder)) {
    if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(it.target.c_str())) {
      SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
      ILFree(pidl);
    }
  } else if (it.kind == Kind::App) {
    std::wstring t = L"shell:AppsFolder\\" + it.target;
    ShellExecuteW(nullptr, asAdmin ? L"runas" : nullptr, t.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  } else if (it.kind == Kind::Setting && it.target == L"umbra:settings") {
    SettingsOpen();
  } else if (it.kind == Kind::Setting && it.target.rfind(L"rundll32.exe:", 0) == 0) {
    ShellExecuteW(nullptr, nullptr, L"rundll32.exe", it.target.substr(13).c_str(), nullptr, SW_SHOWNORMAL);
  } else {
    std::wstring dir;
    if (it.kind == Kind::File) dir = it.target.substr(0, it.target.find_last_of(L'\\'));
    ShellExecuteW(nullptr, asAdmin ? L"runas" : nullptr, it.target.c_str(), nullptr, dir.empty() ? nullptr : dir.c_str(), SW_SHOWNORMAL);
  }
  Remember(it);
}

std::wstring FileQuery() {
  std::wstring q = g.query, sum;
  while (!q.empty() && q.back() == L' ') q.pop_back();
  while (!q.empty() && q.front() == L' ') q.erase(q.begin());
  return q.empty() || Calculate(Lower(q), sum) ? std::wstring() : q;
}

void SendFileSearch() {
  KillTimer(g.hwnd, kSearchTimer);
  g_searchWaiting = false;
  std::wstring q = FileQuery();
  if (q.empty()) return;
  std::lock_guard<std::mutex> l(g_queryLock);
  g_pendingQuery = q;
  g_pendingSeq = ++g.seq;
  SetEvent(g_queryEvent);
}

void QueryChanged() {
  g.allSelected = false;
  g_openWhenReady = {};
  g.Rebuild();
  g_searchWaiting = !FileQuery().empty();
  if (g_searchWaiting) SetTimer(g.hwnd, kSearchTimer, kSearchDelayMs, nullptr);
  else KillTimer(g.hwnd, kSearchTimer);
  g.Paint();
}

void MoveSelection(int dir) {
  if (g.items.empty()) return;
  int n = (int)g.items.size(), i = g.selected;
  for (int k = 0; k < n; ++k) {
    i = (i + dir + n) % n;
    if (g.items[i].selectable()) { g.selected = i; break; }
  }
  g.Paint();
}

bool IsWordChar(wchar_t c) { return iswalnum(c) || c == L'_'; }

void OnKey(WPARAM vk) {
  bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
  std::wstring& q = g.query;
  switch (vk) {
    case VK_ESCAPE: g.Hide(); return;
    case VK_RETURN:
      if (g_searchWaiting) {
        g_openWhenReady = {true, ctrl && !shift, ctrl && shift};
        SendFileSearch();
        return;
      }
      g.Activate(g.selected, ctrl && !shift, ctrl && shift, false);
      return;
    case VK_DOWN: MoveSelection(1); return;
    case VK_UP: MoveSelection(-1); return;
    case VK_LEFT:
      if (g.allSelected) { g.allSelected = false; g.caret = 0; }
      else if (g.caret > 0) { --g.caret; if (ctrl) while (g.caret > 0 && IsWordChar(q[g.caret - 1])) --g.caret; }
      g.Paint();
      return;
    case VK_RIGHT:
      if (g.allSelected) { g.allSelected = false; g.caret = q.size(); }
      else if (g.caret < q.size()) { ++g.caret; if (ctrl) while (g.caret < q.size() && IsWordChar(q[g.caret])) ++g.caret; }
      g.Paint();
      return;
    case VK_HOME: g.allSelected = false; g.caret = 0; g.Paint(); return;
    case VK_END: g.allSelected = false; g.caret = q.size(); g.Paint(); return;
    case VK_BACK:
      if (g.allSelected) { q.clear(); g.caret = 0; }
      else if (g.caret > 0) {
        size_t from = g.caret - 1;
        if (ctrl) { while (from > 0 && !IsWordChar(q[from])) --from; while (from > 0 && IsWordChar(q[from - 1])) --from; }
        q.erase(from, g.caret - from);
        g.caret = from;
      }
      QueryChanged();
      return;
    case VK_DELETE:
      if (g.allSelected) { q.clear(); g.caret = 0; }
      else if (g.caret < q.size()) q.erase(g.caret, 1);
      QueryChanged();
      return;
  }
  if (ctrl && vk == 'A') { g.allSelected = !q.empty(); g.Paint(); }
  else if (ctrl && vk == 'C') g.Activate(g.selected, false, false, true);
  else if (ctrl && vk == 'V' && OpenClipboard(g.hwnd)) {
    std::wstring text;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) { if (auto* p = (const wchar_t*)GlobalLock(h)) { text = p; GlobalUnlock(h); } }
    CloseClipboard();
    for (wchar_t& c : text) if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
    if (g.allSelected) { q.clear(); g.caret = 0; }
    q.insert(g.caret, text.substr(0, 512));
    g.caret += std::min<size_t>(text.size(), 512);
    QueryChanged();
  }
}

void OnChar(wchar_t c) {
  if (c < 32 || c == 127 || GetKeyState(VK_CONTROL) < 0) return;
  if (g.query.size() >= 512) return;
  if (g.allSelected) { g.query.clear(); g.caret = 0; }
  g.query.insert(g.caret, 1, c);
  ++g.caret;
  QueryChanged();
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_APP_WINUP:
      if (g.visible) g.Hide(); else g.Show();
      return 0;
    case WM_APP_UPDATE:
      SettingsRefresh();
      return 0;
    case WM_WTSSESSION_CHANGE:
      UpdateSession(wp);
      return 0;
    case WM_APP_SWITCH:
      SwitcherKey((int)wp, (WPARAM)lp);
      return 0;
    case WM_APP_LAYOUT:
      LayoutsKey((int)wp);
      return 0;
    case WM_APP_VOLUME:
      VolumeKey((int)wp);
      return 0;
    case WM_APP_HOVER:
      LayoutsPointerMoved();
      return 0;
    case WM_APP_WINKEY:
      SystemWinKey((DWORD)wp, lp != 0);
      return 0;
    case WM_APP_LOCK:
      LockWorkStation();
      return 0;
    case WM_APP_SHOW:
      if (!g.visible) g.Show();
      return 0;
    case WM_APP_FILES: {
      std::unique_ptr<FileAnswer> ans((FileAnswer*)lp);
      if (ans->seq == g.seq) {
        g.files = std::move(ans->hits);
        g.filesQuery = Lower(ans->query);
        if (g.visible) { int keep = g.selected; std::wstring keepTarget = keep >= 0 && keep < (int)g.items.size() ? g.items[keep].target : L"";
          g.Rebuild();
          for (int i = 0; i < (int)g.items.size(); ++i) if (!keepTarget.empty() && g.items[i].target == keepTarget) g.selected = i;
          if (g_openWhenReady.open) {
            OpenWhenReady o = g_openWhenReady;
            g_openWhenReady = {};
            g.Activate(g.selected, o.folder, o.admin, false);
            return 0;
          }
          g.Paint(); }
      }
      return 0;
    }
    case WM_APP_APPS:
      if (g.visible) { g.Rebuild(); g.Paint(); }
      return 0;
    case WM_APP_SETTINGS:
      SettingsOpen();
      return 0;
    case WM_APP_THEME:
      g.ApplyTheme();
      BarApplyTheme();
      SettingsApplyTheme();
      SwitcherApplyTheme();
      LayoutsApplyTheme();
      VolumeApplyTheme();
      return 0;
    case WM_APP_DREW:
      SetTimer(hwnd, kTrimTimer, 5000, nullptr);
      return 0;
    case WM_TIMER:
      if (wp == kTrimTimer) {
        KillTimer(hwnd, kTrimTimer);
        SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);
      }
      if (wp == kSearchTimer) SendFileSearch();
      if (wp == kReleaseTimer) {
        KillTimer(hwnd, kReleaseTimer);
        if (!g.visible) {
          g.ReleaseDevice();
          SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);
        }
      }
      return 0;
    case WM_ACTIVATE:
      if (LOWORD(wp) == WA_INACTIVE) g.Hide();
      return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
      OnKey(wp);
      return 0;
    case WM_CHAR:
      OnChar((wchar_t)wp);
      return 0;
    case WM_MOUSEMOVE: {
      int i = g.ItemAt(GET_Y_LPARAM(lp) / g.scale);
      if (i >= 0 && i != g.selected) { g.selected = i; g.Paint(); }
      return 0;
    }
    case WM_LBUTTONUP: {
      int i = g.ItemAt(GET_Y_LPARAM(lp) / g.scale);
      if (i >= 0) g.Activate(i, GetKeyState(VK_CONTROL) < 0, false, false);
      return 0;
    }
    case WM_DPICHANGED:
      g.scale = HIWORD(wp) / 96.f;
      g.icons.clear();
      g.Paint();
      return 0;
    case WM_DESTROY:
      LayoutsSync(ShellSettings{});
      BarShutdown();
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

std::wstring FixedDrives() {
  std::wstring list;
  std::vector<wchar_t> letters;
  DWORD mask = GetLogicalDrives();
  for (int i = 0; i < 26; ++i) {
    wchar_t root[] = {(wchar_t)(L'A' + i), L':', L'\\', 0};
    if (!(mask & (1u << i)) || GetDriveTypeW(root) != DRIVE_FIXED) continue;
    wchar_t fs[32] = {};
    if (GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, fs, 32) && wcscmp(fs, L"NTFS") == 0) letters.push_back(root[0]);
  }
  for (size_t i = 0; i < letters.size(); ++i) {
    if (i) list += i + 1 == letters.size() ? L" and " : L", ";
    list += letters[i];
    list += L":";
  }
  return list;
}

bool CreateFonts() {
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)g.dwrite.GetAddressOf()))) return false;
  auto make = [](const wchar_t* family, DWRITE_FONT_WEIGHT w, float size, ComPtr<IDWriteTextFormat>& out, bool center = false) {
    g.dwrite->CreateTextFormat(family, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &out);
    out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (center) out->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    g.dwrite->CreateEllipsisTrimmingSign(out.Get(), &sign);
    out->SetTrimming(&trim, sign.Get());
  };
  make(L"Segoe UI Variable Display", DWRITE_FONT_WEIGHT_LIGHT, 22, g.fInput);
  g.fInput->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 14, g.fName);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 12, g.fSub);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_SEMI_BOLD, 11, g.fHeader);
  g.fHeader->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 11.5f, g.fFooter, true);
  g.fFooter->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 11, g.fKey, true);
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 16, g.fIcon, true);
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 15, g.fIconSmall, true);
  return true;
}

LONG WINAPI OnCrash(EXCEPTION_POINTERS*) {
  BarRestoreTaskbar();
  LayoutsRestoreSnap();
  if (g_noExplorer) ExplorerStart();
  return EXCEPTION_CONTINUE_SEARCH;
}

}

void ShellQuit() { PostMessageW(g_hwnd, WM_CLOSE, 0, 0); }

void HookRefresh() {
  if (DWORD t = g_hookThread) PostThreadMessageW(t, WM_APP_REHOOK, 0, 0);
}
HWND ShellWindow() { return g_hwnd; }

void LauncherToggle() {
  if (g.visible) g.Hide(); else g.Show();
}
bool LauncherVisible() { return g.visible; }

void LauncherStartOpened() {
  if (DWORD t = g_hookThread) PostThreadMessageW(t, WM_APP_REHOOK, 0, 0);
  INPUT esc[2] = {};
  esc[0].type = esc[1].type = INPUT_KEYBOARD;
  esc[0].ki.wVk = esc[1].ki.wVk = VK_ESCAPE;
  esc[1].ki.dwFlags = KEYEVENTF_KEYUP;
  SendInput(2, esc, sizeof(INPUT));
  if (!g.visible) PostMessageW(g.hwnd, WM_APP_SHOW, 0, 0);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (int code = 0; SetupCommand(cmd, &code)) return code;
  if (wcsstr(cmd, L"--files")) return FilesMain(cmd);
  if (const wchar_t* m = wcsstr(cmd, L"--media ")) {
    m += 8;
    const int c = !wcsncmp(m, L"next", 4) ? APPCOMMAND_MEDIA_NEXTTRACK : !wcsncmp(m, L"previous", 8) ? APPCOMMAND_MEDIA_PREVIOUSTRACK
                : !wcsncmp(m, L"stop", 4) ? APPCOMMAND_MEDIA_STOP : APPCOMMAND_MEDIA_PLAY_PAUSE;
    return MediaCommand(c) ? 0 : 1;
  }
  if (const wchar_t* after = wcsstr(cmd, L"--after ")) {
    if (HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, wcstoul(after + 8, nullptr, 10))) {
      WaitForSingleObject(old, 15000);
      CloseHandle(old);
    }
    cmd = (PWSTR)L"";
  }
  HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\UmbraShell");
  bool already = GetLastError() == ERROR_ALREADY_EXISTS;
  bool restore = wcsstr(cmd, L"--restore-taskbar") != nullptr, settings = wcsstr(cmd, L"--settings") != nullptr;
  if (already || restore || wcsstr(cmd, L"--quit")) {
    HWND other = FindWindowW(kClass, nullptr);
    UINT ask = restore || wcsstr(cmd, L"--quit") ? WM_CLOSE : settings ? WM_APP_SETTINGS : WM_APP_SHOW;
    if (other) PostMessageW(other, ask, 0, 0);
    else if (restore && !already) BarRestoreSavedTaskbar();
    return 0;
  }
  StartupMark(L"main");
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g.wic))) || !CreateFonts()) return 1;
  LoadHistory();
  g.drives = FixedDrives();
  wchar_t perf[8];
  g_perf = GetEnvironmentVariableW(L"UMBRA_SHELL_PERF", perf, 8) > 0;

  WNDCLASSEXW wc{sizeof wc};
  wc.lpfnWndProc = WndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpszClassName = kClass;
  RegisterClassExW(&wc);
  g.hwnd = g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP, kClass, L"Umbra Launcher",
                                    WS_POPUP, 0, 0, (int)kWidth, 400, nullptr, nullptr, inst, nullptr);
  if (!g.hwnd) return 1;
  g_launcherHwnd = g.hwnd;
  StartupMark(L"launcher window");
  g.ApplyTheme();
  SetUnhandledExceptionFilter(OnCrash);
  StartupMark(L"theme");
  if (!BarCreate(inst)) StartupMark(L"no bar", true);
  LayoutsSync(LoadShellSettings());
  SystemSync(LoadShellSettings());

  g_queryEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  std::thread(IndexWorker, g.hwnd).detach();
  std::thread(LoadApps, g.hwnd).detach();
  std::thread(WatchTheme, g.hwnd).detach();
  std::thread(HookThread).detach();
  if (settings) PostMessageW(g.hwnd, WM_APP_SETTINGS, 0, 0);
  UpdateStart();

  MSG m;
  while (GetMessageW(&m, nullptr, 0, 0) > 0) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
  CloseHandle(single);
  return 0;
}
