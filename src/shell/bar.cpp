#include "shell.h"
#include <functional>
#include <powrprof.h>
#pragma comment(lib, "powrprof.lib")
#include <appmodel.h>
#include <initguid.h>
#include <propkey.h>

namespace {

constexpr wchar_t kBarClass[] = L"UmbraBar";
constexpr wchar_t kPeekClass[] = L"UmbraBarWindows";
constexpr wchar_t kExtraClass[] = L"UmbraBarDisplay";
constexpr UINT WM_BAR_APPBAR = WM_APP + 20, WM_BAR_REFRESH = WM_APP + 21, WM_BAR_SETTINGS = WM_APP + 22;
constexpr UINT WM_BAR_EXPLORER = WM_APP + 23;
constexpr UINT_PTR kTrayHideTimer = 1, kAutoHideTimer = 3, kSlideTimer = 4, kTrayWaitTimer = 5;
constexpr UINT kAutoHideDelayMs = 450, kSlideMs = 140;

constexpr float kBarH = 52, kMargin = 10, kGapAbove = 8, kBtn = 40, kStep = 42, kIcon = 24;
constexpr float kSearchW = kBtn;
constexpr int kHitNone = -1, kHitLauncher = -2, kHitTray = -3, kHitSearch = -4, kHitMore = -5;
constexpr int kHitModules = -10;
constexpr bool IsModuleHit(int hit) { return hit < kHitModules; }
constexpr int ModuleOf(int hit) { return kHitModules - hit; }
constexpr float kPeekPad = 8, kItemW = 232, kItemH = 176, kTitleH = 34;

struct Pin {
  std::wstring launch, aumid, exe, name;
};

struct Group {
  std::wstring aumid, exe;
  std::wstring launch;
  std::wstring name;
  bool pinned = false, attention = false, iconTried = false;
  std::vector<HWND> windows;
  ComPtr<ID2D1Bitmap> icon;
  D2D1_RECT_F ink = D2D1::RectF(0, 0, 1, 1);
  float x = 0;
  std::wstring Key() const { return aumid.empty() ? L"exe:" + exe : L"id:" + Lower(aumid); }
};

struct WinInfo {
  std::wstring aumid, exe;
};

struct Bar {
  HINSTANCE inst = nullptr;
  HWND hwnd = nullptr;
  bool enabled = true, floating = true;
  bool allDisplays = false;
  std::wstring autoHideSetting;
  bool autoHide = false, revealed = true, fullscreen = false;
  HWND edge = nullptr;
  RECT shownRect{};
  int slideFrom = 0, slideTo = 0;
  DWORD slideStart = 0;
  float scale = 1;
  float mainScale = 1;
  Gfx gfx;
  Surface surface;
  ComPtr<ID2D1SolidColorBrush> brush;
  ComPtr<IDWriteTextFormat> fGlyph, fLetter;
  ComPtr<ID2D1StrokeStyle> roundCaps;
  ComPtr<ID2D1Bitmap> logo;
  std::vector<Pin> pins;
  std::vector<Group> groups;
  std::vector<std::wstring> order;
  std::unordered_map<HWND, WinInfo> info;
  std::unordered_map<HWND, bool> flashing;
  std::unordered_map<std::wstring, std::wstring> names;
  std::wstring signature;
  int hover = kHitNone, pressed = kHitNone;
  int drag = -1;
  bool dragging = false, refreshAfterDrag = false;
  int scroll = 0;
  float dragX = 0, dragGrab = 0, downX = 0;
  bool tracking = false, refreshPending = false;
  UINT shellHookMsg = 0, taskbarCreatedMsg = 0;
  HWINEVENTHOOK hooks[3] = {};
  HWND tray = nullptr;
  DWORD trayPid = 0;
  HWINEVENTHOOK trayHook = nullptr;
  HANDLE explorerProc = nullptr, explorerWait = nullptr;
  int trayWaits = 0;
  bool trayHidden = false, trayRevealed = false;
  UINT trayPrevState = ABS_ALWAYSONTOP;
} b;

struct Extra {
  HWND hwnd = nullptr;
  HMONITOR mon = nullptr;
  RECT rect{}, reserved{};
  float scale = 1;
  int styled = -1;
  bool fullscreen = false;
  Surface surface;
};
std::vector<std::unique_ptr<Extra>> g_extras;
int g_on = -1;
bool g_secondaryHidden = false;

Surface& OnSurface() { return g_on < 0 ? b.surface : g_extras[g_on]->surface; }
HWND OnHwnd() { return g_on < 0 ? b.hwnd : g_extras[g_on]->hwnd; }
void On(int i) {
  g_on = i >= 0 && i < (int)g_extras.size() ? i : -1;
  b.scale = g_on < 0 ? b.mainScale : g_extras[g_on]->scale;
}
int BarIndex(HWND h) {
  for (size_t i = 0; i < g_extras.size(); ++i)
    if (g_extras[i]->hwnd == h) return (int)i;
  return -1;
}

struct Peek {
  HWND hwnd = nullptr;
  Surface surface;
  ComPtr<ID2D1SolidColorBrush> brush;
  ComPtr<IDWriteTextFormat> fTitle, fGlyph;
  std::vector<HWND> wins;
  std::vector<HTHUMBNAIL> thumbs;
  ComPtr<ID2D1Bitmap> icon;
  float itemW = kItemW;
  int hover = -1;
  bool hoverClose = false;
} pk;

constexpr UINT_PTR kTipTimer = 2;
constexpr UINT kTipDelayMs = 450;
constexpr float kMenuW = 236, kMenuPad = 6, kMenuRow = 36, kMenuSep = 9, kMenuHead = 30;

struct Tip {
  HWND hwnd = nullptr;
  Surface surface;
  ComPtr<ID2D1SolidColorBrush> brush;
  ComPtr<IDWriteTextFormat> font;
  std::wstring text;
  int hit = kHitNone;
} tp;

struct MenuItem {
  enum Kind { Item, Separator, Header } kind = Item;
  int id = 0;
  wchar_t glyph = 0;
  std::wstring text;
  ComPtr<ID2D1Bitmap> icon;
};

struct Menu {
  HWND hwnd = nullptr;
  Surface surface;
  ComPtr<ID2D1SolidColorBrush> brush;
  ComPtr<IDWriteTextFormat> fText, fGlyph, fHeader;
  std::vector<MenuItem> items;
  std::function<void(int)> done;
  int hover = -1, hit = kHitNone;
  bool open = false;
} mn;

wchar_t g_markPath[MAX_PATH];

void LoadSettings() {
  ShellSettings s = LoadShellSettings();
  b.enabled = s.bar;
  b.floating = s.floating;
  b.autoHideSetting = s.autoHide;
  b.allDisplays = s.allDisplays;
}

void WatchSettings(HWND bar) {
  HANDLE ch = FindFirstChangeNotificationW(ShellDataDir().c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
  if (ch == INVALID_HANDLE_VALUE) return;
  const std::wstring file = ShellDataDir() + L"\\settings.json";
  auto stamp = [&] {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &d);
    return ((ULONGLONG)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime) ^ d.nFileSizeLow;
  };
  ULONGLONG seen = stamp();
  while (WaitForSingleObject(ch, INFINITE) == WAIT_OBJECT_0) {
    Sleep(150);
    if (!IsWindow(bar)) break;
    const ULONGLONG now = stamp();
    if (now != seen) {
      seen = now;
      PostMessageW(bar, WM_BAR_SETTINGS, 0, 0);
    }
    if (!FindNextChangeNotification(ch)) break;
  }
  FindCloseChangeNotification(ch);
}

void SaveSettings() {
  ShellSettings s = LoadShellSettings();
  s.floating = b.floating;
  s.autoHide = b.autoHide ? L"on" : L"off";
  SaveShellSettings(s);
}

std::wstring ProcessPath(DWORD pid) {
  HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!p) return {};
  wchar_t path[MAX_PATH * 2];
  DWORD n = MAX_PATH * 2;
  std::wstring out = QueryFullProcessImageNameW(p, 0, path, &n) ? Lower(path) : L"";
  CloseHandle(p);
  return out;
}

std::wstring ProcessAumid(DWORD pid) {
  HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!p) return {};
  wchar_t id[APPLICATION_USER_MODEL_ID_MAX_LENGTH];
  UINT32 n = APPLICATION_USER_MODEL_ID_MAX_LENGTH;
  std::wstring out = GetApplicationUserModelId(p, &n, id) == ERROR_SUCCESS ? id : L"";
  CloseHandle(p);
  return out;
}

std::wstring StoreString(IPropertyStore* ps, REFPROPERTYKEY key) {
  std::wstring out;
  PROPVARIANT v;
  PropVariantInit(&v);
  if (SUCCEEDED(ps->GetValue(key, &v)) && v.vt == VT_LPWSTR && v.pwszVal) out = v.pwszVal;
  PropVariantClear(&v);
  return out;
}

std::wstring WindowAumid(HWND h) {
  ComPtr<IPropertyStore> ps;
  return SUCCEEDED(SHGetPropertyStoreForWindow(h, IID_PPV_ARGS(&ps))) ? StoreString(ps.Get(), PKEY_AppUserModel_ID) : L"";
}

bool EndsWithText(const std::wstring& s, const wchar_t* tail) {
  size_t n = wcslen(tail);
  return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

WinInfo Info(HWND h) {
  auto found = b.info.find(h);
  if (found != b.info.end()) return found->second;
  WinInfo wi;
  DWORD pid = 0;
  GetWindowThreadProcessId(h, &pid);
  wi.exe = ProcessPath(pid);
  wi.aumid = WindowAumid(h);
  bool frame = wi.exe.size() >= 24 && wi.exe.compare(wi.exe.size() - 24, 24, L"applicationframehost.exe") == 0;
  if (frame) {
    if (HWND core = FindWindowExW(h, nullptr, L"Windows.UI.Core.CoreWindow", nullptr)) {
      DWORD cpid = 0;
      GetWindowThreadProcessId(core, &cpid);
      if (wi.aumid.empty()) wi.aumid = ProcessAumid(cpid);
      wi.exe = ProcessPath(cpid);
      frame = false;
    }
  } else if (wi.aumid.empty()) {
    wi.aumid = ProcessAumid(pid);
    if (wi.aumid.empty() && EndsWithText(wi.exe, L"\\windows\\explorer.exe")) wi.aumid = L"Microsoft.Windows.Explorer";
    wchar_t cls[16];
    if (wi.aumid.empty() && GetClassNameW(h, cls, 16) && !wcscmp(cls, L"UmbraFiles")) wi.aumid = kFilesAumid;
  }
  if (!frame || !wi.aumid.empty()) b.info[h] = wi;
  return wi;
}

bool Matches(const std::wstring& aumid, const std::wstring& exe, const WinInfo& w) {
  if (!aumid.empty() && !w.aumid.empty()) return _wcsicmp(aumid.c_str(), w.aumid.c_str()) == 0;
  return !exe.empty() && exe == w.exe;
}

std::wstring FileDescription(const std::wstring& exe) {
  DWORD dummy = 0, size = GetFileVersionInfoSizeW(exe.c_str(), &dummy);
  if (!size) return {};
  std::vector<char> data(size);
  if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data())) return {};
  struct Lang { WORD lang, cp; }* langs = nullptr;
  UINT len = 0;
  if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&langs, &len) || len < sizeof(Lang)) return {};
  wchar_t key[64];
  swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", langs[0].lang, langs[0].cp);
  wchar_t* text = nullptr;
  return VerQueryValueW(data.data(), key, (void**)&text, &len) && text && len > 1 ? text : L"";
}

std::wstring AppName(const std::wstring& aumid, const std::wstring& exe, HWND h) {
  std::wstring key = aumid.empty() ? exe : aumid;
  auto found = b.names.find(key);
  if (found != b.names.end()) return found->second;
  std::wstring name;
  if (!aumid.empty()) {
    ComPtr<IShellItem> si;
    PWSTR n = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName((L"shell:AppsFolder\\" + aumid).c_str(), nullptr, IID_PPV_ARGS(&si))) &&
        SUCCEEDED(si->GetDisplayName(SIGDN_NORMALDISPLAY, &n))) {
      name = n;
      CoTaskMemFree(n);
    }
  }
  if (name.empty() && !exe.empty()) name = FileDescription(exe);
  if (name.empty() && h) {
    wchar_t t[256] = {};
    GetWindowTextW(h, t, 256);
    name = t;
  }
  b.names[key] = name;
  return name;
}

