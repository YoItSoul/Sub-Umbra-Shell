#include "shell.h"
#include "version.h"
#include <psapi.h>
#include <taskschd.h>
#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "oleaut32.lib")

namespace {

constexpr wchar_t kClass[] = L"UmbraShellSettings";
constexpr wchar_t kTask[] = L"Umbra Shell";
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

constexpr float kW = 620, kTitleH = 44, kCapW = 46, kCapH = 32, kPad = 24, kRowH = 64, kHeadH = 44, kFootH = 48;
constexpr float kToggleW = 40, kToggleH = 20, kSegW = 92, kSegH = 30, kButtonW = 92, kButtonH = 30;

enum Id { kNone = 0, kClose, kMinimize, kBar, kFloating, kDocked, kAutoHide, kClock, kQuick, kStartup, kOpenFile, kQuit, kAutoUpdate, kUpdate, kLayouts, kLayoutFill, kSystemPopups, kWithoutExplorer, kLayoutHover, kFilesApp, kAllDisplays };

struct Control {
  int id;
  D2D1_RECT_F r;
  bool enabled;
};

struct Win {
  HWND hwnd = nullptr;
  float scale = 1;
  Gfx& gfx = BarGfx();
  Surface surface;
  ComPtr<ID2D1SolidColorBrush> br;
  ComPtr<IDWriteTextFormat> fTitle, fHead, fLabel, fDesc, fGlyph, fButtonCenter;
  ComPtr<ID2D1Bitmap> logo;
  ShellSettings s;
  bool startup = false;
  std::vector<Control> controls;
  int hover = kNone, pressed = kNone, focus = kNone;
  bool keyboard = false;
};
std::unique_ptr<Win> w;

ComPtr<IRegisteredTask> FindTask() {
  ComPtr<ITaskService> svc;
  ComPtr<ITaskFolder> folder;
  ComPtr<IRegisteredTask> task;
  if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&svc)))) return task;
  VARIANT none{};
  if (FAILED(svc->Connect(none, none, none, none))) return task;
  BSTR root = SysAllocString(L"\\"), name = SysAllocString(kTask);
  if (SUCCEEDED(svc->GetFolder(root, &folder))) folder->GetTask(name, &task);
  SysFreeString(root);
  SysFreeString(name);
  return task;
}

bool StartupOn() {
  if (ComPtr<IRegisteredTask> t = FindTask()) {
    VARIANT_BOOL on = VARIANT_FALSE;
    t->get_Enabled(&on);
    return on == VARIANT_TRUE;
  }
  return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kTask, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

void SetStartup(bool on) {
  if (ComPtr<IRegisteredTask> t = FindTask()) {
    t->put_Enabled(on ? VARIANT_TRUE : VARIANT_FALSE);
    return;
  }
  if (on) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring v = L"\"" + std::wstring(exe) + L"\"";
    RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kTask, REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
  } else {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kTask);
  }
}

bool AutoHideOn() { return w->s.autoHide.empty() ? BarAutoHide() : w->s.autoHide == L"on"; }

bool IsOn(int id) {
  switch (id) {
    case kBar: return w->s.bar;
    case kFloating: return w->s.floating;
    case kDocked: return !w->s.floating;
    case kAutoHide: return AutoHideOn();
    case kAllDisplays: return w->s.allDisplays;
    case kClock: return w->s.clock;
    case kQuick: return w->s.quickSettings;
    case kStartup: return w->startup;
    case kAutoUpdate: return w->s.autoUpdate;
    case kLayouts: return w->s.layouts;
    case kLayoutFill: return w->s.layoutFill;
    case kLayoutHover: return w->s.layoutHover;
    case kSystemPopups: return w->s.systemPopups;
    case kFilesApp: return w->s.filesApp;
    case kWithoutExplorer: return w->s.withoutExplorer;
  }
  return false;
}

void Reload() {
  w->s = LoadShellSettings();
  w->startup = StartupOn();
}

size_t PrivateMB() {
  PROCESS_MEMORY_COUNTERS_EX pm{sizeof pm};
  GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
  return (pm.PrivateUsage + (1 << 19)) >> 20;
}

struct Painter {
  ID2D1DeviceContext* dc;
  float y = kTitleH;
  int rowsInCard = 0;

