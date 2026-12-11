#include "shell.h"
#include <shellscalingapi.h>
#pragma comment(lib, "shcore.lib")

std::atomic<bool> g_layoutKeys{false}, g_layoutPicking{false}, g_layoutHover{false}, g_hoverPosted{false};

namespace {

struct Zone {
  float l, t, r, b;
};
struct Layout {
  int n;
  Zone z[4];
};
constexpr float k3 = 1 / 3.f, k23 = 2 / 3.f;
constexpr Layout kLayouts[] = {
    {2, {{0, 0, .5f, 1}, {.5f, 0, 1, 1}}},
    {3, {{0, 0, k3, 1}, {k3, 0, k23, 1}, {k23, 0, 1, 1}}},
    {2, {{0, 0, k23, 1}, {k23, 0, 1, 1}}},
    {2, {{0, 0, k3, 1}, {k3, 0, 1, 1}}},
    {3, {{0, 0, .5f, 1}, {.5f, 0, 1, .5f}, {.5f, .5f, 1, 1}}},
    {4, {{0, 0, .5f, .5f}, {.5f, 0, 1, .5f}, {0, .5f, .5f, 1}, {.5f, .5f, 1, 1}}},
};
constexpr int kCount = (int)(sizeof kLayouts / sizeof kLayouts[0]);
constexpr int kHalves = 0, kQuarters = 5;

constexpr float kGap = 4;
constexpr float kTileW = 88, kTileGap = 8, kPad = 10, kReveal = 28, kCorner = 0.2f;
constexpr float kCardMaxW = 300, kCardGap = 10, kCardTitleH = 30, kHeadH = 36;
constexpr UINT_PTR kDragTimer = 1, kWatchTimer = 2, kHoverTick = 3, kHoverDwell = 4, kHoverLeave = 5;
constexpr UINT kTickMs = 40, kDwellMs = 350, kLeaveMs = 250;

struct Target {
  int layout = -1, zone = -1;
  bool max = false;
  bool Valid() const { return max || layout >= 0; }
  bool operator==(const Target& o) const { return layout == o.layout && zone == o.zone && max == o.max; }
};

struct Pop {
  HWND hwnd = nullptr;
  Surface surface;
  ComPtr<ID2D1SolidColorBrush> br;
  ComPtr<IDWriteTextFormat> text;
  float scale = 1, W = 0, H = 0;
};

struct Card {
  HWND hwnd = nullptr;
  std::wstring title;
  ComPtr<ID2D1Bitmap> icon;
  HTHUMBNAIL thumb = nullptr;
};

enum Mode { kIdle, kDragging, kKeys, kFilling, kHover };

struct State {
  bool on = false;
  bool fill = false;
  bool hoverOn = false, ticking = false;
  HWND hoverWin = nullptr;
  RECT hoverFrame{}, hoverButton{};
  Mode mode = kIdle;
  HWINEVENTHOOK moveHook = nullptr, fgHook = nullptr;
  Pop picker, preview, assist;
  RECT work{}, screen{};
  float scale = 1;
  HWND win = nullptr;
  SIZE startSize{};
  bool wasMax = false;
  bool pickerUp = false;
  RECT pickerRect{};
  float tileH = 50;
  Target hot;
  int fillLayout = -1;
  std::vector<int> fillZones;
  std::vector<HWND> placed;
  std::vector<Card> cards;
  int sel = 0, hover = -1, cols = 1;
  float cardW = 0, cardH = 0;
  RECT zone{};
  std::unordered_map<HWND, SIZE> earlier;
  struct Placed {
    RECT frame, window, work;
  };
  std::unordered_map<HWND, Placed> placedAt;
} g;

int Px(float dip) { return (int)std::lround(dip * g.scale); }

void UseMonitor(HMONITOR m) {
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(m, &mi);
  g.work = mi.rcWork;
  g.screen = mi.rcMonitor;
  UINT x = 96, y = 96;
  g.scale = SUCCEEDED(GetDpiForMonitor(m, MDT_EFFECTIVE_DPI, &x, &y)) ? x / 96.f : 1.f;
}

RECT ZoneRect(const Zone& z) {
  const float W = (float)(g.work.right - g.work.left), H = (float)(g.work.bottom - g.work.top);
  const int gap = Px(kGap), half = gap / 2;
  RECT r{g.work.left + (int)std::lround(z.l * W), g.work.top + (int)std::lround(z.t * H), g.work.left + (int)std::lround(z.r * W),
         g.work.top + (int)std::lround(z.b * H)};
  r.left += z.l <= 0 ? gap : gap - half;
  r.top += z.t <= 0 ? gap : gap - half;
  r.right -= z.r >= 1 ? gap : half;
  r.bottom -= z.b >= 1 ? gap : half;
  return r;
}

RECT TargetRect(const Target& t) { return t.max ? g.work : ZoneRect(kLayouts[t.layout].z[t.zone]); }

RECT Frame(HWND h) {
  RECT r{};
  if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r))) GetWindowRect(h, &r);
  return r;
}