std::wstring PinsPath() { return ShellDataDir() + L"\\pins.txt"; }
bool IsShortcutPath(const std::wstring& p) { return p.size() > 4 && _wcsicmp(p.c_str() + p.size() - 4, L".lnk") == 0; }

bool AppsFolderHas(const std::wstring& aumid) {
  static std::unordered_map<std::wstring, bool> known;
  auto it = known.find(aumid);
  if (it != known.end()) return it->second;
  ComPtr<IShellItem> item;
  bool has = SUCCEEDED(SHCreateItemFromParsingName((L"shell:AppsFolder\\" + aumid).c_str(), nullptr, IID_PPV_ARGS(&item)));
  known[aumid] = has;
  return has;
}

struct StartShortcut {
  std::wstring path, name, target, aumid;
};

void CollectShortcuts(const std::wstring& dir, std::vector<StartShortcut>& out, int depth = 0) {
  WIN32_FIND_DATAW fd;
  HANDLE f = FindFirstFileW((dir + L"\\*").c_str(), &fd);
  if (f == INVALID_HANDLE_VALUE) return;
  do {
    std::wstring name = fd.cFileName, path = dir + L"\\" + name;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (name != L"." && name != L".." && depth < 4) CollectShortcuts(path, out, depth + 1);
      continue;
    }
    if (!IsShortcutPath(path)) continue;
    StartShortcut s{path, name.substr(0, name.size() - 4), L"", L""};
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && SUCCEEDED(link.As(&file)) &&
        SUCCEEDED(file->Load(path.c_str(), STGM_READ))) {
      wchar_t target[MAX_PATH * 2] = {};
      if (SUCCEEDED(link->GetPath(target, MAX_PATH * 2, nullptr, SLGP_RAWPATH)) && *target) {
        wchar_t expanded[MAX_PATH * 2] = {};
        ExpandEnvironmentStringsW(target, expanded, MAX_PATH * 2);
        s.target = Lower(expanded);
      }
      ComPtr<IPropertyStore> ps;
      if (SUCCEEDED(link.As(&ps))) s.aumid = Lower(StoreString(ps.Get(), PKEY_AppUserModel_ID));
    }
    out.push_back(std::move(s));
  } while (FindNextFileW(f, &fd));
  FindClose(f);
}

std::vector<std::wstring> Words(const std::wstring& s) {
  std::vector<std::wstring> out;
  std::wstring w;
  for (wchar_t c : Lower(s) + L" ") {
    if (iswalnum(c)) { w += c; continue; }
    if (w.size() >= 3) out.push_back(w);
    w.clear();
  }
  return out;
}

std::wstring ShortcutFor(const std::wstring& aumid, const std::wstring& exe, std::wstring* name) {
  static std::unordered_map<std::wstring, std::pair<std::wstring, std::wstring>> known;
  const std::wstring key = Lower(aumid) + L"|" + exe;
  if (auto it = known.find(key); it != known.end()) {
    *name = it->second.second;
    return it->second.first;
  }
  std::vector<StartShortcut> all;
  CollectShortcuts(KnownFolder(FOLDERID_Programs), all);
  CollectShortcuts(KnownFolder(FOLDERID_CommonPrograms), all);
  const StartShortcut* best = nullptr;
  for (const StartShortcut& s : all)
    if ((!s.aumid.empty() && s.aumid == Lower(aumid)) || (!s.target.empty() && s.target == exe)) { best = &s; break; }
  if (!best) {
    std::vector<std::wstring> ours = Words(aumid);
    for (const std::wstring& w : Words(exe.substr(exe.find_last_of(L'\\') + 1))) ours.push_back(w);
    int bestScore = 0, candidates = 0;
    const StartShortcut* only = nullptr;
    for (const StartShortcut& s : all) {
      size_t slash = s.target.find_last_of(L'\\');
      if (slash == std::wstring::npos) continue;
      std::wstring root = s.target.substr(0, slash + 1);
      if (std::count(root.begin(), root.end(), L'\\') < 3 || root.rfind(L"c:\\windows\\", 0) == 0) continue;
      if (exe.rfind(root, 0) != 0) continue;
      ++candidates;
      only = &s;
      int score = 0;
      for (const std::wstring& w : Words(s.name))
        if (std::find(ours.begin(), ours.end(), w) != ours.end()) ++score;
      if (score > bestScore) { bestScore = score; best = &s; }
    }
    if (!best && candidates == 1) best = only;
  }
  auto& entry = known[key];
  if (best) entry = {best->path, best->name};
  *name = entry.second;
  return entry.first;
}

Pin ResolvePin(const std::wstring& launch) {
  Pin p{launch, L"", L"", L""};
  const std::wstring apps = L"shell:AppsFolder\\";
  if (_wcsnicmp(launch.c_str(), apps.c_str(), apps.size()) == 0) {
    p.aumid = launch.substr(apps.size());
  } else if (launch.size() > 4 && _wcsicmp(launch.c_str() + launch.size() - 4, L".lnk") == 0) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && SUCCEEDED(link.As(&file)) &&
        SUCCEEDED(file->Load(launch.c_str(), STGM_READ))) {
      wchar_t target[MAX_PATH * 2] = {};
      if (SUCCEEDED(link->GetPath(target, MAX_PATH * 2, nullptr, 0)) && *target) p.exe = Lower(target);
      ComPtr<IPropertyStore> ps;
      if (SUCCEEDED(link.As(&ps))) p.aumid = StoreString(ps.Get(), PKEY_AppUserModel_ID);
    }
    size_t slash = launch.find_last_of(L'\\');
    p.name = launch.substr(slash + 1, launch.size() - slash - 5);
  } else {
    p.exe = Lower(launch);
  }
  if (p.name.empty()) p.name = AppName(p.aumid, p.exe, nullptr);
  return p;
}

void SavePins() {
  std::wstring text;
  for (const Pin& p : b.pins) {
    bool idFromLaunch = _wcsnicmp(p.launch.c_str(), L"shell:AppsFolder\\", 17) == 0;
    text += p.launch + (!p.aumid.empty() && !idFromLaunch ? L"\t" + p.aumid : L"") + L"\n";
  }
  WriteUtf8File(PinsPath(), text);
}

void LoadPins() {
  std::wstring text = ReadUtf8File(PinsPath());
  std::vector<std::wstring> lines;
  if (GetFileAttributesW(PinsPath().c_str()) == INVALID_FILE_ATTRIBUTES) {
    std::wstring dir = KnownFolder(FOLDERID_RoamingAppData) + L"\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar";
    std::vector<std::pair<FILETIME, std::wstring>> found;
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileW((dir + L"\\*.lnk").c_str(), &fd);
    if (f != INVALID_HANDLE_VALUE) {
      do found.push_back({fd.ftCreationTime, dir + L"\\" + fd.cFileName});
      while (FindNextFileW(f, &fd));
      FindClose(f);
    }
    std::sort(found.begin(), found.end(), [](auto& a, auto& c) { return CompareFileTime(&a.first, &c.first) < 0; });
    for (auto& [t, path] : found) lines.push_back(path);
  } else {
    for (size_t at = 0; at < text.size();) {
      size_t nl = text.find(L'\n', at);
      std::wstring line = text.substr(at, nl == std::wstring::npos ? std::wstring::npos : nl - at);
      at = nl == std::wstring::npos ? text.size() : nl + 1;
      while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) line.pop_back();
      if (!line.empty()) lines.push_back(line);
    }
  }
  b.pins.clear();
  wchar_t self[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  for (const std::wstring& l : lines) {
    size_t tab = l.find(L'\t');
    Pin p = ResolvePin(l.substr(0, tab));
    if (tab != std::wstring::npos && p.aumid.empty()) p.aumid = l.substr(tab + 1);
    if (p.aumid.empty() && p.exe == Lower(self)) p.aumid = kFilesAumid;
    if (!_wcsicmp(p.aumid.c_str(), kFilesAumid)) p.name = L"Umbra Files";
    b.pins.push_back(std::move(p));
  }
  SavePins();
}

bool Eligible(HWND h) {
  if (!IsWindowVisible(h)) return false;
  LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
  if (!(ex & WS_EX_APPWINDOW)) {
    if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return false;
    if (GetWindow(h, GW_OWNER)) return false;
    if (!GetWindowTextLengthW(h)) return false;
  }
  int cloaked = 0;
  if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) return false;
  wchar_t cls[64] = {};
  GetClassNameW(h, cls, 64);
  if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd"))
    return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(h, &pid);
  return pid != GetCurrentProcessId() || !wcscmp(cls, L"UmbraShellSettings");
}

void Paint();
void TipHide();

bool ScrollToFront();

void Refresh() {
  b.refreshPending = false;
  std::vector<HWND> wins;
  EnumWindows([](HWND h, LPARAM lp) -> BOOL {
    if (Eligible(h)) ((std::vector<HWND>*)lp)->push_back(h);
    return TRUE;
  }, (LPARAM)&wins);
  for (auto it = b.info.begin(); it != b.info.end();) it = IsWindow(it->first) ? std::next(it) : b.info.erase(it);
  for (auto it = b.flashing.begin(); it != b.flashing.end();) it = IsWindow(it->first) ? std::next(it) : b.flashing.erase(it);

  std::vector<Group> next;
  for (const Pin& p : b.pins) {
    Group g;
    g.aumid = p.aumid;
    g.exe = p.exe;
    g.launch = p.launch;
    g.name = p.name;
    g.pinned = true;
    next.push_back(std::move(g));
  }
  size_t pinned = next.size();
  for (HWND h : wins) {
    WinInfo wi = Info(h);
    size_t gi = next.size();
    for (size_t i = 0; i < next.size(); ++i)
      if (Matches(next[i].aumid, next[i].exe, wi)) { gi = i; break; }
    if (gi == next.size()) {
      Group g;
      g.aumid = wi.aumid;
      g.exe = wi.exe;
      g.launch = wi.aumid.empty() ? wi.exe : L"shell:AppsFolder\\" + wi.aumid;
      g.name = AppName(wi.aumid, wi.exe, h);
      if (!wi.aumid.empty() && !AppsFolderHas(wi.aumid)) {
        std::wstring name, lnk = ShortcutFor(wi.aumid, wi.exe, &name);
        g.launch = lnk.empty() ? wi.exe : lnk;
        if (!name.empty()) g.name = name;
      }
      next.push_back(std::move(g));
    }
    next[gi].windows.push_back(h);
    if (b.flashing.count(h)) next[gi].attention = true;
  }
  (void)pinned;
  std::vector<std::wstring> keys;
  for (const Group& g : next) keys.push_back(g.Key());
  for (const std::wstring& k : keys)
    if (std::find(b.order.begin(), b.order.end(), k) == b.order.end()) b.order.push_back(k);
  b.order.erase(std::remove_if(b.order.begin(), b.order.end(), [&](const std::wstring& k) { return std::find(keys.begin(), keys.end(), k) == keys.end(); }), b.order.end());
  std::stable_sort(next.begin(), next.end(), [](const Group& x, const Group& y) {
    return std::find(b.order.begin(), b.order.end(), x.Key()) < std::find(b.order.begin(), b.order.end(), y.Key());
  });
  std::wstring sig;
  for (Group& g : next) {
    for (const Group& old : b.groups)
      if (old.Key() == g.Key()) { g.icon = old.icon; g.ink = old.ink; g.iconTried = old.iconTried; break; }
    sig += g.Key() + L"|" + std::to_wstring(g.windows.size()) + (g.attention ? L"!" : L"") + L";";
    for (HWND h : g.windows) sig += std::to_wstring((uintptr_t)h) + L",";
  }
  b.groups = std::move(next);
  bool moved = ScrollToFront();
  if (sig != b.signature) {
    b.signature = sig;
    TipHide();
    Paint();
  } else if (moved) {
    Paint();
  }
}

void QueueRefresh() {
  if (b.refreshPending || !b.hwnd) return;
  b.refreshPending = true;
  PostMessageW(b.hwnd, WM_BAR_REFRESH, 0, 0);
}

}

std::vector<HWND> BarSwitchList() {
  std::vector<HWND> out;
  EnumWindows([](HWND h, LPARAM l) -> BOOL {
    if (Eligible(h)) ((std::vector<HWND>*)l)->push_back(h);
    return TRUE;
  }, (LPARAM)&out);
  return out;
}

