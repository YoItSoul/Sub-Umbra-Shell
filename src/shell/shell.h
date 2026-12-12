#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <d2d1_3.h>
#include <dwrite_3.h>
#include <dcomp.h>
#include <wincodec.h>
#include <shlobj.h>
#include <aclapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <knownfolders.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "propsys.lib")

using Microsoft::WRL::ComPtr;

constexpr UINT WM_APP_WINUP = WM_APP + 1, WM_APP_FILES = WM_APP + 2, WM_APP_APPS = WM_APP + 3,
               WM_APP_THEME = WM_APP + 4, WM_APP_SHOW = WM_APP + 5;
constexpr UINT WM_APP_LOCK = WM_APP + 41;
constexpr UINT WM_APP_DREW = WM_APP + 72;
constexpr UINT_PTR kTrimTimer = 9;
constexpr int kIconStart = 3, kIconFiles = 4;
constexpr wchar_t kFilesAumid[] = L"StudioBlack.UmbraFiles";
void Drew();
extern HWND g_launcherHwnd;
constexpr UINT WM_APP_SETTINGS = WM_APP + 42;

std::string Utf8(const std::wstring& s);
std::wstring Wide(const char* s, size_t len);
std::wstring Lower(std::wstring s);
std::wstring KnownFolder(REFKNOWNFOLDERID id);
std::wstring ReadUtf8File(const std::wstring& path);
bool WriteUtf8File(const std::wstring& path, const std::wstring& text);
std::wstring JsonString(const std::wstring& json, const wchar_t* key);
std::wstring ShellDataDir();
void StartupMark(const wchar_t* what, bool flush = false);
D2D1_COLOR_F Rgba(uint32_t rgb, float a = 1.f);
int Switch(const std::wstring& v);

struct ShellSettings {
  bool bar = true;
  bool floating = true;
  bool allDisplays = false;
  std::wstring autoHide;
  bool clock = false;
  bool quickSettings = false;
  bool autoUpdate = true;
  bool layouts = false;
  bool layoutFill = false;
  bool layoutHover = false;
  bool systemPopups = false;
  bool withoutExplorer = false;
  bool filesApp = false;
};
ShellSettings LoadShellSettings();
void SaveShellSettings(const ShellSettings& s);

struct Theme {
  uint32_t accent = 0x8b7cff;
  std::wstring backdrop = L"mica";
};
extern Theme g_theme;
Theme LoadTheme();
void WatchTheme(HWND hwnd);
void ApplyBackdrop(HWND hwnd, bool rounded);

struct Gfx {
  ComPtr<ID3D11Device> d3d;
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIFactory2> factory;
  ComPtr<ID2D1Factory1> d2d;
  ComPtr<ID2D1Device> device;
  ComPtr<IDCompositionDevice> dcomp;
  ComPtr<IDWriteFactory> dwrite;
  ComPtr<IWICImagingFactory> wic;
  bool Ensure();
  void Reset();
};

struct Surface {
  HWND hwnd = nullptr;
  int w = 0, h = 0;
  ComPtr<IDXGISwapChain1> swap;
  ComPtr<ID2D1DeviceContext> dc;
  ComPtr<ID2D1Bitmap1> target;
  ComPtr<IDCompositionTarget> ctarget;
  ComPtr<IDCompositionVisual> visual;
  float enter = -1;
  ID2D1DeviceContext* Begin(Gfx& gfx, float scale);
  bool End();
  void Reset();
};

ComPtr<ID2D1Bitmap> LoadShellIcon(ID2D1DeviceContext* dc, IWICImagingFactory* wic, const std::wstring& parse, int px);
ComPtr<ID2D1Bitmap> BitmapFromIcon(ID2D1DeviceContext* dc, IWICImagingFactory* wic, HICON icon);
ComPtr<IWICBitmap> ShellIconBitmap(IWICImagingFactory* wic, const std::wstring& parse, int px);
ComPtr<ID2D1Bitmap> BitmapFromWic(ID2D1DeviceContext* dc, IWICImagingFactory* wic, IWICBitmapSource* src);
ComPtr<IWICBitmapSource> LoadPng(IWICImagingFactory* wic, const std::wstring& path);
D2D1_RECT_F IconInk(IWICImagingFactory* wic, IWICBitmapSource* src);
void DrawIconInk(ID2D1DeviceContext* dc, ID2D1Bitmap* bmp, const D2D1_RECT_F& ink, const D2D1_RECT_F& box);
bool SavePng(IWICImagingFactory* wic, IWICBitmapSource* src, const std::wstring& path);

void LauncherToggle();
bool LauncherVisible();
void LauncherStartOpened();

bool BarCreate(HINSTANCE inst);
void BarApplyTheme();
void BarLauncherChanged();
bool BarSearchAnchor(RECT* r);
void BarShutdown();
void BarRestoreTaskbar();
bool SetupCommand(PWSTR cmd, int* code);
std::wstring InstalledShellPath();
std::wstring InstalledIndexPath();
bool UpdateFileSearch();