void MoveFrameTo(HWND h, const RECT& t) {
  RECT wr, fr = Frame(h);
  GetWindowRect(h, &wr);
  const int l = fr.left - wr.left, tp = fr.top - wr.top, r = wr.right - fr.right, b = wr.bottom - fr.bottom;
  SetWindowPos(h, nullptr, t.left - l, t.top - tp, t.right - t.left + l + r, t.bottom - t.top + tp + b,
               SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

bool Snappable(HWND h) {
  if (!h || !IsWindowVisible(h) || GetAncestor(h, GA_ROOT) != h) return false;
  DWORD pid = 0;
  GetWindowThreadProcessId(h, &pid);
  if (pid == GetCurrentProcessId()) return false;
  const LONG_PTR st = GetWindowLongPtrW(h, GWL_STYLE), ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
  if ((ex & WS_EX_TOOLWINDOW) || !(st & WS_THICKFRAME)) return false;
  wchar_t cls[64] = {};
  GetClassNameW(h, cls, 64);
  return wcscmp(cls, L"Progman") && wcscmp(cls, L"WorkerW") && wcscmp(cls, L"Shell_TrayWnd");
}

void Remember(HWND h) {
  for (auto it = g.earlier.begin(); it != g.earlier.end();) it = IsWindow(it->first) ? std::next(it) : g.earlier.erase(it);
  if (g.earlier.count(h)) return;
  RECT f;
  if (IsZoomed(h)) {
    WINDOWPLACEMENT wp{sizeof wp};
    GetWindowPlacement(h, &wp);
    f = wp.rcNormalPosition;
  } else {
    f = Frame(h);
  }
  g.earlier[h] = {f.right - f.left, f.bottom - f.top};
}

void PutInZone(HWND h, const RECT& r) {
  Remember(h);
  if (IsZoomed(h) || IsIconic(h)) ShowWindow(h, SW_SHOWNOACTIVATE);
  MoveFrameTo(h, r);
  const RECT f = Frame(h);
  if (f.left != r.left || f.top != r.top || f.right != r.right || f.bottom != r.bottom) MoveFrameTo(h, r);
  RECT w;
  GetWindowRect(h, &w);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
  g.placedAt[h] = {r, w, mi.rcWork};
}

void Put(HWND h, const Zone& z) { PutInZone(h, ZoneRect(z)); }

void Maximize(HWND h) {
  Remember(h);
  g.placedAt.erase(h);
  ShowWindow(h, SW_MAXIMIZE);
}

Zone FracOf(HWND h) {
  const RECT f = Frame(h);
  const float W = (float)(g.work.right - g.work.left), H = (float)(g.work.bottom - g.work.top);
  auto snap = [](float v) {
    for (float s : {0.f, k3, .5f, k23, 1.f})
      if (std::fabs(v - s) < 0.02f) return s;
    return v;
  };
  return {snap((f.left - g.work.left) / W), snap((f.top - g.work.top) / H), snap((f.right - g.work.left) / W), snap((f.bottom - g.work.top) / H)};
}

bool Eq(float a, float b) { return std::fabs(a - b) < 0.001f; }

D2D1_RECT_F TileRect(int i) {
  const float x = kPad + i * (kTileW + kTileGap);
  return D2D1::RectF(x, kPad, x + kTileW, kPad + g.tileH);
}

D2D1_RECT_F ZoneInTile(int i, int z) {
  const D2D1_RECT_F t = TileRect(i);
  const Zone& q = kLayouts[i].z[z];
  const float w = t.right - t.left, h = t.bottom - t.top;
  return D2D1::RectF(t.left + q.l * w + 1.5f, t.top + q.t * h + 1.5f, t.left + q.r * w - 1.5f, t.top + q.b * h - 1.5f);
}

Target HitPicker(float x, float y) {
  Target t;
  for (int i = 0; i < kCount; ++i) {
    const D2D1_RECT_F r = TileRect(i);
    if (x < r.left - kTileGap / 2 || x >= r.right + kTileGap / 2) continue;
    const float fx = std::clamp((x - r.left) / (r.right - r.left), 0.f, 0.999f), fy = std::clamp((y - r.top) / (r.bottom - r.top), 0.f, 0.999f);
    for (int z = 0; z < kLayouts[i].n; ++z) {
      const Zone& q = kLayouts[i].z[z];
      if (fx >= q.l && fx < q.r && fy >= q.t && fy < q.b) {
        t.layout = i;
        t.zone = z;
      }
    }
  }
  return t;
}

void Begin(Pop& p, ID2D1DeviceContext*& dc) {
  dc = p.surface.Begin(BarGfx(), p.scale);
  if (!dc) return;
  if (!p.br) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &p.br);
}

void End(Pop& p) {
  if (!p.surface.End()) {
    p.surface.Reset();
    p.br.Reset();
  }
}

void Backdrop(ID2D1DeviceContext* dc, Pop& p) {
  const bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x18181f) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    p.br->SetColor(Rgba(0x14141a, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, p.W, p.H), p.br.Get());
  }
}

