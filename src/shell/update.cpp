#include "shell.h"
#include "version.h"
#include <winhttp.h>
#include <wtsapi32.h>
extern "C" {
#include "../../deps/monocypher/monocypher.h"
}
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "wtsapi32.lib")

namespace {

constexpr char kKey[] = "69f45ccc00940e82dd99e1e156c824b802dd6c9dc6794b7a370b94fa6d53d2ec";
constexpr wchar_t kReleases[] = L"/YoItSoul/Sub-Umbra-Shell/releases/";
constexpr wchar_t kUpdateFile[] = L"umbra-shell-update.txt";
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

bool Unhex(const std::string& s, uint8_t* out, size_t n) {
  if (s.size() != n * 2) return false;
  for (size_t i = 0; i < n; i++) {
    auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    int hi = v(s[i * 2]), lo = v(s[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = (uint8_t)(hi * 16 + lo);
  }
  return true;
}

std::string Hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; i++) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
  return s;
}

int VerCmp(const std::string& a, const std::string& b) {
  int x[3] = {}, y[3] = {};
  sscanf_s(a.c_str(), "%d.%d.%d", &x[0], &x[1], &x[2]);
  sscanf_s(b.c_str(), "%d.%d.%d", &y[0], &y[1], &y[2]);
  for (int i = 0; i < 3; i++)
    if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
  return 0;
}

struct Info {
  std::string version, b2;
  size_t size = 0;
};

std::string Body(const Info& u) {
  return "umbra-update 1\nversion " + u.version + "\nsize " + std::to_string(u.size) + "\nblake2b " + u.b2 + "\n";
}

bool Parse(const std::string& file, Info& u) {
  uint8_t pk[32], sig[64];
  if (!Unhex(kKey, pk, 32) || file.size() > 4096) return false;
  const size_t s = file.rfind("sig ");
  if (s == std::string::npos || file.size() < s + 4 + 128 || !Unhex(file.substr(s + 4, 128), sig, 64)) return false;
  const std::string body = file.substr(0, s);
  if (crypto_eddsa_check(sig, pk, (const uint8_t*)body.data(), body.size())) return false;
  char ver[32] = {}, b2[129] = {};
  unsigned long long size = 0;
  if (sscanf_s(body.c_str(), "umbra-update 1\nversion %31[0-9.]\nsize %llu\nblake2b %128[0-9a-f]\n", ver, (unsigned)sizeof ver, &size,
               b2, (unsigned)sizeof b2) != 3)
    return false;
  u.version = ver;
  u.size = (size_t)size;
  u.b2 = b2;
  return u.b2.size() == 128 && u.size > 4096 && u.size < (64u << 20) && Body(u) == body;
}

bool Matches(const std::string& exe, const Info& u) {
  if (exe.size() != u.size || exe.size() < 2 || exe[0] != 'M' || exe[1] != 'Z') return false;
  uint8_t h[64];
  crypto_blake2b(h, 64, (const uint8_t*)exe.data(), exe.size());
  return Hex(h, 64) == u.b2;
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

bool ReadAll(const std::wstring& path, std::string& out) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER size{};
  bool ok = GetFileSizeEx(f, &size) && size.QuadPart < (64 << 20);
  if (ok) {
    out.resize((size_t)size.QuadPart);
    DWORD got = 0;
    ok = ReadFile(f, out.data(), (DWORD)out.size(), &got, nullptr) && got == out.size();
  }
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
  std::string check;
  std::wstring version;
  if (!WriteAll(fresh, exe) || !ReadAll(fresh, check) || !Matches(check, u) || !Names(fresh, kProduct, &version) || version != Wide(u.version)) {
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
  if (!Parse(file, u)) return Say(L"The update's signature didn't check out, so it was ignored.");
  if (VerCmp(u.version, SHELL_VERSION_STR) <= 0) return Say(L"Up to date");
  Say(L"Downloading " + Wide(u.version) + L"\u2026");
  if (!Get(std::wstring(kReleases) + L"download/v" + Wide(u.version) + L"/" + kDownload, exe, 64u << 20)) return Say(L"The download didn't finish. It tries again later.");
  if (!Matches(exe, u)) return Say(L"The download didn't match its signature, so it was thrown away.");
  if (!PutInPlace(exe, u)) return Say(L"The update couldn't be put in place. It tries again later.");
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
  ShellQuit();
}

void UpdateIndexDone() { indexStale = false; }