  void Text(const std::wstring& t, IDWriteTextFormat* f, D2D1_RECT_F r, D2D1_COLOR_F c) {
    if (!dc) return;
    w->br->SetColor(c);
    dc->DrawTextW(t.c_str(), (UINT32)t.size(), f, r, w->br.Get());
  }
  void Fill(D2D1_RECT_F r, float radius, D2D1_COLOR_F c) {
    if (!dc) return;
    w->br->SetColor(c);
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), w->br.Get());
  }
  void Ring(int id, D2D1_RECT_F r, float radius) {
    if (!dc || !w->keyboard || w->focus != id) return;
    w->br->SetColor(D2D1::ColorF(1, 1, 1, 0.9f));
    D2D1_RECT_F o = D2D1::RectF(r.left - 3, r.top - 3, r.right + 3, r.bottom + 3);
    dc->DrawRoundedRectangle(D2D1::RoundedRect(o, radius + 3, radius + 3), w->br.Get(), 1.5f);
  }

  void Section(const wchar_t* title, int rows) {
    y += 8;
    Text(title, w->fHead.Get(), D2D1::RectF(kPad + 2, y, kW - kPad, y + kHeadH - 8), Rgba(0xececf1));
    y += kHeadH - 8;
    Fill(D2D1::RectF(kPad, y, kW - kPad, y + rows * kRowH), 8, Rgba(0xffffff, 0.045f));
    rowsInCard = 0;
  }

  float Row(const wchar_t* label, const wchar_t* desc, bool enabled, float reserve = 130) {
    D2D1_RECT_F r = D2D1::RectF(kPad, y, kW - kPad, y + kRowH);
    if (rowsInCard > 0) Fill(D2D1::RectF(r.left + 16, y, r.right - 16, y + 1), 0, Rgba(0xffffff, 0.06f));
    const float a = enabled ? 1.f : 0.4f;
    Text(label, w->fLabel.Get(), D2D1::RectF(r.left + 18, y + 12, r.right - reserve, y + 34), Rgba(0xececf1, a));
    Text(desc, w->fDesc.Get(), D2D1::RectF(r.left + 18, y + 33, r.right - reserve, y + 53), Rgba(0x9a9aa8, a));
    ++rowsInCard;
    float mid = y + kRowH / 2;
    y += kRowH;
    return mid;
  }
  void EndCard() { y += 4; }

  void Toggle(int id, float mid, bool enabled) {
    const float right = kW - kPad - 18;
    D2D1_RECT_F r = D2D1::RectF(right - kToggleW, mid - kToggleH / 2, right, mid + kToggleH / 2);
    w->controls.push_back({id, D2D1::RectF(r.left - 6, mid - 16, r.right + 6, mid + 16), enabled});
    if (!dc) return;
    const bool on = IsOn(id), hot = enabled && w->hover == id;
    const float a = enabled ? 1.f : 0.4f;
    const float rad = kToggleH / 2;
    if (on) {
      Fill(r, rad, Rgba(g_theme.accent, a * (hot ? 0.9f : 1.f)));
    } else {
      Fill(r, rad, Rgba(0xffffff, hot ? 0.08f : 0.03f));
      w->br->SetColor(Rgba(0xffffff, 0.55f * a));
      dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad, rad),
                               w->br.Get(), 1);
    }
    const float knob = hot ? 7.f : 6.f, cx = on ? r.right - rad : r.left + rad;
    w->br->SetColor(on ? Rgba(0xffffff, a) : Rgba(0xd0d0da, a));
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, mid), knob, knob), w->br.Get());
    Ring(id, r, rad);
  }

  void Segments(float mid, bool enabled) {
    const float right = kW - kPad - 18, left = right - 2 * kSegW - 4;
    Fill(D2D1::RectF(left, mid - kSegH / 2 - 2, right, mid + kSegH / 2 + 2), 8, Rgba(0xffffff, 0.05f));
    const struct { int id; const wchar_t* text; } segs[] = {{kFloating, L"Floating"}, {kDocked, L"Docked"}};
    for (int i = 0; i < 2; ++i) {
      D2D1_RECT_F r = D2D1::RectF(left + 2 + i * kSegW, mid - kSegH / 2, left + 2 + (i + 1) * kSegW, mid + kSegH / 2);
      w->controls.push_back({segs[i].id, r, enabled});
      const bool on = IsOn(segs[i].id), hot = enabled && w->hover == segs[i].id;
      const float a = enabled ? 1.f : 0.4f;
      if (on) Fill(r, 6, Rgba(g_theme.accent, a));
      else if (hot) Fill(r, 6, Rgba(0xffffff, 0.07f));
      Text(segs[i].text, w->fButtonCenter.Get(), r, on ? Rgba(0xffffff, a) : Rgba(0xc9c9d3, a));
      Ring(segs[i].id, r, 6);
    }
  }

  void Button(int id, const wchar_t* text, float mid, bool danger = false) {
    const float right = kW - kPad - 18;
    D2D1_RECT_F r = D2D1::RectF(right - kButtonW, mid - kButtonH / 2, right, mid + kButtonH / 2);
    w->controls.push_back({id, r, true});
    const bool hot = w->hover == id, down = hot && w->pressed == id;
    Fill(r, 6, danger && hot ? Rgba(0xc42b1c, down ? 0.75f : 0.9f) : Rgba(0xffffff, down ? 0.05f : hot ? 0.12f : 0.08f));
    Text(text, w->fButtonCenter.Get(), r, Rgba(0xececf1));
    Ring(id, r, 6);
  }

  void Theme(float mid) {
    const float right = kW - kPad - 18;
    const wchar_t* name = g_theme.backdrop == L"micaalt" ? L"Mica Alt" : g_theme.backdrop == L"acrylic" ? L"Acrylic"
                        : g_theme.backdrop == L"solid" ? L"Solid" : L"Mica";
    wchar_t hex[16];
    swprintf_s(hex, L"#%06X", g_theme.accent);
    std::wstring t = std::wstring(name) + L"  ·  " + hex;
    Text(t, w->fDesc.Get(), D2D1::RectF(right - 180, mid - 10, right - 26, mid + 10), Rgba(0xc9c9d3));
    if (!dc) return;
    w->br->SetColor(Rgba(g_theme.accent));
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(right - 9, mid), 9, 9), w->br.Get());
  }

  void Title() {
    if (dc && w->logo) dc->DrawBitmap(w->logo.Get(), D2D1::RectF(16, 14, 32, 30), 1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    Text(L"Umbra Shell settings", w->fTitle.Get(), D2D1::RectF(42, 0, kW - 2 * kCapW, kCapH + 12), Rgba(0xc9c9d3));
    const struct { int id; wchar_t glyph; } caps[] = {{kMinimize, L''}, {kClose, L''}};
    for (int i = 0; i < 2; ++i) {
      D2D1_RECT_F r = D2D1::RectF(kW - (2 - i) * kCapW, 0, kW - (1 - i) * kCapW, kCapH);
      w->controls.push_back({caps[i].id, r, true});
      if (w->hover == caps[i].id) Fill(r, 0, caps[i].id == kClose ? Rgba(0xc42b1c) : Rgba(0xffffff, 0.08f));
      Text(std::wstring(1, caps[i].glyph), w->fGlyph.Get(), r, Rgba(0xececf1));
    }
  }

  void Page() {
    w->controls.clear();
    Title();
    const bool bar = w->s.bar;

    Section(L"Bar", 4);
    Toggle(kBar, Row(L"Show the bar", L"Umbra's bar in place of Windows' taskbar", true), true);
    Segments(Row(L"Style", L"Floating above the screen's edge, or docked against it", bar, 230), bar);
    Toggle(kAutoHide, Row(L"Auto-hide", L"Slides away until the pointer reaches the bottom edge", bar), bar);
    Toggle(kAllDisplays, Row(L"On every display", L"A bar on each of your other displays too, while auto-hide is off", bar), bar);
    EndCard();

    Section(L"Modules", 2);
    Toggle(kClock, Row(L"Clock", L"The time and date on the bar; click for a calendar", bar), bar);
    Toggle(kQuick, Row(L"Quick settings", L"Volume, Wi-Fi, Bluetooth and brightness in one panel", bar), bar);
    EndCard();

    Section(L"Windows", 5);
    Toggle(kLayouts, Row(L"Window layouts", L"Drag a window to the top for split screen, thirds or quarters; Win+arrows, Win+Z", true), true);
    Toggle(kLayoutHover, Row(L"Layouts from the maximize button", L"Rest the pointer on a window's maximize button to pick a layout", w->s.layouts), w->s.layouts);
    Toggle(kLayoutFill, Row(L"Fill the rest of the layout", L"After placing a window, offer your other windows for the empty spaces", w->s.layouts), w->s.layouts);
    Toggle(kSystemPopups, Row(L"Volume, quick settings and Win+X", L"Umbra's own volume pop-up, Win+A and Win+X menu in place of Windows'", true), true);
    Toggle(kFilesApp, Row(L"Umbra Files", L"Folders open in Umbra's file manager: Win+E, the Umbra menu and search", true), true);
    EndCard();

    Section(L"Startup and look", 2);
    Toggle(kStartup, Row(L"Start with Windows", L"Starts when you sign in, beside Explorer", true), true);
    Theme(Row(L"Theme", L"Follows the Umbra browser: change it in Umbra's settings", true, 230));
    EndCard();

    Section(L"Umbra Shell", 4);
    Toggle(kAutoUpdate, Row(L"Automatic updates", L"New versions install themselves when you lock your PC", true), true);
    {
      const std::wstring next = UpdateReady(), said = UpdateNote();
      const bool index = next.empty() && UpdateIndexStale();
      const std::wstring label = L"Version " SHELL_VERSION_WSTR;
      const std::wstring desc = !next.empty() ? L"Version " + next + L" is ready"
                              : index ? L"File search has an update. Windows will ask to allow it."
                              : !said.empty() ? said : L"Sub Umbra Shell";
      Button(kUpdate, !next.empty() ? L"Restart" : index ? L"Update" : L"Check", Row(label.c_str(), desc.c_str(), true));
    }
    Button(kOpenFile, L"Open", Row(L"Settings file", L"settings.json, as text", true));
    Button(kQuit, L"Quit", Row(L"Quit Umbra Shell", L"Start and the taskbar go back to Windows until you sign in again", true), true);
    EndCard();

    wchar_t foot[96];
    swprintf_s(foot, L"Umbra Shell is using %zu MB of memory", PrivateMB());
    Text(foot, w->fDesc.Get(), D2D1::RectF(kPad + 2, y + 6, kW - kPad, y + 30), Rgba(0x7a7a88));
    y += kFootH;
  }
};

