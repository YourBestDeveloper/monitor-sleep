/* hungscan.c - list top-level windows that do not answer a sent message within
 * 1 s. Any one of these makes SendMessage(HWND_BROADCAST, ...) block. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <stdio.h>

static int g_total, g_slow;

static BOOL CALLBACK Each(HWND h, LPARAM l) {
    (void)l;
    g_total++;
    DWORD_PTR r; DWORD pid = 0;
    DWORD tid = GetWindowThreadProcessId(h, &pid);
    LRESULT ok = SendMessageTimeoutW(h, WM_NULL, 0, 0, SMTO_BLOCK, 1000, &r);
    BOOL hung = IsHungAppWindow(h);
    if (!ok || hung) {
        g_slow++;
        wchar_t cls[128] = L"", title[128] = L"", exe[MAX_PATH] = L"?";
        GetClassNameW(h, cls, 128); GetWindowTextW(h, title, 128);
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (p) { DWORD n = MAX_PATH; QueryFullProcessImageNameW(p, 0, exe, &n); CloseHandle(p); }
        wprintf(L"NO-REPLY hwnd=%p pid=%lu tid=%lu hung=%d class=\"%ls\" title=\"%ls\" exe=%ls\n",
                (void *)h, pid, tid, hung, cls, title, exe);
    }
    return TRUE;
}

int main(void) {
    EnumWindows(Each, 0);
    wprintf(L"%d top-level windows, %d did not reply within 1 s\n", g_total, g_slow);
    return 0;
}
