#include "shell.h"
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")

namespace {

constexpr wchar_t kTrayClass[] = L"Shell_TrayWnd";
constexpr UINT WM_TRAY_CHANGED = WM_APP + 70;
constexpr DWORD kTraySignature = 0x34753423;

constexpr float kCell = 40, kIcon = 20, kPad = 8, kFooter = 34, kMinW = 216;
constexpr int kMaxCols = 6;

#pragma pack(push, 4)
struct NotifyData32 {
  DWORD cbSize;
  DWORD hWnd;
  UINT uID;
  UINT uFlags;
  UINT uCallbackMessage;
  DWORD hIcon;
  WCHAR szTip[128];
  DWORD dwState;
  DWORD dwStateMask;
  WCHAR szInfo[256];
  UINT uTimeoutOrVersion;
  WCHAR szInfoTitle[64];
  DWORD dwInfoFlags;
  GUID guidItem;
  DWORD hBalloonIcon;
};
struct TrayMessage {
  DWORD signature;
  DWORD message;
  NotifyData32 nid;
};
struct IconRectQuestion {
  DWORD magic;
  DWORD message;
  DWORD cbSize;
  DWORD padding;
  DWORD hWnd;
  UINT uID;
  GUID guidItem;
};
#pragma pack(pop)

struct Icon {
  HWND owner = nullptr;
  UINT id = 0;
  bool hasGuid = false;
  GUID guid{};
  UINT callback = 0;
  UINT version = 0;
  HICON icon = nullptr;
  std::wstring tip;
  bool hidden = false;
  DWORD pid = 0;
  uint64_t stamp = 0;
  RECT screen{};
};

struct Host {
  std::mutex mu;
  std::vector<Icon> icons;
  RECT button{};
  RECT barRect{};
  uint64_t stamps = 0;
  std::thread thread;
  HWND wnd = nullptr, notify = nullptr;
  std::atomic<HWND> panel{nullptr};
  std::atomic<bool> changePosted{false};
  bool broadcasting = false;
  HWND bar = nullptr;
} t;

HWND ToHwnd(DWORD h) { return (HWND)(ULONG_PTR)h; }

bool Same(const Icon& ic, const NotifyData32& n) {
  if (n.uFlags & NIF_GUID) return ic.hasGuid && IsEqualGUID(ic.guid, n.guidItem);
  return !ic.hasGuid && ic.owner == ToHwnd(n.hWnd) && ic.id == n.uID;
}

void Changed() {
  HWND p = t.panel;
  if (p && !t.changePosted.exchange(true)) PostMessageW(p, WM_TRAY_CHANGED, 0, 0);
}

void Apply(Icon& ic, const NotifyData32& n) {
  if (n.uFlags & NIF_MESSAGE) ic.callback = n.uCallbackMessage;
  if (n.uFlags & NIF_ICON) {
    if (ic.icon) DestroyIcon(ic.icon);
    ic.icon = n.hIcon ? CopyIcon((HICON)(ULONG_PTR)n.hIcon) : nullptr;
  }
  if (n.uFlags & NIF_TIP) ic.tip.assign(n.szTip, wcsnlen(n.szTip, 128));
  if ((n.uFlags & NIF_STATE) && (n.dwStateMask & NIS_HIDDEN)) ic.hidden = (n.dwState & NIS_HIDDEN) != 0;
  if (n.uFlags & NIF_GUID) {
    ic.hasGuid = true;
    ic.guid = n.guidItem;
  }
  ic.owner = ToHwnd(n.hWnd);
  ic.id = n.uID;
  GetWindowThreadProcessId(ic.owner, &ic.pid);
  ic.stamp = ++t.stamps;
}

BOOL Handle(const TrayMessage& m) {
  std::lock_guard<std::mutex> lock(t.mu);
  auto it = std::find_if(t.icons.begin(), t.icons.end(), [&](const Icon& ic) { return Same(ic, m.nid); });
  switch (m.message) {
    case NIM_ADD:
      if (it == t.icons.end()) it = t.icons.insert(t.icons.end(), Icon{});
      Apply(*it, m.nid);
      break;
    case NIM_MODIFY:
      if (it == t.icons.end()) return FALSE;
      Apply(*it, m.nid);
      break;
    case NIM_DELETE:
      if (it == t.icons.end()) return FALSE;
      if (it->icon) DestroyIcon(it->icon);
      t.icons.erase(it);
      break;
    case NIM_SETVERSION:
      if (it == t.icons.end()) return FALSE;
      it->version = m.nid.uTimeoutOrVersion;
      return TRUE;
    default:
      return TRUE;
  }
  Changed();
  return TRUE;
}

LRESULT Forward(UINT msg, WPARAM wp, LPARAM lp) {
  HWND explorer = ExplorerTray();
  DWORD_PTR r = 0;
  if (explorer) SendMessageTimeoutW(explorer, msg, wp, lp, SMTO_ABORTIFHUNG, 2000, &r);
  return (LRESULT)r;
}

constexpr size_t kAppBarData = 40;

#pragma pack(push, 4)
struct AppBarData32 {
  DWORD cbSize;
  DWORD hWnd;
  UINT callback;
  UINT edge;
  RECT rc;
  LONGLONG lParam;
};
#pragma pack(pop)
static_assert(sizeof(AppBarData32) == kAppBarData);

struct LocalBar {
  HWND hwnd;
  UINT edge;
  RECT rc;
};
std::vector<LocalBar> localBars;

void SetWorkAreas() {
  EnumDisplayMonitors(
      nullptr, nullptr,
      [](HMONITOR mon, HDC, LPRECT, LPARAM) -> BOOL {
        MONITORINFO mi{sizeof mi};
        if (!GetMonitorInfoW(mon, &mi)) return TRUE;
        RECT w = mi.rcMonitor;
        for (const LocalBar& b : localBars) {
          if (!IsWindow(b.hwnd)) continue;
          const POINT mid{(b.rc.left + b.rc.right) / 2, (b.rc.top + b.rc.bottom) / 2};
          if (MonitorFromPoint(mid, MONITOR_DEFAULTTONEAREST) != mon) continue;
          switch (b.edge) {
            case ABE_BOTTOM: w.bottom = std::min(w.bottom, std::max(b.rc.top, w.top)); break;
            case ABE_TOP: w.top = std::max(w.top, std::min(b.rc.bottom, w.bottom)); break;
            case ABE_LEFT: w.left = std::max(w.left, std::min(b.rc.right, w.right)); break;
            case ABE_RIGHT: w.right = std::min(w.right, std::max(b.rc.left, w.left)); break;
          }
        }
        if (!EqualRect(&w, &mi.rcWork)) SystemParametersInfoW(SPI_SETWORKAREA, 0, &w, SPIF_SENDCHANGE);
        return TRUE;
      },
      0);
}

LRESULT LocalAppBar(DWORD abm, AppBarData32& d) {
  const HWND h = ToHwnd(d.hWnd);
  auto it = std::find_if(localBars.begin(), localBars.end(), [&](const LocalBar& b) { return b.hwnd == h; });
  switch (abm) {
    case ABM_NEW:
      if (it == localBars.end()) localBars.push_back({h, ABE_BOTTOM, {}});
      return TRUE;
    case ABM_REMOVE:
      if (it != localBars.end()) localBars.erase(it);
      SetWorkAreas();
      return TRUE;
    case ABM_QUERYPOS:
      return TRUE;
    case ABM_SETPOS:
      if (it == localBars.end()) it = localBars.insert(localBars.end(), {h, ABE_BOTTOM, {}});
      it->edge = d.edge;
      it->rc = d.rc;
      SetWorkAreas();
      return TRUE;
    case ABM_GETSTATE:
      return ABS_ALWAYSONTOP;
    case ABM_GETTASKBARPOS: {
      std::lock_guard<std::mutex> lock(t.mu);
      d.rc = t.barRect;
      d.edge = ABE_BOTTOM;
      return TRUE;
    }
    case ABM_ACTIVATE:
    case ABM_WINDOWPOSCHANGED:
    case ABM_SETSTATE:
      return TRUE;
  }
  return 0;
}

LRESULT AppBar(UINT msg, WPARAM wp, const COPYDATASTRUCT* cds) {
  HWND explorer = ExplorerTray();
  if (!explorer) {
    BYTE m[64];
    memcpy(m, cds->lpData, 64);
    DWORD abm = 0;
    memcpy(&abm, m + kAppBarData, 4);
    uint64_t shared64 = 0;
    memcpy(&shared64, m + 48, 8);
    HANDLE shared = (HANDLE)(ULONG_PTR)shared64;
    void* mine = shared ? SHLockShared(shared, GetCurrentProcessId()) : nullptr;
    AppBarData32 d{};
    memcpy(&d, mine ? mine : m, kAppBarData);
    LRESULT r = LocalAppBar(abm, d);
    if (mine) {
      memcpy(mine, &d, kAppBarData);
      SHUnlockShared(mine);
    }
    return r;
  }
  localBars.clear();
  DWORD explorerPid = 0;
  GetWindowThreadProcessId(explorer, &explorerPid);
  BYTE m[64];
  memcpy(m, cds->lpData, 64);
  uint64_t shared64 = 0;
  memcpy(&shared64, m + 48, 8);
  HANDLE shared = (HANDLE)(ULONG_PTR)shared64;
  void* mine = shared ? SHLockShared(shared, GetCurrentProcessId()) : nullptr;
  HANDLE theirs = mine ? SHAllocShared(mine, (DWORD)kAppBarData, explorerPid) : nullptr;
  if (theirs) {
    uint64_t h = (uint64_t)(ULONG_PTR)theirs;
    memcpy(m + 48, &h, 8);
  }
  COPYDATASTRUCT out{cds->dwData, 64, m};
  DWORD_PTR r = 0;
  SendMessageTimeoutW(explorer, msg, wp, (LPARAM)&out, SMTO_ABORTIFHUNG, 2000, &r);
  if (theirs) {
    if (void* answer = SHLockShared(theirs, explorerPid)) {
      memcpy(mine, answer, kAppBarData);
      SHUnlockShared(answer);
    }
    SHFreeShared(theirs, explorerPid);
  }
  if (mine) SHUnlockShared(mine);
  return (LRESULT)r;
}

LRESULT CALLBACK TrayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_COPYDATA: {
      auto* cds = (const COPYDATASTRUCT*)lp;
      if (!cds || !cds->lpData) return Forward(msg, wp, lp);
      if (cds->dwData == 1 && cds->cbData >= 2 * sizeof(DWORD) + offsetof(NotifyData32, szTip)) {
        TrayMessage m{};
        memcpy(&m, cds->lpData, std::min<size_t>(cds->cbData, sizeof m));
        if (m.signature != kTraySignature) return Forward(msg, wp, lp);
        BOOL ours = Handle(m);
        Forward(msg, wp, lp);
        return ours;
      }
      if (cds->dwData == 3 && cds->cbData >= sizeof(IconRectQuestion)) {
        IconRectQuestion q{};
        memcpy(&q, cds->lpData, sizeof q);
        NotifyData32 n{};
        n.hWnd = q.hWnd;
        n.uID = q.uID;
        n.guidItem = q.guidItem;
        if (!IsEqualGUID(q.guidItem, GUID_NULL)) n.uFlags = NIF_GUID;
        std::lock_guard<std::mutex> lock(t.mu);
        auto it = std::find_if(t.icons.begin(), t.icons.end(), [&](const Icon& ic) { return Same(ic, n); });
        if (it == t.icons.end()) return 0;
        RECT r = it->screen.right > it->screen.left ? it->screen : t.button;
        return q.message == 1 ? MAKELONG(r.left, r.top) : MAKELONG(r.right, r.bottom);
      }
      if (cds->dwData == 0 && cds->cbData >= 64) return AppBar(msg, wp, cds);
      return Forward(msg, wp, lp);
    }
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  if (msg == WM_COMMAND || (msg >= WM_USER && msg < WM_APP)) return Forward(msg, wp, lp);
  return DefWindowProcW(hwnd, msg, wp, lp);
}

