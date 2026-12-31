/*
 * CHDLauncher - installs, sets up and starts the Castlevania: Harmony of
 * Despair recomp. Windows only.
 *
 * The menu is inspired by the PS3's: categories in a row, their options in a
 * column, over moving waves. Everything here is drawn by this file (Direct2D
 * and DirectWrite, icons from the Segoe MDL2 Assets font that ships with
 * Windows 10/11); no console, game or Sony asset is shipped with it. Once the
 * game is installed, Play shows the game's own icon and background, read from
 * the player's copy (see "game art" below), as the PS3's menu does.
 *
 * It contains no game code, so it can be shipped built. The game itself is
 * built on the player's PC by tools/install.py, which this program runs with
 * its window hidden and whose @step/@progress/@error/@done lines it shows.
 *
 * Keyboard: arrows, Enter/Space, Esc/Backspace. Controller (SDL2.dll beside the
 * launcher, else XInput only): D-pad or left stick, bottom button = OK, right
 * button = back. Mouse: click, wheel.
 */
#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include "upnp.h"
#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <xinput.h>
#include <wincodec.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <mmsystem.h>
#include "at3_decoders.h"
#include "../ext/ps3recomp/libs/network/rpcn/rpcn.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

// ------------------------------------------------------------------ paths

static std::wstring g_root;       // install folder (has tools/install.py)
static std::wstring g_ini;        // launcher.ini, the player's choices

static bool file_exists(const std::wstring& p)
{
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool dir_exists(const std::wstring& p)
{
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring parent_dir(const std::wstring& p)
{
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(0, s);
}

static std::wstring base_name(const std::wstring& p)
{
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

static void find_root()
{
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring dir = parent_dir(buf);
    // The release puts CHDLauncher.exe at the root; a development build sits
    // one level down (build-launcher/).
    for (int up = 0; up < 3; ++up) {
        if (file_exists(dir + L"\\tools\\install.py")) { g_root = dir; break; }
        dir = parent_dir(dir);
    }
    if (g_root.empty()) g_root = parent_dir(buf);
    g_ini = g_root + L"\\launcher.ini";
}

static std::wstring ini_get(const wchar_t* key)
{
    wchar_t buf[2048] = {};
    GetPrivateProfileStringW(L"Paths", key, L"", buf, 2048, g_ini.c_str());
    return buf;
}

static void ini_set(const wchar_t* key, const std::wstring& v)
{
    WritePrivateProfileStringW(L"Paths", key, v.c_str(), g_ini.c_str());
}

static std::wstring read_text(const std::wstring& p)
{
    std::wstring out;
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return out;
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    for (size_t i = 0; i < n; ++i) out += (wchar_t)(unsigned char)buf[i];
    return out;
}

static std::wstring game_exe() { return g_root + L"\\build-mingw\\CHDPS3Recomp.exe"; }

static bool game_installed()
{
    return file_exists(game_exe()) &&
           read_text(g_root + L"\\game\\install_state.json").find(L"\"build\"") != std::wstring::npos;
}

static const wchar_t kFullLicence[] = L"UP0101-NPUB30505_00-CVHDZDLCZUNLOCKZ.rap";

static bool full_licence() { return file_exists(g_root + L"\\licenses\\" + kFullLicence); }

// The DLC licences: every .rap but the full version's.
static int dlc_licences()
{
    int n = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_root + L"\\licenses\\*.rap").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do { if (_wcsicmp(fd.cFileName, kFullLicence) != 0) ++n; } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

static std::wstring version_text()
{
    std::wstring v = read_text(g_root + L"\\version.txt");
    while (!v.empty() && (v.back() == L'\n' || v.back() == L'\r' || v.back() == L' ')) v.pop_back();
    return v.empty() ? L"" : L"v" + v;
}

// ------------------------------------------------------------- installer

struct InstallState {
    std::mutex m;
    bool running = false, finished = false;
    int exit_code = 0;
    int step = 0, steps = 0;
    std::wstring step_title, error;
    double done = 0, total = 0;
    DWORD step_started = 0;
    std::deque<std::wstring> tail;   // last plain output lines
};
static InstallState g_inst;
static HANDLE g_job = nullptr;       // kills the installer and every tool it started
static HWND g_hwnd = nullptr;
#define WM_APP_GAME_EXITED (WM_APP + 1)

static std::wstring widen(const std::string& s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

static void install_line(const std::wstring& line)
{
    std::lock_guard<std::mutex> lk(g_inst.m);
    if (line.rfind(L"@step ", 0) == 0) {
        int n = 0, t = 0; wchar_t id[64] = {}; int consumed = 0;
        if (swscanf(line.c_str() + 6, L"%d %d %63ls %n", &n, &t, id, &consumed) >= 3) {
            g_inst.step = n; g_inst.steps = t;
            g_inst.step_title = line.substr(6 + consumed);
            g_inst.done = g_inst.total = 0;
            g_inst.step_started = GetTickCount();
        }
    } else if (line.rfind(L"@progress ", 0) == 0) {
        double d = 0, t = 0;
        if (swscanf(line.c_str() + 10, L"%lf %lf", &d, &t) == 2) { g_inst.done = d; g_inst.total = t; }
    } else if (line.rfind(L"@error ", 0) == 0) {
        g_inst.error = line.substr(7);
    } else if (line == L"@done") {
    } else if (!line.empty() && line[0] != L'@') {
        g_inst.tail.push_back(line);
        while (g_inst.tail.size() > 5) g_inst.tail.pop_front();
    }
}

static std::wstring quote(const std::wstring& s) { return L"\"" + s + L"\""; }

static bool g_installing_dlc = false;   // the running install adds a DLC

static bool start_install(const std::wstring& pkg, const std::wstring& rap, std::wstring& why,
                          const std::wstring& dlc = L"")
{
    std::wstring py = g_root + L"\\python\\python.exe";
    if (!file_exists(py)) py = g_root + L"\\.venv\\Scripts\\python.exe";
    if (!file_exists(py)) { why = L"The bundled Python is missing (python\\python.exe). Download the release again."; return false; }

    std::wstring cmd = quote(py) + L" -u " + quote(g_root + L"\\tools\\install.py");
    if (!pkg.empty()) cmd += L" " + quote(L"--pkg=" + pkg);
    if (!rap.empty()) cmd += L" " + quote(L"--rap=" + rap);
    if (!dlc.empty()) cmd += L" " + quote(L"--dlc=" + dlc);
    g_installing_dlc = !dlc.empty();

    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) { why = L"Could not start the installer."; return false; }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cl(cmd.begin(), cmd.end());
    cl.push_back(0);
    if (!CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, g_root.c_str(), &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr);
        why = L"Could not start the installer.";
        return false;
    }
    CloseHandle(wr);
    if (!g_job) {
        g_job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &li, sizeof li);
    }
    AssignProcessToJobObject(g_job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    {
        std::lock_guard<std::mutex> lk(g_inst.m);
        g_inst.running = true; g_inst.finished = false; g_inst.exit_code = 0;
        g_inst.step = 0; g_inst.steps = 0; g_inst.step_title = L"Starting";
        g_inst.error.clear(); g_inst.tail.clear(); g_inst.done = g_inst.total = 0;
        g_inst.step_started = GetTickCount();
    }
    std::thread([rd, proc = pi.hProcess]() {
        std::string acc;
        char buf[4096];
        DWORD n;
        while (ReadFile(rd, buf, sizeof buf, &n, nullptr) && n) {
            acc.append(buf, n);
            size_t nl;
            while ((nl = acc.find('\n')) != std::string::npos) {
                std::string l = acc.substr(0, nl);
                acc.erase(0, nl + 1);
                if (!l.empty() && l.back() == '\r') l.pop_back();
                install_line(widen(l));
            }
        }
        CloseHandle(rd);
        WaitForSingleObject(proc, INFINITE);
        DWORD code = 1;
        GetExitCodeProcess(proc, &code);
        CloseHandle(proc);
        std::lock_guard<std::mutex> lk(g_inst.m);
        g_inst.running = false; g_inst.finished = true; g_inst.exit_code = (int)code;
    }).detach();
    return true;
}

static void cancel_install()
{
    if (g_job) TerminateJobObject(g_job, 1);
}

// ------------------------------------------------------------- game

static bool start_game(std::wstring& why)
{
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::wstring exe = game_exe();
    std::vector<wchar_t> cl(exe.begin(), exe.end());
    cl.insert(cl.begin(), L'"'); cl.push_back(L'"'); cl.push_back(0);
    if (!CreateProcessW(exe.c_str(), cl.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        g_root.c_str(), &si, &pi)) {
        why = L"The game could not be started. Try Verify installation.";
        return false;
    }
    CloseHandle(pi.hThread);
    std::thread([proc = pi.hProcess]() {
        WaitForSingleObject(proc, INFINITE);
        CloseHandle(proc);
        PostMessageW(g_hwnd, WM_APP_GAME_EXITED, 0, 0);
    }).detach();
    return true;
}

static std::wstring pick_file(HWND owner, const wchar_t* title, const wchar_t* filter_name, const wchar_t* filter)
{
    std::wstring out;
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d))))
        return out;
    COMDLG_FILTERSPEC spec[2] = {{filter_name, filter}, {L"All files", L"*.*"}};
    d->SetFileTypes(2, spec);
    d->SetTitle(title);
    if (SUCCEEDED(d->Show(owner))) {
        IShellItem* it = nullptr;
        if (SUCCEEDED(d->GetResult(&it))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out = p; CoTaskMemFree(p); }
            it->Release();
        }
    }
    d->Release();
    return out;
}

static std::wstring pick_folder(HWND owner, const wchar_t* title)
{
    std::wstring out;
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d))))
        return out;
    DWORD o = 0;
    d->GetOptions(&o);
    d->SetOptions(o | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    d->SetTitle(title);
    if (SUCCEEDED(d->Show(owner))) {
        IShellItem* it = nullptr;
        if (SUCCEEDED(d->GetResult(&it))) {
            PWSTR p = nullptr;
            if (SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p))) { out = p; CoTaskMemFree(p); }
            it->Release();
        }
    }
    d->Release();
    return out;
}

static void import_save();

// Controllers through SDL2.dll (shipped beside the launcher), loaded at run
// time so the launcher still opens without it: then only XInput (Xbox) pads.
// SDL2 also reads DualShock 4, DualSense, Switch Pro and generic pads. Only
// the few entry points used here are declared; the values are SDL 2's ABI.
// The hints that choose drivers match the game's (libs/input/cellPad.c), so a
// controller has the same GUID in both: Settings > Controls stores a
// controller model's buttons under it. (The game also sets
// SDL_JOYSTICK_THREAD, which only moves Raw Input's messages to a thread of
// SDL's; the launcher's own message loop already pumps them.)
namespace sdl {
typedef struct GC GC;   // SDL_GameController
struct Guid { unsigned char data[16]; };
static int (*InitSubSystem)(unsigned);
static int (*SetHint)(const char*, const char*);
static int (*NumJoysticks)(void);
static int (*IsGameController)(int);
static GC* (*Open)(int);
static void (*Close)(GC*);
static int (*Attached)(GC*);
static int (*InstanceOf)(int);       // SDL_JoystickGetDeviceInstanceID
static void* (*GetJoystick)(GC*);
static int (*JoyInstance)(void*);
static void (*Update)(void);
static unsigned char (*Button)(GC*, int);
static short (*Axis)(GC*, int);
static Guid (*DeviceGuid)(int);
static void (*GuidString)(Guid, char*, int);
static const char* (*NameOf)(GC*);
static int (*TypeOf)(GC*);
static const char* (*ButtonName)(int);
static const char* (*AxisName)(int);
enum { INIT_GAMECONTROLLER = 0x2000, A = 0, B = 1, X = 2, Y = 3, UP = 11, DOWN = 12, LEFT = 13, RIGHT = 14,
       BUTTONS = 21, LEFTX = 0, LEFTY = 1, TRIGGERLEFT = 4, TRIGGERRIGHT = 5, AXIS = 100, MAXPADS = 4 };
struct Pad { GC* gc = nullptr; std::string guid; std::wstring name; int type = 0; };
static bool ok = false;
static Pad pads[MAXPADS];
static DWORD scan_at = 0;

static void load()
{
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring dll(path, n);
    dll = dll.substr(0, dll.find_last_of(L"\\/") + 1) + L"SDL2.dll";
    HMODULE m = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) return;
    auto get = [&](auto& fn, const char* name) { fn = (std::remove_reference_t<decltype(fn)>)(void*)GetProcAddress(m, name); return fn != nullptr; };
    if (!(get(InitSubSystem, "SDL_InitSubSystem") && get(SetHint, "SDL_SetHint") && get(NumJoysticks, "SDL_NumJoysticks") &&
          get(IsGameController, "SDL_IsGameController") && get(Open, "SDL_GameControllerOpen") &&
          get(Close, "SDL_GameControllerClose") && get(Attached, "SDL_GameControllerGetAttached") &&
          get(InstanceOf, "SDL_JoystickGetDeviceInstanceID") && get(GetJoystick, "SDL_GameControllerGetJoystick") &&
          get(JoyInstance, "SDL_JoystickInstanceID") && get(Update, "SDL_GameControllerUpdate") &&
          get(Button, "SDL_GameControllerGetButton") && get(Axis, "SDL_GameControllerGetAxis") &&
          get(DeviceGuid, "SDL_JoystickGetDeviceGUID") && get(GuidString, "SDL_JoystickGetGUIDString") &&
          get(NameOf, "SDL_GameControllerName") && get(TypeOf, "SDL_GameControllerGetType") &&
          get(ButtonName, "SDL_GameControllerGetStringForButton") && get(AxisName, "SDL_GameControllerGetStringForAxis"))) return;
    // Buttons by position (bottom = OK, right = back), also on a Switch pad;
    // the launcher checks its own focus, so SDL must not drop events.
    SetHint("SDL_GAMECONTROLLER_USE_BUTTON_LABELS", "0");
    SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
    ok = InitSubSystem(INIT_GAMECONTROLLER) == 0;
}

// Close what was unplugged; once a second, open what is new.
static void refresh()
{
    Update();
    bool free_slot = false;
    for (Pad& p : pads) {
        if (p.gc && !Attached(p.gc)) { Close(p.gc); p = Pad(); }
        if (!p.gc) free_slot = true;
    }
    DWORD now = GetTickCount();
    if (!free_slot || (int)(now - scan_at) < 0) return;
    scan_at = now + 1000;
    for (int i = 0, n = NumJoysticks(); i < n; i++) {
        if (!IsGameController(i)) continue;
        int id = InstanceOf(i);
        bool open = false;
        for (Pad& p : pads) if (p.gc && JoyInstance(GetJoystick(p.gc)) == id) open = true;
        if (open) continue;
        for (Pad& p : pads) {
            if (p.gc) continue;
            if (!(p.gc = Open(i))) break;
            char g[33] = {};
            GuidString(DeviceGuid(i), g, sizeof g);
            p.guid = g;
            const char* nm = NameOf(p.gc);
            p.name = widen(nm ? nm : "Controller");
            p.type = TypeOf(p.gc);
            break;
        }
    }
}

// Every connected controller's buttons, in XInput's bits; false: none connected.
static bool read(WORD& b, SHORT& lx, SHORT& ly)
{
    refresh();
    bool any = false;
    for (Pad& pd : pads) {
        GC* p = pd.gc;
        if (!p) continue;
        any = true;
        if (Button(p, A)) b |= XINPUT_GAMEPAD_A;
        if (Button(p, B)) b |= XINPUT_GAMEPAD_B;
        if (Button(p, X)) b |= XINPUT_GAMEPAD_X;
        if (Button(p, Y)) b |= XINPUT_GAMEPAD_Y;
        if (Button(p, UP)) b |= XINPUT_GAMEPAD_DPAD_UP;
        if (Button(p, DOWN)) b |= XINPUT_GAMEPAD_DPAD_DOWN;
        if (Button(p, LEFT)) b |= XINPUT_GAMEPAD_DPAD_LEFT;
        if (Button(p, RIGHT)) b |= XINPUT_GAMEPAD_DPAD_RIGHT;
        short x = Axis(p, LEFTX), y = Axis(p, LEFTY);
        if (abs(x) > abs(lx)) lx = x;
        if (abs(y) > abs(ly)) ly = (SHORT)(y == -32768 ? 32767 : -y);   // SDL: down is +, XInput: up is +
    }
    return any;
}

// The first input held on a controller of model `guid`: a button, AXIS + a
// trigger, or -1 when nothing is.
static int held(const std::string& guid)
{
    refresh();
    for (Pad& p : pads) {
        if (!p.gc || p.guid != guid) continue;
        for (int b = 0; b < BUTTONS; b++) if (Button(p.gc, b)) return b;
        if (Axis(p.gc, TRIGGERLEFT) > 16000) return AXIS + TRIGGERLEFT;
        if (Axis(p.gc, TRIGGERRIGHT) > 16000) return AXIS + TRIGGERRIGHT;
    }
    return -1;
}

// "a", "lefttrigger": SDL's names, as config.ini stores them.
static std::string source_name(int src)
{
    const char* n = src >= AXIS ? AxisName(src - AXIS) : ButtonName(src);
    return n ? n : "";
}

static int source_of(const std::string& name)
{
    if (!ok) return -1;
    for (int b = 0; b < BUTTONS; b++) { const char* n = ButtonName(b); if (n && name == n) return b; }
    for (int a : {TRIGGERLEFT, TRIGGERRIGHT}) { const char* n = AxisName(a); if (n && name == n) return AXIS + a; }
    return -1;
}
}  // namespace sdl

// ------------------------------------------------------------- menu model

struct Item {
    std::wstring label;
    wchar_t icon;
    std::function<std::wstring()> desc;
    std::function<void()> act;
    bool cover = false;       // drawn with the game's icon (ICON0) instead of the glyph
    // In a sub-list, the item's current value in a column on the right, as the
    // PS3 shows "Enabled" beside a setting (see with_value).
    std::function<std::wstring()> value;
};

static Item with_value(Item it, std::function<std::wstring()> v)
{
    it.value = std::move(v);
    return it;
}
struct Category {
    std::wstring label;
    wchar_t icon;
    std::vector<Item> items;
    int sel = 0;
    float pos = 0;     // animated selection
    // A sub-list replaces items; Back brings the outer list back. crumbs
    // names the lists opened, crumb_icons the items that opened them; as on
    // the PS3, a sub-list hides the category row and stacks those icons on
    // the left. sub_a eases 0 (top level) .. 1 (in a sub-list).
    std::vector<std::pair<std::vector<Item>, int>> outer;
    std::vector<std::wstring> crumbs;
    std::vector<wchar_t> crumb_icons;
    float sub_a = 0;
};

enum class Mode { Menu, Installing, Message, Confirm, Choice, Updating, Info, Host, Text, Busy, Controls, Remap, News };
static Mode g_mode = Mode::Menu;
enum Key { K_LEFT, K_RIGHT, K_UP, K_DOWN, K_OK, K_BACK, K_X, K_Y };
static void on_key(Key k);
// The mouse: each frame the screen on top lists what a click does where
// (checked last to first, so what is drawn over wins); a click anywhere else
// on a dialog does nothing. Right-click is Back, as Esc / B.
struct Btn { D2D1_RECT_F r; std::function<void()> f; };
static std::vector<Btn> g_btns;
static float g_mx = -1, g_my = -1;   // the pointer, in the 1280x720 design space
static std::vector<Category> g_cats;
static int g_cat = 0;
static float g_cat_pos = 0;
static std::wstring g_msg_title, g_msg_text;
static std::function<void()> g_confirm_yes, g_confirm_no;
static bool g_hidden_for_game = false;
static bool g_overlay = false;            // opened over the running game (F1 in the game)
static bool g_started_for_settings = false;   // started by the game with --settings
#define WM_APP_SHOW_SETTINGS (WM_APP + 2)    // the game's F1 (src/port_settings.c)

// ------------------------------------------------------------- colour schemes
//
// Settings > Color scheme, like the PS3's theme colours: the background's
// gradient, and the tint of the waves, highlights and dialogs. "Each month"
// changes it with the calendar, as the PS3 does. Stored in config.ini
// ([Launcher] Theme), which the game ignores.

struct Rgb { float r, g, b; };
struct Theme { const wchar_t* key; const wchar_t* label; Rgb top, mid, bottom, tint, panel; };
static const Theme kThemes[] = {
    {L"crimson", L"Crimson",  {0.22f, 0.05f, 0.10f}, {0.10f, 0.03f, 0.07f},  {0.03f, 0.015f, 0.03f}, {1.00f, 0.80f, 0.86f}, {0.07f, 0.025f, 0.045f}},
    {L"blue",    L"Blue",     {0.05f, 0.13f, 0.32f}, {0.03f, 0.06f, 0.17f},  {0.01f, 0.02f, 0.05f},  {0.78f, 0.88f, 1.00f}, {0.025f, 0.04f, 0.085f}},
    {L"green",   L"Green",    {0.06f, 0.21f, 0.10f}, {0.03f, 0.10f, 0.05f},  {0.01f, 0.03f, 0.015f}, {0.80f, 1.00f, 0.85f}, {0.025f, 0.06f, 0.035f}},
    {L"purple",  L"Purple",   {0.17f, 0.07f, 0.27f}, {0.08f, 0.03f, 0.14f},  {0.025f, 0.01f, 0.04f}, {0.90f, 0.82f, 1.00f}, {0.05f, 0.03f, 0.08f}},
    {L"gold",    L"Gold",     {0.27f, 0.18f, 0.04f}, {0.13f, 0.08f, 0.02f},  {0.04f, 0.025f, 0.01f}, {1.00f, 0.92f, 0.72f}, {0.07f, 0.05f, 0.02f}},
    {L"teal",    L"Teal",     {0.03f, 0.20f, 0.22f}, {0.02f, 0.09f, 0.11f},  {0.01f, 0.03f, 0.035f}, {0.76f, 1.00f, 0.98f}, {0.02f, 0.06f, 0.065f}},
    {L"silver",  L"Silver",   {0.20f, 0.20f, 0.22f}, {0.09f, 0.09f, 0.10f},  {0.02f, 0.02f, 0.025f}, {0.90f, 0.90f, 0.94f}, {0.05f, 0.05f, 0.055f}},
};
static const int kThemeCount = (int)(sizeof kThemes / sizeof kThemes[0]);
// Each month's colour (January first), loosely after the PS3's calendar.
static const int kMonthTheme[12] = {6, 4, 2, 0, 2, 3, 5, 1, 4, 3, 0, 0};

static int g_theme = 0;          // the stored choice: an index into kThemes, or kThemeCount for "Each month"
static int g_theme_drawn = -1;   // what g_bg was made for
static const Theme* T = &kThemes[0];

static int theme_index(const std::wstring& key)
{
    for (int i = 0; i < kThemeCount; ++i) if (_wcsicmp(kThemes[i].key, key.c_str()) == 0) return i;
    return _wcsicmp(key.c_str(), L"monthly") == 0 ? kThemeCount : 0;
}

static int resolve_theme(int i)
{
    if (i < kThemeCount) return i;
    SYSTEMTIME st;
    GetLocalTime(&st);
    return kMonthTheme[(st.wMonth + 11) % 12];
}

// ------------------------------------------------------------- settings

// config.ini in the install folder; src/port_settings.c applies it to the game.
struct Setting {
    const wchar_t* section;
    const wchar_t* key;
    const wchar_t* label;
    wchar_t icon;
    const wchar_t* help;
    std::vector<std::pair<std::wstring, std::wstring>> values;   // stored value, shown label
    const wchar_t* def;
    bool next_start;          // applies the next time the game starts
};
static std::vector<Setting> g_settings;
static int g_choice_setting = 0, g_choice_sel = 0;
static float g_choice_pos = 0, g_choice_a = 0;   // eased scroll and fade of the choices

static std::wstring cfg_get(const Setting& s)
{
    wchar_t buf[128] = {};
    GetPrivateProfileStringW(s.section, s.key, s.def, buf, 128, (g_root + L"\\config.ini").c_str());
    return buf;
}

static void cfg_set(const Setting& s, const std::wstring& v)
{
    WritePrivateProfileStringW(s.section, s.key, v.c_str(), (g_root + L"\\config.ini").c_str());
}

static int setting_index(const Setting& s)
{
    std::wstring v = cfg_get(s);
    for (size_t i = 0; i < s.values.size(); ++i)
        if (_wcsicmp(s.values[i].first.c_str(), v.c_str()) == 0) return (int)i;
    for (size_t i = 0; i < s.values.size(); ++i)
        if (s.values[i].first == s.def) return (int)i;
    return 0;
}

static HWND game_window() { return FindWindowW(L"ps3recomp_d3d12", nullptr); }

static void init_settings()
{
    std::vector<std::pair<std::wstring, std::wstring>> volume;
    for (int v = 100; v >= 0; v -= 10) volume.push_back({std::to_wstring(v), std::to_wstring(v) + L"%"});
    g_settings = {
        {L"Display", L"Mode", L"Screen", 0xE7F4, L"F11 or Alt+Enter also switches it in the game.",
         {{L"windowed", L"Windowed"}, {L"fullscreen", L"Fullscreen"}}, L"windowed", false},
        {L"Display", L"Aspect", L"Fullscreen picture", 0xE740, L"For screens that aren't 16:9, like ultrawide or 16:10.",
         {{L"keep", L"Keep the game's shape"}, {L"stretch", L"Stretch to fill the screen"}}, L"keep", false},
        {L"Display", L"WindowSize", L"Window size", 0xE7C4, L"The size of the game's window when it isn't fullscreen.",
         {{L"1280x720", L"1280 x 720"}, {L"1600x900", L"1600 x 900"}, {L"1920x1080", L"1920 x 1080"}, {L"2560x1440", L"2560 x 1440"}},
         L"1280x720", false},
        {L"Audio", L"Volume", L"Volume", 0xE767, L"The game's volume (Windows' mixer shows the same).", volume, L"100", false},
        {L"Audio", L"MenuMusic", L"Menu music", 0xE8D6, L"The game's title music in this menu while Play is selected, as on the PS3.",
         {{L"1", L"On"}, {L"0", L"Off"}}, L"1", false},
        {L"Display", L"Resolution", L"Resolution", 0xE7F4,
         L"The picture the game is shown at. 3840 x 2160 suits 4K screens: each of the game's pixels becomes a sharp "
         L"2 x 2 block. 1920 x 1080 is the game's own, 1280 x 720 the lightest. Applies the next time the game starts.",
         {{L"3840x2160", L"3840 x 2160 (4K, sharp)"}, {L"2560x1440", L"2560 x 1440 (QHD)"},
          {L"1920x1080", L"1920 x 1080 (Full HD)"}, {L"1280x720", L"1280 x 720"}}, L"1920x1080", true},
        {L"Display", L"VSync", L"VSync", 0xE9F5, L"Off can raise the frame rate, with tearing. Applies the next time the game starts.",
         {{L"1", L"On"}, {L"0", L"Off"}}, L"1", true},
        {L"Interface", L"ShowFps", L"Show FPS", 0xEC4A, L"The frame rate, in the window's title.",
         {{L"0", L"Off"}, {L"1", L"On"}}, L"0", false},
        {L"Interface", L"EscQuits", L"Esc closes the game", 0xE711, L"Off keeps a stray Esc from closing the game.",
         {{L"0", L"No"}, {L"1", L"Yes"}}, L"0", false},
        {L"Game", L"FoolsTablet", L"Fool's Tablet", 0xE95E,
         L"The PS3 game drains the wearer's HP in two seconds. Ordinary poison takes 3 HP a second, as on the Xbox 360. "
         L"For offline play: online rooms keep the original. Applies the next time the game starts.",
         {{L"0", L"Original"}, {L"1", L"Ordinary poison"}}, L"0", true},
        {L"Game", L"SimonFireball", L"Simon's fireball", 0xE945,
         L"In the PS3 game, down, down-forward, forward and attack takes Simon's MP but no fireball comes out. This brings it back. "
         L"For offline play: online rooms keep the original. Applies the next time the game starts.",
         {{L"0", L"Original"}, {L"1", L"Works"}}, L"0", true},
        {L"Game", L"MariaMpRegen", L"Maria's MP recovery", 0xE72C,
         L"In the PS3 game Maria gets back 1 MP a second, half of what Shanoa, Charlotte and Yoko do. This gives her 2, as players "
         L"report for the Xbox 360. For offline play: online rooms keep the original. Applies the next time the game starts.",
         {{L"0", L"Original"}, {L"1", L"2 MP a second"}}, L"0", true},
    };
    std::vector<std::pair<std::wstring, std::wstring>> themes;
    for (const Theme& t : kThemes) themes.push_back({t.key, t.label});
    themes.push_back({L"monthly", L"Each month (like the PS3)"});
    g_settings.push_back({L"Launcher", L"CheckUpdates", L"Check for updates at start", 0xE895,
                          L"Asks GitHub for a new version when the launcher opens, and shows a notification when there is one.",
                          {{L"1", L"On"}, {L"0", L"Off"}}, L"1", false});
    g_settings.push_back({L"Launcher", L"Theme", L"Color scheme", 0xE790,
                          L"The menu's colours. Move through the list to preview them.", themes, L"crimson", false});
}

