#include "shell.h"

namespace {

constexpr UINT_PTR kShowTimer = 1;
constexpr UINT kShowAfterMs = 110;
constexpr float kMaxCardW = 400, kMinCardW = 260, kTitleH = 34, kGap = 10, kPad = 16;
constexpr int kMaxRows = 4;

struct Part {
  HWND hwnd = nullptr;
  ComPtr<ID2D1Bitmap> icon;
  HTHUMBNAIL thumb = nullptr;
  D2D1_RECT_F at{};
};

struct Item {
  HWND hwnd = nullptr;
  std::wstring title;
  ComPtr<ID2D1Bitmap> icon;
  HTHUMBNAIL thumb = nullptr;
  int group = -1;
  std::vector<Part> parts;
};

struct Switcher {
  HWND hwnd = nullptr;
  Surface surface;
  ComPtr<ID2D1SolidColorBrush> br;
  ComPtr<IDWriteTextFormat> fTitle;
  std::vector<Item> items;
  std::vector<LayoutGroup> groups;
  int sel = 0, hover = -1;
  bool active = false, shown = false;
  float scale = 1, W = 0, H = 0;
  float cardW = kMinCardW, cardH = 0, thumbH = 0;
  int cols = 1;
  RECT mon{};
  POINT shownAt{};
} s;

int Rows() { return s.items.empty() ? 0 : std::min(kMaxRows, ((int)s.items.size() + s.cols - 1) / s.cols); }
int Visible() { return std::min((int)s.items.size(), s.cols * kMaxRows); }

D2D1_RECT_F CardRect(int i) {
  const int row = i / s.cols, col = i % s.cols;
  const int inRow = std::min(s.cols, Visible() - row * s.cols);
  const float rowW = inRow * s.cardW + (inRow - 1) * kGap;
  const float x = (s.W - rowW) / 2 + col * (s.cardW + kGap), y = kPad + row * (s.cardH + kGap);
  return D2D1::RectF(x, y, x + s.cardW, y + s.cardH);
}

ComPtr<ID2D1Bitmap> WindowIcon(ID2D1DeviceContext* dc, HWND h) {
  if (ComPtr<ID2D1Bitmap> bar = BarWindowIcon(h)) return bar;
  DWORD_PTR icon = 0;
  SendMessageTimeoutW(h, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 50, &icon);
  if (!icon) SendMessageTimeoutW(h, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 50, &icon);
  if (!icon) icon = (DWORD_PTR)GetClassLongPtrW(h, GCLP_HICONSM);
  if (!icon) icon = (DWORD_PTR)GetClassLongPtrW(h, GCLP_HICON);
  return icon ? BitmapFromIcon(dc, BarGfx().wic.Get(), (HICON)icon) : nullptr;
}

void ShowThumb(HTHUMBNAIL t, float ax, float ay, float aw, float ah) {
  SIZE src{};
  if (FAILED(DwmQueryThumbnailSourceSize(t, &src)) || src.cx <= 0 || src.cy <= 0) return;
  const float k = std::min(aw / src.cx, ah / src.cy), tw = src.cx * k, th = src.cy * k;
  DWM_THUMBNAIL_PROPERTIES p{};
  p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
  p.rcDestination = {(LONG)std::lround((ax + (aw - tw) / 2) * s.scale), (LONG)std::lround((ay + (ah - th) / 2) * s.scale),
                     (LONG)std::lround((ax + (aw + tw) / 2) * s.scale), (LONG)std::lround((ay + (ah + th) / 2) * s.scale)};
  p.fVisible = TRUE;
  p.opacity = 255;
  p.fSourceClientAreaOnly = FALSE;
  DwmUpdateThumbnailProperties(t, &p);
}

void PlaceParts(Item& it, float ax, float ay, float aw, float ah) {
  const LayoutGroup& grp = s.groups[it.group];
  const float W = (float)(grp.work.right - grp.work.left), H = (float)(grp.work.bottom - grp.work.top);
  if (W <= 0 || H <= 0) return;
  const float k = std::min(aw / W, ah / H), ox = ax + (aw - W * k) / 2, oy = ay + (ah - H * k) / 2;
  for (size_t j = 0; j < it.parts.size(); ++j) {
    Part& p = it.parts[j];
    const RECT& r = grp.rects[j];
    p.at = D2D1::RectF(ox + (r.left - grp.work.left) * k + 2, oy + (r.top - grp.work.top) * k + 2, ox + (r.right - grp.work.left) * k - 2,
                       oy + (r.bottom - grp.work.top) * k - 2);
    if (!p.thumb && FAILED(DwmRegisterThumbnail(s.hwnd, p.hwnd, &p.thumb))) p.thumb = nullptr;
    if (p.thumb) ShowThumb(p.thumb, p.at.left, p.at.top, p.at.right - p.at.left, p.at.bottom - p.at.top);
  }
}

void PlaceThumbs() {
  for (int i = 0; i < (int)s.items.size(); ++i) {
    Item& it = s.items[i];
    if (i >= Visible()) break;
    if (it.group >= 0) {
      D2D1_RECT_F c = CardRect(i);
      PlaceParts(it, c.left + 10, c.top + kTitleH, s.cardW - 20, s.thumbH);
      continue;
    }
    if (!it.thumb && FAILED(DwmRegisterThumbnail(s.hwnd, it.hwnd, &it.thumb))) it.thumb = nullptr;
    SIZE src{};
    if (!it.thumb || FAILED(DwmQueryThumbnailSourceSize(it.thumb, &src)) || src.cx <= 0 || src.cy <= 0) continue;
    D2D1_RECT_F c = CardRect(i);
    const float ax = c.left + 10, ay = c.top + kTitleH, aw = s.cardW - 20, ah = s.thumbH;
    const float k = std::min(aw / src.cx, ah / src.cy), tw = src.cx * k, th = src.cy * k;
    DWM_THUMBNAIL_PROPERTIES p{};
    p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
    p.rcDestination = {(LONG)std::lround((ax + (aw - tw) / 2) * s.scale), (LONG)std::lround((ay + (ah - th) / 2) * s.scale),
                       (LONG)std::lround((ax + (aw + tw) / 2) * s.scale), (LONG)std::lround((ay + (ah + th) / 2) * s.scale)};
    p.fVisible = TRUE;
    p.opacity = 255;
    p.fSourceClientAreaOnly = FALSE;
    DwmUpdateThumbnailProperties(it.thumb, &p);
  }
}

void Paint() {
  if (!s.shown) return;
  Gfx& gfx = BarGfx();
  ID2D1DeviceContext* dc = s.surface.Begin(gfx, s.scale);
  if (!dc) return;
  if (!s.br) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &s.br);
  if (!s.fTitle && gfx.dwrite) {
    gfx.dwrite->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                 DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"", &s.fTitle);
    s.fTitle->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    s.fTitle->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    gfx.dwrite->CreateEllipsisTrimmingSign(s.fTitle.Get(), &sign);
    s.fTitle->SetTrimming(&trim, sign.Get());
  }
  ID2D1SolidColorBrush* br = s.br.Get();
  const bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x18181f) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    br->SetColor(Rgba(0x14141a, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, s.W, s.H), br);
  }
  for (int i = 0; i < Visible(); ++i) {
    Item& it = s.items[i];
    const D2D1_RECT_F c = CardRect(i);
    const bool selected = i == s.sel, hot = i == s.hover;
    if (selected || hot) {
      br->SetColor(Rgba(0xffffff, selected ? 0.10f : 0.06f));
      dc->FillRoundedRectangle(D2D1::RoundedRect(c, 10, 10), br);
    }
    if (selected) {
      br->SetColor(Rgba(g_theme.accent));
      dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.left + 1, c.top + 1, c.right - 1, c.bottom - 1), 9, 9), br, 2);
    }
    float tx = c.left + 12;
    if (it.group >= 0) {
      for (Part& p : it.parts) {
        if (!p.icon) p.icon = WindowIcon(dc, p.hwnd);
        if (p.icon) {
          dc->DrawBitmap(p.icon.Get(), D2D1::RectF(tx, c.top + 10, tx + 16, c.top + 26), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
          tx += 20;
        }
        if (!p.thumb) {
          br->SetColor(Rgba(0xffffff, 0.04f));
          dc->FillRoundedRectangle(D2D1::RoundedRect(p.at, 4, 4), br);
        }
      }
      if (tx > c.left + 12) tx += 4;
    } else {
      if (!it.icon) it.icon = WindowIcon(dc, it.hwnd);
      if (it.icon) {
        dc->DrawBitmap(it.icon.Get(), D2D1::RectF(tx, c.top + 10, tx + 16, c.top + 26), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        tx += 24;
      }
    }
    br->SetColor(selected ? Rgba(0xffffff) : Rgba(0xc9c9d3));
    if (s.fTitle) dc->DrawTextW(it.title.c_str(), (UINT32)it.title.size(), s.fTitle.Get(), D2D1::RectF(tx, c.top + 3, c.right - 12, c.top + kTitleH - 1), br);
    if (it.group < 0 && !it.thumb) {
      br->SetColor(Rgba(0xffffff, 0.04f));
      dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.left + 10, c.top + kTitleH, c.right - 10, c.top + kTitleH + s.thumbH), 6, 6), br);
      if (it.icon) {
        const float cx = (c.left + c.right) / 2, cy = c.top + kTitleH + s.thumbH / 2;
        dc->DrawBitmap(it.icon.Get(), D2D1::RectF(cx - 24, cy - 24, cx + 24, cy + 24), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
      }
    }
  }
  if (!s.surface.End()) {
    s.surface.Reset();
    s.br.Reset();
  }
}

