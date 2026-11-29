// Starts Stellaris suspended and loads startmap.dll before game code.
// The game folder is not modified. This exe stays outside that folder.
// Wine restores the initial thread's RCX, and LoadLibrary from the entry
// returns without the DLL once steam_api64 is already mapped. The import
// list is prepended instead, so the loader maps us before Steam. The entry
// stub must be sub rsp,28 / call rel32 / add rsp,28 / jmp rel32.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void wide_dir(const wchar_t *path, wchar_t *dir, int cap) {
    wcsncpy(dir, path, (size_t)cap - 1);
    dir[cap - 1] = 0;
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) {
        *slash = 0;
    }
}

static int read_mem(HANDLE process, uint64_t addr, void *dst, size_t n) {
    SIZE_T got = 0;
    return ReadProcessMemory(process, (void *)(uintptr_t)addr, dst, n, &got) && got == n;
}

static int write_mem(HANDLE process, uint64_t addr, const void *src, size_t n) {
    SIZE_T wrote = 0;
    return WriteProcessMemory(process, (void *)(uintptr_t)addr, src, n, &wrote) && wrote == n;
}

static int protect_page(HANDLE process, uint64_t addr, DWORD *old) {
    uint64_t page = addr & ~0xFFFULL;
    DWORD prev = 0;
    if (!VirtualProtectEx(process, (void *)(uintptr_t)page, 0x1000, PAGE_EXECUTE_READWRITE, &prev)) {
        return 0;
    }
    if (old) {
        *old = prev ? prev : PAGE_EXECUTE_READ;
    }
    return 1;
}

static void restore_page(HANDLE process, uint64_t addr, DWORD old) {
    uint64_t page = addr & ~0xFFFULL;
    DWORD ignored = 0;
    if (!old) {
        old = PAGE_EXECUTE_READ;
    }
    VirtualProtectEx(process, (void *)(uintptr_t)page, 0x1000, old, &ignored);
}

static void put_byte(uint8_t *code, int *n, uint8_t value) {
    code[(*n)++] = value;
}

static void put_imm64(uint8_t *code, int *n, uint64_t value) {
    memcpy(code + *n, &value, 8);
    *n += 8;
}

static void put_u32(uint8_t *code, int *n, uint32_t value) {
    memcpy(code + *n, &value, 4);
    *n += 4;
}

static int32_t rel32_at(const uint8_t *bytes, int offset) {
    int32_t rel = 0;
    memcpy(&rel, bytes + offset, 4);
    return rel;
}

static uint32_t file_entry_rva(const wchar_t *game) {
    FILE *file = _wfopen(game, L"rb");
    if (!file) {
        return 0;
    }
    uint8_t dos[0x40];
    if (fread(dos, 1, sizeof(dos), file) != sizeof(dos)) {
        fclose(file);
        return 0;
    }
    uint32_t e_lfanew = 0;
    memcpy(&e_lfanew, dos + 0x3C, 4);
    if (fseek(file, e_lfanew + 24 + 16, SEEK_SET) != 0) {
        fclose(file);
        return 0;
    }
    uint32_t entry = 0;
    if (fread(&entry, 4, 1, file) != 1) {
        fclose(file);
        return 0;
    }
    fclose(file);
    return entry;
}

static uint64_t image_base(HANDLE process) {
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    FARPROC query = ntdll ? GetProcAddress(ntdll, "NtQueryInformationProcess") : NULL;
    if (!query) {
        return 0;
    }
    struct {
        uint64_t reserved1;
        uint64_t peb;
        uint64_t reserved2[2];
        uint64_t pid;
        uint64_t reserved3;
    } info;
    memset(&info, 0, sizeof(info));
    typedef LONG(WINAPI * NtQueryFn)(HANDLE, ULONG, void *, ULONG, ULONG *);
    ULONG ret = 0;
    if (((NtQueryFn)query)(process, 0, &info, sizeof(info), &ret) != 0 || !info.peb) {
        return 0;
    }
    uint64_t base = 0;
    if (!read_mem(process, info.peb + 0x10, &base, sizeof(base))) {
        return 0;
    }
    return base;
}

