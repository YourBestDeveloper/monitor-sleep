/* Monitor Sleep: turns off the monitors from a tray icon, hotkey or command line. */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wtsapi32.h>
#include <wchar.h>

#define APP_NAME        L"MonitorSleep"
#define MAIN_CLASS      L"MonitorSleep.Main"
#define OFF_CLASS       L"MonitorSleep.Off"
#define RUN_KEY         L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define APPROVED_KEY    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"

#define WM_TRAY         (WM_APP + 1)
#define WM_REMOTE_HELLO (WM_APP + 2)
#define HOTKEY_ID       1
#define HOTKEY_COUNT    2
#define TRAY_UID        1

#define IDM_OFF         100
#define IDM_STARTUP     101
#define IDM_EDIT        102
#define IDM_RELOAD      103
#define IDM_EXIT        104
#define IDM_LOCK        105
#define IDM_OFFONLOCK   106

#define WIDEN2(x)       L##x
#define WIDEN(x)        WIDEN2(x)
#define DEFAULT_HOTKEY_A  "Win+Shift+Z"
#define DEFAULT_HOTKEY2_A ""

#define DEFAULT_DELAY   500
#define MAX_DELAY       60000
#define RELEASE_WAIT_MAX 5000
#define LOCK_WAIT_MAX   5000
#define LOCK_SETTLE_MS  1000
#define WORKER_MARGIN   10000
#define WAKE_GUARD_MS   2000

#define TIMER_TRAY      1
#define TIMER_HOTKEY    2
#define TRAY_RETRY_MAX  30

enum { LOCK_NONE, LOCK_NOW, LOCK_ALREADY };

static const GUID GUID_DISPLAY_STATE =   /* GUID_CONSOLE_DISPLAY_STATE */
    {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};

static const wchar_t *const HOTKEY_KEYS[HOTKEY_COUNT]     = { L"Hotkey", L"Hotkey2" };
static const wchar_t *const HOTKEY_DEFAULTS[HOTKEY_COUNT] = { WIDEN(DEFAULT_HOTKEY_A), WIDEN(DEFAULT_HOTKEY2_A) };

typedef struct {
    UINT    mods;
    UINT    vk;
    BOOL    valid;
    wchar_t text[64];
} HotkeyCfg;

typedef struct {
    HotkeyCfg hk[HOTKEY_COUNT];
    DWORD   delayMs;
    BOOL    lockOnSleep;
    BOOL    offOnLock;
} Config;

static HINSTANCE g_inst;
static HWND      g_main;
static UINT      g_msgTaskbarCreated;
static HICON     g_icon;
static Config    g_cfg;
static wchar_t   g_iniPath[MAX_PATH];
static volatile LONG64 g_offDeadline;  /* 0 = idle */
static BOOL      g_trayAdded;
static int       g_trayRetries;
static HPOWERNOTIFY g_powerNotify;
static DWORD     g_displayState = 1;   /* 0 off, 1 on, 2 dimmed */
static ULONGLONG g_displayOnSince;
static BOOL      g_hkRegistered[HOTKEY_COUNT];
static BOOL      g_hkActive[HOTKEY_COUNT];

static BOOL AnyInputHeld(void)
{
    for (int vk = 1; vk < 256; vk++) {
        if (vk == VK_PACKET) continue;
        if (GetAsyncKeyState(vk) & 0x8000) return TRUE;
    }
    return FALSE;
}

/* A key-up arriving after the display is off would wake it again. */
static void WaitForInputRelease(void)
{
    ULONGLONG until = GetTickCount64() + RELEASE_WAIT_MAX;
    while (AnyInputHeld() && GetTickCount64() < until) Sleep(20);
}

/* Handled on our own message-only window, so no other process is involved. */
static BOOL MonitorsOff(void)
{
    HWND h = CreateWindowExW(0, OFF_CLASS, L"", 0, 0, 0, 0, 0,
                             HWND_MESSAGE, NULL, g_inst, NULL);
    if (!h) return FALSE;
    DefWindowProcW(h, WM_SYSCOMMAND, SC_MONITORPOWER, 2 /* off */);
    DestroyWindow(h);
    return TRUE;
}

/* The secure desktop shown while locked cannot be opened by a user process. */
static BOOL InputDesktopIsLocked(void)
{
    HDESK d = OpenInputDesktop(0, FALSE, DESKTOP_SWITCHDESKTOP);
    if (!d) return TRUE;
    CloseDesktop(d);
    return FALSE;
}

