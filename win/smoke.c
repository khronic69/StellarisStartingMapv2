// Loads the copy of version.dll next to this exe and checks two things:
// the real version call still works, and startmap stays out of this process.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <string.h>

static int log_says(const wchar_t *path, const char *needle) {
    FILE *file = _wfopen(path, L"rb");
    char buf[8192];
    size_t n;
    if (!file) {
        return 0;
    }
    n = fread(buf, 1, sizeof(buf) - 1, file);
    fclose(file);
    buf[n] = 0;
    return strstr(buf, needle) != NULL;
}

int main(void) {
    DWORD handle = 0;
    DWORD size;
    HMODULE loaded;
    wchar_t self[MAX_PATH];
    wchar_t loaded_path[MAX_PATH];
    wchar_t log_path[MAX_PATH];
    wchar_t *slash;
    int i;

    size = GetFileVersionInfoSizeW(L"C:\\Windows\\System32\\kernel32.dll", &handle);
    if (size == 0) {
        printf("version forward failed %lu\n", GetLastError());
        return 1;
    }
    loaded = GetModuleHandleW(L"version.dll");
    {
        typedef void (*ArmFn)(void);
        ArmFn arm = loaded ? (ArmFn)GetProcAddress(loaded, "StellarisStartingMapArm") : NULL;
        MSG msg;
        if (!arm) {
            printf("arm export missing\n");
            return 1;
        }
        arm();
        ZeroMemory(&msg, sizeof(msg));
        DispatchMessageW(&msg);
    }
    if (!loaded || !GetModuleFileNameW(NULL, self, MAX_PATH) || !GetModuleFileNameW(loaded, loaded_path, MAX_PATH)) {
        printf("version.dll path missing\n");
        return 1;
    }
    slash = wcsrchr(self, L'\\');
    if (!slash) {
        printf("exe path missing\n");
        return 1;
    }
    slash[1] = 0;
    if (_wcsnicmp(loaded_path, self, wcslen(self)) != 0) {
        wprintf(L"loaded the system library: %s\n", loaded_path);
        return 1;
    }
    if (wcslen(self) + 40 >= MAX_PATH) {
        printf("path too long\n");
        return 1;
    }
    wcscpy(log_path, self);
    wcscat(log_path, L"startingmap\\stellaris-win.log");
    for (i = 0; i < 50; i++) {
        if (log_says(log_path, "start map ready")) {
            printf("editor armed inside smoke.exe\n");
            return 1;
        }
        if (log_says(log_path, "stayed out")) {
            printf("proxy ok\n");
            return 0;
        }
        Sleep(100);
    }
    printf("startmap did not log\n");
    return 1;
}
