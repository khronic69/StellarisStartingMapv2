// version.dll for the Stellaris folder. stellaris.exe imports VERSION.dll, and
// Windows loads the copy next to the exe before System32. Those calls are
// forwarded by the loader. LoadLibrary from inside one of them runs while
// startup still holds the loader lock, the call fails, and Stellaris aborts.
// A thread created from DllMain also crashes this build. The editor starts
// from the first DispatchMessageW, which is after the window exists.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>

#ifdef _MSC_VER
#include <intrin.h>
#pragma comment(linker, "/EXPORT:GetFileVersionInfoA=C:\\Windows\\System32\\version.GetFileVersionInfoA")
#pragma comment(linker, "/EXPORT:GetFileVersionInfoByHandle=C:\\Windows\\System32\\version.GetFileVersionInfoByHandle")
#pragma comment(linker, "/EXPORT:GetFileVersionInfoExA=C:\\Windows\\System32\\version.GetFileVersionInfoExA")
#pragma comment(linker, "/EXPORT:GetFileVersionInfoExW=C:\\Windows\\System32\\version.GetFileVersionInfoExW")
#pragma comment(linker, "/EXPORT:GetFileVersionInfoSizeA=C:\\Windows\\System32\\version.GetFileVersionInfoSizeA")
#pragma comment(linker, "/EXPORT:GetFileVersionInfoSizeExA=C:\\Windows\\System32\\version.GetFileVersionInfoSizeExA")
#pragma comment(linker, "/EXPORT:GetFileVersionInfoSizeExW=C:\\Windows\\System32\\version.GetFileVersionInfoSizeExW")
#pragma comment(linker, "/EXPORT:GetFileVersionInfoSizeW=C:\\Windows\\System32\\version.GetFileVersionInfoSizeW")
#pragma comment(linker, "/EXPORT:GetFileVersionInfoW=C:\\Windows\\System32\\version.GetFileVersionInfoW")
#pragma comment(linker, "/EXPORT:VerFindFileA=C:\\Windows\\System32\\version.VerFindFileA")
#pragma comment(linker, "/EXPORT:VerFindFileW=C:\\Windows\\System32\\version.VerFindFileW")
#pragma comment(linker, "/EXPORT:VerInstallFileA=C:\\Windows\\System32\\version.VerInstallFileA")
#pragma comment(linker, "/EXPORT:VerInstallFileW=C:\\Windows\\System32\\version.VerInstallFileW")
#pragma comment(linker, "/EXPORT:VerLanguageNameA=C:\\Windows\\System32\\version.VerLanguageNameA")
#pragma comment(linker, "/EXPORT:VerLanguageNameW=C:\\Windows\\System32\\version.VerLanguageNameW")
#pragma comment(linker, "/EXPORT:VerQueryValueA=C:\\Windows\\System32\\version.VerQueryValueA")
#pragma comment(linker, "/EXPORT:VerQueryValueW=C:\\Windows\\System32\\version.VerQueryValueW")
#pragma comment(linker, "/EXPORT:StellarisStartingMap")
#pragma comment(linker, "/EXPORT:StellarisStartingMapArm")
#endif

static HMODULE g_self = NULL;
static volatile LONG g_patched = 0;
static volatile LONG g_armed = 0;
typedef LRESULT(WINAPI *DispatchFn)(const MSG *);
static DispatchFn g_real_dispatch = NULL;

const char *StellarisStartingMap(void) {
    return "StellarisStartingMap.proxy";
}

static void note_failure(const wchar_t *dir, const char *text) {
    wchar_t path[MAX_PATH];
    HANDLE file;
    DWORD wrote = 0;
    if (!dir || !text || wcslen(dir) + 24 >= MAX_PATH) {
        return;
    }
    wcscpy(path, dir);
    wcscat(path, L"startingmap-load.log");
    file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    WriteFile(file, text, (DWORD)strlen(text), &wrote, NULL);
    WriteFile(file, "\r\n", 2, &wrote, NULL);
    CloseHandle(file);
}

static void *exe_base(void) {
    uint8_t *peb;
#if defined(_MSC_VER)
    peb = (uint8_t *)__readgsqword(0x60);
#else
    peb = NULL;
    __asm__ __volatile__("mov %%gs:0x60, %0" : "=r"(peb));
#endif
    if (!peb) {
        return NULL;
    }
    return *(void **)(peb + 0x10);
}