void Show() {
  if (s.shown || s.items.empty()) return;
  KillTimer(s.hwnd, kShowTimer);
  HWND fg = GetForegroundWindow();
  MONITORINFO mi{sizeof mi};
  GetMonitorInfoW(MonitorFromWindow(fg ? fg : s.hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
  s.mon = mi.rcWork;
  UINT dpi = GetDpiForWindow(s.hwnd);
  s.scale = (dpi ? dpi : 96) / 96.f;
  const float monW = (mi.rcWork.right - mi.rcWork.left) / s.scale, monH = (mi.rcWork.bottom - mi.rcWork.top) / s.scale;
  const int n = std::max(1, (int)s.items.size());
  const float room = monW * 0.92f - 2 * kPad;
  s.cardW = std::clamp((room - (n - 1) * kGap) / n, kMinCardW, kMaxCardW);
  s.cols = std::min(n, std::max(1, (int)((room + kGap) / (s.cardW + kGap))));
  s.thumbH = std::round((s.cardW - 20) * 0.6f);
  s.cardH = kTitleH + s.thumbH + 10;
  const int rows = std::min(kMaxRows, (n + s.cols - 1) / s.cols);
  if (rows * s.cardH + (rows - 1) * kGap + 2 * kPad > monH * 0.9f) {
    const float k = (monH * 0.9f - 2 * kPad - (rows - 1) * kGap) / (rows * s.cardH);
    s.cardW = std::round(s.cardW * k);
    s.thumbH = std::round((s.cardW - 20) * 0.6f);
    s.cardH = kTitleH + s.thumbH + 10;
  }
  s.W = s.cols * s.cardW + (s.cols - 1) * kGap + 2 * kPad;
  s.H = Rows() * s.cardH + (Rows() - 1) * kGap + 2 * kPad;
  const int w = (int)std::lround(s.W * s.scale), h = (int)std::lround(s.H * s.scale);
  const int x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2, y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - h) / 2;
  GetCursorPos(&s.shownAt);
  SetWindowPos(s.hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  s.shown = true;
  PlaceThumbs();
  Paint();
}

void Close() {
  KillTimer(s.hwnd, kShowTimer);
  s.active = false;
  for (Item& it : s.items) {
    if (it.thumb) DwmUnregisterThumbnail(it.thumb);
    for (Part& p : it.parts)
      if (p.thumb) DwmUnregisterThumbnail(p.thumb);
  }
  s.items.clear();
  s.groups.clear();
  s.hover = -1;
  if (s.shown) {
    s.shown = false;
    ShowWindow(s.hwnd, SW_HIDE);
  }
  s.surface.Reset();
  s.br.Reset();
  s.fTitle.Reset();
}

void Select(int i) {
  const int n = Visible();
  if (!n) return;
  s.sel = ((i % n) + n) % n;
  Paint();
}

void Commit(WORD altVk, HWND focus = nullptr) {
  HWND target = s.sel >= 0 && s.sel < (int)s.items.size() ? s.items[s.sel].hwnd : nullptr;
  const int group = target ? s.items[s.sel].group : -1;
  LayoutGroup grp = group >= 0 ? s.groups[group] : LayoutGroup{};
  Close();
  if (group >= 0) {
    LayoutGroupShow(grp, focus ? focus : target);
  } else if (target && IsWindow(target)) {
    if (IsIconic(target)) ShowWindow(target, SW_RESTORE);
    HWND fg = GetForegroundWindow();
    const DWORD me = GetCurrentThreadId(), them = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    const bool attached = them && them != me && AttachThreadInput(me, them, TRUE);
    SetForegroundWindow(target);
    BringWindowToTop(target);
    if (attached) AttachThreadInput(me, them, FALSE);
  }
  if (altVk) SwitcherReleaseAlt(altVk);
}

void CloseChosen() {
  if (s.sel < 0 || s.sel >= (int)s.items.size()) return;
  Item& it = s.items[s.sel];
  if (it.group >= 0) return;
  PostMessageW(it.hwnd, WM_SYSCOMMAND, SC_CLOSE, 0);
  if (it.thumb) DwmUnregisterThumbnail(it.thumb);
  s.items.erase(s.items.begin() + s.sel);
  if (s.items.empty()) {
    Close();
    SwitcherHookDone();
    return;
  }
  if (s.sel >= (int)s.items.size()) s.sel = (int)s.items.size() - 1;
  s.shown = false;
  for (Item& x : s.items) {
    if (x.thumb) { DwmUnregisterThumbnail(x.thumb); x.thumb = nullptr; }
    for (Part& p : x.parts)
      if (p.thumb) { DwmUnregisterThumbnail(p.thumb); p.thumb = nullptr; }
  }
  Show();
}

int HitCard(float x, float y) {
  for (int i = 0; i < Visible(); ++i) {
    D2D1_RECT_F c = CardRect(i);
    if (x >= c.left && x < c.right && y >= c.top && y < c.bottom) return i;
  }
  return -1;
}

LRESULT CALLBACK SwitcherProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_TIMER:
      if (wp == kShowTimer) Show();
      return 0;
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
      POINT pt;
      GetCursorPos(&pt);
      if (pt.x == s.shownAt.x && pt.y == s.shownAt.y) return 0;
      s.shownAt = {-100000, -100000};
      int h = HitCard(GET_X_LPARAM(lp) / s.scale, GET_Y_LPARAM(lp) / s.scale);
      if (h != s.hover) {
        s.hover = h;
        if (h >= 0) s.sel = h;
        Paint();
      }
      TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd, 0};
      TrackMouseEvent(&tme);
      return 0;
    }
    case WM_MOUSELEAVE:
      s.hover = -1;
      Paint();
      return 0;
    case WM_LBUTTONUP: {
      int h = HitCard(GET_X_LPARAM(lp) / s.scale, GET_Y_LPARAM(lp) / s.scale);
      if (h >= 0) {
        s.sel = h;
        HWND focus = nullptr;
        const float x = GET_X_LPARAM(lp) / s.scale, y = GET_Y_LPARAM(lp) / s.scale;
        for (Part& p : s.items[h].parts)
          if (x >= p.at.left && x < p.at.right && y >= p.at.top && y < p.at.bottom) focus = p.hwnd;
        SwitcherHookDone();
        Commit(0, focus);
      }
      return 0;
    }
    case WM_MBUTTONUP: {
      int h = HitCard(GET_X_LPARAM(lp) / s.scale, GET_Y_LPARAM(lp) / s.scale);
      if (h >= 0) {
        s.sel = h;
        CloseChosen();
      }
      return 0;
    }
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