float PageHeight() {
  Painter p{nullptr};
  p.Page();
  return p.y;
}

void Paint() {
  if (!w || !w->hwnd) return;
  ID2D1DeviceContext* dc = w->surface.Begin(w->gfx, w->scale);
  if (!dc) return;
  if (!w->br) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &w->br);
  if (!w->logo) {
    int px = (int)std::lround(32 * w->scale);
    if (HICON ic = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, px, px, 0)) {
      w->logo = BitmapFromIcon(dc, w->gfx.wic.Get(), ic);
      DestroyIcon(ic);
    }
  }
  const float W = w->surface.w / w->scale, H = w->surface.h / w->scale;
  const bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x18181f) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    w->br->SetColor(Rgba(0x14141a, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, W, H), w->br.Get());
  }
  Painter p{dc};
  p.Page();
  if (!w->surface.End()) {
    w->surface.Reset();
    w->br.Reset();
    w->logo.Reset();
    if (w->gfx.d3d && w->gfx.d3d->GetDeviceRemovedReason() != S_OK) w->gfx.Reset();
    InvalidateRect(w->hwnd, nullptr, FALSE);
  }
}

void MakeFonts() {
  IDWriteFactory* dw = w->gfx.dwrite.Get();
  auto make = [&](const wchar_t* family, DWRITE_FONT_WEIGHT wt, float size, ComPtr<IDWriteTextFormat>& out, bool center) {
    dw->CreateTextFormat(family, nullptr, wt, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &out);
    out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    out->SetTextAlignment(center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    dw->CreateEllipsisTrimmingSign(out.Get(), &sign);
    out->SetTrimming(&trim, sign.Get());
  };
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 12, w->fTitle, false);
  make(L"Segoe UI Variable Display", DWRITE_FONT_WEIGHT_SEMI_BOLD, 14, w->fHead, false);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 14, w->fLabel, false);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 12, w->fDesc, false);
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 10, w->fGlyph, true);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 13, w->fButtonCenter, true);
}