void TrayThread(HANDLE ready) {
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSEXW wc{sizeof wc};
  wc.hInstance = inst;
  wc.lpfnWndProc = TrayProc;
  wc.lpszClassName = kTrayClass;
  RegisterClassExW(&wc);
  wc.lpfnWndProc = DefWindowProcW;
  wc.lpszClassName = L"TrayNotifyWnd";
  RegisterClassExW(&wc);
  t.wnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kTrayClass, L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
  if (t.wnd) {
    t.notify = CreateWindowExW(0, L"TrayNotifyWnd", L"", WS_CHILD, 0, 0, 0, 0, t.wnd, nullptr, inst, nullptr);
    ChangeWindowMessageFilterEx(t.wnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
  }
  SetEvent(ready);
  if (!t.wnd) return;
  MSG m;
  while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
}

void Broadcast() {
  t.broadcasting = true;
  SendNotifyMessageW(HWND_BROADCAST, RegisterWindowMessageW(L"TaskbarCreated"), 0, 0);
  t.broadcasting = false;
}

struct Cell {
  HWND owner = nullptr;
  UINT id = 0;
  bool hasGuid = false;
  GUID guid{};
  uint64_t stamp = 0;
  HICON pending = nullptr;
  ComPtr<ID2D1Bitmap> bmp;
  std::wstring tip;
  UINT callback = 0, version = 0;
  DWORD pid = 0;
};

struct Panel {
  HWND hwnd = nullptr;
  Surface surface;
  ComPtr<ID2D1SolidColorBrush> br;
  ComPtr<IDWriteTextFormat> fTip;
  bool open = false;
  float scale = 1, W = 0, H = 0;
  int cols = 1;
  std::vector<Cell> cells;
  int hover = -1, pressed = -1, focus = -1;
  bool keys = false;
  POINT anchor{};
} p;

bool SameCell(const Cell& c, const Icon& ic) {
  return c.hasGuid ? ic.hasGuid && IsEqualGUID(c.guid, ic.guid) : !ic.hasGuid && c.owner == ic.owner && c.id == ic.id;
}

void FreeCells() {
  for (Cell& c : p.cells)
    if (c.pending) DestroyIcon(c.pending);
  p.cells.clear();
}

std::wstring ProgramName(DWORD pid);

void SyncCells() {
  std::vector<Cell> next;
  std::lock_guard<std::mutex> lock(t.mu);
  for (auto it = t.icons.begin(); it != t.icons.end();) {
    if (IsWindow(it->owner)) { ++it; continue; }
    if (it->icon) DestroyIcon(it->icon);
    it = t.icons.erase(it);
  }
  for (const Icon& ic : t.icons) {
    if (ic.hidden || !ic.icon) continue;
    Cell c;
    auto old = std::find_if(p.cells.begin(), p.cells.end(), [&](const Cell& x) { return SameCell(x, ic); });
    if (old != p.cells.end()) c = std::move(*old);
    c.owner = ic.owner;
    c.id = ic.id;
    c.hasGuid = ic.hasGuid;
    c.guid = ic.guid;
    c.callback = ic.callback;
    c.version = ic.version;
    c.pid = ic.pid;
    c.tip = ic.tip;
    if (c.tip.empty()) c.tip = ProgramName(c.pid);
    if (c.stamp != ic.stamp || !c.bmp) {
      if (c.pending) DestroyIcon(c.pending);
      c.pending = CopyIcon(ic.icon);
      c.stamp = ic.stamp;
    }
    next.push_back(std::move(c));
  }
  for (Cell& c : p.cells)
    if (c.pending) DestroyIcon(c.pending);
  p.cells = std::move(next);
  if (p.hover >= (int)p.cells.size()) p.hover = -1;
  if (p.focus >= (int)p.cells.size()) p.focus = (int)p.cells.size() - 1;
}

int Rows() { return p.cells.empty() ? 0 : ((int)p.cells.size() + p.cols - 1) / p.cols; }
float GridLeft() { return (p.W - p.cols * kCell) / 2; }
D2D1_RECT_F CellRect(int i) {
  float x = GridLeft() + (i % p.cols) * kCell, y = kPad + (i / p.cols) * kCell;
  return D2D1::RectF(x, y, x + kCell, y + kCell);
}

void Layout() {
  const int n = (int)p.cells.size();
  p.cols = std::clamp(n, 1, kMaxCols);
  p.W = std::max(kMinW, p.cols * kCell + 2 * kPad);
  p.H = (n ? kPad + Rows() * kCell + 4 : 52) + kFooter;
  int w = (int)std::lround(p.W * p.scale), h = (int)std::lround(p.H * p.scale);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromPoint(p.anchor, MONITOR_DEFAULTTOPRIMARY), &mi);
  int x = std::clamp((int)p.anchor.x - w / 2, (int)mi.rcWork.left + 8, (int)mi.rcWork.right - 8 - w);
  int y = p.anchor.y - h;
  SetWindowPos(p.hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
  std::lock_guard<std::mutex> lock(t.mu);
  for (Icon& ic : t.icons) {
    ic.screen = {};
    for (int i = 0; i < n; ++i) {
      if (!SameCell(p.cells[i], ic)) continue;
      D2D1_RECT_F r = CellRect(i);
      ic.screen = {x + (LONG)std::lround(r.left * p.scale), y + (LONG)std::lround(r.top * p.scale),
                   x + (LONG)std::lround(r.right * p.scale), y + (LONG)std::lround(r.bottom * p.scale)};
    }
  }
}

std::wstring ProgramName(DWORD pid) {
  std::wstring name;
  HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!proc) return name;
  wchar_t path[MAX_PATH];
  DWORD n = MAX_PATH;
  if (QueryFullProcessImageNameW(proc, 0, path, &n)) {
    DWORD size = GetFileVersionInfoSizeW(path, nullptr);
    std::vector<BYTE> info(size);
    struct Lang { WORD lang, page; }* langs = nullptr;
    UINT len = 0;
    if (size && GetFileVersionInfoW(path, 0, size, info.data()) &&
        VerQueryValueW(info.data(), L"\\VarFileInfo\\Translation", (void**)&langs, &len) && len >= sizeof(Lang)) {
      wchar_t key[64];
      swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\FileDescription", langs[0].lang, langs[0].page);
      wchar_t* desc = nullptr;
      if (VerQueryValueW(info.data(), key, (void**)&desc, &len) && desc && *desc) name = desc;
    }
    if (name.empty()) {
      name = wcsrchr(path, L'\\') ? wcsrchr(path, L'\\') + 1 : path;
      if (size_t dot = name.rfind(L'.'); dot != std::wstring::npos) name.resize(dot);
    }
  }
  CloseHandle(proc);
  return name;
}

