/*
 * probe.c - measures how each "turn the monitor off" technique behaves.
 *
 *   probe.exe <method>
 *     self-hidden   DefWindowProc on a hidden top-level window owned by a worker thread
 *     self-msgonly  DefWindowProc on a message-only (HWND_MESSAGE) window
 *     bcast-send    SendMessage(HWND_BROADCAST, ...)   <- the common approach that hangs
 *
 * Logs (stdout) display-state transitions from GUID_CONSOLE_DISPLAY_STATE and
 * how long the power-off call blocked. Wakes the display itself with a
 * synthetic mouse move after WAKE_AFTER_MS.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define WAKE_AFTER_MS 3000

static const GUID GUID_DISPLAY_STATE =
    {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};

static LARGE_INTEGER g_freq, g_t0;
static const char *g_method;

static double now_ms(void) {
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_t0.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
}

static LRESULT CALLBACK MonWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_POWERBROADCAST && w == PBT_POWERSETTINGCHANGE) {
        POWERBROADCAST_SETTING *s = (POWERBROADCAST_SETTING *)l;
        if (IsEqualGUID(&s->PowerSetting, &GUID_DISPLAY_STATE)) {
            DWORD st = *(DWORD *)s->Data;
            printf("[%8.1f ms] display state = %lu (%s)\n", now_ms(), st,
                   st == 0 ? "OFF" : st == 1 ? "ON" : "DIMMED");
            fflush(stdout);
        }
        return TRUE;
    }
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK OffWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI OffThread(LPVOID p) {
    (void)p;
    Sleep(800);
    double t1 = now_ms();
    printf("[%8.1f ms] power-off call begins (%s)\n", t1, g_method); fflush(stdout);
    if (strcmp(g_method, "bcast-send") == 0) {
        SendMessageW(HWND_BROADCAST, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
    } else {
        HWND parent = strcmp(g_method, "self-msgonly") == 0 ? HWND_MESSAGE : NULL;
        HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, L"ProbeOff", L"", WS_POPUP,
                                 0, 0, 0, 0, parent, NULL, GetModuleHandleW(NULL), NULL);
        DefWindowProcW(h, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
        DestroyWindow(h);
    }
    double t2 = now_ms();
    printf("[%8.1f ms] power-off call returned after %.1f ms\n", t2, t2 - t1); fflush(stdout);
    return 0;
}

static DWORD WINAPI WakeThread(LPVOID p) {
    (void)p;
    Sleep(800 + WAKE_AFTER_MS);
    printf("[%8.1f ms] injecting mouse move to wake\n", now_ms()); fflush(stdout);
    INPUT in[2] = {0};
    in[0].type = INPUT_MOUSE; in[0].mi.dx = 1;  in[0].mi.dwFlags = MOUSEEVENTF_MOVE;
    in[1].type = INPUT_MOUSE; in[1].mi.dx = -1; in[1].mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(2, in, sizeof(INPUT));
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: probe self-hidden|self-msgonly|bcast-send\n"); return 2; }
    g_method = argv[1];
    QueryPerformanceFrequency(&g_freq); QueryPerformanceCounter(&g_t0);
    HINSTANCE hi = GetModuleHandleW(NULL);

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = MonWndProc; wc.hInstance = hi; wc.lpszClassName = L"ProbeMon";
    RegisterClassW(&wc);
    wc.lpfnWndProc = OffWndProc; wc.lpszClassName = L"ProbeOff";
    RegisterClassW(&wc);

    HWND mon = CreateWindowExW(0, L"ProbeMon", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, hi, NULL);
    RegisterPowerSettingNotification(mon, &GUID_DISPLAY_STATE, DEVICE_NOTIFY_WINDOW_HANDLE);

    CloseHandle(CreateThread(NULL, 0, OffThread, NULL, 0, NULL));
    CloseHandle(CreateThread(NULL, 0, WakeThread, NULL, 0, NULL));

    /* pump for ~10 s, report whether this (UI) thread ever stalled */
    double last = now_ms(), worst = 0;
    MSG msg;
    while (now_ms() < 800 + WAKE_AFTER_MS + 5000) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        double t = now_ms(); if (t - last > worst) worst = t - last; last = t;
    }
    printf("[%8.1f ms] done. worst UI-thread stall = %.1f ms\n", now_ms(), worst);
    return 0;
}