constexpr UINT WM_APP_UPDATE = WM_APP + 47;
void UpdateStart();
void UpdateCheckNow();
void UpdateSession(WPARAM change);
void UpdateRestart();
std::wstring UpdateReady();
std::wstring UpdateNote();
bool UpdateIndexStale();
void UpdateIndexDone();
void SettingsRefresh();
void BarRestoreSavedTaskbar();
void BarSetEnabled(bool on);
bool BarEnabled();
bool BarAutoHide();
Gfx& BarGfx();
HWND ShellWindow();
void ShellQuit();

constexpr UINT WM_APP_BAR_PAINT = WM_APP + 43;
enum ModuleId { kModClock = 1, kModQuick = 2 };
struct ModuleSlot {
  int id;
  float w;
};
void ModulesSync(HWND bar, const ShellSettings& s);
void ModulesShutdown();
std::vector<ModuleSlot> ModulesSlots();
void ModulePaint(int id, ID2D1DeviceContext* dc, ID2D1SolidColorBrush* br, D2D1_RECT_F r, bool hot);
std::wstring ModuleTip(int id);
void ModuleClick(int id, POINT anchor);
void ModuleWheel(int id, int delta);
bool ModulePanelOpen();
void ModulesClosePanel();
void ModulesTimeChanged();
void ModulesApplyTheme();

struct RadiosInfo {
  bool wifi = false, wifiOn = false, bluetooth = false, bluetoothOn = false;
};
RadiosInfo RadiosQuery();
void RadioSet(bool wifi, bool on);
bool MediaCommand(int appCommand);

HWND ExplorerTray();
bool TrayStart(HWND bar);
void TrayStop();
bool TrayActive();
bool TrayBroadcasting();
void TrayKeepFirst();
void TrayExplorerRestarted();
void TrayPlace(const RECT& bar, const RECT& button);
void TrayPanelToggle(POINT anchor);
bool TrayPanelOpen();
void TrayPanelClose();
void TrayApplyTheme();

constexpr UINT WM_APP_SWITCH = WM_APP + 46;
enum SwitchAction { kSwitchNext = 1, kSwitchPrev, kSwitchLeft, kSwitchRight, kSwitchUp, kSwitchDown, kSwitchClose, kSwitchCommit, kSwitchCancel };
void SwitcherKey(int action, WPARAM arg);
bool SwitcherOpen();
void SwitcherApplyTheme();
void SwitcherHookDone();
void SwitcherReleaseAlt(WORD altVk);
std::vector<HWND> BarSwitchList();
ComPtr<ID2D1Bitmap> BarWindowIcon(HWND h);

constexpr UINT WM_APP_LAYOUT = WM_APP + 48;
enum LayoutAction { kLayWinLeft = 1, kLayWinRight, kLayWinUp, kLayWinDown, kLayWinZ, kLayLeft, kLayRight, kLayUp, kLayDown, kLayEnter, kLayEsc };
extern std::atomic<bool> g_layoutKeys;
extern std::atomic<bool> g_layoutPicking;
extern std::atomic<bool> g_layoutHover;
extern std::atomic<bool> g_hoverPosted;
constexpr UINT WM_APP_HOVER = WM_APP + 51;
void LayoutsPointerMoved();
void HookRefresh();
void LayoutsSync(const ShellSettings& s);
void LayoutsKey(int action);
void LayoutsApplyTheme();
void LayoutsRestoreSnap();

struct LayoutGroup {
  std::vector<HWND> wins;
  std::vector<RECT> rects;
  RECT work{};
};
std::vector<LayoutGroup> LayoutGroups(const std::vector<HWND>& frontFirst);
void LayoutGroupShow(const LayoutGroup& grp, HWND focus);

constexpr UINT WM_APP_VOLUME = WM_APP + 49, WM_APP_WINKEY = WM_APP + 50;
extern std::atomic<bool> g_systemKeys;
extern std::atomic<bool> g_noExplorer;
void SystemSync(const ShellSettings& s);
bool SystemOwnsWinKey(DWORD vk, bool shift);
void SystemWinKey(DWORD vk, bool shift);
void VolumeKey(int key);
void VolumeApplyTheme();
void ForceForeground(HWND h);
void ShowRunDialog();
void ShowDesktop();
extern std::atomic<bool> g_restarting;
void ExplorerMaybeExit(UINT afterMs);
void ExplorerStart();
bool ExplorerRunning();
void ModulesQuickPanel();
void BarWinXMenu();

int FilesMain(const wchar_t* cmd);
void FilesOpen(const std::wstring& path);
extern std::atomic<bool> g_filesApp;

void SettingsOpen();
void SettingsApplyTheme();