static BOOL SessionIsLocked(void)
{
    WTSINFOEXW *info = NULL;
    DWORD cb = 0;
    BOOL locked = FALSE;
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx,
                                    (LPWSTR *)&info, &cb)) {
        if (info && info->Level == 1)
            locked = info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK;
        WTSFreeMemory(info);
    }
    return locked || InputDesktopIsLocked();
}

/* Switching off before the lock screen is up lets it turn the display back on. */
static void WaitForLockScreen(void)
{
    ULONGLONG until = GetTickCount64() + LOCK_WAIT_MAX;
    while (!SessionIsLocked() && GetTickCount64() < until) Sleep(50);
    Sleep(LOCK_SETTLE_MS);
}

static BOOL SleepSequence(DWORD delayMs, int lockMode)
{
    /* Key state cannot be read reliably once the lock screen is up. */
    if (lockMode != LOCK_ALREADY) WaitForInputRelease();
    if (delayMs) Sleep(delayMs);
    if (lockMode == LOCK_NOW && LockWorkStation()) WaitForLockScreen();
    else if (lockMode == LOCK_ALREADY) WaitForLockScreen();
    return MonitorsOff();
}

typedef struct { LONG64 deadline; DWORD delayMs; int lockMode; } OffJob;

static DWORD WINAPI OffWorker(LPVOID param)
{
    OffJob job = *(OffJob *)param;
    HeapFree(GetProcessHeap(), 0, param);

    SleepSequence(job.delayMs, job.lockMode);

    InterlockedCompareExchange64(&g_offDeadline, 0, job.deadline);
    return 0;
}

/* UI thread only. Requests are ignored while one is pending, unless that
 * worker has overrun its maximum lifetime. */
static void RequestMonitorsOff(int lockMode)
{
    LONG64 now = (LONG64)GetTickCount64();
    LONG64 pending = InterlockedCompareExchange64(&g_offDeadline, 0, 0);
    if (pending != 0 && now < pending) return;

    OffJob *job = HeapAlloc(GetProcessHeap(), 0, sizeof *job);
    if (!job) return;
    job->delayMs = g_cfg.delayMs;
    job->lockMode = lockMode;
    job->deadline = now + RELEASE_WAIT_MAX + job->delayMs + WORKER_MARGIN
                  + (lockMode != LOCK_NONE ? LOCK_WAIT_MAX + LOCK_SETTLE_MS : 0);
    InterlockedExchange64(&g_offDeadline, job->deadline);

    HANDLE t = CreateThread(NULL, 0, OffWorker, job, 0, NULL);
    if (t) {
        CloseHandle(t);
    } else {
        InterlockedCompareExchange64(&g_offDeadline, 0, job->deadline);
        HeapFree(GetProcessHeap(), 0, job);
    }
}

static void RequestFromUser(void)
{
    RequestMonitorsOff(g_cfg.lockOnSleep ? LOCK_NOW : LOCK_NONE);
}

/* A hotkey press that wakes the display must not switch it off again. */
static BOOL HotkeyShouldTurnOff(void)
{
    if (!g_powerNotify) return TRUE;
    if (g_displayState == 0) return FALSE;
    if (g_displayState == 1 && GetTickCount64() - g_displayOnSince < WAKE_GUARD_MS) return FALSE;
    return TRUE;
}

static void Trim(wchar_t *s)
{
    wchar_t *p = s;
    while (*p == L' ' || *p == L'\t') p++;
    if (p != s) memmove(s, p, (wcslen(p) + 1) * sizeof(wchar_t));
    size_t n = wcslen(s);
    while (n && (s[n - 1] == L' ' || s[n - 1] == L'\t')) s[--n] = 0;
}