// Returns 1 when the loader has not filled the import table yet.
static int imports_pending(HANDLE process, uint64_t base) {
    uint32_t e_lfanew = 0;
    if (!read_mem(process, base + 0x3C, &e_lfanew, 4) || e_lfanew < 0x40 || e_lfanew > 0x1000) {
        printf("bad e_lfanew\n");
        return 0;
    }
    uint16_t magic = 0;
    if (!read_mem(process, base + e_lfanew + 24, &magic, 2) || magic != 0x20B) {
        printf("not pe32+\n");
        return 0;
    }
    uint32_t imp_rva = 0;
    uint32_t imp_size = 0;
    if (!read_mem(process, base + e_lfanew + 24 + 112 + 8, &imp_rva, 4) ||
        !read_mem(process, base + e_lfanew + 24 + 112 + 12, &imp_size, 4) || !imp_rva) {
        printf("import directory missing\n");
        return 0;
    }
    uint32_t first_thunk = 0;
    if (!read_mem(process, base + imp_rva + 16, &first_thunk, 4) || !first_thunk) {
        printf("first thunk missing\n");
        return 0;
    }
    uint64_t slot = 0;
    if (!read_mem(process, base + first_thunk, &slot, 8)) {
        printf("iat unreadable\n");
        return 0;
    }
    printf("iat slot %llx\n", (unsigned long long)slot);
    return slot < 0x80000000ULL;
}

static int prepend_import(HANDLE process, uint64_t base, const char *dll_name, uint64_t *init_slot) {
    uint32_t e_lfanew = 0;
    read_mem(process, base + 0x3C, &e_lfanew, 4);
    uint64_t opt = base + e_lfanew + 24;
    uint16_t nsec = 0;
    uint16_t opt_size = 0;
    read_mem(process, base + e_lfanew + 6, &nsec, 2);
    read_mem(process, base + e_lfanew + 20, &opt_size, 2);
    if (!nsec || nsec > 32 || !opt_size) {
        printf("bad section count\n");
        return 0;
    }
    uint32_t imp_rva = 0;
    if (!read_mem(process, opt + 112 + 8, &imp_rva, 4)) {
        return 0;
    }
    uint8_t old[48 * 20];
    int count = 0;
    for (; count < 48; count++) {
        uint8_t desc[20];
        if (!read_mem(process, base + imp_rva + (uint64_t)count * 20, desc, 20)) {
            printf("import read failed\n");
            return 0;
        }
        uint32_t name_rva = 0;
        uint32_t oft = 0;
        uint32_t ft = 0;
        memcpy(&oft, desc, 4);
        memcpy(&name_rva, desc + 12, 4);
        memcpy(&ft, desc + 16, 4);
        if (!oft && !name_rva && !ft) {
            break;
        }
        memcpy(old + count * 20, desc, 20);
    }
    if (count < 1 || count == 48) {
        printf("import count %d\n", count);
        return 0;
    }
    const char *export_name = "StartmapInit";
    size_t name_len = strlen(dll_name) + 1;
    size_t hint_len = 2 + strlen(export_name) + 1;
    size_t desc_bytes = (size_t)(count + 2) * 20;
    size_t name_off = (desc_bytes + 1) & ~(size_t)1;
    size_t hint_off = (name_off + name_len + 1) & ~(size_t)1;
    size_t int_off = (hint_off + hint_len + 7) & ~(size_t)7;
    size_t total = int_off + 32;
    if (total > 2048) {
        printf("import blob too big\n");
        return 0;
    }

    uint8_t headers[32 * 40];
    if (!read_mem(process, base + e_lfanew + 24 + opt_size, headers, (size_t)nsec * 40)) {
        printf("section read failed\n");
        return 0;
    }
    uint32_t cave_rva = 0;
    for (int i = 0; i < nsec && !cave_rva; i++) {
        uint32_t vsz = 0;
        uint32_t va = 0;
        memcpy(&vsz, headers + i * 40 + 8, 4);
        memcpy(&va, headers + i * 40 + 12, 4);
        uint32_t end = va + vsz;
        uint32_t next = 0xFFFFFFFFU;
        if (i + 1 < nsec) {
            memcpy(&next, headers + (i + 1) * 40 + 12, 4);
        }
        uint32_t page_end = (end + 0xFFF) & ~0xFFFU;
        if (next < page_end) {
            page_end = next;
        }
        if (page_end <= end) {
            continue;
        }
        uint32_t slack = page_end - end;
        if (slack < total + 16 || slack > 0x10000) {
            continue;
        }
        uint8_t *slack_bytes = (uint8_t *)malloc(slack);
        if (!slack_bytes) {
            return 0;
        }
        if (!read_mem(process, base + end, slack_bytes, slack)) {
            free(slack_bytes);
            continue;
        }
        uint32_t run = 0;
        for (uint32_t at = 0; at < slack; at++) {
            if (slack_bytes[at] == 0) {
                run++;
                if (run >= total + 16) {
                    uint32_t start = end + at + 1 - run;
                    uint32_t aligned = (start + 15) & ~15U;
                    if (aligned + total <= end + at + 1) {
                        cave_rva = aligned;
                        break;
                    }
                }
            } else {
                run = 0;
            }
        }
        free(slack_bytes);
    }
    if (!cave_rva) {
        printf("no cave for import list\n");
        return 0;
    }

    uint8_t blob[2048];
    memset(blob, 0, sizeof(blob));
    uint32_t oft = cave_rva + (uint32_t)int_off;
    uint32_t name = cave_rva + (uint32_t)name_off;
    uint32_t ft = oft + 16;
    memcpy(blob + 0, &oft, 4);
    memcpy(blob + 12, &name, 4);
    memcpy(blob + 16, &ft, 4);
    memcpy(blob + 20, old, (size_t)count * 20);
    memcpy(blob + name_off, dll_name, name_len);
    memcpy(blob + hint_off + 2, export_name, strlen(export_name) + 1);
    uint32_t hint_rva = cave_rva + (uint32_t)hint_off;
    memcpy(blob + int_off, &hint_rva, 4);
    memcpy(blob + int_off + 16, &hint_rva, 4);

    DWORD old_prot = 0;
    if (!protect_page(process, base + cave_rva, &old_prot) || !write_mem(process, base + cave_rva, blob, total)) {
        printf("cave write failed %lu\n", GetLastError());
        return 0;
    }
    restore_page(process, base + cave_rva, old_prot);

    uint32_t dir[2];
    dir[0] = cave_rva;
    dir[1] = (uint32_t)((count + 2) * 20);
    DWORD hdr_prot = 0;
    if (!protect_page(process, opt + 112, &hdr_prot) || !write_mem(process, opt + 112 + 8, dir, 8)) {
        printf("import dir write failed %lu\n", GetLastError());
        return 0;
    }
    restore_page(process, opt + 112, hdr_prot);
    if (init_slot) {
        *init_slot = base + ft;
    }
    printf("import cave %llx init slot %llx names %d\n", (unsigned long long)(base + cave_rva),
           (unsigned long long)(base + ft), count + 1);
    return 1;
}

