#include "shell.h"
#include "version.h"
#include <commctrl.h>
#include <taskschd.h>
#define SECURITY_WIN32
#include <security.h>
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "secur32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

constexpr wchar_t kTitle[] = L"Sub Umbra Shell";
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr int kIndexResource = 2;

const std::wstring g_test = [] {
  wchar_t v[MAX_PATH] = {};
  return GetEnvironmentVariableW(L"UMBRA_SETUP_TEST", v, MAX_PATH) ? std::wstring(v) : std::wstring();
}();
const std::wstring g_appsKey = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\SubUmbraShell") + (g_test.empty() ? L"" : L"Test");
const std::wstring g_task = g_test.empty() ? L"Umbra Shell" : L"Umbra Shell Test";
const std::wstring g_service = g_test.empty() ? L"UmbraIndex" : L"UmbraIndexTest";
const wchar_t* kAppsKey = g_appsKey.c_str();
const wchar_t* kTask = g_task.c_str();
const wchar_t* kService = g_service.c_str();

void TestLog(const std::wstring& line) {
  WriteUtf8File(g_test + L"\\setup.log", ReadUtf8File(g_test + L"\\setup.log") + line + L"\n");
}

std::wstring SelfPath() {
  wchar_t p[2048];
  DWORD n = GetModuleFileNameW(nullptr, p, ARRAYSIZE(p));
  return std::wstring(p, n);
}

std::wstring Folder(REFKNOWNFOLDERID id) {
  PWSTR p = nullptr;
  std::wstring s;
  if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p))) s = p;
  CoTaskMemFree(p);
  return s;
}

std::wstring InstallDir() { return (g_test.empty() ? Folder(FOLDERID_UserProgramFiles) : g_test + L"\\Programs") + L"\\Umbra Shell"; }
std::wstring InstalledExe() { return InstallDir() + L"\\umbra-shell.exe"; }
std::wstring IndexDir() { return (g_test.empty() ? Folder(FOLDERID_ProgramFiles) : g_test + L"\\Program Files") + L"\\Umbra Shell"; }
std::wstring DataDir() { return (g_test.empty() ? Folder(FOLDERID_LocalAppData) : g_test + L"\\Data") + L"\\Umbra Shell"; }

bool SamePath(const std::wstring& a, const std::wstring& b) {
  return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool Ask(const wchar_t* question, const wchar_t* detail, const wchar_t* go) {
  if (!g_test.empty()) {
    TestLog(std::wstring(L"asked: ") + question + L" -> " + go);
    return true;
  }
  TASKDIALOG_BUTTON button{IDOK, go};
  TASKDIALOGCONFIG c{sizeof c};
  c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
  c.hInstance = GetModuleHandleW(nullptr);
  c.pszWindowTitle = kTitle;
  c.pszMainIcon = MAKEINTRESOURCEW(1);
  c.pszMainInstruction = question;
  c.pszContent = detail;
  c.cButtons = 1;
  c.pButtons = &button;
  c.dwCommonButtons = TDCBF_CANCEL_BUTTON;
  int pressed = IDCANCEL;
  if (FAILED(TaskDialogIndirect(&c, &pressed, nullptr, nullptr)))
    pressed = MessageBoxW(nullptr, (std::wstring(question) + L"\n\n" + detail).c_str(), kTitle, MB_OKCANCEL | MB_ICONQUESTION);
  return pressed == IDOK;
}

void Tell(const wchar_t* text, UINT icon = MB_ICONINFORMATION) {
  if (!g_test.empty()) TestLog(std::wstring(L"told: ") + text);
  else MessageBoxW(nullptr, text, kTitle, MB_OK | icon);
}

HWND FindRunning(const wchar_t* cls, DWORD* pid) {
  struct Look {
    const wchar_t* cls;
    std::wstring dir;
    HWND found = nullptr;
    DWORD pid = 0;
  } look{cls, g_test.empty() ? L"" : InstallDir() + L"\\"};
  EnumWindows([](HWND h, LPARAM l) -> BOOL {
    Look& k = *(Look*)l;
    wchar_t c[64] = {};
    if (!GetClassNameW(h, c, 64) || wcscmp(c, k.cls)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!k.dir.empty()) {
      wchar_t path[2048];
      DWORD n = ARRAYSIZE(path);
      HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
      const bool in = p && QueryFullProcessImageNameW(p, 0, path, &n) && !_wcsnicmp(path, k.dir.c_str(), k.dir.size());
      if (p) CloseHandle(p);
      if (!in) return TRUE;
    }
    k.found = h;
    k.pid = pid;
    return FALSE;
  }, (LPARAM)&look);
  *pid = look.pid;
  return look.found;
}

void StopRunning() {
  for (const wchar_t* cls : {L"UmbraLauncher", L"UmbraFiles"}) {
    for (int i = 0; i < 3; i++) {
      DWORD pid = 0;
      if (!FindRunning(cls, &pid)) break;
      HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid);
      EnumWindows([](HWND h, LPARAM l) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == (DWORD)l) {
          wchar_t c[64] = {};
          GetClassNameW(h, c, 64);
          if (!wcscmp(c, L"UmbraLauncher") || !wcscmp(c, L"UmbraFiles")) PostMessageW(h, WM_CLOSE, 0, 0);
        }
        return TRUE;
      }, (LPARAM)pid);
      if (p) {
        if (WaitForSingleObject(p, 8000) != WAIT_OBJECT_0) TerminateProcess(p, 1);
        CloseHandle(p);
      } else {
        Sleep(500);
      }
    }
  }
}

