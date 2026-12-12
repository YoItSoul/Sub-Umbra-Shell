#include "shell.h"
#include <shlwapi.h>
#include <commoncontrols.h>
#include <dbt.h>
#include <unordered_set>
#include <psapi.h>
#pragma comment(lib, "shlwapi.lib")

namespace {

constexpr wchar_t kClass[] = L"UmbraFiles";
constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\umbra-index";
constexpr UINT WM_F_LISTED = WM_APP + 1, WM_F_CHANGED = WM_APP + 2, WM_F_FOUND = WM_APP + 3, WM_F_DRIVES = WM_APP + 4, WM_F_ICONS = WM_APP + 5;
constexpr UINT_PTR kTimerSearch = 1, kTimerChange = 2, kTimerRelease = 3;
constexpr ULONG_PTR kCopyOpen = 0x55465031;

constexpr float kTabsH = 42, kToolH = 50, kStatusH = 28, kSideW = 224, kRowH = 32, kHeadH = 32, kCapW = 46;
constexpr float kCellW = 116, kCellH = 118, kDriveW = 300, kDriveH = 72;
constexpr float kNameMin = 220, kDateW = 170, kTypeW = 160, kSizeW = 96;

struct Entry {
  std::wstring name;
  std::shared_ptr<const std::wstring> in;
  std::wstring shown;
  const std::wstring* type = nullptr;
  uint64_t size = 0, total = 0, free = 0;
  FILETIME modified{};
  DWORD attrs = 0;
  int icon = -1;
  bool dir = false, drive = false, root = false;
  const std::wstring& Shown() const { return shown.empty() ? name : shown; }
  std::wstring Path() const;
  const std::wstring& Where() const {
    static const std::wstring none;
    return in ? *in : none;
  }
  const std::wstring& Type() const {
    static const std::wstring none;
    return type ? *type : none;
  }
};

struct IconPixels {
  int side = 0;
  std::vector<BYTE> bits;
};

struct ThumbPixels {
  int w = 0, h = 0;
  std::vector<BYTE> bits;
};

struct Shared {
  std::mutex lock;
  std::unordered_map<std::wstring, std::pair<int, std::wstring>> byExt;
  bool showAll = false, showSuper = false, showExt = true;
} g_shared;

std::wstring ExtOf(const std::wstring& name) {
  size_t d = name.find_last_of(L'.');
  return d == std::wstring::npos || d == 0 ? std::wstring() : Lower(name.substr(d));
}

std::wstring Join(const std::wstring& dir, const std::wstring& name) {
  if (dir.empty()) return name;
  return dir.back() == L'\\' ? dir + name : dir + L"\\" + name;
}

std::wstring Parent(const std::wstring& path) {
  if (path.size() <= 3 && path.size() >= 2 && path[1] == L':') return {};
  size_t s = path.find_last_of(L'\\');
  if (s == std::wstring::npos) return {};
  if (path.rfind(L"\\\\", 0) == 0) {
    size_t share = path.find(L'\\', 2);
    if (share == std::wstring::npos || s <= share) return {};
  }
  std::wstring p = path.substr(0, s);
  if (p.size() == 2 && p[1] == L':') p += L'\\';
  return p;
}

std::wstring Entry::Path() const { return root ? name + L"\\" : in ? Join(*in, name) : name; }

std::wstring LastPart(const std::wstring& path) {
  if (path.size() <= 3 && path.size() >= 2 && path[1] == L':') return path.substr(0, 2);
  size_t s = path.find_last_of(L'\\');
  return s == std::wstring::npos ? path : path.substr(s + 1);
}

std::wstring Normalize(std::wstring p) {
  while (!p.empty() && (p.back() == L' ' || p.back() == L'"')) p.pop_back();
  while (!p.empty() && (p.front() == L' ' || p.front() == L'"')) p.erase(p.begin());
  if (p.empty()) return p;
  wchar_t buf[4096];
  wchar_t exp[4096];
  if (ExpandEnvironmentStringsW(p.c_str(), exp, 4096) && exp[0]) p = exp;
  DWORD n = GetFullPathNameW(p.c_str(), 4096, buf, nullptr);
  if (n && n < 4096) p = buf;
  for (wchar_t& c : p) if (c == L'/') c = L'\\';
  while (p.size() > 3 && p.back() == L'\\') p.pop_back();
  if (p.size() == 2 && p[1] == L':') p += L'\\';
  if (p.size() >= 1) p[0] = (p.size() >= 2 && p[1] == L':') ? (wchar_t)towupper(p[0]) : p[0];
  return p;
}

bool IsDir(const std::wstring& p) {
  DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring SizeText(uint64_t b) {
  wchar_t s[64];
  if (b < (1ull << 20)) swprintf_s(s, L"%llu KB", (unsigned long long)((b + 1023) / 1024));
  else if (b < (1ull << 30)) swprintf_s(s, L"%.1f MB", b / 1048576.0);
  else if (b < (1ull << 40)) swprintf_s(s, L"%.1f GB", b / 1073741824.0);
  else swprintf_s(s, L"%.1f TB", b / 1099511627776.0);
  return s;
}

std::wstring WhenText(const FILETIME& ft) {
  SYSTEMTIME u, l;
  if (!(ft.dwHighDateTime | ft.dwLowDateTime) || !FileTimeToSystemTime(&ft, &u) || !SystemTimeToTzSpecificLocalTime(nullptr, &u, &l)) return {};
  wchar_t d[64] = {}, t[64] = {};
  GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &l, nullptr, d, 64, nullptr);
  GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &l, nullptr, t, 64);
  return std::wstring(d) + L" " + t;
}

bool OwnIcon(const std::wstring& ext) {
  static const wchar_t* own[] = {L".exe", L".lnk", L".ico", L".url", L".cur", L".ani", L".scr", L".cpl", L".msc", L".appref-ms"};
  for (const wchar_t* e : own) if (ext == e) return true;
  return false;
}

bool NeedsOwnIcon(const Entry& e) {
  return e.dir ? (e.attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_SYSTEM)) != 0 : OwnIcon(ExtOf(e.name));
}

void Describe(Entry& e, int& ownLeft) {
  const std::wstring ext = e.dir ? std::wstring(L"<dir>") : ExtOf(e.name);
  if (ownLeft > 0 && NeedsOwnIcon(e)) {
    --ownLeft;
    SHFILEINFOW fi{};
    if (SHGetFileInfoW(e.Path().c_str(), 0, &fi, sizeof fi, SHGFI_SYSICONINDEX)) e.icon = fi.iIcon;
  }
  {
    std::lock_guard<std::mutex> l(g_shared.lock);
    auto it = g_shared.byExt.find(ext);
    if (it != g_shared.byExt.end()) {
      if (e.icon < 0) e.icon = it->second.first;
      e.type = &it->second.second;
      return;
    }
  }
  SHFILEINFOW fi{};
  const std::wstring probe = e.dir ? std::wstring(L"folder") : L"file" + ext;
  SHGetFileInfoW(probe.c_str(), e.dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &fi, sizeof fi,
                 SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX | SHGFI_TYPENAME);
  std::wstring type = fi.szTypeName;
  if (e.dir) type = L"File folder";
  std::lock_guard<std::mutex> l(g_shared.lock);
  auto& slot = g_shared.byExt.try_emplace(ext, fi.iIcon, type).first->second;
  if (e.icon < 0) e.icon = slot.first;
  e.type = &slot.second;
}

std::wstring ShownName(const Entry& e) {
  if (e.dir) return {};
  const std::wstring ext = ExtOf(e.name);
  if (ext == L".lnk" || ext == L".url" || (!g_shared.showExt && !ext.empty() && ext.size() < e.name.size()))
    return e.name.substr(0, e.name.size() - ext.size());
  return {};
}

bool Hidden(DWORD a) {
  if ((a & FILE_ATTRIBUTE_HIDDEN) && !g_shared.showAll) return true;
  if ((a & FILE_ATTRIBUTE_HIDDEN) && (a & FILE_ATTRIBUTE_SYSTEM) && !g_shared.showSuper) return true;
  return false;
}

std::vector<Entry> ListDrives() {
  std::vector<Entry> out;
  wchar_t buf[512];
  DWORD n = GetLogicalDriveStringsW(511, buf);
  for (const wchar_t* d = buf; n && *d; d += wcslen(d) + 1) {
    Entry e;
    e.root = true;
    e.name = std::wstring(d).substr(0, 2);
    e.dir = e.drive = true;
    const UINT kind = GetDriveTypeW(d);
    std::wstring label;
    if (kind == DRIVE_FIXED || kind == DRIVE_REMOVABLE) {
      wchar_t vol[MAX_PATH + 1] = {};
      if (GetVolumeInformationW(d, vol, MAX_PATH + 1, nullptr, nullptr, nullptr, nullptr, 0)) label = vol;
      ULARGE_INTEGER fr{}, tot{};
      if (GetDiskFreeSpaceExW(d, &fr, &tot, nullptr)) {
        e.total = tot.QuadPart;
        e.free = fr.QuadPart;
      }
    }
    static const std::wstring kinds[] = {L"Local Disk", L"Removable Disk", L"Network Drive", L"DVD Drive", L"Drive"};
    e.type = &kinds[kind == DRIVE_FIXED ? 0 : kind == DRIVE_REMOVABLE ? 1 : kind == DRIVE_REMOTE ? 2 : kind == DRIVE_CDROM ? 3 : 4];
    e.shown = (label.empty() ? *e.type : label) + L" (" + e.name + L")";
    SHFILEINFOW fi{};
    if (kind == DRIVE_FIXED || kind == DRIVE_REMOVABLE) SHGetFileInfoW(d, 0, &fi, sizeof fi, SHGFI_SYSICONINDEX);
    else SHGetFileInfoW(d, FILE_ATTRIBUTE_DIRECTORY, &fi, sizeof fi, SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES);
    e.icon = fi.iIcon;
    out.push_back(std::move(e));
  }
  return out;
}

bool g_perf = false;
double NowMs() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart * 1000.0 / f.QuadPart;
}
void PerfLog(const std::wstring& line) {
  if (!g_perf) return;
  FILE* f = nullptr;
  if (_wfopen_s(&f, (ShellDataDir() + L"\\files-perf.log").c_str(), L"a, ccs=UTF-8") == 0 && f) {
    fwprintf(f, L"%s\n", line.c_str());
    fclose(f);
  }
}

void SortEntries(std::vector<Entry>& items, int col, bool desc) {
  std::stable_sort(items.begin(), items.end(), [&](const Entry& a, const Entry& b) {
    if (a.dir != b.dir) return a.dir;
    int c = 0;
    if (col == 1) c = CompareFileTime(&a.modified, &b.modified);
    else if (col == 2) c = _wcsicmp(a.Type().c_str(), b.Type().c_str());
    else if (col == 3) c = a.size < b.size ? -1 : a.size > b.size ? 1 : 0;
    if (c == 0) c = StrCmpLogicalW(a.name.c_str(), b.name.c_str());
    return desc ? c > 0 : c < 0;
  });
}

struct Icons {
  uint32_t tab, gen;
  std::vector<std::pair<std::wstring, int>> icons;
};

void MemMark(const wchar_t* what) {
  if (!g_perf) return;
  PROCESS_MEMORY_COUNTERS_EX pm{sizeof pm};
  GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
  wchar_t line[160];
  swprintf_s(line, L"mem %-22s private %6.1f MB  working set %6.1f MB", what, pm.PrivateUsage / 1048576.0, pm.WorkingSetSize / 1048576.0);
  PerfLog(line);
}

struct Listing {
  double asked = 0, listed = 0;
  int sortCol = 0;
  bool sortDesc = false;
  uint32_t tab, gen;
  std::wstring path;
  std::vector<Entry> items;
  DWORD error = 0;
};

void ListWorker(HWND hwnd, Listing* L) {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  if (L->path.empty()) {
    L->items = ListDrives();
  } else {
    WIN32_FIND_DATAW fd;
    const std::wstring pattern = Join(L->path, L"*");
    const auto folder = std::make_shared<const std::wstring>(L->path);
    HANDLE f = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (f == INVALID_HANDLE_VALUE) {
      L->error = GetLastError();
      if (L->error == ERROR_FILE_NOT_FOUND) L->error = 0;
    } else {
      do {
        if (fd.cFileName[0] == L'.' && (!fd.cFileName[1] || (fd.cFileName[1] == L'.' && !fd.cFileName[2]))) continue;
        if (Hidden(fd.dwFileAttributes)) continue;
        Entry e;
        e.name = fd.cFileName;
        e.in = folder;
        e.dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e.attrs = fd.dwFileAttributes;
        e.size = e.dir ? 0 : ((uint64_t)fd.nFileSizeHigh << 32 | fd.nFileSizeLow);
        e.modified = fd.ftLastWriteTime;
        L->items.push_back(std::move(e));
      } while (FindNextFileW(f, &fd));
      FindClose(f);
    }
    int none = 0;
    std::vector<std::wstring> own;
    for (Entry& e : L->items) {
      Describe(e, none);
      e.shown = ShownName(e);
      if (NeedsOwnIcon(e) && own.size() < 5000) own.push_back(e.Path());
    }
    SortEntries(L->items, L->sortCol, L->sortDesc);
    const uint32_t tab = L->tab, gen = L->gen;
    L->listed = NowMs();
    if (!PostMessageW(hwnd, WM_F_LISTED, 0, (LPARAM)L)) delete L;
    if (!own.empty()) {
      auto* I = new Icons{tab, gen, {}};
      const size_t batch = 64;
      for (size_t i = 0; i < own.size(); ++i) {
        SHFILEINFOW fi{};
        if (SHGetFileInfoW(own[i].c_str(), 0, &fi, sizeof fi, SHGFI_SYSICONINDEX)) I->icons.push_back({own[i], fi.iIcon});
        if (I->icons.size() >= batch || i + 1 == own.size()) {
          if (!PostMessageW(hwnd, WM_F_ICONS, 0, (LPARAM)I)) { delete I; break; }
          I = i + 1 < own.size() ? new Icons{tab, gen, {}} : nullptr;
        }
      }
      delete I;
    }
    CoUninitialize();
    return;
  }
  CoUninitialize();
  L->listed = NowMs();
  if (!PostMessageW(hwnd, WM_F_LISTED, 0, (LPARAM)L)) delete L;
}

struct Found {
  uint32_t tab, gen;
  std::wstring query;
  std::vector<Entry> items;
  bool fromIndex = false;
};

struct Ask {
  uint32_t tab = 0, gen = 0;
  std::wstring query, scope;
  HWND hwnd = nullptr;
};
std::mutex g_askLock;
Ask g_ask;
HANDLE g_askEvent = nullptr;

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

bool Under(const std::wstring& path, const std::wstring& scope) {
  if (scope.empty()) return true;
  if (path.size() <= scope.size() || _wcsnicmp(path.c_str(), scope.c_str(), scope.size()) != 0) return false;
  return scope.back() == L'\\' || path[scope.size()] == L'\\';
}

std::vector<std::wstring> Terms(const std::wstring& q) {
  std::vector<std::wstring> t;
  std::wstring low = Lower(q);
  for (size_t i = 0; i < low.size();) {
    size_t j = low.find(L' ', i);
    if (j == std::wstring::npos) j = low.size();
    if (j > i) t.push_back(low.substr(i, j - i));
    i = j + 1;
  }
  return t;
}

void Walk(const std::wstring& scope, const std::vector<std::wstring>& terms, std::vector<std::wstring>& out, const Ask& asked) {
  std::vector<std::wstring> stack{scope};
  const ULONGLONG until = GetTickCount64() + 4000;
  size_t seen = 0;
  while (!stack.empty() && out.size() < 200 && seen < 400000 && GetTickCount64() < until) {
    {
      std::lock_guard<std::mutex> l(g_askLock);
      if (g_ask.gen != asked.gen || g_ask.tab != asked.tab) return;
    }
    std::wstring dir = std::move(stack.back());
    stack.pop_back();
    WIN32_FIND_DATAW fd;
    HANDLE f = FindFirstFileExW(Join(dir, L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (f == INVALID_HANDLE_VALUE) continue;
    do {
      if (fd.cFileName[0] == L'.' && (!fd.cFileName[1] || (fd.cFileName[1] == L'.' && !fd.cFileName[2]))) continue;
      if (Hidden(fd.dwFileAttributes)) continue;
      ++seen;
      const std::wstring path = Join(dir, fd.cFileName);
      const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
      if (isDir && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) stack.push_back(path);
      const std::wstring low = Lower(fd.cFileName);
      bool all = true;
      for (const std::wstring& t : terms) if (low.find(t) == std::wstring::npos) { all = false; break; }
      if (all) out.push_back(path);
    } while (FindNextFileW(f, &fd) && out.size() < 200);
    FindClose(f);
  }
}

void SearchWorker() {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  HANDLE pipe = INVALID_HANDLE_VALUE;
  std::vector<char> buf(512 * 1024);
  for (;;) {
    WaitForSingleObject(g_askEvent, INFINITE);
    Ask a;
    {
      std::lock_guard<std::mutex> l(g_askLock);
      a = g_ask;
    }
    if (a.query.empty()) continue;
    auto* res = new Found{a.tab, a.gen, a.query, {}, false};
    std::vector<std::wstring> paths;
    std::wstring q = a.query;
    const std::wstring top = LastPart(a.scope);
    if (!a.scope.empty() && !(top.size() == 2 && top[1] == L':') && top.find(L' ') == std::wstring::npos) q += L" " + top;
    bool answered = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
      if (pipe == INVALID_HANDLE_VALUE) {
        pipe = CreateFileW(kPipeName, FILE_GENERIC_READ | FILE_WRITE_DATA, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) break;
        if (!IsRealIndex(pipe)) { CloseHandle(pipe); pipe = INVALID_HANDLE_VALUE; break; }
      }
      std::string req = "Q1";
      uint16_t want = 50;
      req.append((const char*)&want, 2);
      req += Utf8(q);
      DWORD put = 0, got = 0;
      if (!WriteFile(pipe, req.data(), (DWORD)req.size(), &put, nullptr) || !ReadFile(pipe, buf.data(), (DWORD)buf.size(), &got, nullptr) || got < 4) {
        CloseHandle(pipe);
        pipe = INVALID_HANDLE_VALUE;
        continue;
      }
      answered = true;
      uint32_t count;
      memcpy(&count, buf.data(), 4);
      size_t at = 4;
      for (uint32_t i = 0; i < count && at + 7 <= got; ++i) {
        uint16_t n;
        memcpy(&n, &buf[at + 5], 2);
        at += 7;
        if (at + n > got) break;
        std::wstring p = Wide(&buf[at], n);
        at += n;
        if (Under(p, a.scope)) paths.push_back(std::move(p));
      }
      break;
    }
    res->fromIndex = answered;
    if (!answered && !a.scope.empty()) Walk(a.scope, Terms(a.query), paths, a);
    int own = 200;
    for (const std::wstring& p : paths) {
      WIN32_FILE_ATTRIBUTE_DATA d;
      if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d) || Hidden(d.dwFileAttributes)) continue;
      Entry e;
      e.in = std::make_shared<const std::wstring>(Parent(p));
      e.name = LastPart(p);

      e.dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
      e.attrs = d.dwFileAttributes;
      e.size = e.dir ? 0 : ((uint64_t)d.nFileSizeHigh << 32 | d.nFileSizeLow);
      e.modified = d.ftLastWriteTime;
      Describe(e, own);
      e.shown = ShownName(e);
      res->items.push_back(std::move(e));
    }
    if (!PostMessageW(a.hwnd, WM_F_FOUND, 0, (LPARAM)res)) delete res;
  }
}

bool IsWordChar(wchar_t c) { return iswalnum(c) || c == L'_'; }