static bool is_theme_setting(int i) { return wcscmp(g_settings[i].key, L"Theme") == 0; }

static void load_theme()
{
    for (int i = 0; i < (int)g_settings.size(); ++i)
        if (is_theme_setting(i)) g_theme = theme_index(cfg_get(g_settings[i]));
}

static void open_choice(int si)
{
    g_choice_setting = si;
    g_choice_sel = setting_index(g_settings[si]);
    g_choice_pos = (float)g_choice_sel;
    g_choice_a = 0;
    g_mode = Mode::Choice;
}

static void back_to_game();
static void open_controls();
static void check_for_updates();
static void draw_updating();
static std::wstring update_available();   // the newer version found, or "" (none, or skipped)
static void open_update();                // Check for updates: What's new if known, else ask GitHub
static void start_update_check();         // in the background, at start
static void news_key(int k);
static void draw_news();
static void draw_toast();

static void message(const std::wstring& title, const std::wstring& text)
{
    g_msg_title = title; g_msg_text = text; g_mode = Mode::Message;
}

static void confirm(const std::wstring& title, const std::wstring& text, std::function<void()> yes,
                    std::function<void()> no = nullptr)
{
    g_msg_title = title; g_msg_text = text; g_confirm_yes = std::move(yes); g_confirm_no = std::move(no);
    g_mode = Mode::Confirm;
}

static void open_sub(const std::wstring& name, std::vector<Item> items)
{
    Category& c = g_cats[g_cat];
    c.outer.push_back({std::move(c.items), c.sel});
    c.crumbs.push_back(name);
    c.crumb_icons.push_back(c.outer.back().first[c.sel].icon);
    c.items = std::move(items);
    c.sel = 0;
    c.pos = 0;
}

static bool close_sub()
{
    Category& c = g_cats[g_cat];
    if (c.outer.empty()) return false;
    c.items = std::move(c.outer.back().first);
    c.sel = c.outer.back().second;
    c.pos = (float)c.sel;
    c.outer.pop_back();
    c.crumbs.pop_back();
    c.crumb_icons.pop_back();
    return true;
}

static void goto_category(const wchar_t* label)
{
    for (size_t i = 0; i < g_cats.size(); ++i)
        if (g_cats[i].label == label) g_cat = (int)i;
}

static void add_dlc()
{
    if (!game_installed()) {
        message(L"Install the game first", L"DLC is added to an installed game. Install it under Installation, then add the DLC.");
        return;
    }
    std::wstring p = pick_file(g_hwnd, L"Choose the DLC (its zip with the .pkg and the .rap)",
                               L"DLC (*.zip; *.pkg)", L"*.zip;*.pkg");
    if (p.empty()) return;
    std::wstring why;
    if (!start_install(L"", L"", why, p)) { message(L"Add DLC", why); return; }
    g_mode = Mode::Installing;
}

static void do_install()
{
    std::wstring pkg = ini_get(L"Package");
    if (!game_installed() && (pkg.empty() || !file_exists(pkg))) {
        message(L"Choose the game first",
                L"Pick your PSN package of Castlevania: Harmony of Despair (USA, NPUB30505) under Game package.");
        return;
    }
    std::wstring why;
    std::wstring rap = ini_get(L"Licence");
    if (!rap.empty() && !file_exists(rap)) rap.clear();
    if (!start_install(file_exists(pkg) ? pkg : L"", rap, why)) { message(L"Installation", why); return; }
    g_mode = Mode::Installing;
}

static void set_online_env(const std::wstring& server);

static void play()
{
    if (!game_installed()) {
        message(L"Not installed yet",
                L"Install the game first: choose your package under Installation, then Install.");
        goto_category(L"Installation");
        return;
    }
    std::wstring why;
    set_online_env(L"");   // Play is offline
    if (!start_game(why)) { message(L"Play", why); return; }
    g_hidden_for_game = true;
    ShowWindow(g_hwnd, SW_HIDE);
}

static void choose_package()
{
    std::wstring p = pick_file(g_hwnd, L"Choose the game's PSN package (.pkg)", L"PS3 package (*.pkg)", L"*.pkg");
    if (!p.empty()) ini_set(L"Package", p);
}

static void add_licence()
{
    std::wstring p = pick_file(g_hwnd, L"Choose your licence (.rap)", L"PS3 licence (*.rap)", L"*.rap");
    if (p.empty()) return;
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) || a.nFileSizeLow != 16 || a.nFileSizeHigh) {
        message(L"Licence", L"That file is not a valid licence: a .rap file is exactly 16 bytes.");
        return;
    }
    ini_set(L"Licence", p);
    CreateDirectoryW((g_root + L"\\licenses").c_str(), nullptr);
    if (CopyFileW(p.c_str(), (g_root + L"\\licenses\\" + base_name(p)).c_str(), FALSE))
        message(L"Licence added", L"The full version's licence is saved with the game. It takes effect the next time the game starts.");
    else
        message(L"Licence", L"The licence could not be copied into the game's folder.");
}

static void open_path(const std::wstring& p)
{
    ShellExecuteW(g_hwnd, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ------------------------------------------------------------- online
//
// Online play, PSN-style, with psnr (online\psnr.exe, github.com/sp00nznet/psnr)
// standing in for PSN's matchmaking. One player hosts: Host a game runs psnr
// on their PC and starts the game against it. The others Join a friend with
// the host's address. Once a team forms, the game's traffic goes between the
// PCs directly (or through psnr's relay). The game reads PS3_NET_ONLINE,
// PSNR_SERVER and PS3_NP_ONLINE_ID (ext/ps3recomp/libs/network/np_psnr.c).
//
// The host's router must let in TCP+UDP 36100 (psnr) and UDP 3658 (the game).
// The Host panel shows the addresses to give out and the Windows Firewall
// state, and can add the firewall rules (one administrator prompt). The
// internet address comes from api.ipify.org, asked only when hosting.

static const int kPsnrPort = 36100, kP2pPort = 3658;
static const wchar_t kFwServer[] = L"CHD Recomp - online server";
static const wchar_t kFwGame[] = L"CHD Recomp - game online";

static std::string http_get(const std::wstring& host, const std::wstring& path, std::wstring& err,
                            const std::wstring& to_file, bool progress);
static bool run_hidden(const std::wstring& cmd, DWORD wait_ms);

static std::wstring online_get(const wchar_t* key)
{
    wchar_t buf[256] = {};
    GetPrivateProfileStringW(L"Online", key, L"", buf, 256, g_ini.c_str());
    return buf;
}

static void online_set(const wchar_t* key, const std::wstring& v)
{
    WritePrivateProfileStringW(L"Online", key, v.c_str(), g_ini.c_str());
}

static std::wstring psnr_exe()
{
    std::wstring p = g_root + L"\\online\\psnr.exe";            // the release
    if (!file_exists(p)) p = g_root + L"\\build-psnr\\psnr.exe";  // a development build
    return p;
}

static std::wstring trim(const std::wstring& s)
{
    size_t a = s.find_first_not_of(L" \t\r\n"), b = s.find_last_not_of(L" \t\r\n");
    return a == std::wstring::npos ? L"" : s.substr(a, b - a + 1);
}

static std::string narrow(const std::wstring& w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static bool valid_ipv4(const std::string& s)
{
    in_addr a;
    return !s.empty() && s.size() < 16 && inet_pton(AF_INET, s.c_str(), &a) == 1;
}

// Can a TCP connection reach host:port within ms? (The game tries its server
// once per start, so the launcher checks first and says what's wrong.)
static bool tcp_reachable(const std::string& host, int port, int ms)
{
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) return false;
    bool ok = false;
    for (addrinfo* a = res; a && !ok; a = a->ai_next) {
        SOCKET s = socket(a->ai_family, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        connect(s, a->ai_addr, (int)a->ai_addrlen);
        fd_set w, e;
        FD_ZERO(&w); FD_ZERO(&e); FD_SET(s, &w); FD_SET(s, &e);
        timeval tv{ms / 1000, (ms % 1000) * 1000};
        if (select(0, nullptr, &w, &e, &tv) > 0 && FD_ISSET(s, &w)) ok = true;
        closesocket(s);
    }
    freeaddrinfo(res);
    return ok;
}

// This PC's address on its network: the one a route to the internet leaves
// from. (A UDP "connect" sends nothing.)
static std::wstring lan_ip()
{
    std::wstring out;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return out;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &to.sin_addr);
    sockaddr_in me{};
    int n = sizeof me;
    if (connect(s, (sockaddr*)&to, sizeof to) == 0 && getsockname(s, (sockaddr*)&me, &n) == 0) {
        char b[32] = {};
        inet_ntop(AF_INET, &me.sin_addr, b, sizeof b);
        out = widen(b);
    }
    closesocket(s);
    return out;
}

static void set_clipboard(const std::wstring& s)
{
    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (s.size() + 1) * sizeof(wchar_t))) {
        memcpy(GlobalLock(h), s.c_str(), (s.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(h);
        if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
    }
    CloseClipboard();
}

static std::wstring get_clipboard()
{
    std::wstring out;
    if (!OpenClipboard(g_hwnd)) return out;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* p = (const wchar_t*)GlobalLock(h)) { out = p; GlobalUnlock(h); }
    }
    CloseClipboard();
    return out;
}

struct OnlineState {
    std::mutex m;
    int pub = 0;              // internet address: 0 not asked, 1 asking, 2 known, 3 couldn't
    std::wstring public_ip, lan;
    int server = 0;           // psnr: 0 off, 1 starting, 2 running, 3 failed
    std::wstring server_err;
    int fw = -1;              // firewall rules: -1 checking, 0 missing, 1 there
    bool fw_busy = false;
    int upnp = 0;             // router ports: 0 not tried, 1 asking, 2 opened, 3 no UPnP router, 4 refused
    std::wstring upnp_ext;    // the router's own internet address, from UPnP
    std::wstring upnp_err;
    std::wstring note;        // a line under the panel ("Copied", "Windows said no")
    DWORD note_at = 0;
};
static OnlineState g_on;
static HANDLE g_psnr = nullptr;       // the server's process
static HANDLE g_psnr_job = nullptr;   // kill-on-close: no server outlives the launcher

static void online_note(const std::wstring& s)
{
    std::lock_guard<std::mutex> lk(g_on.m);
    g_on.note = s;
    g_on.note_at = GetTickCount();
}

static bool psnr_running() { return g_psnr && WaitForSingleObject(g_psnr, 0) == WAIT_TIMEOUT; }

static bool fw_rules_exist();
static void run_busy(const std::wstring& title, const std::wstring& text, std::function<std::function<void()>()> work);

static void fw_check()
{
    { std::lock_guard<std::mutex> lk(g_on.m); if (g_on.fw_busy) return; g_on.fw_busy = true; }
    std::thread([] {
        bool ok = fw_rules_exist();
        std::lock_guard<std::mutex> lk(g_on.m);
        g_on.fw = ok ? 1 : 0;
        g_on.fw_busy = false;
    }).detach();
}

// Allow the server and the game in, for every network type. Rules Windows
// made for them first go: one left by choosing Cancel at Windows' own prompt
// blocks them, and a block wins over an allow.
static bool fw_rules_exist()
{
    // netsh exits 0 when a rule by that name exists, 1 when none does.
    return run_hidden(L"netsh advfirewall firewall show rule name=\"" + std::wstring(kFwServer) + L"\"", 8000) &&
           run_hidden(L"netsh advfirewall firewall show rule name=\"" + std::wstring(kFwGame) + L"\"", 8000);
}

// Blocks until Windows' administrator prompt is answered and the rules are
// written (or not); false when nothing changed.
static bool fw_allow_wait()
{
    {
        std::lock_guard<std::mutex> lk(g_on.m);
        if (g_on.fw_busy) return false;
        g_on.fw_busy = true;
        g_on.fw = -1;
    }
    std::wstring psnr = psnr_exe(), game = game_exe();
    std::wstring script = g_root + L"\\out\\allow_online.cmd";
    CreateDirectoryW((g_root + L"\\out").c_str(), nullptr);
    std::wstring body = L"@echo off\r\nchcp 65001 >nul\r\n";
    for (const std::wstring* p : {&psnr, &game})
        body += L"netsh advfirewall firewall delete rule name=all program=\"" + *p + L"\" >nul\r\n";
    body += L"netsh advfirewall firewall add rule name=\"" + std::wstring(kFwServer) +
            L"\" dir=in action=allow program=\"" + psnr + L"\" enable=yes profile=any >nul\r\n";
    body += L"netsh advfirewall firewall add rule name=\"" + std::wstring(kFwGame) +
            L"\" dir=in action=allow program=\"" + game + L"\" enable=yes profile=any >nul\r\n";
    std::string utf8 = narrow(body);
    if (FILE* f = _wfopen(script.c_str(), L"wb")) { fwrite(utf8.data(), 1, utf8.size(), f); fclose(f); }
    std::wstring params = L"/c \"" + script + L"\"";
    SHELLEXECUTEINFOW sei{sizeof sei};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";               // the administrator prompt
    sei.lpFile = L"cmd.exe";
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    bool asked = ShellExecuteExW(&sei) != FALSE;
    if (asked && sei.hProcess) { WaitForSingleObject(sei.hProcess, 30000); CloseHandle(sei.hProcess); }
    DeleteFileW(script.c_str());
    bool ok = fw_rules_exist();
    std::lock_guard<std::mutex> lk(g_on.m);
    g_on.fw = ok ? 1 : 0;
    g_on.fw_busy = false;
    if (!asked) { g_on.note = L"Windows didn't allow the change, so nothing was changed."; g_on.note_at = GetTickCount(); }
    return asked && ok;
}

static void fw_allow()
{
    std::thread([] { fw_allow_wait(); }).detach();
}

// Before something starts listening on the network (the server, the game):
// if the firewall rules are missing, offer to add them first, so Windows'
// own "allow this app?" question doesn't come up over the game.
static void firewall_first(const std::wstring& who, std::function<void()> then)
{
    int fw;
    { std::lock_guard<std::mutex> lk(g_on.m); fw = g_on.fw; }
    if (fw != 0) { then(); return; }
    confirm(L"Allow online play in Windows Firewall?",
            who + L" Windows asks for administrator permission once. If you choose No, Windows asks by itself "
            L"instead: tick Private and Public networks and choose Allow.",
            [then] {
                run_busy(L"Windows Firewall", L"Waiting for Windows' administrator permission...", [then] {
                    fw_allow_wait();
                    return then;
                });
            },
            then);
}

// Host: find the internet address (psnr gives it to remote players for the
// host, who plays on this PC over loopback), then start psnr.
static void upnp_open();

