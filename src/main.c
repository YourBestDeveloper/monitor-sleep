/*
 * MonitorSleep - turn the monitors off (and only the monitors) without hanging.
 *
 * Why the common approach freezes:
 *   SendMessage(HWND_BROADCAST, WM_SYSCOMMAND, SC_MONITORPOWER, 2) waits until
 *   *every* top-level window in the session has replied; a single hung or
 *   suspended window anywhere (very common: suspended UWP apps, stuck helper
 *   processes) means the call never returns. Done on a UI thread, the program
 *   shows "Not Responding" after the display wakes.
 *
 * What this program does instead:
 *   - the request goes to DefWindowProc of a message-only window we own,
 *     called directly: no other process is involved, nothing can block it;
 *   - it runs on a short-lived worker thread, so the tray/hotkey thread keeps
 *     pumping messages no matter what;
 *   - before switching off it waits until every key and mouse button is
 *     released, so the hotkey's own key-up does not wake the display again.
 *
 * Usage:
 *   monitor-sleep.exe              tray icon + global hotkey (default Ctrl+Shift+M)
 *   monitor-sleep.exe --off [ms]   turn the monitors off once and exit
 *
 * Settings: %APPDATA%\MonitorSleep\monitor-sleep.ini
 */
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
#include <wchar.h>

#define APP_NAME        L"MonitorSleep"
#define MAIN_CLASS      L"MonitorSleep.Main"
#define OFF_CLASS       L"MonitorSleep.Off"
#define RUN_KEY         L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

#define WM_TRAY         (WM_APP + 1)
#define WM_REMOTE_HELLO (WM_APP + 2)   /* a second instance was started */
#define HOTKEY_ID       1
#define TRAY_UID        1

#define IDM_OFF         100
#define IDM_STARTUP     101
#define IDM_EDIT        102
#define IDM_RELOAD      103
#define IDM_EXIT        104

#define DEFAULT_HOTKEY  L"Ctrl+Shift+M"
#define DEFAULT_DELAY   500
#define MAX_DELAY       60000
#define RELEASE_WAIT_MAX 5000          /* ms to wait for keys/buttons to be let go */
#define WORKER_MARGIN   10000          /* extra time a worker may take before it is considered stuck */
#define WAKE_GUARD_MS   2000           /* ignore the hotkey this long after the display came on */

#define TIMER_TRAY      1              /* retry adding the tray icon */
#define TIMER_HOTKEY    2              /* retry registering a hotkey another program holds */
#define TRAY_RETRY_MAX  30
#define APPROVED_KEY    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"

static const GUID GUID_DISPLAY_STATE =   /* GUID_CONSOLE_DISPLAY_STATE */
    {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};

typedef struct {
    UINT    mods;
    UINT    vk;
    BOOL    hotkeyValid;
    wchar_t hotkeyText[64];
    DWORD   delayMs;
} Config;

static HINSTANCE g_inst;
static HWND      g_main;
static UINT      g_msgTaskbarCreated;
static HICON     g_icon;
static BOOL      g_hotkeyRegistered;
static Config    g_cfg;
static wchar_t   g_iniPath[MAX_PATH];
static volatile LONG64 g_offDeadline;  /* tick by which the pending worker must be done, 0 = idle */
static BOOL      g_trayAdded;
static int       g_trayRetries;
static HPOWERNOTIFY g_powerNotify;
static DWORD     g_displayState = 1;   /* 0 off, 1 on, 2 dimmed */
static ULONGLONG g_displayOnSince;     /* tick when the display last came on */

/* ------------------------------------------------------------------------- */
/* Turning the monitors off                                                  */
/* ------------------------------------------------------------------------- */

static BOOL AnyInputHeld(void)
{
    for (int vk = 1; vk < 256; vk++) {
        if (vk == VK_PACKET) continue;
        if (GetAsyncKeyState(vk) & 0x8000) return TRUE;
    }
    return FALSE;
}

/* Wait (bounded) until no key or mouse button is down. A key-up that arrives
 * after the display was switched off counts as input and wakes it again. */
static void WaitForInputRelease(void)
{
    ULONGLONG until = GetTickCount64() + RELEASE_WAIT_MAX;
    while (AnyInputHeld() && GetTickCount64() < until) Sleep(20);
}

/* The actual power-off. Runs on the calling thread and touches no window that
 * belongs to anyone else: DefWindowProc on our own message-only window hands
 * SC_MONITORPOWER to the system. Returns in ~0.3 s (measured). */