ComPtr<ID2D1Bitmap> BarWindowIcon(HWND h) {
  for (const Group& g : b.groups)
    if (std::find(g.windows.begin(), g.windows.end(), h) != g.windows.end()) return g.icon;
  return nullptr;
}

namespace {

void Activate(HWND h) {
  if (IsIconic(h)) ShowWindowAsync(h, SW_RESTORE);
  SetForegroundWindow(h);
  b.flashing.erase(h);
}

void Launch(const Group& g) {
  if (!_wcsicmp(g.aumid.c_str(), kFilesAumid)) { FilesOpen(L""); return; }
  if (!g.launch.empty()) ShellExecuteW(nullptr, nullptr, g.launch.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool IsSecondaryTaskbar(HWND h) {
  wchar_t cls[32] = {};
  return GetClassNameW(h, cls, 32) && !wcscmp(cls, L"Shell_SecondaryTrayWnd");
}

void HideSecondaryTaskbars(bool hide) {
  if (hide == g_secondaryHidden) return;
  g_secondaryHidden = hide;
  EnumWindows([](HWND h, LPARAM hide) -> BOOL {
    if (IsSecondaryTaskbar(h)) ShowWindowAsync(h, hide ? SW_HIDE : SW_SHOWNA);
    return TRUE;
  }, hide);
}

void CALLBACK OnTrayShown(HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG, DWORD, DWORD) {
  if (h == b.tray && obj == OBJID_WINDOW && b.trayHidden && !b.trayRevealed) ShowWindow(b.tray, SW_HIDE);
  if (obj == OBJID_WINDOW && g_secondaryHidden && h != b.tray && IsSecondaryTaskbar(h)) ShowWindow(h, SW_HIDE);
  if (h == b.tray) TrayKeepFirst();
}

void CALLBACK ExplorerEnded(PVOID bar, BOOLEAN) { PostMessageW((HWND)bar, WM_BAR_EXPLORER, 0, 0); }

void UnwatchExplorer() {
  if (b.explorerWait) UnregisterWaitEx(b.explorerWait, INVALID_HANDLE_VALUE);
  if (b.explorerProc) CloseHandle(b.explorerProc);
  b.explorerWait = b.explorerProc = nullptr;
}

void WatchExplorer() {
  UnwatchExplorer();
  b.explorerProc = OpenProcess(SYNCHRONIZE, FALSE, b.trayPid);
  if (b.explorerProc && !RegisterWaitForSingleObject(&b.explorerWait, b.explorerProc, ExplorerEnded, b.hwnd, INFINITE, WT_EXECUTEONLYONCE))
    b.explorerWait = nullptr;
}

void HideTaskbar() {
  b.tray = ExplorerTray();
  if (!b.tray) return;
  g_noExplorer = false;
  g_secondaryHidden = false;
  GetWindowThreadProcessId(b.tray, &b.trayPid);
  WatchExplorer();
  APPBARDATA abd{sizeof abd};
  abd.hWnd = b.tray;
  std::wstring saved = ReadUtf8File(g_markPath);
  if (!saved.empty()) {
    b.trayPrevState = (UINT)_wtoi(saved.c_str());
  } else {
    b.trayPrevState = (UINT)SHAppBarMessage(ABM_GETSTATE, &abd);
    WriteUtf8File(g_markPath, std::to_wstring(b.trayPrevState));
  }
  b.trayHidden = true;
  if (b.trayHook) UnhookWinEvent(b.trayHook);
  b.trayHook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, OnTrayShown, b.trayPid, 0, WINEVENT_OUTOFCONTEXT);
  ShowWindowAsync(b.tray, SW_HIDE);
  if (!(SHAppBarMessage(ABM_GETSTATE, &abd) & ABS_AUTOHIDE)) {
    std::thread([tray = b.tray, state = ABS_AUTOHIDE | (b.trayPrevState & ABS_ALWAYSONTOP), bar = b.hwnd] {
      APPBARDATA a{sizeof a};
      a.hWnd = tray;
      a.lParam = state;
      SHAppBarMessage(ABM_SETSTATE, &a);
      PostMessageW(bar, WM_BAR_APPBAR, ABN_POSCHANGED, 0);
    }).detach();
  }
}

void RevealTray() {
  if (!b.tray || !IsWindow(b.tray)) return;
  b.trayRevealed = true;
  ShowWindow(b.tray, SW_SHOWNA);
  INPUT in[4] = {};
  for (INPUT& i : in) i.type = INPUT_KEYBOARD;
  in[0].ki.wVk = VK_LWIN;
  in[0].ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
  in[1].ki.wVk = 'B';
  in[2].ki.wVk = 'B';
  in[2].ki.dwFlags = KEYEVENTF_KEYUP;
  in[3].ki.wVk = VK_LWIN;
  in[3].ki.dwFlags = KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP;
  SendInput(4, in, sizeof(INPUT));
  ShowWindow(b.hwnd, SW_HIDE);
}

void HideRevealedTray() {
  KillTimer(b.hwnd, kTrayHideTimer);
  if (!b.trayRevealed) return;
  b.trayRevealed = false;
  if (b.trayHidden && b.tray) ShowWindow(b.tray, SW_HIDE);
  ShowWindow(b.hwnd, SW_SHOWNA);
  Paint();
}

void PlaceEdge();
void PlaceTrayWindow();
bool Floating() { return b.floating && !b.autoHide; }

void PlaceExtras();

void Place() {
  b.mainScale = GetDpiForWindow(b.hwnd) / 96.f;
  On(-1);
  HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(mon, &mi);
  const bool floating = Floating();
  int H = (int)std::lround(kBarH * b.scale), m = floating ? (int)std::lround(kMargin * b.scale) : 0;
  int reserve = b.autoHide ? 0 : H + m + (floating ? (int)std::lround(kGapAbove * b.scale) : 0);
  APPBARDATA abd{sizeof abd};
  abd.hWnd = b.hwnd;
  abd.uEdge = ABE_BOTTOM;
  abd.rc = mi.rcMonitor;
  abd.rc.top = abd.rc.bottom - reserve;
  SHAppBarMessage(ABM_QUERYPOS, &abd);
  abd.rc.top = abd.rc.bottom - reserve;
  SHAppBarMessage(ABM_SETPOS, &abd);
  b.shownRect = {mi.rcMonitor.left + m, mi.rcMonitor.bottom - m - H, mi.rcMonitor.right - m, mi.rcMonitor.bottom - m};
  const RECT& r = b.shownRect;
  if (b.autoHide && !b.revealed) {
    ShowWindow(b.hwnd, SW_HIDE);
    SetWindowPos(b.hwnd, HWND_TOPMOST, r.left, mi.rcMonitor.bottom + 2, r.right - r.left, H, SWP_NOACTIVATE);
  } else {
    SetWindowPos(b.hwnd, HWND_TOPMOST, r.left, r.top, r.right - r.left, H, SWP_NOACTIVATE | (b.trayRevealed ? SWP_NOZORDER : SWP_SHOWWINDOW));
  }
  PlaceEdge();
  PlaceExtras();
  Paint();
  PlaceTrayWindow();
}

bool DisplaysTest() {
  static const bool on = [] { wchar_t v[4] = {}; return GetEnvironmentVariableW(L"UMBRA_BAR_DISPLAYS_TEST", v, 4) && v[0] == L'1'; }();
  return on;
}

void PlaceExtra(Extra& e) {
  MONITORINFO mi{sizeof mi};
  if (!GetMonitorInfoW(e.mon, &mi)) return;
  e.scale = GetDpiForWindow(e.hwnd) / 96.f;
  const bool floating = Floating();
  if (e.styled != (int)floating) {
    ApplyBackdrop(e.hwnd, floating);
    e.styled = floating;
  }
  const int H = (int)std::lround(kBarH * e.scale), m = floating ? (int)std::lround(kMargin * e.scale) : 0;
  const int reserve = H + m + (floating ? (int)std::lround(kGapAbove * e.scale) : 0);
  RECT want = mi.rcMonitor;
  want.top = want.bottom - reserve;
  const bool test = DisplaysTest() && e.mon == MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  if (test) {
    mi.rcMonitor.bottom -= reserve + m;
    e.reserved = want;
  }
  if (!EqualRect(&want, &e.reserved)) {
    e.reserved = want;
    APPBARDATA abd{sizeof abd};
    abd.hWnd = e.hwnd;
    abd.uEdge = ABE_BOTTOM;
    abd.rc = want;
    SHAppBarMessage(ABM_QUERYPOS, &abd);
    abd.rc.top = abd.rc.bottom - reserve;
    SHAppBarMessage(ABM_SETPOS, &abd);
  }
  e.rect = {mi.rcMonitor.left + m, mi.rcMonitor.bottom - m - H, mi.rcMonitor.right - m, mi.rcMonitor.bottom - m};
  SetWindowPos(e.hwnd, e.fullscreen ? HWND_BOTTOM : HWND_TOPMOST, e.rect.left, e.rect.top, e.rect.right - e.rect.left, H,
               SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void DropExtra(size_t i) {
  Extra& e = *g_extras[i];
  APPBARDATA abd{sizeof abd};
  abd.hWnd = e.hwnd;
  SHAppBarMessage(ABM_REMOVE, &abd);
  e.surface.Reset();
  DestroyWindow(e.hwnd);
  g_extras.erase(g_extras.begin() + i);
}

void PlaceExtras() {
  On(-1);
  std::vector<HMONITOR> mons;
  if (b.allDisplays && !b.autoHide && b.hwnd)
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM l) -> BOOL {
      if (m != MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY) || DisplaysTest()) ((std::vector<HMONITOR>*)l)->push_back(m);
      return TRUE;
    }, (LPARAM)&mons);
  for (size_t i = g_extras.size(); i-- > 0;)
    if (std::find(mons.begin(), mons.end(), g_extras[i]->mon) == mons.end()) DropExtra(i);
  for (HMONITOR m : mons) {
    auto it = std::find_if(g_extras.begin(), g_extras.end(), [&](const std::unique_ptr<Extra>& e) { return e->mon == m; });
    if (it == g_extras.end()) {
      MONITORINFO mi{sizeof mi};
      if (!GetMonitorInfoW(m, &mi)) continue;
      auto e = std::make_unique<Extra>();
      e->mon = m;
      e->hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP, kExtraClass, L"Umbra Bar",
                                WS_POPUP, mi.rcMonitor.left, mi.rcMonitor.bottom - 60, 200, 52, nullptr, nullptr, b.inst, nullptr);
      if (!e->hwnd) continue;
      e->surface.hwnd = e->hwnd;
      APPBARDATA abd{sizeof abd};
      abd.hWnd = e->hwnd;
      abd.uCallbackMessage = WM_BAR_APPBAR;
      SHAppBarMessage(ABM_NEW, &abd);
      g_extras.push_back(std::move(e));
      it = g_extras.end() - 1;
    }
    PlaceExtra(**it);
  }
  HideSecondaryTaskbars(!g_extras.empty());
}