std::wstring OneLine(std::wstring s) {
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == L'\r' && i + 1 < s.size() && s[i + 1] == L'\n') s.erase(i + 1, 1);
    if (s[i] == L'\r' || s[i] == L'\n') s.replace(i, 1, L"  ·  ");
  }
  return s;
}

void Paint() {
  if (!p.open) return;
  Gfx& gfx = BarGfx();
  ID2D1DeviceContext* dc = p.surface.Begin(gfx, p.scale);
  if (!dc) return;
  if (!p.br) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &p.br);
  if (!p.fTip && gfx.dwrite) {
    gfx.dwrite->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                 DWRITE_FONT_STRETCH_NORMAL, 12, L"", &p.fTip);
    p.fTip->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    p.fTip->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    p.fTip->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    gfx.dwrite->CreateEllipsisTrimmingSign(p.fTip.Get(), &sign);
    p.fTip->SetTrimming(&trim, sign.Get());
  }
  ID2D1SolidColorBrush* br = p.br.Get();
  const bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x18181f) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    br->SetColor(Rgba(0x14141a, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, p.W, p.H), br);
  }
  for (int i = 0; i < (int)p.cells.size(); ++i) {
    Cell& c = p.cells[i];
    if (c.pending) {
      c.bmp = BitmapFromIcon(dc, gfx.wic.Get(), c.pending);
      DestroyIcon(c.pending);
      c.pending = nullptr;
    }
    D2D1_RECT_F r = CellRect(i);
    D2D1_RECT_F in = D2D1::RectF(r.left + 3, r.top + 3, r.right - 3, r.bottom - 3);
    const bool hot = i == p.hover || (p.keys && i == p.focus);
    if (hot || i == p.pressed) {
      br->SetColor(Rgba(0xffffff, i == p.pressed ? 0.05f : 0.09f));
      dc->FillRoundedRectangle(D2D1::RoundedRect(in, 7, 7), br);
    }
    if (p.keys && i == p.focus) {
      br->SetColor(Rgba(g_theme.accent, 0.9f));
      dc->DrawRoundedRectangle(D2D1::RoundedRect(in, 7, 7), br, 1.5f);
    }
    if (c.bmp) {
      const float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2 + (i == p.pressed ? 1 : 0);
      dc->DrawBitmap(c.bmp.Get(), D2D1::RectF(cx - kIcon / 2, cy - kIcon / 2, cx + kIcon / 2, cy + kIcon / 2), 1,
                     D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
  }
  const float top = p.H - kFooter;
  br->SetColor(Rgba(0xffffff, 0.07f));
  dc->FillRectangle(D2D1::RectF(0, top, p.W, top + 1), br);
  int shown = p.hover >= 0 ? p.hover : p.keys ? p.focus : -1;
  std::wstring text = p.cells.empty() ? L"No tray icons" : shown >= 0 ? OneLine(p.cells[shown].tip) : L"Notification area";
  br->SetColor(shown >= 0 ? Rgba(0xececf1) : Rgba(0x8a8a98));
  if (p.fTip) dc->DrawTextW(text.c_str(), (UINT32)text.size(), p.fTip.Get(), D2D1::RectF(kPad + 4, top + 1, p.W - kPad - 4, p.H), br);
  if (!p.surface.End()) {
    p.surface.Reset();
    p.br.Reset();
    for (Cell& c : p.cells) c.bmp.Reset();
  }
}

int HitCell(float x, float y) {
  for (int i = 0; i < (int)p.cells.size(); ++i) {
    D2D1_RECT_F r = CellRect(i);
    if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return i;
  }
  return -1;
}

void Send(const Cell& c, UINT event, POINT at) {
  if (!c.callback || !IsWindow(c.owner)) return;
  if (c.version >= 4) SendNotifyMessageW(c.owner, c.callback, MAKEWPARAM(at.x, at.y), MAKELPARAM(event, c.id));
  else SendNotifyMessageW(c.owner, c.callback, c.id, event);
}

void ClickCell(int i, UINT kind, POINT at) {
  if (i < 0 || i >= (int)p.cells.size()) return;
  const Cell c = p.cells[i];
  AllowSetForegroundWindow(c.pid);
  if (kind == WM_RBUTTONUP) {
    Send(c, WM_RBUTTONDOWN, at);
    Send(c, WM_RBUTTONUP, at);
    if (c.version >= 3) Send(c, WM_CONTEXTMENU, at);
  } else if (kind == WM_LBUTTONDBLCLK) {
    Send(c, WM_LBUTTONDBLCLK, at);
    Send(c, WM_LBUTTONUP, at);
  } else if (kind == WM_KEYDOWN) {
    if (c.version >= 3) Send(c, NIN_KEYSELECT, at);
    else {
      Send(c, WM_LBUTTONDOWN, at);
      Send(c, WM_LBUTTONUP, at);
    }
  } else {
    Send(c, WM_LBUTTONDOWN, at);
    Send(c, WM_LBUTTONUP, at);
    if (c.version >= 3) Send(c, NIN_SELECT, at);
  }
}

POINT CellCentre(int i) {
  RECT w;
  GetWindowRect(p.hwnd, &w);
  D2D1_RECT_F r = CellRect(i);
  return POINT{w.left + (LONG)std::lround((r.left + r.right) / 2 * p.scale), w.top + (LONG)std::lround((r.top + r.bottom) / 2 * p.scale)};
}

void Close() {
  if (!p.open) return;
  p.open = false;
  ShowWindow(p.hwnd, SW_HIDE);
  p.surface.Reset();
  p.br.Reset();
  p.fTip.Reset();
  FreeCells();
  {
    std::lock_guard<std::mutex> lock(t.mu);
    for (Icon& ic : t.icons) ic.screen = {};
  }
  if (t.bar) PostMessageW(t.bar, WM_APP_BAR_PAINT, 1, 0);
}

void MoveFocus(int dx, int dy) {
  const int n = (int)p.cells.size();
  if (!n) return;
  p.keys = true;
  if (p.focus < 0) p.focus = 0;
  else p.focus = std::clamp(p.focus + dx + dy * p.cols, 0, n - 1);
  Paint();
}

void LogIcons() {
  static const bool on = GetEnvironmentVariableW(L"UMBRA_TRAY_LOG", nullptr, 0) > 0;
  if (!on) return;
  std::wstring out;
  {
    std::lock_guard<std::mutex> lock(t.mu);
    for (const Icon& ic : t.icons) {
      wchar_t line[512], guid[40] = L"";
      if (ic.hasGuid) StringFromGUID2(ic.guid, guid, 40);
      swprintf_s(line, L"%-28s id %-5u %s v%u%s%s  \"%s\"\n", ProgramName(ic.pid).c_str(), ic.id, guid, ic.version,
                 ic.hidden ? L" hidden" : L"", ic.icon ? L"" : L" no-icon", OneLine(ic.tip).c_str());
      out += line;
    }
  }
  SYSTEMTIME st;
  GetLocalTime(&st);
  wchar_t head[64];
  swprintf_s(head, L"--- %02d:%02d:%02d.%03d\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
  FILE* f = nullptr;
  if (_wfopen_s(&f, (ShellDataDir() + L"\\tray.log").c_str(), L"a, ccs=UTF-8") || !f) return;
  fputws(head, f);
  fputws(out.c_str(), f);
  fclose(f);
}

LRESULT CALLBACK PanelProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  const float x = GET_X_LPARAM(lp) / p.scale, y = GET_Y_LPARAM(lp) / p.scale;
  switch (msg) {
    case WM_TRAY_CHANGED:
      t.changePosted = false;
      LogIcons();
      if (p.open) {
        SyncCells();
        Layout();
        Paint();
      }
      return 0;
    case WM_ACTIVATE:
      if (LOWORD(wp) == WA_INACTIVE) Close();
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_ACTIVATE;
    case WM_MOUSEMOVE: {
      int h = HitCell(x, y);
      if (h != p.hover) {
        p.hover = h;
        p.keys = false;
        if (h >= 0) {
          POINT at;
          GetCursorPos(&at);
          Send(p.cells[h], WM_MOUSEMOVE, at);
        }
        Paint();
      }
      TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd, 0};
      TrackMouseEvent(&tme);
      return 0;
    }
    case WM_MOUSELEAVE:
      if (p.hover >= 0 || p.pressed >= 0) {
        p.hover = p.pressed = -1;
        Paint();
      }
      return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
      p.pressed = HitCell(x, y);
      Paint();
      return 0;
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_LBUTTONDBLCLK: {
      int h = HitCell(x, y);
      bool was = h >= 0 && (h == p.pressed || msg == WM_LBUTTONDBLCLK);
      p.pressed = -1;
      Paint();
      if (was) {
        POINT at;
        GetCursorPos(&at);
        ClickCell(h, msg, at);
      }
      return 0;
    }
    case WM_KEYDOWN:
      switch (wp) {
        case VK_ESCAPE: Close(); break;
        case VK_LEFT: MoveFocus(-1, 0); break;
        case VK_RIGHT: MoveFocus(1, 0); break;
        case VK_UP: MoveFocus(0, -1); break;
        case VK_DOWN: MoveFocus(0, 1); break;
        case VK_HOME: p.keys = true; p.focus = 0; Paint(); break;
        case VK_END: p.keys = true; p.focus = (int)p.cells.size() - 1; Paint(); break;
        case VK_RETURN:
        case VK_SPACE:
          if (p.focus >= 0) ClickCell(p.focus, WM_KEYDOWN, CellCentre(p.focus));
          break;
        case VK_APPS:
          if (p.focus >= 0) ClickCell(p.focus, WM_RBUTTONUP, CellCentre(p.focus));
          break;
        case VK_F10:
          if (GetKeyState(VK_SHIFT) < 0 && p.focus >= 0) ClickCell(p.focus, WM_RBUTTONUP, CellCentre(p.focus));
          break;
      }
      return 0;
    case WM_SYSKEYDOWN:
      if (wp == VK_F4) Close();
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

std::wstring KeptDir() {
  std::wstring d = ShellDataDir() + L"\\tray";
  CreateDirectoryW(d.c_str(), nullptr);
  return d;
}

std::wstring Escape(const std::wstring& s) {
  std::wstring o;
  for (wchar_t c : s) {
    if (c == L'\\') o += L"\\\\";
    else if (c == L'\n') o += L"\\n";
    else if (c == L'\r') o += L"\\r";
    else if (c == L'\t') o += L"\\t";
    else o += c;
  }
  return o;
}

std::wstring Unescape(const std::wstring& s) {
  std::wstring o;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] != L'\\' || i + 1 == s.size()) { o += s[i]; continue; }
    wchar_t c = s[++i];
    o += c == L'n' ? L'\n' : c == L'r' ? L'\r' : c == L't' ? L'\t' : c;
  }
  return o;
}