static UINT KeyFromName(const wchar_t *k)
{
    static const struct { const wchar_t *name; UINT vk; } named[] = {
        {L"Pause", VK_PAUSE}, {L"Break", VK_PAUSE}, {L"ScrollLock", VK_SCROLL}, {L"Scroll", VK_SCROLL},
        {L"Insert", VK_INSERT}, {L"Ins", VK_INSERT}, {L"Delete", VK_DELETE}, {L"Del", VK_DELETE},
        {L"Home", VK_HOME}, {L"End", VK_END}, {L"PageUp", VK_PRIOR}, {L"PgUp", VK_PRIOR},
        {L"PageDown", VK_NEXT}, {L"PgDn", VK_NEXT}, {L"Up", VK_UP}, {L"Down", VK_DOWN},
        {L"Left", VK_LEFT}, {L"Right", VK_RIGHT}, {L"Space", VK_SPACE}, {L"Tab", VK_TAB},
        {L"Enter", VK_RETURN}, {L"Return", VK_RETURN}, {L"Esc", VK_ESCAPE}, {L"Escape", VK_ESCAPE},
        {L"Backspace", VK_BACK}, {L"PrintScreen", VK_SNAPSHOT},
        {L"Sleep", VK_SLEEP}, {L"Apps", VK_APPS}, {L"Menu", VK_APPS},
        {L"Multiply", VK_MULTIPLY}, {L"Add", VK_ADD}, {L"Subtract", VK_SUBTRACT},
        {L"Divide", VK_DIVIDE}, {L"Decimal", VK_DECIMAL},
        {L"`", VK_OEM_3}, {L"-", VK_OEM_MINUS}, {L"=", VK_OEM_PLUS}, {L"[", VK_OEM_4},
        {L"]", VK_OEM_6}, {L"\\", VK_OEM_5}, {L";", VK_OEM_1}, {L"'", VK_OEM_7},
        {L",", VK_OEM_COMMA}, {L".", VK_OEM_PERIOD}, {L"/", VK_OEM_2},
    };
    size_t len = wcslen(k);
    if (len == 1) {
        wchar_t c = towupper(k[0]);
        if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) return c;
    }
    if ((k[0] == L'F' || k[0] == L'f') && len >= 2 && len <= 3) {
        int n = _wtoi(k + 1);
        if (n >= 1 && n <= 24) return VK_F1 + n - 1;
    }
    if (_wcsnicmp(k, L"Num", 3) == 0 && len == 4 && k[3] >= L'0' && k[3] <= L'9')
        return VK_NUMPAD0 + (k[3] - L'0');
    if (_wcsnicmp(k, L"Numpad", 6) == 0 && len == 7 && k[6] >= L'0' && k[6] <= L'9')
        return VK_NUMPAD0 + (k[6] - L'0');
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++)
        if (_wcsicmp(k, named[i].name) == 0) return named[i].vk;
    return 0;
}

static BOOL ParseHotkey(const wchar_t *text, UINT *mods, UINT *vk)
{
    wchar_t buf[64];
    wcsncpy(buf, text, 63); buf[63] = 0;
    *mods = 0; *vk = 0;

    wchar_t *tok = buf;
    for (;;) {
        wchar_t *plus = wcschr(tok, L'+');
        if (plus) *plus = 0;
        Trim(tok);
        if (!*tok) return FALSE;
        if (!_wcsicmp(tok, L"Ctrl") || !_wcsicmp(tok, L"Control")) *mods |= MOD_CONTROL;
        else if (!_wcsicmp(tok, L"Alt"))                            *mods |= MOD_ALT;
        else if (!_wcsicmp(tok, L"Shift"))                          *mods |= MOD_SHIFT;
        else if (!_wcsicmp(tok, L"Win") || !_wcsicmp(tok, L"Windows")) *mods |= MOD_WIN;
        else {
            if (*vk) return FALSE;
            *vk = KeyFromName(tok);
            if (!*vk) return FALSE;
        }
        if (!plus) break;
        tok = plus + 1;
    }
    return *vk != 0;
}

/* Windows reserves Win+L for locking; RegisterHotKey cannot take it. */
static BOOL IsWinL(const HotkeyCfg *h)
{
    return h->valid && h->mods == MOD_WIN && h->vk == 'L';
}

static BOOL IsDuplicateHotkey(int i)
{
    for (int j = 0; j < i; j++)
        if (g_cfg.hk[j].valid && g_cfg.hk[i].valid &&
            g_cfg.hk[j].mods == g_cfg.hk[i].mods && g_cfg.hk[j].vk == g_cfg.hk[i].vk)
            return TRUE;
    return FALSE;
}

static void SetIniPath(const wchar_t *explicitPath)
{
    if (explicitPath) {
        GetFullPathNameW(explicitPath, MAX_PATH, g_iniPath, NULL);
        return;
    }
    wchar_t dir[MAX_PATH];
    if (FAILED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, dir))) {
        GetModuleFileNameW(NULL, dir, MAX_PATH);
        wchar_t *slash = wcsrchr(dir, L'\\');
        if (slash) *slash = 0;
    } else {
        wcsncat(dir, L"\\" APP_NAME, MAX_PATH - wcslen(dir) - 1);
        CreateDirectoryW(dir, NULL);
    }
    _snwprintf(g_iniPath, MAX_PATH, L"%ls\\monitor-sleep.ini", dir);
    g_iniPath[MAX_PATH - 1] = 0;
}

