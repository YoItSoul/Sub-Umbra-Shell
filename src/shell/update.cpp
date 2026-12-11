#include "shell.h"
#include "version.h"
#include <winhttp.h>
#include <wtsapi32.h>
#include "signer.h"
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "wtsapi32.lib")

namespace {

constexpr wchar_t kReleases[] = L"/YoItSoul/Sub-Umbra-Shell/releases/";
constexpr wchar_t kUpdateFile[] = L"update.txt";
constexpr wchar_t kDownload[] = L"Sub-Umbra-Shell.exe";
constexpr wchar_t kProduct[] = L"Sub Umbra Shell";
constexpr DWORD kFirstCheckMs = 2 * 60 * 1000;
constexpr ULONGLONG kEveryMs = 6ull * 3600 * 1000;

std::wstring self;
std::mutex mu;
std::wstring ready;
std::wstring note;
bool indexStale = false;
HANDLE wake = nullptr;
std::atomic<bool> asked{false};
std::atomic<ULONGLONG> lastCheck{0};

int VerCmp(const std::string& a, const std::string& b) {
  int x[3] = {}, y[3] = {};
  sscanf_s(a.c_str(), "%d.%d.%d", &x[0], &x[1], &x[2]);
  sscanf_s(b.c_str(), "%d.%d.%d", &y[0], &y[1], &y[2]);
  for (int i = 0; i < 3; i++)
    if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}

struct Info {
  std::string version;
  size_t size = 0;
};

bool Parse(const std::string& file, Info& u) {
  if (file.size() > 256) return false;
  char ver[32] = {};
  unsigned long long size = 0;
  if (sscanf_s(file.c_str(), "umbra-update 2\nversion %31[0-9.]\nsize %llu\n", ver, (unsigned)sizeof ver, &size) != 2) return false;
  u.version = ver;
  u.size = (size_t)size;
  return u.size > 4096 && u.size < (64u << 20) && file == "umbra-update 2\nversion " + u.version + "\nsize " + std::to_string(u.size) + "\n";
}

std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }
std::string Narrow(const std::wstring& s) {
  std::string o;
  for (wchar_t c : s) o += (char)(c < 128 ? c : '?');
  return o;
}

bool Names(const std::wstring& file, const wchar_t* product, std::wstring* version) {
  DWORD unused = 0, n = GetFileVersionInfoSizeW(file.c_str(), &unused);
  if (!n) return false;
  std::vector<BYTE> b(n);
  if (!GetFileVersionInfoW(file.c_str(), 0, n, b.data())) return false;
  wchar_t* v = nullptr;
  UINT len = 0;
  if (product && !(VerQueryValueW(b.data(), L"\\StringFileInfo\\040904b0\\ProductName", (void**)&v, &len) && v && wcscmp(v, product) == 0))
    return false;
  if (!VerQueryValueW(b.data(), L"\\StringFileInfo\\040904b0\\FileVersion", (void**)&v, &len) || !v) return false;
  *version = v;
  return true;
}

bool Get(const std::wstring& path, std::string& out, size_t max) {
  out.clear();
  HINTERNET s = WinHttpOpen(L"SubUmbraShell/" SHELL_VERSION_WSTR, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
  if (!s) return false;
  WinHttpSetTimeouts(s, 10000, 10000, 15000, 30000);
  HINTERNET c = WinHttpConnect(s, L"github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
  HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path.c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr;
  bool ok = r && WinHttpSendRequest(r, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr);
  DWORD code = 0, n = sizeof code;
  ok = ok && WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &n, nullptr) && code == 200;
  while (ok) {
    DWORD avail = 0, got = 0;
    if (!WinHttpQueryDataAvailable(r, &avail)) ok = false;
    else if (!avail) break;
    else if (out.size() + avail > max) ok = false;
    else {
      const size_t at = out.size();
      out.resize(at + avail);
      ok = WinHttpReadData(r, &out[at], avail, &got) != FALSE;
      out.resize(at + got);
    }
  }
  if (r) WinHttpCloseHandle(r);
  if (c) WinHttpCloseHandle(c);
  WinHttpCloseHandle(s);
  return ok;
}

bool WriteAll(const std::wstring& path, const std::string& data) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD w = 0;
  const bool ok = WriteFile(f, data.data(), (DWORD)data.size(), &w, nullptr) && w == data.size();
  CloseHandle(f);
  return ok;
}

std::wstring Folder() { return self.substr(0, self.find_last_of(L'\\')); }
std::wstring OldFile() { return Folder() + L"\\umbra-shell.old.exe"; }

