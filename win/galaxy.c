// Windows starting-position map. Addresses come from bind.c at launch.
// A missing sentence or shape leaves that piece off. The game then runs normally.

#include "bind.h"
#include "map.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_MSC_VER)
#include <intrin.h>
#define STARTMAP_NOINLINE __declspec(noinline)
#else
#define STARTMAP_NOINLINE __attribute__((noinline))
#endif

typedef void (*ReorderFn)(unsigned, int *, int, void *, void *);
typedef void (*StaticFn)(void *, void *, void *);
typedef int (*HumanFn)(void);
typedef void (*AddLaneFn)(void *, void *);
typedef void (*RemoveLaneFn)(void *, uint32_t *);
typedef void *(*CoordFn)(void *);
typedef void *(*CreateStarFn)(void *, void *, void *);
typedef void *(*ArrayNewFn)(size_t);
typedef void (*ArrayFreeFn)(void *);

static HMODULE g_dll;
static wchar_t g_log_path[MAX_PATH];
static StartmapBind g_bind;
static ReorderFn g_reorder;
static StaticFn g_static;
static int g_shown;
static uint8_t *g_tramp_page;
static int g_tramp_used;

static void log_line(const char *text) {
    if (!text) {
        return;
    }
    if (g_log_path[0]) {
        FILE *file = _wfopen(g_log_path, L"a");
        if (file) {
            fprintf(file, "%s\n", text);
            fclose(file);
        }
    }
    const wchar_t *copies[] = {L"Z:\\tmp\\stellaris-win.log", L"Y:\\tmp\\stellaris-win.log"};
    for (int i = 0; i < 2; i++) {
        FILE *file = _wfopen(copies[i], L"a");
        if (!file) {
            continue;
        }
        fprintf(file, "%s\n", text);
        fclose(file);
    }
}

static void log_fmt(const char *fmt, int a, int b, int c) {
    char line[160];
    snprintf(line, sizeof(line), fmt, a, b, c);
    log_line(line);
}

static int plausible(const void *ptr) {
    uintptr_t value = (uintptr_t)ptr;
    return value >= 0x10000ULL && value < 0x00007FFFFFFFFFFFULL && (value & 7) == 0;
}

static int callable(const void *ptr) {
    uintptr_t value = (uintptr_t)ptr;
    return value >= 0x10000ULL && value < 0x00007FFFFFFFFFFFULL;
}

static uint8_t *current_peb(void) {
#if defined(_MSC_VER)
    return (uint8_t *)__readgsqword(0x60);
#else
    uint8_t *peb = NULL;
    __asm__ __volatile__("mov %%gs:0x60, %0" : "=r"(peb));
    return peb;
#endif
}

static int copy_unicode(const uint8_t *uni, wchar_t *out, int cap) {
    if (!uni || cap < 2) {
        return 0;
    }
    uint16_t bytes = *(const uint16_t *)uni;
    const wchar_t *buf = *(const wchar_t *const *)(uni + 8);
    uintptr_t address = (uintptr_t)buf;
    if (address < 0x10000ULL || address >= 0x00007FFFFFFFFFFFULL || bytes < 2 || (bytes & 1)) {
        return 0;
    }
    int chars = bytes / 2;
    if (chars >= cap) {
        chars = cap - 1;
    }
    memcpy(out, buf, (size_t)chars * sizeof(wchar_t));
    out[chars] = 0;
    return 1;
}

// GetModuleFileName waits on the loader lock. At the exe entry that lock is
// still held, so the path comes from the process block instead.
static int dll_log_path(HMODULE module) {
    uint8_t *peb = current_peb();
    if (!callable(peb)) {
        return 0;
    }
    uint8_t *ldr = *(uint8_t **)(peb + 0x18);
    if (!callable(ldr)) {
        return 0;
    }
    uint8_t *head = ldr + 0x10;
    uint8_t *link = *(uint8_t **)head;
    for (int i = 0; i < 256 && callable(link) && link != head; i++) {
        if (*(void **)(link + 0x30) == (void *)module) {
            wchar_t full[MAX_PATH];
            if (!copy_unicode(link + 0x48, full, MAX_PATH)) {
                return 0;
            }
            wchar_t *slash = wcsrchr(full, L'\\');
            if (!slash || slash - full + 24 >= MAX_PATH) {
                return 0;
            }
            slash[1] = 0;
            wcscpy(g_log_path, full);
            wcscat(g_log_path, L"stellaris-win.log");
            return 1;
        }
        link = *(uint8_t **)link;
    }
    return 0;
}