static DWORD WINAPI start_editor(void *unused);

static LRESULT WINAPI hook_dispatch(const MSG *msg) {
    LRESULT result = g_real_dispatch ? g_real_dispatch(msg) : 0;
    if (InterlockedCompareExchange(&g_armed, 1, 0) == 0) {
        HANDLE thread = CreateThread(NULL, 0, start_editor, NULL, 0, NULL);
        if (thread) {
            CloseHandle(thread);
        }
    }
    return result;
}

static int patch_dispatch(void *base) {
    uint8_t *image = (uint8_t *)base;
    uint32_t pe;
    uint32_t imp;
    if (!image) {
        return 0;
    }
    pe = *(uint32_t *)(image + 0x3C);
    if (pe < 0x40 || pe > 0x1000) {
        return 0;
    }
    if (*(uint16_t *)(image + pe + 24) != 0x20B) {
        return 0;
    }
    if (*(uint32_t *)(image + pe + 24 + 108) < 2) {
        return 0;
    }
    imp = *(uint32_t *)(image + pe + 24 + 112 + 8);
    if (!imp) {
        return 0;
    }
    for (;;) {
        uint8_t *desc = image + imp;
        uint32_t oft = *(uint32_t *)desc;
        uint32_t name = *(uint32_t *)(desc + 12);
        uint32_t ft = *(uint32_t *)(desc + 16);
        uint32_t index;
        if (!name || !ft) {
            return 0;
        }
        if (!oft) {
            oft = ft;
        }
        if (lstrcmpiA((char *)(image + name), "USER32.dll") != 0) {
            imp += 20;
            continue;
        }
        for (index = 0;; index++) {
            uint64_t entry = *(uint64_t *)(image + oft + index * 8);
            uint64_t *slot;
            DWORD old = 0;
            const char *exp;
            if (!entry) {
                return 0;
            }
            if (entry & 0x8000000000000000ULL) {
                continue;
            }
            exp = (const char *)(image + (uint32_t)entry + 2);
            if (lstrcmpA(exp, "DispatchMessageW") != 0) {
                continue;
            }
            slot = (uint64_t *)(image + ft + index * 8);
            if (*slot < 0x100000000ULL || *slot == (uint64_t)(uintptr_t)hook_dispatch) {
                return 0;
            }
            if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old)) {
                return 0;
            }
            g_real_dispatch = (DispatchFn)(uintptr_t)*slot;
            *slot = (uint64_t)(uintptr_t)hook_dispatch;
            VirtualProtect(slot, sizeof(*slot), old, &old);
            return 1;
        }
    }
}

__declspec(dllexport) void StellarisStartingMapArm(void) {
    if (InterlockedCompareExchange(&g_patched, 1, 0) != 0) {
        return;
    }
    if (!patch_dispatch(exe_base())) {
        InterlockedExchange(&g_patched, 0);
    }
}

static DWORD WINAPI start_editor(void *unused) {
    wchar_t here[MAX_PATH];
    wchar_t dll[MAX_PATH];
    wchar_t *slash;
    HMODULE module;
    typedef void (*InitFn)(void);
    InitFn init;
    DWORD n;
    (void)unused;
    n = GetModuleFileNameW(g_self, here, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return 1;
    }
    slash = wcsrchr(here, L'\\');
    if (!slash) {
        return 1;
    }
    slash[1] = 0;
    if (wcslen(here) + 28 >= MAX_PATH) {
        note_failure(here, "path too long");
        return 1;
    }
    wcscpy(dll, here);
    wcscat(dll, L"startingmap\\startmap.dll");
    module = LoadLibraryW(dll);
    if (!module) {
        note_failure(here, "startmap.dll did not load");
        return 1;
    }
    init = (InitFn)GetProcAddress(module, "StartmapInit");
    if (!init) {
        note_failure(here, "StartmapInit missing");
        return 1;
    }
    init();
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH) {
        return TRUE;
    }
    g_self = module;
    DisableThreadLibraryCalls(module);
    StellarisStartingMapArm();
    return TRUE;
}