struct Field {
  std::wstring text;
  size_t caret = 0, anchor = 0;
  float scrollX = 0;
  size_t Lo() const { return std::min(caret, anchor); }
  size_t Hi() const { return std::max(caret, anchor); }
  void Set(const std::wstring& t) { text = t; caret = anchor = t.size(); scrollX = 0; }
  void SelectAll() { anchor = 0; caret = text.size(); }
  void Insert(const std::wstring& s) {
    const size_t lo = Lo();
    text.erase(lo, Hi() - lo);
    text.insert(lo, s);
    caret = anchor = lo + s.size();
  }
  int Key(WPARAM vk, bool ctrl, bool shift, HWND hwnd) {
    auto move = [&](size_t to) { caret = to; if (!shift) anchor = to; return 1; };
    switch (vk) {
      case VK_LEFT: {
        if (!shift && caret != anchor) return move(Lo());
        size_t c = caret;
        if (c > 0) { --c; if (ctrl) { while (c > 0 && !IsWordChar(text[c])) --c; while (c > 0 && IsWordChar(text[c - 1])) --c; } }
        return move(c);
      }
      case VK_RIGHT: {
        if (!shift && caret != anchor) return move(Hi());
        size_t c = caret;
        if (c < text.size()) { ++c; if (ctrl) { while (c < text.size() && IsWordChar(text[c])) ++c; while (c < text.size() && !IsWordChar(text[c])) ++c; } }
        return move(c);
      }
      case VK_HOME: return move(0);
      case VK_END: return move(text.size());
      case VK_BACK:
        if (caret == anchor && caret > 0) {
          size_t from = caret - 1;
          if (ctrl) { while (from > 0 && !IsWordChar(text[from])) --from; while (from > 0 && IsWordChar(text[from - 1])) --from; }
          anchor = from;
        }
        Insert(L"");
        return 2;
      case VK_DELETE:
        if (caret == anchor && caret < text.size()) anchor = caret + 1;
        Insert(L"");
        return 2;
    }
    if (!ctrl) return 0;
    if (vk == 'A') { SelectAll(); return 1; }
    if ((vk == 'C' || vk == 'X') && Hi() > Lo() && OpenClipboard(hwnd)) {
      const std::wstring s = text.substr(Lo(), Hi() - Lo());
      EmptyClipboard();
      if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t))) {
        memcpy(GlobalLock(g), s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(g);
        if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
      }
      CloseClipboard();
      if (vk == 'X') { Insert(L""); return 2; }
      return 1;
    }
    if (vk == 'V' && OpenClipboard(hwnd)) {
      std::wstring s;
      if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) { if (auto* p = (const wchar_t*)GlobalLock(h)) { s = p; GlobalUnlock(h); } }
      CloseClipboard();
      for (wchar_t& c : s) if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
      Insert(s.substr(0, 2048));
      return 2;
    }
    return 0;
  }
  bool Char(wchar_t c) {
    if (c < 32 || c == 127 || text.size() >= 4096) return false;
    Insert(std::wstring(1, c));
    return true;
  }
};

struct Tab {
  uint32_t id = 0;
  std::wstring path;
  std::vector<std::wstring> back, fwd;
  std::vector<Entry> items;
  std::vector<char> sel;
  int focus = -1, anchor = -1;
  float scroll = 0;
  uint32_t gen = 0;
  bool loading = false, results = false, searching = false;
  DWORD error = 0;
  std::wstring query;
  std::wstring selectAfter;
  bool renameAfter = false;
  std::vector<std::wstring> keepSel;
  int keepFocus = -1;
};

enum Kind {
  kNone, kTab, kTabClose, kNewTab, kCapMin, kCapMax, kCapClose, kBack, kFwd, kUp, kRefresh, kCrumb, kPathBox, kSearchBox,
  kViewList, kViewGrid, kSide, kHeader, kRow, kContent, kScroll
};

struct Region {
  int kind, index;
  D2D1_RECT_F r;
};

enum Focus { kFocusList, kFocusPath, kFocusSearch, kFocusRename };

struct SideItem {
  std::wstring name, path;
  int icon = -1;
  bool header = false, drive = false;
  uint64_t total = 0, free = 0;
};

class DropTarget;

struct Win {
  HWND hwnd = nullptr;
  float scale = 1;
  ComPtr<ID2D1Factory> d2d;
  ComPtr<IDWriteFactory> dwrite;
  ComPtr<IWICImagingFactory> wic;
  ComPtr<IWICBitmap> pixels;
  ComPtr<ID2D1RenderTarget> rt;
  int pw = 0, ph = 0;
  ComPtr<ID2D1SolidColorBrush> br;
  ComPtr<IDWriteTextFormat> fText, fRight, fSmall, fHead, fGlyph, fGlyphSmall, fCell, fTitle;
  ComPtr<IImageList> ilSmall, ilBig;
  std::unordered_map<int, ComPtr<ID2D1Bitmap>> iconsSmall, iconsBig;
  std::unordered_map<int, IconPixels> pixSmall, pixBig;
  std::unordered_map<std::wstring, ThumbPixels> thumbs;
  std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap>> thumbBitmaps;
  std::vector<std::unique_ptr<Tab>> tabs;
  int cur = 0;
  bool grid = false;
  int sortCol = 0;
  bool sortDesc = false;
  std::vector<std::wstring> pins;
  std::vector<Entry> drives;
  std::vector<SideItem> side;
  std::vector<Region> regions;
  Region hover{kNone, -1, {}}, pressed{kNone, -1, {}};
  Focus focus = kFocusList;
  Field path, search, rename;
  int renameIndex = -1;
  bool keyboard = false;
  POINT downAt{};
  bool downOnSelected = false, dragging = false, banding = false, bandAdd = false;
  D2D1_POINT_2F bandFrom{}, bandTo{};
  std::vector<char> bandBase;
  float scrollGrab = 0;
  std::wstring typed;
  ULONGLONG typedAt = 0;
  HANDLE watchStop = nullptr;
  uint32_t watchToken = 0;
  bool changePending = false;
  ComPtr<IContextMenu2> menu2;
  ComPtr<IContextMenu3> menu3;
  DropTarget* drop = nullptr;
  int dropRow = -2;
  bool ownDrag = false;
  bool closing = false;
  bool dead = false;
  bool dirty = false;
  float listTop = 0, listBottom = 0, listLeft = 0, listRight = 0;
  int cols = 1;
};
std::vector<std::unique_ptr<Win>> g_wins;
Win* w = nullptr;
uint32_t g_nextTab = 1;
std::vector<std::wstring> g_pins;

struct Use {
  Win* prev;
  explicit Use(Win* x) : prev(w) { w = x; }
  ~Use() { w = prev; }
  Use(const Use&) = delete;
  Use& operator=(const Use&) = delete;
};

Win* OpenWindow(const std::wstring& path, const Win* from = nullptr, const POINT* at = nullptr, std::unique_ptr<Tab> tab = nullptr);

Tab& T() { return *w->tabs[w->cur]; }
void Paint();
void Navigate(Tab& t, const std::wstring& path, bool history = true, const std::wstring& select = L"");
void List(Tab& t);

std::wstring StatePath() { return ShellDataDir() + L"\\files.json"; }

std::wstring JsonEscape(const std::wstring& s) {
  std::wstring o;
  for (wchar_t c : s) {
    if (c == L'\\' || c == L'"') { o += L'\\'; o += c; }
    else if (c < 32) { wchar_t b[8]; swprintf_s(b, L"\\u%04x", c); o += b; }
    else o += c;
  }
  return o;
}

RECT g_saved{};
bool g_savedMax = false;

void LoadState() {
  const std::wstring j = ReadUtf8File(StatePath());
  w->grid = JsonString(j, L"view") == L"grid";
  const std::wstring sc = JsonString(j, L"sort");
  w->sortCol = sc == L"modified" ? 1 : sc == L"type" ? 2 : sc == L"size" ? 3 : 0;
  w->sortDesc = JsonString(j, L"order") == L"down";
  const std::wstring place = JsonString(j, L"place");
  int x, y, r, b, m = 0;
  if (swscanf_s(place.c_str(), L"%d %d %d %d %d", &x, &y, &r, &b, &m) == 5 && r - x > 200 && b - y > 150) {
    g_saved = {x, y, r, b};
    g_savedMax = m != 0;
  }
  std::wstring pins;
  const std::wstring raw = JsonString(j, L"pins");
  for (size_t i = 0; i < raw.size(); ++i) pins += raw[i] == L'\\' && i + 1 < raw.size() ? raw[++i] : raw[i];
  if (j.find(L"\"pins\"") == std::wstring::npos) {
    for (REFKNOWNFOLDERID id : {FOLDERID_Desktop, FOLDERID_Downloads, FOLDERID_Documents, FOLDERID_Pictures, FOLDERID_Music, FOLDERID_Videos}) {
      std::wstring p = KnownFolder(id);
      if (!p.empty()) g_pins.push_back(p);
    }
  } else {
    for (size_t i = 0; i < pins.size();) {
      size_t k = pins.find(L'|', i);
      if (k == std::wstring::npos) k = pins.size();
      if (k > i) g_pins.push_back(pins.substr(i, k - i));
      i = k + 1;
    }
  }
}

void SaveState() {
  WINDOWPLACEMENT wp{sizeof wp};
  GetWindowPlacement(w->hwnd, &wp);
  const RECT& r = wp.rcNormalPosition;
  std::wstring pins;
  for (const std::wstring& p : g_pins) pins += (pins.empty() ? L"" : L"|") + p;
  static const wchar_t* sorts[] = {L"name", L"modified", L"type", L"size"};
  wchar_t place[96];
  swprintf_s(place, L"%ld %ld %ld %ld %d", r.left, r.top, r.right, r.bottom, wp.showCmd == SW_SHOWMAXIMIZED ? 1 : 0);
  std::wstring j = L"{\n  \"view\": \"" + std::wstring(w->grid ? L"grid" : L"list") + L"\",\n  \"sort\": \"" + sorts[w->sortCol] +
                   L"\",\n  \"order\": \"" + (w->sortDesc ? L"down" : L"up") + L"\",\n  \"place\": \"" + place + L"\",\n  \"pins\": \"" +
                   JsonEscape(pins) + L"\"\n}\n";
  WriteUtf8File(StatePath(), j);
}

ComPtr<IShellFolder> FolderOf(const std::wstring& path) {
  ComPtr<IShellFolder> f;
  PIDLIST_ABSOLUTE a = nullptr;
  if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &a, 0, nullptr))) {
    SHBindToObject(nullptr, a, nullptr, IID_PPV_ARGS(&f));
    CoTaskMemFree(a);
  }
  return f;
}

struct Items {
  ComPtr<IShellFolder> parent;
  std::vector<PIDLIST_ABSOLUTE> abs;
  std::vector<PCUITEMID_CHILD> kids;
  ~Items() { for (auto p : abs) CoTaskMemFree(p); }
  bool From(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return false;
    const std::wstring dir = Lower(Parent(paths[0]));
    for (const std::wstring& p : paths) {
      if (Lower(Parent(p)) != dir) continue;
      PIDLIST_ABSOLUTE a = nullptr;
      if (SUCCEEDED(SHParseDisplayName(p.c_str(), nullptr, &a, 0, nullptr))) abs.push_back(a);
    }
    if (abs.empty()) return false;
    PCUITEMID_CHILD first = nullptr;
    if (FAILED(SHBindToParent(abs[0], IID_PPV_ARGS(&parent), &first))) return false;
    for (auto a : abs) kids.push_back(ILFindLastID(a));
    return true;
  }
  template <class I> ComPtr<I> Get() {
    ComPtr<I> out;
    if (parent) parent->GetUIObjectOf(w->hwnd, (UINT)kids.size(), kids.data(), __uuidof(I), nullptr, (void**)out.GetAddressOf());
    return out;
  }
};

std::vector<std::wstring> SelectedPaths() {
  std::vector<std::wstring> out;
  Tab& t = T();
  for (size_t i = 0; i < t.items.size(); ++i)
    if (t.sel[i]) out.push_back(t.items[i].Path());
  return out;
}

bool InvokeVerb(IContextMenu* cm, const char* verb) {
  if (!cm) return false;
  HMENU m = CreatePopupMenu();
  cm->QueryContextMenu(m, 0, 1, 0x7FFF, CMF_NORMAL);
  wchar_t wverb[64];
  MultiByteToWideChar(CP_ACP, 0, verb, -1, wverb, 64);
  CMINVOKECOMMANDINFOEX ici{sizeof ici};
  ici.fMask = CMIC_MASK_UNICODE | (GetKeyState(VK_SHIFT) < 0 ? CMIC_MASK_SHIFT_DOWN : 0);
  ici.hwnd = w->hwnd;
  ici.lpVerb = verb;
  ici.lpVerbW = wverb;
  ici.nShow = SW_SHOWNORMAL;
  const HRESULT hr = cm->InvokeCommand((CMINVOKECOMMANDINFO*)&ici);
  DestroyMenu(m);
  return SUCCEEDED(hr);
}

bool VerbOnSelection(const char* verb) {
  Items it;
  if (!it.From(SelectedPaths())) return false;
  return InvokeVerb(it.Get<IContextMenu>().Get(), verb);
}

bool VerbOnFolder(const char* verb) {
  if (T().path.empty() || T().results) return false;
  ComPtr<IShellFolder> f = FolderOf(T().path);
  ComPtr<IContextMenu> cm;
  if (f) f->CreateViewObject(w->hwnd, IID_PPV_ARGS(&cm));
  return InvokeVerb(cm.Get(), verb);
}

struct Step {
  enum Kind { kRenamed, kCreated, kMoved, kRecycled } kind = kCreated;
  std::vector<std::wstring> from, to;
  std::vector<std::wstring> bin;
  bool Empty() const { return to.empty() && bin.empty(); }
};

enum OpWhat { kOpDelete, kOpCopy, kOpMove, kOpRename, kOpReverse };
struct Op {
  OpWhat what = kOpCopy;
  std::vector<std::wstring> paths;
  std::wstring dest;
  bool permanent = false, quiet = false;
  Step reverse;
  int dir = 0;
  DWORD clipSeq = 0;
};
struct Done {
  Step step;
  int dir;
  DWORD clipSeq;
};
constexpr UINT WM_F_DONE = WM_APP + 6;
std::vector<Step> g_undo, g_redo;
std::atomic<int> g_running{0};

std::wstring PathOfItem(IShellItem* si) {
  std::wstring out;
  PWSTR p = nullptr;
  if (si && SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
    out = p;
    CoTaskMemFree(p);
  }
  return out;
}

class Sink : public IFileOperationProgressSink {
 public:
  Step step;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** p) override {
    if (riid == IID_IUnknown || riid == __uuidof(IFileOperationProgressSink)) { *p = static_cast<IFileOperationProgressSink*>(this); return S_OK; }
    *p = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem* item, LPCWSTR, HRESULT hr, IShellItem* made) override {
    if (SUCCEEDED(hr) && made) { step.from.push_back(PathOfItem(item)); step.to.push_back(PathOfItem(made)); }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr, IShellItem* made) override {
    if (SUCCEEDED(hr) && made) { step.from.push_back(PathOfItem(item)); step.to.push_back(PathOfItem(made)); }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT hr, IShellItem* made) override {
    if (SUCCEEDED(hr) && made) step.to.push_back(PathOfItem(made));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD, IShellItem*) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem* item, HRESULT hr, IShellItem* recycled) override {
    if (SUCCEEDED(hr) && recycled) {
      std::wstring in = PathOfItem(recycled);
      if (!in.empty()) {
        step.bin.push_back(std::move(in));
        step.from.push_back(PathOfItem(item));
      }
    }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT hr, IShellItem* made) override {
    if (SUCCEEDED(hr) && made) step.to.push_back(PathOfItem(made));
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }
};

ComPtr<IShellItem> ItemAt(const std::wstring& path) {
  ComPtr<IShellItem> si;
  SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&si));
  return si;
}

bool NoConfirmRecycle() {
  SHELLSTATEW ss{};
  SHGetSetSettings(&ss, SSF_NOCONFIRMRECYCLE, FALSE);
  return ss.fNoConfirmRecycle != 0;
}

void OpWorker(HWND hwnd, Op* op) {
  std::unique_ptr<Op> own(op);
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  Sink sink;
  {
    ComPtr<IFileOperation> fo;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&fo)))) {
      fo->SetOwnerWindow(hwnd);
      DWORD cookie = 0;
      fo->Advise(&sink, &cookie);
      DWORD flags = FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR;
      bool any = false;
      auto recycle = [&](const std::vector<std::wstring>& paths, bool quiet) {
        sink.step.kind = Step::kRecycled;
        fo->SetOperationFlags(FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | (quiet ? FOF_NOCONFIRMATION : 0));
        for (const std::wstring& p : paths)
          if (ComPtr<IShellItem> si = ItemAt(p)) { fo->DeleteItem(si.Get(), nullptr); any = true; }
      };
      switch (op->what) {
        case kOpDelete:
          if (op->permanent) {
            sink.step.kind = Step::kRecycled;
            fo->SetOperationFlags(0);
            for (const std::wstring& p : op->paths)
              if (ComPtr<IShellItem> si = ItemAt(p)) { fo->DeleteItem(si.Get(), nullptr); any = true; }
          } else {
            recycle(op->paths, op->quiet || NoConfirmRecycle());
          }
          break;
        case kOpCopy:
        case kOpMove: {
          sink.step.kind = op->what == kOpCopy ? Step::kCreated : Step::kMoved;
          const bool here = std::all_of(op->paths.begin(), op->paths.end(), [&](const std::wstring& p) { return !_wcsicmp(Parent(p).c_str(), op->dest.c_str()); });
          fo->SetOperationFlags(flags | (op->what == kOpCopy && here ? FOF_RENAMEONCOLLISION : 0));
          ComPtr<IShellItem> dest = ItemAt(op->dest);
          if (!dest) break;
          for (const std::wstring& p : op->paths) {
            ComPtr<IShellItem> si = ItemAt(p);
            if (!si) continue;
            if (op->what == kOpMove) {
              if (!_wcsicmp(Parent(p).c_str(), op->dest.c_str())) continue;
              fo->MoveItem(si.Get(), dest.Get(), nullptr, nullptr);
            } else {
              fo->CopyItem(si.Get(), dest.Get(), nullptr, nullptr);
            }
            any = true;
          }
          break;
        }
        case kOpRename:
          sink.step.kind = Step::kRenamed;
          fo->SetOperationFlags(flags);
          if (ComPtr<IShellItem> si = ItemAt(op->paths[0])) { fo->RenameItem(si.Get(), op->dest.c_str(), nullptr); any = true; }
          break;
        case kOpReverse: {
          const Step& s = op->reverse;
          if (s.kind == Step::kRenamed || s.kind == Step::kMoved) {
            sink.step.kind = s.kind;
            fo->SetOperationFlags(flags | FOF_NOCONFIRMATION);
            for (size_t i = s.to.size(); i-- > 0;) {
              ComPtr<IShellItem> si = ItemAt(s.to[i]);
              if (!si) continue;
              if (s.kind == Step::kRenamed) fo->RenameItem(si.Get(), LastPart(s.from[i]).c_str(), nullptr);
              else if (ComPtr<IShellItem> back = ItemAt(Parent(s.from[i]))) fo->MoveItem(si.Get(), back.Get(), LastPart(s.from[i]).c_str(), nullptr);
              any = true;
            }
          } else if (s.kind == Step::kCreated) {
            recycle(s.to, true);
          } else if (s.kind == Step::kRecycled) {
            sink.step.kind = Step::kCreated;
            ComPtr<IShellFolder> desk, bin;
            PIDLIST_ABSOLUTE root = nullptr;
            ComPtr<IEnumIDList> items;
            std::vector<PITEMID_CHILD> found;
            if (SUCCEEDED(SHGetDesktopFolder(&desk)) && SUCCEEDED(SHGetKnownFolderIDList(FOLDERID_RecycleBinFolder, 0, nullptr, &root)) &&
                SUCCEEDED(desk->BindToObject(root, nullptr, IID_PPV_ARGS(&bin))) &&
                bin->EnumObjects(hwnd, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_INCLUDEHIDDEN, &items) == S_OK) {
              PITEMID_CHILD child;
              while (found.size() < s.bin.size() && items->Next(1, &child, nullptr) == S_OK) {
                STRRET sr;
                wchar_t path[MAX_PATH * 2] = {};
                bool want = false;
                if (SUCCEEDED(bin->GetDisplayNameOf(child, SHGDN_FORPARSING, &sr)) && SUCCEEDED(StrRetToBufW(&sr, child, path, ARRAYSIZE(path))))
                  for (size_t i = 0; i < s.bin.size(); ++i)
                    if (!_wcsicmp(path, s.bin[i].c_str())) { want = true; sink.step.to.push_back(s.from[i]); }
                if (want) found.push_back(child);
                else CoTaskMemFree(child);
              }
              ComPtr<IContextMenu> cm;
              if (!found.empty() &&
                  SUCCEEDED(bin->GetUIObjectOf(hwnd, (UINT)found.size(), (PCUITEMID_CHILD_ARRAY)found.data(), IID_IContextMenu, nullptr, (void**)&cm))) {
                HMENU m = CreatePopupMenu();
                cm->QueryContextMenu(m, 0, 1, 0x7FFF, CMF_NORMAL);
                CMINVOKECOMMANDINFOEX ici{sizeof ici};
                ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_FLAG_NO_UI;
                ici.hwnd = hwnd;
                ici.lpVerb = "undelete";
                ici.lpVerbW = L"undelete";
                ici.nShow = SW_SHOWNORMAL;
                if (FAILED(cm->InvokeCommand((CMINVOKECOMMANDINFO*)&ici))) sink.step.to.clear();
                DestroyMenu(m);
              } else {
                sink.step.to.clear();
              }
            }
            for (PITEMID_CHILD c : found) CoTaskMemFree(c);
            if (root) CoTaskMemFree(root);
          }
          break;
        }
      }
      if (any) fo->PerformOperations();
      fo->Unadvise(cookie);
    }
  }
  Done* done = sink.step.Empty() ? nullptr : new Done{std::move(sink.step), op->dir, op->clipSeq};
  CoUninitialize();
  --g_running;
  if (!PostMessageW(hwnd, WM_F_DONE, 0, (LPARAM)done)) delete done;
}