static int patch_entry(HANDLE process, HANDLE thread, const wchar_t *dll, const wchar_t *marker, const char *dll_ansi,
                        uint32_t offset) {
    HMODULE kernel = GetModuleHandleA("kernel32.dll");
    FARPROC create = kernel ? GetProcAddress(kernel, "CreateFileW") : NULL;
    FARPROC write = kernel ? GetProcAddress(kernel, "WriteFile") : NULL;
    FARPROC close_handle = kernel ? GetProcAddress(kernel, "CloseHandle") : NULL;
    if (!create || !write || !close_handle) {
        printf("kernel32 export missing\n");
        return 0;
    }

    __attribute__((aligned(16))) CONTEXT context;
    memset(&context, 0, sizeof(context));
    context.ContextFlags = CONTEXT_FULL;
    if (!GetThreadContext(thread, &context)) {
        printf("context failed %lu\n", GetLastError());
        return 0;
    }
    uint64_t entry = context.Rcx;
    printf("rip %llx entry %llx\n", (unsigned long long)context.Rip, (unsigned long long)entry);
    if (entry < 0x10000ULL) {
        printf("entry looks wrong\n");
        return 0;
    }
    uint8_t head[32];
    if (!read_mem(process, entry, head, sizeof(head))) {
        printf("read entry failed %lu\n", GetLastError());
        return 0;
    }
    int shape_ok = head[0] == 0x48 && head[1] == 0x83 && head[2] == 0xEC && head[3] == 0x28 && head[4] == 0xE8 &&
                    head[9] == 0x48 && head[10] == 0x83 && head[11] == 0xC4 && head[12] == 0x28 && head[13] == 0xE9;
    if (!shape_ok) {
        printf("entry shape not the crt stub\n");
        return 0;
    }
    uint64_t call_target = entry + 9 + (int64_t)rel32_at(head, 5);
    uint64_t jmp_target = entry + 18 + (int64_t)rel32_at(head, 14);

    uint64_t base = image_base(process);
    if (!base) {
        printf("image base missing\n");
        return 0;
    }
    printf("image %llx\n", (unsigned long long)base);
    if (!imports_pending(process, base)) {
        printf("imports already resolved\n");
        return 0;
    }
    uint64_t init_slot = 0;
    if (!prepend_import(process, base, dll_ansi, &init_slot) || !init_slot) {
        return 0;
    }

    const wchar_t *short_name = L"startmap.dll";
    size_t short_bytes = (wcslen(short_name) + 1) * sizeof(wchar_t);
    size_t marker_bytes = (wcslen(marker) + 1) * sizeof(wchar_t);
    const char ran[] = "ran\n";
    size_t short_off = 0x200;
    size_t marker_off = short_off + short_bytes;
    size_t msg_off = marker_off + marker_bytes;
    void *remote = VirtualAllocEx(process, NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!remote) {
        printf("remote alloc failed %lu\n", GetLastError());
        return 0;
    }
    uint64_t remote_base = (uint64_t)(uintptr_t)remote;
    uint64_t status_addr = remote_base + 0x1E0;
    uint8_t code[1024];
    int n = 0;
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x83);
    put_byte(code, &n, 0xEC);
    put_byte(code, &n, 0x38);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xB8);
    put_imm64(code, &n, status_addr);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xC7);
    put_byte(code, &n, 0x00);
    put_u32(code, &n, 1);

    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xB9);
    put_imm64(code, &n, remote_base + marker_off);
    put_byte(code, &n, 0xBA);
    put_u32(code, &n, 0x40000000u);
    put_byte(code, &n, 0x45);
    put_byte(code, &n, 0x31);
    put_byte(code, &n, 0xC0);
    put_byte(code, &n, 0x45);
    put_byte(code, &n, 0x31);
    put_byte(code, &n, 0xC9);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xC7);
    put_byte(code, &n, 0x44);
    put_byte(code, &n, 0x24);
    put_byte(code, &n, 0x20);
    put_u32(code, &n, 2);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xC7);
    put_byte(code, &n, 0x44);
    put_byte(code, &n, 0x24);
    put_byte(code, &n, 0x28);
    put_u32(code, &n, 0x80);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xC7);
    put_byte(code, &n, 0x44);
    put_byte(code, &n, 0x24);
    put_byte(code, &n, 0x30);
    put_u32(code, &n, 0);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xB8);
    put_imm64(code, &n, (uint64_t)(uintptr_t)create);
    put_byte(code, &n, 0xFF);
    put_byte(code, &n, 0xD0);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x83);
    put_byte(code, &n, 0xF8);
    put_byte(code, &n, 0xFF);
    put_byte(code, &n, 0x74);
    int skip_disp = n;
    put_byte(code, &n, 0);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x89);
    put_byte(code, &n, 0xC3);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x89);
    put_byte(code, &n, 0xD9);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xBA);
    put_imm64(code, &n, remote_base + msg_off);
    put_byte(code, &n, 0x41);
    put_byte(code, &n, 0xB8);
    put_u32(code, &n, 4);
    put_byte(code, &n, 0x4C);
    put_byte(code, &n, 0x8D);
    put_byte(code, &n, 0x4C);
    put_byte(code, &n, 0x24);
    put_byte(code, &n, 0x30);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xC7);
    put_byte(code, &n, 0x44);
    put_byte(code, &n, 0x24);
    put_byte(code, &n, 0x20);
    put_u32(code, &n, 0);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xB8);
    put_imm64(code, &n, (uint64_t)(uintptr_t)write);
    put_byte(code, &n, 0xFF);
    put_byte(code, &n, 0xD0);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x89);
    put_byte(code, &n, 0xD9);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xB8);
    put_imm64(code, &n, (uint64_t)(uintptr_t)close_handle);
    put_byte(code, &n, 0xFF);
    put_byte(code, &n, 0xD0);
    if (n - (skip_disp + 1) > 127) {
        printf("skip jump too far\n");
        return 0;
    }
    code[skip_disp] = (uint8_t)(n - (skip_disp + 1));

    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xB8);
    put_imm64(code, &n, init_slot);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x8B);
    put_byte(code, &n, 0x00);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x89);
    put_byte(code, &n, 0xC3);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xB8);
    put_imm64(code, &n, status_addr);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xC7);
    put_byte(code, &n, 0x00);
    put_u32(code, &n, 2);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x85);
    put_byte(code, &n, 0xDB);
    put_byte(code, &n, 0x74);
    int miss_disp = n;
    put_byte(code, &n, 0);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xC7);
    put_byte(code, &n, 0x00);
    put_u32(code, &n, 3);
    put_byte(code, &n, 0xFF);
    put_byte(code, &n, 0xD3);
    if (n - (miss_disp + 1) > 127) {
        printf("miss jump too far\n");
        return 0;
    }
    code[miss_disp] = (uint8_t)(n - (miss_disp + 1));

    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x83);
    put_byte(code, &n, 0xC4);
    put_byte(code, &n, 0x38);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x83);
    put_byte(code, &n, 0xEC);
    put_byte(code, &n, 0x28);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xB8);
    put_imm64(code, &n, call_target);
    put_byte(code, &n, 0xFF);
    put_byte(code, &n, 0xD0);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0x83);
    put_byte(code, &n, 0xC4);
    put_byte(code, &n, 0x28);
    put_byte(code, &n, 0x48);
    put_byte(code, &n, 0xB8);
    put_imm64(code, &n, jmp_target);
    put_byte(code, &n, 0xFF);
    put_byte(code, &n, 0xE0);
    if (n >= 0x1E0) {
        printf("shellcode too big %d\n", n);
        return 0;
    }
    (void)dll;
    (void)offset;

    uint8_t *block = (uint8_t *)calloc(1, 4096);
    if (!block) {
        return 0;
    }
    memcpy(block, code, (size_t)n);
    memcpy(block + short_off, short_name, short_bytes);
    memcpy(block + marker_off, marker, marker_bytes);
    memcpy(block + msg_off, ran, sizeof(ran));
    if (!write_mem(process, remote_base, block, 4096)) {
        printf("remote write failed %lu\n", GetLastError());
        free(block);
        return 0;
    }
    free(block);

    uint8_t hook[18];
    memset(hook, 0x90, sizeof(hook));
    hook[0] = 0xFF;
    hook[1] = 0x25;
    hook[2] = 0x00;
    hook[3] = 0x00;
    hook[4] = 0x00;
    hook[5] = 0x00;
    memcpy(hook + 6, &remote_base, 8);
    printf("shell %llx\n", (unsigned long long)remote_base);
    DWORD entry_prot = 0;
    if (!protect_page(process, entry, &entry_prot) || !write_mem(process, entry, hook, sizeof(hook))) {
        printf("entry write failed %lu\n", GetLastError());
        return 0;
    }
    restore_page(process, entry, entry_prot);
    FlushInstructionCache(process, (void *)(uintptr_t)entry, sizeof(hook));
    uint8_t back[18];
    if (!read_mem(process, entry, back, sizeof(back)) || memcmp(back, hook, sizeof(hook)) != 0) {
        printf("entry patch did not stick\n");
        return 0;
    }
    printf("entry patched\n");
    return 1;
}