static void start_hosting()
{
    {
        std::lock_guard<std::mutex> lk(g_on.m);
        if (g_on.server == 1) return;
        if (psnr_running()) { g_on.server = 2; return; }
        g_on.server = 1;
        g_on.server_err.clear();
        g_on.lan = lan_ip();
    }
    std::thread([] {
        std::wstring ip;
        {
            std::lock_guard<std::mutex> lk(g_on.m);
            if (g_on.pub == 2) ip = g_on.public_ip;
            else g_on.pub = 1;
        }
        if (ip.empty()) {
            for (const wchar_t* host : {L"api.ipify.org", L"checkip.amazonaws.com"}) {
                std::wstring err;
                std::string body = http_get(host, L"/", err, L"", false);
                while (!body.empty() && (body.back() == '\n' || body.back() == '\r' || body.back() == ' ')) body.pop_back();
                if (err.empty() && valid_ipv4(body)) { ip = widen(body); break; }
            }
            std::lock_guard<std::mutex> lk(g_on.m);
            g_on.pub = ip.empty() ? 3 : 2;
            g_on.public_ip = ip;
        }

        std::wstring fail;
        if (tcp_reachable("127.0.0.1", kPsnrPort, 300)) {
            // Something already answers on the port: a server left running.
        } else if (!file_exists(psnr_exe())) {
            fail = L"online\\psnr.exe is missing. Download the release again.";
        } else {
            std::wstring cmd = quote(psnr_exe()) + L" -addr :" + std::to_wstring(kPsnrPort) +
                               L" -http 127.0.0.1:36101 -relay";
            if (!ip.empty()) cmd += L" -public-ip " + ip;
            CreateDirectoryW((g_root + L"\\out").c_str(), nullptr);
            SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
            HANDLE log = CreateFileW((g_root + L"\\out\\psnr.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ, &sa,
                                     CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            STARTUPINFOW si{};
            si.cb = sizeof si;
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdOutput = si.hStdError = log;
            PROCESS_INFORMATION pi{};
            std::vector<wchar_t> cl(cmd.begin(), cmd.end());
            cl.push_back(0);
            if (!CreateProcessW(nullptr, cl.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                                g_root.c_str(), &si, &pi)) {
                fail = L"Windows could not start online\\psnr.exe.";
            } else {
                CloseHandle(pi.hThread);
                if (!g_psnr_job) {
                    g_psnr_job = CreateJobObjectW(nullptr, nullptr);
                    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
                    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                    SetInformationJobObject(g_psnr_job, JobObjectExtendedLimitInformation, &li, sizeof li);
                }
                AssignProcessToJobObject(g_psnr_job, pi.hProcess);
                g_psnr = pi.hProcess;
                bool up = false;
                for (int i = 0; i < 20 && !up; ++i) {
                    if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) break;
                    up = tcp_reachable("127.0.0.1", kPsnrPort, 250);
                    if (!up) Sleep(150);
                }
                if (!up) fail = L"The server stopped at once: is port 36100 used by another program? See Logs (psnr.log).";
            }
            if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
        }
        {
            std::lock_guard<std::mutex> lk(g_on.m);
            g_on.server = fail.empty() ? 2 : 3;
            g_on.server_err = fail;
        }
        if (fail.empty()) upnp_open();
    }).detach();
}

// The ports the host's router forwards, opened by UPnP while hosting.
static const struct { int port; const char* proto; const char* desc; } kForward[] = {
    {kPsnrPort, "TCP", "CHD Recomp online server"},
    {kPsnrPort, "UDP", "CHD Recomp online server"},
    {kP2pPort, "UDP", "CHD Recomp game"},
};
static upnp::Gateway g_gw;
static bool g_upnp_mapped = false;   // only touched by the hosting thread and stop_hosting

static bool private_ip(const std::string& ip)
{
    unsigned a = 0, b = 0;
    if (sscanf(ip.c_str(), "%u.%u", &a, &b) != 2) return false;
    return a == 10 || (a == 192 && b == 168) || (a == 172 && (b & 0xF0) == 16) || (a == 100 && (b & 0xC0) == 64);
}

// Ask the router (UPnP) to forward the ports to this PC. Runs on the hosting thread.
static void upnp_open()
{
    std::string lan;
    { std::lock_guard<std::mutex> lk(g_on.m); g_on.upnp = 1; g_on.upnp_err.clear(); lan = narrow(g_on.lan); }
    upnp::Gateway gw;
    int state = 3;
    std::wstring err, ext;
    if (upnp::find_gateway(lan, gw)) {
        state = 2;
        for (const auto& f : kForward) {
            int r = upnp::add(gw, f.port, f.proto, f.desc);
            if (r == 0) continue;
            state = 4;
            err = r == 718 ? L"the router says port " + std::to_wstring(f.port) + L" already goes to another PC"
                : r == -1 ? L"the router didn't answer" : L"the router refused (error " + std::to_wstring(r) + L")";
            break;
        }
        if (state == 2) {
            g_gw = gw;
            g_upnp_mapped = true;
            ext = widen(upnp::external_ip(gw));
        } else {
            for (const auto& f : kForward) upnp::remove(gw, f.port, f.proto);
        }
    }
    {   // out\online.log, for support: what the router said
        std::wstring line = state == 2 ? L"UPnP: router " + widen(gw.control) + L" opened the ports for " +
                                             widen(gw.local_ip) + L", its internet address " + ext
                          : state == 3 ? L"UPnP: no router answered (UPnP off or missing)"
                                       : L"UPnP: " + err;
        if (FILE* f = _wfopen((g_root + L"\\out\\online.log").c_str(), L"ab")) {
            std::string u = narrow(line) + "\r\n";
            fwrite(u.data(), 1, u.size(), f);
            fclose(f);
        }
    }
    std::lock_guard<std::mutex> lk(g_on.m);
    g_on.upnp = state;
    g_on.upnp_err = err;
    g_on.upnp_ext = ext;
}

static void upnp_close()
{
    if (!g_upnp_mapped) return;
    for (const auto& f : kForward) upnp::remove(g_gw, f.port, f.proto);
    g_upnp_mapped = false;
    std::lock_guard<std::mutex> lk(g_on.m);
    g_on.upnp = 0;
}

static void stop_hosting()
{
    upnp_close();
    if (g_psnr) {
        TerminateProcess(g_psnr, 0);
        WaitForSingleObject(g_psnr, 3000);
        CloseHandle(g_psnr);
        g_psnr = nullptr;
    }
    std::lock_guard<std::mutex> lk(g_on.m);
    g_on.server = 0;
}

// The game, online or not. Its environment is the launcher's, so the online
// variables are set (or cleared) just before it starts.
static void set_online_env(const std::wstring& server)
{
    std::wstring name = online_get(L"Name");
    SetEnvironmentVariableW(L"PS3_NET_ONLINE", server.empty() ? nullptr : L"1");
    SetEnvironmentVariableW(L"PSNR_SERVER", server.empty() ? nullptr : server.c_str());
    SetEnvironmentVariableW(L"PS3_NP_ONLINE_ID", server.empty() || name.empty() ? nullptr : name.c_str());
    for (const wchar_t* k : {L"RPCN_SERVER", L"RPCN_USER", L"RPCN_PASSWORD", L"RPCN_TOKEN"})
        SetEnvironmentVariableW(k, nullptr);   // only play_rpcn_now sets these
}

static void play_online(const std::wstring& server)
{
    if (!game_installed()) {
        message(L"Not installed yet", L"Install the game first: choose your package under Installation, then Install.");
        return;
    }
    set_online_env(server);
    std::wstring why;
    bool ok = start_game(why);
    set_online_env(L"");
    if (!ok) { message(L"Play online", why); return; }
    g_hidden_for_game = true;
    ShowWindow(g_hwnd, SW_HIDE);
}

// "How online play works": pages, Left/Right to turn.
static std::vector<std::pair<std::wstring, std::wstring>> g_info;
static int g_info_page = 0;
static std::vector<std::pair<std::wstring, std::wstring>> g_info_links;   // About: label, address

// System > About: who makes the port, where its code is, and thanks.
static void show_about()
{
    g_info = {
        {L"Castlevania: Harmony of Despair PS3 Recomp " + version_text(),
         L"This port is made by mpolizel. The game isn't emulated: its PS3 code is translated into native "
         L"Windows code (a static recompilation) and built on your PC from your own copy of the game. No game "
         L"data or keys are included.\n\n"
         L"It is one of a series of recomps, from Super Nintendo games such as Super Castlevania IV and Donkey "
         L"Kong Country to the PS2 and the PS4. All of them, with their source code, are on GitHub at "
         L"github.com/mpolizel.\n\n"
         L"If you enjoy them, you can support the work at buymeacoffee.com/mpolizel. Thank you!"},
        {L"Thanks",
         L"•  ps3recomp, the PS3 static recompiler this port is built with, and psnr, the matchmaking server "
         L"used by Direct connection: sp00nznet and their contributors.\n"
         L"•  RPCN, the PSN stand-in made for RPCS3: RipleyTom and the RPCS3 team.\n"
         L"•  SDL2, for controllers; FFmpeg's ATRAC3 decoder, for the menu music; llvm-mingw, CMake and Ninja, "
         L"which build the game on your PC.\n"
         L"•  Everyone who reports problems and tests new versions.\n\n"
         L"Castlevania: Harmony of Despair is © Konami Digital Entertainment. This project is not affiliated "
         L"with Konami or Sony."},
    };
    g_info_page = 0;
    g_info_links = {{L"Source code on GitHub", L"https://github.com/mpolizel"},
                    {L"Buy me a coffee", L"https://buymeacoffee.com/mpolizel"}};
    g_mode = Mode::Info;
}

static void show_online_help()
{
    g_info = {
        {L"Direct connection: how it works",
         L"One player hosts: their PC runs a small server (included with the launcher) that puts players "
         L"together, as PSN did. Everyone else joins with the host's address. Once a team forms, the game "
         L"talks directly between the PCs.\n\n"
         L"•  Up to 6 players, in the game's Online Play.\n"
         L"•  Everyone needs the same version of this launcher.\n"
         L"•  Every player needs a different online name (Online > Direct connection > Your online name).\n"
         L"•  Your saves and progress are your own, as on the PS3."},
        {L"Hosting",
         L"1.  Online > Direct connection > Host a game. The server starts and the panel shows your address.\n"
         L"2.  Send that address to your friends (copy it with X / C).\n"
         L"3.  Choose Play as host (Enter / A).\n"
         L"4.  In the game: Online Play > Co-op Mode or Survival Mode, Create a Team, then Create Team.\n"
         L"5.  Your friends use Quick Match and land in your team. Invitations don't work yet.\n"
         L"6.  When everyone is in: Finalize Team, everyone chooses Ready, and you Start the Game.\n\n"
         L"The server keeps running while the launcher is open; Stop hosting (in the same list) ends it."},
        {L"Your router (only the host)",
         L"Friends over the internet need the host's router to let them in. The launcher asks the router to "
         L"do it by itself (UPnP), and the Host panel says whether it worked. If it didn't, open the router's "
         L"page (often 192.168.0.1 or 192.168.1.1), find Port forwarding, Virtual server or NAT, and forward "
         L"these to the host PC's network address (the Host panel shows it), or turn UPnP on there:\n\n"
         L"•  TCP and UDP 36100   (the server)\n"
         L"•  UDP 3658   (the game)\n\n"
         L"Players who join don't change anything in their routers. Players in the same house use the host's "
         L"network address instead and need no forwarding.\n"
         L"If forwarding doesn't help, your provider may share one internet address between customers "
         L"(CGNAT): then use a VPN such as Tailscale, ZeroTier or Radmin VPN, and give friends the VPN address."},
        {L"Windows Firewall",
         L"Windows blocks programs that wait for connections until you allow them.\n\n"
         L"•  Easiest: Windows Firewall in this list (or Y / F on the Host panel). Windows asks for administrator "
         L"permission once, and the server and the game are allowed on every network. It also removes a block "
         L"left by choosing Cancel at Windows' own question before.\n"
         L"•  Or, when Windows asks on its own the first time, tick both Private and Public networks and choose "
         L"Allow.\n\n"
         L"The host needs it for the server and the game; players who join need it for the game."},
        {L"Joining a friend",
         L"1.  Online > Direct connection > Join a friend.\n"
         L"2.  Type the host's IP address, or paste it (Ctrl+V, or X on a controller), for example "
         L"203.0.113.7. Only the IP: the launcher adds the rest.\n"
         L"3.  The launcher checks that the host's server answers, then starts the game.\n"
         L"4.  In the game: Online Play > the host's mode (Co-op or Survival) > Quick Match.\n\n"
         L"If the server doesn't answer: check the address, and that the host's server is running, their router "
         L"forwards the ports (page 3), and their Windows Firewall allows the server."},
    };
    g_info_page = 0;
    g_info_links.clear();
    g_mode = Mode::Info;
}

static void open_host()
{
    if (!game_installed()) {
        message(L"Not installed yet", L"Install the game first: choose your package under Installation, then Install.");
        return;
    }
    if (psnr_running()) { g_mode = Mode::Host; return; }
    firewall_first(L"The server and the game have to be reachable from the network.", [] {
        start_hosting();
        fw_check();
        g_mode = Mode::Host;
    });
}

static void host_play()
{
    int st;
    { std::lock_guard<std::mutex> lk(g_on.m); st = g_on.server; }
    if (st != 2) { online_note(st == 3 ? L"The server isn't running: see the line at the top." : L"The server is still starting..."); return; }
    g_mode = Mode::Menu;
    play_online(L"127.0.0.1:" + std::to_wstring(kPsnrPort));
}

static void host_copy()
{
    std::wstring ip;
    {
        std::lock_guard<std::mutex> lk(g_on.m);
        ip = g_on.pub == 2 ? g_on.public_ip : g_on.lan;
    }
    if (ip.empty()) { online_note(L"There's no address to copy yet."); return; }
    set_clipboard(ip);
    online_note(L"Copied " + ip + L": paste it to your friends.");
}

// A line of text typed, or pasted. With a controller only pasting works,
// so X pastes.
struct TextEntry {
    std::wstring title, help, value, allowed;   // allowed: the characters it takes; empty: any printable ASCII
    size_t max = 64;
    std::function<void(const std::wstring&)> ok;
    bool secret = false;                        // a password: drawn as dots
};
static TextEntry g_te;

static void text_entry(const std::wstring& title, const std::wstring& help, const std::wstring& value,
                       const std::wstring& allowed, size_t max, std::function<void(const std::wstring&)> ok,
                       bool secret = false)
{
    g_te = {title, help, value, allowed, max, std::move(ok), secret};
    g_mode = Mode::Text;
}

static void text_type(const std::wstring& s)
{
    for (wchar_t ch : s)
        if (g_te.value.size() < g_te.max && ch >= 32 &&
            (g_te.allowed.empty() ? ch < 127 : g_te.allowed.find(ch) != std::wstring::npos))
            g_te.value += ch;
}

// Waiting on a background check, with a line saying what for.
static std::mutex g_busy_m;
static std::function<void()> g_busy_then;
static std::atomic<bool> g_busy_done{false};

static void run_busy(const std::wstring& title, const std::wstring& text, std::function<std::function<void()>()> work)
{
    g_msg_title = title;
    g_msg_text = text;
    g_busy_done = false;
    g_mode = Mode::Busy;
    std::thread([work] {
        std::function<void()> then = work();
        { std::lock_guard<std::mutex> lk(g_busy_m); g_busy_then = then; }
        g_busy_done = true;
    }).detach();
}

static void poll_busy()
{
    if (g_mode != Mode::Busy || !g_busy_done) return;
    std::function<void()> then;
    { std::lock_guard<std::mutex> lk(g_busy_m); then = std::move(g_busy_then); }
    g_mode = Mode::Menu;
    if (then) then();
}

static const wchar_t kAddrChars[] = L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:";
static const wchar_t kNameChars[] = L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_";

static void join()
{
    if (!game_installed()) {
        message(L"Not installed yet", L"Install the game first: choose your package under Installation, then Install.");
        return;
    }
    text_entry(L"Join a friend",
               L"The host's IP address, as their Host panel shows it, for example 203.0.113.7.",
               online_get(L"Server"), kAddrChars, 80, [](const std::wstring& v) {
        std::wstring a = trim(v);
        if (a.empty()) return;
        std::wstring host = a;
        int port = kPsnrPort;
        size_t colon = a.rfind(L':');
        if (colon != std::wstring::npos) {
            host = a.substr(0, colon);
            port = _wtoi(a.c_str() + colon + 1);
            if (port <= 0 || port > 65535 || host.empty()) {
                message(L"Join a friend", L"That address isn't right: type only the host's IP address, such as 203.0.113.7.");
                return;
            }
        }
        online_set(L"Server", a);
        run_busy(L"Join a friend", L"Checking that the server at " + a + L" answers...", [a, host, port] {
            bool ok = tcp_reachable(narrow(host), port, 5000);
            return std::function<void()>([a, ok] {
                if (ok) {
                    firewall_first(L"The game has to be reachable by the other players.", [a] { play_online(a); });
                    return;
                }
                message(L"The server doesn't answer",
                        L"Nothing answered at " + a + L". Check the address, and ask the host to check that "
                        L"Host a game is open, their router forwards the ports to their PC, and the "
                        L"Windows Firewall allows the server. (Online > Direct connection > How it works)");
            });
        });
    });
}

static void edit_name()
{
    text_entry(L"Your online name",
               L"3 to 16 letters, digits, - or _, starting with a letter. Every player in a game needs a different "
               L"one. Leave it empty to use your Windows user name.",
               online_get(L"Name"), kNameChars, 16, [](const std::wstring& v) {
        std::wstring n = trim(v);
        if (!n.empty() && (n.size() < 3 || !iswalpha(n[0]))) {
            message(L"Your online name", L"That name won't work: it needs 3 to 16 characters and must start with a letter.");
            return;
        }
        online_set(L"Name", n);
    });
}

// ------------------------------------------------------------- RPCN
// RPCN (github.com/RipleyTom/rpcn) is the PSN stand-in RPCS3 uses. The game
// logs in to it itself (ps3recomp's libs/network/rpcn); this keeps the
// account in launcher.ini [RPCN], with the password and the email token
// encrypted for this Windows user (DPAPI), checks the login before the game
// starts, and passes the account to the game in its environment.

static const wchar_t kRpcnDefault[] = L"np.rpcs3.net";
static const wchar_t kEmailChars[] = L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_+@";
static const wchar_t kTokenChars[] = L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

static std::wstring rpcn_get(const wchar_t* key)
{
    wchar_t buf[1024] = {};
    GetPrivateProfileStringW(L"RPCN", key, L"", buf, 1024, g_ini.c_str());
    return buf;
}

static void rpcn_put(const wchar_t* key, const std::wstring& v)
{
    WritePrivateProfileStringW(L"RPCN", key, v.empty() ? nullptr : v.c_str(), g_ini.c_str());
}

// DPAPI: only this Windows user on this PC can read it back.
static std::wstring protect(const std::string& s)
{
    if (s.empty()) return L"";
    DATA_BLOB in{(DWORD)s.size(), (BYTE*)s.data()}, out{};
    if (!CryptProtectData(&in, L"CHD Recomp RPCN", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return L"";
    DWORD n = 0;
    std::wstring b64;
    if (CryptBinaryToStringW(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, nullptr, &n)) {
        b64.resize(n);
        CryptBinaryToStringW(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, &b64[0], &n);
        b64.resize(n);
    }
    LocalFree(out.pbData);
    return b64;
}

static std::string unprotect(const std::wstring& b64)
{
    if (b64.empty()) return "";
    DWORD n = 0;
    if (!CryptStringToBinaryW(b64.c_str(), 0, CRYPT_STRING_BASE64, nullptr, &n, nullptr, nullptr)) return "";
    std::vector<BYTE> raw(n);
    if (!CryptStringToBinaryW(b64.c_str(), 0, CRYPT_STRING_BASE64, raw.data(), &n, nullptr, nullptr)) return "";
    DATA_BLOB in{n, raw.data()}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return "";
    std::string s((const char*)out.pbData, out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return s;
}

static std::wstring rpcn_server() { std::wstring s = trim(rpcn_get(L"Server")); return s.empty() ? kRpcnDefault : s; }

static void rpcn_split(const std::wstring& server, std::string& host, uint16_t& port)
{
    host = narrow(server);
    port = RPCN_DEFAULT_PORT;
    size_t colon = host.rfind(':');
    if (colon != std::string::npos) {
        int p = atoi(host.c_str() + colon + 1);
        if (p > 0 && p < 65536) port = (uint16_t)p;
        host.resize(colon);
    }
}

// The account being set up, between one text entry and the next.
static struct { std::wstring user; std::string pass, email; } g_acct;

static bool rpcn_ready() { return !rpcn_get(L"User").empty() && !rpcn_get(L"Password").empty(); }

static void rpcn_ask_token(std::function<void(const std::string&)> then);

// Log in as g_acct with token (may be empty), on a background thread, then
// either keep the account or say what went wrong. A server that emails a
// token asks for it here (the first login needs it).
static void rpcn_login(const std::string& token, std::function<void()> after)
{
    std::wstring user = g_acct.user, server = rpcn_server();
    std::string pass = g_acct.pass;
    run_busy(L"RPCN", L"Logging in to " + server + L" as " + user + L"...", [=] {
        std::string host;
        uint16_t port;
        rpcn_split(server, host, port);
        char err[200] = "";
        int r = rpcn_account(host.c_str(), port, RPCN_ACCOUNT_LOGIN, narrow(user).c_str(), pass.c_str(),
                             token.c_str(), nullptr, err, sizeof err);
        std::wstring why = widen(err);
        return std::function<void()>([=] {
            if (r == 1) {
                rpcn_put(L"User", user);
                rpcn_put(L"Password", protect(pass));
                rpcn_put(L"Token", protect(token));
                if (after) after();
                return;
            }
            if (r == -RPCN_E_LOGIN_TOKEN) {
                rpcn_ask_token([after](const std::string& t) { rpcn_login(t, after); });
                return;
            }
            message(L"Couldn't log in", r == 0 ? L"RPCN didn't answer: " + why + L". Check your internet "
                    L"connection, and Online > RPCN > Server." : L"RPCN said: " + why + L".");
        });
    });
}

static void rpcn_ask_token(std::function<void(const std::string&)> then)
{
    text_entry(L"Your RPCN token",
               L"This account needs the token RPCN emailed when it was created. Type it or paste it here. "
               L"No email? Look in spam, or use Account > Send the token again.",
               L"", kTokenChars, 64, [then](const std::wstring& v) {
        std::wstring t = trim(v);
        if (!t.empty()) then(narrow(t));
    });
}

static bool rpcn_name_ok(const std::wstring& n)
{
    if (n.size() < 3 || n.size() > 16 || !iswalpha(n[0])) {
        message(L"RPCN account", L"Account names have 3 to 16 letters, digits, - or _, and start with a letter.");
        return false;
    }
    return true;
}

static void rpcn_logged_in()
{
    message(L"RPCN", L"You're logged in as " + rpcn_get(L"User") + L". Choose Play online to start.");
}

static void rpcn_log_in()
{
    text_entry(L"Log in to RPCN", L"Your RPCN account name. It's also your name in the game.",
               rpcn_get(L"User"), kNameChars, 16, [](const std::wstring& v) {
        g_acct.user = trim(v);
        if (!rpcn_name_ok(g_acct.user)) return;
        text_entry(L"Password", L"The password of " + g_acct.user + L".", L"", L"", 64, [](const std::wstring& p) {
            if (p.empty()) return;
            g_acct.pass = narrow(p);
            rpcn_login("", rpcn_logged_in);
        }, true);
    });
}

static void rpcn_create()
{
    text_entry(L"Create an RPCN account",
               L"Pick a name: 3 to 16 letters, digits, - or _, starting with a letter. It's also your name in the game.",
               L"", kNameChars, 16, [](const std::wstring& v) {
        g_acct.user = trim(v);
        if (!rpcn_name_ok(g_acct.user)) return;
        text_entry(L"Password", L"A password for " + g_acct.user + L". Don't reuse one from another site.",
                   L"", L"", 64, [](const std::wstring& p) {
            if (p.size() < 4) { message(L"Password", L"Use at least 4 characters."); return; }
            g_acct.pass = narrow(p);
            text_entry(L"Email", L"RPCN emails a token to confirm the account, and uses the address if you "
                       L"forget the password.", L"", kEmailChars, 100, [](const std::wstring& e) {
                g_acct.email = narrow(trim(e));
                if (g_acct.email.find('@') == std::string::npos) { message(L"Email", L"That's not an email address."); return; }
                std::wstring server = rpcn_server(), user = g_acct.user;
                std::string pass = g_acct.pass, email = g_acct.email;
                run_busy(L"RPCN", L"Creating " + user + L" on " + server + L"...", [=] {
                    std::string host;
                    uint16_t port;
                    rpcn_split(server, host, port);
                    char err[200] = "";
                    int r = rpcn_account(host.c_str(), port, RPCN_ACCOUNT_CREATE, narrow(user).c_str(),
                                         pass.c_str(), nullptr, email.c_str(), err, sizeof err);
                    std::wstring why = widen(err);
                    return std::function<void()>([=] {
                        if (r != 1) {
                            message(L"Couldn't create the account", r == 0 ? L"RPCN didn't answer: " + why + L"."
                                                                           : L"RPCN said: " + why + L".");
                            return;
                        }
                        rpcn_login("", rpcn_logged_in);   // asks for the token if the server sent one
                    });
                });
            });
        }, true);
    });
}

static void rpcn_resend_now()
{
    std::wstring server = rpcn_server(), user = g_acct.user;
    std::string pass = g_acct.pass;
    run_busy(L"RPCN", L"Asking " + server + L" to email the token again...", [=] {
        std::string host;
        uint16_t port;
        rpcn_split(server, host, port);
        char err[200] = "";
        int r = rpcn_account(host.c_str(), port, RPCN_ACCOUNT_RESEND_TOKEN, narrow(user).c_str(), pass.c_str(),
                             nullptr, nullptr, err, sizeof err);
        std::wstring why = widen(err);
        return std::function<void()>([=] {
            message(L"RPCN", r == 1 ? L"Sent: look for RPCN's email, then use Account > Log in and type the token when asked."
                                    : L"It didn't work: " + why + L".");
        });
    });
}

// Asks for the name and password: an account is only saved after its first
// login, and that login is what needs the token.
static void rpcn_resend_token()
{
    text_entry(L"Send the token again", L"The name of the RPCN account whose token never came.",
               g_acct.user.empty() ? rpcn_get(L"User") : g_acct.user, kNameChars, 16, [](const std::wstring& v) {
        g_acct.user = trim(v);
        if (!rpcn_name_ok(g_acct.user)) return;
        text_entry(L"Password", L"The password of " + g_acct.user + L".", L"", L"", 64, [](const std::wstring& p) {
            if (p.empty()) return;
            g_acct.pass = narrow(p);
            rpcn_resend_now();
        }, true);
    });
}

static void play_rpcn_now()
{
    std::wstring server = rpcn_server();
    std::string host;
    uint16_t port;
    rpcn_split(server, host, port);
    std::wstring addr = widen(host) + L":" + std::to_wstring(port);
    std::string pass = unprotect(rpcn_get(L"Password")), token = unprotect(rpcn_get(L"Token"));
    SetEnvironmentVariableW(L"PS3_NET_ONLINE", L"1");
    SetEnvironmentVariableW(L"RPCN_SERVER", addr.c_str());
    SetEnvironmentVariableW(L"RPCN_USER", rpcn_get(L"User").c_str());
    SetEnvironmentVariableW(L"RPCN_PASSWORD", widen(pass).c_str());
    SetEnvironmentVariableW(L"RPCN_TOKEN", token.empty() ? nullptr : widen(token).c_str());
    SecureZeroMemory(&pass[0], pass.size());
    std::wstring why;
    bool ok = start_game(why);
    set_online_env(L"");   // clears all of it again
    if (!ok) { message(L"Play online", why); return; }
    g_hidden_for_game = true;
    ShowWindow(g_hwnd, SW_HIDE);
}

// Play online: check the login first, so a wrong password or a missing token
// is said here rather than the game quietly staying offline.
static void rpcn_play()
{
    if (!game_installed()) {
        message(L"Not installed yet", L"Install the game first: choose your package under Installation, then Install.");
        return;
    }
    if (!rpcn_ready()) {
        message(L"RPCN", L"Set up your account first: Online > RPCN > Account (log in, or create one; it's free).");
        return;
    }
    g_acct.user = rpcn_get(L"User");
    g_acct.pass = unprotect(rpcn_get(L"Password"));
    if (g_acct.pass.empty()) {
        message(L"RPCN", L"The saved password can't be read on this Windows account: log in again under Account.");
        return;
    }
    rpcn_login(unprotect(rpcn_get(L"Token")), [] {
        firewall_first(L"The game has to be reachable by the other players.", [] { play_rpcn_now(); });
    });
}

static void rpcn_edit_server()
{
    text_entry(L"RPCN server",
               L"Leave it empty for RPCS3's server (np.rpcs3.net). For another one: its address, and :port if "
               L"it isn't 31313.", rpcn_get(L"Server"), kAddrChars, 80, [](const std::wstring& v) {
        std::wstring s = trim(v);
        if (s == kRpcnDefault) s.clear();
        if (s != trim(rpcn_get(L"Server"))) {
            rpcn_put(L"Server", s);
            // An account lives on one server.
            rpcn_put(L"User", L"");
            rpcn_put(L"Password", L"");
            rpcn_put(L"Token", L"");
        }
    });
}

static void show_rpcn_help()
{
    g_info = {
        {L"RPCN: how it works",
         L"RPCN is a free stand-in for PSN, made for the RPCS3 emulator and run by its developers. With an RPCN "
         L"account you play with anyone else using this launcher, without hosting anything or swapping "
         L"addresses.\n\n"
         L"•  Up to 6 players, in the game's Online Play: Quick Match and team lists work as on PSN.\n"
         L"•  The server only puts players together; the game then talks directly between the PCs.\n"
         L"•  Your RPCN name is your name in the game.\n"
         L"•  Players on RPCS3 itself are in a different list: the two can't play together."},
        {L"Your account",
         L"Online > RPCN > Account:\n\n"
         L"•  Create a new account: a name, a password and your email. RPCN emails a token; the launcher asks "
         L"for it at the first login.\n"
         L"•  Log in with an account you already have (from RPCS3, for example).\n\n"
         L"The password and the token stay in launcher.ini encrypted, readable only by your Windows account. "
         L"Forget this account removes them."},
        {L"Playing",
         L"1.  Online > RPCN > Play online. The launcher checks the login, then starts the game.\n"
         L"2.  In the game: Online Play > Co-op Mode or Survival Mode.\n"
         L"3.  One player creates a team; the others use Quick Match, or pick it from the list.\n\n"
         L"No router changes are needed in most homes: both PCs open the way to each other by themselves. "
         L"If players can't connect, allow the game in Windows Firewall (Online > RPCN > Windows Firewall). "
         L"Some providers' networks (CGNAT) still block it: then use Direct connection over a VPN."},
    };
    g_info_page = 0;
    g_info_links.clear();
    g_mode = Mode::Info;
}

static Item firewall_item()
{
    return with_value({L"Windows Firewall", 0xEA18, [] {
        std::lock_guard<std::mutex> lk(g_on.m);
        if (g_on.fw == 1) return std::wstring(L"Allowed: the game (and the server, when you host) can be reached");
        if (g_on.fw == 0) return std::wstring(L"Not allowed yet: choose to allow the game (asks for administrator permission)");
        return std::wstring(L"Checking...");
    }, [] {
        confirm(L"Allow in Windows Firewall?",
                L"Windows will ask for administrator permission, then the online server and the game are "
                L"allowed on every network. Rules Windows made for them before, including a block, are replaced.",
                fw_allow);
    }}, [] {
        std::lock_guard<std::mutex> lk(g_on.m);
        return std::wstring(g_on.fw == 1 ? L"Allowed" : g_on.fw == 0 ? L"Not allowed" : L"");
    });
}

static std::vector<Item> rpcn_account_items()
{
    return {
        {L"Log in", 0xE77B, [] {
            return std::wstring(L"With an RPCN account you already have, from RPCS3 for example");
        }, rpcn_log_in},
        {L"Create a new account", 0xE8FA, [] {
            return L"Free: a name, a password and your email, on " + rpcn_server();
        }, rpcn_create},
        {L"Send the token again", 0xE715, [] {
            return std::wstring(L"For a new account whose email with the token never came");
        }, rpcn_resend_token},
        {L"Forget this account", 0xE74D, [] {
            std::wstring u = rpcn_get(L"User");
            return u.empty() ? std::wstring(L"No account saved") : L"Removes " + u + L" and its password from this PC";
        }, [] {
            if (rpcn_get(L"User").empty()) { message(L"RPCN", L"No account is saved."); return; }
            confirm(L"Forget this account?", L"The name, password and token are removed from this PC. "
                    L"The account itself stays on the server.", [] {
                rpcn_put(L"User", L"");
                rpcn_put(L"Password", L"");
                rpcn_put(L"Token", L"");
            });
        }},
    };
}

static std::vector<Item> rpcn_items()
{
    return {
        {L"Play online", 0xE768, [] {
            return rpcn_ready() ? L"Start the game logged in to RPCN as " + rpcn_get(L"User")
                                : std::wstring(L"Set up your account first (Account, below)");
        }, rpcn_play},
        with_value({L"Account", 0xE77B, [] {
            std::wstring u = rpcn_get(L"User");
            return u.empty() ? std::wstring(L"Not set up: log in, or create an account (it's free)")
                             : L"Logged in as " + u + L" on " + rpcn_server();
        }, [] { open_sub(L"Account", rpcn_account_items()); }}, [] {
            std::wstring u = rpcn_get(L"User");
            return u.empty() ? std::wstring(L"Not set up") : u;
        }),
        with_value({L"Server", 0xE968, [] {
            return std::wstring(L"The RPCN server to use: RPCS3's own (np.rpcs3.net) unless you run another");
        }, rpcn_edit_server}, [] { return rpcn_server(); }),
        firewall_item(),
        {L"How RPCN works", 0xE897, [] {
            return std::wstring(L"The account, playing, and what to do if players can't connect");
        }, show_rpcn_help},
    };
}

static std::vector<Item> direct_items()
{
    return {
        {L"How it works", 0xE897, [] {
            return std::wstring(L"Hosting, joining, your router and Windows Firewall, step by step");
        }, show_online_help},
        {L"Host a game", 0xE968, [] {
            std::lock_guard<std::mutex> lk(g_on.m);
            if (g_on.server == 2 && g_on.pub == 2)
                return L"Hosting: friends join at " + g_on.public_ip + L". Open the panel to play";
            return std::wstring(L"Runs the server on this PC and shows the address to give your friends");
        }, open_host},
        {L"Join a friend", 0xE8FA, [] {
            std::wstring s = online_get(L"Server");
            return s.empty() ? std::wstring(L"Play in a friend's game: you need the address their Host panel shows")
                             : L"Play in a friend's game. Last address: " + s;
        }, join},
        with_value({L"Your online name", 0xE77B, [] {
            std::wstring n = online_get(L"Name");
            return n.empty() ? std::wstring(L"Not set: the game uses your Windows user name. Each player needs a different one")
                             : std::wstring(L"Each player in a game needs a different name");
        }, edit_name}, [] {
            std::wstring n = online_get(L"Name");
            return n.empty() ? std::wstring(L"Not set") : n;
        }),
        firewall_item(),
        {L"Stop hosting", 0xE71A, [] {
            return psnr_running() ? std::wstring(L"Stops the server on this PC: players still in your game are disconnected")
                                  : std::wstring(L"The server isn't running");
        }, [] {
            if (!psnr_running()) { message(L"Stop hosting", L"The server isn't running."); return; }
            confirm(L"Stop hosting?", L"Players in your game are disconnected.", stop_hosting);
        }},
    };
}

static void build_menu()
{
    g_cats.clear();
    g_cats.push_back({L"Game", 0xE7FC, {
        {L"Play", 0xE768, [] {
            return game_installed() ? std::wstring(L"Start Castlevania: Harmony of Despair")
                                    : std::wstring(L"Install the game first");
        }, play, true},
        {L"Edition", 0xE946, [] {
            return full_licence() ? std::wstring(L"Full version")
                                  : std::wstring(L"Trial: add your .rap licence under Licences for the full game");
        }, [] { goto_category(L"Licences"); }},
        {L"Import a save", 0xE8B5, [] {
            return std::wstring(L"Continue from RPCS3: pick its folder or the save's folder");
        }, import_save},
    }});
    g_cats.push_back({L"Online", 0xE774, {
        {L"RPCN", 0xE753, [] {
            std::wstring u = rpcn_get(L"User");
            return u.empty() ? std::wstring(L"Play with anyone through RPCN, the free PSN stand-in: no hosting, no addresses")
                             : L"Play with anyone through RPCN   ·   logged in as " + u;
        }, [] { open_sub(L"RPCN", rpcn_items()); }},
        {L"Direct connection", 0xE968, [] {
            return std::wstring(L"One player hosts on their PC; friends join with the host's address");
        }, [] { open_sub(L"Direct connection", direct_items()); }},
    }});
    g_cats.push_back({L"Licences", 0xE8D7, {
        {L"Add DLC", 0xE7B8, [] {
            return std::wstring(L"A DLC's zip with its .pkg and its .rap licence, or the .pkg with the .rap beside it");
        }, add_dlc},
        {L"Add licence", 0xE710, [] {
            return std::wstring(L"Your .rap file for the full game (UP0101-NPUB30505_00-CVHDZDLCZUNLOCKZ.rap)");
        }, add_licence},
        {L"Installed licences", 0xE8A5, [] {
            int n = dlc_licences();
            return std::wstring(full_licence() ? L"Full version" : L"Trial") + L", " +
                   (n == 0 ? std::wstring(L"no DLC") : std::to_wstring(n) + L" DLC");
        }, [] { open_path(g_root + L"\\licenses"); }},
    }});
    g_cats.push_back({L"Installation", 0xE7B8, {
        {L"Game package", 0xE8B7, [] {
            std::wstring p = ini_get(L"Package");
            return p.empty() ? std::wstring(L"Choose your PSN package (.pkg)") : base_name(p);
        }, choose_package},
        {L"Install", 0xE896, [] {
            return game_installed() ? std::wstring(L"Installed. Choose to build it again from your package")
                                    : std::wstring(L"Builds the game on this PC: about 15 to 30 minutes, once");
        }, [] {
            if (game_installed())
                confirm(L"Install again?", L"The game is already installed. Build it again from your package?", do_install);
            else
                do_install();
        }},
        {L"Verify installation", 0xE73E, [] {
            return std::wstring(L"Finishes or repairs an interrupted installation");
        }, do_install},
    }});
    {
        Category set{L"Settings", 0xE713, {}};
        if (g_overlay)
            set.items.push_back({L"Back to game", 0xE768, [] {
                return std::wstring(L"Close the settings and return to the game (Esc / B)");
            }, back_to_game});
        // Grouped as on the PS3 (Display Settings, Sound Settings, ...): each
        // group is a sub-list, each setting shows its value on the right and
        // opens its choices beside it.
        auto group = [](std::initializer_list<const wchar_t*> sections) {
            std::vector<Item> items;
            for (size_t i = 0; i < g_settings.size(); ++i) {
                bool in = false;
                for (const wchar_t* sec : sections) in |= wcscmp(g_settings[i].section, sec) == 0;
                if (!in) continue;
                items.push_back(with_value({g_settings[i].label, g_settings[i].icon, [i] {
                    return std::wstring(g_settings[i].help);
                }, [i] { open_choice((int)i); }}, [i] {
                    const Setting& s = g_settings[i];
                    return s.values[setting_index(s)].second;
                }));
            }
            return items;
        };
        set.items.push_back({L"Display", 0xE7F4, [] {
            return std::wstring(L"Screen, window size, resolution and VSync");
        }, [group] { open_sub(L"Display", group({L"Display"})); }});
        set.items.push_back({L"Sound", 0xE767, [] {
            return std::wstring(L"The game's volume");
        }, [group] { open_sub(L"Sound", group({L"Audio"})); }});
        set.items.push_back({L"Interface", 0xE771, [] {
            return std::wstring(L"Show FPS, Esc in the game, and the menu's colour scheme");
        }, [group] { open_sub(L"Interface", group({L"Interface", L"Launcher"})); }});
        set.items.push_back({L"Game", 0xE7FC, [] {
            return std::wstring(L"Optional fixes to the game itself");
        }, [group] { open_sub(L"Game", group({L"Game"})); }});
        set.items.push_back({L"Controls", 0xE765, [] {
            return std::wstring(L"Which device each player uses, and the keyboard's keys and each controller's "
                                L"buttons. In the game: F1 settings, F11 or Alt+Enter fullscreen.");
        }, open_controls});
        g_cats.insert(g_cats.begin() + 1, set);
    }
    g_cats.push_back({L"System", 0xE770, {
        {L"Game folder", 0xE838, [] { return g_root; }, [] { open_path(g_root); }},
        {L"Logs", 0xE8A5, [] { return std::wstring(L"The game's and the installer's logs"); },
         [] { CreateDirectoryW((g_root + L"\\out").c_str(), nullptr); open_path(g_root + L"\\out"); }},
        {L"Check for updates", 0xE895, [] {
            std::wstring v = update_available();
            if (!v.empty() && (v[0] == L'v' || v[0] == L'V')) v = v.substr(1);
            if (!v.empty()) return L"Version " + v + L" is available: see what's new and update";
            return L"Installed: " + version_text() + L". Your saves, settings, licences and DLC are kept.";
        }, open_update},
        {L"Support the project", 0xEB51, [] { return std::wstring(L"buymeacoffee.com/mpolizel"); },
         [] { open_path(L"https://buymeacoffee.com/mpolizel"); }},
        {L"About", 0xE946, [] {
            return L"Who makes this port, its source code, and thanks. Version " + version_text() + L".";
        }, show_about},
        {L"Quit", 0xE7E8, [] { return std::wstring(L"Close the launcher"); }, [] { PostMessageW(g_hwnd, WM_CLOSE, 0, 0); }},
    }});
    if (!game_installed()) goto_category(L"Installation");
    fw_check();
}

// ------------------------------------------------------------- menu music
//
// As the PS3 plays a game's SND0 while its icon is selected: the game's title
// music fades in a moment after Play is selected (with the game's background)
// and fades out when the selection moves, the game starts or the launcher
// loses the focus; the next time it starts from the beginning again. It is the
// game's own track (USRDIR/data/sound/bgm_001/title_dhd.msf: MSF, ATRAC3 joint
// stereo, 48 kHz) read from the installed copy, decoded once with ps3recomp's
// ATRAC3 decoder and played through waveOut. Settings > Sound > Menu music
// turns it off; the game's Volume setting scales it.
//
// The loop: the music repeats every 2880062 samples (60 s), and the repeat
// holds up to about sample 3015000, where the file's tail starts to differ;
// both measured by cross-correlating the decoded track with itself (the MSF
// header's loop fields don't match what the music does). Playback runs to
// kLoopEnd and goes back kLoopLen samples, crossfading the last 20 ms.

namespace music {
constexpr long kLoopLen = 2880062, kLoopEnd = 3015000, kXfade = 960, kFrames = 2400;
static std::atomic<float> g_target{0};   // 0..1, set by the menu every frame
static std::atomic<ULONGLONG> g_beat{0};   // when it was last set: a menu that stops
                                           // drawing (hidden for the game) means silence
static bool g_started = false;

static bool load(std::vector<int16_t>& pcm)
{
    std::wstring p = g_root + L"\\game\\base\\USRDIR\\data\\sound\\bgm_001\\title_dhd.msf";
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return false;
    std::vector<uint8_t> d;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len > 0 && len < (16 << 20)) { d.resize((size_t)len); d.resize(fread(d.data(), 1, d.size(), f)); }
    fclose(f);
    auto be32 = [&](size_t o) { return (uint32_t)d[o] << 24 | (uint32_t)d[o + 1] << 16 | (uint32_t)d[o + 2] << 8 | d[o + 3]; };
    if (d.size() < 0x40 || memcmp(d.data(), "MSF", 3) != 0) return false;
    uint32_t codec = be32(4), ch = be32(8), size = be32(12), rate = be32(16);
    if (codec != 4 || ch != 2 || rate != 48000) return false;   // ATRAC3 LP, as this track is
    int ba = 0x60 * 2;
    const uint8_t extra[14] = {1, 0, 0, 0x10, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0};   // WAV-style: joint stereo
    ATRAC3Context* dec = atrac3_alloc(2, &ba, extra, sizeof extra);
    if (!dec) return false;
    float l[4096], r[4096];
    float* out[2] = {l, r};
    size_t end = std::min(d.size(), (size_t)0x40 + size);
    for (size_t o = 0x40; o + ba <= end; o += ba) {
        int n = 0;
        if (atrac3_decode_frame(dec, out, &n, &d[o], ba) < 0) { n = 1024; std::fill(l, l + n, 0.0f); std::fill(r, r + n, 0.0f); }
        for (int i = 0; i < n; ++i) {
            pcm.push_back((int16_t)std::clamp(l[i] * 32767.0f, -32768.0f, 32767.0f));
            pcm.push_back((int16_t)std::clamp(r[i] * 32767.0f, -32768.0f, 32767.0f));
        }
    }
    atrac3_free(dec);
    return pcm.size() / 2 > 48000;
}

static void run()
{
    std::vector<int16_t> pcm;
    if (!load(pcm)) return;
    const long n = (long)(pcm.size() / 2);
    const bool loops = n > kLoopEnd && kLoopEnd > kLoopLen;
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = 48000;
    wf.wBitsPerSample = 16; wf.nBlockAlign = 4; wf.nAvgBytesPerSec = 48000 * 4;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWAVEOUT wo = nullptr;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) return;
    static int16_t bufs[4][kFrames * 2];
    WAVEHDR hdr[4] = {};
    long pos = 0;
    float gain = 0;
    auto fill = [&](int16_t* o) {
        const float tg = GetTickCount64() - g_beat.load() < 400 ? g_target.load() : 0.0f;
        if (tg == 0 && gain < 1e-4f) {   // silent: next time from the top
            gain = 0;
            pos = 0;
            std::fill(o, o + kFrames * 2, (int16_t)0);
            return;
        }
        for (long i = 0; i < kFrames; ++i) {
            gain += (tg - gain) * 0.00005f;   // ~0.4 s fades
            for (int c = 0; c < 2; ++c) {
                float v = pcm[pos * 2 + c];
                if (loops && pos >= kLoopEnd - kXfade) {
                    float t = (float)(pos - (kLoopEnd - kXfade)) / kXfade;
                    v = v * (1 - t) + pcm[(pos - kLoopLen) * 2 + c] * t;
                }
                o[i * 2 + c] = (int16_t)std::clamp(v * gain, -32768.0f, 32767.0f);
            }
            if (++pos >= (loops ? kLoopEnd : n)) pos = loops ? pos - kLoopLen : 0;
        }
    };
    for (int k = 0; k < 4; ++k) {
        hdr[k].lpData = (LPSTR)bufs[k];
        hdr[k].dwBufferLength = kFrames * 4;
        waveOutPrepareHeader(wo, &hdr[k], sizeof hdr[k]);
        fill(bufs[k]);
        waveOutWrite(wo, &hdr[k], sizeof hdr[k]);
    }
    for (;;) {
        WaitForSingleObject(ev, 200);
        for (int k = 0; k < 4; ++k) {
            if (!(hdr[k].dwFlags & WHDR_DONE)) continue;
            fill(bufs[k]);
            waveOutWrite(wo, &hdr[k], sizeof hdr[k]);
        }
    }
}

// Starts the player the first time the menu wants music (the track is
// decoded then, off the UI thread). level: 0 = silent .. 1 = full.
static void set(float level)
{
    g_target = level;
    g_beat = GetTickCount64();
    if (level > 0 && !g_started) {
        g_started = true;
        std::thread(run).detach();
    }
}
}  // namespace music

// ------------------------------------------------------------- rendering

static ID2D1Factory* g_d2d = nullptr;
static IDWriteFactory* g_dw = nullptr;
static ID2D1HwndRenderTarget* g_rt = nullptr;
static ID2D1SolidColorBrush* g_brush = nullptr;
static ID2D1LinearGradientBrush* g_bg = nullptr;
static IDWriteTextFormat *f_small, *f_cat, *f_item, *f_item_sel, *f_desc, *f_h1, *f_icon_cat, *f_icon_item, *f_mono, *f_body;
static float g_w = 1280, g_h = 720, g_scale = 1;
static DWORD g_t0;

struct HitBox { D2D1_RECT_F r; int cat, item; };
static std::vector<HitBox> g_hits;

// ------------------------------------------------------------- game art
//
// As on the PS3: the game's icon (ICON0.PNG) stands in for Play's glyph, and
// while Play is selected its background (PIC1.PNG) fades in over the waves.
// Both come from the player's installed copy, never from the release:
// game/base/C00 (the full version's, whose icon has no "Demo") when the full
// licence is there, else game/base (the trial's). art/cover.png and
// art/background.png, when present, are used instead.

static IWICImagingFactory* g_wic = nullptr;
struct Art { std::wstring path; ID2D1Bitmap* bmp = nullptr; bool tried = false; };
static Art g_cover, g_pic;
static float g_pic_a = 0;     // the background's fade, 0..1
static DWORD g_art_checked = 0;

static std::wstring art_path(const wchar_t* own, const wchar_t* name)
{
    std::wstring o = g_root + L"\\art\\" + own;
    if (file_exists(o)) return o;
    std::wstring full = g_root + L"\\game\\base\\C00\\" + name;
    if (full_licence() && file_exists(full)) return full;
    std::wstring base = g_root + L"\\game\\base\\" + name;
    return file_exists(base) ? base : L"";
}

static ID2D1Bitmap* load_bitmap(const std::wstring& p)
{
    if (!g_wic && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_wic))))
        return nullptr;
    ID2D1Bitmap* bmp = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    if (SUCCEEDED(g_wic->CreateDecoderFromFilename(p.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) &&
        SUCCEEDED(g_wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        g_rt->CreateBitmapFromWicBitmap(conv, nullptr, &bmp);
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    return bmp;
}

static void drop_art(Art& a)
{
    if (a.bmp) { a.bmp->Release(); a.bmp = nullptr; }
    a.tried = false;
}

// Once a second: the install or the licence may have changed what to show.
static void refresh_art()
{
    DWORD now = GetTickCount();
    if (g_art_checked && now - g_art_checked < 1000) return;
    g_art_checked = now ? now : 1;
    std::wstring c = art_path(L"cover.png", L"ICON0.PNG"), b = art_path(L"background.png", L"PIC1.PNG");
    if (c != g_cover.path) { drop_art(g_cover); g_cover.path = c; }
    if (b != g_pic.path) { drop_art(g_pic); g_pic.path = b; }
}

static ID2D1Bitmap* art(Art& a)
{
    if (!a.bmp && !a.tried && !a.path.empty() && g_rt) { a.bmp = load_bitmap(a.path); a.tried = true; }
    return a.bmp;
}

static IDWriteTextFormat* fmt(const wchar_t* family, float size, DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_NORMAL)
{
    IDWriteTextFormat* f = nullptr;
    g_dw->CreateTextFormat(family, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
    return f;
}

static void create_formats()
{
    f_small    = fmt(L"Segoe UI", 15);
    f_cat      = fmt(L"Segoe UI", 18, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    f_item     = fmt(L"Segoe UI", 21);
    f_item_sel = fmt(L"Segoe UI", 25, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    f_desc     = fmt(L"Segoe UI", 15);
    f_h1       = fmt(L"Segoe UI", 26, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    f_body     = fmt(L"Segoe UI", 17);
    f_icon_cat = fmt(L"Segoe MDL2 Assets", 46);
    f_icon_item= fmt(L"Segoe MDL2 Assets", 30);
    f_mono     = fmt(L"Consolas", 13);
    f_icon_cat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    f_cat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    f_icon_item->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    f_icon_item->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f_item->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f_item_sel->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    for (auto* f : {f_desc, f_body, f_mono, f_small}) f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
}

static void make_background()
{
    if (g_bg) { g_bg->Release(); g_bg = nullptr; }
    D2D1_GRADIENT_STOP stops[3] = {
        {0.0f, D2D1::ColorF(T->top.r, T->top.g, T->top.b)},
        {0.55f, D2D1::ColorF(T->mid.r, T->mid.g, T->mid.b)},
        {1.0f, D2D1::ColorF(T->bottom.r, T->bottom.g, T->bottom.b)},
    };
    ID2D1GradientStopCollection* sc = nullptr;
    g_rt->CreateGradientStopCollection(stops, 3, &sc);
    g_rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, 720)), sc, &g_bg);
    sc->Release();
}

static void create_target()
{
    if (g_rt) return;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    g_d2d->CreateHwndRenderTarget(D2D1::RenderTargetProperties(),
        D2D1::HwndRenderTargetProperties(g_hwnd, D2D1::SizeU(rc.right, rc.bottom)), &g_rt);
    g_rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), &g_brush);
    g_theme_drawn = -1;
}

static void release_target()
{
    drop_art(g_cover);   // bitmaps belong to the render target
    drop_art(g_pic);
    if (g_bg) { g_bg->Release(); g_bg = nullptr; }
    if (g_brush) { g_brush->Release(); g_brush = nullptr; }
    if (g_rt) { g_rt->Release(); g_rt = nullptr; }
}

static void color(float r, float g, float b, float a = 1) { g_brush->SetColor(D2D1::ColorF(r, g, b, a)); }

static void text(const std::wstring& s, IDWriteTextFormat* f, float x, float y, float w, float h)
{
    if (g_pic_a > 0) {   // over the game's background: a soft shadow keeps it readable
        D2D1_COLOR_F c = g_brush->GetColor();
        color(0, 0, 0, std::min(1.0f, c.a * 1.2f) * 0.85f * g_pic_a);
        g_rt->DrawText(s.c_str(), (UINT32)s.size(), f, D2D1::RectF(x + 1.5f, y + 1.5f, x + w + 1.5f, y + h + 1.5f), g_brush);
        g_brush->SetColor(c);
    }
    g_rt->DrawText(s.c_str(), (UINT32)s.size(), f, D2D1::RectF(x, y, x + w, y + h), g_brush);
}

// The height s takes wrapped at width w.
static float text_height(const std::wstring& s, IDWriteTextFormat* f, float w)
{
    IDWriteTextLayout* l = nullptr;
    if (FAILED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, w, 1000, &l))) return 20;
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    l->Release();
    return m.height;
}