HICON IconFromPng(IWICImagingFactory* wic, const std::wstring& path) {
  ComPtr<IWICBitmapSource> src = LoadPng(wic, path), bgra;
  UINT w = 0, h = 0;
  if (!src || FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppBGRA, src.Get(), &bgra)) || FAILED(bgra->GetSize(&w, &h)) || !w || !h ||
      w > 256 || h > 256)
    return nullptr;
  BITMAPV5HEADER bh{};
  bh.bV5Size = sizeof bh;
  bh.bV5Width = (LONG)w;
  bh.bV5Height = -(LONG)h;
  bh.bV5Planes = 1;
  bh.bV5BitCount = 32;
  bh.bV5Compression = BI_BITFIELDS;
  bh.bV5RedMask = 0x00ff0000;
  bh.bV5GreenMask = 0x0000ff00;
  bh.bV5BlueMask = 0x000000ff;
  bh.bV5AlphaMask = 0xff000000;
  void* bits = nullptr;
  HDC screen = GetDC(nullptr);
  HBITMAP color = CreateDIBSection(screen, (BITMAPINFO*)&bh, DIB_RGB_COLORS, &bits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (!color) return nullptr;
  HICON icon = nullptr;
  if (SUCCEEDED(bgra->CopyPixels(nullptr, w * 4, w * h * 4, (BYTE*)bits))) {
    HBITMAP mask = CreateBitmap((int)w, (int)h, 1, 1, nullptr);
    ICONINFO ii{TRUE, 0, 0, mask, color};
    icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
  }
  DeleteObject(color);
  return icon;
}