void StartOp(Op* op) {
  HWND hwnd = w->hwnd;
  ++g_running;
  std::thread(OpWorker, hwnd, op).detach();
}

void DeletePaths(const std::vector<std::wstring>& paths, bool permanent) {
  if (paths.empty()) return;
  auto* op = new Op;
  op->what = kOpDelete;
  op->paths = paths;
  op->permanent = permanent;
  StartOp(op);
}

void CopyOrMove(const std::vector<std::wstring>& paths, const std::wstring& dest, bool move, DWORD clipSeq = 0) {
  if (paths.empty() || dest.empty()) return;
  auto* op = new Op;
  op->what = move ? kOpMove : kOpCopy;
  op->paths = paths;
  op->dest = dest;
  op->clipSeq = clipSeq;
  StartOp(op);
}

std::vector<std::wstring> FilesIn(IDataObject* d) {
  std::vector<std::wstring> out;
  FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  STGMEDIUM sm{};
  if (!d || FAILED(d->GetData(&fe, &sm))) return out;
  if (HDROP drop = (HDROP)GlobalLock(sm.hGlobal)) {
    const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < n; ++i) {
      wchar_t p[4096];
      if (DragQueryFileW(drop, i, p, 4096)) out.push_back(p);
    }
    GlobalUnlock(sm.hGlobal);
  }
  ReleaseStgMedium(&sm);
  return out;
}

DWORD WasCut(IDataObject* d) {
  FORMATETC fe{(CLIPFORMAT)RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
  STGMEDIUM sm{};
  DWORD eff = DROPEFFECT_COPY;
  if (SUCCEEDED(d->GetData(&fe, &sm))) {
    if (auto* p = (DWORD*)GlobalLock(sm.hGlobal)) { eff = *p; GlobalUnlock(sm.hGlobal); }
    ReleaseStgMedium(&sm);
  }
  return eff;
}

bool VerbOnFolder(const char* verb);
void Paste() {
  if (T().path.empty() || T().results) return;
  ComPtr<IDataObject> d;
  const DWORD seq = GetClipboardSequenceNumber();
  if (FAILED(OleGetClipboard(&d))) return;
  std::vector<std::wstring> files = FilesIn(d.Get());
  if (files.empty()) { VerbOnFolder("paste"); return; }
  const bool cut = (WasCut(d.Get()) & DROPEFFECT_MOVE) != 0;
  CopyOrMove(files, T().path, cut, cut ? seq : 0);
}

void Rename(const std::wstring& path, const std::wstring& name) {
  auto* op = new Op;
  op->what = kOpRename;
  op->paths = {path};
  op->dest = name;
  StartOp(op);
}

void UndoRedo(bool redo) {
  std::vector<Step>& from = redo ? g_redo : g_undo;
  if (from.empty()) return;
  auto* op = new Op;
  op->what = kOpReverse;
  op->reverse = std::move(from.back());
  op->dir = redo ? 2 : 1;
  from.pop_back();
  StartOp(op);
}

void Remember(Step step, int dir) {
  if (dir == 1) {
    g_redo.push_back(std::move(step));
  } else {
    if (dir == 0) g_redo.clear();
    g_undo.push_back(std::move(step));
    if (g_undo.size() > 100) g_undo.erase(g_undo.begin());
  }
}

std::wstring UndoText() {
  if (g_undo.empty()) return {};
  static const wchar_t* names[] = {L"Undo rename", L"Undo copy", L"Undo move", L"Undo delete"};
  const Step& s = g_undo.back();
  return s.kind == Step::kCreated && s.to.size() == 1 && IsDir(s.to[0]) ? L"Undo new folder" : names[s.kind];
}

void WatchStop() {
  if (w->watchStop) {
    SetEvent(w->watchStop);
    CloseHandle(w->watchStop);
    w->watchStop = nullptr;
  }
}

void WatchStart(const std::wstring& path) {
  WatchStop();
  ++w->watchToken;
  if (path.empty()) return;
  w->watchStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  HANDLE stop = nullptr;
  DuplicateHandle(GetCurrentProcess(), w->watchStop, GetCurrentProcess(), &stop, 0, FALSE, DUPLICATE_SAME_ACCESS);
  HWND hwnd = w->hwnd;
  const uint32_t token = w->watchToken;
  std::thread([hwnd, path, token, stop] {
    HANDLE ch = FindFirstChangeNotificationW(path.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                             FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES);
    if (ch != INVALID_HANDLE_VALUE) {
      HANDLE hs[2] = {stop, ch};
      while (WaitForMultipleObjects(2, hs, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
        PostMessageW(hwnd, WM_F_CHANGED, token, 0);
        if (!FindNextChangeNotification(ch)) break;
      }
      FindCloseChangeNotification(ch);
    }
    CloseHandle(stop);
  }).detach();
}

std::wstring DriveName(const std::wstring& root) {
  for (const Entry& d : w->drives)
    if (!_wcsicmp(d.Path().c_str(), root.c_str())) return d.Shown();
  return root.substr(0, 2);
}

std::wstring Title(const Tab& t) {
  if (t.path.empty()) return L"This PC";
  if (t.path.size() <= 3) return DriveName(t.path);
  return LastPart(t.path);
}

void SortItems(Tab& t) {
  if (t.results || t.path.empty()) return;
  std::unordered_set<std::wstring> chosen;
  std::wstring focusPath = t.focus >= 0 && t.focus < (int)t.items.size() ? t.items[t.focus].Path() : L"";
  for (size_t i = 0; i < t.items.size(); ++i) if (t.sel[i]) chosen.insert(t.items[i].Path());
  SortEntries(t.items, w->sortCol, w->sortDesc);
  t.sel.assign(t.items.size(), 0);
  t.focus = -1;
  for (size_t i = 0; i < t.items.size(); ++i) {
    if (!chosen.empty() && chosen.count(t.items[i].Path())) t.sel[i] = 1;
    if (t.items[i].Path() == focusPath) t.focus = (int)i;
  }
  t.anchor = t.focus;
}

void SetTitle() {
  SetWindowTextW(w->hwnd, (Title(T()) + L" - Umbra Files").c_str());
}

void List(Tab& t) {
  t.loading = true;
  auto* L = new Listing{NowMs(), 0, w->sortCol, w->sortDesc, t.id, ++t.gen, t.path, {}, 0};
  HWND hwnd = w->hwnd;
  std::thread(ListWorker, hwnd, L).detach();
}

void Relist(Tab& t) {
  t.keepSel = {};
  for (size_t i = 0; i < t.items.size(); ++i) if (t.sel[i]) t.keepSel.push_back(t.items[i].Path());
  if (t.focus >= 0 && t.focus < (int)t.items.size() && t.keepSel.empty()) t.keepSel.push_back(t.items[t.focus].Path());
  t.keepFocus = t.focus;
  List(t);
}

void Navigate(Tab& t, const std::wstring& raw, bool history, const std::wstring& select) {
  std::wstring path = raw.empty() ? raw : Normalize(raw);
  if (!path.empty() && !IsDir(path)) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    Navigate(t, Parent(path), history, path);
    return;
  }
  if (history && (path != t.path || t.results)) {
    if (!(t.back.empty() && t.path.empty() && t.items.empty() && !t.loading)) t.back.push_back(t.path);
    t.fwd.clear();
  }
  const bool same = path == t.path;
  t.path = path;
  t.query.clear();
  t.results = t.searching = false;
  t.error = 0;
  t.selectAfter = select;
  t.keepSel.clear();
  if (!same) t.scroll = 0;
  if (&t == &T()) {
    w->search.Set(L"");
    if (w->focus == kFocusSearch || w->focus == kFocusPath || w->focus == kFocusRename) w->focus = kFocusList;
    WatchStart(path);
    SetTitle();
  }
  List(t);
  Paint();
}

void GoBack(Tab& t) {
  if (t.results) { Navigate(t, t.path, false); return; }
  if (t.back.empty()) return;
  std::wstring from = t.path;
  t.fwd.push_back(t.path);
  std::wstring to = t.back.back();
  t.back.pop_back();
  Navigate(t, to, false, from);
}

void GoForward(Tab& t) {
  if (t.fwd.empty()) return;
  t.back.push_back(t.path);
  std::wstring to = t.fwd.back();
  t.fwd.pop_back();
  Navigate(t, to, false);
}

void GoUp(Tab& t) {
  if (t.path.empty()) return;
  Navigate(t, Parent(t.path), true, t.path);
}

void SwitchTab(int i) {
  if (i < 0 || i >= (int)w->tabs.size()) return;
  w->cur = i;
  w->focus = kFocusList;
  w->search.Set(T().query);
  WatchStart(T().results ? L"" : T().path);
  SetTitle();
  if (!T().results) Relist(T());
  Paint();
}

void NewTab(const std::wstring& path, bool activate = true) {
  auto t = std::make_unique<Tab>();
  t->id = g_nextTab++;
  Tab& ref = *t;
  w->tabs.insert(w->tabs.begin() + (w->tabs.empty() ? 0 : w->cur + 1), std::move(t));
  if (activate || w->tabs.size() == 1) {
    w->cur = w->tabs.size() == 1 ? 0 : w->cur + 1;
    w->focus = kFocusList;
    Navigate(ref, path, false);
  } else {
    if (w->tabs.size() > 1 && w->cur >= 0) {}
    Navigate(ref, path, false);
  }
}

void CloseTab(int i) {
  if (i < 0 || i >= (int)w->tabs.size()) return;
  if (w->tabs.size() == 1) {
    PostMessageW(w->hwnd, WM_CLOSE, 0, 0);
    return;
  }
  w->tabs.erase(w->tabs.begin() + i);
  if (w->cur > i || w->cur >= (int)w->tabs.size()) w->cur = std::max(0, w->cur - 1);
  SwitchTab(w->cur);
}

void Open(int index, bool newTab = false) {
  Tab& t = T();
  if (index < 0 || index >= (int)t.items.size()) return;
  const Entry e = t.items[index];
  if (e.dir) {
    if (newTab) NewTab(e.Path(), false);
    else Navigate(t, e.Path());
    Paint();
    return;
  }
  if (ExtOf(e.name) == L".lnk") {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> pf;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && SUCCEEDED(link.As(&pf)) &&
        SUCCEEDED(pf->Load(e.Path().c_str(), STGM_READ))) {
      wchar_t target[MAX_PATH] = {};
      if (SUCCEEDED(link->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH)) && target[0] && IsDir(target)) {
        if (newTab) NewTab(target, false);
        else Navigate(t, target);
        return;
      }
    }
  }
  SHELLEXECUTEINFOW sei{sizeof sei};
  sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_ASYNCOK;
  sei.hwnd = w->hwnd;
  const std::wstring file = e.Path();
  sei.lpFile = file.c_str();
  const std::wstring dir = Parent(e.Path());
  sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
  sei.nShow = SW_SHOWNORMAL;
  ShellExecuteExW(&sei);
}

void OpenSelection() {
  Tab& t = T();
  std::vector<int> picked;
  for (size_t i = 0; i < t.items.size(); ++i) if (t.sel[i]) picked.push_back((int)i);
  if (picked.empty() && t.focus >= 0) picked.push_back(t.focus);
  if (picked.size() == 1) { Open(picked[0]); return; }
  for (int i : picked) {
    if (t.items[i].dir) NewTab(t.items[i].Path(), false);
    else Open(i);
  }
  Paint();
}

void StartRename(int index) {
  Tab& t = T();
  if (index < 0 || index >= (int)t.items.size() || t.items[index].drive) return;
  w->renameIndex = index;
  w->rename.Set(t.items[index].name);
  const std::wstring ext = t.items[index].dir ? L"" : ExtOf(t.items[index].name);
  w->rename.anchor = 0;
  w->rename.caret = t.items[index].name.size() - ext.size();
  w->focus = kFocusRename;
  Paint();
}

void EndRename(bool commit) {
  if (w->focus != kFocusRename) return;
  w->focus = kFocusList;
  Tab& t = T();
  const int i = w->renameIndex;
  w->renameIndex = -1;
  std::wstring name = w->rename.text;
  while (!name.empty() && (name.back() == L' ' || name.back() == L'.')) name.pop_back();
  while (!name.empty() && name.front() == L' ') name.erase(name.begin());
  if (commit && i >= 0 && i < (int)t.items.size() && !name.empty() && name != t.items[i].name) Rename(t.items[i].Path(), name);
  Paint();
}

void NewFolder() {
  Tab& t = T();
  if (t.path.empty() || t.results) return;
  std::wstring name = L"New folder";
  for (int n = 2; GetFileAttributesW(Join(t.path, name).c_str()) != INVALID_FILE_ATTRIBUTES && n < 1000; ++n) name = L"New folder (" + std::to_wstring(n) + L")";
  const std::wstring p = Join(t.path, name);
  if (CreateDirectoryW(p.c_str(), nullptr)) {
    SHChangeNotify(SHCNE_MKDIR, SHCNF_PATHW, p.c_str(), nullptr);
    Step st;
    st.to = {p};
    Remember(std::move(st), 0);
    t.selectAfter = p;
    t.renameAfter = true;
    List(t);
  }
}

void TogglePin(const std::wstring& path) {
  auto it = std::find_if(g_pins.begin(), g_pins.end(), [&](const std::wstring& p) { return !_wcsicmp(p.c_str(), path.c_str()); });
  if (it != g_pins.end()) g_pins.erase(it);
  else g_pins.push_back(path);
  SaveState();
  for (auto& x : g_wins) {
    if (x->dead) continue;
    Use use(x.get());
    w->side.clear();
    Paint();
  }
}

void Search() {
  KillTimer(w->hwnd, kTimerSearch);
  Tab& t = T();
  std::wstring q = w->search.text;
  while (!q.empty() && q.back() == L' ') q.pop_back();
  while (!q.empty() && q.front() == L' ') q.erase(q.begin());
  t.query = w->search.text;
  if (q.empty()) {
    if (t.results) {
      t.results = t.searching = false;
      t.scroll = 0;
      WatchStart(t.path);
      List(t);
    }
    Paint();
    return;
  }
  t.searching = true;
  WatchStop();
  std::lock_guard<std::mutex> l(g_askLock);
  g_ask = {t.id, ++t.gen, q, t.path, w->hwnd};
  SetEvent(g_askEvent);
}

int Count(const Tab& t) { return (int)t.items.size(); }

void SelectOnly(Tab& t, int i) {
  std::fill(t.sel.begin(), t.sel.end(), (char)0);
  if (i >= 0 && i < Count(t)) t.sel[i] = 1;
  t.focus = t.anchor = i;
}

void SelectRange(Tab& t, int a, int b, bool add) {
  if (!add) std::fill(t.sel.begin(), t.sel.end(), (char)0);
  if (a > b) std::swap(a, b);
  for (int i = std::max(0, a); i <= b && i < Count(t); ++i) t.sel[i] = 1;
}

float ViewH() { return std::max(1.f, w->listBottom - w->listTop); }

float ContentH(const Tab& t) {
  if (t.path.empty() && !t.results) {
    const int per = std::max(1, (int)((w->listRight - w->listLeft - 16) / (kDriveW + 12)));
    return 16 + ((Count(t) + per - 1) / per) * (kDriveH + 12);
  }
  if (w->grid && !t.results) return 8 + ((Count(t) + w->cols - 1) / w->cols) * kCellH + 8;
  return Count(t) * kRowH + 8;
}

void ClampScroll(Tab& t) {
  t.scroll = std::clamp(t.scroll, 0.f, std::max(0.f, ContentH(t) - ViewH()));
}

bool Gridded(const Tab& t) { return w->grid && !t.results && !t.path.empty(); }

void EnsureVisible(Tab& t, int i) {
  if (i < 0) return;
  float top, bottom;
  if (t.path.empty() && !t.results) return;
  if (Gridded(t)) {
    top = 8 + (i / w->cols) * kCellH;
    bottom = top + kCellH;
  } else {
    top = i * kRowH;
    bottom = top + kRowH;
  }
  if (top < t.scroll) t.scroll = top;
  else if (bottom > t.scroll + ViewH()) t.scroll = bottom - ViewH();
  ClampScroll(t);
}

void MoveFocus(int to, bool shift, bool ctrl) {
  Tab& t = T();
  if (t.items.empty()) return;
  to = std::clamp(to, 0, Count(t) - 1);
  if (shift) {
    if (t.anchor < 0) t.anchor = std::max(0, t.focus);
    SelectRange(t, t.anchor, to, ctrl);
    t.focus = to;
  } else if (ctrl) {
    t.focus = to;
  } else {
    SelectOnly(t, to);
  }
  EnsureVisible(t, to);
  w->keyboard = true;
  Paint();
}