// The width s takes on one line.
static float text_width(const std::wstring& s, IDWriteTextFormat* f)
{
    IDWriteTextLayout* l = nullptr;
    if (FAILED(g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 4000, 100, &l))) return 10.0f * s.size();
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    l->Release();
    return m.widthIncludingTrailingWhitespace;
}

static bool hovered(const D2D1_RECT_F& r) { return g_mx >= r.left && g_mx <= r.right && g_my >= r.top && g_my <= r.bottom; }

static void accent(float a);

// A footer of key hints. The ones with a key are buttons too: clicking one
// does what the key does, and the pointer over it lights it.
struct Hint { std::wstring s; int key; };   // key -1: a hint only
static void hints(const std::vector<Hint>& hs, float x, float y, float a = 0.9f, bool live = true)
{
    for (const Hint& h : hs) {
        float w = text_width(h.s, f_small);
        D2D1_RECT_F r = D2D1::RectF(x - 8, y - 3, x + w + 8, y + 26);
        bool button = live && h.key >= 0;
        if (button && hovered(r)) {
            color(1, 1, 1, 0.12f);
            g_rt->FillRoundedRectangle(D2D1::RoundedRect(r, 6, 6), g_brush);
        }
        if (button) accent(a); else color(1, 1, 1, a * 0.6f);
        text(h.s, f_small, x, y, w + 4, 24);
        if (button) { Key k = (Key)h.key; g_btns.push_back({r, [k] { on_key(k); }}); }
        x += w + 34;
    }
}

// A row of buttons (What's new, About): the one under `sel` lit.
static void button_row(const std::vector<std::wstring>& labels, int sel, float x, float y,
                       const std::function<void(int)>& click)
{
    for (int i = 0; i < (int)labels.size(); ++i) {
        float bw = std::max(160.0f, text_width(labels[i], f_body) + 48);
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(x, y, x + bw, y + 42), 8, 8);
        bool lit = i == sel || hovered(rr.rect);
        if (lit) {
            color(T->tint.r, T->tint.g, T->tint.b, i == sel ? 0.35f : 0.2f);
            g_rt->FillRoundedRectangle(rr, g_brush);
        }
        color(1, 1, 1, lit ? 0.9f : 0.3f);
        g_rt->DrawRoundedRectangle(rr, g_brush, 1.2f);
        color(1, 1, 1, lit ? 1.0f : 0.7f);
        f_body->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        text(labels[i], f_body, x, y + 9, bw, 26);
        f_body->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        g_btns.push_back({rr.rect, [click, i] { click(i); }});
        x += bw + 16;
    }
}

static void draw_waves(float t)
{
    // Three ribbons of summed sines drifting at different speeds.
    for (int k = 0; k < 3; ++k) {
        ID2D1PathGeometry* g = nullptr;
        g_d2d->CreatePathGeometry(&g);
        ID2D1GeometrySink* s = nullptr;
        g->Open(&s);
        float base = 470 + k * 26.0f;
        auto top = [&](float x) {
            return base + 34 * sinf(x * 0.0042f + t * (0.35f + 0.1f * k) + k * 1.3f)
                        + 16 * sinf(x * 0.0110f - t * (0.22f + 0.07f * k) + k);
        };
        auto bottom = [&](float x) {
            return top(x) + 26 + 18 * sinf(x * 0.0065f + t * 0.3f + k * 2.1f);
        };
        s->BeginFigure(D2D1::Point2F(-10, top(-10)), D2D1_FIGURE_BEGIN_FILLED);
        for (float x = 0; x <= 1300; x += 20) s->AddLine(D2D1::Point2F(x, top(x)));
        for (float x = 1300; x >= -10; x -= 20) s->AddLine(D2D1::Point2F(x, bottom(x)));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close();
        s->Release();
        color(T->tint.r, T->tint.g * 0.9f, T->tint.b * 0.93f, (0.045f + 0.02f * k) * (1 - g_pic_a));
        g_rt->FillGeometry(g, g_brush);
        g->Release();

        ID2D1PathGeometry* line = nullptr;
        g_d2d->CreatePathGeometry(&line);
        line->Open(&s);
        s->BeginFigure(D2D1::Point2F(-10, top(-10)), D2D1_FIGURE_BEGIN_HOLLOW);
        for (float x = 0; x <= 1300; x += 20) s->AddLine(D2D1::Point2F(x, top(x)));
        s->EndFigure(D2D1_FIGURE_END_OPEN);
        s->Close();
        s->Release();
        color(T->tint.r, T->tint.g, T->tint.b, (0.28f - 0.06f * k) * (1 - g_pic_a));
        g_rt->DrawGeometry(line, g_brush, 1.4f);
        line->Release();
    }
}

static void draw_header()
{
    color(1, 1, 1, 0.75f);
    text(L"Castlevania: Harmony of Despair", f_small, 40, 28, 500, 24);
    color(1, 1, 1, 0.45f);
    text(L"PS3 Recomp " + version_text(), f_small, 40, 48, 500, 24);

    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t clock[64];
    swprintf(clock, 64, L"%02d/%02d  %02d:%02d", st.wDay, st.wMonth, st.wHour, st.wMinute);
    color(1, 1, 1, 0.8f);
    IDWriteTextFormat* f = f_small;
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    text(clock, f, 1280 - 40 - 300, 30, 300, 24);
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
}

// A sub-list, laid out like the PS3's: the category row gives way to the
// icons that led here, stacked on the left (the one just opened largest, the
// ones before it small, above and to its left) with a ◄ pointing at the list;
// the list runs vertically through the middle of the screen, the selected
// item bright with its description under it, the others dim, no plate.
static void draw_sub(Category& c, float t)
{
    (void)t;
    const float s = c.sub_a;                    // slides in from the right as it fades in
    const float dx = (1 - s) * 80;
    const float mid = 330;                      // the selected item's line
    const float stack_x = 150, list_x = 300 + dx;

    // the stacked icons: the category, then each list opened, the last largest
    std::vector<wchar_t> icons{c.icon};
    icons.insert(icons.end(), c.crumb_icons.begin(), c.crumb_icons.end());
    int n = (int)icons.size();
    // The list before this one: small, tucked behind the large icon's top
    // left. The category, when that is not already it: higher up, faint,
    // where the category row was.
    if (n >= 2) {
        color(1, 1, 1, s * 0.55f);
        text(std::wstring(1, icons[n - 2]), f_icon_item, stack_x - 78, mid - 52, 64, 52);
    }
    if (n >= 3) {
        color(1, 1, 1, s * 0.35f);
        text(std::wstring(1, icons[0]), f_icon_cat, stack_x - 60, mid - 170, 120, 64);
    }
    color(1, 1, 1, s * 0.95f);
    text(std::wstring(1, icons[n - 1]), f_icon_cat, stack_x - 60, mid - 20, 120, 64);
    color(1, 1, 1, s * 0.85f);
    f_small->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    text(c.crumbs.back(), f_small, stack_x - 90, mid + 50, 180, 24);
    f_small->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    {   // ◄, pointing at the list
        float ax = stack_x + 66, ay = mid + 26;
        ID2D1PathGeometry* g = nullptr;
        ID2D1GeometrySink* k = nullptr;
        g_d2d->CreatePathGeometry(&g);
        g->Open(&k);
        k->BeginFigure(D2D1::Point2F(ax, ay), D2D1_FIGURE_BEGIN_FILLED);
        k->AddLine(D2D1::Point2F(ax + 10, ay - 7));
        k->AddLine(D2D1::Point2F(ax + 10, ay + 7));
        k->EndFigure(D2D1_FIGURE_END_CLOSED);
        k->Close();
        k->Release();
        color(1, 1, 1, s * (0.55f + 0.2f * sinf(t * 2.2f)));
        g_rt->FillGeometry(g, g_brush);
        g->Release();
    }
    g_hits.push_back({D2D1::RectF(stack_x - 100, mid - 140, stack_x + 90, mid + 80), g_cat, -2});

    // below the selected item there is its description to clear, as many
    // lines as it takes (narrower while a setting's choices are open)
    const bool choosing = g_mode == Mode::Choice;
    const float desc_w = choosing ? 380.0f : 690.0f;
    std::wstring sel_desc = c.sel < (int)c.items.size() ? c.items[c.sel].desc() : L"";
    const float extra = std::max(34.0f, text_height(sel_desc, f_desc, desc_w) + 4);
    for (size_t i = 0; i < c.items.size(); ++i) {
        float rel = (float)i - c.pos;
        const float step = 58;
        float y = rel >= 0 ? mid + rel * step + std::min(rel, 1.0f) * extra : mid + rel * step;
        if (y < 70 || y > 640) continue;        // off the list's band
        bool sel = (int)i == c.sel;
        float dist = fabsf(rel);
        float a = s * (sel ? 1.0f : std::max(0.18f, 0.55f - 0.08f * dist));
        color(1, 1, 1, a);
        text(std::wstring(1, c.items[i].icon), f_icon_item, list_x, y, 64, 52);
        if (sel) {   // the selected label glows, as on the PS3: a soft halo of the theme's tint
            float ga = s * (0.05f + 0.025f * sinf(t * 2.2f));
            color(std::min(1.0f, T->tint.r + 0.3f), std::min(1.0f, T->tint.g + 0.3f), std::min(1.0f, T->tint.b + 0.3f), ga);
            for (int gy = -2; gy <= 2; gy += 2)
                for (int gx = -2; gx <= 2; gx += 2)
                    if (gx || gy) text(c.items[i].label, f_item_sel, list_x + 72 + gx, y + gy, 700, 52);
            color(1, 1, 1, a);
        }
        text(c.items[i].label, sel ? f_item_sel : f_item, list_x + 72, y, 700, 52);
        // the value column, hidden for the setting whose choices are open beside it
        if (c.items[i].value && !choosing) {
            std::wstring v = c.items[i].value();
            if (!v.empty()) {
                color(1, 1, 1, sel ? 0.75f * s : a * 0.85f);
                text(v, f_desc, list_x + 470, y + 14, 330, 30);
            }
        }
        if (sel) {
            color(std::min(1.0f, T->tint.r + 0.06f), std::min(1.0f, T->tint.g + 0.06f), std::min(1.0f, T->tint.b + 0.06f), 0.85f * s);
            text(sel_desc, f_desc, list_x + 74, y + 48, desc_w, 200);
        }
        g_hits.push_back({D2D1::RectF(list_x - 10, y - 4, list_x + 780, y + (sel ? 90 : 52)), g_cat, (int)i});
    }

    hints({{L"↑ ↓  Move", -1}, {L"Enter / A  Select", -1}, {L"← / Esc / B  Back", K_BACK}}, 40, 720 - 44, 0.75f,
          g_mode == Mode::Menu);
}