static void EnsureIniFile(void)
{
    if (GetFileAttributesW(g_iniPath) != INVALID_FILE_ATTRIBUTES) return;
    static const char defaults[] =
        "; Monitor Sleep settings. After editing, choose \"Reload settings\" in the tray menu.\r\n"
        ";\r\n"
        "; Hotkey, Hotkey2  each turns the monitors off. Modifiers Ctrl, Alt, Shift, Win and one key,\r\n"
        ";   joined with '+'. Keys: A-Z, 0-9, F1-F24, Pause, ScrollLock, Insert, Home, End, PageUp,\r\n"
        ";   PageDown, Num0-Num9, Space, ...   Leave empty to disable.\r\n"
        ";   Win+L cannot be a hotkey (Windows reserves it); use OffOnLock for that.\r\n"
        "; DelayMs  wait in milliseconds before the monitors turn off (0-60000).\r\n"
        "; LockOnSleep  1 = lock the computer before turning the monitors off, 0 = do not lock.\r\n"
        "; OffOnLock  1 = turn the monitors off whenever the computer is locked (Win+L, etc.), 0 = do not.\r\n"
        "[Settings]\r\n"
        "Hotkey=" DEFAULT_HOTKEY_A "\r\n"
        "Hotkey2=" DEFAULT_HOTKEY2_A "\r\n"
        "DelayMs=500\r\n"
        "LockOnSleep=0\r\n"
        "OffOnLock=1\r\n";
    HANDLE f = CreateFileW(g_iniPath, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(f, defaults, sizeof defaults - 1, &w, NULL);
        CloseHandle(f);
    }
}

static void LoadConfig(Config *c)
{
    for (int i = 0; i < HOTKEY_COUNT; i++) {
        HotkeyCfg *h = &c->hk[i];
        GetPrivateProfileStringW(L"Settings", HOTKEY_KEYS[i], HOTKEY_DEFAULTS[i], h->text, 64, g_iniPath);
        Trim(h->text);
        h->valid = h->text[0] && ParseHotkey(h->text, &h->mods, &h->vk);
    }
    /* GetPrivateProfileInt returns "-1" as 0xFFFFFFFF. */
    INT d = (INT)GetPrivateProfileIntW(L"Settings", L"DelayMs", DEFAULT_DELAY, g_iniPath);
    c->delayMs = d < 0 ? DEFAULT_DELAY : (d > MAX_DELAY ? MAX_DELAY : (DWORD)d);
    c->lockOnSleep = GetPrivateProfileIntW(L"Settings", L"LockOnSleep", 0, g_iniPath) != 0;
    c->offOnLock = GetPrivateProfileIntW(L"Settings", L"OffOnLock", 1, g_iniPath) != 0;
}

static BOOL SaveFlag(const wchar_t *key, BOOL on)
{
    return WritePrivateProfileStringW(L"Settings", key, on ? L"1" : L"0", g_iniPath);
}

static void QuotedExePath(wchar_t *out, size_t cch)
{
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    _snwprintf(out, cch, L"\"%ls\"", exe);
    out[cch - 1] = 0;
}

/* Task Manager disables a Run entry via StartupApproved\Run (byte 0, bit 0). */
static BOOL StartupEnabled(void)
{
    wchar_t val[MAX_PATH + 8] = L"", want[MAX_PATH + 8];
    DWORD cb = sizeof val - sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, APP_NAME, RRF_RT_REG_SZ, NULL, val, &cb) != ERROR_SUCCESS)
        return FALSE;
    QuotedExePath(want, MAX_PATH + 8);
    if (_wcsicmp(val, want) != 0) return FALSE;

    BYTE approved[16] = {0};
    cb = sizeof approved;
    if (RegGetValueW(HKEY_CURRENT_USER, APPROVED_KEY, APP_NAME, RRF_RT_REG_BINARY, NULL, approved, &cb) == ERROR_SUCCESS
        && cb >= 1 && (approved[0] & 1))
        return FALSE;
    return TRUE;
}

static BOOL SetStartup(BOOL on)
{
    HKEY k;
    LSTATUS r = RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL);
    if (r != ERROR_SUCCESS) return FALSE;
    if (on) {
        wchar_t v[MAX_PATH + 8];
        QuotedExePath(v, MAX_PATH + 8);
        r = RegSetValueExW(k, APP_NAME, 0, REG_SZ, (const BYTE *)v, (DWORD)((wcslen(v) + 1) * sizeof(wchar_t)));
    } else {
        r = RegDeleteValueW(k, APP_NAME);
        if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
    }
    RegCloseKey(k);
    RegDeleteKeyValueW(HKEY_CURRENT_USER, APPROVED_KEY, APP_NAME);
    return r == ERROR_SUCCESS;
}