const Control* Find(int id) {
  for (const Control& c : w->controls)
    if (c.id == id) return &c;
  return nullptr;
}

int Hit(float x, float y) {
  for (const Control& c : w->controls)
    if (c.enabled && x >= c.r.left && x < c.r.right && y >= c.r.top && y < c.r.bottom) return c.id;
  return kNone;
}

void Activate(int id) {
  ShellSettings& s = w->s;
  switch (id) {
    case kClose: DestroyWindow(w->hwnd); return;
    case kMinimize: ShowWindow(w->hwnd, SW_MINIMIZE); return;
    case kBar:
      s.bar = !s.bar;
      SaveShellSettings(s);
      BarSetEnabled(s.bar);
      break;
    case kFloating:
    case kDocked:
      s.floating = id == kFloating;
      SaveShellSettings(s);
      break;
    case kAutoHide:
      s.autoHide = AutoHideOn() ? L"off" : L"on";
      SaveShellSettings(s);
      break;
    case kAllDisplays:
      s.allDisplays = !s.allDisplays;
      SaveShellSettings(s);
      break;
    case kClock:
      s.clock = !s.clock;
      SaveShellSettings(s);
      break;
    case kQuick:
      s.quickSettings = !s.quickSettings;
      SaveShellSettings(s);
      break;
    case kStartup:
      SetStartup(!w->startup);
      w->startup = StartupOn();
      break;
    case kOpenFile: {
      std::wstring path = ShellDataDir() + L"\\settings.json";
      if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) SaveShellSettings(s);
      ShellExecuteW(nullptr, nullptr, L"notepad.exe", (L"\"" + path + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
      return;
    }
    case kAutoUpdate:
      s.autoUpdate = !s.autoUpdate;
      SaveShellSettings(s);
      break;
    case kLayouts:
    case kLayoutFill:
    case kLayoutHover:
      if (id == kLayouts) s.layouts = !s.layouts;
      else if (id == kLayoutHover) s.layoutHover = !s.layoutHover;
      else s.layoutFill = !s.layoutFill;
      SaveShellSettings(s);
      LayoutsSync(s);
      break;
    case kWithoutExplorer:
      s.withoutExplorer = !s.withoutExplorer;
      SaveShellSettings(s);
      SystemSync(s);
      break;
    case kFilesApp:
      s.filesApp = !s.filesApp;
      SaveShellSettings(s);
      SystemSync(s);
      break;
    case kSystemPopups:
      s.systemPopups = !s.systemPopups;
      SaveShellSettings(s);
      SystemSync(s);
      break;
    case kUpdate:
      if (!UpdateReady().empty()) {
        DestroyWindow(w->hwnd);
        UpdateRestart();
        return;
      }
      if (UpdateIndexStale()) {
        if (UpdateFileSearch()) UpdateIndexDone();
      } else {
        UpdateCheckNow();
      }
      break;
    case kQuit:
      DestroyWindow(w->hwnd);
      ShellQuit();
      return;
  }
  Paint();
}

void MoveFocus(int dir) {
  std::vector<int> ids;
  for (const Control& c : w->controls)
    if (c.enabled && c.id != kClose && c.id != kMinimize) ids.push_back(c.id);
  if (ids.empty()) return;
  auto it = std::find(ids.begin(), ids.end(), w->focus);
  int i = it == ids.end() ? (dir > 0 ? -1 : 0) : (int)(it - ids.begin());
  w->focus = ids[(i + dir + (int)ids.size()) % ids.size()];
  w->keyboard = true;
  Paint();
}

void Resize() {
  w->scale = GetDpiForWindow(w->hwnd) / 96.f;
  int cw = (int)std::lround(kW * w->scale), ch = (int)std::lround(PageHeight() * w->scale);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
  const RECT& wa = mi.rcWork;
  ch = std::min<int>(ch, wa.bottom - wa.top - 16);
  SetWindowPos(w->hwnd, nullptr, wa.left + (wa.right - wa.left - cw) / 2, wa.top + (wa.bottom - wa.top - ch) / 2, cw, ch,
               SWP_NOZORDER | SWP_NOACTIVATE);
}

LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (!w) return DefWindowProcW(hwnd, msg, wp, lp);
  switch (msg) {
    case WM_NCHITTEST: {
      POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd, &pt);
      const float x = pt.x / w->scale, y = pt.y / w->scale;
      if (y < kTitleH && Hit(x, y) == kNone) return HTCAPTION;
      return HTCLIENT;
    }
    case WM_ACTIVATE:
      if (LOWORD(wp) != WA_INACTIVE) {
        Reload();
        Paint();
      }
      return 0;
    case WM_PAINT:
      ValidateRect(hwnd, nullptr);
      Paint();
      return 0;
    case WM_DPICHANGED: {
      w->scale = HIWORD(wp) / 96.f;
      const RECT* r = (const RECT*)lp;
      SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      w->logo.Reset();
      Paint();
      return 0;
    }
    case WM_MOUSEMOVE: {
      int h = Hit(GET_X_LPARAM(lp) / w->scale, GET_Y_LPARAM(lp) / w->scale);
      if (h != w->hover) {
        w->hover = h;
        Paint();
      }
      TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd, 0};
      TrackMouseEvent(&tme);
      return 0;
    }
    case WM_MOUSELEAVE:
      if (w->hover != kNone && GetCapture() != hwnd) {
        w->hover = kNone;
        Paint();
      }
      return 0;
    case WM_LBUTTONDOWN:
      w->pressed = Hit(GET_X_LPARAM(lp) / w->scale, GET_Y_LPARAM(lp) / w->scale);
      w->keyboard = false;
      if (w->pressed != kNone) {
        SetCapture(hwnd);
        if (w->pressed != kClose && w->pressed != kMinimize) w->focus = w->pressed;
      }
      Paint();
      return 0;
    case WM_LBUTTONUP: {
      int down = w->pressed;
      w->pressed = kNone;
      if (GetCapture() == hwnd) ReleaseCapture();
      int up = Hit(GET_X_LPARAM(lp) / w->scale, GET_Y_LPARAM(lp) / w->scale);
      if (down != kNone && up == down) Activate(up);
      else Paint();
      return 0;
    }
    case WM_KEYDOWN:
      switch (wp) {
        case VK_ESCAPE: DestroyWindow(hwnd); return 0;
        case VK_TAB: MoveFocus(GetKeyState(VK_SHIFT) < 0 ? -1 : 1); return 0;
        case VK_DOWN: MoveFocus(1); return 0;
        case VK_UP: MoveFocus(-1); return 0;
        case VK_LEFT:
        case VK_RIGHT:
          if (w->focus == kFloating || w->focus == kDocked) {
            w->focus = wp == VK_LEFT ? kFloating : kDocked;
            w->keyboard = true;
            Activate(w->focus);
          }
          return 0;
        case VK_SPACE:
        case VK_RETURN:
          if (const Control* c = Find(w->focus); c && c->enabled) {
            w->keyboard = true;
            Activate(w->focus);
          }
          return 0;
      }
      break;
    case WM_NCDESTROY:
      w.reset();
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

}