static void draw_menu(float t)
{
    const float cx = 330, row_y = 170, spacing = 160;
    g_hits.clear();
    if (!g_cats[g_cat].outer.empty()) { draw_sub(g_cats[g_cat], t); return; }
    const float back_a = 1 - g_cats[g_cat].sub_a;   // coming back out of a sub-list
    for (size_t i = 0; i < g_cats.size(); ++i) {
        float x = cx + ((float)i - g_cat_pos) * spacing;
        float d = fabsf((float)i - g_cat_pos);
        float a = (d < 1 ? 1.0f - 0.55f * d : 0.45f / (0.6f + d * 0.4f)) * back_a;
        color(1, 1, 1, a);
        text(std::wstring(1, g_cats[i].icon), f_icon_cat, x - 60, row_y, 120, 64);
        if (g_cats[i].label == L"System" && !update_available().empty()) {   // an update waits
            color(T->tint.r, T->tint.g, T->tint.b, std::max(a, 0.6f));
            g_rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + 30, row_y + 8), 6, 6), g_brush);
        }
        if ((int)i == g_cat) {
            color(1, 1, 1, 0.95f);
            text(g_cats[i].label, f_cat, x - 90, row_y + 66, 180, 28);
        }
        g_hits.push_back({D2D1::RectF(x - 60, row_y, x + 60, row_y + 96), (int)i, -1});
    }

    Category& c = g_cats[g_cat];
    const float item_x = cx - 30, anchor = row_y + 130, step = 62;
    for (size_t i = 0; i < c.items.size(); ++i) {
        float rel = (float)i - c.pos;
        // The selected item sits at the anchor, the next ones below it (one
        // description line further down), the passed ones above the icon row.
        // Continuous in rel, so the easing never strands an item between the
        // two places (it used to: the first item, eased back to a hair below
        // zero, was drawn above the row while still selected).
        const float above = row_y - 74;
        float y = rel >= 0 ? anchor + rel * step + std::min(rel, 0.5f) * 68
                : rel > -1 ? anchor + rel * (anchor - above)
                           : above + (rel + 1) * step;
        bool sel = (int)i == c.sel;
        float a = sel ? 1.0f : (rel < 0 ? 0.35f : 0.6f) + 0.3f * g_pic_a;   // brighter over the game's background
        if (sel) {
            float top = c.items[i].cover && g_cover.bmp ? y - 18 : y - 10;   // the icon reaches higher
            D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(item_x - 22, top, item_x + 780, y + 92), 10, 10);
            if (g_pic_a > 0) {   // over the game's background: a dark glass plate under the row
                color(T->mid.r, T->mid.g, T->mid.b, 0.75f * g_pic_a);
                g_rt->FillRoundedRectangle(rr, g_brush);
                color(T->tint.r, T->tint.g, T->tint.b, 0.30f * g_pic_a);
                g_rt->DrawRoundedRectangle(rr, g_brush, 1.2f);
            }
            color(1, 1, 1, 0.07f + 0.03f * sinf(t * 2.2f));
            g_rt->FillRoundedRectangle(rr, g_brush);
        }
        float label_x = item_x + 72;
        ID2D1Bitmap* cov = c.items[i].cover ? art(g_cover) : nullptr;
        if (cov) {
            // The game's icon, grown as it comes to the anchor (PS3-like),
            // centred on the label's line; the label moves right of it. It
            // sits on its own dark tile, so the logo reads over any background.
            float grow = std::max(0.0f, 1.0f - fabsf(rel));
            // Selected, the tile is centred in the row (y-18 .. y+92) with an
            // 8 px margin above, below and to the left; elsewhere, on the
            // label's line.
            float iw = 124 + 32 * grow, ih = iw * 176.0f / 320.0f;
            float iy = y + 26 + 11 * grow - ih / 2, ix = item_x - 22 + 8 + 6;
            D2D1_ROUNDED_RECT tile = D2D1::RoundedRect(D2D1::RectF(ix - 6, iy - 4, ix + iw + 6, iy + ih + 4), 8, 8);
            color(T->mid.r, T->mid.g, T->mid.b, (sel ? 0.60f : 0.40f) + 0.30f * g_pic_a);   // the theme's colour
            g_rt->FillRoundedRectangle(tile, g_brush);
            color(T->tint.r, T->tint.g, T->tint.b, sel ? 0.35f : 0.18f);
            g_rt->DrawRoundedRectangle(tile, g_brush, 1.0f);
            g_rt->DrawBitmap(cov, D2D1::RectF(ix, iy, ix + iw, iy + ih), sel ? 1.0f : 0.75f,
                             D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            label_x = ix + iw + 22;
        } else {
            color(1, 1, 1, a);
            text(std::wstring(1, c.items[i].icon), f_icon_item, item_x - 4, y, 64, 52);
        }
        color(1, 1, 1, a);
        text(c.items[i].label, sel ? f_item_sel : f_item, label_x, y, item_x + 772 - label_x, 52);
        if (sel) {
            color(std::min(1.0f, T->tint.r + 0.06f), std::min(1.0f, T->tint.g + 0.06f), std::min(1.0f, T->tint.b + 0.06f), 0.85f);
            text(c.items[i].desc(), f_desc, label_x + 2, y + 48, item_x + 764 - label_x, 40);
        }
        g_hits.push_back({D2D1::RectF(item_x - 22, y - 10, item_x + 780, y + (sel ? 92 : 52)), g_cat, (int)i});
    }

    hints({{L"← → ↑ ↓  Move", -1}, {L"Enter / A  Select", -1}, {L"Esc / B  Back", K_BACK}}, 40, 720 - 44, 0.75f,
          g_mode == Mode::Menu);
}

static void panel(float x, float y, float w, float h)
{
    color(T->panel.r, T->panel.g, T->panel.b, 1.0f);   // opaque: the menu must not show through
    g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), 14, 14), g_brush);
    color(T->tint.r, T->tint.g, T->tint.b, 0.35f);
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), 14, 14), g_brush, 1.2f);
}

static void bar(float x, float y, float w, float frac)
{
    frac = std::clamp(frac, 0.0f, 1.0f);
    color(1, 1, 1, 0.12f);
    g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + 10), 5, 5), g_brush);
    color(T->tint.r, T->tint.g, T->tint.b, 0.95f);
    if (frac > 0) g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w * frac, y + 10), 5, 5), g_brush);
}

static std::wstring human(double v, bool bytes)
{
    wchar_t b[64];
    if (bytes) swprintf(b, 64, L"%.0f MB", v / 1048576.0);
    else swprintf(b, 64, L"%.0f", v);
    return b;
}

static void draw_installing()
{
    std::lock_guard<std::mutex> lk(g_inst.m);
    float x = 190, y = 150, w = 900, h = 420;
    panel(x, y, w, h);
    color(1, 1, 1);
    text(g_installing_dlc ? L"Adding the DLC" : L"Installing Castlevania: Harmony of Despair", f_h1, x + 40, y + 34, w - 80, 36);
    wchar_t step[256];
    if (g_inst.steps)
        swprintf(step, 256, L"Step %d of %d: %ls", g_inst.step, g_inst.steps, g_inst.step_title.c_str());
    else
        swprintf(step, 256, L"%ls", g_inst.step_title.c_str());
    color(1, 1, 1, 0.9f);
    text(step, f_body, x + 40, y + 92, w - 80, 26);
    float overall = g_inst.steps ? ((g_inst.step - 1) + (g_inst.total > 0 ? (float)(g_inst.done / g_inst.total) : 0)) / g_inst.steps : 0;
    bar(x + 40, y + 128, w - 80, overall);

    if (g_inst.total > 0) {
        bar(x + 40, y + 170, w - 80, (float)(g_inst.done / g_inst.total));
        bool bytes = g_inst.total > 4 * 1048576.0;
        std::wstring detail = human(g_inst.done, bytes) + L" of " + human(g_inst.total, bytes);
        double el = (GetTickCount() - g_inst.step_started) / 1000.0;
        if (g_inst.done > 0 && el > 20) {
            double left = el * (g_inst.total - g_inst.done) / g_inst.done;
            wchar_t eta[64];
            if (left >= 90) swprintf(eta, 64, L"   about %d minutes left", (int)(left / 60 + 0.5));
            else swprintf(eta, 64, L"   under 2 minutes left");
            detail += eta;
        }
        color(1, 1, 1, 0.7f);
        text(detail, f_small, x + 40, y + 188, w - 80, 22);
    }

    color(1, 1, 1, 0.45f);
    float ly = y + 236;
    for (const auto& l : g_inst.tail) {
        std::wstring s = l.size() > 120 ? l.substr(0, 117) + L"..." : l;
        text(s, f_mono, x + 40, ly, w - 80, 18);
        ly += 19;
    }
    hints({{L"You can keep using your PC. Stopped, it resumes from the same step next time.", -1},
           {L"Esc / B  Stop", K_BACK}}, x + 40, y + h - 44, 0.9f, g_mode == Mode::Installing);
}

static void draw_dialog(bool with_choice)
{
    float x = 290, y = 220, w = 700, h = 280;
    color(0, 0, 0, 0.55f);                  // dim the menu behind the dialog
    g_rt->FillRectangle(D2D1::RectF(-2000, -2000, 4000, 4000), g_brush);
    panel(x, y, w, h);
    color(1, 1, 1);
    text(g_msg_title, f_h1, x + 40, y + 34, w - 80, 36);
    color(1, 1, 1, 0.88f);
    text(g_msg_text, f_body, x + 40, y + 88, w - 80, 130);
    if (with_choice) hints({{L"Enter / A  Yes", K_OK}, {L"Esc / B  No", K_BACK}}, x + 40, y + h - 46);
    else hints({{L"Enter / A  OK", K_OK}}, x + 40, y + h - 46);
}

// A setting's choices, as on the PS3: a dark column slides in on the right,
// the choices run through it vertically with the one under the cursor on the
// setting's own line, and a tick marks the one in use.
static void draw_choice()
{
    const Setting& s = g_settings[g_choice_setting];
    const float a = std::max(0.05f, g_choice_a);
    const float x0 = 780 + (1 - a) * 120, mid = 330, row = 46;
    color(T->panel.r, T->panel.g, T->panel.b, 0.92f * a);
    g_rt->FillRectangle(D2D1::RectF(x0, -10, 1400, 730), g_brush);
    color(T->tint.r, T->tint.g, T->tint.b, 0.35f * a);
    g_rt->DrawLine(D2D1::Point2F(x0, -10), D2D1::Point2F(x0, 730), g_brush, 1.2f);
    int current = setting_index(s);
    // a click beside the column closes it; on a choice, picks it (on the lit one, sets it)
    g_btns.push_back({D2D1::RectF(-2000, -2000, x0, 4000), [] { on_key(K_BACK); }});
    for (size_t i = 0; i < s.values.size(); ++i) {
        float rel = (float)i - g_choice_pos;
        float y = mid + 8 + rel * row;
        if (y < 70 || y > 640) continue;
        bool sel = (int)i == g_choice_sel;
        D2D1_RECT_F rr = D2D1::RectF(x0 + 14, y - 6, x0 + 480, y + 36);
        if (sel || hovered(rr)) {
            color(T->tint.r, T->tint.g, T->tint.b, (sel ? 0.16f : 0.08f) * a);
            g_rt->FillRoundedRectangle(D2D1::RoundedRect(rr, 8, 8), g_brush);
        }
        int idx = (int)i;
        g_btns.push_back({rr, [idx] { if (g_choice_sel == idx) on_key(K_OK); else g_choice_sel = idx; }});
        color(1, 1, 1, a * (sel ? 1.0f : std::max(0.25f, 0.65f - 0.1f * fabsf(rel))));
        text(s.values[i].second, f_body, x0 + 60, y, 420, 30);
        if ((int)i == current) {
            color(T->tint.r, T->tint.g, T->tint.b, 0.95f * a);
            text(std::wstring(1, (wchar_t)0xE73E), f_icon_item, x0 + 18, y - 8, 44, 44);
        }
    }
}

static void dim(float a)
{
    color(0, 0, 0, a);
    g_rt->FillRectangle(D2D1::RectF(-2000, -2000, 4000, 4000), g_brush);
}

static void accent(float a) { color(std::min(1.0f, T->tint.r + 0.06f), std::min(1.0f, T->tint.g + 0.06f), std::min(1.0f, T->tint.b + 0.06f), a); }

static void draw_info()
{
    float x = 150, y = 70, w = 980, h = 580;
    dim(0.55f);
    panel(x, y, w, h);
    const auto& pg = g_info[g_info_page];
    color(1, 1, 1);
    text(pg.first, f_h1, x + 44, y + 36, w - 88, 36);
    color(1, 1, 1, 0.9f);
    text(pg.second, f_body, x + 44, y + 96, w - 88, h - (g_info_page == 0 && !g_info_links.empty() ? 220 : 170));
    if (g_info_page == 0 && !g_info_links.empty()) {   // About: its links, X / C and Y / F
        std::vector<std::wstring> labels;
        for (size_t i = 0; i < g_info_links.size(); ++i)
            labels.push_back(std::wstring(i == 0 ? L"X / C   " : L"Y / F   ") + g_info_links[i].first);
        button_row(labels, -1, x + 44, y + h - 108, [](int i) { on_key(i == 0 ? K_X : K_Y); });
    }
    int n = (int)g_info.size();
    std::vector<Hint> hs;
    if (n > 1) hs.push_back({L"Page " + std::to_wstring(g_info_page + 1) + L" of " + std::to_wstring(n), -1});
    if (g_info_page > 0) hs.push_back({L"←  Previous", K_LEFT});
    if (g_info_page + 1 < n) hs.push_back({L"→ / Enter / A  Next", K_OK});
    hs.push_back({L"Esc / B  Close", K_BACK});
    hints(hs, x + 44, y + h - 48);
}

static void draw_host()
{
    std::lock_guard<std::mutex> lk(g_on.m);
    float x = 150, y = 56, w = 980, h = 608;
    dim(0.55f);
    panel(x, y, w, h);
    float lx = x + 44, lw = w - 88, cy = y + 34;
    color(1, 1, 1);
    text(L"Host a game", f_h1, lx, cy, lw, 36);
    cy += 46;
    std::wstring st = g_on.server == 2 ? L"●  The server is running on this PC."
                    : g_on.server == 3 ? L"●  The server didn't start. " + g_on.server_err
                                       : L"●  Starting the server...";
    if (g_on.server == 2) accent(0.95f); else if (g_on.server == 3) color(1.0f, 0.55f, 0.5f); else color(1, 1, 1, 0.7f);
    text(st, f_body, lx, cy, lw, 46);
    cy += 44;

    color(1, 1, 1, 0.6f);
    text(L"YOUR IP FOR FRIENDS ON THE INTERNET", f_small, lx, cy, lw, 22);
    cy += 22;
    color(1, 1, 1);
    std::wstring addr = g_on.pub == 2 ? g_on.public_ip
                      : g_on.pub == 3 ? L"Couldn't find it out (is the internet connected?)"
                                      : L"Finding it out...";
    text(addr, g_on.pub == 2 ? f_h1 : f_body, lx, cy, lw, 38);
    cy += 42;
    color(1, 1, 1, 0.75f);
    text(L"Players in the same house use " + (g_on.lan.empty() ? std::wstring(L"this PC's network address") : g_on.lan) +
         L" instead. Friends type only the IP; the launcher adds the rest.",
         f_small, lx, cy, lw, 40);
    cy += 50;

    color(1, 1, 1, 0.6f);
    text(L"YOUR ROUTER", f_small, lx, cy, lw, 22);
    cy += 22;
    std::wstring manual = L"forward TCP and UDP 36100 and UDP 3658 to this PC (" +
        (g_on.lan.empty() ? std::wstring(L"its network address") : g_on.lan) +
        L") in your router's Port forwarding / Virtual server page. Not needed on the same network.";
    bool cgnat = g_on.upnp == 2 && !g_on.upnp_ext.empty() &&
                 (private_ip(narrow(g_on.upnp_ext)) || (g_on.pub == 2 && g_on.upnp_ext != g_on.public_ip));
    std::wstring router;
    if (g_on.upnp == 2 && cgnat) {
        color(1.0f, 0.75f, 0.45f);
        router = L"The router opened the ports, but its internet address (" + g_on.upnp_ext + L") isn't yours: your "
                 L"provider shares one address between customers (CGNAT), so friends over the internet can't reach "
                 L"you. Use a VPN such as Tailscale, ZeroTier or Radmin VPN (Online > Direct connection > How it works).";
    } else if (g_on.upnp == 2) {
        accent(0.95f);
        router = L"Opened automatically (UPnP): your router forwards the ports to this PC while you host.";
    } else if (g_on.upnp == 1 || (g_on.upnp == 0 && g_on.server < 2)) {
        color(1, 1, 1, 0.7f);
        router = L"Asking your router to open the ports (UPnP)...";
    } else if (g_on.upnp == 4) {
        color(1, 1, 1, 0.9f);
        router = L"Your router didn't open the ports: " + g_on.upnp_err + L". For friends over the internet, " + manual;
    } else {
        color(1, 1, 1, 0.9f);
        router = L"Your router doesn't open ports by itself (UPnP is off or missing). For friends over the internet, " + manual;
    }
    text(router, f_body, lx, cy, lw, 52);
    cy += 62;

    color(1, 1, 1, 0.6f);
    text(L"WINDOWS FIREWALL", f_small, lx, cy, lw, 22);
    cy += 22;
    std::wstring fw = g_on.fw == 1 ? L"Allowed: the server and the game can be reached."
                    : g_on.fw == 0 ? L"Not allowed yet. Press Y / F to allow the server and the game (Windows asks for "
                                     L"administrator permission), or choose Allow when Windows asks, with Private and Public ticked."
                                   : L"Checking...";
    if (g_on.fw == 1) accent(0.95f); else color(1, 1, 1, 0.9f);
    text(fw, f_body, lx, cy, lw, 52);
    cy += 62;

    if (!g_on.note.empty() && GetTickCount() - g_on.note_at < 6000) {
        color(1, 1, 1, 0.85f);
        text(g_on.note, f_body, lx, cy, lw, 26);
    }
    hints({{L"Enter / A  Play as host", K_OK}, {L"X / C  Copy the IP", K_X}, {L"Y / F  Allow in Firewall", K_Y},
           {L"Esc / B  Back", K_BACK}}, lx, y + h - 66);
    color(1, 1, 1, 0.5f);
    text(L"The server keeps running while the launcher is open (Stop hosting ends it). Help: Online > Direct connection > How it works.",
         f_small, lx, y + h - 40, lw, 24);
}

static void draw_text_entry(float t)
{
    float x = 240, y = 200, w = 800, h = 320;
    dim(0.55f);
    panel(x, y, w, h);
    color(1, 1, 1);
    text(g_te.title, f_h1, x + 40, y + 34, w - 80, 36);
    color(1, 1, 1, 0.85f);
    text(g_te.help, f_body, x + 40, y + 84, w - 80, 70);
    D2D1_ROUNDED_RECT box = D2D1::RoundedRect(D2D1::RectF(x + 40, y + 166, x + w - 40, y + 216), 8, 8);
    color(1, 1, 1, 0.08f);
    g_rt->FillRoundedRectangle(box, g_brush);
    color(T->tint.r, T->tint.g, T->tint.b, 0.6f);
    g_rt->DrawRoundedRectangle(box, g_brush, 1.4f);
    bool caret = fmodf(t, 1.0f) < 0.55f;
    color(1, 1, 1);
    std::wstring shown = g_te.secret ? std::wstring(g_te.value.size(), L'•') : g_te.value;
    text(shown + (caret ? L"|" : L" "), f_item, x + 56, y + 165, w - 112, 52);
    hints({{L"Type it", -1}, {L"Ctrl+V / X  Paste", K_X}, {L"Enter / A  OK", K_OK}, {L"Esc / B  Cancel", K_BACK}},
          x + 40, y + h - 48);
}

static void draw_busy(float t)
{
    float x = 290, y = 250, w = 700, h = 200;
    dim(0.55f);
    panel(x, y, w, h);
    color(1, 1, 1);
    text(g_msg_title, f_h1, x + 40, y + 34, w - 80, 36);
    color(1, 1, 1, 0.88f);
    text(g_msg_text, f_body, x + 40, y + 88, w - 80, 60);
    accent(0.9f);
    int dots = (int)(t * 3) % 4;
    text(std::wstring(dots, L'•'), f_body, x + 40, y + h - 48, 100, 24);
}

// ------------------------------------------------------------- controls
//
// Settings > Controls: which device each player is, and the keyboard's keys
// and each controller model's buttons, shown on a PS3 pad (the game's own
// button symbols). Stored in config.ini: [Controls] Player1..4, [Keyboard]
// (virtual-key codes in hex) and [Pad <SDL GUID>] (SDL's input names); the
// game reads them when it starts (src/port_settings.c -> libs/input/cellPad.c).

static const wchar_t* const kPs3Key[20] = {
    L"UP", L"DOWN", L"LEFT", L"RIGHT", L"CROSS", L"CIRCLE", L"SQUARE", L"TRIANGLE", L"L1", L"R1", L"L2", L"R2",
    L"L3", L"R3", L"START", L"SELECT", L"RUP", L"RDOWN", L"RLEFT", L"RRIGHT"};
static const wchar_t* const kPs3Label[20] = {
    L"D-pad up", L"D-pad down", L"D-pad left", L"D-pad right", L"✕  Cross", L"○  Circle",
    L"□  Square", L"△  Triangle", L"L1", L"R1", L"L2", L"R2", L"L3  (left stick press)",
    L"R3  (right stick press)", L"START", L"SELECT", L"Right stick up", L"Right stick down",
    L"Right stick left", L"Right stick right"};
static const int kKbDefault[20] = {VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, 'Z', 'X', 'A', 'S', 'Q', 'W', '1', '2',
                                   '3', '4', VK_RETURN, VK_TAB, 'I', 'K', 'J', 'L'};
static const char* const kPadDefault[16] = {"dpup", "dpdown", "dpleft", "dpright", "a", "b", "x", "y",
    "leftshoulder", "rightshoulder", "lefttrigger", "righttrigger", "leftstick", "rightstick", "start", "back"};

static std::string narrow_ascii(const std::wstring& w)
{
    std::string s;
    for (wchar_t c : w) s += (char)c;
    return s;
}

static std::wstring ini_str(const std::wstring& sec, const wchar_t* key, const wchar_t* def)
{
    wchar_t buf[256] = {};
    GetPrivateProfileStringW(sec.c_str(), key, def, buf, 256, (g_root + L"\\config.ini").c_str());
    return buf;
}

static void ini_put(const std::wstring& sec, const wchar_t* key, const std::wstring& v)
{
    WritePrivateProfileStringW(sec.c_str(), key, v.c_str(), (g_root + L"\\config.ini").c_str());
}

static std::wstring key_name(int vk)
{
    if (vk <= 0) return L"(none)";
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    switch (vk) {
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_PRIOR: case VK_NEXT: case VK_END:
    case VK_HOME: case VK_INSERT: case VK_DELETE: case VK_DIVIDE: case VK_NUMLOCK: case VK_RCONTROL: case VK_RMENU:
        sc |= 0x100;
    }
    wchar_t b[64];
    if (sc && GetKeyNameTextW((LONG)(sc << 16), b, 64) > 0) return b;
    swprintf(b, 64, L"Key %02X", vk);
    return b;
}

// What a controller's input is called on that controller (SDL type numbers).
static std::wstring pad_label(int type, int src)
{
    const bool ps = type == 3 || type == 4 || type == 7, sw = type == 5 || (type >= 11 && type <= 13);
    if (src < 0) return L"(none)";
    if (src >= sdl::AXIS) {
        if (src - sdl::AXIS == sdl::TRIGGERLEFT) return ps ? L"L2" : sw ? L"ZL" : L"LT";
        if (src - sdl::AXIS == sdl::TRIGGERRIGHT) return ps ? L"R2" : sw ? L"ZR" : L"RT";
        return L"Axis";
    }
    switch (src) {
    case 0: return ps ? L"✕ Cross" : sw ? L"B" : L"A";
    case 1: return ps ? L"○ Circle" : sw ? L"A" : L"B";
    case 2: return ps ? L"□ Square" : sw ? L"Y" : L"X";
    case 3: return ps ? L"△ Triangle" : sw ? L"X" : L"Y";
    case 4: return ps ? L"Share" : sw ? L"− (minus)" : L"View";
    case 5: return ps ? L"PS" : sw ? L"Home" : L"Guide";
    case 6: return ps ? L"Options" : sw ? L"+ (plus)" : L"Menu";
    case 7: return ps ? L"L3" : L"Left stick press";
    case 8: return ps ? L"R3" : L"Right stick press";
    case 9: return ps ? L"L1" : sw ? L"L" : L"LB";
    case 10: return ps ? L"R1" : sw ? L"R" : L"RB";
    case 11: return L"D-pad up";
    case 12: return L"D-pad down";
    case 13: return L"D-pad left";
    case 14: return L"D-pad right";
    case 15: return ps ? L"Mic" : sw ? L"Capture" : L"Share";
    case 16: case 17: case 18: case 19: return L"Paddle " + std::to_wstring(src - 15);
    case 20: return L"Touchpad";
    }
    return L"Button " + std::to_wstring(src);
}

struct PadModel { std::string guid; std::wstring name; int type; };
static std::vector<PadModel> pad_models()   // connected, one per model
{
    std::vector<PadModel> v;
    if (!sdl::ok) return v;
    sdl::refresh();
    for (const sdl::Pad& p : sdl::pads) {
        if (!p.gc) continue;
        bool seen = false;
        for (const PadModel& m : v) if (m.guid == p.guid) seen = true;
        if (!seen) v.push_back({p.guid, p.name, p.type});
    }
    return v;
}

struct PlayerOpt { std::wstring spec, label; };
static std::vector<PlayerOpt> player_options()
{
    std::vector<PlayerOpt> v = {{L"auto", L"Automatic"}, {L"keyboard", L"Keyboard"}};
    if (sdl::ok) {
        sdl::refresh();
        for (int i = 0; i < sdl::MAXPADS; i++) {
            const sdl::Pad& p = sdl::pads[i];
            if (!p.gc) continue;
            int nth = 0, same = 0;
            for (int j = 0; j < sdl::MAXPADS; j++)
                if (sdl::pads[j].gc && sdl::pads[j].guid == p.guid) { if (j < i) nth++; same++; }
            std::wstring label = p.name;
            if (same > 1) label += L" (" + std::to_wstring(nth + 1) + L")";
            v.push_back({L"pad:" + widen(p.guid) + L"#" + std::to_wstring(nth), label});
        }
    }
    v.push_back({L"none", L"Nobody"});
    return v;
}

static std::wstring player_key(int i) { return L"Player" + std::to_wstring(i + 1); }

static std::wstring player_label(const std::wstring& spec, const std::vector<PlayerOpt>& opts)
{
    for (const PlayerOpt& o : opts) if (_wcsicmp(o.spec.c_str(), spec.c_str()) == 0) return o.label;
    if (spec.rfind(L"pad:", 0) == 0) {   // a controller that isn't connected now
        std::wstring guid = spec.substr(4, spec.find(L'#') == std::wstring::npos ? std::wstring::npos : spec.find(L'#') - 4);
        std::wstring name = ini_str(L"Pad " + guid, L"Name", L"A controller");
        return name + L" (not connected)";
    }
    return L"Automatic";
}

static int g_ctl_sel = 0;
// The remap screen: the keyboard, or one controller model.
static bool g_remap_kb = true;
static PadModel g_remap_pad;
static int g_remap_sel = 0;
static bool g_capturing = false, g_capture_armed = false, g_pad_swallow = false;
static DWORD g_capture_until = 0;

static int remap_rows() { return g_remap_kb ? 20 : 16; }
static std::wstring remap_section() { return g_remap_kb ? std::wstring(L"Keyboard") : L"Pad " + widen(g_remap_pad.guid); }

// Row i's stored value: a virtual-key code, or an SDL source (-1: none).
static int remap_value(int i)
{
    if (g_remap_kb) {
        std::wstring v = ini_str(L"Keyboard", kPs3Key[i], L"");
        return v.empty() ? kKbDefault[i] : (int)wcstol(v.c_str(), nullptr, 16);
    }
    std::wstring v = ini_str(remap_section(), kPs3Key[i], L"");
    return sdl::source_of(v.empty() ? std::string(kPadDefault[i]) : narrow_ascii(v));
}

static std::wstring remap_value_label(int i)
{
    int v = remap_value(i);
    return g_remap_kb ? key_name(v) : pad_label(g_remap_pad.type, v);
}