void Say(const std::wstring& text) {
  {
    std::lock_guard<std::mutex> lock(mu);
    note = text;
  }
  PostMessageW(ShellWindow(), WM_APP_UPDATE, 0, 0);
}

bool PutInPlace(const std::string& exe, const Info& u) {
  const std::wstring fresh = self + L".new", old = OldFile();
  if (!WriteAll(fresh, exe) || !signer::Release(fresh.c_str(), kProduct, Wide(u.version), true)) {
    DeleteFileW(fresh.c_str());
    return false;
  }
  DeleteFileW(old.c_str());
  if (!MoveFileExW(self.c_str(), old.c_str(), MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(fresh.c_str());
    return false;
  }
  if (!MoveFileExW(fresh.c_str(), self.c_str(), MOVEFILE_WRITE_THROUGH)) {
    MoveFileExW(old.c_str(), self.c_str(), MOVEFILE_WRITE_THROUGH);
    DeleteFileW(fresh.c_str());
    return false;
  }
  return true;
}

void Check() {
  lastCheck = GetTickCount64();
  {
    std::lock_guard<std::mutex> lock(mu);
    if (!ready.empty()) return;
  }
  std::string file, exe;
  Info u;
  if (!Get(std::wstring(kReleases) + L"latest/download/" + kUpdateFile, file, 4096)) return Say(L"Couldn't check for updates. It tries again later.");
  if (!Parse(file, u)) return Say(L"The update file didn't make sense, so it was ignored.");
  if (VerCmp(u.version, SHELL_VERSION_STR) <= 0) return Say(L"Up to date");
  Say(L"Downloading " + Wide(u.version) + L"\u2026");
  if (!Get(std::wstring(kReleases) + L"download/v" + Wide(u.version) + L"/" + kDownload, exe, 64u << 20)) return Say(L"The download didn't finish. It tries again later.");
  if (exe.size() != u.size || exe.compare(0, 2, "MZ") != 0) return Say(L"The download didn't finish. It tries again later.");
  if (!PutInPlace(exe, u)) return Say(L"The download didn't pass its signature check, or couldn't be put in place. It tries again later.");
  {
    std::lock_guard<std::mutex> lock(mu);
    ready = Wide(u.version);
  }
  Say(L"Version " + Wide(u.version) + L" is ready. It starts when you lock your PC.");
}

void Worker() {
  DWORD wait = kFirstCheckMs;
  for (;;) {
    WaitForSingleObject(wake, wait);
    wait = (DWORD)kEveryMs;
    if (asked.exchange(false) || LoadShellSettings().autoUpdate) Check();
  }
}

}

void UpdateStart() {
  wchar_t p[2048];
  self.assign(p, GetModuleFileNameW(nullptr, p, ARRAYSIZE(p)));
  DeleteFileW(OldFile().c_str());
  std::wstring installed;
  indexStale = Names(InstalledIndexPath(), nullptr, &installed) && VerCmp(Narrow(installed), INDEX_VERSION_STR) < 0;
  if (CompareStringOrdinal(self.c_str(), -1, InstalledShellPath().c_str(), -1, TRUE) != CSTR_EQUAL) return;
  WTSRegisterSessionNotification(ShellWindow(), NOTIFY_FOR_THIS_SESSION);
  wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  std::thread(Worker).detach();
}

void UpdateCheckNow() {
  if (!wake) return;
  {
    std::lock_guard<std::mutex> lock(mu);
    note = L"Checking\u2026";
  }
  asked = true;
  SetEvent(wake);
}

void UpdateSession(WPARAM change) {
  if (change == WTS_SESSION_LOCK && !UpdateReady().empty() && LoadShellSettings().autoUpdate) UpdateRestart();
  if (change == WTS_SESSION_UNLOCK && wake && GetTickCount64() - lastCheck > kEveryMs) SetEvent(wake);
}

std::wstring UpdateReady() {
  std::lock_guard<std::mutex> lock(mu);
  return ready;
}

std::wstring UpdateNote() {
  std::lock_guard<std::mutex> lock(mu);
  return note;
}

bool UpdateIndexStale() { return indexStale; }

void UpdateRestart() {
  std::wstring cmd = L"\"" + self + L"\" --after " + std::to_wstring(GetCurrentProcessId());
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  if (!CreateProcessW(self.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  g_restarting = true;
  ShellQuit();
}

void UpdateIndexDone() { indexStale = false; }