struct Draw {
  ID2D1RenderTarget* dc;
  void Fill(D2D1_RECT_F r, float radius, D2D1_COLOR_F c) {
    w->br->SetColor(c);
    if (radius > 0) dc->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), w->br.Get());
    else dc->FillRectangle(r, w->br.Get());
  }
  void Line(D2D1_RECT_F r, float radius, D2D1_COLOR_F c, float width = 1) {
    w->br->SetColor(c);
    dc->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), w->br.Get(), width);
  }
  void Text(const std::wstring& s, IDWriteTextFormat* f, D2D1_RECT_F r, D2D1_COLOR_F c) {
    if (r.right <= r.left) return;
    w->br->SetColor(c);
    dc->DrawTextW(s.c_str(), (UINT32)s.size(), f, r, w->br.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
  }
  void Glyph(const wchar_t* g, D2D1_RECT_F r, D2D1_COLOR_F c, bool little = false) {
    w->br->SetColor(c);
    dc->DrawTextW(g, (UINT32)wcslen(g), little ? w->fGlyphSmall.Get() : w->fGlyph.Get(), r, w->br.Get());
  }
};

float TextWidth(const std::wstring& s, IDWriteTextFormat* f) {
  ComPtr<IDWriteTextLayout> l;
  if (FAILED(w->dwrite->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 4000, 100, &l))) return 0;
  DWRITE_TEXT_METRICS m{};
  l->GetMetrics(&m);
  return m.widthIncludingTrailingWhitespace;
}

const IconPixels& PixelsOf(int index, bool big) {
  auto& all = big ? w->pixBig : w->pixSmall;
  if (all.size() >= 400 && !all.count(index)) all.clear();
  IconPixels& px = all[index];
  if (px.side) return px;
  px.side = -1;
  IImageList* il = big ? w->ilBig.Get() : w->ilSmall.Get();
  HICON h = nullptr;
  if (il && SUCCEEDED(il->GetIcon(index, ILD_TRANSPARENT, &h)) && h) {
    ComPtr<IWICBitmap> wb;
    ComPtr<IWICFormatConverter> conv;
    UINT cx = 0, cy = 0;
    if (SUCCEEDED(w->wic->CreateBitmapFromHICON(h, &wb)) && SUCCEEDED(w->wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(conv->GetSize(&cx, &cy)) && cx && cx == cy && cx <= 256) {
      px.bits.resize((size_t)cx * cy * 4);
      if (SUCCEEDED(conv->CopyPixels(nullptr, cx * 4, (UINT)px.bits.size(), px.bits.data()))) px.side = (int)cx;
      else px.bits.clear();
    }
    DestroyIcon(h);
  }
  return px;
}

ID2D1Bitmap* Icon(ID2D1RenderTarget* dc, int index, bool big) {
  if (index < 0) return nullptr;
  auto& cache = big ? w->iconsBig : w->iconsSmall;
  auto it = cache.find(index);
  if (it != cache.end()) return it->second.Get();
  if (cache.size() >= 400) cache.clear();
  ComPtr<ID2D1Bitmap> bmp;
  const IconPixels& px = PixelsOf(index, big);
  if (px.side > 0)
    dc->CreateBitmap(D2D1::SizeU(px.side, px.side), px.bits.data(), px.side * 4,
                     D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &bmp);
  cache[index] = bmp;
  return bmp.Get();
}

void DrawIcon(ID2D1RenderTarget* dc, int index, bool big, D2D1_RECT_F r, float alpha = 1) {
  if (ID2D1Bitmap* b = Icon(dc, index, big)) dc->DrawBitmap(b, r, alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

void Push(int kind, int index, D2D1_RECT_F r) { w->regions.push_back({kind, index, r}); }

bool IsHot(int kind, int index = -1) { return w->hover.kind == kind && (index < 0 || w->hover.index == index); }

void DrawField(Draw& d, Field& f, IDWriteTextFormat* fmt, D2D1_RECT_F r, bool focused, const wchar_t* hint) {
  ID2D1RenderTarget* dc = d.dc;
  const float h = r.bottom - r.top;
  if (f.text.empty() && !focused) {
    d.Text(hint, fmt, D2D1::RectF(r.left, r.top, r.right, r.bottom), Rgba(0x9a9aa6));
    return;
  }
  ComPtr<IDWriteTextLayout> l;
  if (FAILED(w->dwrite->CreateTextLayout(f.text.c_str(), (UINT32)f.text.size(), fmt, 8000, h, &l))) return;
  l->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  DWRITE_TRIMMING none{DWRITE_TRIMMING_GRANULARITY_NONE, 0, 0};
  l->SetTrimming(&none, nullptr);
  float cx = 0, cy = 0;
  DWRITE_HIT_TEST_METRICS hm{};
  l->HitTestTextPosition((UINT32)f.caret, FALSE, &cx, &cy, &hm);
  const float width = r.right - r.left;
  if (cx - f.scrollX > width - 4) f.scrollX = cx - width + 4;
  if (cx - f.scrollX < 0) f.scrollX = std::max(0.f, cx - 24);
  dc->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
  if (focused && f.Hi() > f.Lo()) {
    UINT32 n = 0;
    l->HitTestTextRange((UINT32)f.Lo(), (UINT32)(f.Hi() - f.Lo()), 0, 0, nullptr, 0, &n);
    std::vector<DWRITE_HIT_TEST_METRICS> ms(n);
    if (n && SUCCEEDED(l->HitTestTextRange((UINT32)f.Lo(), (UINT32)(f.Hi() - f.Lo()), 0, 0, ms.data(), n, &n)))
      for (auto& m : ms) d.Fill(D2D1::RectF(r.left + m.left - f.scrollX, r.top + 4, r.left + m.left + m.width - f.scrollX, r.bottom - 4), 2, Rgba(g_theme.accent, 0.45f));
  }
  w->br->SetColor(Rgba(0xececf1));
  dc->DrawTextLayout(D2D1::Point2F(r.left - f.scrollX, r.top), l.Get(), w->br.Get());
  if (focused) d.Fill(D2D1::RectF(r.left + cx - f.scrollX, r.top + 7, r.left + cx - f.scrollX + 1, r.bottom - 7), 0, Rgba(0xececf1));
  dc->PopAxisAlignedClip();
}

size_t FieldPos(Field& f, IDWriteTextFormat* fmt, float x) {
  ComPtr<IDWriteTextLayout> l;
  if (FAILED(w->dwrite->CreateTextLayout(f.text.c_str(), (UINT32)f.text.size(), fmt, 8000, 30, &l))) return f.text.size();
  BOOL trailing = FALSE, inside = FALSE;
  DWRITE_HIT_TEST_METRICS m{};
  l->HitTestPoint(x + f.scrollX, 10, &trailing, &inside, &m);
  return std::min(f.text.size(), (size_t)m.textPosition + (trailing ? 1 : 0));
}

void BuildSide() {
  w->side.clear();
  w->side.push_back({L"Pinned", L"", -1, true});
  for (const std::wstring& p : g_pins) {
    SHFILEINFOW fi{};
    if (!SHGetFileInfoW(p.c_str(), 0, &fi, sizeof fi, SHGFI_SYSICONINDEX | SHGFI_DISPLAYNAME) || fi.iIcon <= 0) {
      SHFILEINFOW folder{};
      SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &folder, sizeof folder, SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX);
      fi.iIcon = folder.iIcon;
    }
    SideItem s{fi.szDisplayName[0] ? fi.szDisplayName : LastPart(p), p, fi.iIcon};
    w->side.push_back(s);
  }
  w->side.push_back({L"This PC", L"", -1, true});
  for (const Entry& d : w->drives) {
    SideItem s{d.Shown(), d.Path(), d.icon};
    s.drive = true;
    s.total = d.total;
    s.free = d.free;
    w->side.push_back(s);
  }
  SHSTOCKICONINFO si{sizeof si};
  SHGetStockIconInfo(SIID_RECYCLER, SHGSI_SYSICONINDEX, &si);
  w->side.push_back({L"Recycle Bin", L"::bin", si.iSysImageIndex});
}

void PaintTabs(Draw& d, float W) {
  const float capLeft = W - 3 * kCapW;
  const float avail = capLeft - 8 - 44 - 48;
  const float tw = std::clamp(avail / std::max<size_t>(1, w->tabs.size()), 72.f, 220.f);
  float x = 8;
  for (int i = 0; i < (int)w->tabs.size(); ++i) {
    D2D1_RECT_F r = D2D1::RectF(x, 6, x + tw, kTabsH);
    if (r.right > capLeft - 44) break;
    const bool active = i == w->cur, hot = IsHot(kTab, i) || IsHot(kTabClose, i);
    if (active) {
      d.Fill(D2D1::RectF(r.left, r.top, r.right, r.bottom + 8), 8, Rgba(0x1c1c21, 0.86f));
    } else if (hot) {
      d.Fill(D2D1::RectF(r.left + 2, r.top + 2, r.right - 2, r.bottom - 4), 6, Rgba(0xffffff, 0.06f));
    }
    Push(kTab, i, r);
    const Tab& t = *w->tabs[i];
    d.Glyph(t.results ? L"\uE721" : L"\uE8B7", D2D1::RectF(r.left + 10, r.top, r.left + 30, r.bottom - 2), Rgba(active ? g_theme.accent : 0xa8a8b4));
    const bool showClose = active || hot;
    d.Text(t.results ? L"Search" : Title(t), w->fText.Get(), D2D1::RectF(r.left + 34, r.top, r.right - (showClose ? 34 : 10), r.bottom - 2),
           Rgba(active ? 0xececf1 : 0xa8a8b4));
    if (showClose) {
      D2D1_RECT_F c = D2D1::RectF(r.right - 32, r.top + 6, r.right - 8, r.bottom - 8);
      if (IsHot(kTabClose, i)) d.Fill(c, 4, Rgba(0xffffff, 0.1f));
      d.Glyph(L"\uE8BB", c, Rgba(0xc8c8d0), true);
      Push(kTabClose, i, c);
    }
    x += tw + 2;
  }
  D2D1_RECT_F plus = D2D1::RectF(x + 4, 8, x + 38, kTabsH - 4);
  if (IsHot(kNewTab)) d.Fill(plus, 6, Rgba(0xffffff, 0.08f));
  d.Glyph(L"\uE710", plus, Rgba(0xc8c8d0), true);
  Push(kNewTab, 0, plus);
}

void PaintToolbar(Draw& d, float W) {
  Tab& t = T();
  const float y0 = kTabsH, y1 = kTabsH + kToolH;
  d.Fill(D2D1::RectF(0, y0, W, y1), 0, Rgba(0x1c1c21, 0.86f));
  float x = 8;
  const struct { int kind; const wchar_t* g; bool on; } nav[] = {
      {kBack, L"\uE72B", !t.back.empty() || t.results}, {kFwd, L"\uE72A", !t.fwd.empty()}, {kUp, L"\uE74A", !t.path.empty()}, {kRefresh, L"\uE72C", true}};
  for (auto& n : nav) {
    D2D1_RECT_F r = D2D1::RectF(x, y0 + 8, x + 36, y1 - 8);
    if (n.on && IsHot(n.kind)) d.Fill(r, 6, Rgba(0xffffff, 0.08f));
    d.Glyph(n.g, r, Rgba(0xececf1, n.on ? 1.f : 0.35f));
    if (n.on) Push(n.kind, 0, r);
    x += 38;
  }
  x += 6;
  const float viewW = 2 * 36 + 8;
  const float searchW = std::clamp(W * 0.26f, 180.f, 340.f);
  const float pathR = W - 12 - viewW - 10 - searchW - 8;
  D2D1_RECT_F box = D2D1::RectF(x, y0 + 8, pathR, y1 - 8);
  const bool editing = w->focus == kFocusPath;
  d.Fill(box, 6, Rgba(0xffffff, editing ? 0.09f : 0.055f));
  if (editing) d.Line(box, 6, Rgba(g_theme.accent, 0.9f));
  Push(kPathBox, 0, box);
  if (editing) {
    DrawField(d, w->path, w->fText.Get(), D2D1::RectF(box.left + 10, box.top, box.right - 10, box.bottom), true, L"");
  } else {
    std::vector<std::pair<std::wstring, std::wstring>> parts;
    for (std::wstring p = t.path; !p.empty(); p = Parent(p)) parts.push_back({p.size() <= 3 ? DriveName(p) : LastPart(p), p});
    parts.push_back({L"This PC", L""});
    std::reverse(parts.begin(), parts.end());
    if (t.results) parts.push_back({L"Search results", L"::results"});
    const float chev = 18;
    std::vector<float> widths;
    for (auto& p : parts) widths.push_back(TextWidth(p.first, w->fText.Get()) + 16);
    float room = box.right - box.left - 12, need = 0;
    size_t first = parts.size();
    while (first > 0 && need + widths[first - 1] + chev <= room) { need += widths[first - 1] + chev; --first; }
    if (first == parts.size() && !parts.empty()) first = parts.size() - 1;
    float cx = box.left + 4;
    for (size_t i = first; i < parts.size(); ++i) {
      if (i > first || first > 0) {
        d.Glyph(L"\uE76C", D2D1::RectF(cx, box.top, cx + chev, box.bottom), Rgba(0x8a8a96), true);
        cx += chev;
      }
      D2D1_RECT_F r = D2D1::RectF(cx, box.top + 4, std::min(cx + widths[i], box.right - 4), box.bottom - 4);
      if (parts[i].second != L"::results") {
        if (IsHot(kCrumb, (int)i)) d.Fill(r, 4, Rgba(0xffffff, 0.08f));
        Push(kCrumb, (int)i, r);
      }
      d.Text(parts[i].first, w->fText.Get(), D2D1::RectF(r.left + 8, r.top, r.right - 4, r.bottom), Rgba(0xececf1));
      cx += widths[i];
    }
  }
  D2D1_RECT_F s = D2D1::RectF(pathR + 8, y0 + 8, pathR + 8 + searchW, y1 - 8);
  const bool searching = w->focus == kFocusSearch;
  d.Fill(s, 6, Rgba(0xffffff, searching ? 0.09f : 0.055f));
  if (searching) d.Line(s, 6, Rgba(g_theme.accent, 0.9f));
  d.Glyph(L"\uE721", D2D1::RectF(s.left + 6, s.top, s.left + 30, s.bottom), Rgba(0xa8a8b4), true);
  Push(kSearchBox, 0, s);
  const std::wstring hint = t.path.empty() ? L"Search everything" : L"Search " + Title(t);
  DrawField(d, w->search, w->fText.Get(), D2D1::RectF(s.left + 32, s.top, s.right - 8, s.bottom), searching, hint.c_str());
  D2D1_RECT_F v = D2D1::RectF(W - 12 - viewW, y0 + 8, W - 12, y1 - 8);
  d.Fill(v, 6, Rgba(0xffffff, 0.055f));
  for (int i = 0; i < 2; ++i) {
    D2D1_RECT_F b = D2D1::RectF(v.left + 4 + i * 36, v.top + 3, v.left + 4 + (i + 1) * 36, v.bottom - 3);
    const bool on = (i == 1) == w->grid;
    if (on) d.Fill(b, 4, Rgba(0xffffff, 0.12f));
    else if (IsHot(i ? kViewGrid : kViewList)) d.Fill(b, 4, Rgba(0xffffff, 0.06f));
    d.Glyph(i ? L"\uF0E2" : L"\uE8FD", b, Rgba(0xececf1), true);
    Push(i ? kViewGrid : kViewList, 0, b);
  }
  d.Fill(D2D1::RectF(0, y1 - 1, W, y1), 0, Rgba(0xffffff, 0.06f));
}

void PaintSide(Draw& d, float top, float bottom) {
  if (w->side.empty()) BuildSide();
  d.Fill(D2D1::RectF(0, top, kSideW, bottom), 0, Rgba(0x1c1c21, 0.86f));
  d.Fill(D2D1::RectF(kSideW - 1, top, kSideW, bottom), 0, Rgba(0xffffff, 0.06f));
  float y = top + 10;
  const Tab& t = T();
  d.dc->PushAxisAlignedClip(D2D1::RectF(0, top, kSideW, bottom), D2D1_ANTIALIAS_MODE_ALIASED);
  for (int i = 0; i < (int)w->side.size(); ++i) {
    const SideItem& s = w->side[i];
    if (s.header) {
      D2D1_RECT_F r = D2D1::RectF(8, y + (i ? 8 : 0), kSideW - 8, y + (i ? 8 : 0) + 28);
      const bool pc = s.name == L"This PC";
      if (pc) {
        const bool here = t.path.empty() && !t.results;
        if (here) d.Fill(r, 6, Rgba(0xffffff, 0.08f));
        else if (IsHot(kSide, i)) d.Fill(r, 6, Rgba(0xffffff, 0.05f));
        Push(kSide, i, r);
      }
      d.Text(s.name, w->fSmall.Get(), D2D1::RectF(r.left + 10, r.top, r.right, r.bottom), Rgba(0x9a9aa6));
      y = r.bottom + 2;
      continue;
    }
    const float h = s.drive && s.total ? 52.f : 34.f;
    D2D1_RECT_F r = D2D1::RectF(8, y, kSideW - 8, y + h);
    const bool here = !t.results && !s.path.empty() && !_wcsicmp(s.path.c_str(), t.path.c_str());
    if (here) d.Fill(r, 6, Rgba(0xffffff, 0.08f));
    else if (IsHot(kSide, i)) d.Fill(r, 6, Rgba(0xffffff, 0.05f));
    if (w->dropRow == -100 - i) d.Line(r, 6, Rgba(g_theme.accent));
    Push(kSide, i, r);
    DrawIcon(d.dc, s.icon, false, D2D1::RectF(r.left + 10, r.top + 9, r.left + 26, r.top + 25));
    d.Text(s.name, w->fText.Get(), D2D1::RectF(r.left + 36, r.top, r.right - 6, r.top + 34), Rgba(0xececf1));
    if (s.drive && s.total) {
      const float bl = r.left + 36, brt = r.right - 10, used = (float)(s.total - s.free) / (float)s.total;
      d.Fill(D2D1::RectF(bl, r.top + 34, brt, r.top + 38), 2, Rgba(0xffffff, 0.14f));
      d.Fill(D2D1::RectF(bl, r.top + 34, bl + (brt - bl) * used, r.top + 38), 2, used > 0.9f ? Rgba(0xe0605a) : Rgba(g_theme.accent));
    }
    y += h + 2;
  }
  d.dc->PopAxisAlignedClip();
}

struct Cols {
  float name0, name1, date0, type0, size0, size1;
  bool type;
};

Cols Columns(float left, float right, bool results) {
  Cols c{};
  c.size1 = right - 20;
  c.size0 = c.size1 - kSizeW;
  c.type = right - left > kNameMin + kDateW + kTypeW + kSizeW + 60;
  const float typeW = results ? std::max(kTypeW, (right - left) * 0.3f) : kTypeW;
  c.type0 = c.type ? c.size0 - 16 - typeW : c.size0;
  c.date0 = c.type0 - 16 - kDateW;
  c.name0 = left + 16;
  c.name1 = c.date0 - 16;
  if (c.name1 - c.name0 < 120) {
    c.date0 = c.type0 = c.size0;
    c.name1 = c.size0 - 16;
  }
  return c;
}

void PaintDrives(Draw& d, Tab& t, float left, float right) {
  const int per = std::max(1, (int)((right - left - 16) / (kDriveW + 12)));
  for (int i = 0; i < Count(t); ++i) {
    const Entry& e = t.items[i];
    const float x = left + 16 + (i % per) * (kDriveW + 12), y = w->listTop + 16 + (i / per) * (kDriveH + 12) - t.scroll;
    if (y > w->listBottom || y + kDriveH < w->listTop) continue;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + kDriveW, y + kDriveH);
    d.Fill(r, 8, t.sel[i] ? Rgba(g_theme.accent, 0.22f) : IsHot(kRow, i) ? Rgba(0xffffff, 0.07f) : Rgba(0xffffff, 0.04f));
    if (w->keyboard && t.focus == i && w->focus == kFocusList) d.Line(r, 8, Rgba(0xffffff, 0.7f));
    Push(kRow, i, r);
    DrawIcon(d.dc, e.icon, true, D2D1::RectF(x + 14, y + 14, x + 58, y + 58));
    d.Text(e.Shown(), w->fText.Get(), D2D1::RectF(x + 70, y + 10, r.right - 12, y + 32), Rgba(0xececf1));
    if (e.total) {
      const float used = (float)(e.total - e.free) / (float)e.total;
      d.Fill(D2D1::RectF(x + 70, y + 36, r.right - 14, y + 42), 3, Rgba(0xffffff, 0.14f));
      d.Fill(D2D1::RectF(x + 70, y + 36, x + 70 + (r.right - 14 - x - 70) * used, y + 42), 3, used > 0.9f ? Rgba(0xe0605a) : Rgba(g_theme.accent));
      d.Text(SizeText(e.free) + L" free of " + SizeText(e.total), w->fSmall.Get(), D2D1::RectF(x + 70, y + 44, r.right - 12, y + 64), Rgba(0xa8a8b4));
    } else {
      d.Text(e.Type(), w->fSmall.Get(), D2D1::RectF(x + 70, y + 34, r.right - 12, y + 54), Rgba(0xa8a8b4));
    }
  }
}

void PaintList(Draw& d, Tab& t, float left, float right) {
  const Cols c = Columns(left, right, t.results);
  const float hy = w->listTop - kHeadH;
  struct H { const wchar_t* text; float x0, x1; int col; bool rightAlign; };
  std::vector<H> heads = {{L"Name", c.name0, c.name1, 0, false}};
  if (c.date0 < c.size0) heads.push_back({L"Modified", c.date0, c.date0 + kDateW, 1, false});
  if (c.type && c.type0 < c.size0) heads.push_back({t.results ? L"Folder" : L"Type", c.type0, c.size0 - 16, 2, false});
  heads.push_back({L"Size", c.size0, c.size1, 3, true});
  for (const H& h : heads) {
    D2D1_RECT_F r = D2D1::RectF(h.x0 - 8, hy + 2, h.x1 + 8, w->listTop - 2);
    if (!t.results && IsHot(kHeader, h.col)) d.Fill(r, 4, Rgba(0xffffff, 0.05f));
    if (!t.results) Push(kHeader, h.col, r);
    std::wstring s = h.text;
    d.Text(s, w->fSmall.Get(), D2D1::RectF(h.x0, hy, h.x1, w->listTop), Rgba(0x9a9aa6));
    if (!t.results && w->sortCol == h.col) {
      const float tw = TextWidth(s, w->fSmall.Get());
      const float gx = h.rightAlign ? h.x1 - tw - 18 : h.x0 + tw + 4;
      d.Glyph(w->sortDesc ? L"\uE70D" : L"\uE70E", D2D1::RectF(gx, hy, gx + 14, w->listTop), Rgba(0x9a9aa6), true);
    }
  }
  d.Fill(D2D1::RectF(left, w->listTop - 1, right, w->listTop), 0, Rgba(0xffffff, 0.06f));
  d.dc->PushAxisAlignedClip(D2D1::RectF(left, w->listTop, right, w->listBottom), D2D1_ANTIALIAS_MODE_ALIASED);
  const int first = std::max(0, (int)(t.scroll / kRowH)), last = std::min(Count(t) - 1, (int)((t.scroll + ViewH()) / kRowH) + 1);
  for (int i = first; i <= last; ++i) {
    const Entry& e = t.items[i];
    const float y = w->listTop + i * kRowH - t.scroll;
    D2D1_RECT_F r = D2D1::RectF(left + 6, y + 1, right - 6, y + kRowH - 1);
    if (t.sel[i]) d.Fill(r, 4, Rgba(g_theme.accent, w->focus == kFocusList || w->focus == kFocusRename ? 0.26f : 0.16f));
    else if (IsHot(kRow, i)) d.Fill(r, 4, Rgba(0xffffff, 0.05f));
    if (w->dropRow == i) d.Line(r, 4, Rgba(g_theme.accent));
    if (w->keyboard && t.focus == i && w->focus == kFocusList) d.Line(r, 4, Rgba(0xffffff, 0.6f));
    Push(kRow, i, r);
    const float a = (e.attrs & FILE_ATTRIBUTE_HIDDEN) ? 0.55f : 1.f;
    DrawIcon(d.dc, e.icon, false, D2D1::RectF(c.name0, y + 8, c.name0 + 16, y + 24), a);
    if (w->focus == kFocusRename && w->renameIndex == i) {
      D2D1_RECT_F fr = D2D1::RectF(c.name0 + 24, y + 3, c.name1, y + kRowH - 3);
      d.Fill(fr, 4, Rgba(0x101014));
      d.Line(fr, 4, Rgba(g_theme.accent));
      DrawField(d, w->rename, w->fText.Get(), D2D1::RectF(fr.left + 6, fr.top, fr.right - 6, fr.bottom), true, L"");
    } else {
      d.Text(e.Shown(), w->fText.Get(), D2D1::RectF(c.name0 + 28, y, c.name1, y + kRowH), Rgba(0xececf1, a));
    }
    if (c.date0 < c.size0) d.Text(WhenText(e.modified), w->fText.Get(), D2D1::RectF(c.date0, y, c.date0 + kDateW, y + kRowH), Rgba(0xa8a8b4, a));
    if (c.type && c.type0 < c.size0)
      d.Text(t.results ? e.Where() : e.Type(), w->fText.Get(), D2D1::RectF(c.type0, y, c.size0 - 16, y + kRowH), Rgba(0xa8a8b4, a));
    if (!e.dir) {
      d.Text(SizeText(e.size), w->fRight.Get(), D2D1::RectF(c.size0, y, c.size1, y + kRowH), Rgba(0xa8a8b4, a));
    }
  }
  d.dc->PopAxisAlignedClip();
}

constexpr UINT WM_F_THUMB = WM_APP + 7;
struct ThumbDone {
  std::wstring path;
  ThumbPixels px;
};
std::mutex g_thumbLock;
struct ThumbAsk {
  std::wstring path;
  int side;
  HWND hwnd;
};
std::vector<ThumbAsk> g_thumbAsk;
HANDLE g_thumbEvent = nullptr;

bool HasThumbnail(const Entry& e) {
  if (e.dir || e.drive) return false;
  static const std::unordered_set<std::wstring> kinds = {L".jpg", L".jpeg", L".jfif", L".png", L".gif", L".bmp", L".webp", L".heic",
                                                          L".heif", L".avif", L".tif", L".tiff", L".jxr", L".mp4", L".m4v", L".mov",
                                                          L".mkv", L".avi", L".wmv", L".webm", L".mpg", L".mpeg", L".3gp"};
  return kinds.count(ExtOf(e.name)) > 0;
}

ThumbPixels ThumbOf(const std::wstring& path, int side) {
  ThumbPixels out;
  out.w = -1;
  ComPtr<IShellItemImageFactory> f;
  HBITMAP bmp = nullptr;
  if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&f))) ||
      FAILED(f->GetImage(SIZE{side, side}, SIIGBF_THUMBNAILONLY, &bmp)) || !bmp)
    return out;
  BITMAP bm{};
  GetObjectW(bmp, sizeof bm, &bm);
  if (bm.bmWidth > 0 && bm.bmHeight > 0 && bm.bmWidth <= 1024 && bm.bmHeight <= 1024) {
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), bm.bmWidth, -bm.bmHeight, 1, 32, BI_RGB};
    out.bits.resize((size_t)bm.bmWidth * bm.bmHeight * 4);
    HDC dc = GetDC(nullptr);
    const bool ok = GetDIBits(dc, bmp, 0, bm.bmHeight, out.bits.data(), &bi, DIB_RGB_COLORS) == bm.bmHeight;
    ReleaseDC(nullptr, dc);
    if (ok) {
      bool anyAlpha = false, straight = false;
      for (size_t i = 0; i < out.bits.size(); i += 4) {
        const BYTE a = out.bits[i + 3];
        anyAlpha |= a != 0;
        straight |= out.bits[i] > a || out.bits[i + 1] > a || out.bits[i + 2] > a;
      }
      for (size_t i = 0; i < out.bits.size(); i += 4) {
        BYTE& a = out.bits[i + 3];
        if (!anyAlpha) a = 255;
        else if (straight)
          for (int c = 0; c < 3; ++c) out.bits[i + c] = (BYTE)(out.bits[i + c] * a / 255);
      }
      out.w = bm.bmWidth;
      out.h = bm.bmHeight;
    } else {
      out.bits.clear();
    }
  }
  DeleteObject(bmp);
  return out;
}