void PaintPicker() {
  Pop& p = g.picker;
  ID2D1DeviceContext* dc = nullptr;
  Begin(p, dc);
  if (!dc) return;
  Backdrop(dc, p);
  ID2D1SolidColorBrush* br = p.br.Get();
  for (int i = 0; i < kCount; ++i) {
    br->SetColor(Rgba(0xffffff, 0.05f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(TileRect(i), 6, 6), br);
    for (int z = 0; z < kLayouts[i].n; ++z) {
      const bool hot = g.hot.layout == i && g.hot.zone == z;
      br->SetColor(hot ? Rgba(g_theme.accent) : Rgba(0xffffff, 0.16f));
      dc->FillRoundedRectangle(D2D1::RoundedRect(ZoneInTile(i, z), 3, 3), br);
    }
  }
  End(p);
}

void ShowPicker(int cx, int top) {
  Pop& p = g.picker;
  const float W = (float)(g.work.right - g.work.left), H = (float)(g.work.bottom - g.work.top);
  g.tileH = std::round(kTileW * H / W);
  p.scale = g.scale;
  p.W = kCount * kTileW + (kCount - 1) * kTileGap + 2 * kPad;
  p.H = g.tileH + 2 * kPad;
  const int w = Px(p.W), h = Px(p.H);
  const int x = std::clamp(cx - w / 2, (int)g.work.left, (int)g.work.right - w), y = std::clamp(top, (int)g.work.top, (int)g.work.bottom - h);
  g.pickerRect = {x, y, x + w, y + h};
  SetWindowPos(p.hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (!g.pickerUp) p.surface.enter = 0;
  g.pickerUp = true;
  PaintPicker();
}

void Hide(Pop& p) {
  if (p.hwnd) ShowWindow(p.hwnd, SW_HIDE);
  p.surface.Reset();
  p.br.Reset();
  p.text.Reset();
}

void HidePicker() {
  if (!g.pickerUp) return;
  g.pickerUp = false;
  Hide(g.picker);
}

void PaintPreview() {
  Pop& p = g.preview;
  ID2D1DeviceContext* dc = nullptr;
  Begin(p, dc);
  if (!dc) return;
  dc->Clear(D2D1::ColorF(0, 0, 0, 0));
  const D2D1_ROUNDED_RECT r = D2D1::RoundedRect(D2D1::RectF(1, 1, p.W - 1, p.H - 1), 8, 8);
  p.br->SetColor(Rgba(g_theme.accent, 0.10f));
  dc->FillRoundedRectangle(r, p.br.Get());
  p.br->SetColor(Rgba(g_theme.accent, 0.85f));
  dc->DrawRoundedRectangle(r, p.br.Get(), 2);
  End(p);
}

void ShowPreview() {
  Pop& p = g.preview;
  if (!g.hot.Valid()) {
    Hide(p);
    return;
  }
  const RECT r = TargetRect(g.hot);
  p.scale = g.scale;
  p.W = (r.right - r.left) / g.scale;
  p.H = (r.bottom - r.top) / g.scale;
  const bool below = g.mode == kDragging && !(GetWindowLongPtrW(g.win, GWL_EXSTYLE) & WS_EX_TOPMOST);
  SetWindowPos(p.hwnd, below ? g.win : HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  if (!below && g.pickerUp) SetWindowPos(g.picker.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  PaintPreview();
}

void SetHot(const Target& t) {
  if (t == g.hot) return;
  g.hot = t;
  if (g.pickerUp) PaintPicker();
  ShowPreview();
}

void ClearCards() {
  for (Card& c : g.cards)
    if (c.thumb) DwmUnregisterThumbnail(c.thumb);
  g.cards.clear();
}

D2D1_RECT_F CardRect(int i) {
  const int n = (int)g.cards.size(), rows = (n + g.cols - 1) / g.cols, row = i / g.cols, col = i % g.cols;
  const int inRow = std::min(g.cols, n - row * g.cols);
  const float rowW = inRow * g.cardW + (inRow - 1) * kCardGap, totalH = rows * g.cardH + (rows - 1) * kCardGap;
  const float x = (g.assist.W - rowW) / 2 + col * (g.cardW + kCardGap);
  const float y = kHeadH + std::max(0.f, (g.assist.H - kHeadH - kPad - totalH) / 2) + row * (g.cardH + kCardGap);
  return D2D1::RectF(x, y, x + g.cardW, y + g.cardH);
}

void SizeCards() {
  const int n = (int)g.cards.size();
  const float aw = g.assist.W - 2 * kPad, ah = g.assist.H - kHeadH - kPad;
  float best = 0;
  int bestCols = 1;
  for (int c = 1; c <= n; ++c) {
    const int rows = (n + c - 1) / c;
    float w = std::min(kCardMaxW, (aw - (c - 1) * kCardGap) / c);
    const float h = w * 0.6f + kCardTitleH;
    const float total = rows * h + (rows - 1) * kCardGap;
    if (total > ah) w *= (ah - (rows - 1) * kCardGap) / (rows * h);
    if (w > best) {
      best = w;
      bestCols = c;
    }
  }
  g.cols = bestCols;
  g.cardW = std::floor(best);
  g.cardH = std::floor(best * 0.6f + kCardTitleH);
}

void PlaceThumbs() {
  for (int i = 0; i < (int)g.cards.size(); ++i) {
    Card& c = g.cards[i];
    SIZE src{};
    if (!c.thumb || FAILED(DwmQueryThumbnailSourceSize(c.thumb, &src)) || src.cx <= 0 || src.cy <= 0) continue;
    const D2D1_RECT_F r = CardRect(i);
    const float ax = r.left + 8, ay = r.top + kCardTitleH, aw = g.cardW - 16, ah = g.cardH - kCardTitleH - 8;
    const float k = std::min(aw / src.cx, ah / src.cy), tw = src.cx * k, th = src.cy * k;
    const float s = g.assist.scale;
    DWM_THUMBNAIL_PROPERTIES p{};
    p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
    p.rcDestination = {(LONG)std::lround((ax + (aw - tw) / 2) * s), (LONG)std::lround((ay + (ah - th) / 2) * s),
                       (LONG)std::lround((ax + (aw + tw) / 2) * s), (LONG)std::lround((ay + (ah + th) / 2) * s)};
    p.fVisible = TRUE;
    p.opacity = 255;
    p.fSourceClientAreaOnly = FALSE;
    DwmUpdateThumbnailProperties(c.thumb, &p);
  }
}

ComPtr<ID2D1Bitmap> WindowIcon(ID2D1DeviceContext* dc, HWND h) {
  if (ComPtr<ID2D1Bitmap> bar = BarWindowIcon(h)) return bar;
  DWORD_PTR icon = 0;
  SendMessageTimeoutW(h, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 50, &icon);
  if (!icon) icon = (DWORD_PTR)GetClassLongPtrW(h, GCLP_HICONSM);
  if (!icon) icon = (DWORD_PTR)GetClassLongPtrW(h, GCLP_HICON);
  return icon ? BitmapFromIcon(dc, BarGfx().wic.Get(), (HICON)icon) : nullptr;
}

void PaintAssist() {
  Pop& p = g.assist;
  ID2D1DeviceContext* dc = nullptr;
  Begin(p, dc);
  if (!dc) return;
  Gfx& gfx = BarGfx();
  if (!p.text && gfx.dwrite) {
    gfx.dwrite->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 12.5f, L"", &p.text);
    p.text->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    p.text->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    gfx.dwrite->CreateEllipsisTrimmingSign(p.text.Get(), &sign);
    p.text->SetTrimming(&trim, sign.Get());
  }
  Backdrop(dc, p);
  ID2D1SolidColorBrush* br = p.br.Get();
  if (p.text) {
    const wchar_t head[] = L"Choose a window for this space", esc[] = L"Esc leaves it empty";
    br->SetColor(Rgba(0xececf1));
    dc->DrawTextW(head, (UINT32)wcslen(head), p.text.Get(), D2D1::RectF(kPad + 4, 0, p.W - 140, kHeadH), br);
    br->SetColor(Rgba(0x9a9aa6));
    p.text->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    dc->DrawTextW(esc, (UINT32)wcslen(esc), p.text.Get(), D2D1::RectF(p.W - 160, 0, p.W - kPad - 4, kHeadH), br);
    p.text->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
  }
  for (int i = 0; i < (int)g.cards.size(); ++i) {
    Card& c = g.cards[i];
    const D2D1_RECT_F r = CardRect(i);
    const bool selected = i == g.sel, hot = i == g.hover;
    br->SetColor(Rgba(0xffffff, selected ? 0.10f : hot ? 0.07f : 0.04f));
    dc->FillRoundedRectangle(D2D1::RoundedRect(r, 8, 8), br);
    if (selected) {
      br->SetColor(Rgba(g_theme.accent));
      dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 1, r.top + 1, r.right - 1, r.bottom - 1), 7, 7), br, 2);
    }
    if (!c.icon) c.icon = WindowIcon(dc, c.hwnd);
    float tx = r.left + 10;
    if (c.icon) {
      dc->DrawBitmap(c.icon.Get(), D2D1::RectF(tx, r.top + 7, tx + 16, r.top + 23), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
      tx += 24;
    }
    br->SetColor(selected ? Rgba(0xffffff) : Rgba(0xc9c9d3));
    if (p.text) dc->DrawTextW(c.title.c_str(), (UINT32)c.title.size(), p.text.Get(), D2D1::RectF(tx, r.top, r.right - 10, r.top + kCardTitleH), br);
    if (!c.thumb && c.icon) {
      const float cx = (r.left + r.right) / 2, cy = (r.top + kCardTitleH + r.bottom) / 2;
      dc->DrawBitmap(c.icon.Get(), D2D1::RectF(cx - 24, cy - 24, cx + 24, cy + 24), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
  }
  End(p);
}

void Watch(bool on);
void CloseAll();

void NextFill() {
  ClearCards();
  while (!g.fillZones.empty()) {
    for (HWND h : BarSwitchList()) {
      if (!Snappable(h) || std::find(g.placed.begin(), g.placed.end(), h) != g.placed.end()) continue;
      Card c;
      c.hwnd = h;
      wchar_t t[256] = {};
      GetWindowTextW(h, t, 256);
      c.title = t;
      g.cards.push_back(std::move(c));
    }
    if (!g.cards.empty()) break;
    g.fillZones.clear();
  }
  if (g.fillZones.empty()) {
    CloseAll();
    return;
  }
  g.mode = kFilling;
  g_layoutPicking = true;
  g.zone = ZoneRect(kLayouts[g.fillLayout].z[g.fillZones.front()]);
  Pop& p = g.assist;
  p.scale = g.scale;
  p.W = (g.zone.right - g.zone.left) / g.scale;
  p.H = (g.zone.bottom - g.zone.top) / g.scale;
  SizeCards();
  g.sel = 0;
  g.hover = -1;
  const bool first = !IsWindowVisible(p.hwnd);
  SetWindowPos(p.hwnd, HWND_TOPMOST, g.zone.left, g.zone.top, g.zone.right - g.zone.left, g.zone.bottom - g.zone.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  for (Card& c : g.cards)
    if (!IsIconic(c.hwnd) && FAILED(DwmRegisterThumbnail(p.hwnd, c.hwnd, &c.thumb))) c.thumb = nullptr;
  PlaceThumbs();
  if (first) p.surface.enter = 6;
  PaintAssist();
  Watch(true);
}

void StartFill(int layout, int zone, HWND placed) {
  g.fillLayout = layout;
  g.fillZones.clear();
  for (int z = 0; z < kLayouts[layout].n; ++z)
    if (z != zone) g.fillZones.push_back(z);
  g.placed = {placed};
  NextFill();
}

void Fill(int i) {
  if (i < 0 || i >= (int)g.cards.size() || g.fillZones.empty()) return;
  HWND h = g.cards[i].hwnd;
  if (IsWindow(h)) {
    PutInZone(h, g.zone);
    SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    g.placed.push_back(h);
  }
  g.fillZones.erase(g.fillZones.begin());
  NextFill();
}

int HitCard(float x, float y) {
  for (int i = 0; i < (int)g.cards.size(); ++i) {
    const D2D1_RECT_F r = CardRect(i);
    if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return i;
  }
  return -1;
}

void CALLBACK OnForeground(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
  if (g.mode == kKeys || g.mode == kFilling || g.mode == kHover) CloseAll();
}

void Watch(bool on) {
  if (on) {
    SetTimer(g.picker.hwnd, kWatchTimer, 50, nullptr);
    if (!g.fgHook) g.fgHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, OnForeground, 0, 0, WINEVENT_OUTOFCONTEXT);
  } else {
    if (g.picker.hwnd) KillTimer(g.picker.hwnd, kWatchTimer);
    if (g.fgHook) UnhookWinEvent(g.fgHook);
    g.fgHook = nullptr;
  }
}

void CloseAll() {
  if (g.picker.hwnd) {
    KillTimer(g.picker.hwnd, kDragTimer);
    KillTimer(g.picker.hwnd, kHoverDwell);
    KillTimer(g.picker.hwnd, kHoverLeave);
  }
  g.hoverWin = nullptr;
  Watch(false);
  ClearCards();
  HidePicker();
  Hide(g.preview);
  Hide(g.assist);
  g.hot = {};
  g.mode = kIdle;
  g.win = nullptr;
  g.fillZones.clear();
  g.placed.clear();
  g_layoutPicking = false;
}

void Choose(HWND h, Target t) {
  CloseAll();
  if (!t.Valid() || !IsWindow(h)) return;
  if (t.max) {
    Maximize(h);
    return;
  }
  Put(h, kLayouts[t.layout].z[t.zone]);
  if (g.fill) StartFill(t.layout, t.zone, h);
}

void DragStart(HWND h) {
  if (g.mode != kIdle) CloseAll();
  if (!Snappable(h)) return;
  POINT pt;
  GetCursorPos(&pt);
  DWORD_PTR hit = HTCAPTION;
  if (SendMessageTimeoutW(h, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y), SMTO_ABORTIFHUNG, 30, &hit) && hit >= HTLEFT && hit <= HTBOTTOMRIGHT)
    return;
  const RECT f = Frame(h);
  g.win = h;
  g.startSize = {f.right - f.left, f.bottom - f.top};
  g.wasMax = IsZoomed(h) != FALSE;
  g.mode = kDragging;
  g.hot = {};
  UseMonitor(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST));
  SetTimer(g.picker.hwnd, kDragTimer, 15, nullptr);
}

void DragTick() {
  if (g.mode != kDragging || !IsWindow(g.win)) return CloseAll();
  const RECT f = Frame(g.win);
  if (f.right - f.left != g.startSize.cx || f.bottom - f.top != g.startSize.cy) {
    if (!g.wasMax) return CloseAll();
    g.wasMax = false;
    g.startSize = {f.right - f.left, f.bottom - f.top};
  }
  POINT pt;
  GetCursorPos(&pt);
  HMONITOR m = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(m, &mi);
  if (!EqualRect(&mi.rcMonitor, &g.screen)) {
    HidePicker();
    UseMonitor(m);
  }
  const int edge = 2, reveal = Px(kReveal), keep = Px(48);
  if (!g.pickerUp && pt.y <= g.screen.top + reveal) ShowPicker((g.work.left + g.work.right) / 2, g.work.top + Px(8));
  else if (g.pickerUp && pt.y > g.pickerRect.bottom + keep) HidePicker();
  Target t;
  const int H = g.screen.bottom - g.screen.top;
  if (g.pickerUp && pt.x >= g.pickerRect.left && pt.x < g.pickerRect.right && pt.y < g.pickerRect.bottom) {
    t = HitPicker((pt.x - g.pickerRect.left) / g.scale, (pt.y - g.pickerRect.top) / g.scale);
  } else if (pt.x <= g.screen.left + edge || pt.x >= g.screen.right - 1 - edge) {
    const bool left = pt.x <= g.screen.left + edge;
    if (pt.y < g.screen.top + H * kCorner) t = {kQuarters, left ? 0 : 1};
    else if (pt.y > g.screen.bottom - H * kCorner) t = {kQuarters, left ? 2 : 3};
    else t = {kHalves, left ? 0 : 1};
  } else if (pt.y <= g.screen.top + edge) {
    t.max = true;
  }
  SetHot(t);
}

void DragEnd(HWND h) {
  if (g.mode != kDragging || h != g.win) return;
  KillTimer(g.picker.hwnd, kDragTimer);
  const Target t = g.hot;
  if (t.Valid()) return Choose(h, t);
  CloseAll();
  g.placedAt.erase(h);
  auto it = g.earlier.find(h);
  if (it == g.earlier.end() || IsZoomed(h)) return;
  const SIZE was = it->second;
  g.earlier.erase(it);
  POINT pt;
  GetCursorPos(&pt);
  const RECT f = Frame(h);
  const int w = f.right - f.left;
  if (w <= 0) return;
  const int left = pt.x - (int)((long long)(pt.x - f.left) * was.cx / w);
  MoveFrameTo(h, {left, f.top, left + was.cx, f.top + was.cy});
}

void CALLBACK OnMoveSize(HWINEVENTHOOK, DWORD event, HWND h, LONG obj, LONG, DWORD, DWORD) {
  if (obj != OBJID_WINDOW || !h) return;
  if (event == EVENT_SYSTEM_MOVESIZESTART) DragStart(h);
  else if (event == EVENT_SYSTEM_MOVESIZEEND) DragEnd(h);
}

std::vector<Target> AllTargets() {
  std::vector<Target> v;
  for (int i = 0; i < kCount; ++i)
    for (int z = 0; z < kLayouts[i].n; ++z) v.push_back({i, z});
  return v;
}

void KeysOpen() {
  HWND h = GetAncestor(GetForegroundWindow(), GA_ROOT);
  if (!Snappable(h)) return;
  CloseAll();
  UseMonitor(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST));
  g.win = h;
  g.mode = kKeys;
  g_layoutPicking = true;
  const RECT f = IsZoomed(h) ? g.work : Frame(h);
  ShowPicker((f.left + f.right) / 2, f.top + Px(8));
  SetHot({0, 0});
  Watch(true);
}