static BOOL TaskbarIsLight(void)
{
    DWORD v = 0, cb = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, NULL, &v, &cb) != ERROR_SUCCESS)
        return FALSE;
    return v != 0;
}

static HICON MakeTrayIcon(void)
{
    int s = GetSystemMetrics(SM_CXSMICON);
    if (s < 16) s = 16;
    if (s > 256) s = 256;
    BOOL light = TaskbarIsLight();

    BITMAPV5HEADER bi = {0};
    bi.bV5Size = sizeof bi; bi.bV5Width = s; bi.bV5Height = -s; bi.bV5Planes = 1;
    bi.bV5BitCount = 32; bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;

    HDC screen = GetDC(NULL);
    DWORD *px = NULL;
    HBITMAP color = CreateDIBSection(screen, (BITMAPINFO *)&bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    ReleaseDC(NULL, screen);
    if (!color) return LoadIconW(NULL, IDI_APPLICATION);
    /* Empty AND mask: the alpha channel decides transparency. */
    static BYTE zeros[((256 + 15) / 16) * 2 * 256];
    HBITMAP mask = CreateBitmap(s, s, 1, 1, zeros);

    DWORD fg = light ? 0xFF202020 : 0xFFF0F0F0;
    double u = s / 16.0;
    for (int y = 0; y < s; y++) {
        for (int x = 0; x < s; x++) {
            double fx = (x + 0.5) / u, fy = (y + 0.5) / u;
            BOOL on = FALSE;
            BOOL inOuter = fx >= 1 && fx <= 15 && fy >= 2 && fy <= 11.5;
            BOOL inInner = fx >= 2.3 && fx <= 13.7 && fy >= 3.3 && fy <= 10.2;
            if (inOuter && !inInner) on = TRUE;
            if (fx >= 7 && fx <= 9 && fy > 11.5 && fy <= 13.2) on = TRUE;
            if (fx >= 4.5 && fx <= 11.5 && fy > 13.2 && fy <= 14.5) on = TRUE;
            double dx = fx - 8, dy = fy - 6.75, dx2 = fx - 9.4, dy2 = fy - 5.7;
            if (dx * dx + dy * dy <= 2.6 * 2.6 && dx2 * dx2 + dy2 * dy2 > 2.3 * 2.3) on = TRUE;
            px[y * s + x] = on ? fg : 0;
        }
    }

    ICONINFO ii = {0};
    ii.fIcon = TRUE; ii.hbmColor = color; ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon ? icon : LoadIconW(NULL, IDI_APPLICATION);
}

static void FillTip(NOTIFYICONDATAW *nid)
{
    wchar_t keys[96] = L"";
    for (int i = 0; i < HOTKEY_COUNT; i++) {
        if (!g_hkActive[i]) continue;
        if (keys[0]) wcsncat(keys, L", ", 95 - wcslen(keys));
        wcsncat(keys, g_cfg.hk[i].text, 95 - wcslen(keys));
    }
    if (keys[0]) _snwprintf(nid->szTip, ARRAYSIZE(nid->szTip), L"Monitor Sleep (%ls)", keys);
    else         _snwprintf(nid->szTip, ARRAYSIZE(nid->szTip), L"Monitor Sleep (no hotkey)");
    nid->szTip[ARRAYSIZE(nid->szTip) - 1] = 0;
}

static struct { BOOL set; DWORD flags; wchar_t title[64]; wchar_t text[256]; } g_pendingBalloon;

/* At logon Explorer may be too busy and NIM_ADD times out with no
 * TaskbarCreated to follow, so failures are retried on a timer. */
static BOOL TrayAdd(void)
{
    NOTIFYICONDATAW nid = {0};
    nid.cbSize = sizeof nid; nid.hWnd = g_main; nid.uID = TRAY_UID;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = g_icon;
    FillTip(&nid);
    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &nid) || Shell_NotifyIconW(NIM_MODIFY, &nid);
    return g_trayAdded;
}

static void TrayShowPendingBalloon(void);

static void EnsureTray(void)
{
    if (TrayAdd()) {
        KillTimer(g_main, TIMER_TRAY);
        TrayShowPendingBalloon();
    } else {
        g_trayRetries = 0;
        SetTimer(g_main, TIMER_TRAY, 2000, NULL);
    }
}