void ThumbWorker() {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  for (;;) {
    WaitForSingleObject(g_thumbEvent, INFINITE);
    for (;;) {
      ThumbAsk ask;
      {
        std::lock_guard<std::mutex> l(g_thumbLock);
        if (g_thumbAsk.empty()) break;
        ask = std::move(g_thumbAsk.back());
        g_thumbAsk.pop_back();
      }
      auto* done = new ThumbDone{ask.path, ThumbOf(ask.path, ask.side)};
      if (!PostMessageW(ask.hwnd, WM_F_THUMB, 0, (LPARAM)done)) delete done;
    }
  }
}

void AskThumb(const std::wstring& path, int side) {
  if (!g_thumbEvent) {
    g_thumbEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::thread(ThumbWorker).detach();
  }
  {
    std::lock_guard<std::mutex> l(g_thumbLock);
    g_thumbAsk.push_back({path, side, w->hwnd});
  }
  SetEvent(g_thumbEvent);
}

void ForgetThumbAsks(const std::unordered_set<std::wstring>& keep) {
  std::lock_guard<std::mutex> l(g_thumbLock);
  std::erase_if(g_thumbAsk, [&](const ThumbAsk& a) {
    if (a.hwnd != w->hwnd || keep.count(a.path)) return false;
    auto it = w->thumbs.find(a.path);
    if (it != w->thumbs.end() && it->second.w == 0) w->thumbs.erase(it);
    return true;
  });
}

bool DrawThumb(ID2D1RenderTarget* dc, const Entry& e, D2D1_RECT_F box, float alpha) {
  if (!HasThumbnail(e)) return false;
  const std::wstring path = e.Path();
  auto it = w->thumbs.find(path);
  if (it == w->thumbs.end()) {
    w->thumbs[path];
    AskThumb(path, (int)((box.right - box.left) * w->scale + 0.5f));
    return false;
  }
  const ThumbPixels& px = it->second;
  if (px.w <= 0) return false;
  ComPtr<ID2D1Bitmap>& bmp = w->thumbBitmaps[path];
  if (!bmp)
    dc->CreateBitmap(D2D1::SizeU(px.w, px.h), px.bits.data(), px.w * 4,
                     D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &bmp);
  if (!bmp) return false;
  const float bw = box.right - box.left, bh = box.bottom - box.top;
  const float k = std::min(bw / (px.w / w->scale), bh / (px.h / w->scale));
  const float dw = std::min(bw, px.w / w->scale * std::min(k, 1.f)), dh = std::min(bh, px.h / w->scale * std::min(k, 1.f));
  const float cx = (box.left + box.right) / 2, cy = (box.top + box.bottom) / 2;
  const D2D1_RECT_F r = D2D1::RectF(std::round(cx - dw / 2), std::round(cy - dh / 2), std::round(cx - dw / 2) + dw, std::round(cy - dh / 2) + dh);
  dc->DrawBitmap(bmp.Get(), r, alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
  return true;
}

void OnThumb(ThumbDone* T_) {
  std::unique_ptr<ThumbDone> d(T_);
  auto it = w->thumbs.find(d->path);
  if (it == w->thumbs.end()) return;
  it->second = std::move(d->px);
  if (it->second.w > 0) { w->dirty = true; InvalidateRect(w->hwnd, nullptr, FALSE); }
  if (g_perf) {
    static double first = 0;
    static int n = 0;
    if (!first) first = NowMs();
    wchar_t line[200];
    swprintf_s(line, L"thumb %d %dx%d, %.1f ms after the first  %s", ++n, it->second.w, it->second.h, NowMs() - first, LastPart(d->path).c_str());
    PerfLog(line);
  }
}

void PaintGrid(Draw& d, Tab& t, float left, float right) {
  d.dc->PushAxisAlignedClip(D2D1::RectF(left, w->listTop, right, w->listBottom), D2D1_ANTIALIAS_MODE_ALIASED);
  const float x0 = left + 8 + ((right - left - 16) - w->cols * kCellW) / 2;
  std::unordered_set<std::wstring> onScreen;
  for (int i = 0; i < Count(t); ++i) {
    const float y = w->listTop + 8 + (i / w->cols) * kCellH - t.scroll;
    if (y > w->listBottom) break;
    if (y + kCellH < w->listTop) continue;
    const Entry& e = t.items[i];
    const float x = x0 + (i % w->cols) * kCellW;
    D2D1_RECT_F r = D2D1::RectF(x + 3, y + 3, x + kCellW - 3, y + kCellH - 3);
    if (t.sel[i]) d.Fill(r, 6, Rgba(g_theme.accent, w->focus == kFocusList || w->focus == kFocusRename ? 0.26f : 0.16f));
    else if (IsHot(kRow, i)) d.Fill(r, 6, Rgba(0xffffff, 0.05f));
    if (w->dropRow == i) d.Line(r, 6, Rgba(g_theme.accent));
    if (w->keyboard && t.focus == i && w->focus == kFocusList) d.Line(r, 6, Rgba(0xffffff, 0.6f));
    Push(kRow, i, r);
    const float a = (e.attrs & FILE_ATTRIBUTE_HIDDEN) ? 0.55f : 1.f;
    const float cx = x + kCellW / 2;
    if (!DrawThumb(d.dc, e, D2D1::RectF(x + 8, y + 8, x + kCellW - 8, y + 66), a)) DrawIcon(d.dc, e.icon, true, D2D1::RectF(cx - 24, y + 14, cx + 24, y + 62), a);
    if (HasThumbnail(e)) onScreen.insert(e.Path());
    if (w->focus == kFocusRename && w->renameIndex == i) {
      D2D1_RECT_F fr = D2D1::RectF(x + 4, y + 68, x + kCellW - 4, y + 96);
      d.Fill(fr, 4, Rgba(0x101014));
      d.Line(fr, 4, Rgba(g_theme.accent));
      DrawField(d, w->rename, w->fText.Get(), D2D1::RectF(fr.left + 4, fr.top, fr.right - 4, fr.bottom), true, L"");
    } else {
      d.Text(e.Shown(), w->fCell.Get(), D2D1::RectF(x + 8, y + 68, x + kCellW - 8, y + kCellH - 8), Rgba(0xececf1, a));
    }
  }
  d.dc->PopAxisAlignedClip();
  if (w->thumbs.size() > 120 || w->thumbs.size() > onScreen.size() * 3) {
    ForgetThumbAsks(onScreen);
    for (auto it = w->thumbs.begin(); it != w->thumbs.end();) {
      if (onScreen.count(it->first)) { ++it; continue; }
      w->thumbBitmaps.erase(it->first);
      it = w->thumbs.erase(it);
    }
  }
}

void PaintContent(Draw& d, float left, float top, float right, float bottom) {
  Tab& t = T();
  d.Fill(D2D1::RectF(left, top, right, bottom), 0, Rgba(0x1c1c21, 0.86f));
  const bool listed = !(t.path.empty() && !t.results) && !Gridded(t);
  w->listLeft = left;
  w->listRight = right;
  w->listTop = top + (listed ? kHeadH : 0);
  w->listBottom = bottom;
  w->cols = std::max(1, (int)((right - left - 16) / kCellW));
  ClampScroll(t);
  Push(kContent, 0, D2D1::RectF(left, w->listTop, right, bottom));
  if (t.path.empty() && !t.results) PaintDrives(d, t, left, right);
  else if (Gridded(t)) PaintGrid(d, t, left, right);
  else PaintList(d, t, left, right);
  if (t.items.empty() && !t.loading && !t.searching) {
    const wchar_t* msg = t.results ? L"Nothing found here."
                       : t.error == ERROR_ACCESS_DENIED ? L"You don't have access to this folder."
                       : t.error ? L"This folder can't be opened." : L"This folder is empty.";
    d.Text(msg, w->fText.Get(), D2D1::RectF(left + 24, w->listTop + 16, right - 24, w->listTop + 48), Rgba(0xa8a8b4));
  }
  if (w->banding) {
    const float sy0 = w->listTop - t.scroll;
    D2D1_RECT_F b = D2D1::RectF(std::min(w->bandFrom.x, w->bandTo.x), std::min(w->bandFrom.y, w->bandTo.y) + sy0,
                                std::max(w->bandFrom.x, w->bandTo.x), std::max(w->bandFrom.y, w->bandTo.y) + sy0);
    d.dc->PushAxisAlignedClip(D2D1::RectF(left, w->listTop, right, bottom), D2D1_ANTIALIAS_MODE_ALIASED);
    d.Fill(b, 0, Rgba(g_theme.accent, 0.18f));
    d.Line(b, 0, Rgba(g_theme.accent, 0.8f));
    d.dc->PopAxisAlignedClip();
  }
  const float ch = ContentH(t), vh = ViewH();
  if (ch > vh + 1) {
    const bool hot = IsHot(kScroll) || w->pressed.kind == kScroll;
    const float bw = hot ? 8.f : 4.f;
    const float th = std::max(32.f, vh * vh / ch), ty = w->listTop + (vh - th) * (t.scroll / (ch - vh));
    D2D1_RECT_F track = D2D1::RectF(right - 14, w->listTop, right, bottom);
    Push(kScroll, 0, track);
    d.Fill(D2D1::RectF(right - 4 - bw, ty + 2, right - 4, ty + th - 2), bw / 2, Rgba(0xffffff, hot ? 0.45f : 0.28f));
  }
}

void PaintStatus(Draw& d, float W, float H) {
  Tab& t = T();
  d.Fill(D2D1::RectF(0, H - kStatusH, W, H), 0, Rgba(0x18181c, 0.9f));
  d.Fill(D2D1::RectF(0, H - kStatusH, W, H - kStatusH + 1), 0, Rgba(0xffffff, 0.06f));
  int n = 0;
  uint64_t bytes = 0;
  bool files = false;
  for (size_t i = 0; i < t.items.size(); ++i)
    if (t.sel[i]) { ++n; if (!t.items[i].dir) { bytes += t.items[i].size; files = true; } }
  std::wstring s;
  if (t.searching) s = L"Searching\u2026";
  else s = std::to_wstring(t.items.size()) + (t.results ? (t.items.size() == 1 ? L" result" : L" results") : (t.items.size() == 1 ? L" item" : L" items"));
  if (n) s += L"   \u00b7   " + std::to_wstring(n) + L" selected";
  if (n && files) s += L"   \u00b7   " + SizeText(bytes);
  d.Text(s, w->fSmall.Get(), D2D1::RectF(16, H - kStatusH, W - 16, H), Rgba(0xa8a8b4));
}

void DropBitmap(bool all) {
  w->rt.Reset();
  w->br.Reset();
  w->iconsSmall.clear();
  w->iconsBig.clear();
  w->thumbBitmaps.clear();
  if (all && !w->grid) {
    ForgetThumbAsks({});
    w->thumbs.clear();
  }
  w->pixels.Reset();
  if (all) w->d2d.Reset();
  w->pw = w->ph = 0;
}

bool Render() {
  if (!w || !w->hwnd || w->tabs.empty()) return false;
  RECT rc;
  GetClientRect(w->hwnd, &rc);
  const int pw = std::max<int>(rc.right, 1), ph = std::max<int>(rc.bottom, 1);
  const double t0 = NowMs();
  const bool cold = !w->rt;
  w->dirty = false;
  if (pw != w->pw || ph != w->ph || !w->rt) {
    DropBitmap(false);
    if (!w->d2d && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, w->d2d.GetAddressOf()))) return false;
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                              D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96 * w->scale, 96 * w->scale);
    if (FAILED(w->wic->CreateBitmap(pw, ph, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &w->pixels)) ||
        FAILED(w->d2d->CreateWicBitmapRenderTarget(w->pixels.Get(), &props, &w->rt))) {
      DropBitmap(true);
      return false;
    }
    w->rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    w->pw = pw;
    w->ph = ph;
  }
  w->rt->SetDpi(96 * w->scale, 96 * w->scale);
  ID2D1RenderTarget* dc = w->rt.Get();
  dc->BeginDraw();
  if (!w->br) dc->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &w->br);
  w->regions.clear();
  const float W = pw / w->scale, H = ph / w->scale;
  const bool solid = g_theme.backdrop == L"solid";
  dc->Clear(solid ? Rgba(0x141418) : D2D1::ColorF(0, 0, 0, 0));
  if (!solid) {
    w->br->SetColor(Rgba(0x101014, 0.35f));
    dc->FillRectangle(D2D1::RectF(0, 0, W, kTabsH), w->br.Get());
  }
  Draw d{dc};
  PaintTabs(d, W);
  PaintToolbar(d, W);
  const float top = kTabsH + kToolH, bottom = H - kStatusH;
  const bool side = W >= 720;
  if (side) PaintSide(d, top, bottom);
  PaintContent(d, side ? kSideW : 0, top, W, bottom);
  PaintStatus(d, W, H);
  if (FAILED(dc->EndDraw())) {
    DropBitmap(true);
    w->dirty = true;
    InvalidateRect(w->hwnd, nullptr, FALSE);
    return false;
  }
  SetTimer(w->hwnd, kTimerRelease, 3000, nullptr);
  if (g_perf) {
    wchar_t line[96];
    swprintf_s(line, L"draw %.2f ms%s", NowMs() - t0, cold ? L" (after letting go)" : L"");
    PerfLog(line);
  }
  return true;
}