void SettingsOpen() {
  if (w && w->hwnd) {
    if (IsIconic(w->hwnd)) ShowWindow(w->hwnd, SW_RESTORE);
    SetForegroundWindow(w->hwnd);
    return;
  }
  HINSTANCE inst = GetModuleHandleW(nullptr);
  static bool registered = false;
  if (!registered) {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = Proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = kClass;
    registered = RegisterClassExW(&wc) != 0;
  }
  w = std::make_unique<Win>();
  if (!w->gfx.Ensure()) {
    w.reset();
    return;
  }
  MakeFonts();
  Reload();
  w->hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW, kClass, L"Umbra Shell settings",
                            WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX, 0, 0, 600, 600, nullptr, nullptr, inst, nullptr);
  if (!w->hwnd) {
    w.reset();
    return;
  }
  w->surface.hwnd = w->hwnd;
  ApplyBackdrop(w->hwnd, true);
  Resize();
  ShowWindow(w->hwnd, SW_SHOWNORMAL);
  SetForegroundWindow(w->hwnd);
  Paint();
}

void SettingsRefresh() {
  if (w && w->hwnd) Paint();
}

void SettingsApplyTheme() {
  if (!w || !w->hwnd) return;
  ApplyBackdrop(w->hwnd, true);
  Paint();
}