static BOOL MonitorsOff(void)
{
    HWND h = CreateWindowExW(0, OFF_CLASS, L"", 0, 0, 0, 0, 0,
                             HWND_MESSAGE, NULL, g_inst, NULL);
    if (!h) return FALSE;
    DefWindowProcW(h, WM_SYSCOMMAND, SC_MONITORPOWER, 2 /* off */);
    DestroyWindow(h);
    return TRUE;
}

typedef struct { LONG64 deadline; DWORD delayMs; } OffJob;

static DWORD WINAPI OffWorker(LPVOID param)
{
    OffJob job = *(OffJob *)param;
    HeapFree(GetProcessHeap(), 0, param);

    WaitForInputRelease();
    if (job.delayMs) Sleep(job.delayMs);
    MonitorsOff();

    /* Mark idle only if no newer request has taken over meanwhile. */
    InterlockedCompareExchange64(&g_offDeadline, 0, job.deadline);
    return 0;
}

/* Called on the UI thread only; never blocks. While a request is pending
 * (waiting for key release + DelayMs) further requests are ignored, so the
 * display is never switched off twice. Only a worker that overran its whole
 * legitimate lifetime by WORKER_MARGIN is treated as stuck and replaced. */
static void RequestMonitorsOff(void)
{
    LONG64 now = (LONG64)GetTickCount64();
    LONG64 pending = InterlockedCompareExchange64(&g_offDeadline, 0, 0);   /* atomic read */
    if (pending != 0 && now < pending) return;

    OffJob *job = HeapAlloc(GetProcessHeap(), 0, sizeof *job);
    if (!job) return;
    job->delayMs = g_cfg.delayMs;
    job->deadline = now + RELEASE_WAIT_MAX + job->delayMs + WORKER_MARGIN;
    InterlockedExchange64(&g_offDeadline, job->deadline);

    HANDLE t = CreateThread(NULL, 0, OffWorker, job, 0, NULL);
    if (t) {
        CloseHandle(t);
    } else {
        InterlockedCompareExchange64(&g_offDeadline, 0, job->deadline);
        HeapFree(GetProcessHeap(), 0, job);
    }
}

/* The hotkey is also what people press to get the picture back. That
 * keystroke wakes the display and arrives here as WM_HOTKEY; it must not
 * switch the display straight off again. */
static BOOL HotkeyShouldTurnOff(void)
{
    if (!g_powerNotify) return TRUE;                 /* no display-state info: always act */
    if (g_displayState == 0) return FALSE;           /* still off: this key press is waking it */
    if (g_displayState == 1 && GetTickCount64() - g_displayOnSince < WAKE_GUARD_MS) return FALSE;
    return TRUE;
}

/* ------------------------------------------------------------------------- */
/* Settings                                                                  */
/* ------------------------------------------------------------------------- */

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

/* "Ctrl+Shift+M", "Win+Alt+F12", "Pause" ... A trailing "+" key ("Ctrl++") is
 * not supported; use "Ctrl+=" on US layouts. */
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
            if (*vk) return FALSE;              /* two non-modifier keys */
            *vk = KeyFromName(tok);
            if (!*vk) return FALSE;
        }
        if (!plus) break;
        tok = plus + 1;
    }
    return *vk != 0;
}

static void EnsureIniPath(void)
{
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

    if (GetFileAttributesW(g_iniPath) == INVALID_FILE_ATTRIBUTES) {
        static const char defaults[] =
            "; MonitorSleep settings. After editing, choose \"Reload settings\" in the tray menu.\r\n"
            ";\r\n"
            "; Hotkey   modifiers Ctrl, Alt, Shift, Win joined with '+' and one key:\r\n"
            ";          A-Z, 0-9, F1-F24, Pause, ScrollLock, Insert, Home, End, PageUp,\r\n"
            ";          PageDown, Num0-Num9, Space, ...   Leave empty to disable.\r\n"
            "; DelayMs  extra wait after all keys/buttons are released (0-60000).\r\n"
            "[Settings]\r\n"
            "Hotkey=Ctrl+Shift+M\r\n"
            "DelayMs=500\r\n";
        HANDLE f = CreateFileW(g_iniPath, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD w;
            WriteFile(f, defaults, sizeof defaults - 1, &w, NULL);
            CloseHandle(f);
        }
    }
}

static void LoadConfig(Config *c)
{
    GetPrivateProfileStringW(L"Settings", L"Hotkey", DEFAULT_HOTKEY,
                             c->hotkeyText, 64, g_iniPath);
    Trim(c->hotkeyText);
    c->hotkeyValid = c->hotkeyText[0] && ParseHotkey(c->hotkeyText, &c->mods, &c->vk);
    /* GetPrivateProfileInt returns "-1" as 0xFFFFFFFF: treat negatives as default. */
    INT d = (INT)GetPrivateProfileIntW(L"Settings", L"DelayMs", DEFAULT_DELAY, g_iniPath);
    c->delayMs = d < 0 ? DEFAULT_DELAY : (d > MAX_DELAY ? MAX_DELAY : (DWORD)d);
}