void Present(HDC hdc) {
  ComPtr<IWICBitmapLock> lock;
  WICRect all{0, 0, w->pw, w->ph};
  UINT size = 0, stride = 0;
  BYTE* bits = nullptr;
  if (!w->pixels || FAILED(w->pixels->Lock(&all, WICBitmapLockRead, &lock)) || FAILED(lock->GetStride(&stride)) ||
      FAILED(lock->GetDataPointer(&size, &bits)))
    return;
  BITMAPINFO bi{};
  bi.bmiHeader = {sizeof(BITMAPINFOHEADER), (LONG)(stride / 4), -w->ph, 1, 32, BI_RGB};
  SetDIBitsToDevice(hdc, 0, 0, w->pw, w->ph, 0, 0, 0, w->ph, bits, &bi, DIB_RGB_COLORS);
}

void Paint() {
  if (!Render()) return;
  if (HDC hdc = GetDC(w->hwnd)) {
    Present(hdc);
    ReleaseDC(w->hwnd, hdc);
  }
}

Region HitAt(float x, float y) {
  for (auto it = w->regions.rbegin(); it != w->regions.rend(); ++it)
    if (x >= it->r.left && x < it->r.right && y >= it->r.top && y < it->r.bottom) {
      if (it->kind == kRow || it->kind == kContent || it->kind == kScroll) {
        if (y < w->listTop || y >= w->listBottom) continue;
      }
      return *it;
    }
  return {kNone, -1, {}};
}

int RowAt(float x, float y) {
  Region r = HitAt(x, y);
  return r.kind == kRow ? r.index : -1;
}

void BandSelect() {
  Tab& t = T();
  const float x0 = std::min(w->bandFrom.x, w->bandTo.x), x1 = std::max(w->bandFrom.x, w->bandTo.x);
  const float y0 = std::min(w->bandFrom.y, w->bandTo.y), y1 = std::max(w->bandFrom.y, w->bandTo.y);
  t.sel = w->bandBase;
  t.sel.resize(t.items.size(), 0);
  for (int i = 0; i < Count(t); ++i) {
    D2D1_RECT_F r;
    if (Gridded(t)) {
      const float gx0 = w->listLeft + 8 + ((w->listRight - w->listLeft - 16) - w->cols * kCellW) / 2;
      const float x = gx0 + (i % w->cols) * kCellW, y = 8 + (i / w->cols) * kCellH;
      r = D2D1::RectF(x + 3, y + 3, x + kCellW - 3, y + kCellH - 3);
    } else {
      const Cols c = Columns(w->listLeft, w->listRight, t.results);
      r = D2D1::RectF(c.name0, i * kRowH, c.name1, (i + 1) * kRowH);
    }
    if (r.right > x0 && r.left < x1 && r.bottom > y0 && r.top < y1) t.sel[i] = 1;
  }
}