void SaveKept() {
  IWICImagingFactory* wic = BarGfx().wic.Get();
  if (!wic) return;
  const std::wstring dir = KeptDir();
  WIN32_FIND_DATAW fd;
  HANDLE f = FindFirstFileW((dir + L"\\*.png").c_str(), &fd);
  if (f != INVALID_HANDLE_VALUE) {
    do DeleteFileW((dir + L"\\" + fd.cFileName).c_str());
    while (FindNextFileW(f, &fd));
    FindClose(f);
  }
  std::wstring list;
  int n = 0;
  std::lock_guard<std::mutex> lock(t.mu);
  for (const Icon& ic : t.icons) {
    if (!IsWindow(ic.owner)) continue;
    std::wstring png = L"-";
    ComPtr<IWICBitmap> bmp;
    if (ic.icon && SUCCEEDED(wic->CreateBitmapFromHICON(ic.icon, &bmp)) &&
        SavePng(wic, bmp.Get(), dir + L"\\" + std::to_wstring(n) + L".png"))
      png = std::to_wstring(n) + L".png";
    wchar_t guid[40] = L"-", line[200];
    if (ic.hasGuid) StringFromGUID2(ic.guid, guid, 40);
    swprintf_s(line, L"%llu\t%lu\t%u\t%s\t%u\t%u\t%d\t%s\t", (unsigned long long)(ULONG_PTR)ic.owner, ic.pid, ic.id, guid, ic.callback,
               ic.version, ic.hidden ? 1 : 0, png.c_str());
    list += line + Escape(ic.tip) + L"\n";
    ++n;
  }
  WriteUtf8File(dir + L"\\icons.txt", list);
}