void PlaceEdge() {
  if (!b.edge) return;
  if (!(b.autoHide && !b.revealed && !b.fullscreen)) {
    ShowWindow(b.edge, SW_HIDE);
    return;
  }
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
  SetWindowPos(b.edge, HWND_TOPMOST, mi.rcMonitor.left, mi.rcMonitor.bottom - 2, mi.rcMonitor.right - mi.rcMonitor.left, 2,
               SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void SlideTo(bool up) {
  RECT now;
  GetWindowRect(b.hwnd, &now);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
  b.slideFrom = IsWindowVisible(b.hwnd) ? now.top : mi.rcMonitor.bottom + 2;
  b.slideTo = up ? b.shownRect.top : mi.rcMonitor.bottom + 2;
  b.slideStart = GetTickCount();
  if (up && !IsWindowVisible(b.hwnd)) {
    SetWindowPos(b.hwnd, HWND_TOPMOST, b.shownRect.left, b.slideFrom, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    Paint();
  }
  SetTimer(b.hwnd, kSlideTimer, 15, nullptr);
}

void SlideStep() {
  float t = std::min(1.f, (GetTickCount() - b.slideStart) / (float)kSlideMs);
  float e = 1 - (1 - t) * (1 - t) * (1 - t);
  int y = b.slideFrom + (int)std::lround((b.slideTo - b.slideFrom) * e);
  SetWindowPos(b.hwnd, nullptr, b.shownRect.left, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
  if (t < 1) return;
  KillTimer(b.hwnd, kSlideTimer);
  if (!b.revealed) ShowWindow(b.hwnd, SW_HIDE);
  PlaceEdge();
}

void Reveal() {
  KillTimer(b.hwnd, kAutoHideTimer);
  if (!b.autoHide || b.revealed) return;
  b.revealed = true;
  PlaceEdge();
  SlideTo(true);
}

bool PointerOverBar() {
  POINT p;
  GetCursorPos(&p);
  RECT r = b.shownRect;
  r.bottom += (LONG)std::lround(kMargin * b.scale);
  return PtInRect(&r, p) != 0;
}

bool PopupOpen();

void MaybeAutoHide() {
  if (b.autoHide && b.revealed) SetTimer(b.hwnd, kAutoHideTimer, kAutoHideDelayMs, nullptr);
}

void AutoHideNow() {
  KillTimer(b.hwnd, kAutoHideTimer);
  if (!b.autoHide || !b.revealed) return;
  if (PointerOverBar() || PopupOpen() || LauncherVisible() || b.trayRevealed || b.drag >= 0) return;
  b.revealed = false;
  SlideTo(false);
}

LRESULT CALLBACK EdgeProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (msg == WM_MOUSEMOVE) { Reveal(); return 0; }
  if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void SetAutoHide(bool on) {
  b.autoHide = on;
  b.revealed = true;
  SaveSettings();
  ApplyBackdrop(b.hwnd, Floating());
  Place();
  MaybeAutoHide();
}

void RegisterAppBar() {
  APPBARDATA abd{sizeof abd};
  abd.hWnd = b.hwnd;
  SHAppBarMessage(ABM_REMOVE, &abd);
  abd.uCallbackMessage = WM_BAR_APPBAR;
  SHAppBarMessage(ABM_NEW, &abd);
  for (const auto& e : g_extras) {
    APPBARDATA x{sizeof x};
    x.hWnd = e->hwnd;
    SHAppBarMessage(ABM_REMOVE, &x);
    x.uCallbackMessage = WM_BAR_APPBAR;
    SHAppBarMessage(ABM_NEW, &x);
    e->reserved = {};
  }
}

void Place();
void MaybeAutoHide();

void ExplorerGone() {
  KillTimer(b.hwnd, kTrayWaitTimer);
  UnwatchExplorer();
  if (b.trayHook) UnhookWinEvent(b.trayHook);
  b.trayHook = nullptr;
  b.tray = nullptr;
  b.trayRevealed = false;
  g_noExplorer = true;
  SystemSync(LoadShellSettings());
  if (!TrayActive()) TrayStart(b.hwnd);
  RegisterAppBar();
  Place();
  MaybeAutoHide();
}

void TrayAppeared() {
  KillTimer(b.hwnd, kTrayWaitTimer);
  HideTaskbar();
  StartupMark(L"bar: Explorer's taskbar came up and was hidden", true);
  TrayStart(b.hwnd);
  if (Switch(b.autoHideSetting) < 0) b.autoHide = (b.trayPrevState & ABS_AUTOHIDE) != 0;
  RegisterAppBar();
  Place();
  MaybeAutoHide();
  SystemSync(LoadShellSettings());
  ExplorerMaybeExit(5000);
}

D2D1_COLOR_F Hsl(float h, float s, float l) {
  auto f = [&](float n) {
    float k = std::fmod(n + h / 30.f, 12.f), a = s * std::min(l, 1 - l);
    return l - a * std::max(-1.f, std::min({k - 3, 9 - k, 1.f}));
  };
  return D2D1::ColorF(f(0), f(8), f(4), 1);
}

void LetterTile(ID2D1DeviceContext* dc, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r, const std::wstring& name) {
  int h = 0;
  for (wchar_t c : name) h = (h * 31 + c) % 360;
  br->SetColor(Hsl((float)h, 0.62f, 0.5f));
  dc->FillRoundedRectangle(D2D1::RoundedRect(r, 7, 7), br);
  wchar_t letter[2] = {name.empty() ? L'?' : (wchar_t)towupper(name[0]), 0};
  br->SetColor(D2D1::ColorF(1, 1, 1, 1));
  dc->DrawTextW(letter, 1, b.fLetter.Get(), r, br);
}

std::wstring IconCachePath(const Group& g, int px) {
  static const std::wstring dir = [] {
    std::wstring d = ShellDataDir() + L"\\icons";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
  }();
  std::wstring file = IsShortcutPath(g.launch) ? g.launch : g.exe;
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  if (!file.empty()) GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &fa);
  std::wstring key = g.Key() + L"|" + std::to_wstring(px) + L"|" + std::to_wstring(fa.ftLastWriteTime.dwHighDateTime) + L"." +
                     std::to_wstring(fa.ftLastWriteTime.dwLowDateTime);
  uint64_t h = 1469598103934665603ull;
  for (wchar_t c : Lower(key)) h = (h ^ c) * 1099511628211ull;
  wchar_t name[32];
  swprintf_s(name, L"\\%016llx.png", (unsigned long long)h);
  return dir + name;
}

void LoadGroupIcon(Group& g, ID2D1DeviceContext* dc) {
  g.iconTried = true;
  int px = (int)std::lround(32 * b.scale);
  IWICImagingFactory* wic = b.gfx.wic.Get();
  if (!_wcsicmp(g.aumid.c_str(), kFilesAumid)) {
    ComPtr<IWICBitmap> wb;
    if (HICON ic = (HICON)LoadImageW(b.inst, MAKEINTRESOURCEW(kIconFiles), IMAGE_ICON, px, px, 0)) {
      wic->CreateBitmapFromHICON(ic, &wb);
      DestroyIcon(ic);
    }
    if (wb) { g.icon = BitmapFromWic(dc, wic, wb.Get()); g.ink = IconInk(wic, wb.Get()); return; }
  }
  const std::wstring cache = IconCachePath(g, px);
  if (ComPtr<IWICBitmapSource> png = LoadPng(wic, cache)) {
    g.icon = BitmapFromWic(dc, wic, png.Get());
    g.ink = IconInk(wic, png.Get());
    if (g.icon) return;
  }
  ComPtr<IWICBitmap> wb;
  if (!g.aumid.empty() && AppsFolderHas(g.aumid)) wb = ShellIconBitmap(wic, L"shell:AppsFolder\\" + g.aumid, px);
  if (!wb && IsShortcutPath(g.launch)) wb = ShellIconBitmap(wic, g.launch, px);
  if (!wb && !g.exe.empty()) wb = ShellIconBitmap(wic, g.exe, px);
  if (wb) {
    g.icon = BitmapFromWic(dc, wic, wb.Get());
    g.ink = IconInk(wic, wb.Get());
    if (g.icon) SavePng(wic, wb.Get(), cache);
    return;
  }
  if (!g.icon && !g.windows.empty()) {
    DWORD_PTR icon = 0;
    SendMessageTimeoutW(g.windows[0], WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 100, &icon);
    if (!icon) icon = (DWORD_PTR)GetClassLongPtrW(g.windows[0], GCLP_HICON);
    g.icon = BitmapFromIcon(dc, b.gfx.wic.Get(), (HICON)icon);
  }
}

void DeviceLost() {
  b.surface.Reset();
  for (const auto& e : g_extras) e->surface.Reset();
  pk.surface.Reset();
  b.brush.Reset();
  pk.brush.Reset();
  b.logo.Reset();
  b.roundCaps.Reset();
  pk.icon.Reset();
  tp.surface.Reset();
  tp.brush.Reset();
  mn.surface.Reset();
  mn.brush.Reset();
  for (Group& g : b.groups) { g.icon.Reset(); g.iconTried = false; }
  b.gfx.Reset();
}

HWND ForegroundRoot() {
  HWND fg = GetForegroundWindow();
  return fg ? GetAncestor(fg, GA_ROOTOWNER) : nullptr;
}

struct ModulePlace {
  int id;
  float x, w;
};
struct Layout {
  float W = 0, H = 0, launcher = 0, search = 0, tray = 0, more = -1;
  size_t first = 0, shown = 0;
  std::vector<ModulePlace> modules;
};
Layout LayoutBar() {
  Layout l;
  const Surface& sf = OnSurface();
  l.W = sf.w ? sf.w / b.scale : 0;
  l.H = sf.h ? sf.h / b.scale : kBarH;
  if (!l.W) {
    RECT rc;
    GetClientRect(OnHwnd(), &rc);
    l.W = rc.right / b.scale;
  }
  l.tray = l.W - 8 - kBtn;
  float right = l.tray - 2;
  std::vector<ModuleSlot> slots = ModulesSlots();
  for (auto it = slots.rbegin(); it != slots.rend(); ++it) {
    right -= it->w;
    l.modules.insert(l.modules.begin(), {it->id, right, it->w});
    right -= 2;
  }
  const float modulesW = slots.empty() ? 0 : l.tray - 4 - right;
  const float lead = kStep + kSearchW + 20;
  const float room = l.W - 2 * (8 + kStep + modulesW);
  size_t fit = (size_t)std::max(0.f, std::floor((room - lead) / kStep));
  static const size_t testFit = [] { wchar_t v[8] = {}; return GetEnvironmentVariableW(L"UMBRA_BAR_FIT", v, 8) ? (size_t)_wtoi(v) : 0; }();
  if (testFit) fit = std::min(fit, testFit);
  const size_t n = b.groups.size();
  const bool overflow = n > fit && fit >= 2;
  l.shown = overflow ? fit - 1 : std::min(fit, n);
  b.scroll = overflow ? std::clamp(b.scroll, 0, (int)(n - l.shown)) : 0;
  l.first = (size_t)b.scroll;
  float total = lead + (overflow ? fit : l.shown) * kStep - 2;
  l.launcher = std::max(8.f, (l.W - total) / 2);
  l.search = l.launcher + kStep;
  float x = l.search + kSearchW + 20;
  for (size_t i = 0; i < n; ++i) b.groups[i].x = i >= l.first && i < l.first + l.shown ? x + (i - l.first) * kStep : -1;
  if (overflow) l.more = x + l.shown * kStep;
  return l;
}

bool ScrollToFront() {
  if (b.drag >= 0) return false;
  HWND fg = ForegroundRoot();
  const Layout l = LayoutBar();
  if (l.more < 0 || !fg) return false;
  for (size_t i = 0; i < b.groups.size(); ++i) {
    const std::vector<HWND>& w = b.groups[i].windows;
    if (std::find(w.begin(), w.end(), fg) == w.end()) continue;
    if (i >= l.first && i < l.first + l.shown) return false;
    b.scroll = i < l.first ? (int)i : (int)(i - l.shown + 1);
    return true;
  }
  return false;
}

void PaintOne() {
  if (!OnHwnd() || !IsWindowVisible(OnHwnd())) return;
  ID2D1DeviceContext* dc = OnSurface().Begin(b.gfx, b.scale);
  if (!dc) return;
  if (!b.brush) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &b.brush);
  ID2D1SolidColorBrush* br = b.brush.Get();
  const Layout l = LayoutBar();
  const float W = l.W, H = l.H;
  bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x18181f) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    br->SetColor(Rgba(0x14141a, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, W, H), br);
  }
  auto button = [&](float x, bool hot, bool on) {
    if (!hot && !on) return;
    br->SetColor(Rgba(0xffffff, on ? 0.08f : 0.06f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, 6, x + kBtn, H - 6), 10, 10), br);
  };

  float x = l.launcher;
  button(x, b.hover == kHitLauncher, false);
  if (!b.logo) {
    int px = (int)std::lround(56 * b.scale);
    if (HICON ic = (HICON)LoadImageW(b.inst, MAKEINTRESOURCEW(kIconStart), IMAGE_ICON, px, px, 0)) {
      b.logo = BitmapFromIcon(dc, b.gfx.wic.Get(), ic);
      DestroyIcon(ic);
    }
  }
  if (b.logo) dc->DrawBitmap(b.logo.Get(), D2D1::RectF(x + 6, H / 2 - 14, x + 34, H / 2 + 14), 1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);

  button(l.search, b.hover == kHitSearch, LauncherVisible());
  {
    const float cx = l.search + kBtn / 2, cy = H / 2;
    br->SetColor(LauncherVisible() ? Rgba(g_theme.accent) : Rgba(0xe4e4ea));
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 2.4f, cy - 2.4f), 7.5f, 7.5f), br, 2.2f);
    if (!b.roundCaps)
      b.gfx.d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0, &b.roundCaps);
    dc->DrawLine(D2D1::Point2F(cx + 2.9f, cy + 2.9f), D2D1::Point2F(cx + 9.8f, cy + 9.8f), br, 2.4f, b.roundCaps.Get());
  }

  br->SetColor(Rgba(0xffffff, 0.08f));
  x = l.search + kSearchW + 9;
  dc->FillRectangle(D2D1::RectF(x, H / 2 - 11, x + 1, H / 2 + 11), br);

  HWND fg = ForegroundRoot();
  const size_t last = l.first + l.shown;
  const bool dragShown = b.dragging && b.drag >= (int)l.first && b.drag < (int)last;
  for (size_t n = l.first; n < last; ++n) {
    size_t i = dragShown ? (n < (size_t)b.drag ? n : n + 1 < last ? n + 1 : (size_t)b.drag) : n;
    Group& g = b.groups[i];
    x = g.x;
    const bool dragged = dragShown && (int)i == b.drag;
    if (dragged) x = std::clamp(b.dragX - b.dragGrab, b.groups[l.first].x, b.groups[last - 1].x);
    button(x, b.hover == (int)i || dragged, dragged);
    D2D1_RECT_F ic = D2D1::RectF(x + 8, 12, x + 8 + kIcon, 12 + kIcon);
    if (!g.iconTried) LoadGroupIcon(g, dc);
    if (g.icon) DrawIconInk(dc, g.icon.Get(), g.ink, ic);
    else LetterTile(dc, br, ic, g.name);
    if (!g.windows.empty()) {
      bool front = std::find(g.windows.begin(), g.windows.end(), fg) != g.windows.end();
      float w = front || g.attention ? 16.f : 5.f;
      br->SetColor(g.attention ? Rgba(0xf0a35c) : front ? Rgba(g_theme.accent) : Rgba(0xffffff, 0.35f));
      dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + kBtn / 2 - w / 2, 40, x + kBtn / 2 + w / 2, 43), 1.5f, 1.5f), br);
    }
  }

  if (l.more >= 0) {
    button(l.more, b.hover == kHitMore, mn.open && mn.hit == kHitMore);
    std::wstring t = L"+" + std::to_wstring(b.groups.size() - l.shown);
    br->SetColor(Rgba(0xc9c9d3));
    dc->DrawTextW(t.c_str(), (UINT32)t.size(), b.fLetter.Get(), D2D1::RectF(l.more, 0, l.more + kBtn, H), br);
  }

  button(l.tray, b.hover == kHitTray, b.trayRevealed || TrayPanelOpen());
  br->SetColor(Rgba(0xc9c9d3));
  dc->DrawTextW(L"\uE70E", 1, b.fGlyph.Get(), D2D1::RectF(l.tray, 0, l.tray + kBtn, H), br);
  for (const ModulePlace& mp : l.modules)
    ModulePaint(mp.id, dc, br, D2D1::RectF(mp.x, 6, mp.x + mp.w, H - 6), b.hover == kHitModules - mp.id);
  if (!OnSurface().End()) DeviceLost();
}