void ShowMenu(POINT screen, bool background) {
  Tab& t = T();
  ComPtr<IContextMenu> cm;
  Items items;
  const std::vector<std::wstring> paths = SelectedPaths();
  if (background) {
    if (t.path.empty() || t.results) return;
    if (ComPtr<IShellFolder> f = FolderOf(t.path)) f->CreateViewObject(w->hwnd, IID_PPV_ARGS(&cm));
  } else if (items.From(paths)) {
    cm = items.Get<IContextMenu>();
  }
  if (!cm) return;
  HMENU m = CreatePopupMenu();
  const bool shift = GetKeyState(VK_SHIFT) < 0;
  if (FAILED(cm->QueryContextMenu(m, 0, 1, 0x7FFF, CMF_NORMAL | CMF_CANRENAME | (shift ? CMF_EXTENDEDVERBS : 0)))) {
    DestroyMenu(m);
    return;
  }
  const bool oneDir = !background && paths.size() == 1 && IsDir(paths[0]);
  const bool allDirs = !background && !paths.empty() && std::all_of(paths.begin(), paths.end(), [](const std::wstring& p) { return IsDir(p); });
  if (oneDir) {
    const bool pinned = std::any_of(g_pins.begin(), g_pins.end(), [&](const std::wstring& p) { return !_wcsicmp(p.c_str(), paths[0].c_str()); });
    InsertMenuW(m, 1, MF_BYPOSITION | MF_STRING, 0x8002, pinned ? L"Unpin from Umbra Files" : L"Pin to Umbra Files");
    InsertMenuW(m, 1, MF_BYPOSITION | MF_STRING, 0x8004, L"Open in new window");
    InsertMenuW(m, 1, MF_BYPOSITION | MF_STRING, 0x8001, L"Open in new tab");
  }
  if (!background && t.results && paths.size() == 1) InsertMenuW(m, 1, MF_BYPOSITION | MF_STRING, 0x8003, L"Open folder location");
  if (background) {
    HMENU view = CreatePopupMenu(), sort = CreatePopupMenu();
    AppendMenuW(view, MF_STRING | (w->grid ? 0 : MF_CHECKED), 0x8010, L"List");
    AppendMenuW(view, MF_STRING | (w->grid ? MF_CHECKED : 0), 0x8011, L"Grid");
    const wchar_t* names[4] = {L"Name", L"Date modified", L"Type", L"Size"};
    for (int i = 0; i < 4; ++i) AppendMenuW(sort, MF_STRING | (w->sortCol == i ? MF_CHECKED : 0), 0x8020 + i, names[i]);
    AppendMenuW(sort, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(sort, MF_STRING | (w->sortDesc ? 0 : MF_CHECKED), 0x8030, L"Ascending");
    AppendMenuW(sort, MF_STRING | (w->sortDesc ? MF_CHECKED : 0), 0x8031, L"Descending");
    const bool canPaste = IsClipboardFormatAvailable(CF_HDROP) || IsClipboardFormatAvailable(RegisterClipboardFormatW(CFSTR_SHELLIDLIST));
    int at = 0;
    InsertMenuW(m, at++, MF_BYPOSITION | MF_POPUP, (UINT_PTR)view, L"View");
    InsertMenuW(m, at++, MF_BYPOSITION | MF_POPUP, (UINT_PTR)sort, L"Sort by");
    InsertMenuW(m, at++, MF_BYPOSITION | MF_STRING, 0x8012, L"Refresh");
    InsertMenuW(m, at++, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
    InsertMenuW(m, at++, MF_BYPOSITION | MF_STRING | (canPaste ? 0 : MF_GRAYED), 0x8013, L"Paste");
    if (!g_undo.empty()) InsertMenuW(m, at++, MF_BYPOSITION | MF_STRING, 0x8015, (UndoText() + L"\tCtrl+Z").c_str());
    if (!g_redo.empty()) InsertMenuW(m, at++, MF_BYPOSITION | MF_STRING, 0x8016, L"Redo\tCtrl+Y");
    InsertMenuW(m, at++, MF_BYPOSITION | MF_STRING, 0x8014, L"New folder");
    InsertMenuW(m, at++, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
  }
  cm.As(&w->menu3);
  cm.As(&w->menu2);
  const int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, w->hwnd, nullptr);
  w->menu3.Reset();
  w->menu2.Reset();
  if (cmd == 0x8001) NewTab(paths[0], false);
  else if (cmd == 0x8004) OpenWindow(paths[0], w);
  else if (cmd == 0x8002) TogglePin(paths[0]);
  else if (cmd == 0x8003) Navigate(t, Parent(paths[0]), true, paths[0]);
  else if (cmd == 0x8010 || cmd == 0x8011) { w->grid = cmd == 0x8011; SaveState(); Paint(); }
  else if (cmd == 0x8012) Relist(t);
  else if (cmd == 0x8013) Paste();
  else if (cmd == 0x8015 || cmd == 0x8016) UndoRedo(cmd == 0x8016);
  else if (cmd == 0x8014) NewFolder();
  else if (cmd >= 0x8020 && cmd <= 0x8023) { w->sortCol = cmd - 0x8020; for (auto& tab : w->tabs) SortItems(*tab); SaveState(); Paint(); }
  else if (cmd == 0x8030 || cmd == 0x8031) { w->sortDesc = cmd == 0x8031; for (auto& tab : w->tabs) SortItems(*tab); SaveState(); Paint(); }
  else if (cmd > 0 && cmd < 0x8000) {
    char verb[128] = {};
    if (FAILED(cm->GetCommandString(cmd - 1, GCS_VERBA, nullptr, verb, sizeof verb))) verb[0] = 0;
    if (!_stricmp(verb, "delete") && !background) {
      DeletePaths(paths, shift);
    } else if (!_stricmp(verb, "paste") && background) {
      Paste();
    } else if (!_stricmp(verb, "rename") && paths.size() == 1) {
      for (int i = 0; i < Count(t); ++i) if (t.items[i].Path() == paths[0]) { StartRename(i); break; }
    } else if (allDirs && (!_stricmp(verb, "open") || !_stricmp(verb, "explore") || !verb[0] && GetMenuDefaultItem(m, FALSE, 0) == (UINT)cmd)) {
      OpenSelection();
    } else {
      CMINVOKECOMMANDINFOEX ici{sizeof ici};
      ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | (shift ? CMIC_MASK_SHIFT_DOWN : 0) | (GetKeyState(VK_CONTROL) < 0 ? CMIC_MASK_CONTROL_DOWN : 0);
      ici.hwnd = w->hwnd;
      ici.lpVerb = MAKEINTRESOURCEA(cmd - 1);
      ici.lpVerbW = MAKEINTRESOURCEW(cmd - 1);
      ici.nShow = SW_SHOWNORMAL;
      ici.ptInvoke = screen;
      const std::wstring dir = t.results || t.path.empty() ? L"" : t.path;
      ici.lpDirectoryW = dir.empty() ? nullptr : dir.c_str();
      cm->InvokeCommand((CMINVOKECOMMANDINFO*)&ici);
    }
  }
  DestroyMenu(m);
}

void SideMenu(int i, POINT screen) {
  if (i < 0 || i >= (int)w->side.size()) return;
  const SideItem s = w->side[i];
  if (s.header || s.path == L"::bin") return;
  HMENU m = CreatePopupMenu();
  AppendMenuW(m, MF_STRING, 1, L"Open in new tab");
  AppendMenuW(m, MF_STRING, 4, L"Open in new window");
  const bool pinned = std::any_of(g_pins.begin(), g_pins.end(), [&](const std::wstring& p) { return !_wcsicmp(p.c_str(), s.path.c_str()); });
  if (!s.drive) AppendMenuW(m, MF_STRING, 2, pinned ? L"Unpin from Umbra Files" : L"Pin to Umbra Files");
  AppendMenuW(m, MF_STRING, 3, L"Properties");
  const int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, w->hwnd, nullptr);
  DestroyMenu(m);
  if (cmd == 1) NewTab(s.path, false);
  else if (cmd == 4) OpenWindow(s.path, w);
  else if (cmd == 2) TogglePin(s.path);
  else if (cmd == 3) {
    Items it;
    if (it.From({s.path})) InvokeVerb(it.Get<IContextMenu>().Get(), "properties");
  }
  Paint();
}

void OpenSide(int i, bool newTab) {
  if (i < 0 || i >= (int)w->side.size()) return;
  const SideItem& s = w->side[i];
  if (s.header && s.name != L"This PC") return;
  if (s.path == L"::bin") {
    ShellExecuteW(nullptr, nullptr, L"shell:RecycleBinFolder", nullptr, nullptr, SW_SHOWNORMAL);
    return;
  }
  if (newTab) NewTab(s.path, false);
  else Navigate(T(), s.path);
}

void BeginPathEdit() {
  w->focus = kFocusPath;
  w->path.Set(T().path);
  w->path.SelectAll();
  Paint();
}

void CommitPath() {
  std::wstring p = w->path.text;
  w->focus = kFocusList;
  Normalize(p);
  std::wstring n = Normalize(p);
  if (n.empty() || !_wcsicmp(p.c_str(), L"This PC")) { Navigate(T(), L""); return; }
  if (IsDir(n) || GetFileAttributesW(n.c_str()) != INVALID_FILE_ATTRIBUTES) {
    if (IsDir(n)) Navigate(T(), n);
    else {
      Navigate(T(), Parent(n), true, n);
    }
    return;
  }
  ShellExecuteW(w->hwnd, nullptr, p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  Paint();
}

void ListKey(WPARAM vk, bool ctrl, bool shift, bool alt) {
  Tab& t = T();
  const int n = Count(t);
  const int step = Gridded(t) ? w->cols : (t.path.empty() && !t.results) ? std::max(1, (int)((w->listRight - w->listLeft - 16) / (kDriveW + 12))) : 1;
  const int page = std::max(1, (int)(ViewH() / (Gridded(t) ? kCellH : kRowH))) * (Gridded(t) ? w->cols : 1);
  const int f = t.focus < 0 ? -1 : t.focus;
  switch (vk) {
    case VK_DOWN: if (n) MoveFocus(f < 0 ? 0 : f + step, shift, ctrl); return;
    case VK_UP: if (n) MoveFocus(f < 0 ? 0 : f - step, shift, ctrl); return;
    case VK_RIGHT: if (n && step > 1) MoveFocus(f + 1, shift, ctrl); return;
    case VK_LEFT: if (n && step > 1) MoveFocus(std::max(0, f - 1), shift, ctrl); return;
    case VK_NEXT: if (n) MoveFocus(f + page, shift, ctrl); return;
    case VK_PRIOR: if (n) MoveFocus(f - page, shift, ctrl); return;
    case VK_HOME: if (n) MoveFocus(0, shift, ctrl); return;
    case VK_END: if (n) MoveFocus(n - 1, shift, ctrl); return;
    case VK_SPACE:
      if (ctrl && f >= 0) { t.sel[f] = !t.sel[f]; t.anchor = f; Paint(); }
      return;
    case VK_RETURN:
      if (alt) VerbOnSelection("properties");
      else OpenSelection();
      return;
    case VK_BACK: GoBack(t); return;
    case VK_F2: if (f >= 0) StartRename(f); return;
    case VK_DELETE: DeletePaths(SelectedPaths(), shift); return;
    case VK_ESCAPE:
      if (t.results) { w->search.Set(L""); Search(); }
      else { std::fill(t.sel.begin(), t.sel.end(), (char)0); Paint(); }
      return;
    case VK_APPS: {
      RECT r;
      GetWindowRect(w->hwnd, &r);
      POINT p{r.left + (int)(w->listLeft * w->scale) + 40, r.top + (int)(w->listTop * w->scale) + 40};
      if (f >= 0) {
        if (!t.sel[f]) SelectOnly(t, f);
        p.y = r.top + (int)((w->listTop + (f + 1) * kRowH - t.scroll) * w->scale);
      }
      ShowMenu(p, SelectedPaths().empty());
      return;
    }
  }
  if (ctrl) {
    switch (vk) {
      case 'A': std::fill(t.sel.begin(), t.sel.end(), (char)1); Paint(); return;
      case 'C': VerbOnSelection("copy"); return;
      case 'X': VerbOnSelection("cut"); return;
      case 'V': Paste(); return;
      case 'N': if (shift) NewFolder(); return;
      case 'Z': UndoRedo(shift); return;
      case 'Y': UndoRedo(true); return;
    }
  }
}

void OnKey(WPARAM vk, bool alt) {
  const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
  Tab& t = T();
  if (alt) {
    if (vk == VK_LEFT) { GoBack(t); return; }
    if (vk == VK_RIGHT) { GoForward(t); return; }
    if (vk == VK_UP) { GoUp(t); return; }
    if (vk == 'D') { BeginPathEdit(); return; }
  }
  if (ctrl) {
    if (vk == 'T') { NewTab(t.path.empty() || t.results ? t.path : t.path); return; }
    if (vk == 'W') { CloseTab(w->cur); return; }
    if (vk == 'N' && !shift) { OpenWindow(t.results ? L"" : t.path, w); return; }
    if (vk == VK_TAB) { SwitchTab((w->cur + (shift ? -1 : 1) + (int)w->tabs.size()) % (int)w->tabs.size()); return; }
    if (vk >= '1' && vk <= '9') { SwitchTab(vk == '9' ? (int)w->tabs.size() - 1 : (int)(vk - '1')); return; }
    if (vk == 'L') { BeginPathEdit(); return; }
    if (vk == 'F' || vk == 'E') { w->focus = kFocusSearch; w->search.SelectAll(); Paint(); return; }
  }
  if (vk == VK_F4) { BeginPathEdit(); return; }
  if (vk == VK_F3) { w->focus = kFocusSearch; w->search.SelectAll(); Paint(); return; }
  if (vk == VK_F5) { if (t.results) Search(); else Relist(t); return; }
  if (vk == VK_BROWSER_BACK) { GoBack(t); return; }
  if (vk == VK_BROWSER_FORWARD) { GoForward(t); return; }
  switch (w->focus) {
    case kFocusPath:
      if (vk == VK_RETURN) CommitPath();
      else if (vk == VK_ESCAPE) { w->focus = kFocusList; Paint(); }
      else if (w->path.Key(vk, ctrl, shift, w->hwnd)) Paint();
      return;
    case kFocusSearch:
      if (vk == VK_RETURN) { Search(); w->focus = kFocusList; Paint(); }
      else if (vk == VK_ESCAPE) { w->search.Set(L""); w->focus = kFocusList; Search(); }
      else if (vk == VK_DOWN) { w->focus = kFocusList; if (!t.items.empty()) MoveFocus(0, false, false); else Paint(); }
      else if (int r = w->search.Key(vk, ctrl, shift, w->hwnd)) {
        if (r == 2) SetTimer(w->hwnd, kTimerSearch, 120, nullptr);
        Paint();
      }
      return;
    case kFocusRename:
      if (vk == VK_RETURN) EndRename(true);
      else if (vk == VK_ESCAPE) EndRename(false);
      else if (w->rename.Key(vk, ctrl, shift, w->hwnd)) Paint();
      return;
    case kFocusList:
      ListKey(vk, ctrl, shift, alt);
      return;
  }
}

void OnChar(wchar_t c) {
  if (GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0) return;
  switch (w->focus) {
    case kFocusPath: if (w->path.Char(c)) Paint(); return;
    case kFocusRename: if (w->rename.Char(c)) Paint(); return;
    case kFocusSearch:
      if (w->search.Char(c)) { SetTimer(w->hwnd, kTimerSearch, 120, nullptr); Paint(); }
      return;
    case kFocusList: {
      if (c <= 32 || c == 127) return;
      const ULONGLONG now = GetTickCount64();
      if (now - w->typedAt > 1000) w->typed.clear();
      w->typedAt = now;
      w->typed += (wchar_t)towlower(c);
      Tab& t = T();
      const int n = Count(t);
      const int from = w->typed.size() == 1 ? t.focus + 1 : std::max(0, t.focus);
      for (int k = 0; k < n; ++k) {
        const int i = (from + k) % n;
        if (_wcsnicmp(t.items[i].Shown().c_str(), w->typed.c_str(), w->typed.size()) == 0) { MoveFocus(i, false, false); return; }
      }
      return;
    }
  }
}

void ClickField(Field& f, D2D1_RECT_F box, float x, bool shift) {
  f.caret = FieldPos(f, w->fText.Get(), x - box.left);
  if (!shift) f.anchor = f.caret;
}

void OnDown(float x, float y, bool dbl) {
  const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
  Region h = HitAt(x, y);
  w->pressed = h;
  w->keyboard = false;
  Tab& t = T();
  if (w->focus == kFocusRename && !(h.kind == kRow && h.index == w->renameIndex)) EndRename(true);
  if (w->focus == kFocusPath && h.kind != kPathBox) w->focus = kFocusList;
  switch (h.kind) {
    case kPathBox:
      if (w->focus != kFocusPath) BeginPathEdit();
      else ClickField(w->path, D2D1::RectF(h.r.left + 10, 0, 0, 0), x, shift);
      if (dbl) w->path.SelectAll();
      Paint();
      return;
    case kSearchBox:
      w->focus = kFocusSearch;
      ClickField(w->search, D2D1::RectF(h.r.left + 32, 0, 0, 0), x, shift);
      if (dbl) w->search.SelectAll();
      Paint();
      return;
    case kRow:
      if (w->focus == kFocusRename && h.index == w->renameIndex) {
        const Cols c = Columns(w->listLeft, w->listRight, t.results);
        ClickField(w->rename, D2D1::RectF(c.name0 + 30, 0, 0, 0), x, shift);
        Paint();
        return;
      }
      if (w->focus == kFocusSearch) w->focus = kFocusList;
      if (dbl) { Open(h.index); return; }
      w->downAt = {(LONG)x, (LONG)y};
      w->downOnSelected = t.sel[h.index] && !ctrl && !shift;
      if (ctrl) { t.sel[h.index] = !t.sel[h.index]; t.focus = t.anchor = h.index; }
      else if (shift) { SelectRange(t, t.anchor < 0 ? h.index : t.anchor, h.index, false); t.focus = h.index; }
      else if (!t.sel[h.index]) SelectOnly(t, h.index);
      else t.focus = h.index;
      SetCapture(w->hwnd);
      Paint();
      return;
    case kContent:
      if (w->focus == kFocusSearch) w->focus = kFocusList;
      w->bandAdd = ctrl;
      if (!ctrl) std::fill(t.sel.begin(), t.sel.end(), (char)0);
      w->bandBase = t.sel;
      w->bandFrom = w->bandTo = D2D1::Point2F(x, y - w->listTop + t.scroll);
      w->banding = false;
      w->downAt = {(LONG)x, (LONG)y};
      SetCapture(w->hwnd);
      Paint();
      return;
    case kScroll: {
      const float ch = ContentH(t), vh = ViewH();
      const float th = std::max(32.f, vh * vh / ch), ty = w->listTop + (vh - th) * (t.scroll / std::max(1.f, ch - vh));
      if (y < ty || y > ty + th) {
        t.scroll = (y - w->listTop - th / 2) / std::max(1.f, vh - th) * (ch - vh);
        ClampScroll(t);
      }
      w->scrollGrab = y - (w->listTop + (vh - th) * (t.scroll / std::max(1.f, ch - vh)));
      SetCapture(w->hwnd);
      Paint();
      return;
    }
    case kTab:
      if (h.index != w->cur) SwitchTab(h.index);
      w->pressed = h;
      SetCapture(w->hwnd);
      return;
    case kNone:
      return;
  }
  if (h.kind != kNone) SetCapture(w->hwnd);
  Paint();
}

void TabOut(int i, const POINT* at) {
  if (i < 0 || i >= (int)w->tabs.size()) return;
  Win* into = nullptr;
  if (at) {
    const HWND under = GetAncestor(WindowFromPoint(*at), GA_ROOT);
    for (auto& x : g_wins)
      if (x->hwnd == under && x.get() != w && !x->dead && !x->closing) into = x.get();
  }
  const bool last = w->tabs.size() == 1;
  if (last && (!into || g_running > 0)) return;
  Win* from = w;
  std::unique_ptr<Tab> tab = std::move(w->tabs[i]);
  w->tabs.erase(w->tabs.begin() + i);
  if (last) {
    SaveState();
    WatchStop();
    ShowWindow(w->hwnd, SW_HIDE);
  } else {
    if (w->cur > i || w->cur >= (int)w->tabs.size()) w->cur = std::max(0, w->cur - 1);
    SwitchTab(w->cur);
  }
  if (into) {
    Use use(into);
    w->tabs.insert(w->tabs.begin() + w->cur + 1, std::move(tab));
    SwitchTab(w->cur + 1);
    SetForegroundWindow(w->hwnd);
  } else {
    OpenWindow(L"", w, at, std::move(tab));
  }
  if (last) DestroyWindow(from->hwnd);
}

void OnUp(float x, float y) {
  Region down = w->pressed;
  w->pressed = {kNone, -1, {}};
  if (GetCapture() == w->hwnd) ReleaseCapture();
  if (down.kind == kTab) {
    RECT rc;
    GetClientRect(w->hwnd, &rc);
    const float out = 28;
    if (y < down.r.top - out || y > down.r.bottom + out || x < 0 || x > rc.right / w->scale) {
      POINT at{(LONG)std::lround(x * w->scale), (LONG)std::lround(y * w->scale)};
      ClientToScreen(w->hwnd, &at);
      TabOut(down.index, &at);
    }
    return;
  }
  Tab& t = T();
  if (w->banding) {
    w->banding = false;
    Paint();
    return;
  }
  Region up = HitAt(x, y);
  if (down.kind == kRow) {
    if (w->downOnSelected && !w->dragging && up.kind == kRow && up.index == down.index) SelectOnly(t, down.index);
    w->downOnSelected = w->dragging = false;
    Paint();
    return;
  }
  if (down.kind != up.kind || down.index != up.index) { Paint(); return; }
  switch (up.kind) {
    case kTabClose: CloseTab(up.index); return;
    case kNewTab: NewTab(L""); return;
    case kBack: GoBack(t); return;
    case kFwd: GoForward(t); return;
    case kUp: GoUp(t); return;
    case kRefresh: if (t.results) Search(); else Relist(t); return;
    case kViewList: case kViewGrid:
      w->grid = up.kind == kViewGrid;
      SaveState();
      EnsureVisible(t, t.focus);
      Paint();
      return;
    case kHeader:
      if (w->sortCol == up.index) w->sortDesc = !w->sortDesc;
      else { w->sortCol = up.index; w->sortDesc = up.index == 1; }
      for (auto& tab : w->tabs) SortItems(*tab);
      SaveState();
      Paint();
      return;
    case kSide: OpenSide(up.index, false); return;
    case kCrumb: {
      std::vector<std::wstring> paths;
      for (std::wstring p = t.path; !p.empty(); p = Parent(p)) paths.push_back(p);
      paths.push_back(L"");
      std::reverse(paths.begin(), paths.end());
      if (up.index < (int)paths.size()) {
        if (t.results || paths[up.index] != t.path) Navigate(t, paths[up.index], true, up.index + 1 < (int)paths.size() ? paths[up.index + 1] : L"");
      }
      return;
    }
  }
  Paint();
}

void DragOut() {
  Items it;
  if (!it.From(SelectedPaths())) return;
  ComPtr<IDataObject> data = it.Get<IDataObject>();
  if (!data) return;
  w->dragging = true;
  w->ownDrag = true;
  if (GetCapture() == w->hwnd) ReleaseCapture();
  DWORD eff = 0;
  SHDoDragDrop(w->hwnd, data.Get(), nullptr, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &eff);
  w->ownDrag = false;
  w->pressed = {kNone, -1, {}};
  w->downOnSelected = false;
  Paint();
}

void OnMove(float x, float y, bool leftDown) {
  Tab& t = T();
  if (leftDown && w->pressed.kind == kRow && !w->dragging) {
    const int dx = GetSystemMetrics(SM_CXDRAG), dy = GetSystemMetrics(SM_CYDRAG);
    if (std::abs(x - w->downAt.x) * w->scale > dx || std::abs(y - w->downAt.y) * w->scale > dy) DragOut();
    return;
  }
  if (leftDown && w->pressed.kind == kContent) {
    w->bandTo = D2D1::Point2F(std::clamp(x, w->listLeft, w->listRight), y - w->listTop + t.scroll);
    if (!w->banding && (std::abs(x - w->downAt.x) > 4 || std::abs(y - w->downAt.y) > 4)) w->banding = true;
    if (w->banding) {
      if (y > w->listBottom) t.scroll += std::min(24.f, y - w->listBottom);
      else if (y < w->listTop) t.scroll -= std::min(24.f, w->listTop - y);
      ClampScroll(t);
      w->bandTo.y = std::clamp(y, w->listTop, w->listBottom) - w->listTop + t.scroll;
      BandSelect();
      Paint();
    }
    return;
  }
  if (leftDown && w->pressed.kind == kScroll) {
    const float ch = ContentH(t), vh = ViewH();
    const float th = std::max(32.f, vh * vh / ch);
    t.scroll = (y - w->scrollGrab - w->listTop) / std::max(1.f, vh - th) * (ch - vh);
    ClampScroll(t);
    Paint();
    return;
  }
  if (leftDown && (w->pressed.kind == kPathBox || w->pressed.kind == kSearchBox)) {
    Field& f = w->pressed.kind == kPathBox ? w->path : w->search;
    f.caret = FieldPos(f, w->fText.Get(), x - w->pressed.r.left - (w->pressed.kind == kPathBox ? 10 : 32));
    Paint();
    return;
  }
  Region h = HitAt(x, y);
  if (h.kind != w->hover.kind || h.index != w->hover.index) {
    w->hover = h;
    Paint();
  }
}

class DropTarget : public IDropTarget {
 public:
  explicit DropTarget(Win* owner) : owner_(owner) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** p) override {
    if (riid == IID_IUnknown || riid == IID_IDropTarget) { *p = static_cast<IDropTarget*>(this); return S_OK; }
    *p = nullptr;
    return E_NOINTERFACE;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* d, DWORD keys, POINTL pt, DWORD* eff) override {
    Use use(owner_);
    data_ = d;
    allowed_ = *eff;
    target_ = -3;
    if (!helper_) CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_));
    Retarget(keys, pt, eff);
    if (helper_) { POINT p{pt.x, pt.y}; helper_->DragEnter(w->hwnd, d, &p, *eff); }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL pt, DWORD* eff) override {
    Use use(owner_);
    Retarget(keys, pt, eff);
    if (helper_) { POINT p{pt.x, pt.y}; helper_->DragOver(&p, *eff); }
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE DragLeave() override {
    Use use(owner_);
    if (inner_) inner_->DragLeave();
    Reset();
    if (helper_) helper_->DragLeave();
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Drop(IDataObject* d, DWORD keys, POINTL pt, DWORD* eff) override {
    Use use(owner_);
    Retarget(keys, pt, eff);
    if (helper_) { POINT p{pt.x, pt.y}; helper_->Drop(d, &p, *eff); }
    std::vector<std::wstring> files;
    if (inner_ && (*eff == DROPEFFECT_COPY || *eff == DROPEFFECT_MOVE) && !(keys & MK_RBUTTON) && IsDir(path_) &&
        !(files = FilesIn(d)).empty()) {
      inner_->DragLeave();
      CopyOrMove(files, path_, *eff == DROPEFFECT_MOVE);
    } else if (inner_ && *eff != DROPEFFECT_NONE) {
      *eff = allowed_;
      inner_->Drop(d, keys, pt, eff);
    } else {
      if (inner_) inner_->DragLeave();
      *eff = DROPEFFECT_NONE;
    }
    Reset();
    return S_OK;
  }

 private:
  Win* owner_;
  ComPtr<IDataObject> data_;
  ComPtr<IDropTarget> inner_;
  ComPtr<IDropTargetHelper> helper_;
  std::wstring path_;
  DWORD allowed_ = 0;
  int target_ = -3;
  void Reset() {
    inner_.Reset();
    data_.Reset();
    target_ = -3;
    if (w && w->dropRow != -2) { w->dropRow = -2; Paint(); }
  }
  void Retarget(DWORD keys, POINTL pt, DWORD* eff) {
    POINT p{pt.x, pt.y};
    ScreenToClient(w->hwnd, &p);
    const float x = p.x / w->scale, y = p.y / w->scale;
    Region h = HitAt(x, y);
    Tab& t = T();
    int target = -1;
    std::wstring path;
    if (h.kind == kRow && h.index < Count(t) && t.items[h.index].dir && !(w->ownDrag && t.sel[h.index])) {
      target = h.index;
      path = t.items[h.index].Path();
    } else if (h.kind == kSide && h.index < (int)w->side.size() && !w->side[h.index].header && !w->side[h.index].path.empty() &&
               w->side[h.index].path != L"::bin") {
      target = -100 - h.index;
      path = w->side[h.index].path;
    } else if (!t.results && !t.path.empty() && (h.kind == kRow || h.kind == kContent || h.kind == kScroll)) {
      target = -1;
      path = t.path;
    } else {
      target = -2;
    }
    if (target != target_) {
      if (inner_) inner_->DragLeave();
      inner_.Reset();
      target_ = target;
      path_ = path;
      if (!path.empty()) {
        if (target == -1) {
          if (ComPtr<IShellFolder> f = FolderOf(path)) f->CreateViewObject(w->hwnd, IID_PPV_ARGS(&inner_));
        } else {
          Items it;
          if (it.From({path})) inner_ = it.Get<IDropTarget>();
        }
      }
      if (inner_) {
        DWORD e = allowed_;
        if (FAILED(inner_->DragEnter(data_.Get(), keys, pt, &e))) { inner_.Reset(); e = DROPEFFECT_NONE; }
        *eff = e;
      } else {
        *eff = DROPEFFECT_NONE;
      }
      w->dropRow = target >= 0 || target <= -100 ? target : -2;
      Paint();
    } else if (inner_) {
      DWORD e = allowed_;
      inner_->DragOver(keys, pt, &e);
      *eff = e;
    } else {
      *eff = DROPEFFECT_NONE;
    }
  }
};

void MakeFonts() {
  IDWriteFactory* dw = w->dwrite.Get();
  auto make = [&](const wchar_t* family, DWRITE_FONT_WEIGHT wt, float size, ComPtr<IDWriteTextFormat>& out, bool center, bool wrap = false) {
    dw->CreateTextFormat(family, nullptr, wt, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &out);
    out->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_EMERGENCY_BREAK : DWRITE_WORD_WRAPPING_NO_WRAP);
    out->SetParagraphAlignment(wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    out->SetTextAlignment(center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    dw->CreateEllipsisTrimmingSign(out.Get(), &sign);
    out->SetTrimming(&trim, sign.Get());
  };
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 13, w->fText, false);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 13, w->fRight, false);
  w->fRight->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 12, w->fSmall, false);
  make(L"Segoe UI Variable Display", DWRITE_FONT_WEIGHT_SEMI_BOLD, 14, w->fHead, false);
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 15, w->fGlyph, true);
  make(L"Segoe Fluent Icons", DWRITE_FONT_WEIGHT_NORMAL, 11, w->fGlyphSmall, true);
  make(L"Segoe UI Variable Text", DWRITE_FONT_WEIGHT_NORMAL, 12, w->fCell, true, true);
}

void OnListed(Listing* L) {
  std::unique_ptr<Listing> own(L);
  for (auto& tp : w->tabs) {
    Tab& t = *tp;
    if (t.id != L->tab || t.gen != L->gen || t.results) continue;
    const bool keep = !t.keepSel.empty() && t.selectAfter.empty();
    std::vector<std::wstring> keepSel = t.keepSel;
    t.items = std::move(L->items);
    t.error = L->error;
    t.loading = false;
    t.sel.assign(t.items.size(), 0);
    t.focus = t.anchor = -1;
    if (L->sortCol != w->sortCol || L->sortDesc != w->sortDesc) SortItems(t);
    if (keep) {
      const std::unordered_set<std::wstring> was(keepSel.begin(), keepSel.end());
      for (size_t i = 0; i < t.items.size(); ++i)
        if (was.count(t.items[i].Path())) { t.sel[i] = 1; if (t.focus < 0) t.focus = t.anchor = (int)i; }
      if (t.focus < 0 && t.keepFocus >= 0 && !t.items.empty()) SelectOnly(t, std::min(t.keepFocus, Count(t) - 1));
    }
    if (!t.selectAfter.empty()) {
      for (size_t i = 0; i < t.items.size(); ++i)
        if (!_wcsicmp(t.items[i].Path().c_str(), t.selectAfter.c_str())) {
          SelectOnly(t, (int)i);
          if (&t == &T()) EnsureVisible(t, (int)i);
          if (t.renameAfter && &t == &T()) StartRename((int)i);
          break;
        }
      t.selectAfter.clear();
      t.renameAfter = false;
    }
    t.keepSel.clear();
    if (t.path.empty()) { w->drives = t.items; w->side.clear(); }
    if (&t == &T()) {
      Paint();
      wchar_t line[256];
      swprintf_s(line, L"%zu items: listed in %.1f ms, on screen %.1f ms after asking", t.items.size(), L->listed - L->asked, NowMs() - L->asked);
      PerfLog(line + std::wstring(L"  ") + t.path);
      MemMark(L"listed");
    }
  }
}

void OnIcons(Icons* I) {
  std::unique_ptr<Icons> own(I);
  for (auto& tp : w->tabs) {
    Tab& t = *tp;
    if (t.id != I->tab || t.gen != I->gen) continue;
    std::unordered_map<std::wstring, int> by;
    for (const auto& [path, icon] : I->icons) by.emplace(LastPart(path), icon);
    for (Entry& e : t.items) {
      auto it = by.find(e.name);
      if (it != by.end()) e.icon = it->second;
    }
    if (&t == &T()) { w->dirty = true; InvalidateRect(w->hwnd, nullptr, FALSE); }
  }
}

void OnFound(Found* F) {
  std::unique_ptr<Found> own(F);
  for (auto& tp : w->tabs) {
    Tab& t = *tp;
    if (t.id != F->tab || t.gen != F->gen) continue;
    t.items = std::move(F->items);
    t.sel.assign(t.items.size(), 0);
    t.focus = t.anchor = -1;
    t.results = true;
    t.searching = false;
    t.loading = false;
    t.scroll = 0;
    if (&t == &T()) Paint();
  }
}