void SetString(const wchar_t* key, const wchar_t* name, const std::wstring& v) {
  RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}

void SetDword(const wchar_t* key, const wchar_t* name, DWORD v) {
  RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_DWORD, &v, sizeof v);
}

void ListInApps(const std::wstring& exe) {
  WIN32_FILE_ATTRIBUTE_DATA fa{};
  GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &fa);
  SetString(kAppsKey, L"DisplayName", kTitle);
  SetString(kAppsKey, L"DisplayVersion", L"" SHELL_VERSION_STR);
  SetString(kAppsKey, L"Publisher", L"Studio Black");
  SetString(kAppsKey, L"DisplayIcon", exe + L",0");
  SetString(kAppsKey, L"InstallLocation", InstallDir());
  SetString(kAppsKey, L"UninstallString", L"\"" + exe + L"\" --uninstall");
  SetString(kAppsKey, L"URLInfoAbout", L"https://github.com/YoItSoul/Sub-Umbra-Shell");
  SetDword(kAppsKey, L"EstimatedSize", fa.nFileSizeLow / 1024 * 2);
  SetDword(kAppsKey, L"NoModify", 1);
  SetDword(kAppsKey, L"NoRepair", 1);
}

std::wstring XmlEscape(const std::wstring& s) {
  std::wstring o;
  for (wchar_t c : s) o += c == L'&' ? L"&amp;" : c == L'<' ? L"&lt;" : c == L'>' ? L"&gt;" : std::wstring(1, c);
  return o;
}

ComPtr<ITaskFolder> TaskRoot() {
  ComPtr<ITaskService> ts;
  ComPtr<ITaskFolder> root;
  VARIANT none;
  VariantInit(&none);
  if (SUCCEEDED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ts))) &&
      SUCCEEDED(ts->Connect(none, none, none, none))) {
    BSTR path = SysAllocString(L"\\");
    ts->GetFolder(path, &root);
    SysFreeString(path);
  }
  return root;
}

bool RegisterTask(const std::wstring& user, const std::wstring& exe) {
  ComPtr<ITaskFolder> root = TaskRoot();
  if (!root) return false;
  const std::wstring u = XmlEscape(user);
  const std::wstring xml =
      L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>"
      L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
      L"<RegistrationInfo><Description>Starts Sub Umbra Shell when you sign in.</Description></RegistrationInfo>"
      L"<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>" + u + L"</UserId></LogonTrigger></Triggers>"
      L"<Principals><Principal id=\"Author\"><UserId>" + u + L"</UserId><LogonType>InteractiveToken</LogonType>"
      L"<RunLevel>LeastPrivilege</RunLevel></Principal></Principals>"
      L"<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>"
      L"<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries><StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>"
      L"<ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>4</Priority></Settings>"
      L"<Actions Context=\"Author\"><Exec><Command>" + XmlEscape(exe) + L"</Command></Exec></Actions></Task>";
  BSTR name = SysAllocString(kTask), text = SysAllocString(xml.c_str());
  VARIANT who, none;
  VariantInit(&none);
  VariantInit(&who);
  who.vt = VT_BSTR;
  who.bstrVal = SysAllocString(user.c_str());
  ComPtr<IRegisteredTask> task;
  HRESULT hr = root->RegisterTask(name, text, TASK_CREATE_OR_UPDATE, who, none, TASK_LOGON_INTERACTIVE_TOKEN, none, &task);
  VariantClear(&who);
  SysFreeString(name);
  SysFreeString(text);
  return SUCCEEDED(hr);
}