void Paint() {
  if (g_extras.empty()) {
    PaintOne();
    return;
  }
  const int was = g_on, hover = b.hover;
  const bool dragging = b.dragging;
  for (int i = -1; i < (int)g_extras.size(); ++i) {
    On(i);
    b.hover = i == was ? hover : kHitNone;
    b.dragging = i == was && dragging;
    PaintOne();
  }
  b.hover = hover;
  b.dragging = dragging;
  On(was);
  LayoutBar();
}

void PlaceTrayWindow() {
  const Layout l = LayoutBar();
  const RECT& r = b.shownRect;
  TrayPlace(r, RECT{r.left + (LONG)std::lround(l.tray * b.scale), r.top, r.left + (LONG)std::lround((l.tray + kBtn) * b.scale), r.bottom});
}

int HitTest(float x) {
  const Layout l = LayoutBar();
  if (x >= l.launcher && x < l.launcher + kBtn) return kHitLauncher;
  if (x >= l.search && x < l.search + kSearchW) return kHitSearch;
  if (x >= l.tray && x < l.tray + kBtn) return kHitTray;
  for (const ModulePlace& mp : l.modules)
    if (x >= mp.x && x < mp.x + mp.w) return kHitModules - mp.id;
  if (l.more >= 0 && x >= l.more && x < l.more + kBtn) return kHitMore;
  for (size_t i = l.first; i < l.first + l.shown; ++i)
    if (x >= b.groups[i].x && x < b.groups[i].x + kBtn) return (int)i;
  return kHitNone;
}

float HitLeft(int hit, const Layout& l) {
  if (hit == kHitLauncher) return l.launcher;
  if (hit == kHitSearch) return l.search;
  if (hit == kHitTray) return l.tray;
  if (hit == kHitMore) return l.more;
  for (const ModulePlace& mp : l.modules)
    if (hit == kHitModules - mp.id) return mp.x + mp.w / 2 - kBtn / 2;
  return hit >= 0 && hit < (int)b.groups.size() ? b.groups[hit].x : -1;
}

POINT AboveButton(int hit) {
  const Layout l = LayoutBar();
  RECT bar;
  GetWindowRect(OnHwnd(), &bar);
  return POINT{bar.left + (LONG)std::lround((HitLeft(hit, l) + kBtn / 2) * b.scale), bar.top - (LONG)std::lround(8 * b.scale)};
}

void PlaceAbove(HWND popup, POINT at, int w, int h, bool show) {
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(OnHwnd(), MONITOR_DEFAULTTOPRIMARY), &mi);
  int x = std::clamp((int)at.x - w / 2, (int)mi.rcWork.left + 8, (int)mi.rcWork.right - 8 - w);
  SetWindowPos(popup, HWND_TOPMOST, x, at.y - h, w, h, SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : 0));
}

void FillBackdrop(ID2D1DeviceContext* dc, ID2D1SolidColorBrush* br, float W, float H) {
  bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x18181f) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    br->SetColor(Rgba(0x14141a, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, W, H), br);
  }
}

std::wstring TipText(int hit) {
  if (hit == kHitLauncher) return L"Umbra";
  if (hit == kHitSearch) return L"Search  \u00B7  Win";
  if (hit == kHitTray) return L"Tray icons";
  if (hit == kHitMore) return L"More apps  \u00B7  scroll to move along";
  if (IsModuleHit(hit)) return ModuleTip(ModuleOf(hit));
  if (hit < 0 || hit >= (int)b.groups.size()) return {};
  const Group& g = b.groups[hit];
  if (g.windows.size() == 1) {
    wchar_t t[256] = {};
    GetWindowTextW(g.windows[0], t, 256);
    if (*t) return t;
  }
  if (g.windows.size() > 1) return g.name + L"  \u00B7  " + std::to_wstring(g.windows.size()) + L" windows";
  return g.name;
}

void TipHide() {
  KillTimer(b.hwnd, kTipTimer);
  for (const auto& e : g_extras) KillTimer(e->hwnd, kTipTimer);
  tp.hit = kHitNone;
  if (tp.hwnd && IsWindowVisible(tp.hwnd)) {
    ShowWindow(tp.hwnd, SW_HIDE);
    tp.surface.Reset();
    tp.brush.Reset();
  }
}

void TipShow(int hit) {
  tp.text = TipText(hit);
  if (tp.text.empty() || mn.open || (pk.hwnd && IsWindowVisible(pk.hwnd))) return;
  ComPtr<IDWriteTextLayout> tl;
  if (FAILED(b.gfx.dwrite->CreateTextLayout(tp.text.c_str(), (UINT32)tp.text.size(), tp.font.Get(), 480, 30, &tl))) return;
  DWRITE_TEXT_METRICS m{};
  tl->GetMetrics(&m);
  const float s = b.scale, w = std::min(m.widthIncludingTrailingWhitespace, 480.f) + 24, h = 30;
  if (!IsWindowVisible(tp.hwnd)) tp.surface.enter = 4;
  PlaceAbove(tp.hwnd, AboveButton(hit), (int)std::lround(w * s), (int)std::lround(h * s), true);
  ID2D1DeviceContext* dc = tp.surface.Begin(b.gfx, s);
  if (!dc) return;
  if (!tp.brush) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &tp.brush);
  FillBackdrop(dc, tp.brush.Get(), w, h);
  tp.brush->SetColor(Rgba(0xececf1));
  dc->DrawTextW(tp.text.c_str(), (UINT32)tp.text.size(), tp.font.Get(), D2D1::RectF(12, 0, w - 12, h), tp.brush.Get());
  if (!tp.surface.End()) DeviceLost();
}

float MenuRowH(const MenuItem& it) { return it.kind == MenuItem::Separator ? kMenuSep : it.kind == MenuItem::Header ? kMenuHead : kMenuRow; }

float MenuHeight() {
  float h = 2 * kMenuPad;
  for (const MenuItem& it : mn.items) h += MenuRowH(it);
  return h;
}

int MenuHit(float y) {
  float top = kMenuPad;
  for (int i = 0; i < (int)mn.items.size(); ++i) {
    float h = MenuRowH(mn.items[i]);
    if (y >= top && y < top + h) return mn.items[i].kind == MenuItem::Item ? i : -1;
    top += h;
  }
  return -1;
}

void MenuPaint() {
  if (!mn.open) return;
  ID2D1DeviceContext* dc = mn.surface.Begin(b.gfx, b.scale);
  if (!dc) return;
  if (!mn.brush) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &mn.brush);
  ID2D1SolidColorBrush* br = mn.brush.Get();
  const float W = kMenuW, H = MenuHeight();
  FillBackdrop(dc, br, W, H);
  float y = kMenuPad;
  for (int i = 0; i < (int)mn.items.size(); ++i) {
    const MenuItem& it = mn.items[i];
    float h = MenuRowH(it);
    if (it.kind == MenuItem::Separator) {
      br->SetColor(Rgba(0xffffff, 0.07f));
      dc->FillRectangle(D2D1::RectF(10, y + h / 2, W - 10, y + h / 2 + 1), br);
    } else if (it.kind == MenuItem::Header) {
      br->SetColor(Rgba(0x8a8a98));
      dc->DrawTextW(it.text.c_str(), (UINT32)it.text.size(), mn.fHeader.Get(), D2D1::RectF(14, y, W - 14, y + h), br);
    } else {
      if (i == mn.hover) {
        br->SetColor(Rgba(0xffffff, 0.07f));
        dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(4, y, W - 4, y + h), 8, 8), br);
      }
      if (it.icon) {
        dc->DrawBitmap(it.icon.Get(), D2D1::RectF(16, y + h / 2 - 9, 34, y + h / 2 + 9), 1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
      } else if (it.glyph) {
        br->SetColor(i == mn.hover ? Rgba(g_theme.accent) : Rgba(0xa7a7b4));
        dc->DrawTextW(&it.glyph, 1, mn.fGlyph.Get(), D2D1::RectF(12, y, 40, y + h), br);
      }
      br->SetColor(Rgba(0xececf1));
      dc->DrawTextW(it.text.c_str(), (UINT32)it.text.size(), mn.fText.Get(), D2D1::RectF(it.glyph || it.icon ? 46.f : 14.f, y, W - 14, y + h), br);
    }
    y += h;
  }
  if (!mn.surface.End()) DeviceLost();
}

void MenuClose(int chosen) {
  if (!mn.open) return;
  mn.open = false;
  ShowWindow(mn.hwnd, SW_HIDE);
  mn.surface.Reset();
  mn.brush.Reset();
  auto done = std::move(mn.done);
  mn.done = nullptr;
  mn.items.clear();
  if (done && chosen) done(chosen);
  MaybeAutoHide();
}

void MenuShow(int hit, std::vector<MenuItem> items, std::function<void(int)> done) {
  TipHide();
  MenuClose(0);
  mn.items = std::move(items);
  mn.done = std::move(done);
  mn.hover = -1;
  mn.hit = hit;
  mn.open = true;
  mn.surface.enter = 8;
  PlaceAbove(mn.hwnd, AboveButton(hit), (int)std::lround(kMenuW * b.scale), (int)std::lround(MenuHeight() * b.scale), true);
  ForceForeground(mn.hwnd);
  MenuPaint();
}