static void print_log(const wchar_t *dll, HANDLE process) {
    wchar_t path[MAX_PATH];
    wide_dir(dll, path, MAX_PATH);
    if (wcslen(path) + 20 >= MAX_PATH) {
        return;
    }
    wcscat(path, L"\\stellaris-win.log");
    for (int i = 0; i < 40; i++) {
        DWORD code = 0;
        if (GetExitCodeProcess(process, &code) && code != STILL_ACTIVE) {
            printf("exited %lu\n", code);
            return;
        }
        FILE *file = _wfopen(path, L"r");
        if (file) {
            char line[256];
            int any = 0;
            while (fgets(line, (int)sizeof(line), file)) {
                fputs(line, stdout);
                any = 1;
            }
            fclose(file);
            if (any) {
                return;
            }
        }
        Sleep(500);
    }
    printf("no log yet\n");
}

int main(int argc, char **argv) {
    const wchar_t *game = L"Z:\\Volumes\\Storage\\CrossOverSteamLibrary\\steamapps\\common\\Stellaris\\stellaris.exe";
    wchar_t converted[MAX_PATH];
    if (argc > 1) {
        if (MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, converted, MAX_PATH) <= 0) {
            printf("bad game path\n");
            return 1;
        }
        game = converted;
    }
    wchar_t self[MAX_PATH];
    if (!GetModuleFileNameW(NULL, self, MAX_PATH)) {
        printf("launcher path failed\n");
        return 1;
    }
    wchar_t dir[MAX_PATH];
    wide_dir(self, dir, MAX_PATH);
    if (wcslen(dir) + 20 >= MAX_PATH) {
        printf("dll path too long\n");
        return 1;
    }
    wchar_t dll[MAX_PATH];
    wchar_t marker[MAX_PATH];
    wcscpy(dll, dir);
    wcscpy(marker, dir);
    wcscat(dll, L"\\startmap.dll");
    wcscat(marker, L"\\entry-ran.txt");
    char dll_ansi[MAX_PATH];
    if (WideCharToMultiByte(CP_UTF8, 0, dll, -1, dll_ansi, MAX_PATH, NULL, NULL) <= 0) {
        printf("dll path ansi failed\n");
        return 1;
    }
    printf("dll %s\n", dll_ansi);
    HMODULE local = LoadLibraryW(dll);
    if (!local) {
        printf("load dll failed %lu\n", GetLastError());
        return 1;
    }
    FARPROC init = GetProcAddress(local, "StartmapInit");
    if (!init) {
        printf("StartmapInit missing\n");
        return 1;
    }
    uint32_t offset = (uint32_t)((uint64_t)(uintptr_t)init - (uint64_t)(uintptr_t)local);
    FreeLibrary(local);
    DeleteFileW(marker);
    wchar_t log_path[MAX_PATH];
    wcscpy(log_path, dir);
    wcscat(log_path, L"\\stellaris-win.log");
    DeleteFileW(log_path);

    uint32_t entry_rva = file_entry_rva(game);
    printf("file entry %x\n", entry_rva);
    wchar_t work[MAX_PATH];
    wide_dir(game, work, MAX_PATH);
    wchar_t command[MAX_PATH + 8];
    _snwprintf(command, sizeof(command) / sizeof(command[0]), L"\"%s\"", game);
    STARTUPINFOW startup;
    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info;
    memset(&info, 0, sizeof(info));
    if (!CreateProcessW(game, command, NULL, NULL, FALSE, CREATE_SUSPENDED, NULL, work, &startup, &info)) {
        printf("create failed %lu\n", GetLastError());
        return 1;
    }
    printf("suspended pid %lu\n", info.dwProcessId);
    if (!patch_entry(info.hProcess, info.hThread, dll, marker, dll_ansi, offset)) {
        TerminateProcess(info.hProcess, 1);
        CloseHandle(info.hThread);
        CloseHandle(info.hProcess);
        printf("inject failed, process closed\n");
        return 1;
    }
    if (entry_rva && image_base(info.hProcess) + entry_rva != 0) {
        printf("base check %llx\n", (unsigned long long)(image_base(info.hProcess) + entry_rva));
    }
    ResumeThread(info.hThread);
    print_log(dll, info.hProcess);
    DWORD code = 0;
    GetExitCodeProcess(info.hProcess, &code);
    if (code == STILL_ACTIVE) {
        printf("running\n");
    } else {
        printf("exited %lu\n", code);
    }
    FILE *mark = _wfopen(marker, L"r");
    if (mark) {
        char line[32];
        if (fgets(line, (int)sizeof(line), mark)) {
            printf("marker %s", line);
        }
        fclose(mark);
    } else {
        printf("no marker\n");
    }
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    return code == STILL_ACTIVE ? 0 : 1;
}