void KeysStep(int action) {
  if (g.mode == kFilling) {
    const int n = (int)g.cards.size();
    if (!n) return;
    if (action == kLayEsc) return CloseAll();
    if (action == kLayEnter) return Fill(g.sel);
    const int step = action == kLayLeft ? -1 : action == kLayRight ? 1 : action == kLayUp ? -g.cols : g.cols;
    g.sel = std::clamp(g.sel + step, 0, n - 1);
    PaintAssist();
    return;
  }
  if (g.mode != kKeys) return;
  if (action == kLayEsc) return CloseAll();
  if (action == kLayEnter) return Choose(g.win, g.hot);
  if (action == kLayLeft || action == kLayRight) {
    const std::vector<Target> all = AllTargets();
    int i = 0;
    for (int k = 0; k < (int)all.size(); ++k)
      if (all[k] == g.hot) i = k;
    i = (i + (action == kLayRight ? 1 : -1) + (int)all.size()) % (int)all.size();
    SetHot(all[i]);
  } else {
    const int layout = std::clamp(g.hot.layout + (action == kLayDown ? 1 : -1), 0, kCount - 1);
    SetHot({layout, std::min(g.hot.zone, kLayouts[layout].n - 1)});
  }
}

void KeyMove(int action) {
  HWND h = GetAncestor(GetForegroundWindow(), GA_ROOT);
  if (!Snappable(h)) return;
  if (g.mode != kIdle) CloseAll();
  UseMonitor(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST));
  const bool max = IsZoomed(h) != FALSE;
  const Zone f = max ? Zone{0, 0, 1, 1} : FracOf(h);
  const bool full = Eq(f.t, 0) && Eq(f.b, 1), top = Eq(f.t, 0) && Eq(f.b, .5f), bottom = Eq(f.t, .5f) && Eq(f.b, 1);
  const bool inRow = !max && (full || top || bottom);
  switch (action) {
    case kLayWinLeft:
    case kLayWinRight: {
      const bool left = action == kLayWinLeft;
      const float w = f.r - f.l, t = inRow ? f.t : 0, b = inRow ? f.b : 1;
      if (inRow && (left ? Eq(f.l, 0) : Eq(f.r, 1))) {
        const float nw = Eq(w, .5f) ? k3 : Eq(w, k3) ? k23 : .5f;
        return Put(h, left ? Zone{0, t, nw, b} : Zone{1 - nw, t, 1, b});
      }
      if (inRow && Eq(w, k3)) return Put(h, left ? Zone{f.l - k3, t, f.l, b} : Zone{f.r, t, f.r + k3, b});
      return Put(h, left ? Zone{0, t, .5f, b} : Zone{.5f, t, 1, b});
    }
    case kLayWinUp:
      if (max) return;
      if (inRow && bottom) return Put(h, {f.l, 0, f.r, 1});
      if (inRow && full && !(Eq(f.l, 0) && Eq(f.r, 1))) return Put(h, {f.l, 0, f.r, .5f});
      return Maximize(h);
    case kLayWinDown:
      if (max) {
        ShowWindow(h, SW_RESTORE);
        return;
      }
      if (inRow && top) return Put(h, {f.l, 0, f.r, 1});
      if (inRow && full) return Put(h, {f.l, .5f, f.r, 1});
      ShowWindow(h, SW_MINIMIZE);
      return;
  }
}