static int exe_from_peb(char *out, int cap, uintptr_t *base) {
    uint8_t *peb = current_peb();
    if (!callable(peb) || cap < 2) {
        return 0;
    }
    uintptr_t image = *(uintptr_t *)(peb + 0x10);
    if (base) {
        *base = image;
    }
    uint8_t *params = *(uint8_t **)(peb + 0x20);
    if (!callable(params)) {
        return 0;
    }
    wchar_t wide[MAX_PATH];
    if (!copy_unicode(params + 0x60, wide, MAX_PATH)) {
        return 0;
    }
    return WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, cap, NULL, NULL) > 0;
}

static void *galactic_from_id(uint32_t id) {
    if (id == 0 || !g_bind.galactic_db) {
        return NULL;
    }
    void *db = *(void **)g_bind.galactic_db;
    if (!plausible(db) || g_bind.entry_stride <= 0) {
        return NULL;
    }
    uint32_t index = id & g_bind.id_mask;
    uint32_t count = *(uint32_t *)((uint8_t *)db + g_bind.db_count);
    if (index >= count) {
        return NULL;
    }
    uint8_t *entries = *(uint8_t **)((uint8_t *)db + g_bind.db_entries);
    if (!plausible(entries)) {
        return NULL;
    }
    void *object = *(void **)(entries + (size_t)index * (size_t)g_bind.entry_stride + (size_t)g_bind.db_object);
    if (!plausible(object) || *(uint32_t *)((uint8_t *)object + g_bind.object_id) != id) {
        return NULL;
    }
    return object;
}

static int read_coord(void *object, int64_t *x, int64_t *y) {
    if (!plausible(object) || g_bind.coord_slot < 8 || (g_bind.coord_slot % 8) != 0) {
        return 0;
    }
    uint8_t *sub = (uint8_t *)object + g_bind.coord_disp;
    void **vtable = *(void ***)sub;
    if (!plausible(vtable)) {
        return 0;
    }
    CoordFn get = (CoordFn)vtable[g_bind.coord_slot / 8];
    if (!callable((void *)get)) {
        return 0;
    }
    void *pos = get(sub);
    if (!plausible(pos)) {
        return 0;
    }
    *x = *(int64_t *)((uint8_t *)pos + g_bind.coord_x);
    *y = *(int64_t *)((uint8_t *)pos + g_bind.coord_y);
    return 1;
}

