#include "shell.h"

#include <tlhelp32.h>

std::atomic<bool> g_systemKeys{false}, g_noExplorer{false}, g_restarting{false};

namespace {

constexpr UINT kExitExplorer = WM_USER + 436;
constexpr ULONGLONG kSettleMs = 3 * 60 * 1000;

struct Desktop {
  std::vector<HWND> hidden;
} d;

bool withoutExplorer = false;
UINT_PTR exitTimer = 0;

bool FolderWindowsOpen(DWORD pid) {
  struct Ask {
    DWORD pid;
    bool found;
  } ask{pid, false};
  EnumWindows(
      [](HWND h, LPARAM lp) -> BOOL {
        auto* a = (Ask*)lp;
        wchar_t cls[32] = {};
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == a->pid && IsWindowVisible(h) && GetClassNameW(h, cls, 32) && !wcscmp(cls, L"CabinetWClass")) a->found = true;
        return !a->found;
      },
      (LPARAM)&ask);
  return ask.found;
}

ULONGLONG ProcessAgeMs(DWORD pid) {
  HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!p) return 0;
  FILETIME made, ended, kernel, user, now;
  ULONGLONG age = 0;
  if (GetProcessTimes(p, &made, &ended, &kernel, &user)) {
    GetSystemTimeAsFileTime(&now);
    const ULONGLONG a = ((ULONGLONG)made.dwHighDateTime << 32) | made.dwLowDateTime, b = ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime;
    age = b > a ? (b - a) / 10000 : 0;
  }
  CloseHandle(p);
  return age;
}

void CALLBACK ExplorerCheck(HWND, UINT, UINT_PTR id, DWORD) {
  KillTimer(nullptr, id);
  exitTimer = 0;
  if (!withoutExplorer) return;
  HWND tray = ExplorerTray();
  if (!tray) return;
  DWORD pid = 0;
  GetWindowThreadProcessId(tray, &pid);
  const ULONGLONG age = ProcessAgeMs(pid);
  if (age < kSettleMs) return ExplorerMaybeExit((UINT)(kSettleMs - age) + 1000);
  if (FolderWindowsOpen(pid)) return;
  PostMessageW(tray, kExitExplorer, 0, 0);
}

}

void ExplorerMaybeExit(UINT afterMs) {
  if (!withoutExplorer || g_noExplorer) return;
  if (exitTimer) KillTimer(nullptr, exitTimer);
  exitTimer = SetTimer(nullptr, 0, afterMs, ExplorerCheck);
}

bool ExplorerRunning() {
  DWORD session = 0;
  ProcessIdToSessionId(GetCurrentProcessId(), &session);
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return true;
  PROCESSENTRY32W pe{sizeof pe};
  bool found = false;
  for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe)) {
    DWORD s = 0;
    found = !_wcsicmp(pe.szExeFile, L"explorer.exe") && ProcessIdToSessionId(pe.th32ProcessID, &s) && s == session;
  }
  CloseHandle(snap);
  return found;
}

void ExplorerStart() {
  if (ExplorerTray()) return;
  wchar_t path[MAX_PATH];
  GetWindowsDirectoryW(path, MAX_PATH);
  wcscat_s(path, L"\\explorer.exe");
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (CreateProcessW(path, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
}

void ForceForeground(HWND h) {
  HWND fg = GetForegroundWindow();
  const DWORD me = GetCurrentThreadId(), them = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
  const bool attached = them && them != me && AttachThreadInput(me, them, TRUE);
  SetForegroundWindow(h);
  BringWindowToTop(h);
  if (attached) AttachThreadInput(me, them, FALSE);
}

void ShowRunDialog() {
  using RunFileDlg = void(WINAPI*)(HWND, HICON, LPCWSTR, LPCWSTR, LPCWSTR, UINT);
  if (auto run = (RunFileDlg)GetProcAddress(GetModuleHandleW(L"shell32.dll"), MAKEINTRESOURCEA(61))) run(nullptr, nullptr, nullptr, nullptr, nullptr, 0);
}

void ShowDesktop() {
  std::vector<HWND> back;
  for (HWND h : d.hidden)
    if (IsWindow(h) && IsIconic(h)) back.push_back(h);
  d.hidden.clear();
  bool anyOpen = false;
  for (HWND h : BarSwitchList())
    if (!IsIconic(h)) anyOpen = true;
  if (!anyOpen && !back.empty()) {
    for (auto it = back.rbegin(); it != back.rend(); ++it) ShowWindowAsync(*it, SW_SHOWNOACTIVATE);
    ForceForeground(back.front());
    return;
  }
  for (HWND h : BarSwitchList()) {
    if (IsIconic(h)) continue;
    d.hidden.push_back(h);
    ShowWindowAsync(h, SW_SHOWMINNOACTIVE);
  }
}

std::atomic<bool> g_filesApp{false};

void SystemSync(const ShellSettings& s) {
  g_systemKeys = s.systemPopups || g_noExplorer;
  g_filesApp = s.filesApp;
  const bool was = withoutExplorer;
  withoutExplorer = s.withoutExplorer;
  if (withoutExplorer && !was) ExplorerMaybeExit(2000);
  if (!withoutExplorer && was && g_noExplorer) ExplorerStart();
}

bool SystemOwnsWinKey(DWORD vk, bool shift) {
  if (g_systemKeys && !shift && (vk == 'A' || vk == 'X')) return true;
  if (g_filesApp && !shift && vk == 'E') return true;
  if (!g_noExplorer) return false;
  if (shift) return vk == 'S';
  return vk == 'D' || vk == 'E' || vk == 'R' || vk == 'I' || vk == 'M' || vk == 'P' || vk == 'U' || vk == 'K' || vk == VK_PAUSE;
}

void SystemWinKey(DWORD vk, bool shift) {
  auto open = [](const wchar_t* what) { ShellExecuteW(nullptr, nullptr, what, nullptr, nullptr, SW_SHOWNORMAL); };
  if (shift) {
    if (vk == 'S') open(L"ms-screenclip:");
    return;
  }
  switch (vk) {
    case 'A': ModulesQuickPanel(); break;
    case 'X': BarWinXMenu(); break;
    case 'D':
    case 'M': ShowDesktop(); break;
    case 'E': FilesOpen(L""); break;
    case 'R': ShowRunDialog(); break;
    case 'I': open(L"ms-settings:"); break;
    case 'P': open(L"DisplaySwitch.exe"); break;
    case 'U': open(L"ms-settings:easeofaccess"); break;
    case 'K': open(L"ms-settings-connectabledevices:devicediscovery"); break;
    case VK_PAUSE: open(L"ms-settings:about"); break;
  }
}