bool Near(const RECT& a, const RECT& b) {
  return std::abs(a.left - b.left) <= 2 && std::abs(a.top - b.top) <= 2 && std::abs(a.right - b.right) <= 2 && std::abs(a.bottom - b.bottom) <= 2;
}

bool StillPlaced(HWND h, const State::Placed& p) {
  if (!IsWindow(h) || !IsWindowVisible(h) || IsZoomed(h)) return false;
  if (!IsIconic(h)) return Near(Frame(h), p.frame);
  WINDOWPLACEMENT wp{sizeof wp};
  if (!GetWindowPlacement(h, &wp)) return false;
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromRect(&p.window, MONITOR_DEFAULTTONEAREST), &mi);
  RECT n = wp.rcNormalPosition;
  OffsetRect(&n, mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top);
  return Near(n, p.window);
}

HWND MaxButtonAt(POINT pt) {
  HWND h = GetAncestor(WindowFromPoint(pt), GA_ROOT);
  if (!Snappable(h)) return nullptr;
  const RECT f = Frame(h);
  const UINT dpi = GetDpiForWindow(h);
  const float s = (dpi ? dpi : 96) / 96.f;
  if (pt.y < f.top || pt.y > f.top + 64 * s || pt.x < f.right - 240 * s || pt.x > f.right) return nullptr;
  DWORD_PTR hit = 0;
  if (!SendMessageTimeoutW(h, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y), SMTO_ABORTIFHUNG, 50, &hit) || hit != HTMAXBUTTON) return nullptr;
  return h;
}