// Give row i the value v; the row that had v takes row i's old one.
static void remap_assign(int i, int v)
{
    int n = remap_rows();
    std::vector<int> vals(n);
    for (int k = 0; k < n; k++) vals[k] = remap_value(k);
    for (int k = 0; k < n; k++) if (k != i && vals[k] == v) vals[k] = vals[i];
    vals[i] = v;
    std::wstring sec = remap_section();
    for (int k = 0; k < n; k++) {
        wchar_t hex[16];
        swprintf(hex, 16, L"%02X", vals[k] > 0 ? vals[k] : 0);
        ini_put(sec, kPs3Key[k], g_remap_kb ? std::wstring(hex) : widen(vals[k] >= 0 ? sdl::source_name(vals[k]) : ""));
    }
    if (!g_remap_kb) ini_put(sec, L"Name", g_remap_pad.name);
}

static void remap_defaults()
{
    WritePrivateProfileStringW(remap_section().c_str(), nullptr, nullptr, (g_root + L"\\config.ini").c_str());
}

static void open_controls()
{
    g_ctl_sel = 0;
    g_mode = Mode::Controls;
}

static void open_remap(bool kb, const PadModel& m)
{
    g_remap_kb = kb;
    g_remap_pad = m;
    g_remap_sel = 0;
    g_capturing = false;
    g_mode = Mode::Remap;
}

static void start_capture()
{
    g_capturing = true;
    g_capture_armed = false;            // a controller's button must be let go first
    g_capture_until = GetTickCount() + 6000;
}

// The keyboard while a key is being chosen: true when it was taken.
static bool capture_key(WPARAM vk, LPARAM lp)
{
    if (g_mode != Mode::Remap || !g_capturing) return false;
    if (lp & (1 << 30)) return true;   // auto-repeat of a held key
    if (vk == VK_ESCAPE) { g_capturing = false; return true; }
    if (g_remap_kb) {
        if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_F1 || vk == VK_F11 || vk == VK_LWIN || vk == VK_RWIN)
            return true;   // the game uses F1/F11; modifiers alone are not keys here
        remap_assign(g_remap_sel, (int)vk);
        g_capturing = false;
    }
    return true;
}

// A controller while its button is being chosen (from poll_pad).
static void capture_pad()
{
    int h = sdl::held(g_remap_pad.guid);
    if ((int)(GetTickCount() - g_capture_until) >= 0) { g_capturing = false; g_pad_swallow = true; return; }
    if (!g_capture_armed) { if (h < 0) g_capture_armed = true; return; }
    if (h < 0) return;
    remap_assign(g_remap_sel, h);
    g_capturing = false;
    g_pad_swallow = true;   // the button that was just chosen must not also press OK
}

static int controls_rows() { return 4 + 1 + (int)pad_models().size(); }

static void controls_change(int dir)
{
    if (g_ctl_sel >= 4) return;
    std::vector<PlayerOpt> opts = player_options();
    std::wstring cur = ini_str(L"Controls", player_key(g_ctl_sel).c_str(), L"auto");
    int at = -1;
    for (size_t i = 0; i < opts.size(); ++i) if (_wcsicmp(opts[i].spec.c_str(), cur.c_str()) == 0) at = (int)i;
    at = at < 0 ? 0 : (at + dir + (int)opts.size()) % (int)opts.size();
    ini_put(L"Controls", player_key(g_ctl_sel).c_str(), opts[at].spec);
    // The per-player choice replaces the old two settings.
    ini_put(L"Controls", L"KeyboardP1", L"0");
    ini_put(L"Controls", L"SwapPlayers", L"0");
}

static void controls_key(Key k)
{
    int n = controls_rows();
    if (k == K_UP && g_ctl_sel > 0) g_ctl_sel--;
    else if (k == K_DOWN && g_ctl_sel + 1 < n) g_ctl_sel++;
    else if (k == K_LEFT) controls_change(-1);
    else if (k == K_RIGHT) controls_change(1);
    else if (k == K_BACK) g_mode = Mode::Menu;
    else if (k == K_OK) {
        if (g_ctl_sel < 4) controls_change(1);
        else if (g_ctl_sel == 4) open_remap(true, {});
        else {
            std::vector<PadModel> ms = pad_models();
            if (g_ctl_sel - 5 < (int)ms.size()) open_remap(false, ms[g_ctl_sel - 5]);
        }
    }
}

static void remap_key(Key k)
{
    if (g_capturing) return;
    int n = remap_rows() + 1;   // + "Restore the defaults"
    if (k == K_UP && g_remap_sel > 0) g_remap_sel--;
    else if (k == K_DOWN && g_remap_sel + 1 < n) g_remap_sel++;
    else if (k == K_BACK || k == K_LEFT) g_mode = Mode::Controls;
    else if (k == K_OK) {
        if (g_remap_sel == remap_rows()) remap_defaults();
        else start_capture();
    }
}

// A PS3-style pad (a generic drawing, the game's button symbols), centred on
// (cx, cy), with PS3 input `hi` (kPs3Key's order) lit.
static void draw_ps3_pad(float cx, float cy, int hi)
{
    auto P = [&](float x, float y) { return D2D1::Point2F(cx + x, cy + y); };
    auto lit_color = [&](float a) {
        color(std::min(1.0f, T->tint.r + 0.08f), std::min(1.0f, T->tint.g + 0.08f), std::min(1.0f, T->tint.b + 0.08f), a);
    };
    auto glow = [&](D2D1_ELLIPSE e) {   // a soft halo behind a lit button
        for (int i = 3; i >= 1; --i) {
            lit_color(0.10f);
            g_rt->FillEllipse(D2D1::Ellipse(e.point, e.radiusX + i * 6.0f, e.radiusY + i * 6.0f), g_brush);
        }
    };
    auto vgrad = [&](float y0, float y1, D2D1_COLOR_F top, D2D1_COLOR_F bottom) {
        D2D1_GRADIENT_STOP st[2] = {{0, top}, {1, bottom}};
        ID2D1GradientStopCollection* sc = nullptr;
        ID2D1LinearGradientBrush* b = nullptr;
        g_rt->CreateGradientStopCollection(st, 2, &sc);
        g_rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(P(0, y0), P(0, y1)), sc, &b);
        sc->Release();
        return b;
    };

    // Shoulder buttons, behind the body: L2/R2 further back, L1/R1 in front.
    struct Sh { int k; float x0, y0, x1, y1; const wchar_t* t; } sh[] = {
        {10, -206, -154, -118, -124, L"L2"}, {11, 118, -154, 206, -124, L"R2"},
        {8, -214, -126, -104, -92, L"L1"}, {9, 104, -126, 214, -92, L"R1"}};
    for (const Sh& b : sh) {
        D2D1_ROUNDED_RECT r = D2D1::RoundedRect(D2D1::RectF(cx + b.x0, cy + b.y0, cx + b.x1, cy + b.y1), 10, 10);
        if (hi == b.k) {
            lit_color(0.25f);
            g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.rect.left - 6, r.rect.top - 6, r.rect.right + 6, r.rect.bottom + 6), 14, 14), g_brush);
            lit_color(0.95f);
        } else {
            color(0.15f, 0.15f, 0.17f);
        }
        g_rt->FillRoundedRectangle(r, g_brush);
        color(1, 1, 1, 0.16f);
        g_rt->DrawRoundedRectangle(r, g_brush, 1.2f);
        color(1, 1, 1, hi == b.k ? 1.0f : 0.7f);
        g_rt->DrawText(b.t, (UINT32)wcslen(b.t), f_cat, D2D1::RectF(cx + b.x0, cy + b.y0 + 2, cx + b.x1, cy + b.y0 + 24), g_brush);
    }

    // The body: one outline with both handles.
    ID2D1PathGeometry* body = nullptr;
    g_d2d->CreatePathGeometry(&body);
    ID2D1GeometrySink* k = nullptr;
    body->Open(&k);
    auto bez = [&](float x1, float y1, float x2, float y2, float x3, float y3) {
        k->AddBezier(D2D1::BezierSegment(P(x1, y1), P(x2, y2), P(x3, y3)));
    };
    k->BeginFigure(P(-150, -98), D2D1_FIGURE_BEGIN_FILLED);
    bez(-60, -110, 60, -110, 150, -98);
    bez(205, -96, 232, -62, 234, -12);
    bez(238, 62, 228, 142, 188, 164);
    bez(160, 178, 128, 168, 116, 142);
    bez(100, 104, 88, 74, 58, 66);
    bez(20, 58, -20, 58, -58, 66);
    bez(-88, 74, -100, 104, -116, 142);
    bez(-128, 168, -160, 178, -188, 164);
    bez(-228, 142, -238, 62, -234, -12);
    bez(-232, -62, -205, -96, -150, -98);
    k->EndFigure(D2D1_FIGURE_END_CLOSED);
    k->Close();
    k->Release();
    ID2D1LinearGradientBrush* bodyb = vgrad(-110, 175, D2D1::ColorF(0.24f, 0.24f, 0.27f), D2D1::ColorF(0.07f, 0.07f, 0.08f));
    g_rt->FillGeometry(body, bodyb);
    bodyb->Release();
    color(1, 1, 1, 0.20f);
    g_rt->DrawGeometry(body, g_brush, 1.5f);
    body->Release();

    // Recesses for the d-pad and the face buttons.
    for (float x : {-150.0f, 150.0f}) {
        color(0, 0, 0, 0.32f);
        g_rt->FillEllipse(D2D1::Ellipse(P(x, -26), 62, 62), g_brush);
        color(1, 1, 1, 0.06f);
        g_rt->DrawEllipse(D2D1::Ellipse(P(x, -26), 62, 62), g_brush, 1.2f);
    }

    // D-pad: four arms around a centre, each with an arrow.
    {
        const float dx = -150, dy = -26, half = 14, len = 44;
        struct Arm { int k; float x0, y0, x1, y1, ax, ay; } arms[] = {
            {0, -half, -len, half, -half + 2, 0, -1}, {1, -half, half - 2, half, len, 0, 1},
            {2, -len, -half, -half + 2, half, -1, 0}, {3, half - 2, -half, len, half, 1, 0}};
        color(0.17f, 0.17f, 0.19f);
        g_rt->FillRectangle(D2D1::RectF(cx + dx - half, cy + dy - half, cx + dx + half, cy + dy + half), g_brush);
        for (const Arm& a : arms) {
            D2D1_ROUNDED_RECT r = D2D1::RoundedRect(D2D1::RectF(cx + dx + a.x0, cy + dy + a.y0, cx + dx + a.x1, cy + dy + a.y1), 5, 5);
            if (hi == a.k) {
                lit_color(0.25f);
                g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.rect.left - 5, r.rect.top - 5, r.rect.right + 5, r.rect.bottom + 5), 9, 9), g_brush);
                lit_color(0.95f);
            } else {
                color(0.17f, 0.17f, 0.19f);
            }
            g_rt->FillRoundedRectangle(r, g_brush);
            color(1, 1, 1, 0.12f);
            g_rt->DrawRoundedRectangle(r, g_brush, 1);
            // the arrow, a small triangle pointing out
            float mx = cx + dx + a.ax * (len - 13), my = cy + dy + a.ay * (len - 13);
            float px = -a.ay, py = a.ax;   // perpendicular
            color(1, 1, 1, hi == a.k ? 1.0f : 0.45f);
            D2D1_POINT_2F t0 = D2D1::Point2F(mx + a.ax * 6, my + a.ay * 6);
            D2D1_POINT_2F t1 = D2D1::Point2F(mx - a.ax * 3 + px * 6, my - a.ay * 3 + py * 6);
            D2D1_POINT_2F t2 = D2D1::Point2F(mx - a.ax * 3 - px * 6, my - a.ay * 3 - py * 6);
            g_rt->DrawLine(t0, t1, g_brush, 2);
            g_rt->DrawLine(t1, t2, g_brush, 2);
            g_rt->DrawLine(t2, t0, g_brush, 2);
        }
    }

    // Face buttons: triangle, circle, cross, square.
    {
        const float fx = 150, fy = -26, off = 36, rad = 19;
        struct Face { int k; float x, y; float r, g, b; } fb[] = {
            {7, 0, -off, 0.35f, 0.85f, 0.68f}, {5, off, 0, 0.96f, 0.38f, 0.40f},
            {4, 0, off, 0.50f, 0.66f, 1.0f}, {6, -off, 0, 0.96f, 0.58f, 0.86f}};
        for (const Face& b : fb) {
            D2D1_ELLIPSE e = D2D1::Ellipse(P(fx + b.x, fy + b.y), rad, rad);
            bool on = hi == b.k;
            if (on) { glow(e); lit_color(0.95f); g_rt->FillEllipse(e, g_brush); }
            else {
                ID2D1LinearGradientBrush* gb = vgrad(fy + b.y - rad, fy + b.y + rad,
                                                     D2D1::ColorF(0.22f, 0.22f, 0.25f), D2D1::ColorF(0.10f, 0.10f, 0.12f));
                g_rt->FillEllipse(e, gb);
                gb->Release();
            }
            color(1, 1, 1, 0.14f);
            g_rt->DrawEllipse(e, g_brush, 1.2f);
            if (on) color(1, 1, 1); else color(b.r, b.g, b.b);
            float x = e.point.x, y = e.point.y;
            if (b.k == 7) {
                D2D1_POINT_2F a = D2D1::Point2F(x, y - 9), c = D2D1::Point2F(x - 9, y + 6), d = D2D1::Point2F(x + 9, y + 6);
                g_rt->DrawLine(a, c, g_brush, 2.2f); g_rt->DrawLine(c, d, g_brush, 2.2f); g_rt->DrawLine(d, a, g_brush, 2.2f);
            } else if (b.k == 5) {
                g_rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), 8.5f, 8.5f), g_brush, 2.2f);
            } else if (b.k == 4) {
                g_rt->DrawLine(D2D1::Point2F(x - 8, y - 8), D2D1::Point2F(x + 8, y + 8), g_brush, 2.2f);
                g_rt->DrawLine(D2D1::Point2F(x + 8, y - 8), D2D1::Point2F(x - 8, y + 8), g_brush, 2.2f);
            } else {
                g_rt->DrawRectangle(D2D1::RectF(x - 8, y - 8, x + 8, y + 8), g_brush, 2.2f);
            }
        }
    }

    // SELECT and START, and the PS button between them.
    {
        struct Small { int k; float x; const wchar_t* t; } sm[] = {{15, -46, L"SELECT"}, {14, 46, L"START"}};
        for (const Small& b : sm) {
            D2D1_ROUNDED_RECT r = D2D1::RoundedRect(D2D1::RectF(cx + b.x - 16, cy - 40, cx + b.x + 16, cy - 30), 5, 5);
            if (hi == b.k) {
                lit_color(0.25f);
                g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.rect.left - 6, r.rect.top - 6, r.rect.right + 6, r.rect.bottom + 6), 9, 9), g_brush);
                lit_color(0.95f);
            } else {
                color(0.13f, 0.13f, 0.15f);
            }
            g_rt->FillRoundedRectangle(r, g_brush);
            color(1, 1, 1, 0.18f);
            g_rt->DrawRoundedRectangle(r, g_brush, 1);
            color(1, 1, 1, hi == b.k ? 1.0f : 0.5f);
            g_rt->DrawText(b.t, (UINT32)wcslen(b.t), f_small, D2D1::RectF(cx + b.x - 30, cy - 62, cx + b.x + 40, cy - 44), g_brush);
        }
        D2D1_ELLIPSE ps = D2D1::Ellipse(P(0, -2), 15, 15);
        color(0.10f, 0.10f, 0.12f);
        g_rt->FillEllipse(ps, g_brush);
        color(1, 1, 1, 0.22f);
        g_rt->DrawEllipse(ps, g_brush, 1.2f);
        color(1, 1, 1, 0.45f);
        g_rt->DrawText(L"PS", 2, f_small, D2D1::RectF(cx - 9, cy - 12, cx + 14, cy + 8), g_brush);
    }

    // Sticks: a well, a domed cap and its grip ring. The right one is also lit
    // for its four directions, with an arrow.
    {
        struct Stick { int k; float x; bool right; } st[] = {{12, -66, false}, {13, 66, true}};
        for (const Stick& b : st) {
            const float sy = 34;
            bool on = hi == b.k || (b.right && hi >= 16);
            D2D1_ELLIPSE well = D2D1::Ellipse(P(b.x, sy), 33, 33), cap = D2D1::Ellipse(P(b.x, sy), 25, 25);
            color(0.04f, 0.04f, 0.05f);
            g_rt->FillEllipse(well, g_brush);
            if (on) { glow(cap); lit_color(0.95f); g_rt->FillEllipse(cap, g_brush); }
            else {
                ID2D1LinearGradientBrush* gb = vgrad(sy - 25, sy + 25, D2D1::ColorF(0.27f, 0.27f, 0.30f), D2D1::ColorF(0.11f, 0.11f, 0.13f));
                g_rt->FillEllipse(cap, gb);
                gb->Release();
            }
            color(1, 1, 1, 0.16f);
            g_rt->DrawEllipse(cap, g_brush, 1.2f);
            color(0, 0, 0, 0.35f);
            g_rt->DrawEllipse(D2D1::Ellipse(P(b.x, sy), 16, 16), g_brush, 2.5f);
            color(1, 1, 1, 0.7f);
            g_rt->DrawText(b.right ? L"R3" : L"L3", 2, f_small, D2D1::RectF(cx + b.x - 9, cy + sy + 36, cx + b.x + 20, cy + sy + 56), g_brush);
            if (b.right && hi >= 16) {
                float ax = hi == 18 ? -1.0f : hi == 19 ? 1.0f : 0.0f, ay = hi == 16 ? -1.0f : hi == 17 ? 1.0f : 0.0f;
                D2D1_POINT_2F a0 = P(b.x + ax * 30, sy + ay * 30), a1 = P(b.x + ax * 54, sy + ay * 54);
                color(1, 1, 1);
                g_rt->DrawLine(a0, a1, g_brush, 3);
                float px = -ay, py = ax;
                g_rt->DrawLine(a1, D2D1::Point2F(a1.x - ax * 9 + px * 7, a1.y - ay * 9 + py * 7), g_brush, 3);
                g_rt->DrawLine(a1, D2D1::Point2F(a1.x - ax * 9 - px * 7, a1.y - ay * 9 - py * 7), g_brush, 3);
            }
        }
    }
}

static void draw_controls()
{
    float x = 170, y = 70, w = 940, h = 580;
    dim(0.55f);
    panel(x, y, w, h);
    color(1, 1, 1);
    text(L"Controls", f_h1, x + 44, y + 30, w - 88, 36);
    std::vector<PlayerOpt> opts = player_options();
    std::vector<PadModel> ms = pad_models();
    int n = 5 + (int)ms.size();
    if (g_ctl_sel >= n) g_ctl_sel = n - 1;
    float row = 44, ry = y + 86;
    for (int i = 0; i < n; ++i, ry += row) {
        if (i == 4) ry += 14;   // a gap between the players and the devices
        bool sel = i == g_ctl_sel;
        D2D1_RECT_F rr = D2D1::RectF(x + 30, ry - 4, x + w - 30, ry + row - 8);
        if (sel || hovered(rr)) {
            color(1, 1, 1, sel ? 0.12f : 0.06f);
            g_rt->FillRoundedRectangle(D2D1::RoundedRect(rr, 8, 8), g_brush);
        }
        // a click picks the row; on the picked one it does what Enter does,
        // and on a player's ‹ or › it goes that way through the list
        g_btns.push_back({rr, [i] { if (g_ctl_sel == i) on_key(K_OK); else g_ctl_sel = i; }});
        if (sel && i < 4) {
            g_btns.push_back({D2D1::RectF(x + 450, rr.top, x + 520, rr.bottom), [] { on_key(K_LEFT); }});
        }
        std::wstring label, value;
        if (i < 4) {
            label = L"Player " + std::to_wstring(i + 1);
            value = player_label(ini_str(L"Controls", player_key(i).c_str(), L"auto"), opts);
            if (sel) value = L"‹   " + value + L"   ›";
        } else if (i == 4) {
            label = L"Keyboard keys";
            value = L"Change";
        } else {
            label = ms[i - 5].name + L" buttons";
            value = L"Change";
        }
        color(1, 1, 1, sel ? 1.0f : 0.75f);
        text(label, f_body, x + 50, ry + 4, 420, 28);
        if (sel) accent(1); else color(1, 1, 1, 0.6f);
        text(value, f_body, x + 470, ry + 4, w - 520, 28);
    }
    color(1, 1, 1, 0.7f);
    std::wstring help;
    if (g_ctl_sel < 4)
        help = L"Automatic: each controller is one player in the order Windows lists them, and the keyboard is "
               L"player 1 while no controller is connected. Pick the keyboard or a particular controller to fix "
               L"who is who, for example with several controllers connected.";
    else if (g_ctl_sel == 4)
        help = L"Which key is each button of the PS3 pad.";
    else
        help = L"Which button of this controller is each button of the PS3 pad. Every controller of this model uses it.";
    if (!sdl::ok) help += L" (SDL2.dll is missing beside the launcher, so only Xbox controllers are listed.)";
    text(help, f_small, x + 50, y + h - 112, w - 100, 60);
    hints({{L"← →  Change", -1}, {L"Enter / A  Choose", -1}, {L"Esc / B  Back", K_BACK},
           {L"Changes apply the next time the game starts.", -1}}, x + 50, y + h - 46);
}

static void draw_remap()
{
    float x = 40, y = 30, w = 1200, h = 660;
    dim(0.6f);
    panel(x, y, w, h);
    color(1, 1, 1);
    text(g_remap_kb ? L"Keyboard keys" : g_remap_pad.name + L" buttons", f_h1, x + 44, y + 26, w - 88, 36);
    int n = remap_rows();
    draw_ps3_pad(x + 300, y + 330, g_remap_sel < n ? g_remap_sel : -1);
    float lx = x + 620, lw = w - 660, row = 24.5f, ry = y + 80;
    for (int i = 0; i <= n; ++i, ry += row) {
        bool sel = i == g_remap_sel;
        D2D1_RECT_F rr = D2D1::RectF(lx - 10, ry - 1, lx + lw, ry + row - 1);
        if (sel || (!g_capturing && hovered(rr))) {
            color(1, 1, 1, sel ? (g_capturing ? 0.22f : 0.12f) : 0.06f);
            g_rt->FillRoundedRectangle(D2D1::RoundedRect(rr, 6, 6), g_brush);
        }
        if (!g_capturing) g_btns.push_back({rr, [i] { if (g_remap_sel == i) on_key(K_OK); else g_remap_sel = i; }});
        if (i == n) {
            color(1, 1, 1, sel ? 1.0f : 0.7f);
            text(L"Restore the defaults", f_small, lx, ry + 2, lw, 22);
            break;
        }
        color(1, 1, 1, sel ? 1.0f : 0.72f);
        text(kPs3Label[i], f_small, lx, ry + 2, 250, 22);
        if (sel && g_capturing) accent(1); else color(1, 1, 1, sel ? 1.0f : 0.6f);
        text(sel && g_capturing ? std::wstring(L"Press...") : remap_value_label(i), f_small, lx + 260, ry + 2, lw - 260, 22);
    }
    color(1, 1, 1, 0.8f);
    std::wstring hint;
    if (g_capturing)
        hint = g_remap_kb ? L"Press the key for " + std::wstring(kPs3Label[g_remap_sel]) + L".   Esc cancels."
                          : L"Press the button on the controller for " + std::wstring(kPs3Label[g_remap_sel]) +
                                L".   Esc cancels; after 6 seconds it gives up.";
    else
        hint = L"Pick a button of the PS3 pad, then press the " +
               std::wstring(g_remap_kb ? L"key" : L"button") + L" you want for it. If another button had it, the two swap.";
    text(hint, f_body, x + 60, y + 540, 520, 60);
    hints({{L"↑ ↓  Choose", -1}, {L"Enter / A  Change", -1}, {L"Esc / B  Back", K_BACK},
           {L"Changes apply the next time the game starts.", -1}}, x + 44, y + h - 42, 0.9f, !g_capturing);
}