static void *make_tramp(void *site, int steal) {
    if (steal < 14 || steal > 64) {
        return NULL;
    }
    if (!g_tramp_page) {
        g_tramp_page = (uint8_t *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        g_tramp_used = 0;
    }
    if (!g_tramp_page || g_tramp_used + steal + 16 > 4096) {
        return NULL;
    }
    uint8_t *tramp = g_tramp_page + g_tramp_used;
    memcpy(tramp, site, (size_t)steal);
    uint8_t *jump = tramp + steal;
    jump[0] = 0xFF;
    jump[1] = 0x25;
    jump[2] = 0;
    jump[3] = 0;
    jump[4] = 0;
    jump[5] = 0;
    uint64_t dest = (uint64_t)((uint8_t *)site + steal);
    memcpy(jump + 6, &dest, 8);
    g_tramp_used += steal + 14;
    g_tramp_used = (g_tramp_used + 15) & ~15;
    return tramp;
}

static int patch_site(void *site, void *replacement, int steal) {
    DWORD old = 0;
    if (!VirtualProtect(site, (SIZE_T)steal, PAGE_EXECUTE_READWRITE, &old)) {
        return 0;
    }
    uint8_t *bytes = (uint8_t *)site;
    bytes[0] = 0xFF;
    bytes[1] = 0x25;
    bytes[2] = 0;
    bytes[3] = 0;
    bytes[4] = 0;
    bytes[5] = 0;
    uint64_t dest = (uint64_t)replacement;
    memcpy(bytes + 6, &dest, 8);
    for (int i = 14; i < steal; i++) {
        bytes[i] = 0x90;
    }
    DWORD now = 0;
    VirtualProtect(site, (SIZE_T)steal, old, &now);
    FlushInstructionCache(GetCurrentProcess(), site, (SIZE_T)steal);
    return 1;
}

static void push_edge(MapEdge **edges, int *count, int *cap, int from, int to) {
    if (from < 0 || to < 0 || from == to || *count >= 16000) {
        return;
    }
    if (from > to) {
        int swap = from;
        from = to;
        to = swap;
    }
    if (*count == *cap) {
        int next = *cap ? *cap * 2 : 256;
        MapEdge *grown = (MapEdge *)realloc(*edges, (size_t)next * sizeof(MapEdge));
        if (!grown) {
            return;
        }
        *edges = grown;
        *cap = next;
    }
    (*edges)[*count].from = from;
    (*edges)[*count].to = to;
    (*count)++;
}

static int lane_has(void *object, uint32_t other_id) {
    int32_t lanes = *(int32_t *)((uint8_t *)object + g_bind.hyperlanes + g_bind.array_count);
    uint8_t *data = *(uint8_t **)((uint8_t *)object + g_bind.hyperlanes + g_bind.array_data);
    if (!plausible(data) || lanes <= 0) {
        return 0;
    }
    if (lanes > 256) {
        lanes = 256;
    }
    for (int lane = 0; lane < lanes; lane++) {
        uint32_t id = *(uint32_t *)(data + (size_t)lane * (size_t)g_bind.lane_stride + (size_t)g_bind.lane_other);
        if (id == other_id) {
            return 1;
        }
    }
    return 0;
}

static void apply_lanes(uint32_t *ids, int system_count, const MapEdge *list, int count, int removing) {
    AddLaneFn add = (AddLaneFn)g_bind.add_hyperlane;
    RemoveLaneFn remove = (RemoveLaneFn)g_bind.remove_hyperlane;
    for (int index = 0; index < count; index++) {
        int from = list[index].from;
        int to = list[index].to;
        if (from < 0 || to < 0 || from >= system_count || to >= system_count || from == to) {
            log_line("start lane skipped");
            continue;
        }
        void *left = galactic_from_id(ids[from]);
        void *right = galactic_from_id(ids[to]);
        if (!left || !right) {
            log_line("start lane skipped");
            continue;
        }
        uint32_t left_id = *(uint32_t *)((uint8_t *)left + g_bind.object_id);
        uint32_t right_id = *(uint32_t *)((uint8_t *)right + g_bind.object_id);
        if (removing) {
            if (lane_has(left, right_id)) remove(left, &right_id);
            if (lane_has(right, left_id)) remove(right, &left_id);
            if (lane_has(left, right_id) || lane_has(right, left_id)) {
                log_fmt("start lane remove missed %d %d", from, to, 0);
            } else {
                log_fmt("start lane remove %d %d", from, to, 0);
            }
        } else {
            if (!lane_has(left, right_id)) add(left, right);
            if (!lane_has(right, left_id)) add(right, left);
            if (!lane_has(left, right_id) || !lane_has(right, left_id)) {
                log_fmt("start lane missing %d %d", from, to, 0);
            } else {
                log_fmt("start lane add %d %d", from, to, 0);
            }
        }
    }
}

static void splice_index(uint8_t *array, int index) {
    int32_t count = *(int32_t *)(array + g_bind.array_count);
    uint32_t *data = *(uint32_t **)(array + g_bind.array_data);
    if (!plausible(data) || index < 0 || index >= count || count > 4096) {
        return;
    }
    if (index + 1 < count) {
        memmove(data + index, data + index + 1, (size_t)(count - index - 1) * sizeof(uint32_t));
    }
    *(int32_t *)(array + g_bind.array_count) = count - 1;
}

static void drop_star_lanes(void *object) {
    int32_t lanes = *(int32_t *)((uint8_t *)object + g_bind.hyperlanes + g_bind.array_count);
    uint8_t *data = *(uint8_t **)((uint8_t *)object + g_bind.hyperlanes + g_bind.array_data);
    if (!plausible(data) || lanes <= 0) {
        return;
    }
    if (lanes > 64) {
        lanes = 64;
    }
    uint32_t others[64];
    int count = 0;
    for (int lane = 0; lane < lanes; lane++) {
        uint32_t other = *(uint32_t *)(data + (size_t)lane * (size_t)g_bind.lane_stride + (size_t)g_bind.lane_other);
        if (other != 0) {
            others[count++] = other;
        }
    }
    RemoveLaneFn remove = (RemoveLaneFn)g_bind.remove_hyperlane;
    uint32_t left_id = *(uint32_t *)((uint8_t *)object + g_bind.object_id);
    for (int lane = 0; lane < count; lane++) {
        void *right = galactic_from_id(others[lane]);
        if (!right || right == object) {
            continue;
        }
        uint32_t right_id = *(uint32_t *)((uint8_t *)right + g_bind.object_id);
        if (lane_has(object, right_id)) remove(object, &right_id);
        if (lane_has(right, left_id)) remove(right, &left_id);
    }
}

static void hide_slot(uint32_t id) {
    void *db = g_bind.galactic_db ? *(void **)g_bind.galactic_db : NULL;
    if (!plausible(db) || g_bind.entry_stride <= 0) {
        return;
    }
    uint32_t index = id & g_bind.id_mask;
    uint32_t count = *(uint32_t *)((uint8_t *)db + g_bind.db_count);
    if (index >= count) {
        return;
    }
    uint8_t *entries = *(uint8_t **)((uint8_t *)db + g_bind.db_entries);
    if (!plausible(entries)) {
        return;
    }
    *(void **)(entries + (size_t)index * (size_t)g_bind.entry_stride + (size_t)g_bind.db_object) = NULL;
}

static int delete_star(void *game, int index) {
    int32_t count = *(int32_t *)((uint8_t *)game + g_bind.system_array + g_bind.array_count);
    uint32_t *ids = *(uint32_t **)((uint8_t *)game + g_bind.system_array + g_bind.array_data);
    if (!plausible(ids) || index < 0 || index >= count || count <= 1) {
        return 0;
    }
    void *object = galactic_from_id(ids[index]);
    if (!object) {
        return 0;
    }
    uint32_t id = *(uint32_t *)((uint8_t *)object + g_bind.object_id);
    drop_star_lanes(object);
    hide_slot(id);
    *(uint32_t *)((uint8_t *)object + g_bind.object_id) = id | g_bind.id_mask;
    splice_index((uint8_t *)game + g_bind.system_array, index);
    return 1;
}

static int remap_index(int index, int original_count, const int *deleted, int deleted_count) {
    if (index < 0 || index >= original_count) {
        return -1;
    }
    int below = 0;
    for (int entry = 0; entry < deleted_count; entry++) {
        if (deleted[entry] == index) {
            return -1;
        }
        if (deleted[entry] >= 0 && deleted[entry] < index) {
            below++;
        }
    }
    return index - below;
}

static long long round_ll(double value) {
    if (value >= 0) {
        return (long long)(value + 0.5);
    }
    return (long long)(value - 0.5);
}

static int64_t clamp_fixed(int64_t value) {
    const int64_t limit = 0x2FAF080LL;
    if (value > limit) {
        return limit;
    }
    if (value < -limit) {
        return -limit;
    }
    return value;
}

// The generator writes the galaxy position on the object, and lanes read it back
// through the coordinate call. Both are set. The flag stays on the object field.
static void write_coord(void *object, int64_t x, int64_t y) {
    x = clamp_fixed(x);
    y = clamp_fixed(y);
    if (g_bind.coord_at >= 0x100 && g_bind.coord_at <= 0x800) {
        uint8_t *embedded = (uint8_t *)object + g_bind.coord_at;
        *(int32_t *)(embedded + 0x20) = -1;
        *(int64_t *)(embedded + (size_t)g_bind.coord_x) = x;
        *(int64_t *)(embedded + (size_t)g_bind.coord_y) = y;
    }
    if (g_bind.coord_slot < 8 || (g_bind.coord_slot % 8) != 0) {
        return;
    }
    uint8_t *sub = (uint8_t *)object + g_bind.coord_disp;
    void **vtable = *(void ***)sub;
    if (!plausible(vtable)) {
        return;
    }
    CoordFn get = (CoordFn)vtable[g_bind.coord_slot / 8];
    if (!callable((void *)get)) {
        return;
    }
    void *pos = get(sub);
    if (!plausible(pos)) {
        return;
    }
    *(int64_t *)((uint8_t *)pos + g_bind.coord_x) = x;
    *(int64_t *)((uint8_t *)pos + g_bind.coord_y) = y;
}

// The system list is ids, four bytes each. Growing uses the same allocator the
// game's array uses. The helper pointer at the front of the array stays put.
static int append_system_id(void *game, uint32_t id) {
    uint8_t *array = (uint8_t *)game + g_bind.system_array;
    int32_t count = *(int32_t *)(array + g_bind.array_count);
    int32_t cap = *(int32_t *)(array + g_bind.array_cap);
    uint32_t *data = *(uint32_t **)(array + g_bind.array_data);
    if (count < 0 || count > 4096 || cap < count || cap > 8192) {
        return -1;
    }
    if (count < cap) {
        if (!plausible(data)) {
            return -1;
        }
        data[count] = id;
        *(int32_t *)(array + g_bind.array_count) = count + 1;
        return count;
    }
    int32_t next = cap < 8 ? 8 : cap + cap / 2;
    if (next < count + 1) {
        next = count + 1;
    }
    if (next > 8192 || !callable(g_bind.array_new) || !callable(g_bind.array_free)) {
        return -1;
    }
    ArrayNewFn array_new = (ArrayNewFn)g_bind.array_new;
    ArrayFreeFn array_free = (ArrayFreeFn)g_bind.array_free;
    uint32_t *fresh = (uint32_t *)array_new((size_t)next * sizeof(uint32_t));
    if (!plausible(fresh)) {
        return -1;
    }
    if (count > 0) {
        if (!plausible(data)) {
            array_free(fresh);
            return -1;
        }
        memcpy(fresh, data, (size_t)count * sizeof(uint32_t));
        array_free(data);
    }
    fresh[count] = id;
    *(uint32_t **)(array + g_bind.array_data) = fresh;
    *(int32_t *)(array + g_bind.array_cap) = next;
    *(int32_t *)(array + g_bind.array_count) = count + 1;
    return count;
}

static void *copy_star_class(void *game) {
    int32_t count = *(int32_t *)((uint8_t *)game + g_bind.system_array + g_bind.array_count);
    uint32_t *ids = *(uint32_t **)((uint8_t *)game + g_bind.system_array + g_bind.array_data);
    if (!plausible(ids) || count < 1 || count > 4096 || g_bind.star_class < 0x80) {
        return NULL;
    }
    for (int index = 0; index < count; index++) {
        void *object = galactic_from_id(ids[index]);
        if (!object) {
            continue;
        }
        void *candidate = *(void **)((uint8_t *)object + g_bind.star_class);
        if (plausible(candidate)) {
            return candidate;
        }
    }
    return NULL;
}

// CreateNewStar does not put the new id on the system list. Append does that.
// An empty name is what the game's own spawn path passes this call.
static int create_added_star(void *game, int64_t x, int64_t y) {
    if (!g_bind.have_create || !callable(g_bind.create_star) || !plausible(g_bind.name_header) ||
        !plausible(g_bind.name_tail)) {
        return -1;
    }
    void *star_class = copy_star_class(game);
    if (!star_class) {
        return -1;
    }
    uint8_t storage[0x90];
    uint8_t *name = (uint8_t *)(((uintptr_t)storage + 15) & ~(uintptr_t)15);
    memset(name, 0, 0x80);
    *(void **)(name + 0x00) = g_bind.name_header;
    *(uint64_t *)(name + 0x30) = 0xF;
    *(void **)(name + 0x40) = g_bind.name_tail;
    CreateStarFn create = (CreateStarFn)g_bind.create_star;
    void *object = create(game, name, star_class);
    if (!plausible(object)) {
        return -1;
    }
    uint32_t id = *(uint32_t *)((uint8_t *)object + g_bind.object_id);
    if (id == 0 || (id & g_bind.id_mask) == g_bind.id_mask || galactic_from_id(id) != object) {
        return -1;
    }
    int32_t count = *(int32_t *)((uint8_t *)game + g_bind.system_array + g_bind.array_count);
    uint32_t *ids = *(uint32_t **)((uint8_t *)game + g_bind.system_array + g_bind.array_data);
    if (count < 0 || count > 4096 || (count > 0 && !plausible(ids))) {
        return -1;
    }
    for (int index = 0; index < count; index++) {
        if (ids[index] == id) {
            write_coord(object, x, y);
            return index;
        }
    }
    write_coord(object, x, y);
    return append_system_id(game, id);
}

static int edge_same(const MapEdge *list, int count, int from, int to) {
    if (from > to) {
        int swap = from;
        from = to;
        to = swap;
    }
    for (int i = 0; i < count; i++) {
        if (list[i].from == from && list[i].to == to) {
            return 1;
        }
    }
    return 0;
}

static void offer_map(int *homes, int empire_count) {
    if (g_shown || !homes || empire_count < 1 || empire_count > 200) {
        if (!g_shown) {
            log_line("start pick skipped");
        }
        return;
    }
    int humans = 0;
    if (g_bind.have_humans && g_bind.human_count) {
        humans = ((HumanFn)g_bind.human_count)();
        if (humans < 0) humans = 0;
        if (humans > empire_count) humans = empire_count;
    } else {
        log_line("human labels stayed off");
    }
    if (humans < 1) {
        log_line("start pick skipped, no human");
        return;
    }
    void *game = g_bind.game_state ? *(void **)g_bind.game_state : NULL;
    if (!plausible(game)) {
        log_line("start pick skipped, no game");
        return;
    }
    int32_t system_count = *(int32_t *)((uint8_t *)game + g_bind.system_array + g_bind.array_count);
    uint32_t *ids = *(uint32_t **)((uint8_t *)game + g_bind.system_array + g_bind.array_data);
    if (!plausible(ids) || system_count < 2 || system_count > 4096) {
        log_line("start pick skipped, bad system list");
        return;
    }
    for (int index = 0; index < empire_count; index++) {
        if (homes[index] < 0 || homes[index] >= system_count) {
            log_line("start pick skipped, bad home index");
            return;
        }
    }

    MapModel model;
    memset(&model, 0, sizeof(model));
    model.stars = (MapStar *)calloc((size_t)system_count, sizeof(MapStar));
    model.empires = (MapEmpire *)calloc((size_t)empire_count, sizeof(MapEmpire));
    int *before = (int *)calloc((size_t)empire_count, sizeof(int));
    if (!model.stars || !model.empires || !before) {
        free(model.stars);
        free(model.empires);
        free(before);
        log_line("start pick skipped");
        return;
    }
    model.star_count = system_count;
    model.base_count = system_count;
    int64_t min_x = 0, max_x = 0, min_y = 0, max_y = 0;
    int visible = 0;
    int lane_capped = 0;
    for (int index = 0; index < system_count; index++) {
        MapStar *star = &model.stars[index];
        star->index = index;
        void *object = galactic_from_id(ids[index]);
        int64_t x = 0;
        int64_t y = 0;
        if (!object || !read_coord(object, &x, &y)) {
            star->flags = 4;
            continue;
        }
        star->x = (double)x;
        star->y = (double)y;
        star->ox = star->x;
        star->oy = star->y;
        if (!visible) {
            min_x = max_x = (int64_t)star->x;
            min_y = max_y = (int64_t)star->y;
        }
        if (x < min_x) min_x = x;
        if (x > max_x) max_x = x;
        if (y < min_y) min_y = y;
        if (y > max_y) max_y = y;
        visible++;
        if (!g_bind.have_lanes) {
            continue;
        }
        int32_t lanes = *(int32_t *)((uint8_t *)object + g_bind.hyperlanes + g_bind.array_count);
        uint8_t *data = *(uint8_t **)((uint8_t *)object + g_bind.hyperlanes + g_bind.array_data);
        if (!plausible(data) || lanes <= 0) {
            continue;
        }
        if (lanes > 64) {
            if (!lane_capped) {
                log_line("start lane count capped");
                lane_capped = 1;
            }
            lanes = 64;
        }
        for (int lane = 0; lane < lanes; lane++) {
            uint32_t other_id =
                *(uint32_t *)(data + (size_t)lane * (size_t)g_bind.lane_stride + (size_t)g_bind.lane_other);
            if (other_id == 0) {
                continue;
            }
            int other = -1;
            for (int system = 0; system < system_count; system++) {
                if (ids[system] == other_id) {
                    other = system;
                    break;
                }
            }
            push_edge(&model.edges, &model.edge_count, &model.edge_cap, index, other);
        }
    }
    if (visible < 2 || ((max_x - min_x) < 32768 && (max_y - min_y) < 32768)) {
        log_line("start pick skipped, stars have no spread");
        free(model.stars);
        free(model.edges);
        free(model.empires);
        free(before);
        return;
    }
    if (model.edge_count > 1) {
        for (int i = 0; i < model.edge_count; i++) {
            for (int j = i + 1; j < model.edge_count; j++) {
                int less = model.edges[j].from < model.edges[i].from ||
                           (model.edges[j].from == model.edges[i].from && model.edges[j].to < model.edges[i].to);
                if (less) {
                    MapEdge swap = model.edges[i];
                    model.edges[i] = model.edges[j];
                    model.edges[j] = swap;
                }
            }
        }
        int unique = 1;
        for (int i = 1; i < model.edge_count; i++) {
            if (model.edges[i].from == model.edges[unique - 1].from &&
                model.edges[i].to == model.edges[unique - 1].to) {
                continue;
            }
            model.edges[unique++] = model.edges[i];
        }
        model.edge_count = unique;
    }
    model.original_count = model.edge_count;
    if (model.edge_count) {
        model.original = (MapEdge *)malloc((size_t)model.edge_count * sizeof(MapEdge));
        if (model.original) {
            memcpy(model.original, model.edges, (size_t)model.edge_count * sizeof(MapEdge));
        }
    }
    model.empire_count = empire_count;
    for (int index = 0; index < empire_count; index++) {
        model.empires[index].slot = index;
        model.empires[index].home = homes[index];
        model.empires[index].human = index < humans;
        before[index] = homes[index];
    }
    log_fmt("start map %d stars %d lanes %d empires", system_count, model.edge_count, empire_count);
    int shown = startmap_show(&model);
    if (!shown) {
        log_line("start map did not open");
        free(model.stars);
        free(model.edges);
        free(model.original);
        free(model.empires);
        free(before);
        return;
    }
    g_shown = 1;
    if (model.kept) {
        log_line("start pick kept original");
        free(model.stars);
        free(model.edges);
        free(model.original);
        free(model.empires);
        free(before);
        return;
    }

    int moved = 0;
    int added = 0;
    for (int index = 0; index < model.star_count; index++) {
        if (model.stars[index].deleted) {
            continue;
        }
        if (model.stars[index].added) {
            added++;
        } else if (round_ll(model.stars[index].x) != round_ll(model.stars[index].ox) ||
                   round_ll(model.stars[index].y) != round_ll(model.stars[index].oy)) {
            moved++;
        }
    }
    int *place = (int *)malloc((size_t)model.star_count * sizeof(int));
    if (place) {
        for (int index = 0; index < model.star_count; index++) {
            place[index] = index < model.base_count ? index : -1;
        }
    }
    if (moved) {
        log_line("start star move stayed off");
    }
    if (added && (!g_bind.have_create || !place)) {
        log_line("start star add stayed off");
    } else if (added && !copy_star_class(game)) {
        log_line("start star add skipped, no class");
    } else if (added) {
        for (int index = model.base_count; index < model.star_count; index++) {
            if (!model.stars[index].added || model.stars[index].deleted) {
                continue;
            }
            int slot = create_added_star(game, (int64_t)round_ll(model.stars[index].x),
                                         (int64_t)round_ll(model.stars[index].y));
            if (slot < 0) {
                log_line("start star add failed");
                continue;
            }
            place[index] = slot;
            log_fmt("start star add %d", slot, 0, 0);
        }
    }

    MapEdge *lane_add = NULL;
    MapEdge *lane_remove = NULL;
    int add_count = 0, add_cap = 0, remove_count = 0, remove_cap = 0;
    int kept_new = 0;
    int bad_lane = 0;
    for (int i = 0; i < model.edge_count; i++) {
        int from = model.edges[i].from;
        int to = model.edges[i].to;
        if (from < 0 || to < 0 || from >= model.star_count || to >= model.star_count) {
            bad_lane++;
            continue;
        }
        if (model.stars[from].deleted || model.stars[to].deleted) {
            continue;
        }
        int from_at = place ? place[from] : (from < model.base_count ? from : -1);
        int to_at = place ? place[to] : (to < model.base_count ? to : -1);
        if (from_at < 0 || to_at < 0) {
            if (from >= model.base_count || to >= model.base_count) {
                kept_new++;
            }
            continue;
        }
        if (!edge_same(model.original, model.original_count, from, to)) {
            push_edge(&lane_add, &add_count, &add_cap, from_at, to_at);
        }
    }
    for (int i = 0; i < model.original_count; i++) {
        int from = model.original[i].from;
        int to = model.original[i].to;
        if (from < 0 || to < 0 || from >= model.star_count || to >= model.star_count) {
            bad_lane++;
            continue;
        }
        if (model.stars[from].deleted || model.stars[to].deleted) {
            continue;
        }
        int from_at = place ? place[from] : from;
        int to_at = place ? place[to] : to;
        if (from_at < 0 || to_at < 0) {
            continue;
        }
        if (!edge_same(model.edges, model.edge_count, from, to)) {
            push_edge(&lane_remove, &remove_count, &remove_cap, from_at, to_at);
        }
    }
    if (kept_new) {
        log_fmt("start lane kept, added star %d", kept_new, 0, 0);
    }
    if (bad_lane) {
        log_fmt("start lane skipped %d", bad_lane, 0, 0);
    }
    if ((add_count || remove_count) && !g_bind.have_lanes) {
        log_line("start lanes stayed off");
    } else if (g_bind.have_lanes && (add_count || remove_count)) {
        ids = *(uint32_t **)((uint8_t *)game + g_bind.system_array + g_bind.array_data);
        system_count = *(int32_t *)((uint8_t *)game + g_bind.system_array + g_bind.array_count);
        apply_lanes(ids, system_count, lane_remove, remove_count, 1);
        apply_lanes(ids, system_count, lane_add, add_count, 0);
        log_fmt("start lanes %d added %d removed", add_count, remove_count, 0);
    }

    int *doomed = (int *)calloc((size_t)model.base_count, sizeof(int));
    int doomed_count = 0;
    for (int index = 0; index < model.star_count && index < model.base_count; index++) {
        if (!model.stars[index].deleted) {
            continue;
        }
        if (doomed && doomed_count < model.base_count) {
            doomed[doomed_count++] = index;
        }
    }
    if (doomed_count && !g_bind.have_lanes) {
        log_line("start star delete stayed off");
        doomed_count = 0;
    }
    for (int i = 0; i < doomed_count; i++) {
        for (int j = i + 1; j < doomed_count; j++) {
            if (doomed[j] > doomed[i]) {
                int swap = doomed[i];
                doomed[i] = doomed[j];
                doomed[j] = swap;
            }
        }
    }
    int deleted_count = 0;
    int *deleted = (int *)calloc((size_t)(doomed_count ? doomed_count : 1), sizeof(int));
    for (int i = 0; i < doomed_count; i++) {
        int listed = doomed[i];
        int blocked = 0;
        for (int empire = 0; empire < empire_count; empire++) {
            if (model.empires[empire].home == listed) {
                blocked = 1;
            }
        }
        if (blocked || !delete_star(game, listed)) {
            log_line("start star delete skipped");
            continue;
        }
        if (deleted) {
            deleted[deleted_count] = listed;
        }
        deleted_count++;
        log_fmt("start star delete %d", listed, 0, 0);
    }

    ids = *(uint32_t **)((uint8_t *)game + g_bind.system_array + g_bind.array_data);
    system_count = *(int32_t *)((uint8_t *)game + g_bind.system_array + g_bind.array_count);
    int changed = 0;
    for (int index = 0; index < empire_count; index++) {
        int chosen = model.empires[index].home;
        int mapped = -1;
        if (chosen >= model.base_count) {
            int slot = place && chosen < model.star_count ? place[chosen] : -1;
            if (slot >= 0) {
                mapped = slot - deleted_count;
            } else {
                log_line("start home kept, added star");
                mapped = remap_index(before[index], model.base_count, deleted, deleted_count);
            }
        } else {
            mapped = remap_index(chosen, model.base_count, deleted, deleted_count);
        }
        if (mapped < 0 || !plausible(ids) || mapped >= system_count || !galactic_from_id(ids[mapped])) {
            int fallback = remap_index(before[index], model.base_count, deleted, deleted_count);
            if (fallback >= 0 && plausible(ids) && fallback < system_count && galactic_from_id(ids[fallback])) {
                homes[index] = fallback;
            }
            log_line("start home skipped");
            continue;
        }
        if (mapped == homes[index]) {
            continue;
        }
        log_fmt("start empire %d system %d was %d", index, mapped, homes[index]);
        homes[index] = mapped;
        changed++;
    }
    if (!changed && !add_count && !remove_count && !deleted_count && !moved && !added) {
        log_line("start pick kept original");
    }
    free(lane_add);
    free(lane_remove);
    free(doomed);
    free(deleted);
    free(place);
    free(model.stars);
    free(model.edges);
    free(model.original);
    free(model.empires);
    free(before);
}

// A home on a star added in offer_map crashes until the planet lists grow.
// win/NEW-STAR-HOME.md is the Windows port of the Mac fix. Do that before
// changing this hook. This function does not receive the galaxy metadata.
STARTMAP_NOINLINE static void hooked_reorder(unsigned mode, int *homes, int count, void *random,
                                            void *clusters) {
    g_reorder(mode, homes, count, random, clusters);
    offer_map(homes, count);
}

STARTMAP_NOINLINE static void hooked_static(void *random, void *meta, void *parts) {
    if (!g_shown && plausible(meta)) {
        int *homes = *(int **)((uint8_t *)meta + g_bind.array_data);
        int count = *(int *)((uint8_t *)meta + g_bind.array_count);
        if (plausible(homes) && count > 0 && count <= 200) {
            offer_map(homes, count);
        }
    }
    g_static(random, meta, parts);
}

static void install_hooks(void) {
    void *reorder_tramp = make_tramp(g_bind.reorder, g_bind.steal_reorder);
    void *static_tramp = NULL;
    if (g_bind.have_static && g_bind.static_empires && g_bind.steal_static >= 14) {
        static_tramp = make_tramp(g_bind.static_empires, g_bind.steal_static);
    }
    if (!g_tramp_page) {
        log_line("stayed out: hook page");
        return;
    }
    DWORD old = 0;
    if (!VirtualProtect(g_tramp_page, 4096, PAGE_EXECUTE_READ, &old)) {
        log_line("stayed out: hook page");
        return;
    }
    if (!reorder_tramp || !patch_site(g_bind.reorder, (void *)hooked_reorder, g_bind.steal_reorder)) {
        log_line("stayed out: reorder hook");
        return;
    }
    g_reorder = (ReorderFn)reorder_tramp;
    if (static_tramp && patch_site(g_bind.static_empires, (void *)hooked_static, g_bind.steal_static)) {
        g_static = (StaticFn)static_tramp;
    } else if (g_bind.have_static) {
        log_line("static hook stayed off");
        g_bind.have_static = 0;
    }
    log_line("start map ready");
}

__declspec(dllexport) const char *StellarisStartingMapMod(void) {
    return "StellarisStartingMap.mod";
}

__declspec(dllexport) void StartmapInit(void) {
    static volatile LONG started = 0;
    if (InterlockedCompareExchange(&started, 1, 0) != 0) {
        return;
    }
    g_log_path[0] = 0;
    if (!dll_log_path(g_dll)) {
        wcscpy(g_log_path, L"Z:\\tmp\\stellaris-win.log");
    }
    FILE *file = _wfopen(g_log_path, L"w");
    if (file) {
        fclose(file);
    }
    char path[MAX_PATH];
    uintptr_t game = 0;
    if (!exe_from_peb(path, MAX_PATH, &game) || !game) {
        log_line("stayed out: game path");
        return;
    }
    memset(&g_bind, 0, sizeof(g_bind));
    if (!startmap_bind(path, game, NULL, &g_bind)) {
        char line[200];
        snprintf(line, sizeof(line), "stayed out: %s", startmap_bind_reason());
        log_line(line);
        return;
    }
    install_hooks();
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_dll = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}