bool EnsureWindow() {
  if (s.hwnd) return true;
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSEXW wc{sizeof wc};
  wc.hInstance = inst;
  wc.lpfnWndProc = SwitcherProc;
  wc.lpszClassName = L"UmbraSwitcher";
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  RegisterClassExW(&wc);
  s.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP, L"UmbraSwitcher", L"Umbra switcher",
                           WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, inst, nullptr);
  if (!s.hwnd) return false;
  s.surface.hwnd = s.hwnd;
  ApplyBackdrop(s.hwnd, true);
  return true;
}

}

void SwitcherKey(int action, WPARAM arg) {
  switch (action) {
    case kSwitchNext:
    case kSwitchPrev:
      if (!s.active) {
        if (!EnsureWindow()) return;
        s.items.clear();
        const std::vector<HWND> list = BarSwitchList();
        s.groups = LayoutGroups(list);
        const HWND front = GetAncestor(GetForegroundWindow(), GA_ROOTOWNER);
        std::erase_if(s.groups, [&](const LayoutGroup& g) { return std::find(g.wins.begin(), g.wins.end(), front) != g.wins.end(); });
        std::vector<bool> listed(s.groups.size());
        auto title = [](HWND h) {
          wchar_t t[256] = {};
          GetWindowTextW(h, t, 256);
          return std::wstring(t);
        };
        for (HWND h : list) {
          int gi = -1;
          for (int k = 0; k < (int)s.groups.size(); ++k)
            if (std::find(s.groups[k].wins.begin(), s.groups[k].wins.end(), h) != s.groups[k].wins.end()) gi = k;
          Item it;
          it.hwnd = h;
          if (gi < 0) {
            it.title = title(h);
          } else {
            if (listed[gi]) continue;
            listed[gi] = true;
            it.group = gi;
            LayoutGroup& grp = s.groups[gi];
            std::vector<size_t> order(grp.wins.size());
            for (size_t k = 0; k < order.size(); ++k) order[k] = k;
            std::sort(order.begin(), order.end(), [&](size_t x, size_t y) {
              const RECT &a = grp.rects[x], &b = grp.rects[y];
              return a.left != b.left ? a.left < b.left : a.top < b.top;
            });
            LayoutGroup sorted{{}, {}, grp.work};
            for (size_t k : order) {
              sorted.wins.push_back(grp.wins[k]);
              sorted.rects.push_back(grp.rects[k]);
              Part p;
              p.hwnd = grp.wins[k];
              it.parts.push_back(std::move(p));
              if (!it.title.empty()) it.title += L"  \u00b7  ";
              it.title += title(grp.wins[k]);
            }
            it.hwnd = grp.wins.front();
            grp = std::move(sorted);
          }
          s.items.push_back(std::move(it));
        }
        if (s.items.empty()) {
          SwitcherHookDone();
          if (arg) SwitcherReleaseAlt((WORD)arg);
          return;
        }
        s.active = true;
        s.sel = s.items.size() > 1 && s.items[0].hwnd == GetAncestor(GetForegroundWindow(), GA_ROOTOWNER)
                    ? (action == kSwitchNext ? 1 : (int)s.items.size() - 1)
                    : 0;
        if (s.sel >= Visible()) s.sel = Visible() - 1;
        SetTimer(s.hwnd, kShowTimer, kShowAfterMs, nullptr);
      } else {
        Select(s.sel + (action == kSwitchNext ? 1 : -1));
      }
      return;
    case kSwitchLeft: Select(s.sel - 1); return;
    case kSwitchRight: Select(s.sel + 1); return;
    case kSwitchUp: Select(s.sel - s.cols); return;
    case kSwitchDown: Select(s.sel + s.cols); return;
    case kSwitchClose: CloseChosen(); return;
    case kSwitchCommit:
      if (s.active) Commit((WORD)arg);
      else if (arg) SwitcherReleaseAlt((WORD)arg);
      return;
    case kSwitchCancel:
      Close();
      return;
  }
}

bool SwitcherOpen() { return s.active; }

void SwitcherApplyTheme() {
  if (s.hwnd) ApplyBackdrop(s.hwnd, true);
}