bool TaskExists() {
  ComPtr<ITaskFolder> root = TaskRoot();
  ComPtr<IRegisteredTask> task;
  BSTR name = SysAllocString(kTask);
  const bool found = root && SUCCEEDED(root->GetTask(name, &task));
  SysFreeString(name);
  return found;
}

bool DeleteTask() {
  ComPtr<ITaskFolder> root = TaskRoot();
  if (!root) return false;
  BSTR name = SysAllocString(kTask);
  HRESULT hr = root->DeleteTask(name, 0);
  SysFreeString(name);
  return SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}

bool ServiceExists() {
  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
  if (!scm) return false;
  SC_HANDLE s = OpenServiceW(scm, kService, SERVICE_QUERY_STATUS);
  if (s) CloseServiceHandle(s);
  CloseServiceHandle(scm);
  return s != nullptr;
}

void StopService(SC_HANDLE s) {
  SERVICE_STATUS_PROCESS st{};
  DWORD n = 0;
  if (!QueryServiceStatusEx(s, SC_STATUS_PROCESS_INFO, (BYTE*)&st, sizeof st, &n) || st.dwCurrentState == SERVICE_STOPPED) return;
  HANDLE p = st.dwProcessId ? OpenProcess(SYNCHRONIZE, FALSE, st.dwProcessId) : nullptr;
  SERVICE_STATUS ss{};
  ControlService(s, SERVICE_CONTROL_STOP, &ss);
  if (p) {
    WaitForSingleObject(p, 20000);
    CloseHandle(p);
  }
}

bool RunElevated(const std::wstring& exe, const std::wstring& args) {
  if (!g_test.empty()) {
    TestLog(L"administrator asked for: " + args + L" (declined in a test)");
    return false;
  }
  SHELLEXECUTEINFOW sei{sizeof sei};
  sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
  sei.lpVerb = L"runas";
  sei.lpFile = exe.c_str();
  sei.lpParameters = args.c_str();
  sei.nShow = SW_HIDE;
  if (!ShellExecuteExW(&sei) || !sei.hProcess) return false;
  WaitForSingleObject(sei.hProcess, 180000);
  DWORD code = 1;
  GetExitCodeProcess(sei.hProcess, &code);
  CloseHandle(sei.hProcess);
  return code == 0;
}

int AdminInstall(const std::wstring& user) {
  HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(kIndexResource), RT_RCDATA);
  const void* data = res ? LockResource(LoadResource(nullptr, res)) : nullptr;
  const DWORD size = res ? SizeofResource(nullptr, res) : 0;
  if (!data || !size) return 2;
  SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
  if (!scm) return 3;
  SC_HANDLE s = OpenServiceW(scm, kService, SERVICE_ALL_ACCESS);
  if (s) StopService(s);

  const std::wstring dir = IndexDir(), exe = dir + L"\\umbra-index.exe", fresh = exe + L".new";
  CreateDirectoryW(dir.c_str(), nullptr);
  HANDLE f = CreateFileW(fresh.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  DWORD wrote = 0;
  const bool written = f != INVALID_HANDLE_VALUE && WriteFile(f, data, size, &wrote, nullptr) && wrote == size;
  if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
  bool placed = false;
  for (int i = 0; written && !placed && i < 20; i++) {
    placed = MoveFileExW(fresh.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!placed) Sleep(250);
  }
  if (!placed) {
    DeleteFileW(fresh.c_str());
    if (s) CloseServiceHandle(s);
    CloseServiceHandle(scm);
    return 4;
  }

  const std::wstring bin = L"\"" + exe + L"\" --service";
  if (s) {
    ChangeServiceConfigW(s, SERVICE_NO_CHANGE, SERVICE_AUTO_START, SERVICE_NO_CHANGE, bin.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr, L"Umbra Index");
  } else {
    s = CreateServiceW(scm, kService, L"Umbra Index", SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                       SERVICE_ERROR_NORMAL, bin.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr);
  }
  if (s) {
    wchar_t text[] = L"Keeps the list of files that Umbra's launcher searches. Uses no CPU when idle.";
    SERVICE_DESCRIPTIONW desc{text};
    ChangeServiceConfig2W(s, SERVICE_CONFIG_DESCRIPTION, &desc);
    SC_ACTION actions[3] = {{SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 60000}};
    SERVICE_FAILURE_ACTIONSW fail{86400, nullptr, nullptr, 3, actions};
    ChangeServiceConfig2W(s, SERVICE_CONFIG_FAILURE_ACTIONS, &fail);
    StartServiceW(s, 0, nullptr);
    CloseServiceHandle(s);
  }
  CloseServiceHandle(scm);
  if (!s) return 5;
  return RegisterTask(user, SelfPath()) ? 0 : 6;
}