void LoadKept() {
  IWICImagingFactory* wic = BarGfx().wic.Get();
  if (!wic) return;
  const std::wstring dir = KeptDir();
  const std::wstring text = ReadUtf8File(dir + L"\\icons.txt");
  std::lock_guard<std::mutex> lock(t.mu);
  for (size_t at = 0; at < text.size();) {
    size_t end = text.find(L'\n', at);
    if (end == std::wstring::npos) end = text.size();
    std::vector<std::wstring> f;
    for (size_t a = at; a <= end;) {
      size_t tab = text.find(L'\t', a);
      if (tab == std::wstring::npos || tab > end) tab = end;
      f.push_back(text.substr(a, tab - a));
      a = tab + 1;
      if (f.size() == 8) {
        f.push_back(text.substr(a, end > a ? end - a : 0));
        break;
      }
    }
    at = end + 1;
    if (f.size() < 9) continue;
    Icon ic;
    ic.owner = (HWND)(ULONG_PTR)_wcstoui64(f[0].c_str(), nullptr, 10);
    DWORD pid = 0;
    if (!IsWindow(ic.owner) || !GetWindowThreadProcessId(ic.owner, &pid) || pid != wcstoul(f[1].c_str(), nullptr, 10)) continue;
    ic.pid = pid;
    ic.id = wcstoul(f[2].c_str(), nullptr, 10);
    ic.hasGuid = f[3] != L"-" && SUCCEEDED(CLSIDFromString(f[3].c_str(), &ic.guid));
    ic.callback = wcstoul(f[4].c_str(), nullptr, 10);
    ic.version = wcstoul(f[5].c_str(), nullptr, 10);
    ic.hidden = f[6] == L"1";
    if (f[7] != L"-") ic.icon = IconFromPng(wic, dir + L"\\" + f[7]);
    ic.tip = Unescape(f[8]);
    ic.stamp = ++t.stamps;
    auto same = [&](const Icon& x) { return ic.hasGuid ? x.hasGuid && IsEqualGUID(x.guid, ic.guid) : !x.hasGuid && x.owner == ic.owner && x.id == ic.id; };
    if (std::none_of(t.icons.begin(), t.icons.end(), same)) t.icons.push_back(std::move(ic));
    else if (ic.icon) DestroyIcon(ic.icon);
  }
}

}