static void render()
{
    create_target();
    {   // the colour scheme; while choosing one, the highlighted one is shown
        int want = g_mode == Mode::Choice && is_theme_setting(g_choice_setting) ? g_choice_sel : g_theme;
        int idx = resolve_theme(want);
        if (idx != g_theme_drawn || !g_bg) { T = &kThemes[idx]; make_background(); g_theme_drawn = idx; }
    }
    float t = (GetTickCount() - g_t0) / 1000.0f;
    g_btns.clear();   // the screens below list their buttons again as they draw
    g_rt->BeginDraw();
    D2D1_SIZE_F sz = g_rt->GetSize();
    g_w = sz.width; g_h = sz.height;
    g_scale = std::min(g_w / 1280.0f, g_h / 720.0f);
    float ox = (g_w - 1280 * g_scale) / 2, oy = (g_h - 720 * g_scale) / 2;
    g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
    g_rt->Clear(D2D1::ColorF(T->bottom.r, T->bottom.g, T->bottom.b));
    g_rt->SetTransform(D2D1::Matrix3x2F::Scale(g_w / 1280.0f, g_h / 720.0f));
    g_rt->FillRectangle(D2D1::RectF(0, 0, 1280, 720), g_bg);

    // The game's background while Play is selected, faded in and out.
    refresh_art();
    bool on_play = g_mode != Mode::Installing && g_mode != Mode::Updating && !g_cats.empty() &&
                   g_cats[g_cat].label == L"Game" && g_cats[g_cat].sel == 0;
    ID2D1Bitmap* pic = on_play ? art(g_pic) : nullptr;
    {   // the menu music: a moment after Play is selected, while this window has the focus
        static ULONGLONG since = 0;
        static int poll = 0;
        static float level = 1;
        if (poll-- <= 0) {   // the settings, twice a second
            poll = 30;
            level = 1;
            for (const Setting& s : g_settings) {
                if (wcscmp(s.key, L"Volume") == 0) level *= _wtoi(cfg_get(s).c_str()) / 100.0f;
                if (wcscmp(s.key, L"MenuMusic") == 0 && cfg_get(s) == L"0") level = 0;
            }
        }
        bool want = on_play && pic && g_cats[g_cat].outer.empty() && !g_overlay && GetForegroundWindow() == g_hwnd &&
                    !IsIconic(g_hwnd) && !game_window();
        ULONGLONG now = GetTickCount64();
        if (!want) since = 0;
        else if (!since) since = now;
        music::set(want && now - since > 900 ? 0.8f * level : 0.0f);
    }
    g_pic_a += ((pic ? 1.0f : 0.0f) - g_pic_a) * 0.08f;
    if (g_pic_a < 0.004f) g_pic_a = 0;
    if (g_pic_a > 0 && (pic || g_pic.bmp)) {
        g_rt->DrawBitmap(pic ? pic : g_pic.bmp, D2D1::RectF(0, 0, 1280, 720), g_pic_a,
                         D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        color(0, 0, 0, 0.45f * g_pic_a);   // keeps the menu's text readable over it
        g_rt->FillRectangle(D2D1::RectF(0, 0, 1280, 720), g_brush);
    }
    draw_waves(t);
    g_rt->SetTransform(D2D1::Matrix3x2F::Scale(g_scale, g_scale) * D2D1::Matrix3x2F::Translation(ox, oy));

    // ease the animated positions towards their targets
    g_cat_pos += (g_cat - g_cat_pos) * 0.2f;
    if (fabsf(g_cat - g_cat_pos) < 0.002f) g_cat_pos = (float)g_cat;
    for (auto& c : g_cats) {
        c.pos += (c.sel - c.pos) * 0.22f;
        if (fabsf(c.sel - c.pos) < 0.002f) c.pos = (float)c.sel;   // land exactly
        float sub = c.outer.empty() ? 0.0f : 1.0f;
        c.sub_a += (sub - c.sub_a) * 0.2f;
        if (fabsf(sub - c.sub_a) < 0.004f) c.sub_a = sub;
    }
    g_choice_pos += (g_choice_sel - g_choice_pos) * 0.25f;
    if (fabsf(g_choice_sel - g_choice_pos) < 0.002f) g_choice_pos = (float)g_choice_sel;
    g_choice_a += ((g_mode == Mode::Choice ? 1.0f : 0.0f) - g_choice_a) * 0.25f;

    draw_header();
    if (g_mode == Mode::Updating) {
        draw_menu(t);
        draw_updating();
    } else if (g_mode == Mode::Installing) {
        draw_installing();
    } else {
        draw_menu(t);
        if (g_mode == Mode::Message) draw_dialog(false);
        if (g_mode == Mode::Confirm) draw_dialog(true);
        if (g_mode == Mode::Choice) draw_choice();
        if (g_mode == Mode::Info) draw_info();
        if (g_mode == Mode::Host) draw_host();
        if (g_mode == Mode::Text) draw_text_entry(t);
        if (g_mode == Mode::Busy) draw_busy(t);
        if (g_mode == Mode::Controls) draw_controls();
        if (g_mode == Mode::Remap) draw_remap();
        if (g_mode == Mode::News) draw_news();
    }
    draw_toast();
    if (g_rt->EndDraw() == D2DERR_RECREATE_TARGET) release_target();
}

// ------------------------------------------------------------- input

static void on_key(Key k)
{
    if (g_mode == Mode::Updating || g_mode == Mode::Busy) return;   // these finish on their own
    if (g_mode == Mode::Controls) { controls_key(k); return; }
    if (g_mode == Mode::Remap) { remap_key(k); return; }
    if (g_mode == Mode::News) { news_key((int)k); return; }
    if (g_mode == Mode::Info) {
        int link = k == K_X ? 0 : k == K_Y ? 1 : -1;
        if (link >= 0 && g_info_page == 0 && link < (int)g_info_links.size()) open_path(g_info_links[link].second);
        else if (k == K_LEFT && g_info_page > 0) g_info_page--;
        else if ((k == K_RIGHT || k == K_OK) && g_info_page + 1 < (int)g_info.size()) g_info_page++;
        else if (k == K_BACK || k == K_OK) g_mode = Mode::Menu;
        return;
    }
    if (g_mode == Mode::Host) {
        if (k == K_OK) host_play();
        else if (k == K_X) host_copy();
        else if (k == K_Y) fw_allow();
        else if (k == K_BACK) g_mode = Mode::Menu;
        return;
    }
    if (g_mode == Mode::Text) {
        if (k == K_OK) { g_mode = Mode::Menu; auto f = g_te.ok; if (f) f(g_te.value); }
        else if (k == K_BACK) g_mode = Mode::Menu;
        else if (k == K_X) text_type(trim(get_clipboard()));
        return;
    }
    if (g_mode == Mode::Message) { if (k == K_OK || k == K_BACK) g_mode = Mode::Menu; return; }
    if (g_mode == Mode::Confirm) {
        if (k == K_OK) { g_mode = Mode::Menu; auto f = g_confirm_yes; if (f) f(); }
        else if (k == K_BACK) { g_mode = Mode::Menu; auto f = g_confirm_no; if (f) f(); }
        return;
    }
    if (g_mode == Mode::Choice) {
        const Setting& s = g_settings[g_choice_setting];
        if (k == K_UP && g_choice_sel > 0) g_choice_sel--;
        else if (k == K_DOWN && g_choice_sel + 1 < (int)s.values.size()) g_choice_sel++;
        else if (k == K_BACK || k == K_LEFT) g_mode = Mode::Menu;
        else if (k == K_OK) {
            bool changed = g_choice_sel != setting_index(s);
            cfg_set(s, s.values[g_choice_sel].first);     // the game picks it up within a second
            if (is_theme_setting(g_choice_setting)) load_theme();
            g_mode = Mode::Menu;
            if (changed && s.next_start && game_window())
                message(L"Saved", L"This one applies the next time the game starts.");
        }
        return;
    }
    if (g_mode == Mode::Installing) {
        if (k == K_BACK) confirm(L"Stop installing?", L"The installation stops now. Next time it resumes from the step it was on.",
                                 [] { cancel_install(); });
        return;
    }
    Category& c = g_cats[g_cat];
    switch (k) {
    // In a sub-list, as on the PS3, Left goes back out; Right does nothing.
    case K_LEFT:  if (close_sub()) break; if (g_cat > 0) g_cat--; break;
    case K_RIGHT: if (!c.outer.empty()) break; if (g_cat + 1 < (int)g_cats.size()) g_cat++; break;
    case K_UP:    if (c.sel > 0) c.sel--; break;
    case K_DOWN:  if (c.sel + 1 < (int)c.items.size()) c.sel++; break;
    case K_OK:    c.items[c.sel].act(); break;
    case K_BACK:
        if (close_sub()) break;
        if (c.sel > 0) c.sel = 0;
        else if (g_overlay) back_to_game();
        break;
    default:
        break;
    }
}

// F1 in the game: the settings over it. The launcher may be hidden behind a
// running game (started from Play), or not running at all (then the game
// starts it with --settings, and it closes again on the way back).
static void show_settings_overlay()
{
    g_overlay = true;
    build_menu();
    goto_category(L"Settings");
    g_cats[g_cat].sel = 0;
    g_cat_pos = (float)g_cat;
    g_mode = Mode::Menu;
    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    RECT gr, lr;
    HWND game = game_window();
    if (game && GetWindowRect(game, &gr) && GetWindowRect(g_hwnd, &lr)) {   // centred on the game
        int lw = lr.right - lr.left, lh = lr.bottom - lr.top;
        SetWindowPos(g_hwnd, HWND_TOPMOST, (gr.left + gr.right - lw) / 2, std::max((int)gr.top, (int)(gr.top + gr.bottom - lh) / 2),
                     0, 0, SWP_NOSIZE);
    } else {
        SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);   // above a fullscreen game
    }
    SetForegroundWindow(g_hwnd);
}

static void back_to_game()
{
    g_overlay = false;
    SetWindowPos(g_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    HWND game = game_window();
    if (g_started_for_settings) { PostMessageW(g_hwnd, WM_CLOSE, 0, 0); }
    else if (game) ShowWindow(g_hwnd, g_hidden_for_game ? SW_HIDE : SW_MINIMIZE);
    if (game) SetForegroundWindow(game);
    build_menu();
    goto_category(L"Settings");
}

// ------------------------------------------------------------- updates
//
// System > Check for updates asks GitHub for the latest release. When it is
// newer than version.txt, and the player agrees, it downloads the release zip,
// copies the saves (gamedata\) to save-backups\<time>_before_<version>, lays
// the new files over the install and runs the installer once, which rebuilds
// what changed. The player's own things are never written: gamedata\
// (saves, trophies), licenses\, dlc\, game\ (the extracted and translated
// game), build-mingw\ (the built game), cache\, out\, save-backups\,
// config.ini and launcher.ini. Nothing is deleted. If the saves changed
// during the copy anyway, the backup is put back.

static const wchar_t kUpdateHost[] = L"api.github.com";
static const wchar_t kUpdatePath[] = L"/repos/mpolizel/CHDPS3Recomp/releases?per_page=15";

struct UpdateState {
    std::mutex m;
    bool busy = false, finished = false, ok = false;
    std::wstring step, error, latest, url, notes;
    double done = 0, total = 0;
};
static UpdateState g_upd;
static bool g_update_then_restart = false;   // the install that follows is the update's
static HANDLE g_single = nullptr;            // the one-launcher-at-a-time mutex

static std::string http_get(const std::wstring& host, const std::wstring& path, std::wstring& err,
                            const std::wstring& to_file = L"", bool progress = false)
{
    std::string body;
    HINTERNET s = WinHttpOpen(L"CHDLauncher", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) { err = L"No internet access."; return body; }
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(s, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof redirect);
    HINTERNET c = WinHttpConnect(s, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = nullptr;
    if (c) {
        r = WinHttpOpenRequest(c, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                               WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    }
    FILE* out = nullptr;
    if (r && WinHttpSendRequest(r, L"Accept: application/vnd.github+json\r\n", (DWORD)-1L,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, nullptr)) {
        DWORD status = 0, len = sizeof status;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
        DWORD clen = 0; len = sizeof clen;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &clen, &len, WINHTTP_NO_HEADER_INDEX);
        if (status != 200) {
            err = L"The update server answered " + std::to_wstring(status) + L".";
        } else {
            if (!to_file.empty()) out = _wfopen(to_file.c_str(), L"wb");
            if (!to_file.empty() && !out) err = L"Could not write the download.";
            double got = 0;
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(r, &avail) || avail == 0) break;
                std::string chunk(avail, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(r, &chunk[0], avail, &read) || read == 0) break;
                if (out) fwrite(chunk.data(), 1, read, out); else body.append(chunk, 0, read);
                got += read;
                if (progress) { std::lock_guard<std::mutex> lk(g_upd.m); g_upd.done = got; g_upd.total = clen; }
            }
            if (clen && got < clen && err.empty()) err = L"The download was cut short.";
        }
    } else if (err.empty()) {
        err = L"Could not reach GitHub. Check your internet connection.";
    }
    if (out) fclose(out);
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return body;
}

static std::string json_str(const std::string& j, const std::string& key, size_t from = 0, size_t* at = nullptr)
{
    size_t k = j.find("\"" + key + "\"", from);
    if (k == std::string::npos) return "";
    size_t q = j.find_first_not_of(" \t\r\n", j.find(':', k) + 1);
    if (q == std::string::npos || j[q] != '"') return "";   // null, or not a string
    std::string v;
    for (size_t i = q + 1; i < j.size() && j[i] != '"'; ++i) {
        if (j[i] == '\\' && i + 5 < j.size() && j[i + 1] == 'u') {   // \uXXXX, as UTF-8
            unsigned cp = (unsigned)strtoul(j.substr(i + 2, 4).c_str(), nullptr, 16);
            i += 5;
            if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < j.size() && j[i + 1] == '\\' && j[i + 2] == 'u') {
                unsigned lo = (unsigned)strtoul(j.substr(i + 3, 4).c_str(), nullptr, 16);
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 6;
            }
            if (cp < 0x80) v += (char)cp;
            else if (cp < 0x800) { v += (char)(0xC0 | cp >> 6); v += (char)(0x80 | (cp & 63)); }
            else if (cp < 0x10000) { v += (char)(0xE0 | cp >> 12); v += (char)(0x80 | (cp >> 6 & 63)); v += (char)(0x80 | (cp & 63)); }
            else { v += (char)(0xF0 | cp >> 18); v += (char)(0x80 | (cp >> 12 & 63)); v += (char)(0x80 | (cp >> 6 & 63)); v += (char)(0x80 | (cp & 63)); }
        } else if (j[i] == '\\' && i + 1 < j.size()) {
            char e = j[++i];
            v += e == 'n' ? '\n' : e == 'r' ? '\r' : e == 't' ? '\t' : e;
        } else {
            v += j[i];
        }
    }
    if (at) *at = q;
    return v;
}

static long version_value(const std::wstring& v)
{
    int a = 0, b = 0, c = 0;
    swscanf(v.c_str() + (!v.empty() && (v[0] == L'v' || v[0] == L'V')), L"%d.%d.%d", &a, &b, &c);
    return a * 10000L + b * 100L + c;
}

static void update_status(const std::wstring& step)
{
    std::lock_guard<std::mutex> lk(g_upd.m);
    g_upd.step = step;
    g_upd.done = g_upd.total = 0;
}

// Started by RecompLauncher (RECOMPLAUNCHER=1): it keeps the game up to date itself, so this
// launcher neither looks for nor installs updates (its rule; a direct start still checks).
static bool by_recomplauncher()
{
    const char* v = getenv("RECOMPLAUNCHER");
    return v && strcmp(v, "1") == 0;
}

static void update_fail(const std::wstring& why)
{
    std::lock_guard<std::mutex> lk(g_upd.m);
    g_upd.error = why;
    g_upd.busy = false;
    g_upd.finished = true;
    g_upd.ok = false;
}

// The releases newer than this one, newest first, from GitHub's release list
// (drafts and pre-releases left out). CHD_UPDATE_TEST_JSON=<file> reads that
// file instead of asking GitHub: for testing the notification and What's new.
struct Release { std::wstring tag, url; std::string body; };

static std::string fetch_releases(std::wstring& err)
{
    wchar_t test[MAX_PATH];
    if (GetEnvironmentVariableW(L"CHD_UPDATE_TEST_JSON", test, MAX_PATH)) {
        std::string j;
        if (FILE* f = _wfopen(test, L"rb")) {
            char b[4096];
            for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) j.append(b, n);
            fclose(f);
        } else {
            err = L"Could not read CHD_UPDATE_TEST_JSON.";
        }
        return j;
    }
    return http_get(kUpdateHost, kUpdatePath, err);
}

static std::vector<Release> newer_releases(const std::string& j)
{
    std::vector<Release> out;
    const long current = version_value(version_text());
    std::vector<size_t> starts;
    for (size_t at = j.find("\"tag_name\""); at != std::string::npos; at = j.find("\"tag_name\"", at + 1)) starts.push_back(at);
    for (size_t i = 0; i < starts.size(); ++i) {
        size_t end = i + 1 < starts.size() ? starts[i + 1] : j.size();
        std::string seg = j.substr(starts[i], end - starts[i]);
        auto flag = [&](const char* key) {
            size_t k = seg.find(std::string("\"") + key + "\"");
            if (k == std::string::npos) return false;
            size_t v = seg.find_first_not_of(" \t\r\n", seg.find(':', k) + 1);
            return v != std::string::npos && seg.compare(v, 4, "true") == 0;
        };
        if (flag("draft") || flag("prerelease")) continue;
        Release r;
        r.tag = widen(json_str(seg, "tag_name"));
        if (version_value(r.tag) <= current) continue;
        for (size_t at = 0;;) {
            std::string u = json_str(seg, "browser_download_url", at, &at);
            if (u.empty()) break;
            if (u.size() > 16 && u.compare(u.size() - 16, 16, "-windows-x64.zip") == 0) { r.url = widen(u); break; }
            ++at;
        }
        r.body = json_str(seg, "body");
        out.push_back(r);
    }
    std::sort(out.begin(), out.end(), [](const Release& a, const Release& b) { return version_value(a.tag) > version_value(b.tag); });
    return out;
}

// What the last check found (the background one at start, or the menu's).
struct Available {
    std::mutex m;
    std::vector<Release> news;   // newer releases, newest first
    std::wstring latest, url;    // the newest with a Windows package
};
static Available g_avail;

static void set_available(const std::vector<Release>& news)
{
    std::lock_guard<std::mutex> lk(g_avail.m);
    g_avail.news = news;
    g_avail.latest.clear();
    g_avail.url.clear();
    for (const Release& r : news)
        if (!r.url.empty()) { g_avail.latest = r.tag; g_avail.url = r.url; break; }
}

static std::wstring skipped_version()
{
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"Update", L"Skip", L"", buf, 64, g_ini.c_str());
    return buf;
}

static std::wstring update_available()
{
    std::lock_guard<std::mutex> lk(g_avail.m);
    if (g_avail.latest.empty() || g_avail.latest == skipped_version()) return L"";
    return g_avail.latest;
}

static void check_for_updates()
{
    {
        std::lock_guard<std::mutex> lk(g_upd.m);
        if (g_upd.busy) return;
        g_upd.finished = g_upd.ok = false;
        g_upd.error.clear(); g_upd.latest.clear(); g_upd.url.clear(); g_upd.notes.clear();
        g_upd.done = g_upd.total = 0;
        g_upd.busy = true;
        g_upd.step = L"Checking for updates";
    }
    g_mode = Mode::Updating;
    std::thread([] {
        if (by_recomplauncher()) {
            update_fail(L"This game was started by RecompLauncher, which keeps it up to date: its updates are installed there.");
            return;
        }
        std::wstring err;
        std::string j = fetch_releases(err);
        if (!err.empty()) { update_fail(err); return; }
        if (j.find('[') == std::string::npos) { update_fail(L"GitHub did not send the list of versions."); return; }
        std::vector<Release> news = newer_releases(j);
        set_available(news);
        std::lock_guard<std::mutex> lk(g_upd.m);
        g_upd.latest = version_text();
        for (const Release& r : news) if (!r.url.empty()) { g_upd.latest = r.tag; g_upd.url = r.url; break; }
        if (g_upd.url.empty() && !news.empty()) g_upd.latest = news.front().tag;   // newer, but no package yet
        g_upd.busy = false;
        g_upd.finished = true;
        g_upd.ok = true;
    }).detach();
}

// ---- the notification and What's new
//
// As the PS3's notifications: a check at start that finds a newer version
// (not one the player chose to skip) slides a notice into the top right for a
// few seconds, and a dot stays on System. System > Check for updates then
// shows What's new -- every release since this one, from GitHub's release
// notes, wrapped to the panel and scrolled -- with Update now, Later and Skip
// this version (launcher.ini [Update] Skip; Check for updates still offers it).

struct Toast { wchar_t icon = 0; std::wstring title, text; bool pending = false; ULONGLONG start = 0; };
static Toast g_toast;
static std::mutex g_toast_m;

static void notify(wchar_t icon, const std::wstring& title, const std::wstring& text)
{
    std::lock_guard<std::mutex> lk(g_toast_m);
    g_toast.icon = icon; g_toast.title = title; g_toast.text = text;
    g_toast.pending = true; g_toast.start = 0;
}

static void start_update_check()
{
    if (by_recomplauncher()) return;
    for (const Setting& s : g_settings)
        if (wcscmp(s.key, L"CheckUpdates") == 0 && cfg_get(s) == L"0") return;
    std::thread([] {
        std::wstring err;
        std::string j = fetch_releases(err);
        if (!err.empty() || j.empty()) return;   // offline: nothing to say
        set_available(newer_releases(j));
        std::wstring v = update_available();
        if (!v.empty()) {
            if (v[0] == L'v' || v[0] == L'V') v = v.substr(1);
            notify(0xE895, L"Update available", L"Version " + v + L"  ·  System > Check for updates");
        }
    }).detach();
}

static void draw_toast()
{
    std::lock_guard<std::mutex> lk(g_toast_m);
    if (g_toast.pending) {   // shown once the menu is on screen
        if (g_mode != Mode::Menu || g_overlay || !IsWindowVisible(g_hwnd) || IsIconic(g_hwnd)) return;
        g_toast.pending = false;
        g_toast.start = GetTickCount64();
    }
    if (!g_toast.start) return;
    float e = (GetTickCount64() - g_toast.start) / 1000.0f;
    if (e > 7.0f) { g_toast.start = 0; return; }
    float in = std::min(1.0f, e / 0.35f), out = e > 6.4f ? std::max(0.0f, 1 - (e - 6.4f) / 0.6f) : 1.0f;
    float a = in * out, ease = 1 - (1 - in) * (1 - in);
    const float w = 420, h = 70, x = 1280 - 32 - w + (1 - ease) * 60, y = 22;
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), 10, 10);
    color(T->panel.r, T->panel.g, T->panel.b, 0.96f * a);
    g_rt->FillRoundedRectangle(rr, g_brush);
    color(T->tint.r, T->tint.g, T->tint.b, 0.45f * a);
    g_rt->DrawRoundedRectangle(rr, g_brush, 1.2f);
    color(T->tint.r, T->tint.g, T->tint.b, a);
    text(std::wstring(1, g_toast.icon), f_icon_item, x + 14, y + 10, 52, 52);
    color(1, 1, 1, a);
    text(g_toast.title, f_body, x + 70, y + 12, w - 84, 26);
    color(1, 1, 1, 0.75f * a);
    text(g_toast.text, f_small, x + 70, y + 38, w - 84, 24);
    if (g_mode == Mode::Menu)   // clicked: what's new, as System > Check for updates
        g_btns.push_back({rr.rect, [] { { std::lock_guard<std::mutex> l2(g_toast_m); g_toast.start = 0; } open_update(); }});
}

// What's new, as lines to draw: the release notes' Markdown made plain.
// The intro (what the package is) and "Updating" (how to update by hand) are
// left out: the launcher does that part.
struct NewsLine { int kind; int level; std::wstring text; };   // kind 0 version, 1 heading, 2 bullet, 3 paragraph
static std::vector<NewsLine> g_news;
static std::wstring g_news_latest;
static float g_news_scroll = 0, g_news_scroll_pos = 0;
static int g_news_btn = 0;

static std::wstring plain(const std::string& t)
{
    std::string o;
    for (size_t i = 0; i < t.size(); ++i) {
        if (t.compare(i, 2, "**") == 0 || t.compare(i, 2, "__") == 0) { ++i; continue; }
        if (t[i] == '`') continue;
        if (t[i] == '[') {   // [text](url) -> text
            size_t c = t.find("](", i);
            size_t e = c == std::string::npos ? c : t.find(')', c);
            if (c != std::string::npos && e != std::string::npos) { o += t.substr(i + 1, c - i - 1); i = e; continue; }
        }
        o += t[i];
    }
    return widen(o);
}

static void build_news(const std::vector<Release>& news)
{
    g_news.clear();
    int shown = 0;
    for (const Release& r : news) {
        if (++shown > 5) break;
        std::wstring v = r.tag;
        if (!v.empty() && (v[0] == L'v' || v[0] == L'V')) v = v.substr(1);
        g_news.push_back({0, 0, L"Version " + v});
        bool skip = true;   // until the first heading
        size_t pos = 0;
        while (pos <= r.body.size()) {
            size_t nl = r.body.find('\n', pos);
            std::string line = r.body.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            pos = nl == std::string::npos ? r.body.size() + 1 : nl + 1;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t ind = line.find_first_not_of(' ');
            if (ind == std::string::npos) continue;
            std::string t = line.substr(ind);
            if (t[0] == '#') {
                size_t n = t.find_first_not_of("# ");
                std::string name = n == std::string::npos ? "" : t.substr(n);
                skip = name.find("Updating") != std::string::npos || name.empty();
                if (!skip) g_news.push_back({1, 0, plain(name)});
                continue;
            }
            if (skip) continue;
            if (t.compare(0, 2, "> ") == 0) t = t.substr(2);
            if (t.compare(0, 2, "- ") == 0 || t.compare(0, 2, "* ") == 0)
                g_news.push_back({2, (int)std::min<size_t>(ind / 2, 2), plain(t.substr(2))});
            else
                g_news.push_back({3, 0, plain(t)});
        }
    }
    g_news_scroll = g_news_scroll_pos = 0;
    g_news_btn = 0;
}

static void open_news()
{
    std::vector<Release> news;
    {
        std::lock_guard<std::mutex> lk(g_avail.m);
        news = g_avail.news;
        g_news_latest = g_avail.latest;
    }
    build_news(news);
    g_mode = Mode::News;
}

static void open_update()
{
    if (!update_available().empty()) { open_news(); return; }
    check_for_updates();
}

static const float kNewsX = 150, kNewsY = 50, kNewsW = 980, kNewsH = 620;
static const float kNewsTop = kNewsY + 108, kNewsBottom = kNewsY + kNewsH - 112;
static D2D1_RECT_F g_news_btn_r[3];   // where the buttons are, for the mouse

// Lays the lines out from y0, each wrapped to the panel's width; returns the
// height they take.
static float layout_news(float y0, bool draw)
{
    float y = y0;
    const float lx = kNewsX + 44, lw = kNewsW - 88 - 16;
    for (size_t i = 0; i < g_news.size(); ++i) {
        const NewsLine& l = g_news[i];
        IDWriteTextFormat* f = l.kind == 0 ? f_h1 : f_body;
        float indent = l.kind == 2 ? 26.0f + 24.0f * l.level : 0.0f;
        if (l.kind == 0 && i > 0) y += 22;
        if (l.kind == 1) y += 10;
        float hgt = text_height(l.text, f, lw - indent);
        if (draw && y + hgt > kNewsTop - 40 && y < kNewsBottom + 40) {
            if (l.kind == 0) color(1, 1, 1);
            else if (l.kind == 1) accent(0.95f);
            else color(1, 1, 1, 0.85f);
            if (l.kind == 2) text(l.level ? L"–" : L"•", f, lx + indent - 18, y, 18, hgt);
            text(l.text, f, lx + indent, y, lw - indent, hgt + 4);
        }
        y += hgt + (l.kind == 0 ? 8 : 6);
    }
    return y - y0;
}

static void draw_news()
{
    const float x = kNewsX, y = kNewsY, w = kNewsW, h = kNewsH;
    dim(0.6f);
    panel(x, y, w, h);
    color(1, 1, 1);
    std::wstring v = g_news_latest;
    if (!v.empty() && (v[0] == L'v' || v[0] == L'V')) v = v.substr(1);
    text(L"What's new", f_h1, x + 44, y + 30, w - 88, 36);
    color(1, 1, 1, 0.65f);
    text(L"Version " + v + L" is available; you have " + version_text() + L". Your saves, settings, licences and DLC "
         L"are kept, and a copy of your saves is made first.", f_small, x + 44, y + 70, w - 88, 24);

    // the notes, wrapped to the panel and scrolled inside it
    float total = layout_news(0, false), view = kNewsBottom - kNewsTop;
    float max_scroll = std::max(0.0f, total - view);
    g_news_scroll = std::clamp(g_news_scroll, 0.0f, max_scroll);
    g_news_scroll_pos += (g_news_scroll - g_news_scroll_pos) * 0.3f;
    g_rt->PushAxisAlignedClip(D2D1::RectF(x + 20, kNewsTop, x + w - 20, kNewsBottom), D2D1_ANTIALIAS_MODE_ALIASED);
    layout_news(kNewsTop - g_news_scroll_pos, true);
    g_rt->PopAxisAlignedClip();
    if (max_scroll > 0) {   // where in the notes we are
        float bar_h = view * view / total, bar_y = kNewsTop + (view - bar_h) * (g_news_scroll_pos / max_scroll);
        color(1, 1, 1, 0.12f);
        g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + w - 30, kNewsTop, x + w - 26, kNewsBottom), 2, 2), g_brush);
        color(T->tint.r, T->tint.g, T->tint.b, 0.8f);
        g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + w - 30, bar_y, x + w - 26, bar_y + bar_h), 2, 2), g_brush);
    }

    // Update now / Later / Skip this version
    const wchar_t* labels[3] = {L"Update now", L"Later", L"Skip this version"};
    float bx = x + 44, by = y + h - 98;
    for (int i = 0; i < 3; ++i) {
        float bw = i == 2 ? 210.0f : 160.0f;
        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(bx, by, bx + bw, by + 42), 8, 8);
        g_news_btn_r[i] = rr.rect;
        if (i == g_news_btn) {
            color(T->tint.r, T->tint.g, T->tint.b, 0.35f);
            g_rt->FillRoundedRectangle(rr, g_brush);
        }
        color(1, 1, 1, i == g_news_btn ? 0.9f : 0.3f);
        g_rt->DrawRoundedRectangle(rr, g_brush, 1.2f);
        color(1, 1, 1, i == g_news_btn ? 1.0f : 0.7f);
        f_body->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        text(labels[i], f_body, bx, by + 9, bw, 26);
        f_body->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        bx += bw + 16;
    }
    accent(0.85f);
    text(L"↑ ↓  Scroll      ← →  Choose      Enter / A  Select      Esc / B  Later", f_small, x + 44, y + h - 44, w - 88, 24);
}

static void apply_update();