void MenuMove(int dir) {
  int n = (int)mn.items.size(), i = mn.hover;
  for (int k = 0; k < n; ++k) {
    i = (i + dir + n) % n;
    if (mn.items[i].kind == MenuItem::Item) { mn.hover = i; break; }
  }
  MenuPaint();
}

LRESULT CALLBACK MenuProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_ACTIVATE:
      if (LOWORD(wp) == WA_INACTIVE) MenuClose(0);
      return 0;
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) MenuClose(0);
      else if (wp == VK_DOWN) MenuMove(1);
      else if (wp == VK_UP) MenuMove(-1);
      else if (wp == VK_RETURN && mn.hover >= 0) MenuClose(mn.items[mn.hover].id);
      return 0;
    case WM_MOUSEMOVE: {
      int i = MenuHit(GET_Y_LPARAM(lp) / b.scale);
      if (i != mn.hover) { mn.hover = i; MenuPaint(); }
      TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd, 0};
      TrackMouseEvent(&tme);
      return 0;
    }
    case WM_MOUSELEAVE:
      mn.hover = -1;
      MenuPaint();
      return 0;
    case WM_LBUTTONUP: {
      int i = MenuHit(GET_Y_LPARAM(lp) / b.scale);
      if (i >= 0) MenuClose(mn.items[i].id);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

bool EnableShutdown() {
  HANDLE token;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
  TOKEN_PRIVILEGES tp1{1};
  LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &tp1.Privileges[0].Luid);
  tp1.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
  bool ok = AdjustTokenPrivileges(token, FALSE, &tp1, 0, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
  CloseHandle(token);
  return ok;
}

void SystemAction(int id) {
  const DWORD reason = SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED;
  auto open = [](const wchar_t* what, const wchar_t* verb = nullptr) {
    return (INT_PTR)ShellExecuteW(nullptr, verb, what, nullptr, nullptr, SW_SHOWNORMAL) > 32;
  };
  switch (id) {
    case 1: open(L"ms-settings:"); break;
    case 2: FilesOpen(L""); break;
    case 3: open(L"taskmgr.exe"); break;
    case 4: SettingsOpen(); break;
    case 5: SetAutoHide(!b.autoHide); break;
    case 10: LockWorkStation(); break;
    case 11: SetSuspendState(FALSE, FALSE, FALSE); break;
    case 12: ExitWindowsEx(EWX_LOGOFF, reason); break;
    case 13: EnableShutdown(); ExitWindowsEx(EWX_REBOOT, reason); break;
    case 14: EnableShutdown(); ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF | EWX_HYBRID_SHUTDOWN, reason); break;
    case 20: open(L"ms-settings:appsfeatures"); break;
    case 21: open(L"ms-settings:powersleep"); break;
    case 22: open(L"ms-settings:about"); break;
    case 23: open(L"devmgmt.msc"); break;
    case 24: open(L"ms-settings:network"); break;
    case 25: open(L"diskmgmt.msc"); break;
    case 26: open(L"compmgmt.msc"); break;
    case 27: open(L"eventvwr.msc"); break;
    case 28: if (!open(L"wt.exe")) open(L"powershell.exe"); break;
    case 29: if (!open(L"wt.exe", L"runas")) open(L"powershell.exe", L"runas"); break;
    case 30: ShowRunDialog(); break;
    case 31: ShowDesktop(); break;
  }
}

void UmbraMenu() {
  using K = MenuItem;
  MenuShow(kHitLauncher,
           {{K::Item, 1, L'\uE713', L"Settings"},
            {K::Item, 2, L'\uEC50', L"File Explorer"},
            {K::Item, 3, L'\uE9D9', L"Task Manager"},
            {K::Item, 4, L'\uE771', L"Umbra Shell settings"},
            {K::Item, 5, b.autoHide ? L'\uE73E' : L'\uE739', L"Auto-hide the bar"},
            {K::Separator},
            {K::Item, 10, L'\uE72E', L"Lock"},
            {K::Item, 11, L'\uE708', L"Sleep"},
            {K::Item, 12, L'\uE748', L"Sign out"},
            {K::Item, 13, L'\uE777', L"Restart"},
            {K::Item, 14, L'\uE7E8', L"Shut down"}},
           SystemAction);
}

void MoreMenu() {
  const Layout l = LayoutBar();
  using K = MenuItem;
  std::vector<MenuItem> items{{K::Header, 0, 0, L"More apps"}};
  std::vector<std::wstring> keys;
  for (size_t i = 0; i < b.groups.size(); ++i) {
    if (i >= l.first && i < l.first + l.shown) continue;
    Group& g = b.groups[i];
    if (!g.iconTried && b.surface.dc) LoadGroupIcon(g, b.surface.dc.Get());
    std::wstring t = g.name;
    if (g.windows.size() > 1) t += L"  \u00B7  " + std::to_wstring(g.windows.size()) + L" windows";
    MenuItem it{K::Item, (int)keys.size() + 1, g.icon ? L'\0' : L'\uE8A7', t};
    it.icon = g.icon;
    items.push_back(std::move(it));
    keys.push_back(g.Key());
  }
  MenuShow(kHitMore, std::move(items), [keys](int id) {
    if (id < 1 || id > (int)keys.size()) return;
    for (size_t i = 0; i < b.groups.size(); ++i) {
      if (b.groups[i].Key() != keys[id - 1]) continue;
      const Layout now = LayoutBar();
      b.scroll = (int)i < b.scroll ? (int)i : (int)i - (int)now.shown + 1;
      Group& g = b.groups[i];
      if (g.windows.empty()) Launch(g);
      else Activate(g.windows[0]);
      Paint();
      return;
    }
  });
}

void ContextMenu(int gi) {
  Group g = b.groups[gi];
  using K = MenuItem;
  std::vector<MenuItem> items{{K::Header, 0, 0, g.name}};
  if (!g.launch.empty()) items.push_back({K::Item, 1, L'\uE8A7', g.windows.empty() ? L"Open" : L"Open new window"});
  items.push_back({K::Item, 2, g.pinned ? L'\uE77A' : L'\uE718', g.pinned ? L"Unpin from bar" : L"Pin to bar"});
  if (!g.windows.empty()) items.push_back({K::Item, 3, L'\uE711', g.windows.size() > 1 ? L"Close all windows" : L"Close window"});
  MenuShow(gi, std::move(items), [g](int cmd) {
    if (cmd == 1) Launch(g);
    if (cmd == 2) {
      if (g.pinned) {
        b.pins.erase(std::remove_if(b.pins.begin(), b.pins.end(), [&](const Pin& p) { return p.launch == g.launch; }), b.pins.end());
      } else {
        b.pins.push_back({g.launch, g.aumid, g.exe, g.name});
      }
      SavePins();
      b.signature.clear();
      Refresh();
    }
    if (cmd == 3)
      for (HWND h : g.windows) PostMessageW(h, WM_SYSCOMMAND, SC_CLOSE, 0);
  });
}

void PeekClose() {
  for (HTHUMBNAIL t : pk.thumbs) if (t) DwmUnregisterThumbnail(t);
  pk.thumbs.clear();
  pk.wins.clear();
  pk.hover = -1;
  if (pk.hwnd && IsWindowVisible(pk.hwnd)) {
    ShowWindow(pk.hwnd, SW_HIDE);
    MaybeAutoHide();
  }
  pk.surface.Reset();
  pk.brush.Reset();
  pk.icon.Reset();
}

void PeekPaint() {
  if (!pk.hwnd || pk.wins.empty()) return;
  ID2D1DeviceContext* dc = pk.surface.Begin(b.gfx, b.scale);
  if (!dc) return;
  if (!pk.brush) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &pk.brush);
  ID2D1SolidColorBrush* br = pk.brush.Get();
  const float W = pk.surface.w / b.scale, H = pk.surface.h / b.scale;
  bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x18181f) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    br->SetColor(Rgba(0x14141a, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, W, H), br);
  }
  for (size_t i = 0; i < pk.wins.size(); ++i) {
    float x = kPeekPad + i * pk.itemW;
    if ((int)i == pk.hover) {
      br->SetColor(Rgba(0xffffff, 0.07f));
      dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + 2, kPeekPad, x + pk.itemW - 2, kPeekPad + kItemH), 10, 10), br);
    }
    float right = x + pk.itemW - 12;
    if (pk.icon) dc->DrawBitmap(pk.icon.Get(), D2D1::RectF(x + 12, kPeekPad + 9, x + 28, kPeekPad + 25), 1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    if ((int)i == pk.hover) {
      D2D1_RECT_F c = D2D1::RectF(x + pk.itemW - 36, kPeekPad + 5, x + pk.itemW - 8, kPeekPad + 29);
      if (pk.hoverClose) {
        br->SetColor(Rgba(0xc42b1c));
        dc->FillRoundedRectangle(D2D1::RoundedRect(c, 6, 6), br);
      }
      br->SetColor(Rgba(0xf4f4f8));
      dc->DrawTextW(L"\uE711", 1, pk.fGlyph.Get(), c, br);
      right = c.left - 4;
    }
    wchar_t t[256] = {};
    GetWindowTextW(pk.wins[i], t, 256);
    br->SetColor(Rgba(0xf4f4f8));
    dc->DrawTextW(t, (UINT32)wcslen(t), pk.fTitle.Get(), D2D1::RectF(x + 36, kPeekPad, right, kPeekPad + kTitleH), br);
  }
  if (!pk.surface.End()) DeviceLost();
}

void PeekHit(float x, float y, int& item, bool& close) {
  item = -1;
  close = false;
  if (y < kPeekPad || y >= kPeekPad + kItemH || x < kPeekPad) return;
  int i = (int)((x - kPeekPad) / pk.itemW);
  if (i < 0 || i >= (int)pk.wins.size()) return;
  item = i;
  float right = kPeekPad + (i + 1) * pk.itemW;
  close = x >= right - 36 && x < right - 8 && y >= kPeekPad + 5 && y < kPeekPad + 29;
}

void PeekShow(int gi) {
  PeekClose();
  const Group& g = b.groups[gi];
  pk.wins = g.windows;
  pk.icon = g.icon;
  const float s = b.scale;
  RECT bar;
  GetWindowRect(OnHwnd(), &bar);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(OnHwnd(), MONITOR_DEFAULTTOPRIMARY), &mi);
  const size_t n = pk.wins.size();
  float maxW = (mi.rcWork.right - mi.rcWork.left) / s - 32;
  pk.itemW = std::min(kItemW, (maxW - 2 * kPeekPad) / n);
  int w = (int)std::lround((n * pk.itemW + 2 * kPeekPad) * s), h = (int)std::lround((kItemH + 2 * kPeekPad) * s);
  int cx = bar.left + (int)std::lround((g.x + kBtn / 2) * s);
  int x = std::clamp(cx - w / 2, (int)mi.rcWork.left + 8, (int)mi.rcWork.right - 8 - w);
  int y = bar.top - (int)std::lround(8 * s) - h;
  SetWindowPos(pk.hwnd, HWND_TOPMOST, x, y, w, h, SWP_SHOWWINDOW);
  for (size_t i = 0; i < n; ++i) {
    HTHUMBNAIL t = nullptr;
    SIZE src{};
    if (FAILED(DwmRegisterThumbnail(pk.hwnd, pk.wins[i], &t)) || FAILED(DwmQueryThumbnailSourceSize(t, &src)) || src.cx <= 0 || src.cy <= 0) {
      if (t) DwmUnregisterThumbnail(t);
      pk.thumbs.push_back(nullptr);
      continue;
    }
    float ax = kPeekPad + i * pk.itemW + 12, ay = kPeekPad + kTitleH, aw = pk.itemW - 24, ah = kItemH - kTitleH - 12;
    float k = std::min(aw / src.cx, ah / src.cy) * 1.f;
    float tw = src.cx * k, th = src.cy * k;
    DWM_THUMBNAIL_PROPERTIES p{};
    p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
    p.rcDestination = {(LONG)std::lround((ax + (aw - tw) / 2) * s), (LONG)std::lround((ay + (ah - th) / 2) * s),
                       (LONG)std::lround((ax + (aw + tw) / 2) * s), (LONG)std::lround((ay + (ah + th) / 2) * s)};
    p.fVisible = TRUE;
    p.opacity = 255;
    p.fSourceClientAreaOnly = FALSE;
    DwmUpdateThumbnailProperties(t, &p);
    pk.thumbs.push_back(t);
  }
  SetForegroundWindow(pk.hwnd);
  PeekPaint();
}