LRESULT WinProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if (LRESULT r = 0; msg != WM_NCCALCSIZE && DwmDefWindowProc(hwnd, msg, wp, lp, &r)) return r;
  if (w->menu3) {
    LRESULT r = 0;
    if ((msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM || msg == WM_MENUCHAR) &&
        SUCCEEDED(w->menu3->HandleMenuMsg2(msg, wp, lp, &r)))
      return r;
  } else if (w->menu2 && (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM)) {
    if (SUCCEEDED(w->menu2->HandleMenuMsg(msg, wp, lp))) return msg == WM_INITMENUPOPUP ? 0 : TRUE;
  }
  switch (msg) {
    case WM_NCCALCSIZE:
      if (wp) {
        if (IsZoomed(hwnd)) {
          auto* p = (NCCALCSIZE_PARAMS*)lp;
          const UINT dpi = GetDpiForWindow(hwnd);
          const int f = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
          p->rgrc[0].left += f;
          p->rgrc[0].right -= f;
          p->rgrc[0].top += f;
          p->rgrc[0].bottom -= f;
        }
        return 0;
      }
      break;
    case WM_NCHITTEST: {
      POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(hwnd, &pt);
      RECT rc;
      GetClientRect(hwnd, &rc);
      const float x = pt.x / w->scale, y = pt.y / w->scale;
      if (!IsZoomed(hwnd)) {
        const int e = (int)(6 * w->scale);
        const bool l = pt.x < e, r = pt.x >= rc.right - e, t = pt.y < e, b = pt.y >= rc.bottom - e;
        if (t && l) return HTTOPLEFT;
        if (t && r) return HTTOPRIGHT;
        if (b && l) return HTBOTTOMLEFT;
        if (b && r) return HTBOTTOMRIGHT;
        if (l) return HTLEFT;
        if (r) return HTRIGHT;
        if (b) return HTBOTTOM;
        if (t) return HTTOP;
      }
      if (y < kTabsH) {
        Region h = HitAt(x, y);
        return h.kind == kNone ? HTCAPTION : HTCLIENT;
      }
      return HTCLIENT;
    }
    case WM_NCRBUTTONUP:
      if (wp == HTCAPTION) {
        HMENU sys = GetSystemMenu(hwnd, FALSE);
        const int cmd = TrackPopupMenuEx(sys, TPM_RETURNCMD, GET_X_LPARAM(lp), GET_Y_LPARAM(lp), hwnd, nullptr);
        if (cmd) PostMessageW(hwnd, WM_SYSCOMMAND, cmd, 0);
        return 0;
      }
      break;
    case WM_GETMINMAXINFO: {
      auto* mm = (MINMAXINFO*)lp;
      const float s = GetDpiForWindow(hwnd) / 96.f;
      mm->ptMinTrackSize = {(LONG)(560 * s), (LONG)(380 * s)};
      return 0;
    }
    case WM_SIZE:
      Paint();
      return 0;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC hdc = BeginPaint(hwnd, &ps);
      RECT rc;
      GetClientRect(hwnd, &rc);
      if ((!w->dirty && w->pixels && rc.right == w->pw && rc.bottom == w->ph) || Render()) Present(hdc);
      EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_DPICHANGED: {
      w->scale = HIWORD(wp) / 96.f;
      const RECT* r = (const RECT*)lp;
      SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      Paint();
      return 0;
    }
    case WM_ACTIVATE:
      Paint();
      break;
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(hwnd, &pt);
        Region h = HitAt(pt.x / w->scale, pt.y / w->scale);
        const bool text = h.kind == kSearchBox || (h.kind == kPathBox && w->focus == kFocusPath) ||
                          (h.kind == kRow && w->focus == kFocusRename && h.index == w->renameIndex);
        SetCursor(LoadCursorW(nullptr, text ? IDC_IBEAM : IDC_ARROW));
        return TRUE;
      }
      break;
    case WM_MOUSEMOVE: {
      OnMove(GET_X_LPARAM(lp) / w->scale, GET_Y_LPARAM(lp) / w->scale, (wp & MK_LBUTTON) != 0);
      TRACKMOUSEEVENT tme{sizeof tme, TME_LEAVE, hwnd, 0};
      TrackMouseEvent(&tme);
      return 0;
    }
    case WM_MOUSELEAVE:
      if (w->hover.kind != kNone && GetCapture() != hwnd) {
        w->hover = {kNone, -1, {}};
        Paint();
      }
      return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
      SetFocus(hwnd);
      OnDown(GET_X_LPARAM(lp) / w->scale, GET_Y_LPARAM(lp) / w->scale, msg == WM_LBUTTONDBLCLK);
      return 0;
    case WM_LBUTTONUP:
      OnUp(GET_X_LPARAM(lp) / w->scale, GET_Y_LPARAM(lp) / w->scale);
      return 0;
    case WM_CAPTURECHANGED:
      if ((HWND)lp != hwnd && w->banding) { w->banding = false; Paint(); }
      return 0;
    case WM_RBUTTONUP: {
      const float x = GET_X_LPARAM(lp) / w->scale, y = GET_Y_LPARAM(lp) / w->scale;
      POINT sp{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ClientToScreen(hwnd, &sp);
      Region h = HitAt(x, y);
      Tab& t = T();
      if (w->focus == kFocusRename) EndRename(true);
      if (h.kind == kRow) {
        if (!t.sel[h.index]) SelectOnly(t, h.index);
        w->focus = kFocusList;
        Paint();
        ShowMenu(sp, false);
      } else if (h.kind == kContent || h.kind == kScroll) {
        std::fill(t.sel.begin(), t.sel.end(), (char)0);
        w->focus = kFocusList;
        Paint();
        ShowMenu(sp, true);
      } else if (h.kind == kSide) {
        SideMenu(h.index, sp);
      } else if (h.kind == kTab) {
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, 1, L"New tab");
        AppendMenuW(m, MF_STRING, 2, L"Close tab");
        AppendMenuW(m, MF_STRING | (w->tabs.size() > 1 ? 0 : MF_GRAYED), 3, L"Close other tabs");
        AppendMenuW(m, MF_STRING | (w->tabs.size() > 1 ? 0 : MF_GRAYED), 4, L"Move to new window");
        const int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, sp.x, sp.y, hwnd, nullptr);
        DestroyMenu(m);
        if (cmd == 1) NewTab(L"");
        else if (cmd == 4) TabOut(h.index, nullptr);
        else if (cmd == 2) CloseTab(h.index);
        else if (cmd == 3) {
          auto keep = std::move(w->tabs[h.index]);
          w->tabs.clear();
          w->tabs.push_back(std::move(keep));
          SwitchTab(0);
        }
      }
      return 0;
    }
    case WM_MBUTTONUP: {
      Region h = HitAt(GET_X_LPARAM(lp) / w->scale, GET_Y_LPARAM(lp) / w->scale);
      if (h.kind == kTab || h.kind == kTabClose) CloseTab(h.index);
      else if (h.kind == kRow && T().items[h.index].dir) Open(h.index, true);
      else if (h.kind == kSide) OpenSide(h.index, true);
      return 0;
    }
    case WM_XBUTTONUP:
      if (GET_XBUTTON_WPARAM(wp) == XBUTTON1) GoBack(T());
      else GoForward(T());
      return TRUE;
    case WM_MOUSEWHEEL: {
      Tab& t = T();
      const float rows = Gridded(t) ? kCellH : kRowH * 3;
      t.scroll -= GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA * rows;
      ClampScroll(t);
      w->hover = {kNone, -1, {}};
      Paint();
      return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
      const bool alt = msg == WM_SYSKEYDOWN || GetKeyState(VK_MENU) < 0;
      if (msg == WM_SYSKEYDOWN && wp == VK_F4) break;
      if (alt && wp != VK_LEFT && wp != VK_RIGHT && wp != VK_UP && wp != 'D' && wp != VK_RETURN) break;
      OnKey(wp, alt);
      return 0;
    }
    case WM_SYSCHAR:
      if (wp == L'd' || wp == L'D' || wp == L'\r') return 0;
      break;
    case WM_CHAR:
      OnChar((wchar_t)wp);
      return 0;
    case WM_TIMER:
      if (wp == kTimerRelease) {
        KillTimer(hwnd, kTimerRelease);
        if (GetCapture() != hwnd) {
          DropBitmap(true);
          SetProcessWorkingSetSizeEx(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1, 0);
          MemMark(L"still");
        }
      }
      else if (wp == kTimerSearch) Search();
      else if (wp == kTimerChange) {
        KillTimer(hwnd, kTimerChange);
        w->changePending = false;
        if (!T().results) Relist(T());
      }
      return 0;
    case WM_F_LISTED:
      OnListed((Listing*)lp);
      return 0;
    case WM_F_FOUND:
      OnFound((Found*)lp);
      return 0;
    case WM_F_ICONS:
      OnIcons((Icons*)lp);
      return 0;
    case WM_F_THUMB:
      OnThumb((ThumbDone*)lp);
      return 0;
    case WM_F_CHANGED:
      if ((uint32_t)wp == w->watchToken && !w->changePending) {
        w->changePending = true;
        SetTimer(hwnd, kTimerChange, 250, nullptr);
      }
      return 0;
    case WM_DEVICECHANGE:
      if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) {
        for (auto& t : w->tabs) if (t->path.empty() && !t->results) List(*t);
        std::thread([hwnd] {
          CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
          auto* d = new std::vector<Entry>(ListDrives());
          CoUninitialize();
          if (!PostMessageW(hwnd, WM_F_DRIVES, 0, (LPARAM)d)) delete d;
        }).detach();
      }
      break;
    case WM_F_DRIVES: {
      std::unique_ptr<std::vector<Entry>> d((std::vector<Entry>*)lp);
      w->drives = std::move(*d);
      w->side.clear();
      Paint();
      return 0;
    }
    case WM_F_DONE: {
      std::unique_ptr<Done> d((Done*)lp);
      if (d) {
        Tab& t = T();
        const Step::Kind kind = d->step.kind;
        if (d->clipSeq && d->clipSeq == GetClipboardSequenceNumber() && OpenClipboard(hwnd)) {
          EmptyClipboard();
          CloseClipboard();
        }
        if (!t.results && !t.path.empty() && !d->step.to.empty() && (kind != Step::kRecycled) &&
            !_wcsicmp(Parent(d->step.to[0]).c_str(), t.path.c_str())) {
          t.selectAfter = d->step.to[0];
          Relist(t);
        }
        Remember(std::move(d->step), d->dir);
      }
      if (g_running == 0)
        for (size_t i = 0; i < g_wins.size(); ++i)
          if (g_wins[i]->closing && !g_wins[i]->dead) DestroyWindow(g_wins[i]->hwnd);
      return 0;
    }
    case WM_COPYDATA: {
      auto* cd = (COPYDATASTRUCT*)lp;
      if (cd->dwData != kCopyOpen || cd->cbData % sizeof(wchar_t) || cd->cbData > 65536) return FALSE;
      std::wstring p((const wchar_t*)cd->lpData, cd->cbData / sizeof(wchar_t));
      while (!p.empty() && !p.back()) p.pop_back();
      NewTab(p);
      if (w->closing) { w->closing = false; ShowWindow(hwnd, SW_SHOW); }
      if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
      SetForegroundWindow(hwnd);
      return TRUE;
    }
    case WM_SETTINGCHANGE:
      if (lp && !wcscmp((const wchar_t*)lp, L"ShellState")) {
        SHELLSTATEW ss{};
        SHGetSetSettings(&ss, SSF_SHOWALLOBJECTS | SSF_SHOWEXTENSIONS | SSF_SHOWSUPERHIDDEN, FALSE);
        g_shared.showAll = ss.fShowAllObjects;
        g_shared.showExt = ss.fShowExtensions;
        g_shared.showSuper = ss.fShowSuperHidden;
        for (auto& t : w->tabs) if (!t->results) Relist(*t);
      }
      break;
    case WM_CLOSE:
      SaveState();
      if (g_running > 0) {
        w->closing = true;
        ShowWindow(hwnd, SW_HIDE);
        return 0;
      }
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      WatchStop();
      RevokeDragDrop(hwnd);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  Win* mine = (Win*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
  if (msg == WM_NCCREATE && !mine) {
    mine = (Win*)((CREATESTRUCTW*)lp)->lpCreateParams;
    mine->hwnd = hwnd;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)mine);
  }
  if (!mine) return DefWindowProcW(hwnd, msg, wp, lp);
  Use use(mine);
  const LRESULT r = WinProc(hwnd, msg, wp, lp);
  if (msg == WM_NCDESTROY) {
    mine->dead = true;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
  }
  return r;
}

bool Sweep() {
  for (size_t i = g_wins.size(); i-- > 0;) {
    Win* x = g_wins[i].get();
    if (!x->dead) continue;
    {
      Use use(x);
      DropBitmap(true);
    }
    if (w == x) w = nullptr;
    delete x->drop;
    g_wins.erase(g_wins.begin() + i);
  }
  if (!w && !g_wins.empty()) w = g_wins.front().get();
  return !g_wins.empty();
}

Win* OpenWindow(const std::wstring& path, const Win* from, const POINT* at, std::unique_ptr<Tab> tab) {
  g_wins.push_back(std::make_unique<Win>());
  Win* x = g_wins.back().get();
  Use use(x);
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)w->dwrite.GetAddressOf())) ||
      FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&w->wic)))) {
    g_wins.pop_back();
    w = nullptr;
    return nullptr;
  }
  MemMark(L"drawing");
  MakeFonts();
  MemMark(L"fonts");
  SHGetImageList(SHIL_LARGE, IID_PPV_ARGS(&w->ilSmall));
  SHGetImageList(SHIL_EXTRALARGE, IID_PPV_ARGS(&w->ilBig));
  MemMark(L"icon lists");
  RECT r{};
  bool maximized = false;
  if (from) {
    w->grid = from->grid;
    w->sortCol = from->sortCol;
    w->sortDesc = from->sortDesc;
    w->drives = from->drives;
    WINDOWPLACEMENT wp{sizeof wp};
    GetWindowPlacement(from->hwnd, &wp);
    r = wp.rcNormalPosition;
    const int step = (int)std::lround(32 * from->scale);
    if (at) OffsetRect(&r, at->x - (int)std::lround(120 * from->scale) - r.left, at->y - (int)std::lround(18 * from->scale) - r.top);
    else OffsetRect(&r, step, step);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& wa = mi.rcWork;
    OffsetRect(&r, std::min(0L, wa.right - r.right), std::min(0L, wa.bottom - r.bottom));
    OffsetRect(&r, std::max(0L, wa.left - r.left), std::max(0L, wa.top - r.top));
  } else {
    LoadState();
    w->drives = ListDrives();
    POINT cur;
    GetCursorPos(&cur);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY), &mi);
    const float s = GetDpiForSystem() / 96.f;
    r = g_saved;
    maximized = g_savedMax;
    if (r.right - r.left < 200 || !MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) {
      const RECT& wa = mi.rcWork;
      const int cw = std::min<int>((int)(1180 * s), wa.right - wa.left - 80), ch = std::min<int>((int)(760 * s), wa.bottom - wa.top - 80);
      r = {wa.left + (wa.right - wa.left - cw) / 2, wa.top + (wa.bottom - wa.top - ch) / 2, 0, 0};
      r.right = r.left + cw;
      r.bottom = r.top + ch;
    }
  }
  CreateWindowExW(WS_EX_APPWINDOW, kClass, L"Umbra Files", WS_OVERLAPPEDWINDOW, r.left, r.top, r.right - r.left, r.bottom - r.top,
                  nullptr, nullptr, GetModuleHandleW(nullptr), x);
  if (!w->hwnd) {
    g_wins.pop_back();
    w = nullptr;
    return nullptr;
  }
  w->scale = GetDpiForWindow(w->hwnd) / 96.f;
  MemMark(L"window");
  ApplyBackdrop(w->hwnd, true);
  SetWindowPos(w->hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
  w->drop = new DropTarget(x);
  RegisterDragDrop(w->hwnd, w->drop);
  const bool moved = tab != nullptr;
  if (moved) w->tabs.push_back(std::move(tab));
  else NewTab(path);
  ShowWindow(w->hwnd, maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
  SetForegroundWindow(w->hwnd);
  if (moved) SwitchTab(0);
  else Paint();
  return x;
}

std::wstring ArgPath(const wchar_t* cmd) {
  const wchar_t* a = wcsstr(cmd, L"--files");
  if (!a) return {};
  a += 7;
  while (*a == L' ') ++a;
  std::wstring p = a;
  if (!p.empty() && p[0] == L'"') {
    size_t e = p.find(L'"', 1);
    p = p.substr(1, e == std::wstring::npos ? std::wstring::npos : e - 1);
  }
  return Normalize(p);
}

}

int FilesMain(const wchar_t* cmd) {
  const std::wstring start = ArgPath(cmd);
  HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\UmbraFiles");
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    for (int i = 0; i < 50; ++i) {
      if (HWND other = FindWindowW(kClass, nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(other, &pid);
        AllowSetForegroundWindow(pid);
        COPYDATASTRUCT cd{kCopyOpen, (DWORD)((start.size() + 1) * sizeof(wchar_t)), (void*)start.c_str()};
        DWORD_PTR r = 0;
        SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 3000, &r);
        break;
      }
      Sleep(100);
    }
    if (single) CloseHandle(single);
    return 0;
  }
  OleInitialize(nullptr);
  wchar_t perf[8];
  g_perf = GetEnvironmentVariableW(L"UMBRA_FILES_PERF", perf, 8) > 0;
  MemMark(L"start");
  if (HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
    if (auto mode = (int(WINAPI*)(int))GetProcAddress(ux, MAKEINTRESOURCEA(135))) mode(2);
    if (auto flush = (void(WINAPI*)())GetProcAddress(ux, MAKEINTRESOURCEA(136))) flush();
  }
  SetCurrentProcessExplicitAppUserModelID(kFilesAumid);
  g_theme = LoadTheme();
  {
    SHELLSTATEW ss{};
    SHGetSetSettings(&ss, SSF_SHOWALLOBJECTS | SSF_SHOWEXTENSIONS | SSF_SHOWSUPERHIDDEN, FALSE);
    g_shared.showAll = ss.fShowAllObjects;
    g_shared.showExt = ss.fShowExtensions;
    g_shared.showSuper = ss.fShowSuperHidden;
  }
  HINSTANCE inst = GetModuleHandleW(nullptr);
  WNDCLASSEXW wc{sizeof wc};
  wc.style = CS_DBLCLKS;
  wc.lpfnWndProc = Proc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(kIconFiles), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
  wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(kIconFiles), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
  wc.lpszClassName = kClass;
  RegisterClassExW(&wc);
  MemMark(L"class");
  if (auto init = (BOOL(WINAPI*)(BOOL))GetProcAddress(GetModuleHandleW(L"shell32.dll"), MAKEINTRESOURCEA(660))) init(TRUE);
  g_askEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  std::thread(SearchWorker).detach();
  if (!OpenWindow(start)) return 1;
  MemMark(L"first paint");
  MSG m;
  while (Sweep() && GetMessageW(&m, nullptr, 0, 0) > 0) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
  if (single) CloseHandle(single);
  ExitProcess(0);
}

void FilesOpen(const std::wstring& path) {
  if (!g_filesApp) {
    if (path.empty()) ShellExecuteW(nullptr, nullptr, L"explorer.exe", nullptr, nullptr, SW_SHOWNORMAL);
    else if (IsDir(path)) ShellExecuteW(nullptr, nullptr, path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    else if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path.c_str())) {
      SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
      ILFree(pidl);
    }
    return;
  }
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --files";
  if (!path.empty()) cmd += L" \"" + path + L"\"";
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  AllowSetForegroundWindow(ASFW_ANY);
  if (CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
}