/* ------------------------------------------------------------------------- */
/* Run at startup (HKCU\...\Run)                                             */
/* ------------------------------------------------------------------------- */

static void QuotedExePath(wchar_t *out, size_t cch)
{
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    _snwprintf(out, cch, L"\"%ls\"", exe);
    out[cch - 1] = 0;
}

/* Enabled = our Run value points at this exe AND Task Manager / Settings has
 * not disabled it (StartupApproved\Run: byte 0 bit 0 set means disabled;
 * a missing value means enabled). */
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
    /* Drop any "disabled" mark left by Task Manager so our choice wins. */
    RegDeleteKeyValueW(HKEY_CURRENT_USER, APPROVED_KEY, APP_NAME);
    return r == ERROR_SUCCESS;
}

/* ------------------------------------------------------------------------- */
/* Tray icon                                                                 */
/* ------------------------------------------------------------------------- */

static BOOL TaskbarIsLight(void)
{
    DWORD v = 0, cb = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, NULL, &v, &cb) != ERROR_SUCCESS)
        return FALSE;
    return v != 0;
}

/* Draw a small monitor glyph (with a crescent moon) at the tray icon size, in
 * a colour that contrasts with the current taskbar theme. */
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
    /* 1-bpp AND mask, all zero: the alpha channel decides transparency.
     * Rows are WORD aligned; s <= 256 keeps this on the stack comfortably. */
    static BYTE zeros[((256 + 15) / 16) * 2 * 256];
    HBITMAP mask = CreateBitmap(s, s, 1, 1, zeros);

    DWORD fg = light ? 0xFF202020 : 0xFFF0F0F0;
    double u = s / 16.0;
    for (int y = 0; y < s; y++) {
        for (int x = 0; x < s; x++) {
            double fx = (x + 0.5) / u, fy = (y + 0.5) / u;   /* 16x16 design grid */
            BOOL on = FALSE;
            /* screen bezel: 1..15 x 2..11, 1.3 units thick */
            BOOL inOuter = fx >= 1 && fx <= 15 && fy >= 2 && fy <= 11.5;
            BOOL inInner = fx >= 2.3 && fx <= 13.7 && fy >= 3.3 && fy <= 10.2;
            if (inOuter && !inInner) on = TRUE;
            /* stand */
            if (fx >= 7 && fx <= 9 && fy > 11.5 && fy <= 13.2) on = TRUE;
            if (fx >= 4.5 && fx <= 11.5 && fy > 13.2 && fy <= 14.5) on = TRUE;
            /* crescent moon inside the screen */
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
    if (g_hotkeyRegistered)
        _snwprintf(nid->szTip, ARRAYSIZE(nid->szTip), L"Monitor Sleep (%ls)", g_cfg.hotkeyText);
    else
        _snwprintf(nid->szTip, ARRAYSIZE(nid->szTip), L"Monitor Sleep (no hotkey)");
    nid->szTip[ARRAYSIZE(nid->szTip) - 1] = 0;
}

/* A balloon that could not be shown yet because the icon is not in the tray. */
static struct { BOOL set; DWORD flags; wchar_t title[64]; wchar_t text[256]; } g_pendingBalloon;

/* Shell_NotifyIcon talks to Explorer with a timeout; at logon (Run at startup)
 * Explorer is often too busy and NIM_ADD fails although the taskbar exists,
 * so no TaskbarCreated will follow. Retry on a timer instead of giving up. */
static BOOL TrayAdd(void)
{
    NOTIFYICONDATAW nid = {0};
    nid.cbSize = sizeof nid; nid.hWnd = g_main; nid.uID = TRAY_UID;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = g_icon;
    FillTip(&nid);
    /* NIM_MODIFY succeeds if a timed-out NIM_ADD was processed after all. */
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

static void TrayBalloon(const wchar_t *title, const wchar_t *text, DWORD flags)
{
    if (g_trayAdded) {
        NOTIFYICONDATAW nid = {0};
        nid.cbSize = sizeof nid; nid.hWnd = g_main; nid.uID = TRAY_UID;
        nid.uFlags = NIF_INFO;
        nid.dwInfoFlags = flags;
        wcsncpy(nid.szInfoTitle, title, ARRAYSIZE(nid.szInfoTitle) - 1);
        wcsncpy(nid.szInfo, text, ARRAYSIZE(nid.szInfo) - 1);
        if (Shell_NotifyIconW(NIM_MODIFY, &nid)) return;
        g_trayAdded = FALSE;                     /* icon vanished: add it again */
    }
    g_pendingBalloon.set = TRUE;
    g_pendingBalloon.flags = flags;
    wcsncpy(g_pendingBalloon.title, title, 63); g_pendingBalloon.title[63] = 0;
    wcsncpy(g_pendingBalloon.text, text, 255);  g_pendingBalloon.text[255] = 0;
    /* Retry from the timer (not recursively): it re-adds the icon, then shows this. */
    g_trayRetries = 0;
    SetTimer(g_main, TIMER_TRAY, 2000, NULL);
}

static void TrayShowPendingBalloon(void)
{
    if (!g_pendingBalloon.set || !g_trayAdded) return;
    g_pendingBalloon.set = FALSE;
    TrayBalloon(g_pendingBalloon.title, g_pendingBalloon.text, g_pendingBalloon.flags);
}

/* ------------------------------------------------------------------------- */
/* Hotkey                                                                    */
/* ------------------------------------------------------------------------- */

static void ApplyHotkey(BOOL announceFailure)
{
    KillTimer(g_main, TIMER_HOTKEY);
    if (g_hotkeyRegistered) {
        UnregisterHotKey(g_main, HOTKEY_ID);
        g_hotkeyRegistered = FALSE;
    }
    if (!g_cfg.hotkeyText[0]) return;   /* disabled on purpose */

    wchar_t msg[256];
    if (!g_cfg.hotkeyValid) {
        _snwprintf(msg, 256, L"\"%ls\" is not a valid hotkey. Edit the settings file.", g_cfg.hotkeyText);
        msg[255] = 0;
        if (announceFailure) TrayBalloon(L"Monitor Sleep", msg, NIIF_WARNING);
        return;
    }
    g_hotkeyRegistered = RegisterHotKey(g_main, HOTKEY_ID, g_cfg.mods | MOD_NOREPEAT, g_cfg.vk);
    if (!g_hotkeyRegistered) {
        /* Another program holds it; take it over as soon as it is released. */
        SetTimer(g_main, TIMER_HOTKEY, 5000, NULL);
        if (announceFailure) {
            _snwprintf(msg, 256,
                       L"%ls is in use by another program. It will be taken over automatically "
                       L"once free; until then use the tray menu or change Hotkey in the settings file.",
                       g_cfg.hotkeyText);
            msg[255] = 0;
            TrayBalloon(L"Monitor Sleep", msg, NIIF_WARNING);
        }
    }
}

static void RetryHotkey(void)
{
    if (g_hotkeyRegistered || !g_cfg.hotkeyValid) { KillTimer(g_main, TIMER_HOTKEY); return; }
    if (RegisterHotKey(g_main, HOTKEY_ID, g_cfg.mods | MOD_NOREPEAT, g_cfg.vk)) {
        g_hotkeyRegistered = TRUE;
        KillTimer(g_main, TIMER_HOTKEY);
        if (g_trayAdded) TrayUpdate();          /* refresh tooltip */
        wchar_t msg[128];
        _snwprintf(msg, 128, L"Hotkey %ls is now active.", g_cfg.hotkeyText);
        msg[127] = 0;
        TrayBalloon(L"Monitor Sleep", msg, NIIF_INFO);
    }
}

/* ------------------------------------------------------------------------- */
/* Window procedure                                                          */
/* ------------------------------------------------------------------------- */

static void ShowMenu(HWND hwnd)
{
    HMENU m = CreatePopupMenu();
    wchar_t offText[96];
    if (g_hotkeyRegistered) _snwprintf(offText, 96, L"Turn off screen\t%ls", g_cfg.hotkeyText);
    else                    _snwprintf(offText, 96, L"Turn off screen");
    offText[95] = 0;
    AppendMenuW(m, MF_STRING, IDM_OFF, offText);
    SetMenuDefaultItem(m, IDM_OFF, FALSE);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (StartupEnabled() ? MF_CHECKED : 0), IDM_STARTUP, L"Run at startup");
    AppendMenuW(m, MF_STRING, IDM_EDIT, L"Edit settings...");
    AppendMenuW(m, MF_STRING, IDM_RELOAD, L"Reload settings");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"Exit");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);   /* required so the menu closes when clicking elsewhere */
    TrackPopupMenuEx(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, hwnd, NULL);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_HOTKEY:
        if (wp == HOTKEY_ID && HotkeyShouldTurnOff()) RequestMonitorsOff();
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
                KillTimer(hwnd, TIMER_TRAY);     /* TaskbarCreated or a 2nd launch will retry */
            }
        } else if (wp == TIMER_HOTKEY) {
            RetryHotkey();
        }
        return 0;

    case WM_TRAY:
        switch (LOWORD(lp)) {
        case WM_LBUTTONDBLCLK: RequestMonitorsOff(); break;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:   ShowMenu(hwnd); break;
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_OFF:     RequestMonitorsOff(); break;
        case IDM_STARTUP:
            if (!SetStartup(!StartupEnabled()))
                TrayBalloon(L"Monitor Sleep", L"Could not change the startup setting in the registry.", NIIF_WARNING);
            break;
        case IDM_EDIT: {
            wchar_t quoted[MAX_PATH + 2];
            _snwprintf(quoted, MAX_PATH + 2, L"\"%ls\"", g_iniPath);
            quoted[MAX_PATH + 1] = 0;
            ShellExecuteW(NULL, L"open", L"notepad.exe", quoted, NULL, SW_SHOWNORMAL);
            break;
        }
        case IDM_RELOAD:
            EnsureIniPath();
            LoadConfig(&g_cfg);
            ApplyHotkey(TRUE);
            TrayUpdate();
            if (g_hotkeyRegistered || !g_cfg.hotkeyText[0])
                TrayBalloon(L"Monitor Sleep", g_hotkeyRegistered ? L"Settings reloaded." : L"Settings reloaded (hotkey disabled).", NIIF_INFO);
            break;
        case IDM_EXIT:    DestroyWindow(hwnd); break;
        }
        return 0;

    case WM_REMOTE_HELLO:   /* launching again also brings a missing icon back */
        if (!g_trayAdded) EnsureTray();
        TrayBalloon(L"Monitor Sleep", L"Already running in the notification area.", NIIF_INFO);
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
        if (g_hotkeyRegistered) UnregisterHotKey(hwnd, HOTKEY_ID);
        if (g_powerNotify) UnregisterPowerSettingNotification(g_powerNotify);
        TrayRemove();
        PostQuitMessage(0);
        return 0;

    default:
        if (msg == g_msgTaskbarCreated && g_msgTaskbarCreated) {   /* Explorer restarted */
            g_trayAdded = FALSE;
            EnsureTray();
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ------------------------------------------------------------------------- */
/* Entry point                                                               */
/* ------------------------------------------------------------------------- */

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
    EnsureIniPath();
    LoadConfig(&g_cfg);

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 2 && (!_wcsicmp(argv[1], L"--off") || !_wcsicmp(argv[1], L"/off"))) {
        DWORD delay = g_cfg.delayMs;
        if (argc >= 3) {
            int d = _wtoi(argv[2]);
            delay = d < 0 ? 0 : (d > MAX_DELAY ? MAX_DELAY : (DWORD)d);
        }
        LocalFree(argv);
        WaitForInputRelease();          /* e.g. the Enter key / click that launched us */
        if (delay) Sleep(delay);
        return MonitorsOff() ? 0 : 1;
    }
    if (argv) LocalFree(argv);

    /* Single instance: tell the running copy and leave. */
    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\MonitorSleep.SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowW(MAIN_CLASS, NULL);
        if (other) PostMessageW(other, WM_REMOTE_HELLO, 0, 0);
        CloseHandle(mutex);
        return 0;
    }

    g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    /* Hidden top-level window (never shown): it must be top-level, not
     * message-only, to receive the TaskbarCreated broadcast. This thread
     * never blocks, so it always answers other programs' broadcasts. */
    g_main = CreateWindowExW(WS_EX_TOOLWINDOW, MAIN_CLASS, APP_NAME, WS_POPUP,
                             0, 0, 0, 0, NULL, NULL, inst, NULL);
    if (!g_main) return 1;
    /* Let Explorer's TaskbarCreated reach us even if we are elevated. */
    ChangeWindowMessageFilterEx(g_main, g_msgTaskbarCreated, MSGFLT_ALLOW, NULL);

    /* Track whether the display is on, so the hotkey press that wakes it is
     * not taken as a request to switch it off again. */
    g_powerNotify = RegisterPowerSettingNotification(g_main, &GUID_DISPLAY_STATE,
                                                     DEVICE_NOTIFY_WINDOW_HANDLE);

    g_icon = MakeTrayIcon();
    ApplyHotkey(FALSE);
    EnsureTray();
    if (g_cfg.hotkeyText[0] && !g_hotkeyRegistered) ApplyHotkey(TRUE);   /* announce the problem */

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (g_icon) DestroyIcon(g_icon);
    if (mutex) CloseHandle(mutex);
    return (int)m.wParam;
}