LRESULT CALLBACK PeekProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_ACTIVATE:
      if (LOWORD(wp) == WA_INACTIVE) PeekClose();
      return 0;
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) PeekClose();
      return 0;
    case WM_MOUSEMOVE: {
      int item;
      bool close;
      PeekHit(GET_X_LPARAM(lp) / b.scale, GET_Y_LPARAM(lp) / b.scale, item, close);
      if (item != pk.hover || close != pk.hoverClose) {
        pk.hover = item;
        pk.hoverClose = close;
        PeekPaint();
      }
      TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd, 0};
      TrackMouseEvent(&tme);
      return 0;
    }
    case WM_MOUSELEAVE:
      pk.hover = -1;
      PeekPaint();
      return 0;
    case WM_LBUTTONUP:
    case WM_MBUTTONUP: {
      int item;
      bool close;
      PeekHit(GET_X_LPARAM(lp) / b.scale, GET_Y_LPARAM(lp) / b.scale, item, close);
      if (item < 0) return 0;
      HWND w = pk.wins[item];
      PeekClose();
      if (close || msg == WM_MBUTTONUP) PostMessageW(w, WM_SYSCOMMAND, SC_CLOSE, 0);
      else Activate(w);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

bool PopupOpen() { return mn.open || (pk.hwnd && IsWindowVisible(pk.hwnd)) || ModulePanelOpen() || TrayPanelOpen(); }

void DragMove(float x) {
  b.dragX = x;
  const Layout l = LayoutBar();
  if (!l.shown) return;
  int to = (int)l.first + (int)std::floor((x - b.dragGrab + kStep / 2 - b.groups[l.first].x) / kStep);
  to = std::clamp(to, (int)l.first, (int)(l.first + l.shown) - 1);
  if (to != b.drag) {
    Group moving = std::move(b.groups[b.drag]);
    b.groups.erase(b.groups.begin() + b.drag);
    b.groups.insert(b.groups.begin() + to, std::move(moving));
    b.drag = to;
    b.hover = to;
  }
  Paint();
}

void DragEnd() {
  bool moved = b.dragging;
  b.dragging = false;
  b.drag = -1;
  if (moved) {
    b.order.clear();
    std::vector<Pin> pins;
    for (const Group& g : b.groups) {
      b.order.push_back(g.Key());
      if (!g.pinned) continue;
      for (const Pin& p : b.pins)
        if (p.launch == g.launch) { pins.push_back(p); break; }
    }
    for (const Pin& p : b.pins)
      if (std::none_of(pins.begin(), pins.end(), [&](const Pin& q) { return q.launch == p.launch; })) pins.push_back(p);
    b.pins = std::move(pins);
    SavePins();
  }
  if (b.refreshAfterDrag) {
    b.refreshAfterDrag = false;
    Refresh();
  }
  Paint();
  MaybeAutoHide();
}

void Click(int hit) {
  if (IsModuleHit(hit)) { ModuleClick(ModuleOf(hit), AboveButton(hit)); return; }
  ModulesClosePanel();
  if (hit == kHitLauncher) { UmbraMenu(); return; }
  if (hit == kHitSearch) { LauncherToggle(); return; }
  if (hit == kHitTray) {
    if (TrayActive() && !b.trayRevealed) TrayPanelToggle(AboveButton(kHitTray));
    else b.trayRevealed ? HideRevealedTray() : RevealTray();
    return;
  }
  TrayPanelClose();
  if (hit == kHitMore) { MoreMenu(); return; }
  if (hit < 0 || hit >= (int)b.groups.size()) return;
  const Group& g = b.groups[hit];
  if (g.windows.empty()) { Launch(g); return; }
  if (g.windows.size() > 1) { PeekShow(hit); return; }
  HWND w = g.windows[0];
  if (ForegroundRoot() == w && !IsIconic(w)) ShowWindowAsync(w, SW_MINIMIZE);
  else Activate(w);
}

bool EndsWith(const std::wstring& s, const wchar_t* tail) { return EndsWithText(s, tail); }

bool IsWindowsStart(HWND h, const std::wstring& exe) {
  bool host = EndsWith(exe, L"\\shellhost.exe") || EndsWith(exe, L"\\startmenuexperiencehost.exe") ||
              EndsWith(exe, L"\\searchhost.exe") || EndsWith(exe, L"\\shellexperiencehost.exe");
  if (!host) return false;
  wchar_t title[128] = {}, cls[128] = {};
  GetWindowTextW(h, title, 128);
  GetClassNameW(h, cls, 128);
  std::wstring log = ShellDataDir() + L"\\shell-windows.log";
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  if (!GetFileAttributesExW(log.c_str(), GetFileExInfoStandard, &fa) || fa.nFileSizeLow < 64 * 1024) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t when[32];
    swprintf_s(when, L"%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring old = ReadUtf8File(log);
    WriteUtf8File(log, old + when + L" | " + exe.substr(exe.rfind(L'\\') + 1) + L" | " + cls + L" | " + title + L"\n");
  }
  if (EndsWith(exe, L"\\startmenuexperiencehost.exe")) return true;
  if (EndsWith(exe, L"\\searchhost.exe") && Lower(title) == L"search") return true;
  return EndsWith(exe, L"\\shellhost.exe") && Lower(title) == L"start";
}

void CALLBACK OnWinEvent(HWINEVENTHOOK, DWORD event, HWND h, LONG obj, LONG child, DWORD, DWORD) {
  if (obj != OBJID_WINDOW || child != CHILDID_SELF) return;
  if (event == EVENT_SYSTEM_FOREGROUND) {
    if (b.trayRevealed) {
      DWORD pid = 0;
      GetWindowThreadProcessId(h, &pid);
      if (pid != b.trayPid) SetTimer(b.hwnd, kTrayHideTimer, 600, nullptr);
      else KillTimer(b.hwnd, kTrayHideTimer);
    }
    b.flashing.erase(GetAncestor(h, GA_ROOTOWNER));
    TrayKeepFirst();
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    std::wstring exe = ProcessPath(pid);
    if (IsWindowsStart(h, exe)) LauncherStartOpened();
    ScrollToFront();
    Paint();
    return;
  }
  if (h && GetAncestor(h, GA_ROOT) == h) QueueRefresh();
}

LRESULT CALLBACK BarProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_MOUSELEAVE || msg == WM_CAPTURECHANGED || (msg == WM_TIMER && wp == kTipTimer)) {
    const int i = BarIndex(hwnd);
    if (i != g_on) b.hover = kHitNone;
    On(i);
  }
  if (msg == b.shellHookMsg && b.shellHookMsg) {
    HWND h = (HWND)lp;
    switch (wp & 0x7fff) {
      case HSHELL_WINDOWDESTROYED:
        ExplorerMaybeExit(5000);
        [[fallthrough]];
      case HSHELL_WINDOWCREATED:
      case HSHELL_WINDOWREPLACED:
        QueueRefresh();
        break;
      case HSHELL_REDRAW:
        if (wp & 0x8000) { b.flashing[h] = true; QueueRefresh(); }
        break;
      case HSHELL_WINDOWACTIVATED:
        if (b.flashing.erase(h)) QueueRefresh();
        break;
      case HSHELL_APPCOMMAND: {
        const int cmd = GET_APPCOMMAND_LPARAM(lp);
        const bool media = cmd == APPCOMMAND_MEDIA_PLAY_PAUSE || cmd == APPCOMMAND_MEDIA_PLAY || cmd == APPCOMMAND_MEDIA_PAUSE ||
                           cmd == APPCOMMAND_MEDIA_NEXTTRACK || cmd == APPCOMMAND_MEDIA_PREVIOUSTRACK || cmd == APPCOMMAND_MEDIA_STOP;
        if (media && !ExplorerTray()) {
          std::thread([cmd] { MediaCommand(cmd); }).detach();
          return TRUE;
        }
        break;
      }
    }
    return 0;
  }
  if (msg == b.taskbarCreatedMsg && b.taskbarCreatedMsg) {
    if (TrayBroadcasting()) return 0;
    HideTaskbar();
    RegisterAppBar();
    Place();
    if (!TrayActive() && b.tray) TrayStart(b.hwnd);
    else TrayExplorerRestarted();
    SystemSync(LoadShellSettings());
    ExplorerMaybeExit(5000);
    return 0;
  }
  switch (msg) {
    case WM_BAR_EXPLORER:
      if (!ExplorerTray()) ExplorerGone();
      return 0;
    case WM_APP_BAR_PAINT:
      Paint();
      if (wp == 1) MaybeAutoHide();
      return 0;
    case WM_MOUSEWHEEL: {
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd, &p);
      int hit = HitTest(p.x / b.scale);
      if (IsModuleHit(hit)) {
        ModuleWheel(ModuleOf(hit), GET_WHEEL_DELTA_WPARAM(wp));
      } else if (b.drag < 0) {
        b.scroll += GET_WHEEL_DELTA_WPARAM(wp) > 0 ? -1 : 1;
        TipHide();
        PeekClose();
        Paint();
        b.hover = HitTest(p.x / b.scale);
      }
      return 0;
    }
    case WM_TIMECHANGE:
      ModulesTimeChanged();
      return 0;
    case WM_SETTINGCHANGE:
      if (lp && !lstrcmpiW((const wchar_t*)lp, L"intl")) ModulesTimeChanged();
      break;
    case WM_BAR_SETTINGS: {
      bool floating = b.floating, allDisplays = b.allDisplays;
      LoadSettings();
      ModulesSync(hwnd, LoadShellSettings());
      LayoutsSync(LoadShellSettings());
      SystemSync(LoadShellSettings());
      Paint();
      int ah = Switch(b.autoHideSetting);
      bool autoHide = ah < 0 ? b.autoHide : ah == 1;
      if (floating != b.floating || autoHide != b.autoHide) {
        b.autoHide = autoHide;
        b.revealed = true;
        KillTimer(hwnd, kAutoHideTimer);
        KillTimer(hwnd, kSlideTimer);
        ApplyBackdrop(hwnd, Floating());
        Place();
        MaybeAutoHide();
      } else if (allDisplays != b.allDisplays) {
        Place();
      }
      return 0;
    }
    case WM_BAR_REFRESH:
      if (b.drag >= 0) {
        b.refreshPending = false;
        b.refreshAfterDrag = true;
      } else {
        Refresh();
      }
      return 0;
    case WM_BAR_APPBAR:
      if (wp == ABN_POSCHANGED) Place();
      else if (wp == ABN_FULLSCREENAPP) {
        b.fullscreen = lp != 0;
        SetWindowPos(hwnd, lp ? HWND_BOTTOM : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        PlaceEdge();
      }
      return 0;
    case WM_TIMER:
      if (wp == kTrayHideTimer) HideRevealedTray();
      if (wp == kAutoHideTimer) AutoHideNow();
      if (wp == kSlideTimer) SlideStep();
      if (wp == kTrayWaitTimer) {
        if (ExplorerTray()) TrayAppeared();
        else if (++b.trayWaits >= 600) ExplorerGone();
      }
      if (wp == kTipTimer) {
        KillTimer(hwnd, kTipTimer);
        if (tp.hit != kHitNone && tp.hit == b.hover) TipShow(tp.hit);
      }
      return 0;
    case WM_MOUSEMOVE: {
      const float mx = GET_X_LPARAM(lp) / b.scale;
      if (b.drag >= 0 && (wp & MK_LBUTTON)) {
        if (!b.dragging && std::fabs(mx - b.downX) > 6) {
          b.dragging = true;
          TipHide();
          PeekClose();
        }
        if (b.dragging) { DragMove(mx); return 0; }
      }
      int hit = HitTest(mx);
      if (hit != b.hover) {
        b.hover = hit;
        TipHide();
        if (hit != kHitNone) { tp.hit = hit; SetTimer(hwnd, kTipTimer, kTipDelayMs, nullptr); }
        Paint();
      }
      if (!b.tracking) {
        TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd, 0};
        b.tracking = TrackMouseEvent(&tme) != 0;
      }
      return 0;
    }
    case WM_CAPTURECHANGED:
      if (b.drag >= 0) DragEnd();
      return 0;
    case WM_MOUSELEAVE:
      if (b.dragging) return 0;
      b.tracking = false;
      b.hover = kHitNone;
      TipHide();
      Paint();
      MaybeAutoHide();
      return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
      b.pressed = HitTest(GET_X_LPARAM(lp) / b.scale);
      TipHide();
      if (msg == WM_LBUTTONDOWN && b.pressed >= 0) {
        b.drag = b.pressed;
        b.downX = b.dragX = GET_X_LPARAM(lp) / b.scale;
        b.dragGrab = b.downX - b.groups[b.drag].x;
        SetCapture(hwnd);
      }
      return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP: {
      if (msg == WM_LBUTTONUP && b.drag >= 0) {
        bool wasDrag = b.dragging;
        ReleaseCapture();
        if (wasDrag) { b.pressed = kHitNone; return 0; }
      }
      int hit = HitTest(GET_X_LPARAM(lp) / b.scale);
      if (hit != b.pressed) return 0;
      b.pressed = kHitNone;
      if (msg == WM_LBUTTONUP) Click(hit);
      else if (msg == WM_MBUTTONUP && hit >= 0) Launch(b.groups[hit]);
      else if (msg == WM_RBUTTONUP && hit >= 0) ContextMenu(hit);
      return 0;
    }
    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED:
      b.logo.Reset();
      for (Group& g : b.groups) { g.icon.Reset(); g.iconTried = false; }
      Place();
      return 0;
    case WM_QUERYENDSESSION:
      return TRUE;
    case WM_ENDSESSION:
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK ExtraProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  const int i = BarIndex(hwnd);
  if (i < 0) return DefWindowProcW(hwnd, msg, wp, lp);
  if ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_MOUSELEAVE || msg == WM_CAPTURECHANGED || (msg == WM_TIMER && wp == kTipTimer))
    return BarProc(hwnd, msg, wp, lp);
  Extra& e = *g_extras[i];
  switch (msg) {
    case WM_BAR_APPBAR:
      if (wp == ABN_POSCHANGED) PlaceExtra(e);
      else if (wp == ABN_FULLSCREENAPP) {
        e.fullscreen = lp != 0;
        SetWindowPos(hwnd, lp ? HWND_BOTTOM : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
      }
      return 0;
    case WM_DPICHANGED:
      PlaceExtra(e);
      Paint();
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void MakeFonts() {
  IDWriteFactory* dw = b.gfx.dwrite.Get();
  auto make = [&](const wchar_t* family, DWRITE_FONT_WEIGHT w, float size, ComPtr<IDWriteTextFormat>& out, bool center) {
    dw->CreateTextFormat(family, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &out);
    out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    out->SetTextAlignment(center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    dw->CreateEllipsisTrimmingSign(out.Get(), &sign);
    out->SetTrimming(&trim, sign.Get());
  };
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 12, b.fGlyph, true);
  make(L"Segoe UI Variable Display", DWRITE_FONT_WEIGHT_SEMI_BOLD, 12, b.fLetter, true);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 12, pk.fTitle, false);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 12, tp.font, true);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 13, mn.fText, false);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.5f, mn.fHeader, false);
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 14, mn.fGlyph, true);
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 10, pk.fGlyph, true);
}

}