static void news_key(int k)
{
    switch ((Key)k) {
    case K_UP:    g_news_scroll -= 90; break;
    case K_DOWN:  g_news_scroll += 90; break;
    case K_LEFT:  if (g_news_btn > 0) g_news_btn--; break;
    case K_RIGHT: if (g_news_btn < 2) g_news_btn++; break;
    case K_BACK:  g_mode = Mode::Menu; break;
    case K_OK:
        if (g_news_btn == 0) {
            std::wstring url, latest;
            { std::lock_guard<std::mutex> lk(g_avail.m); url = g_avail.url; latest = g_avail.latest; }
            if (url.empty()) { message(L"Update", L"This version has no Windows package yet."); return; }
            { std::lock_guard<std::mutex> lk(g_upd.m); g_upd.url = url; g_upd.latest = latest; }
            apply_update();
        } else if (g_news_btn == 1) {
            g_mode = Mode::Menu;
        } else {
            WritePrivateProfileStringW(L"Update", L"Skip", g_news_latest.c_str(), g_ini.c_str());
            g_mode = Mode::Menu;
            message(L"Version skipped", L"You won't be notified about this version again. System > Check for updates "
                    L"still offers it, and the next version is announced as usual.");
        }
        break;
    default: break;
    }
}

static bool run_hidden(const std::wstring& cmd, DWORD wait_ms)
{
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cl(cmd.begin(), cmd.end());
    cl.push_back(0);
    if (!CreateProcessW(nullptr, cl.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        g_root.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    bool ok = WaitForSingleObject(pi.hProcess, wait_ms) == WAIT_OBJECT_0;
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return ok && code == 0;
}

// Copy a tree file by file, skipping the top-level names in `keep`.
// Returns the number of files that could not be written.
static int copy_over(const std::wstring& from, const std::wstring& to, const std::vector<std::wstring>& keep,
                     int depth = 0)
{
    int failed = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((from + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    CreateDirectoryW(to.c_str(), nullptr);
    do {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        if (depth == 0) {
            bool skip = false;
            for (const auto& k : keep) if (_wcsicmp(k.c_str(), n.c_str()) == 0) skip = true;
            if (skip) continue;
        }
        std::wstring s = from + L"\\" + n, d = to + L"\\" + n;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            failed += copy_over(s, d, keep, depth + 1);
        } else if (!CopyFileW(s.c_str(), d.c_str(), FALSE)) {
            ++failed;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return failed;
}

// ------------------------------------------------------------- save import
//
// A save made in RPCS3 (or on a PS3, decrypted) is a folder named
// <title id>__CASTLEVANIA-HOD-SAVE with PARAM.SFO and USR-DATA. RPCS3 keeps
// them in dev_hdd0\home\<user>\savedata. The game's own goes to
// gamedata\dev_hdd0\home\00000001\savedata\NPUB30505__CASTLEVANIA-HOD-SAVE.

static const wchar_t kSaveSuffix[] = L"__CASTLEVANIA-HOD-SAVE";
static const wchar_t kSaveName[] = L"NPUB30505__CASTLEVANIA-HOD-SAVE";

static bool is_save_dir(const std::wstring& d)
{
    std::wstring n = base_name(d);
    return n.size() > wcslen(kSaveSuffix) && n.compare(n.size() - wcslen(kSaveSuffix), std::wstring::npos, kSaveSuffix) == 0 &&
           file_exists(d + L"\\PARAM.SFO") && file_exists(d + L"\\USR-DATA");
}

// The save under a picked folder: the folder itself, or below it in the
// places RPCS3 and a PS3's USB copy keep saves.
static std::wstring find_save(const std::wstring& root, int depth = 0)
{
    if (is_save_dir(root)) return root;
    if (depth >= 5) return L"";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return L"";
    std::vector<std::wstring> dirs;
    do {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L".." || !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        std::wstring l = n;
        for (auto& c : l) c = towlower(c);
        // Only the folders a save can be under: RPCS3's tree, a USB copy's, saves.
        if (depth == 0 || l == L"dev_hdd0" || l == L"home" || l == L"savedata" || l == L"ps3" ||
            (l.size() == 8 && l.find_first_not_of(L"0123456789") == std::wstring::npos) ||
            l.find(L"castlevania-hod-save") != std::wstring::npos)
            dirs.push_back(root + L"\\" + n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    for (const auto& d : dirs) if (is_save_dir(d)) return d;
    for (const auto& d : dirs) { std::wstring f = find_save(d, depth + 1); if (!f.empty()) return f; }
    return L"";
}

// A save straight from a PS3 is encrypted: its data looks random. The game's
// own data is mostly zeros.
static bool save_encrypted(const std::wstring& dir)
{
    FILE* f = _wfopen((dir + L"\\USR-DATA").c_str(), L"rb");
    if (!f) return false;
    std::vector<unsigned char> b(65536);
    size_t n = fread(b.data(), 1, b.size(), f);
    fclose(f);
    if (n < 256) return false;
    size_t zeros = 0;
    for (size_t i = 0; i < n; ++i) zeros += b[i] == 0;
    return zeros * 20 < n;   // under 5% zeros
}

// The title id inside PARAM.SFO names the save's folder; a save from another
// release gets NPUB30505's (the same length, swapped in place).
static void save_rename_sfo(const std::wstring& dir, const std::string& from_id)
{
    if (from_id.empty() || from_id == "NPUB30505") return;
    std::wstring p = dir + L"\\PARAM.SFO";
    FILE* f = _wfopen(p.c_str(), L"r+b");
    if (!f) return;
    std::vector<char> b(65536);
    size_t n = fread(b.data(), 1, b.size(), f);
    b.resize(n);
    bool changed = false;
    for (size_t i = 0; i + from_id.size() <= n; ++i)
        if (memcmp(&b[i], from_id.data(), from_id.size()) == 0) { memcpy(&b[i], "NPUB30505", 9); changed = true; }
    if (changed) { fseek(f, 0, SEEK_SET); fwrite(b.data(), 1, b.size(), f); }
    fclose(f);
}

static void import_save()
{
    if (game_window()) {
        message(L"Import a save", L"Close the game first: it keeps its save open while it runs.");
        return;
    }
    std::wstring picked = pick_folder(g_hwnd, L"RPCS3's folder, or the save's folder (..._CASTLEVANIA-HOD-SAVE)");
    if (picked.empty()) return;
    std::wstring src = find_save(picked);
    if (src.empty()) {
        message(L"No save found",
                L"There's no Harmony of Despair save in that folder. Pick RPCS3's folder (the one with rpcs3.exe), "
                L"or the save itself: a folder whose name ends in __CASTLEVANIA-HOD-SAVE.");
        return;
    }
    if (save_encrypted(src)) {
        message(L"This save is encrypted",
                L"It comes straight from a PS3, which encrypts saves. Decrypt it on the PS3 first (Apollo Save Tool "
                L"can), copy it again, and import that copy.");
        return;
    }
    std::wstring dst_parent = g_root + L"\\gamedata\\dev_hdd0\\home\\00000001\\savedata";
    std::wstring dst = dst_parent + L"\\" + kSaveName;
    if (_wcsicmp(src.c_str(), dst.c_str()) == 0) { message(L"Import a save", L"That is already this game's save."); return; }
    bool have = dir_exists(dst);
    confirm(L"Import this save?",
            src + L"\n" + (have ? L"It replaces your current save. A copy of yours goes to save-backups first."
                                : L"You have no save yet, so nothing is replaced."),
            [src, dst, dst_parent, have] {
        if (have) {
            SYSTEMTIME st; GetLocalTime(&st);
            wchar_t stamp[64];
            swprintf(stamp, 64, L"%04d-%02d-%02d_%02d%02d%02d", st.wYear, st.wMonth, st.wDay,
                     st.wHour, st.wMinute, st.wSecond);
            CreateDirectoryW((g_root + L"\\save-backups").c_str(), nullptr);
            std::wstring backup = g_root + L"\\save-backups\\" + stamp + L"_before_import";
            if (copy_over(g_root + L"\\gamedata", backup, {}) != 0) {
                message(L"Import a save", L"Your save could not be backed up, so nothing was changed.");
                return;
            }
        }
        SHCreateDirectoryExW(nullptr, dst_parent.c_str(), nullptr);
        if (have) {   // replace, not merge: no file of the old save stays behind
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW((dst + L"\\*").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW((dst + L"\\" + fd.cFileName).c_str()); }
                while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }
        if (copy_over(src, dst, {}) != 0) {
            message(L"Import a save", L"Some of the save's files could not be copied. Your old save is in save-backups.");
            return;
        }
        std::wstring n = base_name(src);
        save_rename_sfo(dst, narrow(n.substr(0, n.size() - wcslen(kSaveSuffix))));
        message(L"Save imported", L"Play to continue from it.");
    });
}

// A fingerprint of every file under dir (names, sizes and contents), to make
// sure the saves are exactly as they were.
static unsigned long long tree_hash(const std::wstring& dir, const std::wstring& rel = L"")
{
    unsigned long long hsh = 1469598103934665603ull;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return hsh;
    std::vector<std::wstring> names;
    do { std::wstring n = fd.cFileName; if (n != L"." && n != L"..") names.push_back(n); } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(names.begin(), names.end());
    for (const auto& n : names) {
        std::wstring p = dir + L"\\" + n;
        for (wchar_t ch : rel + L"/" + n) { hsh ^= (unsigned)ch; hsh *= 1099511628211ull; }
        if (GetFileAttributesW(p.c_str()) & FILE_ATTRIBUTE_DIRECTORY) {
            hsh ^= tree_hash(p, rel + L"/" + n); hsh *= 1099511628211ull;
        } else if (FILE* f = _wfopen(p.c_str(), L"rb")) {
            char buf[65536];
            size_t got;
            while ((got = fread(buf, 1, sizeof buf, f)) > 0)
                for (size_t i = 0; i < got; ++i) { hsh ^= (unsigned char)buf[i]; hsh *= 1099511628211ull; }
            fclose(f);
        }
    }
    return hsh;
}

static void apply_update()
{
    if (by_recomplauncher()) return;
    stop_hosting();   // online\psnr.exe is one of the files the update replaces
    std::wstring url, latest;
    {
        std::lock_guard<std::mutex> lk(g_upd.m);
        url = g_upd.url; latest = g_upd.latest;
        g_upd.busy = true; g_upd.finished = false; g_upd.error.clear();
    }
    g_mode = Mode::Updating;
    std::thread([url, latest] {
        std::wstring work = g_root + L"\\cache\\update";
        run_hidden(L"cmd /c rmdir /s /q \"" + work + L"\"", 60000);
        CreateDirectoryW((g_root + L"\\cache").c_str(), nullptr);
        CreateDirectoryW(work.c_str(), nullptr);

        // 1. Download (a github.com URL that redirects to the file).
        update_status(L"Downloading " + latest);
        URL_COMPONENTS uc{};
        uc.dwStructSize = sizeof uc;
        wchar_t host[256], path[2048];
        uc.lpszHostName = host; uc.dwHostNameLength = 256;
        uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
        if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { update_fail(L"The release has no Windows package."); return; }
        std::wstring zip = work + L"\\release.zip", err;
        http_get(host, path, err, zip, true);
        if (!err.empty()) { update_fail(err); return; }

        // 2. Unpack (tar.exe ships with Windows 10 and 11 and reads zip).
        update_status(L"Unpacking");
        std::wstring x = work + L"\\x";
        CreateDirectoryW(x.c_str(), nullptr);
        if (!run_hidden(L"tar.exe -xf \"" + zip + L"\" -C \"" + x + L"\"", 600000)) {
            update_fail(L"The downloaded package could not be unpacked.");
            return;
        }
        std::wstring src;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((x + L"\\CHDPS3Recomp-*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) { src = x + L"\\" + fd.cFileName; FindClose(h); }
        if (src.empty() || !file_exists(src + L"\\tools\\install.py") || !file_exists(src + L"\\version.txt")) {
            update_fail(L"The downloaded package is not a CHDPS3Recomp release.");
            return;
        }

        // 3. Saves first: a dated copy that is never deleted.
        update_status(L"Backing up your saves");
        std::wstring saves = g_root + L"\\gamedata", backup;
        unsigned long long before = 0;
        if (dir_exists(saves)) {
            SYSTEMTIME st; GetLocalTime(&st);
            wchar_t stamp[64];
            swprintf(stamp, 64, L"%04d-%02d-%02d_%02d%02d%02d", st.wYear, st.wMonth, st.wDay,
                     st.wHour, st.wMinute, st.wSecond);
            CreateDirectoryW((g_root + L"\\save-backups").c_str(), nullptr);
            backup = g_root + L"\\save-backups\\" + stamp + L"_before_" + latest;
            if (copy_over(saves, backup, {}) != 0) { update_fail(L"Your saves could not be backed up, so nothing was changed."); return; }
            before = tree_hash(saves);
        }

        // 4. The new files over the install. The running launcher and the
        // SDL2.dll it has loaded are renamed out of the way (Windows lets a
        // file in use be renamed, not replaced).
        update_status(L"Copying the new version");
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring dir(self);
        dir = dir.substr(0, dir.find_last_of(L"\\/") + 1);
        const std::wstring in_use[] = {self, dir + L"SDL2.dll"};
        for (const std::wstring& f : in_use) {
            DeleteFileW((f + L".old").c_str());
            if (file_exists(f)) MoveFileW(f.c_str(), (f + L".old").c_str());
        }
        static const std::vector<std::wstring> keep = {
            L"gamedata", L"save-backups", L"licenses", L"dlc", L"game", L"build-mingw", L"cache", L"out",
            L"config.ini", L"launcher.ini"};
        int failed = copy_over(src, g_root, keep);
        for (const std::wstring& f : in_use)   // the copy did not bring one: keep ours
            if (!file_exists(f)) MoveFileW((f + L".old").c_str(), f.c_str());
        if (failed) { update_fail(std::to_wstring(failed) + L" files could not be replaced. Close the game and try again."); return; }

        // 5. The saves must be exactly as before; if not, put the backup back.
        if (!backup.empty() && tree_hash(saves) != before) {
            copy_over(backup, saves, {});
            update_fail(L"Your saves changed during the update, so the backup was put back. Try again.");
            return;
        }
        run_hidden(L"cmd /c rmdir /s /q \"" + work + L"\"", 60000);
        std::lock_guard<std::mutex> lk(g_upd.m);
        g_upd.busy = false; g_upd.finished = true; g_upd.ok = true;
        g_upd.step = L"applied";
    }).detach();
}

static void poll_update()
{
    bool finished = false, ok = false;
    std::wstring step, error, latest, url, notes;
    {
        std::lock_guard<std::mutex> lk(g_upd.m);
        if (!g_upd.finished) return;
        g_upd.finished = false;
        ok = g_upd.ok; step = g_upd.step; error = g_upd.error;
        latest = g_upd.latest; url = g_upd.url; notes = g_upd.notes;
        finished = true;
    }
    if (!finished) return;
    g_mode = Mode::Menu;
    if (!ok) { message(L"Update", error.empty() ? L"The update could not be completed." : error); return; }
    if (step == L"applied") {
        // Rebuild what the new version changed; the launcher restarts after.
        std::wstring why;
        g_update_then_restart = true;
        if (!start_install(L"", L"", why)) { g_update_then_restart = false; message(L"Update", why); return; }
        g_mode = Mode::Installing;
        return;
    }
    std::wstring current = version_text();
    if (version_value(latest) <= version_value(current)) {
        message(L"No update", L"You have the latest version (" + current + L").");
    } else if (url.empty()) {
        message(L"Update", L"Version " + latest + L" is out, but it has no Windows package yet.");
    } else {
        open_news();   // the manual check offers a skipped version too
        g_news_latest = latest;
    }
}

static void draw_updating()
{
    std::lock_guard<std::mutex> lk(g_upd.m);
    float x = 290, y = 230, w = 700, h = 220;
    panel(x, y, w, h);
    color(1, 1, 1);
    text(L"Update", f_h1, x + 40, y + 34, w - 80, 36);
    color(1, 1, 1, 0.9f);
    text(g_upd.step, f_body, x + 40, y + 92, w - 80, 26);
    if (g_upd.total > 0) {
        bar(x + 40, y + 132, w - 80, (float)(g_upd.done / g_upd.total));
        color(1, 1, 1, 0.7f);
        text(human(g_upd.done, true) + L" of " + human(g_upd.total, true), f_small, x + 40, y + 150, w - 80, 22);
    }
}

static void poll_install()
{
    bool finished = false; int code = 0; std::wstring err;
    {
        std::lock_guard<std::mutex> lk(g_inst.m);
        if (g_inst.finished) { finished = true; code = g_inst.exit_code; err = g_inst.error; g_inst.finished = false; }
    }
    if (!finished) return;
    if (g_mode == Mode::Confirm || g_mode == Mode::Installing) g_mode = Mode::Menu;
    if (code == 0 && g_update_then_restart) {
        // The update is in place and built: start the new launcher, close this one.
        g_update_then_restart = false;
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        STARTUPINFOW si{}; si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        // Let go of the one-launcher mutex first: the new launcher, finding
        // it held, would hand over to this one and close, and then this one
        // closes too, leaving none.
        if (g_single) { ReleaseMutex(g_single); CloseHandle(g_single); g_single = nullptr; }
        if (CreateProcessW(self, nullptr, nullptr, nullptr, FALSE, 0, nullptr, g_root.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
            PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
            return;
        }
        message(L"Updated", L"The new version is installed. Open the launcher again to use it.");
        return;
    }
    g_update_then_restart = false;
    if (code == 0) {
        goto_category(L"Game");
        g_cats[g_cat].sel = 0;
        if (g_installing_dlc)
            message(L"DLC added", L"The DLC is unlocked. It shows in the game the next time it starts.");
        else
            message(L"Ready to play", L"The game is installed. Choose Play to start it.");
    } else {
        static const wchar_t* why[] = {
            nullptr, L"Setting up the game failed.", nullptr,
            L"This package isn't the USA PSN release of Castlevania: Harmony of Despair (NPUB30505).",
            L"A download failed (the PS3 firmware from Sony, or the build tools). Check your internet connection and try again.",
            L"Building the game failed.",
            L"The licence file (.rap) isn't valid.",
        };
        std::wstring m = (code > 0 && code < 7 && why[code]) ? why[code] : L"The installation stopped.";
        if (!err.empty()) m += L"\n" + err;
        m += L"\nThe details are in Logs (install.log).";
        message(L"Installation stopped", m);
    }
}

typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, XINPUT_STATE*);
static XInputGetStateFn g_xget = nullptr;


static void poll_pad()
{
    static WORD prev = 0;
    static DWORD repeat_at = 0;
    WORD b = 0;
    SHORT lx = 0, ly = 0;
    if (g_mode == Mode::Remap && g_capturing) {
        if (!g_remap_kb && sdl::ok) capture_pad();
        return;
    }
    if (sdl::ok) {
        if (!sdl::read(b, lx, ly)) { prev = 0; return; }
    } else {
        if (!g_xget) return;
        XINPUT_STATE st{};
        if (g_xget(0, &st) != ERROR_SUCCESS) { prev = 0; return; }
        b = st.Gamepad.wButtons;
        lx = st.Gamepad.sThumbLX;
        ly = st.Gamepad.sThumbLY;
    }
    const SHORT dz = 16000;
    if (lx < -dz) b |= XINPUT_GAMEPAD_DPAD_LEFT;
    if (lx > dz) b |= XINPUT_GAMEPAD_DPAD_RIGHT;
    if (ly > dz) b |= XINPUT_GAMEPAD_DPAD_UP;
    if (ly < -dz) b |= XINPUT_GAMEPAD_DPAD_DOWN;
    if (g_pad_swallow) {   // until the button chosen for a remap is let go
        if (!(b & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_Y))) g_pad_swallow = false;
        prev = b;
        return;
    }
    WORD pressed = b & ~prev;
    const WORD dirs = XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT | XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN;
    DWORD now = GetTickCount();
    if ((b & dirs) && (b & dirs) == (prev & dirs) && now >= repeat_at) { pressed |= b & dirs; repeat_at = now + 140; }
    else if (pressed & dirs) repeat_at = now + 400;
    if (GetForegroundWindow() == g_hwnd) {
        if (pressed & XINPUT_GAMEPAD_DPAD_LEFT) on_key(K_LEFT);
        if (pressed & XINPUT_GAMEPAD_DPAD_RIGHT) on_key(K_RIGHT);
        if (pressed & XINPUT_GAMEPAD_DPAD_UP) on_key(K_UP);
        if (pressed & XINPUT_GAMEPAD_DPAD_DOWN) on_key(K_DOWN);
        if (pressed & XINPUT_GAMEPAD_A) on_key(K_OK);
        if (pressed & XINPUT_GAMEPAD_B) on_key(K_BACK);
        if (pressed & XINPUT_GAMEPAD_X) on_key(K_X);
        if (pressed & XINPUT_GAMEPAD_Y) on_key(K_Y);
    }
    prev = b;
}

static bool to_design(LPARAM lp, float& x, float& y)
{
    float ox = (g_w - 1280 * g_scale) / 2, oy = (g_h - 720 * g_scale) / 2;
    x = ((short)LOWORD(lp) - ox) / g_scale;
    y = ((short)HIWORD(lp) - oy) / g_scale;
    return true;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_SIZE:
        if (g_rt) g_rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        return 0;
    case WM_KEYDOWN:
        if (capture_key(wp, lp)) return 0;
        if (g_mode == Mode::Text) {   // typing: the letters arrive as WM_CHAR
            if (wp == VK_RETURN) on_key(K_OK);
            else if (wp == VK_ESCAPE) on_key(K_BACK);
            else if (wp == VK_BACK && !g_te.value.empty()) g_te.value.pop_back();
            else if (wp == 'V' && (GetKeyState(VK_CONTROL) & 0x8000)) on_key(K_X);
            return 0;
        }
        switch (wp) {
        case 'C': on_key(K_X); break;
        case 'F': on_key(K_Y); break;
        case VK_LEFT: on_key(K_LEFT); break;
        case VK_RIGHT: on_key(K_RIGHT); break;
        case VK_UP: on_key(K_UP); break;
        case VK_DOWN: on_key(K_DOWN); break;
        case VK_RETURN: case VK_SPACE: on_key(K_OK); break;
        case VK_ESCAPE: case VK_BACK: on_key(K_BACK); break;
        }
        return 0;
    case WM_CHAR:
        if (g_mode == Mode::Text && wp >= 32 && !(GetKeyState(VK_CONTROL) & 0x8000)) text_type(std::wstring(1, (wchar_t)wp));
        return 0;
    case WM_MOUSEWHEEL:
        on_key(GET_WHEEL_DELTA_WPARAM(wp) > 0 ? K_UP : K_DOWN);
        return 0;
    case WM_MOUSEMOVE:
        to_design(lp, g_mx, g_my);
        return 0;
    case WM_RBUTTONDOWN:     // Back, as Esc / B (and the mouse's own back button)
        if (!g_capturing) on_key(K_BACK);
        return 0;
    case WM_XBUTTONDOWN:
        if (GET_XBUTTON_WPARAM(wp) == XBUTTON1 && !g_capturing) on_key(K_BACK);
        return TRUE;
    case WM_LBUTTONDOWN: {
        {   // the buttons of the screen on top, the last drawn first
            float x, y;
            to_design(lp, x, y);
            g_mx = x; g_my = y;
            for (size_t i = g_btns.size(); i-- > 0;) {
                const D2D1_RECT_F& r = g_btns[i].r;
                if (x < r.left || x > r.right || y < r.top || y > r.bottom) continue;
                auto f = g_btns[i].f;   // it may change the screen, and so the list
                f();
                return 0;
            }
        }
        if (g_capturing) return 0;
        if (g_mode == Mode::Message) { g_mode = Mode::Menu; return 0; }
        if (g_mode == Mode::News) {   // What's new: its three buttons
            float x, y;
            to_design(lp, x, y);
            for (int i = 0; i < 3; ++i) {
                const D2D1_RECT_F& b = g_news_btn_r[i];
                if (x >= b.left && x <= b.right && y >= b.top && y <= b.bottom) { g_news_btn = i; news_key(K_OK); }
            }
            return 0;
        }
        if (g_mode != Mode::Menu) return 0;
        float x, y;
        to_design(lp, x, y);
        for (const auto& hb : g_hits) {
            if (x < hb.r.left || x > hb.r.right || y < hb.r.top || y > hb.r.bottom) continue;
            if (hb.item == -2) { close_sub(); }   // the stacked icons of a sub-list
            else if (hb.item < 0) { g_cat = hb.cat; }
            else if (g_cats[g_cat].sel == hb.item) { on_key(K_OK); }
            else { g_cats[g_cat].sel = hb.item; }
            break;
        }
        return 0;
    }
    case WM_APP_SHOW_SETTINGS:
        show_settings_overlay();
        return 0;
    case WM_APP_GAME_EXITED:
        if (g_overlay) { g_overlay = false; build_menu(); }
        SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        g_hidden_for_game = false;
        ShowWindow(h, SW_SHOW);
        SetForegroundWindow(h);
        return 0;
    case WM_CLOSE:
        if (g_mode == Mode::Installing) {
            confirm(L"Stop installing and quit?", L"The installation stops now. Next time it resumes from the step it was on.",
                    [] { cancel_install(); DestroyWindow(g_hwnd); });
            return 0;
        }
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdline, int show)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool want_settings = cmdline && wcsstr(cmdline, L"--settings");
    HANDLE single = CreateMutexW(nullptr, TRUE, L"CHDPS3RecompLauncher");
    g_single = single;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(L"CHDLauncher", nullptr);
        if (other && want_settings) PostMessageW(other, WM_APP_SHOW_SETTINGS, 0, 0);
        else if (other) { ShowWindow(other, SW_SHOW); SetForegroundWindow(other); }
        return 0;
    }
    find_root();
    { WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa); }   // Online: address checks
    init_settings();
    load_theme();
    {   // a launcher left behind by an update (renamed so the new one could be written)
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        DeleteFileW((std::wstring(self) + L".old").c_str());
        std::wstring dir(self);
        DeleteFileW((dir.substr(0, dir.find_last_of(L"\\/") + 1) + L"SDL2.dll.old").c_str());
    }
    sdl::load();
    if (HMODULE x = LoadLibraryW(L"xinput1_4.dll")) g_xget = (XInputGetStateFn)GetProcAddress(x, "XInputGetState");

    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dw);
    create_formats();
    build_menu();
    g_cat_pos = (float)g_cat;
    if (!want_settings) start_update_check();

    WNDCLASSW wc{};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));   // the Recomp Launcher's "R" (launcher.rc)
    wc.lpszClassName = L"CHDLauncher";
    RegisterClassW(&wc);

    UINT dpi = GetDpiForSystem();
    int ww = MulDiv(1280, dpi, 96), wh = MulDiv(720, dpi, 96);
    RECT r{0, 0, ww, wh};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
    g_hwnd = CreateWindowExW(0, L"CHDLauncher", L"Castlevania: Harmony of Despair - PS3 Recomp",
                             WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    if (want_settings) {
        g_started_for_settings = true;
        show_settings_overlay();
    } else {
        ShowWindow(g_hwnd, show);
    }
    g_t0 = GetTickCount();

    MSG msg;
    for (;;) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto out;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        poll_install();
        poll_update();
        poll_busy();
        if (!IsWindowVisible(g_hwnd) || IsIconic(g_hwnd)) { Sleep(50); continue; }
        poll_pad();
        render();        // EndDraw waits for the display's refresh
    }
out:
    if (g_job) CloseHandle(g_job);  // kill-on-close: no installer is left running
    upnp_close();                              // the router stops forwarding
    if (g_psnr_job) CloseHandle(g_psnr_job);   // nor an online server
    release_target();
    if (g_single) CloseHandle(g_single);
    CoUninitialize();
    return 0;
}