bool InStrip(POINT pt) {
  RECT keep = g.pickerRect, both;
  InflateRect(&keep, Px(24), Px(24));
  UnionRect(&both, &keep, &g.hoverButton);
  return PtInRect(&both, pt) != FALSE;
}

void HoverLook() {
  POINT pt;
  GetCursorPos(&pt);
  if (g.mode == kHover) {
    if (!PtInRect(&g.pickerRect, pt) && g.hot.Valid()) SetHot({});
    if (InStrip(pt)) KillTimer(g.picker.hwnd, kHoverLeave);
    else SetTimer(g.picker.hwnd, kHoverLeave, kLeaveMs, nullptr);
    return;
  }
  if (g.mode != kIdle || GetAsyncKeyState(VK_LBUTTON) < 0) return;
  HWND h = MaxButtonAt(pt);
  if (h == g.hoverWin) return;
  KillTimer(g.picker.hwnd, kHoverDwell);
  g.hoverWin = h;
  if (!h) return;
  g.hoverFrame = Frame(h);
  SetTimer(g.picker.hwnd, kHoverDwell, kDwellMs, nullptr);
}

void HoverOpen() {
  KillTimer(g.picker.hwnd, kHoverDwell);
  HWND h = g.hoverWin;
  POINT pt;
  GetCursorPos(&pt);
  if (g.mode != kIdle || !h || GetAsyncKeyState(VK_LBUTTON) < 0 || MaxButtonAt(pt) != h) return;
  const RECT f = Frame(h);
  if (!EqualRect(&f, &g.hoverFrame)) return;
  UseMonitor(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST));
  g.win = h;
  g.mode = kHover;
  g.hot = {};
  g.hoverButton = {pt.x - Px(24), pt.y - Px(20), pt.x + Px(24), pt.y + Px(24)};
  ShowPicker(pt.x, pt.y + Px(20));
  Watch(true);
}