static void TrayUpdate(void)
{
    NOTIFYICONDATAW nid = {0};
    nid.cbSize = sizeof nid; nid.hWnd = g_main; nid.uID = TRAY_UID;
    nid.uFlags = NIF_ICON | NIF_TIP;
    nid.hIcon = g_icon;
    FillTip(&nid);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void TrayRemove(void)
{
    NOTIFYICONDATAW nid = {0};
    nid.cbSize = sizeof nid; nid.hWnd = g_main; nid.uID = TRAY_UID;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

static void TrayBalloon(const wchar_t *text, DWORD flags)
{
    const wchar_t *title = L"Monitor Sleep";
    if (g_trayAdded) {
        NOTIFYICONDATAW nid = {0};
        nid.cbSize = sizeof nid; nid.hWnd = g_main; nid.uID = TRAY_UID;
        nid.uFlags = NIF_INFO;
        nid.dwInfoFlags = flags;
        wcsncpy(nid.szInfoTitle, title, ARRAYSIZE(nid.szInfoTitle) - 1);
        wcsncpy(nid.szInfo, text, ARRAYSIZE(nid.szInfo) - 1);
        if (Shell_NotifyIconW(NIM_MODIFY, &nid)) return;
        g_trayAdded = FALSE;
    }
    g_pendingBalloon.set = TRUE;
    g_pendingBalloon.flags = flags;
    wcsncpy(g_pendingBalloon.title, title, 63); g_pendingBalloon.title[63] = 0;
    wcsncpy(g_pendingBalloon.text, text, 255);  g_pendingBalloon.text[255] = 0;
    g_trayRetries = 0;
    SetTimer(g_main, TIMER_TRAY, 2000, NULL);
}

static void TrayShowPendingBalloon(void)
{
    if (!g_pendingBalloon.set || !g_trayAdded) return;
    g_pendingBalloon.set = FALSE;
    TrayBalloon(g_pendingBalloon.text, g_pendingBalloon.flags);
}

static void ApplyHotkeys(BOOL announce)
{
    KillTimer(g_main, TIMER_HOTKEY);
    for (int i = 0; i < HOTKEY_COUNT; i++) {
        if (g_hkRegistered[i]) UnregisterHotKey(g_main, HOTKEY_ID + i);
        g_hkRegistered[i] = g_hkActive[i] = FALSE;
    }

    wchar_t msg[256];
    for (int i = 0; i < HOTKEY_COUNT; i++) {
        HotkeyCfg *h = &g_cfg.hk[i];
        if (!h->text[0] || IsDuplicateHotkey(i)) continue;
        if (!h->valid) {
            if (announce) {
                _snwprintf(msg, 256, L"\"%ls\" is not a valid hotkey. Fix %ls in the settings file, then choose \"Reload settings\".",
                           h->text, HOTKEY_KEYS[i]);
                msg[255] = 0;
                TrayBalloon(msg, NIIF_WARNING);
            }
            continue;
        }
        if (IsWinL(h)) {
            if (announce && !g_cfg.offOnLock)
                TrayBalloon(L"Win+L cannot be a hotkey because Windows uses it to lock the computer. "
                            L"To turn off the monitors when you press it, turn on \"Turn off monitors when locked\" "
                            L"in the tray menu.", NIIF_INFO);
            continue;
        }
        g_hkRegistered[i] = g_hkActive[i] = RegisterHotKey(g_main, HOTKEY_ID + i, h->mods | MOD_NOREPEAT, h->vk);
        if (!g_hkRegistered[i]) {
            SetTimer(g_main, TIMER_HOTKEY, 5000, NULL);
            if (announce) {
                _snwprintf(msg, 256,
                           L"%ls is in use by another program. Monitor Sleep will start using it once it is free. "
                           L"Until then, use the tray menu or change %ls in the settings file.",
                           h->text, HOTKEY_KEYS[i]);
                msg[255] = 0;
                TrayBalloon(msg, NIIF_WARNING);
            }
        }
    }
}

static void RetryHotkeys(void)
{
    BOOL pending = FALSE;
    for (int i = 0; i < HOTKEY_COUNT; i++) {
        HotkeyCfg *h = &g_cfg.hk[i];
        if (g_hkActive[i] || !h->valid || !h->text[0] || IsWinL(h) || IsDuplicateHotkey(i)) continue;
        if (RegisterHotKey(g_main, HOTKEY_ID + i, h->mods | MOD_NOREPEAT, h->vk)) {
            g_hkRegistered[i] = g_hkActive[i] = TRUE;
            if (g_trayAdded) TrayUpdate();
            wchar_t msg[128];
            _snwprintf(msg, 128, L"Hotkey %ls is now active.", h->text);
            msg[127] = 0;
            TrayBalloon(msg, NIIF_INFO);
        } else {
            pending = TRUE;
        }
    }
    if (!pending) KillTimer(g_main, TIMER_HOTKEY);
}

static void ShowMenu(HWND hwnd)
{
    HMENU m = CreatePopupMenu();
    wchar_t offText[96] = L"Turn off monitors";
    for (int i = 0; i < HOTKEY_COUNT; i++) {
        if (g_hkRegistered[i]) {
            _snwprintf(offText, 96, L"Turn off monitors\t%ls", g_cfg.hk[i].text);
            offText[95] = 0;
            break;
        }
    }
    AppendMenuW(m, MF_STRING, IDM_OFF, offText);
    SetMenuDefaultItem(m, IDM_OFF, FALSE);
    AppendMenuW(m, MF_STRING | (g_cfg.lockOnSleep ? MF_CHECKED : 0), IDM_LOCK, L"Also lock the computer");
    AppendMenuW(m, MF_STRING | (g_cfg.offOnLock ? MF_CHECKED : 0), IDM_OFFONLOCK, L"Turn off monitors when locked");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (StartupEnabled() ? MF_CHECKED : 0), IDM_STARTUP, L"Run at startup");
    AppendMenuW(m, MF_STRING, IDM_EDIT, L"Edit settings...");
    AppendMenuW(m, MF_STRING, IDM_RELOAD, L"Reload settings");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"Exit");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenuEx(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_HOTKEY:
        if (wp >= HOTKEY_ID && wp < HOTKEY_ID + HOTKEY_COUNT && HotkeyShouldTurnOff()) RequestFromUser();
        return 0;

    case WM_WTSSESSION_CHANGE:
        if (wp == WTS_SESSION_LOCK && g_cfg.offOnLock) RequestMonitorsOff(LOCK_ALREADY);
        return 0;

    case WM_POWERBROADCAST:
        if (wp == PBT_POWERSETTINGCHANGE && lp) {
            POWERBROADCAST_SETTING *s = (POWERBROADCAST_SETTING *)lp;
            if (IsEqualGUID(&s->PowerSetting, &GUID_DISPLAY_STATE) && s->DataLength >= sizeof(DWORD)) {
                DWORD st = *(DWORD *)s->Data;
                if (st == 1 && g_displayState == 0) g_displayOnSince = GetTickCount64();
                g_displayState = st;
            }
        }
        return TRUE;

    case WM_TIMER:
        if (wp == TIMER_TRAY) {
            if (TrayAdd()) {
                KillTimer(hwnd, TIMER_TRAY);
                TrayShowPendingBalloon();
            } else if (++g_trayRetries >= TRAY_RETRY_MAX) {
                KillTimer(hwnd, TIMER_TRAY);
            }
        } else if (wp == TIMER_HOTKEY) {
            RetryHotkeys();
        }
        return 0;

    case WM_TRAY:
        switch (LOWORD(lp)) {
        case WM_LBUTTONDBLCLK: RequestFromUser(); break;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:   ShowMenu(hwnd); break;
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_OFF:     RequestFromUser(); break;
        case IDM_LOCK:
            g_cfg.lockOnSleep = !g_cfg.lockOnSleep;
            if (!SaveFlag(L"LockOnSleep", g_cfg.lockOnSleep))
                TrayBalloon(L"Could not save this setting to the settings file. It applies until Monitor Sleep exits.", NIIF_WARNING);
            break;
        case IDM_OFFONLOCK:
            g_cfg.offOnLock = !g_cfg.offOnLock;
            if (!SaveFlag(L"OffOnLock", g_cfg.offOnLock))
                TrayBalloon(L"Could not save this setting to the settings file. It applies until Monitor Sleep exits.", NIIF_WARNING);
            break;
        case IDM_STARTUP:
            if (!SetStartup(!StartupEnabled()))
                TrayBalloon(L"Could not change the startup setting in the registry.", NIIF_WARNING);
            break;
        case IDM_EDIT: {
            EnsureIniFile();
            wchar_t quoted[MAX_PATH + 2];
            _snwprintf(quoted, MAX_PATH + 2, L"\"%ls\"", g_iniPath);
            quoted[MAX_PATH + 1] = 0;
            ShellExecuteW(NULL, L"open", L"notepad.exe", quoted, NULL, SW_SHOWNORMAL);
            break;
        }
        case IDM_RELOAD: {
            LoadConfig(&g_cfg);
            ApplyHotkeys(TRUE);
            TrayUpdate();
            BOOL any = FALSE;
            for (int i = 0; i < HOTKEY_COUNT; i++) any |= g_hkActive[i];
            TrayBalloon(any ? L"Settings reloaded." : L"Settings reloaded. No hotkey is active.", NIIF_INFO);
            break;
        }
        case IDM_EXIT:    DestroyWindow(hwnd); break;
        }
        return 0;

    case WM_REMOTE_HELLO:
        if (!g_trayAdded) EnsureTray();
        TrayBalloon(L"Already running in the notification area.", NIIF_INFO);
        return 0;

    case WM_SETTINGCHANGE:
        if (lp && lstrcmpiW((LPCWSTR)lp, L"ImmersiveColorSet") == 0) {
            HICON old = g_icon;
            g_icon = MakeTrayIcon();
            TrayUpdate();
            if (old) DestroyIcon(old);
        }
        break;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_TRAY);
        KillTimer(hwnd, TIMER_HOTKEY);
        for (int i = 0; i < HOTKEY_COUNT; i++)
            if (g_hkRegistered[i]) UnregisterHotKey(hwnd, HOTKEY_ID + i);
        WTSUnRegisterSessionNotification(hwnd);
        if (g_powerNotify) UnregisterPowerSettingNotification(g_powerNotify);
        TrayRemove();
        PostQuitMessage(0);
        return 0;

    default:
        if (msg == g_msgTaskbarCreated && g_msgTaskbarCreated) {
            g_trayAdded = FALSE;
            EnsureTray();
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void RegisterClasses(void)
{
    WNDCLASSW wc = {0};
    wc.hInstance = g_inst;
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = OFF_CLASS;
    RegisterClassW(&wc);

    wc.lpfnWndProc = MainWndProc;
    wc.lpszClassName = MAIN_CLASS;
    RegisterClassW(&wc);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmdLine, int show)
{
    (void)prev; (void)cmdLine; (void)show;
    g_inst = inst;
    RegisterClasses();

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const wchar_t *configPath = NULL;
    BOOL offMode = FALSE;
    for (int i = 1; argv && i < argc; i++) {
        if (!_wcsicmp(argv[i], L"--config") && i + 1 < argc) configPath = argv[++i];
        else if (!_wcsicmp(argv[i], L"--off") || !_wcsicmp(argv[i], L"/off")) offMode = TRUE;
    }
    SetIniPath(configPath);
    EnsureIniFile();
    LoadConfig(&g_cfg);

    if (offMode) {
        DWORD delay = g_cfg.delayMs;
        BOOL lock = g_cfg.lockOnSleep;
        for (int i = 1; i < argc; i++) {
            if (!_wcsicmp(argv[i], L"--config")) i++;
            else if (!_wcsicmp(argv[i], L"--lock") || !_wcsicmp(argv[i], L"/lock"))         lock = TRUE;
            else if (!_wcsicmp(argv[i], L"--no-lock") || !_wcsicmp(argv[i], L"/nolock")) lock = FALSE;
            else if (argv[i][0] >= L'0' && argv[i][0] <= L'9') {
                int d = _wtoi(argv[i]);
                delay = d > MAX_DELAY ? MAX_DELAY : (DWORD)d;
            }
        }
        LocalFree(argv);
        return SleepSequence(delay, lock ? LOCK_NOW : LOCK_NONE) ? 0 : 1;
    }
    if (argv) LocalFree(argv);

    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\MonitorSleep.SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(MAIN_CLASS, NULL);
        if (other) PostMessageW(other, WM_REMOTE_HELLO, 0, 0);
        CloseHandle(mutex);
        return 0;
    }

    g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    /* Top-level, not message-only: TaskbarCreated is only broadcast to top-level windows. */
    g_main = CreateWindowExW(WS_EX_TOOLWINDOW, MAIN_CLASS, APP_NAME, WS_POPUP,
                             0, 0, 0, 0, NULL, NULL, inst, NULL);
    if (!g_main) return 1;
    ChangeWindowMessageFilterEx(g_main, g_msgTaskbarCreated, MSGFLT_ALLOW, NULL);

    g_powerNotify = RegisterPowerSettingNotification(g_main, &GUID_DISPLAY_STATE,
                                                     DEVICE_NOTIFY_WINDOW_HANDLE);
    WTSRegisterSessionNotification(g_main, NOTIFY_FOR_THIS_SESSION);

    g_icon = MakeTrayIcon();
    EnsureTray();
    ApplyHotkeys(TRUE);
    TrayUpdate();

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (g_icon) DestroyIcon(g_icon);
    if (mutex) CloseHandle(mutex);
    return (int)m.wParam;
}
