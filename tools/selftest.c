/*
 * selftest.c - end-to-end test of monitor-sleep.exe.
 *
 *   selftest.exe <path\to\monitor-sleep.exe> [cycles]
 *
 * 1. CLI:    runs "monitor-sleep.exe --off 0", checks it exits quickly and the
 *            display goes OFF, wakes it with a synthetic mouse move.
 * 2. Hotkey: starts the tray instance, presses Ctrl+Shift+M via SendInput
 *            (keys held ~300 ms, like a human), checks the display goes OFF
 *            only after the keys are released, wakes it, then checks the tray
 *            window still answers messages (not hung). Repeats [cycles] times.
 *
 * Display state comes from GUID_CONSOLE_DISPLAY_STATE notifications.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>

static const GUID GUID_DISPLAY_STATE =
    {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};

static LARGE_INTEGER g_freq, g_t0;
static volatile LONG g_state = -1;      /* 0 off, 1 on, 2 dimmed */
static volatile LONG g_offCount;
static double g_lastOffAt = -1;
static int g_fail;

static double now_ms(void) {
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_t0.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_POWERBROADCAST && w == PBT_POWERSETTINGCHANGE) {
        POWERBROADCAST_SETTING *s = (POWERBROADCAST_SETTING *)l;
        if (IsEqualGUID(&s->PowerSetting, &GUID_DISPLAY_STATE)) {
            DWORD st = *(DWORD *)s->Data;
            if (st == 0 && g_state != 0) { g_offCount++; g_lastOffAt = now_ms(); }
            g_state = (LONG)st;
            printf("    [%8.1f ms] display %s\n", now_ms(), st == 0 ? "OFF" : st == 1 ? "ON" : "DIMMED");
            fflush(stdout);
        }
        return TRUE;
    }
    return DefWindowProcW(h, m, w, l);
}

/* pump messages for up to ms, stop early when pred() is true */
static BOOL pump_until(double ms, BOOL (*pred)(void)) {
    double end = now_ms() + ms;
    MSG msg;
    while (now_ms() < end) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (pred && pred()) return TRUE;
        MsgWaitForMultipleObjects(0, NULL, FALSE, 20, QS_ALLINPUT);
    }
    return pred ? pred() : TRUE;
}
static BOOL is_off(void) { return g_state == 0; }
static BOOL is_on(void)  { return g_state == 1; }

static void wake(void) {
    INPUT in[2] = {0};
    in[0].type = INPUT_MOUSE; in[0].mi.dx = 1;  in[0].mi.dwFlags = MOUSEEVENTF_MOVE;
    in[1].type = INPUT_MOUSE; in[1].mi.dx = -1; in[1].mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(2, in, sizeof(INPUT));
}

static void key(WORD vk, BOOL up) {
    INPUT in = {0};
    in.type = INPUT_KEYBOARD; in.ki.wVk = vk; in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    SendInput(1, &in, sizeof in);
}

static void check(BOOL ok, const char *what) {
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) g_fail++;
}

static void wake_and_wait(void) {
    pump_until(2500, NULL);              /* stay off for a bit */
    wake();
    BOOL on = pump_until(5000, is_on);
    check(on, "display back ON after input");
    pump_until(2500, NULL);              /* settle (longer than the app's 2 s wake guard) */
}