bool ArrangingSaved() {
  wchar_t v[8] = {};
  DWORD n = sizeof v;
  return RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WindowArrangementActive", RRF_RT_REG_SZ, nullptr, v, &n) != ERROR_SUCCESS ||
         wcscmp(v, L"0") != 0;
}

void WindowsFlyout(bool off) { SystemParametersInfoW(SPI_SETWINARRANGING, off ? FALSE : ArrangingSaved(), nullptr, SPIF_SENDCHANGE); }

LRESULT CALLBACK PopProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_TIMER:
      if (wp == kDragTimer) DragTick();
      if (wp == kHoverTick) {
        KillTimer(hwnd, kHoverTick);
        g.ticking = false;
        g_hoverPosted = false;
        HoverLook();
      }
      if (wp == kHoverDwell) HoverOpen();
      if (wp == kHoverLeave) {
        KillTimer(hwnd, kHoverLeave);
        POINT pt;
        GetCursorPos(&pt);
        if (g.mode == kHover && !InStrip(pt)) CloseAll();
      }
      if (wp == kWatchTimer && (GetAsyncKeyState(VK_LBUTTON) < 0 || GetAsyncKeyState(VK_RBUTTON) < 0)) {
        POINT pt;
        GetCursorPos(&pt);
        HWND over = GetAncestor(WindowFromPoint(pt), GA_ROOT);
        if (over != g.picker.hwnd && over != g.assist.hwnd) CloseAll();
      }
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
      const float x = GET_X_LPARAM(lp) / g.scale, y = GET_Y_LPARAM(lp) / g.scale;
      if (hwnd == g.picker.hwnd && (g.mode == kKeys || g.mode == kHover)) {
        const Target t = HitPicker(x, y);
        if (t.Valid() || g.mode == kHover) SetHot(t);
      } else if (hwnd == g.assist.hwnd && g.mode == kFilling) {
        const int i = HitCard(x, y);
        if (i != g.hover) {
          g.hover = i;
          if (i >= 0) g.sel = i;
          PaintAssist();
        }
      }
      return 0;
    }
    case WM_LBUTTONUP: {
      const float x = GET_X_LPARAM(lp) / g.scale, y = GET_Y_LPARAM(lp) / g.scale;
      if (hwnd == g.picker.hwnd && (g.mode == kKeys || g.mode == kHover)) {
        const Target t = HitPicker(x, y);
        if (t.Valid()) Choose(g.win, t);
      } else if (hwnd == g.assist.hwnd && g.mode == kFilling) {
        Fill(HitCard(x, y));
      }
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND MakePop(const wchar_t* title, bool backdrop) {
  const DWORD ex = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP | (backdrop ? WS_EX_TOPMOST : WS_EX_TRANSPARENT);
  HWND h = CreateWindowExW(ex, L"UmbraLayouts", title, WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  if (h && backdrop) ApplyBackdrop(h, true);
  return h;
}

bool DockMovingSaved() {
  wchar_t v[8] = {};
  DWORD n = sizeof v;
  return RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"DockMoving", RRF_RT_REG_SZ, nullptr, v, &n) != ERROR_SUCCESS || wcscmp(v, L"0") != 0;
}

}