HWND ExplorerTray() {
  for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, kTrayClass, nullptr));) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != GetCurrentProcessId()) return h;
  }
  return nullptr;
}

bool TrayStart(HWND bar) {
  t.bar = bar;
  if (t.wnd) return true;
  HINSTANCE inst = GetModuleHandleW(nullptr);
  if (!p.hwnd) {
    WNDCLASSEXW wc{sizeof wc};
    wc.style = CS_DBLCLKS;
    wc.hInstance = inst;
    wc.lpfnWndProc = PanelProc;
    wc.lpszClassName = L"UmbraTrayPanel";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    p.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP, L"UmbraTrayPanel", L"Umbra tray", WS_POPUP, 0, 0, 10,
                             10, nullptr, nullptr, inst, nullptr);
    if (!p.hwnd) return false;
    p.surface.hwnd = p.hwnd;
    ApplyBackdrop(p.hwnd, true);
    t.panel = p.hwnd;
  }
  HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  t.thread = std::thread(TrayThread, ready);
  WaitForSingleObject(ready, 5000);
  CloseHandle(ready);
  if (!t.wnd) {
    if (t.thread.joinable()) t.thread.join();
    return false;
  }
  LoadKept();
  Changed();
  TrayKeepFirst();
  Broadcast();
  return true;
}