bool BarCreate(HINSTANCE inst) {
  b.inst = inst;
  LoadSettings();
  if (!b.enabled || !b.gfx.Ensure()) return false;
  StartupMark(L"bar: graphics");
  swprintf_s(g_markPath, L"%s\\taskbar-state.txt", ShellDataDir().c_str());
  MakeFonts();
  StartupMark(L"bar: fonts");

  WNDCLASSEXW wc{sizeof wc};
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.lpfnWndProc = BarProc;
  wc.lpszClassName = kBarClass;
  RegisterClassExW(&wc);
  wc.lpfnWndProc = PeekProc;
  wc.lpszClassName = kPeekClass;
  RegisterClassExW(&wc);
  wc.lpfnWndProc = ExtraProc;
  wc.lpszClassName = kExtraClass;
  RegisterClassExW(&wc);

  b.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP, kBarClass, L"Umbra Bar",
                           WS_POPUP, 0, 0, 200, 52, nullptr, nullptr, inst, nullptr);
  if (!pk.hwnd) pk.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP, kPeekClass, L"Umbra Bar windows",
                            WS_POPUP, 0, 0, 200, 200, nullptr, nullptr, inst, nullptr);
  if (!b.hwnd || !pk.hwnd) return false;
  b.surface.hwnd = b.hwnd;
  pk.surface.hwnd = pk.hwnd;
  ApplyBackdrop(b.hwnd, Floating());
  ApplyBackdrop(pk.hwnd, true);

  wc.lpfnWndProc = DefWindowProcW;
  wc.lpszClassName = L"UmbraBarLabel";
  RegisterClassExW(&wc);
  wc.lpfnWndProc = MenuProc;
  wc.lpszClassName = L"UmbraBarMenu";
  RegisterClassExW(&wc);
  if (!tp.hwnd) tp.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP,
                            L"UmbraBarLabel", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
  if (!mn.hwnd) mn.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP, L"UmbraBarMenu", L"Umbra menu", WS_POPUP,
                            0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
  wc.lpfnWndProc = EdgeProc;
  wc.lpszClassName = L"UmbraBarEdge";
  RegisterClassExW(&wc);
  b.edge = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_LAYERED, L"UmbraBarEdge", L"", WS_POPUP, 0, 0, 10, 2,
                           nullptr, nullptr, inst, nullptr);
  if (b.edge) SetLayeredWindowAttributes(b.edge, 0, 1, LWA_ALPHA);
  tp.surface.hwnd = tp.hwnd;
  mn.surface.hwnd = mn.hwnd;
  ApplyBackdrop(tp.hwnd, true);
  ApplyBackdrop(mn.hwnd, true);

  StartupMark(L"bar: windows");
  LoadPins();
  b.shellHookMsg = RegisterWindowMessageW(L"SHELLHOOK");
  b.taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
  RegisterShellHookWindow(b.hwnd);
  b.hooks[0] = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnWinEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
  b.hooks[1] = SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, nullptr, OnWinEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

  StartupMark(L"bar: hooks");
  HideTaskbar();
  StartupMark(b.tray ? L"bar: Explorer's taskbar hidden" : L"bar: Explorer's taskbar not up yet");
  if (b.tray) {
    TrayStart(b.hwnd);
  } else if (ExplorerRunning()) {
    SetTimer(b.hwnd, kTrayWaitTimer, 50, nullptr);
  } else {
    g_noExplorer = true;
    TrayStart(b.hwnd);
  }
  b.autoHide = Switch(b.autoHideSetting) < 0 ? (b.trayPrevState & ABS_AUTOHIDE) != 0 : Switch(b.autoHideSetting) == 1;
  ApplyBackdrop(b.hwnd, Floating());
  std::thread(WatchSettings, b.hwnd).detach();
  RegisterAppBar();
  ModulesSync(b.hwnd, LoadShellSettings());
  StartupMark(L"bar: appbar");
  Place();
  StartupMark(L"bar: placed");
  Refresh();
  StartupMark(L"bar: refreshed");
  MaybeAutoHide();
  StartupMark(L"bar: shown", b.tray != nullptr);
  return true;
}

void BarApplyTheme() {
  if (!b.hwnd) return;
  ApplyBackdrop(b.hwnd, Floating());
  for (const auto& e : g_extras) ApplyBackdrop(e->hwnd, Floating());
  ApplyBackdrop(pk.hwnd, true);
  ApplyBackdrop(tp.hwnd, true);
  ApplyBackdrop(mn.hwnd, true);
  ModulesApplyTheme();
  TrayApplyTheme();
  Paint();
}

void BarLauncherChanged() {
  Paint();
  if (!LauncherVisible()) MaybeAutoHide();
}

bool BarSearchAnchor(RECT* r) {
  if (!b.hwnd) return false;
  *r = b.shownRect;
  POINT p;
  GetCursorPos(&p);
  const HMONITOR mon = MonitorFromPoint(p, MONITOR_DEFAULTTONULL);
  for (const auto& e : g_extras)
    if (e->mon == mon) *r = e->rect;
  return true;
}

void BarRestoreTaskbar() {
  HideSecondaryTaskbars(false);
  if (!b.trayHidden) return;
  b.trayHidden = false;
  if (HWND tray = ExplorerTray()) {
    APPBARDATA abd{sizeof abd};
    abd.hWnd = tray;
    abd.lParam = b.trayPrevState;
    SHAppBarMessage(ABM_SETSTATE, &abd);
    ShowWindowAsync(tray, SW_SHOW);
  }
  DeleteFileW(g_markPath);
}

void BarRestoreSavedTaskbar() {
  swprintf_s(g_markPath, L"%s\\taskbar-state.txt", ShellDataDir().c_str());
  std::wstring saved = ReadUtf8File(g_markPath);
  if (saved.empty()) return;
  b.trayPrevState = (UINT)_wtoi(saved.c_str());
  b.trayHidden = true;
  BarRestoreTaskbar();
}

void BarShutdown() {
  if (!b.hwnd) return;
  ModulesShutdown();
  TrayStop();
  PeekClose();
  TipHide();
  MenuClose(0);
  for (HWINEVENTHOOK& h : b.hooks) {
    if (h) UnhookWinEvent(h);
    h = nullptr;
  }
  if (b.trayHook) UnhookWinEvent(b.trayHook);
  b.trayHook = nullptr;
  UnwatchExplorer();
  DeregisterShellHookWindow(b.hwnd);
  On(-1);
  while (!g_extras.empty()) DropExtra(g_extras.size() - 1);
  if (b.edge) DestroyWindow(b.edge);
  b.edge = nullptr;
  APPBARDATA abd{sizeof abd};
  abd.hWnd = b.hwnd;
  SHAppBarMessage(ABM_REMOVE, &abd);
  if (g_noExplorer && !g_restarting) {
    std::wstring saved = ReadUtf8File(g_markPath);
    if (!saved.empty()) {
      b.trayPrevState = (UINT)_wtoi(saved.c_str());
      b.trayHidden = true;
    }
    ExplorerStart();
    for (int i = 0; i < 100 && !ExplorerTray(); ++i) Sleep(100);
    g_noExplorer = false;
  }
  BarRestoreTaskbar();
  HWND bar = b.hwnd;
  b.hwnd = nullptr;
  DestroyWindow(bar);
  b.surface.Reset();
  b.brush.Reset();
  b.logo.Reset();
  for (Group& g : b.groups) { g.icon.Reset(); g.iconTried = false; }
  b.signature.clear();
}

void BarSetEnabled(bool on) {
  if (on && !b.hwnd) BarCreate(b.inst ? b.inst : GetModuleHandleW(nullptr));
  else if (!on && b.hwnd) BarShutdown();
}

bool BarEnabled() { return b.hwnd != nullptr; }
bool BarAutoHide() { return b.autoHide; }
Gfx& BarGfx() { return b.gfx; }

void BarWinXMenu() {
  if (!b.hwnd) return;
  if (mn.open && mn.hit == kHitLauncher) {
    MenuClose(0);
    return;
  }
  using K = MenuItem;
  MenuShow(kHitLauncher,
           {{K::Item, 20, L'\uE71D', L"Installed apps"},
            {K::Item, 21, L'\uE945', L"Power options"},
            {K::Item, 27, L'\uE7BA', L"Event Viewer"},
            {K::Item, 22, L'\uE770', L"System"},
            {K::Item, 23, L'\uE772', L"Device Manager"},
            {K::Item, 24, L'\uE968', L"Network connections"},
            {K::Item, 25, L'\uEDA2', L"Disk Management"},
            {K::Item, 26, L'\uE7EF', L"Computer Management"},
            {K::Item, 28, L'\uE756', L"Terminal"},
            {K::Item, 29, L'\uE7EF', L"Terminal (Admin)"},
            {K::Separator},
            {K::Item, 3, L'\uE9D9', L"Task Manager"},
            {K::Item, 1, L'\uE713', L"Settings"},
            {K::Item, 2, L'\uEC50', L"File Explorer"},
            {K::Item, 30, L'\uE7C4', L"Run"},
            {K::Separator},
            {K::Item, 12, L'\uE748', L"Sign out"},
            {K::Item, 11, L'\uE708', L"Sleep"},
            {K::Item, 13, L'\uE777', L"Restart"},
            {K::Item, 14, L'\uE7E8', L"Shut down"},
            {K::Separator},
            {K::Item, 31, L'\uE7F4', L"Desktop"}},
           SystemAction);
}