static void LayoutsTurn(bool on);

void LayoutsSync(const ShellSettings& s) {
  g.fill = s.layoutFill;
  if (s.layouts != g.on) LayoutsTurn(s.layouts);
  const bool hover = s.layouts && s.layoutHover;
  if (hover == g.hoverOn) return;
  g.hoverOn = hover;
  g_layoutHover = hover;
  g_hoverPosted = false;
  g.ticking = false;
  HookRefresh();
  WindowsFlyout(hover);
}

void LayoutsPointerMoved() {
  if (!g.hoverOn || !g.picker.hwnd) {
    g_hoverPosted = false;
    return;
  }
  if (!g.ticking) {
    g.ticking = true;
    SetTimer(g.picker.hwnd, kHoverTick, kTickMs, nullptr);
  }
}

static void LayoutsTurn(bool on) {
  g.on = on;
  if (g.on) {
    WNDCLASSEXW wc{sizeof wc};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = PopProc;
    wc.lpszClassName = L"UmbraLayouts";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    g.picker.hwnd = MakePop(L"Umbra layouts", true);
    g.preview.hwnd = MakePop(L"Umbra layout preview", false);
    g.assist.hwnd = MakePop(L"Umbra layout fill", true);
    g.picker.surface.hwnd = g.picker.hwnd;
    g.preview.surface.hwnd = g.preview.hwnd;
    g.assist.surface.hwnd = g.assist.hwnd;
    g.moveHook = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, nullptr, OnMoveSize, 0, 0,
                                 WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    SystemParametersInfoW(SPI_SETDOCKMOVING, FALSE, nullptr, SPIF_SENDCHANGE);
    g_layoutKeys = true;
  } else {
    g_layoutKeys = false;
    CloseAll();
    if (g.moveHook) UnhookWinEvent(g.moveHook);
    g.moveHook = nullptr;
    for (Pop* p : {&g.picker, &g.preview, &g.assist}) {
      p->surface.Reset();
      p->br.Reset();
      p->text.Reset();
      if (p->hwnd) DestroyWindow(p->hwnd);
      p->hwnd = nullptr;
    }
    g.earlier.clear();
    LayoutsRestoreSnap();
  }
}

void LayoutsRestoreSnap() {
  SystemParametersInfoW(SPI_SETDOCKMOVING, DockMovingSaved(), nullptr, SPIF_SENDCHANGE);
  WindowsFlyout(false);
}

void LayoutsKey(int action) {
  if (!g.on) return;
  switch (action) {
    case kLayWinLeft:
    case kLayWinRight:
    case kLayWinUp:
    case kLayWinDown:
      KeyMove(action);
      return;
    case kLayWinZ:
      if (g.mode == kKeys) CloseAll();
      else KeysOpen();
      return;
    default:
      KeysStep(action);
  }
}

void LayoutsApplyTheme() {
  if (g.picker.hwnd) ApplyBackdrop(g.picker.hwnd, true);
  if (g.assist.hwnd) ApplyBackdrop(g.assist.hwnd, true);
}

std::vector<LayoutGroup> LayoutGroups(const std::vector<HWND>& frontFirst) {
  for (auto it = g.placedAt.begin(); it != g.placedAt.end();) it = IsWindow(it->first) ? std::next(it) : g.placedAt.erase(it);
  std::vector<LayoutGroup> groups;
  for (HWND h : frontFirst) {
    auto it = g.placedAt.find(h);
    if (it == g.placedAt.end() || !StillPlaced(h, it->second)) continue;
    const State::Placed& p = it->second;
    LayoutGroup* grp = nullptr;
    for (LayoutGroup& x : groups)
      if (EqualRect(&x.work, &p.work)) grp = &x;
    if (!grp) {
      groups.push_back({{}, {}, p.work});
      grp = &groups.back();
    }
    bool overlaps = false;
    for (const RECT& r : grp->rects) {
      RECT i;
      if (IntersectRect(&i, &r, &p.frame) && i.right - i.left > 8 && i.bottom - i.top > 8) overlaps = true;
    }
    if (overlaps) continue;
    grp->wins.push_back(h);
    grp->rects.push_back(p.frame);
  }
  std::erase_if(groups, [](const LayoutGroup& x) { return x.wins.size() < 2; });
  return groups;
}

void LayoutGroupShow(const LayoutGroup& grp, HWND focus) {
  if (!focus) focus = grp.wins.front();
  for (size_t i = grp.wins.size(); i-- > 0;) {
    HWND h = grp.wins[i];
    if (!IsWindow(h)) continue;
    if (IsIconic(h)) ShowWindow(h, SW_SHOWNOACTIVATE);
    if (h != focus) ForceForeground(h);
  }
  if (IsWindow(focus)) {
    if (IsIconic(focus)) ShowWindow(focus, SW_RESTORE);
    ForceForeground(focus);
  }
}