int AdminUninstall() {
  DeleteTask();
  if (SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
    if (SC_HANDLE s = OpenServiceW(scm, kService, SERVICE_ALL_ACCESS)) {
      StopService(s);
      DeleteService(s);
      CloseServiceHandle(s);
    }
    CloseServiceHandle(scm);
  }
  const std::wstring dir = IndexDir();
  for (int i = 0; i < 20 && !DeleteFileW((dir + L"\\umbra-index.exe").c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND; i++) Sleep(250);
  RemoveDirectoryW(dir.c_str());
  return 0;
}

int Install() {
  const std::wstring self = SelfPath(), exe = InstalledExe();
  const bool update = GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES;
  if (!Ask(update ? L"Update Sub Umbra Shell?" : L"Install Sub Umbra Shell?",
           L"Your new taskbar, launcher and Alt+Tab. Windows will ask once to allow fast file search.\n\n"
           L"You can remove it any time in Settings > Apps.",
           update ? L"Update" : L"Install"))
    return 0;
  StopRunning();
  SHCreateDirectoryExW(nullptr, InstallDir().c_str(), nullptr);
  bool copied = false;
  for (int i = 0; i < 20 && !copied; i++) {
    copied = CopyFileW(self.c_str(), exe.c_str(), FALSE);
    if (!copied) Sleep(250);
  }
  if (!copied) {
    Tell(L"Sub Umbra Shell couldn't be copied into place. Close it if it's running, then try again.", MB_ICONWARNING);
    return 1;
  }
  ListInApps(exe);

  wchar_t user[512];
  ULONG n = ARRAYSIZE(user);
  if (!GetUserNameExW(NameSamCompatible, user, &n)) user[0] = 0;
  if (user[0] && RunElevated(exe, L"--install-admin \"" + std::wstring(user) + L"\"")) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kTask);
  } else if (!TaskExists()) {
    SetString(kRunKey, kTask, L"\"" + exe + L"\"");
  }
  if (g_test.empty()) ShellExecuteW(nullptr, nullptr, exe.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  else TestLog(L"would start: " + exe);
  return 0;
}

int Uninstall() {
  if (!Ask(L"Remove Sub Umbra Shell?", L"Windows' own taskbar and Start come back.", L"Remove")) return 0;
  StopRunning();
  if (g_test.empty()) BarRestoreSavedTaskbar();
  if (ServiceExists() || !DeleteTask()) RunElevated(SelfPath(), L"--uninstall-admin");
  RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kTask);
  RegDeleteTreeW(HKEY_CURRENT_USER, kAppsKey);
  RegDeleteKeyW(HKEY_CURRENT_USER, kAppsKey);

  Tell(L"Sub Umbra Shell is removed.");
  std::wstring cmd = L"cmd.exe /c ping -n 3 127.0.0.1 >nul & rd /s /q \"" + InstallDir() + L"\" & rd /s /q \"" + DataDir() + L"\"";
  STARTUPINFOW si{sizeof si};
  PROCESS_INFORMATION pi{};
  wchar_t sys[MAX_PATH];
  GetSystemDirectoryW(sys, MAX_PATH);
  if (CreateProcessW((std::wstring(sys) + L"\\cmd.exe").c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, sys, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
  return 0;
}

}

std::wstring InstalledShellPath() { return InstalledExe(); }
std::wstring InstalledIndexPath() { return IndexDir() + L"\\umbra-index.exe"; }

bool UpdateFileSearch() {
  wchar_t user[512];
  ULONG n = ARRAYSIZE(user);
  return GetUserNameExW(NameSamCompatible, user, &n) && RunElevated(SelfPath(), L"--install-admin \"" + std::wstring(user) + L"\"");
}

bool SetupCommand(PWSTR cmd, int* code) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::wstring a1 = argc > 1 ? argv[1] : L"", a2 = argc > 2 ? argv[2] : L"";
  LocalFree(argv);
  bool setup = a1 == L"--install-admin" || a1 == L"--uninstall-admin" || a1 == L"--uninstall" ||
               (!*cmd && !SamePath(SelfPath(), InstalledExe()));
  if (!setup) return false;
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  *code = a1 == L"--install-admin" ? AdminInstall(a2) : a1 == L"--uninstall-admin" ? AdminUninstall() : a1 == L"--uninstall" ? Uninstall() : Install();
  CoUninitialize();
  return true;
}