void TrayStop() {
  TrayPanelClose();
  if (t.wnd) {
    SaveKept();
    PostMessageW(t.wnd, WM_CLOSE, 0, 0);
    if (t.thread.joinable()) t.thread.join();
    t.wnd = t.notify = nullptr;
    if (!localBars.empty()) {
      localBars.clear();
      SetWorkAreas();
    }
  }
  std::lock_guard<std::mutex> lock(t.mu);
  for (Icon& ic : t.icons)
    if (ic.icon) DestroyIcon(ic.icon);
  t.icons.clear();
}

bool TrayActive() { return t.wnd != nullptr; }
bool TrayBroadcasting() { return t.broadcasting; }

void TrayKeepFirst() {
  if (t.wnd && FindWindowW(kTrayClass, nullptr) != t.wnd)
    SetWindowPos(t.wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

void TrayExplorerRestarted() {
  if (!t.wnd) return;
  TrayKeepFirst();
  Broadcast();
}

void TrayPlace(const RECT& bar, const RECT& button) {
  if (!t.wnd) return;
  {
    std::lock_guard<std::mutex> lock(t.mu);
    t.barRect = bar;
    if (EqualRect(&t.button, &button)) return;
    t.button = button;
  }
  SetWindowPos(t.wnd, nullptr, bar.left, bar.top, bar.right - bar.left, bar.bottom - bar.top,
               SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
  if (t.notify)
    SetWindowPos(t.notify, nullptr, button.left - bar.left, button.top - bar.top, button.right - button.left, button.bottom - button.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

void TrayPanelToggle(POINT anchor) {
  if (p.open) {
    Close();
    return;
  }
  if (!p.hwnd) return;
  p.open = true;
  p.anchor = anchor;
  p.scale = GetDpiForWindow(t.bar ? t.bar : p.hwnd) / 96.f;
  p.hover = p.pressed = -1;
  p.focus = 0;
  p.keys = false;
  SyncCells();
  Layout();
  p.surface.enter = 10;
  ShowWindow(p.hwnd, SW_SHOWNA);
  SetForegroundWindow(p.hwnd);
  Paint();
}

bool TrayPanelOpen() { return p.open; }
void TrayPanelClose() { Close(); }

void TrayApplyTheme() {
  if (!p.hwnd) return;
  ApplyBackdrop(p.hwnd, true);
  Paint();
}