static void press_hotkey(void) {
    key(VK_CONTROL, 0); key(VK_SHIFT, 0); key('M', 0);
    pump_until(300, NULL);               /* human-like hold */
    key('M', 1); key(VK_SHIFT, 1); key(VK_CONTROL, 1);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: selftest <monitor-sleep.exe> [cycles]\n"); return 2; }
    int cycles = argc >= 3 ? atoi(argv[2]) : 3;
    QueryPerformanceFrequency(&g_freq); QueryPerformanceCounter(&g_t0);

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = WndProc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = L"SelfTestMon";
    RegisterClassW(&wc);
    HWND mon = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
    RegisterPowerSettingNotification(mon, &GUID_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);
    pump_until(500, NULL);
    check(g_state == 1, "display initially ON");

    /* ---------------- 1. CLI ---------------- */
    printf("== CLI: --off 0\n");
    {
        char cmd[1024];
        snprintf(cmd, sizeof cmd, "\"%s\" --off 0", argv[1]);
        STARTUPINFOA si; ZeroMemory(&si, sizeof si); si.cb = sizeof si; PROCESS_INFORMATION pi;
        double t1 = now_ms();
        BOOL started = CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
        check(started, "process started");
        if (started) {
            DWORD w;
            while ((w = MsgWaitForMultipleObjects(1, &pi.hProcess, FALSE, 10000, QS_ALLINPUT)) == WAIT_OBJECT_0 + 1)
                pump_until(1, NULL);
            DWORD code = 99; GetExitCodeProcess(pi.hProcess, &code);
            printf("    exited after %.1f ms, code %lu\n", now_ms() - t1, code);
            check(w == WAIT_OBJECT_0 && code == 0, "--off exits by itself with code 0");
            if (w != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            check(pump_until(3000, is_off), "display turned OFF");
            wake_and_wait();
        }
    }

    /* ---------------- 2. tray + hotkey ---------------- */
    printf("== Tray instance + Ctrl+Shift+M, %d cycles\n", cycles);
    HWND tray = FindWindowW(L"MonitorSleep.Main", NULL);
    PROCESS_INFORMATION tpi = {0};
    if (!tray) {
        STARTUPINFOA si; ZeroMemory(&si, sizeof si); si.cb = sizeof si;
        CreateProcessA(argv[1], NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &tpi);
        for (int i = 0; i < 50 && !(tray = FindWindowW(L"MonitorSleep.Main", NULL)); i++) pump_until(100, NULL);
    }
    check(tray != NULL, "tray instance running");
    if (tray) {
        for (int c = 1; c <= cycles; c++) {
            printf("  -- cycle %d\n", c);
            LONG before = g_offCount;
            key(VK_CONTROL, 0); key(VK_SHIFT, 0); key('M', 0);
            pump_until(300, NULL);               /* human-like hold */
            double releaseAt = now_ms();
            key('M', 1); key(VK_SHIFT, 1); key(VK_CONTROL, 1);
            BOOL off = pump_until(4000, is_off);
            check(off, "display turned OFF via hotkey");
            if (off) check(g_lastOffAt >= releaseAt, "switched off only after keys were released");
            pump_until(1000, NULL);
            check(g_state == 0 && g_offCount == before + 1, "stayed OFF (key-up did not wake it)");
            wake_and_wait();

            DWORD_PTR r;
            double t = now_ms();
            BOOL alive = SendMessageTimeoutW(tray, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 1000, &r) != 0;
            printf("    tray replied in %.1f ms\n", now_ms() - t);
            check(alive && !IsHungAppWindow(tray), "tray window responsive after wake");
        }

        /* Waking with the hotkey itself must not switch the display straight off again. */
        printf("  -- wake with the hotkey\n");
        press_hotkey();
        if (pump_until(4000, is_off)) {
            pump_until(2500, NULL);
            LONG before = g_offCount;
            press_hotkey();
            check(pump_until(5000, is_on), "hotkey press woke the display");
            pump_until(3000, NULL);
            check(g_state == 1 && g_offCount == before, "display stayed ON (wake press not taken as 'off')");
            pump_until(2500, NULL);
        } else {
            check(FALSE, "display turned OFF via hotkey (setup for wake test)");
        }
    }
    if (tpi.hProcess) {   /* we started it: close it again */
        PostMessageW(tray, WM_COMMAND, 104 /* IDM_EXIT */, 0);
        BOOL exited = WaitForSingleObject(tpi.hProcess, 3000) == WAIT_OBJECT_0;
        check(exited, "tray instance exits cleanly via Exit");
        if (!exited) TerminateProcess(tpi.hProcess, 1);
        CloseHandle(tpi.hProcess); CloseHandle(tpi.hThread);
    }

    printf("== %s (%d failure%s)\n", g_fail ? "FAILED" : "ALL PASSED", g_fail, g_fail == 1 ? "" : "s");
    return g_fail ? 1 : 0;
}
