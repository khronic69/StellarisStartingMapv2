// Galaxy map. Functions and field offsets come from bind.c at launch.
// install.command loads this through Steam's Play button.
// The right-click menu is not linked.

#import "bind.h"
#import "galaxy.h"

#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#import <pthread.h>
#import <setjmp.h>
#import <signal.h>
#import <spawn.h>
#import <stdatomic.h>
#import <stddef.h>
#import <stdint.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>
#import <sys/types.h>
#import <sys/wait.h>
#import <unistd.h>

extern char **environ;

// Offsets recovered at launch. The names are the fields the map already used.
#define kSystemArray (g_bind.system_array)
#define kSystemIds (g_bind.system_array + g_bind.array_data)
#define kSystemCount (g_bind.system_array + g_bind.array_count)
#define kCoord (g_bind.coord)
#define kHyperlanes (g_bind.hyperlanes)
#define kStarClass (g_bind.star_class)

typedef void (*ReorderFn)(unsigned, int *, int, void *, void *);
typedef void (*StaticInitFn)(void *, void *, void *);
typedef int (*HumanFn)(void *);
typedef void (*AddLaneFn)(void *, void *);
typedef void (*RemoveLaneFn)(void *, uint32_t *);
typedef void (*FrameFn)(void *, int);
typedef void (*FallenGenFn)(void *, void *, void *, void *);
typedef int (*FindSuitableFn)(void *, void *);
typedef void *(*SystemOwnerFn)(void *);
typedef int (*IsFallenFn)(void *);
typedef void (*NameCtorFn)(void *, const char *, int);
typedef void (*NameDtorFn)(void *);
typedef void *(*CreateStarFn)(void *, void *, void *);
typedef void (*SetCoordFn)(void *, int64_t *, int64_t *, int);
typedef uint32_t *(*InsertRefFn)(void *, int, uint32_t *);

static ReorderFn g_reorder;
static StaticInitFn g_static_empires;
static FallenGenFn g_fallen;
static FindSuitableFn g_find_suitable;
static int g_fe_child;
static int g_fe_recalc;
static int g_fe_recalc_gen;
static int g_fe_override[16];
static int g_fe_call;
static int g_fe_natural[16];
static int g_fe_used[16];
static int g_fe_natural_count;
static jmp_buf g_fe_resume;
static int g_fe_can_resume;
static pid_t g_recalc_pid = -1;
static int g_recalc_gen_seen = -1;
static FrameFn g_frame;
static int g_holes_on;

static void *galactic_from_id(uint32_t id) {
    if (id == 0) {
        return NULL;
    }
    void *db = g_bind.galactic_db ? *(void **)g_bind.galactic_db : NULL;
    if (!db) {
        return NULL;
    }
    uint32_t index = id & g_bind.id_mask;
    uint32_t count = *(uint32_t *)((uint8_t *)db + g_bind.db_count);
    if (index >= count || g_bind.entry_stride <= 0) {
        return NULL;
    }
    uint8_t *entries = *(uint8_t **)((uint8_t *)db + g_bind.db_entries);
    if (!entries) {
        return NULL;
    }
    void *object = *(void **)(entries + (size_t)index * (size_t)g_bind.entry_stride + (size_t)g_bind.db_object);
    if (!object || *(uint32_t *)((uint8_t *)object + g_bind.object_id) != id) {
        return NULL;
    }
    return object;
}

static int human_owner_count(void) {
    void *game = *(void **)g_bind.game_state;
    if (!game) {
        return 0;
    }
    int32_t count = *(int32_t *)((uint8_t *)game + g_bind.human_count);
    void *humans = *(void **)((uint8_t *)game + g_bind.human_data);
    if (!humans || count <= 0 || count > 32 || g_bind.human_stride <= 0) {
        return 0;
    }
    HumanFn should_own = (HumanFn)g_bind.human_owner;
    int owners = 0;
    for (int index = 0; index < count; index++) {
        owners += should_own((uint8_t *)humans + (size_t)index * (size_t)g_bind.human_stride) ? 1 : 0;
    }
    return owners;
}

static int startmap_path(char *out, size_t size) {
    const char *path = "/Users/nowon/stellaris-start-map/startmap";
    if (strlen(path) + 1 > size) {
        return 0;
    }
    memcpy(out, path, strlen(path) + 1);
    return access(path, X_OK) == 0;
}

static char **env_without_insert(void) {
    int count = 0;
    while (environ[count]) {
        count++;
    }
    char **copy = (char **)calloc((size_t)count + 1, sizeof(char *));
    if (!copy) {
        return NULL;
    }
    int used = 0;
    for (int index = 0; index < count; index++) {
        if (strncmp(environ[index], "DYLD_INSERT_LIBRARIES=", 22) == 0) {
            continue;
        }
        copy[used++] = environ[index];
    }
    copy[used] = NULL;
    return copy;
}

struct StartPair {
    int from, to;
};

struct StarMove {
    int index;
    int64_t x, y;
};

static int start_pair_cmp(const void *va, const void *vb) {
    const struct StartPair *left = (const struct StartPair *)va;
    const struct StartPair *right = (const struct StartPair *)vb;
    if (left->from != right->from) {
        return left->from < right->from ? -1 : 1;
    }
    if (left->to != right->to) {
        return left->to < right->to ? -1 : 1;
    }
    return 0;
}

static int plausible_ptr(const void *ptr) {
    uintptr_t value = (uintptr_t)ptr;
    return value > 0x100000000ULL && value < 0x800000000000ULL && (value & 7) == 0;
}

// Copy a short printable CString. Long strings use the heap pointer.
static int copy_text(const void *text, char *out, int cap) {
    if (out && cap > 0) {
        out[0] = 0;
    }
    if (!out || cap < 2 || !plausible_ptr(text)) {
        return 0;
    }
    const uint8_t *bytes = (const uint8_t *)text;
    uint64_t mark = *(const uint64_t *)(bytes + 16);
    const char *src;
    size_t len;
    if (mark & (1ULL << 63)) {
        src = *(const char *const *)bytes;
        len = *(const uint64_t *)(bytes + 8);
        if (!plausible_ptr(src)) {
            return 0;
        }
    } else {
        src = (const char *)bytes;
        len = bytes[0x17];
    }
    if (len == 0 || len > 160) {
        return 0;
    }
    for (size_t index = 0; index < len; index++) {
        unsigned char ch = (unsigned char)src[index];
        if (ch < 32 || ch > 126) {
            return 0;
        }
    }
    if ((int)len >= cap) {
        len = (size_t)cap - 1;
    }
    memcpy(out, src, len);
    out[len] = 0;
    return 1;
}

static void pretty_copy(const char *in, char *out, int cap) {
    if (!out || cap < 2) {
        return;
    }
    out[0] = 0;
    if (!in || !in[0]) {
        return;
    }
    const char *source = in;
    static const char *prefixes[] = {"origin_", "auth_", "gov_", "pc_"};
    for (int index = 0; index < 4; index++) {
        size_t prefix = strlen(prefixes[index]);
        if (strncmp(source, prefixes[index], prefix) == 0) {
            source += prefix;
            break;
        }
    }
    size_t length = strlen(source);
    static const char suffix[] = "_system_initializer";
    if (length > sizeof(suffix) - 1 &&
        strcmp(source + length - (sizeof(suffix) - 1), suffix) == 0) {
        length -= sizeof(suffix) - 1;
    }
    int used = 0;
    for (size_t index = 0; index < length && used < cap - 1; index++) {
        char ch = source[index];
        out[used++] = ch == '_' ? ' ' : ch;
    }
    out[used] = 0;
}

static void sanitize_line(char *text) {
    if (!text) {
        return;
    }
    for (char *cursor = text; *cursor; cursor++) {
        if (*cursor == '\t' || *cursor == '\n' || *cursor == '\r') {
            *cursor = ' ';
        }
    }
}

static void push_edge(struct StartPair **edges, int *edge_count, int *edge_cap, int from, int to) {
    if (from < 0 || to < 0 || from == to || *edge_count >= 16000) {
        return;
    }
    if (from > to) {
        int swap = from;
        from = to;
        to = swap;
    }
    if (*edge_count == *edge_cap) {
        int next_cap = *edge_cap ? *edge_cap * 2 : 256;
        struct StartPair *grown = (struct StartPair *)realloc(*edges, (size_t)next_cap * sizeof(struct StartPair));
        if (!grown) {
            return;
        }
        *edges = grown;
        *edge_cap = next_cap;
    }
    (*edges)[*edge_count].from = from;
    (*edges)[*edge_count].to = to;
    (*edge_count)++;
}

static int lane_has(void *object, uint32_t other_id) {
    int32_t lanes = *(int32_t *)((uint8_t *)object + kHyperlanes + g_bind.array_count);
    uint8_t *data = *(uint8_t **)((uint8_t *)object + kHyperlanes + g_bind.array_data);
    if (!plausible_ptr(data) || lanes <= 0) {
        return 0;
    }
    if (lanes > 256) {
        lanes = 256;
    }
    for (int lane = 0; lane < lanes; lane++) {
        if (*(uint32_t *)(data + (size_t)lane * (size_t)g_bind.lane_stride + (size_t)g_bind.lane_other) == other_id) {
            return 1;
        }
    }
    return 0;
}

// One game call links a single direction. Both ends are updated.
static void apply_start_lanes(uint32_t *ids, int system_count, struct StartPair *removes, int remove_count,
                              struct StartPair *adds, int add_count) {
    AddLaneFn add = (AddLaneFn)g_bind.add_hyperlane;
    RemoveLaneFn remove = (RemoveLaneFn)g_bind.remove_hyperlane;
    int added = 0;
    int removed = 0;
    for (int pass = 0; pass < 2; pass++) {
        struct StartPair *list = pass == 0 ? removes : adds;
        int count = pass == 0 ? remove_count : add_count;
        for (int index = 0; index < count; index++) {
            int from = list[index].from;
            int to = list[index].to;
            if (from < 0 || to < 0 || from >= system_count || to >= system_count || from == to) {
                cheat_log("start lane skipped");
                continue;
            }
            void *left = galactic_from_id(ids[from]);
            void *right = galactic_from_id(ids[to]);
            if (!left || !right) {
                cheat_log("start lane skipped");
                continue;
            }
            uint32_t left_id = *(uint32_t *)((uint8_t *)left + g_bind.object_id);
            uint32_t right_id = *(uint32_t *)((uint8_t *)right + g_bind.object_id);
            char line[80];
            if (pass == 0) {
                if (lane_has(left, right_id)) {
                    remove(left, &right_id);
                }
                if (lane_has(right, left_id)) {
                    remove(right, &left_id);
                }
                if (lane_has(left, right_id) || lane_has(right, left_id)) {
                    snprintf(line, sizeof(line), "start lane remove missed %d %d", from, to);
                } else {
                    removed++;
                    snprintf(line, sizeof(line), "start lane remove %d %d", from, to);
                }
            } else {
                if (!lane_has(left, right_id)) {
                    add(left, right);
                }
                if (!lane_has(right, left_id)) {
                    add(right, left);
                }
                if (!lane_has(left, right_id) || !lane_has(right, left_id)) {
                    snprintf(line, sizeof(line), "start lane missing %d %d", from, to);
                } else {
                    added++;
                    snprintf(line, sizeof(line), "start lane add %d %d", from, to);
                }
            }
            cheat_log(line);
        }
    }
    char note[96];
    snprintf(note, sizeof(note), "start lanes %d added %d removed", added, removed);
    cheat_log(note);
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

static void move_star(void *object, int64_t x, int64_t y) {
    x = clamp_fixed(x);
    y = clamp_fixed(y);
    SetCoordFn set_coord = (SetCoordFn)g_bind.set_coord;
    set_coord((uint8_t *)object + kCoord, &x, &y, 1);
}

// CreateNewStar does not put the new id on the system list. The list insert does that.
static void *create_star(void *game, int64_t x, int64_t y) {
    int32_t count = *(int32_t *)((uint8_t *)game + kSystemCount);
    uint32_t *ids = *(uint32_t **)((uint8_t *)game + kSystemIds);
    if (!ids || count < 1 || count > 4096) {
        return NULL;
    }
    void *star_class = NULL;
    for (int index = 0; index < count; index++) {
        void *object = galactic_from_id(ids[index]);
        if (!object) {
            continue;
        }
        void *candidate = *(void **)((uint8_t *)object + kStarClass);
        if (plausible_ptr(candidate)) {
            star_class = candidate;
            break;
        }
    }
    if (!star_class) {
        cheat_log("start star add skipped, no class");
        return NULL;
    }
    __attribute__((aligned(16))) unsigned char name[0x80];
    memset(name, 0, sizeof(name));
    NameCtorFn ctor = (NameCtorFn)g_bind.name_ctor;
    NameDtorFn dtor = (NameDtorFn)g_bind.name_dtor;
    CreateStarFn create = (CreateStarFn)g_bind.create_star;
    // GenerateStars default-constructs an empty name. A filled-in name
    // skips the later random star name.
    ctor(name, "", 0);
    void *object = create(game, name, star_class);
    dtor(name);
    if (!plausible_ptr(object)) {
        cheat_log("start star add failed");
        return NULL;
    }
    uint32_t id = *(uint32_t *)((uint8_t *)object + g_bind.object_id);
    if (id == 0 || (id & g_bind.id_mask) == g_bind.id_mask || galactic_from_id(id) != object) {
        cheat_log("start star add failed");
        return NULL;
    }
    count = *(int32_t *)((uint8_t *)game + kSystemCount);
    for (int index = 0; index < count; index++) {
        uint32_t *live = *(uint32_t **)((uint8_t *)game + kSystemIds);
        if (live && live[index] == id) {
            move_star(object, x, y);
            return object;
        }
    }
    move_star(object, x, y);
    InsertRefFn insert = (InsertRefFn)g_bind.insert_ref;
    insert((uint8_t *)game + kSystemArray, count, &id);
    return object;
}

// Moving a star leaves the saved lane length stale. Drop the lane and add it back.
static void refresh_star_lanes(void *object) {
    int32_t lanes = *(int32_t *)((uint8_t *)object + kHyperlanes + g_bind.array_count);
    uint8_t *data = *(uint8_t **)((uint8_t *)object + kHyperlanes + g_bind.array_data);
    if (!plausible_ptr(data) || lanes <= 0) {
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
    AddLaneFn add = (AddLaneFn)g_bind.add_hyperlane;
    RemoveLaneFn remove = (RemoveLaneFn)g_bind.remove_hyperlane;
    uint32_t left_id = *(uint32_t *)((uint8_t *)object + g_bind.object_id);
    for (int lane = 0; lane < count; lane++) {
        void *right = galactic_from_id(others[lane]);
        if (!right || right == object) {
            continue;
        }
        uint32_t right_id = *(uint32_t *)((uint8_t *)right + g_bind.object_id);
        if (lane_has(object, right_id)) {
            remove(object, &right_id);
        }
        if (lane_has(right, left_id)) {
            remove(right, &left_id);
        }
        add(object, right);
        add(right, object);
    }
}

// A CPdxArray of uint32 ids. Capacity stays. The slot is not freed.
static void splice_u32(uint8_t *array, uint32_t id) {
    if (!array) {
        return;
    }
    int32_t count = *(int32_t *)(array + g_bind.array_count);
    uint32_t *data = *(uint32_t **)(array + g_bind.array_data);
    if (!plausible_ptr(data) || count <= 0 || count > 4096) {
        return;
    }
    int write = 0;
    for (int index = 0; index < count; index++) {
        if (data[index] != id) {
            data[write++] = data[index];
        }
    }
    *(int32_t *)(array + g_bind.array_count) = write;
}

static void splice_index(uint8_t *array, int index) {
    int32_t count = *(int32_t *)(array + g_bind.array_count);
    uint32_t *data = *(uint32_t **)(array + g_bind.array_data);
    if (!plausible_ptr(data) || index < 0 || index >= count || count > 4096) {
        return;
    }
    if (index + 1 < count) {
        memmove(data + index, data + index + 1, (size_t)(count - index - 1) * sizeof(uint32_t));
    }
    *(int32_t *)(array + g_bind.array_count) = count - 1;
}

static void drop_star_lanes(void *object) {
    int32_t lanes = *(int32_t *)((uint8_t *)object + kHyperlanes + g_bind.array_count);
    uint8_t *data = *(uint8_t **)((uint8_t *)object + kHyperlanes + g_bind.array_data);
    if (!plausible_ptr(data) || lanes <= 0) {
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
        if (lane_has(object, right_id)) {
            remove(object, &right_id);
        }
        if (lane_has(right, left_id)) {
            remove(right, &left_id);
        }
        if (g_bind.have_neighbors) {
            splice_u32((uint8_t *)right + g_bind.neighbors, left_id);
        }
    }
}

// Neighbor ids are recovered from AddNeighbor. Cluster membership is not, so it is left alone.
static void unlink_neighbors(void *object, uint32_t id) {
    if (!g_bind.have_neighbors) {
        return;
    }
    uint8_t *array = (uint8_t *)object + g_bind.neighbors;
    int32_t count = *(int32_t *)(array + g_bind.array_count);
    uint32_t *data = *(uint32_t **)(array + g_bind.array_data);
    uint32_t others[256];
    int found = 0;
    if (plausible_ptr(data) && count > 0) {
        if (count > 256) {
            count = 256;
        }
        for (int index = 0; index < count; index++) {
            if (data[index] != 0 && data[index] != id) {
                others[found++] = data[index];
            }
        }
    }
    *(int32_t *)(array + g_bind.array_count) = 0;
    for (int index = 0; index < found; index++) {
        void *other = galactic_from_id(others[index]);
        if (!other || other == object) {
            continue;
        }
        splice_u32((uint8_t *)other + g_bind.neighbors, id);
    }
}

static void unlink_clusters(void *object, uint32_t id) {
    (void)object;
    (void)id;
}

static void hide_galactic_slot(uint32_t id) {
    void *db = g_bind.galactic_db ? *(void **)g_bind.galactic_db : NULL;
    if (!db) {
        return;
    }
    uint32_t index = id & g_bind.id_mask;
    uint32_t count = *(uint32_t *)((uint8_t *)db + g_bind.db_count);
    if (index >= count || g_bind.entry_stride <= 0) {
        return;
    }
    uint8_t *entries = *(uint8_t **)((uint8_t *)db + g_bind.db_entries);
    if (!plausible_ptr(entries)) {
        return;
    }
    *(void **)(entries + (size_t)index * (size_t)g_bind.entry_stride + (size_t)g_bind.db_object) = NULL;
}

// The star stays in its database chunk. The map skips a null slot, and the id list drops it.
static int delete_listed_star(void *game, int index) {
    int32_t count = *(int32_t *)((uint8_t *)game + kSystemCount);
    uint32_t *ids = *(uint32_t **)((uint8_t *)game + kSystemIds);
    if (!plausible_ptr(ids) || index < 0 || index >= count || count <= 1) {
        return 0;
    }
    void *object = galactic_from_id(ids[index]);
    if (!object) {
        return 0;
    }
    uint32_t id = *(uint32_t *)((uint8_t *)object + g_bind.object_id);
    drop_star_lanes(object);
    unlink_neighbors(object, id);
    unlink_clusters(object, id);
    hide_galactic_slot(id);
    *(uint32_t *)((uint8_t *)object + g_bind.object_id) = id | g_bind.id_mask;
    splice_index((uint8_t *)game + kSystemArray, index);
    return 1;
}

static int remap_after_deletes(int index, int original_count, const int *deleted, int deleted_count) {
    if (index < 0) {
        return -1;
    }
    if (index < original_count) {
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
    return (original_count - deleted_count) + (index - original_count);
}

struct FallenMark {
    int index;
    int64_t x, y;
    unsigned owner;
};

// The child lets generation reach fallen empires, writes the systems they own, then stops.
static void write_fallen_preview(void) {
    void *game = *(void **)g_bind.game_state;
    if (!game) {
        _exit(1);
    }
    int32_t count = *(int32_t *)((uint8_t *)game + kSystemCount);
    uint32_t *ids = *(uint32_t **)((uint8_t *)game + kSystemIds);
    if (!ids || count < 1 || count > 4096) {
        _exit(1);
    }
    struct FallenMark found_marks[400];
    SystemOwnerFn get_owner = (SystemOwnerFn)g_bind.get_owner;
    IsFallenFn is_fallen = (IsFallenFn)g_bind.is_fallen;
    void *seen_owner[64];
    int seen_count = 0;
    int found = 0;
    for (int index = 0; index < count; index++) {
        void *object = galactic_from_id(ids[index]);
        if (!object) {
            continue;
        }
        void *owner = get_owner(object);
        if (!plausible_ptr(owner) || !is_fallen(owner)) {
            continue;
        }
        unsigned key = 0;
        for (int prior = 0; prior < seen_count; prior++) {
            if (seen_owner[prior] == owner) {
                key = (unsigned)(prior + 1);
                break;
            }
        }
        if (!key && seen_count < 64) {
            seen_owner[seen_count++] = owner;
            key = (unsigned)seen_count;
        }
        found_marks[found].index = index;
        found_marks[found].x = *(int64_t *)((uint8_t *)object + kCoord + g_bind.coord_x);
        found_marks[found].y = *(int64_t *)((uint8_t *)object + kCoord + g_bind.coord_y);
        found_marks[found].owner = key;
        found++;
        if (found >= 400) {
            break;
        }
    }
    const char *part_path = g_fe_recalc ? "/tmp/stellaris-fallen-recalc.txt.part" : "/tmp/stellaris-fallen.txt.part";
    const char *final_path = g_fe_recalc ? "/tmp/stellaris-fallen-recalc.txt" : "/tmp/stellaris-fallen.txt";
    FILE *file = fopen(part_path, "w");
    if (!file) {
        _exit(1);
    }
    if (g_fe_recalc) {
        fprintf(file, "recalc %d %d\n", g_fe_recalc_gen, found);
    } else {
        fprintf(file, "fallen %d\n", found);
    }
    for (int index = 0; index < found; index++) {
        fprintf(file, "%d %lld %lld %u\n", found_marks[index].index, (long long)found_marks[index].x,
                (long long)found_marks[index].y, found_marks[index].owner);
    }
    if (g_fe_recalc) {
        fprintf(file, "calls %d\n", g_fe_natural_count);
        for (int call = 0; call < g_fe_natural_count; call++) {
            int home = g_fe_used[call];
            unsigned owner = 0;
            for (int index = 0; index < found; index++) {
                if (found_marks[index].index == home) {
                    owner = found_marks[index].owner;
                    break;
                }
            }
            fprintf(file, "%d %d %u\n", call, home, owner);
        }
    } else {
        fprintf(file, "homes %d\n", g_fe_natural_count);
        for (int index = 0; index < g_fe_natural_count; index++) {
            fprintf(file, "%d\n", g_fe_natural[index]);
        }
    }
    if (fclose(file) != 0 || rename(part_path, final_path) != 0) {
        _exit(1);
    }
    _exit(0);
}

static void cheat_fallen(void *params, void *random, void *meta, void *parts) {
    g_fallen(params, random, meta, parts);
    if (g_fe_child) {
        write_fallen_preview();
    }
}

// The original call still rolls the home. A chosen star replaces that result.
static int cheat_find_suitable(void *systems, void *context) {
    int natural = g_find_suitable(systems, context);
    if (!g_bind.have_fallen_pin) {
        return natural;
    }
    int call = g_fe_call++;
    if (g_fe_child) {
        int used = natural;
        if (g_fe_natural_count < 16) {
            g_fe_natural[g_fe_natural_count++] = natural;
        }
        if (call >= 0 && call < 16 && g_fe_override[call] >= 0) {
            int index = g_fe_override[call];
            void *game = *(void **)g_bind.game_state;
            int32_t count = game ? *(int32_t *)((uint8_t *)game + kSystemCount) : 0;
            uint32_t *ids = game ? *(uint32_t **)((uint8_t *)game + kSystemIds) : NULL;
            if (plausible_ptr(ids) && index >= 0 && index < count && galactic_from_id(ids[index])) {
                used = index;
            }
        }
        if (call >= 0 && call < 16) {
            g_fe_used[call] = used;
        }
        return used;
    }
    if (call >= 0 && call < 16 && g_fe_override[call] >= 0) {
        int index = g_fe_override[call];
        void *game = *(void **)g_bind.game_state;
        int32_t count = game ? *(int32_t *)((uint8_t *)game + kSystemCount) : 0;
        uint32_t *ids = game ? *(uint32_t **)((uint8_t *)game + kSystemIds) : NULL;
        if (plausible_ptr(ids) && index >= 0 && index < count && galactic_from_id(ids[index])) {
            char line[96];
            snprintf(line, sizeof(line), "fallen home %d system %d was %d", call, index, natural);
            cheat_log(line);
            return index;
        }
        cheat_log("fallen home skipped");
    }
    return natural;
}

static void clear_fallen_overrides(void) {
    for (int index = 0; index < 16; index++) {
        g_fe_override[index] = -1;
    }
    g_fe_call = 0;
    g_fe_natural_count = 0;
}

// The copy keeps generating from the original homes, writes the systems it took, then stops.
// The child calls this and must return from offer_start_pick without freeing.
static pid_t begin_fallen_preview(void) {
    unlink("/tmp/stellaris-fallen.txt");
    unlink("/tmp/stellaris-fallen.txt.part");
    unlink("/tmp/stellaris-fallen.fail");
    unlink("/tmp/stellaris-fallen-pin.txt");
    unlink("/tmp/stellaris-fallen-pin.txt.part");
    unlink("/tmp/stellaris-fallen-recalc.txt");
    unlink("/tmp/stellaris-fallen-recalc.txt.part");
    pid_t preview = fork();
    if (preview == 0) {
        g_fe_child = 1;
        alarm(200);
        return 0;
    }
    if (preview < 0) {
        cheat_log("fallen preview failed");
    }
    return preview;
}

static void stop_fallen_preview(pid_t preview) {
    if (preview <= 0) {
        return;
    }
    kill(preview, SIGKILL);
    int status = 0;
    waitpid(preview, &status, 0);
}

static void write_fallen_fail(void) {
    FILE *file = fopen("/tmp/stellaris-fallen.fail", "w");
    if (!file) {
        return;
    }
    fputs("fail\n", file);
    fclose(file);
}

static int fallen_file_count(void) {
    FILE *file = fopen("/tmp/stellaris-fallen.txt", "r");
    if (!file) {
        return -1;
    }
    char word[32];
    int count = -1;
    if (fscanf(file, "%31s %d", word, &count) != 2 || strcmp(word, "fallen") != 0 || count < 0) {
        count = -1;
    }
    fclose(file);
    return count;
}

// The main thread is inside CTask::Wait while this runs on the worker.
// That wait does not return until generation finishes, and generation
// waits for the map, so the map has to open on the main queue during
// the wait. Opening only after UpdateOneFrame returns never happens,
// and the fallback is a separate window.
static int (*g_real_yield)(void);
static atomic_int g_picker_ready;
static atomic_int g_picker_showing;
static atomic_int g_picker_done;
static atomic_int g_picker_queued;
static atomic_int g_in_frame;
static atomic_int g_clicks_dirty;
static int g_yield_hooked;

extern "C" int present_start_map(const char *map_path, const char *choice_path);
extern "C" void startmap_release_mouse(void);

static void show_picker_window(void) {
    int expected = 1;
    if (!atomic_compare_exchange_strong_explicit(&g_picker_ready, &expected, 0,
                                                memory_order_acq_rel, memory_order_acquire)) {
        return;
    }
    atomic_store_explicit(&g_picker_showing, 1, memory_order_release);
    atomic_store_explicit(&g_clicks_dirty, 1, memory_order_release);
    cheat_log("start map opening in the loading window");
    present_start_map("/tmp/stellaris-start-map.txt", "/tmp/stellaris-start-choice.txt");
    cheat_log("start map closed");
    atomic_store_explicit(&g_picker_done, 1, memory_order_release);
    atomic_store_explicit(&g_picker_showing, 0, memory_order_release);
}

// The galaxy wait calls sched_yield on a worker. The main thread is still
// drawing the load screen, so the window has to open there.
static void request_picker_on_main(void) {
    if (g_fe_child || !atomic_load_explicit(&g_picker_ready, memory_order_acquire)) {
        return;
    }
    if (pthread_main_np() && !atomic_load_explicit(&g_in_frame, memory_order_acquire)) {
        show_picker_window();
        return;
    }
    int expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&g_picker_queued, &expected, 1,
                                                memory_order_acq_rel, memory_order_acquire)) {
        return;
    }
    dispatch_async(dispatch_get_main_queue(), ^{
        atomic_store_explicit(&g_picker_queued, 0, memory_order_release);
        show_picker_window();
    });
}

static int cheat_yield(void) {
    request_picker_on_main();
    return g_real_yield ? g_real_yield() : 0;
}

static void cheat_frame(void *app, int draw) {
    if (!g_fe_child && atomic_load_explicit(&g_picker_showing, memory_order_acquire)) {
        return;
    }
    request_picker_on_main();
    atomic_store_explicit(&g_in_frame, 1, memory_order_release);
    if (g_frame) {
        g_frame(app, draw);
    }
    atomic_store_explicit(&g_in_frame, 0, memory_order_release);
    // The frame after the map pumps input and can stick the mouse again.
    if (!g_fe_child &&
        atomic_exchange_explicit(&g_clicks_dirty, 0, memory_order_acq_rel)) {
        startmap_release_mouse();
    }
}

static void install_yield_hook(void) {
    if (!g_bind.yield_got) {
        cheat_log("yield hook skipped");
        return;
    }
    void **slot = (void **)g_bind.yield_got;
    if (!plausible_ptr(slot)) {
        cheat_log("yield hook skipped");
        return;
    }
    void *current = *slot;
    if (!current) {
        cheat_log("yield hook skipped");
        return;
    }
    if (!cheat_protect_write(slot, sizeof(void *))) {
        cheat_log("yield hook skipped");
        return;
    }
    g_real_yield = (int (*)(void))current;
    atomic_store_explicit((_Atomic uintptr_t *)slot, (uintptr_t)cheat_yield, memory_order_release);
    g_yield_hooked = 1;
    cheat_log("yield hook installed");
}

static void stop_recalc(void) {
    if (g_recalc_pid <= 0) {
        return;
    }
    int status = 0;
    pid_t got = waitpid(g_recalc_pid, &status, WNOHANG);
    if (got == 0) {
        kill(g_recalc_pid, SIGKILL);
        waitpid(g_recalc_pid, &status, 0);
    }
    g_recalc_pid = -1;
}

// A later copy starts from this same generation stack and uses the pinned homes.
// Its placement is the game's own fallen-empire pass, then it exits.
static void maybe_recalc_fallen(void) {
    if (g_fe_child || !g_fe_can_resume) {
        return;
    }
    FILE *file = fopen("/tmp/stellaris-fallen-pin.txt", "r");
    if (!file) {
        return;
    }
    int gen = 0;
    int count = 0;
    if (fscanf(file, "%d %d", &gen, &count) != 2 || count < 0 || count > 16) {
        fclose(file);
        return;
    }
    int homes[16];
    for (int index = 0; index < 16; index++) {
        homes[index] = -1;
    }
    for (int index = 0; index < count; index++) {
        int call = 0;
        int home = -1;
        if (fscanf(file, "%d %d", &call, &home) != 2) {
            fclose(file);
            return;
        }
        if (call >= 0 && call < 16) {
            homes[call] = home;
        }
    }
    fclose(file);
    if (gen == g_recalc_gen_seen) {
        return;
    }
    int any = 0;
    for (int index = 0; index < 16; index++) {
        if (homes[index] >= 0) {
            any = 1;
        }
    }
    if (g_recalc_pid > 0) {
        int status = 0;
        pid_t got = waitpid(g_recalc_pid, &status, WNOHANG);
        if (got == 0) {
            return;
        }
        g_recalc_pid = -1;
    }
    g_recalc_gen_seen = gen;
    if (!any) {
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        cheat_log("fallen recalc failed");
        return;
    }
    if (pid == 0) {
        g_fe_child = 1;
        g_fe_recalc = 1;
        g_fe_recalc_gen = gen;
        g_fe_call = 0;
        g_fe_natural_count = 0;
        for (int index = 0; index < 16; index++) {
            g_fe_override[index] = homes[index];
            g_fe_used[index] = -1;
        }
        alarm(200);
        longjmp(g_fe_resume, 1);
    }
    g_recalc_pid = pid;
    cheat_log("fallen recalc running");
}

// The map window stays up while the copy places fallen empires.
// Kill that copy when the window closes, or after three minutes.
static void wait_for_map(pid_t map_pid, pid_t preview) {
    int preview_done = preview <= 0;
    int ticks = 0;
    for (;;) {
        if (!preview_done) {
            int preview_status = 0;
            pid_t preview_got = waitpid(preview, &preview_status, WNOHANG);
            if (preview_got == preview) {
                preview_done = 1;
                int systems = -1;
                if (WIFEXITED(preview_status) && WEXITSTATUS(preview_status) == 0) {
                    systems = fallen_file_count();
                }
                if (systems < 0) {
                    write_fallen_fail();
                    cheat_log("fallen preview failed");
                } else {
                    char note[80];
                    snprintf(note, sizeof(note), "fallen preview %d systems", systems);
                    cheat_log(note);
                }
            } else if (ticks >= 1800) {
                stop_fallen_preview(preview);
                write_fallen_fail();
                cheat_log("fallen preview timed out");
                preview_done = 1;
            }
        }
        int map_status = 0;
        pid_t got = waitpid(map_pid, &map_status, WNOHANG);
        if (got == map_pid || got < 0) {
            break;
        }
        maybe_recalc_fallen();
        usleep(100000);
        ticks++;
    }
    if (!preview_done) {
        stop_fallen_preview(preview);
        cheat_log("fallen preview stopped");
    }
    stop_recalc();
}

// Returns 1 after the in-game window closes.
// Returns 0 if the main thread never opened it. The fallen-empire copy is
// left running in that case, unless this wait already reaped it.
static int wait_for_in_game_map(pid_t *preview_io) {
    pid_t preview = preview_io ? *preview_io : -1;
    atomic_store_explicit(&g_picker_queued, 0, memory_order_release);
    atomic_store_explicit(&g_clicks_dirty, 0, memory_order_release);
    atomic_store_explicit(&g_picker_done, 0, memory_order_release);
    atomic_store_explicit(&g_picker_showing, 0, memory_order_release);
    atomic_store_explicit(&g_picker_ready, 1, memory_order_release);
    request_picker_on_main();
    int preview_done = preview <= 0;
    int ticks = 0;
    int opened = 0;
    for (;;) {
        if (!preview_done) {
            int preview_status = 0;
            pid_t preview_got = waitpid(preview, &preview_status, WNOHANG);
            if (preview_got == preview) {
                preview_done = 1;
                if (preview_io) {
                    *preview_io = -1;
                }
                int systems = -1;
                if (WIFEXITED(preview_status) && WEXITSTATUS(preview_status) == 0) {
                    systems = fallen_file_count();
                }
                if (systems < 0) {
                    write_fallen_fail();
                    cheat_log("fallen preview failed");
                } else {
                    char note[80];
                    snprintf(note, sizeof(note), "fallen preview %d systems", systems);
                    cheat_log(note);
                }
            } else if (ticks >= 1800) {
                stop_fallen_preview(preview);
                if (preview_io) {
                    *preview_io = -1;
                }
                write_fallen_fail();
                cheat_log("fallen preview timed out");
                preview_done = 1;
            }
        }
        if (atomic_load_explicit(&g_picker_showing, memory_order_acquire)) {
            opened = 1;
        }
        if (atomic_load_explicit(&g_picker_done, memory_order_acquire)) {
            break;
        }
        if (!opened && ticks >= 50) {
            int expected = 1;
            if (atomic_compare_exchange_strong_explicit(&g_picker_ready, &expected, 0,
                                                        memory_order_acq_rel, memory_order_acquire)) {
                cheat_log("start map did not open in the game");
                return 0;
            }
            opened = 1;
        }
        maybe_recalc_fallen();
        usleep(100000);
        ticks++;
    }
    if (!preview_done) {
        stop_fallen_preview(preview);
        cheat_log("fallen preview stopped");
    }
    stop_recalc();
    if (preview_io) {
        *preview_io = -1;
    }
    return 1;
}

// homes[] are star indexes into the galactic-object id list.
// Swapping one before the empire is built puts that homeworld there.
static void offer_start_pick(int *homes, int empire_count, void *meta, int preview_fallen) {
    g_fe_can_resume = 0;
    g_fe_recalc = 0;
    g_recalc_pid = -1;
    g_recalc_gen_seen = -1;
    clear_fallen_overrides();
    if (!homes || empire_count < 1 || empire_count > 200) {
        cheat_log("start pick skipped");
        return;
    }
    int humans = human_owner_count();
    if (humans < 1) {
        cheat_log("start pick skipped, no human");
        return;
    }
    if (humans > empire_count) {
        humans = empire_count;
    }
    (void)meta;
    void *game = *(void **)g_bind.game_state;
    if (!game) {
        cheat_log("start pick skipped, no game");
        return;
    }
    int32_t system_count = *(int32_t *)((uint8_t *)game + kSystemCount);
    uint32_t *ids = *(uint32_t **)((uint8_t *)game + kSystemIds);
    if (!ids || system_count < 2 || system_count > 4096) {
        cheat_log("start pick skipped, bad system list");
        return;
    }
    for (int index = 0; index < empire_count; index++) {
        if (homes[index] < 0 || homes[index] >= system_count) {
            cheat_log("start pick skipped, bad home index");
            return;
        }
    }

    typedef struct {
        int64_t x, y;
        int flags;
    } Row;
    Row *rows = (Row *)calloc((size_t)system_count, sizeof(Row));
    struct StartPair *edges = NULL;
    int edge_count = 0;
    int edge_cap = 0;
    if (!rows) {
        return;
    }
    int visible = 0;
    int lane_capped = 0;
    int64_t min_x = 0, max_x = 0, min_y = 0, max_y = 0;
    for (int index = 0; index < system_count; index++) {
        void *object = galactic_from_id(ids[index]);
        if (!object) {
            rows[index].flags = 4;
            continue;
        }
        rows[index].x = *(int64_t *)((uint8_t *)object + kCoord + g_bind.coord_x);
        rows[index].y = *(int64_t *)((uint8_t *)object + kCoord + g_bind.coord_y);
        if (!visible) {
            min_x = max_x = rows[index].x;
            min_y = max_y = rows[index].y;
        }
        if (rows[index].x < min_x) min_x = rows[index].x;
        if (rows[index].x > max_x) max_x = rows[index].x;
        if (rows[index].y < min_y) min_y = rows[index].y;
        if (rows[index].y > max_y) max_y = rows[index].y;
        visible++;

        int32_t lanes = *(int32_t *)((uint8_t *)object + kHyperlanes + g_bind.array_count);
        uint8_t *lane_data = *(uint8_t **)((uint8_t *)object + kHyperlanes + g_bind.array_data);
        if (!plausible_ptr(lane_data) || lanes <= 0) {
            continue;
        }
        if (lanes > 64) {
            if (!lane_capped) {
                cheat_log("start lane count capped");
                lane_capped = 1;
            }
            lanes = 64;
        }
        for (int lane = 0; lane < lanes; lane++) {
            uint32_t other_id = *(uint32_t *)(lane_data + (size_t)lane * (size_t)g_bind.lane_stride + (size_t)g_bind.lane_other);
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
            push_edge(&edges, &edge_count, &edge_cap, index, other);
        }
    }
    if (edge_count > 1) {
        qsort(edges, (size_t)edge_count, sizeof(struct StartPair), start_pair_cmp);
        int unique = 1;
        for (int index = 1; index < edge_count; index++) {
            if (edges[index].from == edges[unique - 1].from && edges[index].to == edges[unique - 1].to) {
                continue;
            }
            edges[unique++] = edges[index];
        }
        edge_count = unique;
    }
    if (visible < 2 || ((max_x - min_x) < 32768 && (max_y - min_y) < 32768)) {
        cheat_log("start pick skipped, stars have no spread");
        free(rows);
        free(edges);
        return;
    }

    // The child returns into generation. Do not free or open files on that path.
    pid_t preview = -1;
    if (preview_fallen) {
        preview = begin_fallen_preview();
        if (preview == 0) {
            return;
        }
        if (setjmp(g_fe_resume) != 0) {
            return;
        }
        g_fe_can_resume = 1;
        if (preview > 0) {
            cheat_log("fallen preview running");
        } else {
            write_fallen_fail();
        }
    }

    char tool[1024];
    const char *map_path = "/tmp/stellaris-start-map.txt";
    const char *choice_path = "/tmp/stellaris-start-choice.txt";
    int have_tool = startmap_path(tool, sizeof(tool));
    if (!have_tool && !g_yield_hooked && !g_frame) {
        cheat_log("start pick skipped, no map tool");
        stop_fallen_preview(preview);
        free(rows);
        free(edges);
        return;
    }
    FILE *map = fopen(map_path, "w");
    if (!map) {
        cheat_log("start pick skipped, map file");
        stop_fallen_preview(preview);
        free(rows);
        free(edges);
        return;
    }
    fprintf(map, "2 %d %d %d\n", system_count, edge_count, empire_count);
    for (int index = 0; index < system_count; index++) {
        fprintf(map, "%d %lld %lld %d\n", index, (long long)rows[index].x, (long long)rows[index].y,
                rows[index].flags);
    }
    for (int index = 0; index < edge_count; index++) {
        fprintf(map, "%d %d\n", edges[index].from, edges[index].to);
    }
    // Empire names and authority labels stay off. That design layout is not
    // recovered from the binary, and a wrong stride would crash.
    for (int index = 0; index < empire_count; index++) {
        char title[96];
        snprintf(title, sizeof(title), "Empire %d", index + 1);
        sanitize_line(title);
        fprintf(map, "%d %d %d %d %s\t\n", index, homes[index], 0, index < humans ? 1 : 0, title);
    }
    if (!preview_fallen) {
        fprintf(map, "fallen -1\n");
    }
    fclose(map);
    free(rows);
    free(edges);
    unlink(choice_path);
    char note[96];
    snprintf(note, sizeof(note), "start map %d stars %d lanes %d empires", system_count, edge_count, empire_count);
    cheat_log(note);

    pid_t watch = preview;
    int showed = 0;
    if (g_yield_hooked || g_frame) {
        showed = wait_for_in_game_map(&watch);
    }
    if (!showed) {
        if (!have_tool) {
            cheat_log("start pick skipped, map did not open");
            stop_fallen_preview(watch);
            return;
        }
        cheat_log("start map opening outside the game");
        char *argv[] = {tool, (char *)map_path, (char *)choice_path, NULL};
        char **env = env_without_insert();
        pid_t pid = 0;
        int spawned = env ? posix_spawn(&pid, tool, NULL, NULL, argv, env) : -1;
        free(env);
        if (spawned != 0) {
            cheat_log("start pick skipped, map did not open");
            stop_fallen_preview(watch);
            return;
        }
        wait_for_map(pid, watch);
    }

    FILE *choice_file = fopen(choice_path, "r");
    char first[64];
    if (!choice_file || !fgets(first, (int)sizeof(first), choice_file)) {
        if (choice_file) {
            fclose(choice_file);
        }
        cheat_log("start pick kept original");
        return;
    }
    int value = 0;
    if (sscanf(first, "%d", &value) != 1 || value < 0) {
        fclose(choice_file);
        cheat_log("start pick kept original");
        return;
    }
    if (value != empire_count) {
        fclose(choice_file);
        cheat_log("start pick refused, bad empire count");
        return;
    }
    int *next = (int *)calloc((size_t)empire_count, sizeof(int));
    if (!next) {
        fclose(choice_file);
        cheat_log("start pick kept original");
        return;
    }
    int ok = 1;
    for (int index = 0; index < empire_count; index++) {
        if (fscanf(choice_file, "%d", &next[index]) != 1 || next[index] < 0 || next[index] >= system_count + 256) {
            ok = 0;
            break;
        }
        for (int prior = 0; prior < index; prior++) {
            if (next[prior] == next[index]) {
                ok = 0;
            }
        }
    }
    int lane_adds = 0;
    int lane_removes = 0;
    struct StartPair *lane_add = NULL;
    struct StartPair *lane_remove = NULL;
    int lanes_ok = 1;
    if (fscanf(choice_file, "%d %d", &lane_adds, &lane_removes) == 2) {
        if (lane_adds < 0 || lane_removes < 0 || lane_adds > 4000 || lane_removes > 4000) {
            lanes_ok = 0;
        } else {
            if (lane_adds) {
                lane_add = (struct StartPair *)calloc((size_t)lane_adds, sizeof(struct StartPair));
            }
            if (lane_removes) {
                lane_remove = (struct StartPair *)calloc((size_t)lane_removes, sizeof(struct StartPair));
            }
            if ((lane_adds && !lane_add) || (lane_removes && !lane_remove)) {
                lanes_ok = 0;
            }
            for (int index = 0; lanes_ok && index < lane_adds; index++) {
                if (fscanf(choice_file, "%d %d", &lane_add[index].from, &lane_add[index].to) != 2) {
                    lanes_ok = 0;
                }
            }
            for (int index = 0; lanes_ok && index < lane_removes; index++) {
                if (fscanf(choice_file, "%d %d", &lane_remove[index].from, &lane_remove[index].to) != 2) {
                    lanes_ok = 0;
                }
            }
        }
    } else {
        lane_adds = 0;
        lane_removes = 0;
    }
    int star_moves = 0;
    int star_adds = 0;
    struct StarMove *moves = NULL;
    struct StarMove *adds = NULL;
    int stars_ok = 1;
    if (fscanf(choice_file, "%d %d", &star_moves, &star_adds) == 2) {
        if (star_moves < 0 || star_adds < 0 || star_moves > system_count || star_adds > 256) {
            stars_ok = 0;
        } else {
            if (star_moves) {
                moves = (struct StarMove *)calloc((size_t)star_moves, sizeof(struct StarMove));
            }
            if (star_adds) {
                adds = (struct StarMove *)calloc((size_t)star_adds, sizeof(struct StarMove));
            }
            if ((star_moves && !moves) || (star_adds && !adds)) {
                stars_ok = 0;
            }
            for (int index = 0; stars_ok && index < star_moves; index++) {
                long long x = 0;
                long long y = 0;
                if (fscanf(choice_file, "%d %lld %lld", &moves[index].index, &x, &y) != 3 ||
                    moves[index].index < 0 || moves[index].index >= system_count) {
                    stars_ok = 0;
                }
                moves[index].x = (int64_t)x;
                moves[index].y = (int64_t)y;
            }
            for (int index = 0; stars_ok && index < star_adds; index++) {
                long long x = 0;
                long long y = 0;
                if (fscanf(choice_file, "%lld %lld", &x, &y) != 2) {
                    stars_ok = 0;
                }
                adds[index].x = (int64_t)x;
                adds[index].y = (int64_t)y;
            }
        }
    } else {
        star_moves = 0;
        star_adds = 0;
    }
    int star_deletes = 0;
    int *star_delete = NULL;
    int deletes_ok = 1;
    if (fscanf(choice_file, "%d", &star_deletes) == 1) {
        if (star_deletes < 0 || star_deletes > system_count) {
            deletes_ok = 0;
        } else if (star_deletes) {
            star_delete = (int *)calloc((size_t)star_deletes, sizeof(int));
            if (!star_delete) {
                deletes_ok = 0;
            }
            for (int index = 0; deletes_ok && index < star_deletes; index++) {
                if (fscanf(choice_file, "%d", &star_delete[index]) != 1 || star_delete[index] < 0 ||
                    star_delete[index] >= system_count) {
                    deletes_ok = 0;
                }
                for (int prior = 0; deletes_ok && prior < index; prior++) {
                    if (star_delete[prior] == star_delete[index]) {
                        deletes_ok = 0;
                    }
                }
            }
        }
    } else {
        star_deletes = 0;
    }
    int fallen_picks = 0;
    int *fallen_call = NULL;
    int *fallen_home = NULL;
    int fallen_ok = 1;
    if (deletes_ok && fscanf(choice_file, "%d", &fallen_picks) == 1) {
        if (fallen_picks < 0 || fallen_picks > 16) {
            fallen_ok = 0;
        } else if (fallen_picks) {
            fallen_call = (int *)calloc((size_t)fallen_picks, sizeof(int));
            fallen_home = (int *)calloc((size_t)fallen_picks, sizeof(int));
            if (!fallen_call || !fallen_home) {
                fallen_ok = 0;
            }
            for (int index = 0; fallen_ok && index < fallen_picks; index++) {
                if (fscanf(choice_file, "%d %d", &fallen_call[index], &fallen_home[index]) != 2 ||
                    fallen_call[index] < 0 || fallen_call[index] >= 16 || fallen_home[index] < -1 ||
                    fallen_home[index] >= system_count + 256) {
                    fallen_ok = 0;
                }
            }
        }
    } else if (deletes_ok) {
        fallen_picks = 0;
    }
    fclose(choice_file);
    if (!ok) {
        free(next);
        free(lane_add);
        free(lane_remove);
        free(moves);
        free(adds);
        free(star_delete);
        free(fallen_call);
        free(fallen_home);
        cheat_log("start pick refused");
        return;
    }
    if (!stars_ok) {
        cheat_log("start stars refused");
        star_moves = 0;
        star_adds = 0;
        star_deletes = 0;
        fallen_picks = 0;
    }
    if (!deletes_ok) {
        cheat_log("start star deletes refused");
        star_deletes = 0;
        fallen_picks = 0;
    }
    if (!fallen_ok) {
        cheat_log("fallen homes refused");
        fallen_picks = 0;
    }
    int original_count = system_count;
    int *moved_index = star_moves ? (int *)calloc((size_t)star_moves, sizeof(int)) : NULL;
    int moved_count = 0;
    for (int index = 0; index < star_moves; index++) {
        int listed = 0;
        for (int deleted = 0; deleted < star_deletes; deleted++) {
            if (star_delete[deleted] == moves[index].index) {
                listed = 1;
            }
        }
        void *object = listed ? NULL : galactic_from_id(ids[moves[index].index]);
        if (!object || !moved_index) {
            cheat_log("start star move skipped");
            continue;
        }
        move_star(object, moves[index].x, moves[index].y);
        moved_index[moved_count++] = moves[index].index;
        char line[80];
        snprintf(line, sizeof(line), "start star move %d", moves[index].index);
        cheat_log(line);
    }
    int added_count = 0;
    for (int index = 0; index < star_adds; index++) {
        if (!create_star(game, adds[index].x, adds[index].y)) {
            break;
        }
        added_count++;
        char line[80];
        snprintf(line, sizeof(line), "start star add %d", original_count + added_count - 1);
        cheat_log(line);
    }
    ids = *(uint32_t **)((uint8_t *)game + kSystemIds);
    system_count = *(int32_t *)((uint8_t *)game + kSystemCount);
    if (!lanes_ok) {
        cheat_log("start lanes refused");
    } else if (lane_adds || lane_removes) {
        apply_start_lanes(ids, system_count, lane_remove, lane_removes, lane_add, lane_adds);
    }
    for (int index = 0; index < moved_count; index++) {
        int listed = 0;
        for (int deleted = 0; deleted < star_deletes; deleted++) {
            if (star_delete[deleted] == moved_index[index]) {
                listed = 1;
            }
        }
        if (listed || !ids || moved_index[index] < 0 || moved_index[index] >= system_count) {
            continue;
        }
        void *object = galactic_from_id(ids[moved_index[index]]);
        if (object) {
            refresh_star_lanes(object);
        }
    }
    if (star_deletes > 0 && !g_holes_on) {
        cheat_log("start star delete guard stayed off");
        star_deletes = 0;
    }
    for (int index = 0; index < star_deletes; index++) {
        for (int later = index + 1; later < star_deletes; later++) {
            if (star_delete[later] > star_delete[index]) {
                int swap = star_delete[index];
                star_delete[index] = star_delete[later];
                star_delete[later] = swap;
            }
        }
    }
    int deleted_count = 0;
    for (int index = 0; index < star_deletes; index++) {
        int listed = star_delete[index];
        int blocked = 0;
        for (int empire = 0; empire < empire_count; empire++) {
            if (next[empire] == listed) {
                blocked = 1;
            }
        }
        for (int pick = 0; pick < fallen_picks; pick++) {
            if (fallen_home[pick] == listed) {
                blocked = 1;
            }
        }
        if (blocked || !delete_listed_star(game, listed)) {
            cheat_log("start star delete skipped");
            continue;
        }
        star_delete[deleted_count++] = listed;
        char line[80];
        snprintf(line, sizeof(line), "start star delete %d", listed);
        cheat_log(line);
    }
    ids = *(uint32_t **)((uint8_t *)game + kSystemIds);
    system_count = *(int32_t *)((uint8_t *)game + kSystemCount);
    int changed = 0;
    for (int index = 0; index < empire_count; index++) {
        int mapped = remap_after_deletes(next[index], original_count, star_delete, deleted_count);
        if (mapped < 0 || !ids || mapped >= system_count || !galactic_from_id(ids[mapped])) {
            cheat_log("start home skipped");
            continue;
        }
        if (mapped == homes[index]) {
            continue;
        }
        char line[80];
        snprintf(line, sizeof(line), "start empire %d system %d was %d", index, mapped, homes[index]);
        cheat_log(line);
        homes[index] = mapped;
        changed++;
    }
    int fallen_set = 0;
    for (int index = 0; index < fallen_picks; index++) {
        if (fallen_home[index] < 0) {
            continue;
        }
        int mapped = remap_after_deletes(fallen_home[index], original_count, star_delete, deleted_count);
        int call = fallen_call[index];
        int blocked = mapped < 0 || !ids || mapped >= system_count || !galactic_from_id(ids[mapped]);
        for (int empire = 0; !blocked && empire < empire_count; empire++) {
            if (homes[empire] == mapped) {
                blocked = 1;
            }
        }
        for (int prior = 0; !blocked && prior < 16; prior++) {
            if (g_fe_override[prior] == mapped) {
                blocked = 1;
            }
        }
        if (blocked || call < 0 || call >= 16) {
            cheat_log("fallen home skipped");
            continue;
        }
        g_fe_override[call] = mapped;
        fallen_set++;
    }
    free(next);
    free(lane_add);
    free(lane_remove);
    free(moves);
    free(adds);
    free(moved_index);
    free(star_delete);
    free(fallen_call);
    free(fallen_home);
    if (moved_count || added_count || deleted_count) {
        char note[96];
        snprintf(note, sizeof(note), "start stars %d moved %d added %d deleted", moved_count, added_count,
                 deleted_count);
        cheat_log(note);
    }
    if (!changed && !lane_adds && !lane_removes && !moved_count && !added_count && !deleted_count && !fallen_set) {
        cheat_log("start pick kept original");
    }
}

// The per-star planet lists were sized before this hook. A smaller count
// destroys the tail, so this only grows.
static int planet_list_count(void *meta) {
    if (!plausible_ptr(meta) || g_bind.planet_lists <= 0) {
        return -1;
    }
    int32_t listed = *(int32_t *)((uint8_t *)meta + g_bind.planet_lists + g_bind.array_count);
    if (listed < 0 || listed > 4096) {
        return -1;
    }
    return listed;
}

static void fit_planet_lists(void *meta, int systems) {
    if (!g_bind.grow_planet_lists || systems < 2 || systems > 4096) {
        return;
    }
    int have = planet_list_count(meta);
    if (have < 0 || systems <= have) {
        return;
    }
    typedef void (*GrowFn)(void *, int);
    ((GrowFn)g_bind.grow_planet_lists)((uint8_t *)meta + g_bind.planet_lists, systems);
    int now = planet_list_count(meta);
    char line[80];
    snprintf(line, sizeof(line), "start planet lists %d to %d", have, now);
    cheat_log(line);
}

// InitEmpireSystems keeps the galaxy metadata in x22 across this call.
// The naked stub copies x22 in before C code can reuse it.
extern "C" void cheat_reorder_c(unsigned mode, int *indices, int count, void *random, void *clusters, void *meta) {
    g_reorder(mode, indices, count, random, clusters);
    if (!plausible_ptr(meta)) {
        meta = NULL;
    } else {
        int *listed = *(int **)((uint8_t *)meta + g_bind.array_data);
        int listed_count = *(int *)((uint8_t *)meta + g_bind.array_count);
        if (listed != indices || listed_count != count) {
            meta = NULL;
        }
    }
    int prior_systems = -1;
    void *game = g_bind.game_state ? *(void **)g_bind.game_state : NULL;
    if (plausible_ptr(game)) {
        prior_systems = *(int32_t *)((uint8_t *)game + kSystemCount);
        if (prior_systems < 1 || prior_systems > 4096) {
            prior_systems = -1;
        }
    }
    int *saved = NULL;
    if (indices && count > 0 && count <= 200) {
        saved = (int *)malloc((size_t)count * sizeof(int));
        if (saved) {
            memcpy(saved, indices, (size_t)count * sizeof(int));
        }
    }
    offer_start_pick(indices, count, meta, g_bind.have_fallen_pin);
    if (meta && plausible_ptr(game)) {
        int systems = *(int32_t *)((uint8_t *)game + kSystemCount);
        fit_planet_lists(meta, systems);
    }
    int limit = planet_list_count(meta);
    if (limit < 0) {
        limit = prior_systems;
    }
    if (saved) {
        if (indices && limit >= 0) {
            for (int index = 0; index < count; index++) {
                if (indices[index] >= 0 && indices[index] < limit) {
                    continue;
                }
                if (saved[index] < 0 || saved[index] >= limit) {
                    continue;
                }
                char line[96];
                snprintf(line, sizeof(line), "start empire %d kept system %d", index, saved[index]);
                cheat_log(line);
                indices[index] = saved[index];
            }
        }
        free(saved);
    }
}

__attribute__((naked)) static void cheat_reorder(void) {
    __asm__ volatile(
        "stp x29, x30, [sp, #-16]!\n"
        "mov x5, x22\n"
        "bl _cheat_reorder_c\n"
        "ldp x29, x30, [sp], #16\n"
        "ret\n");
}

static void cheat_static_empires(void *random, void *meta, void *parts) {
    if (meta) {
        int *indices = *(int **)((uint8_t *)meta + g_bind.array_data);
        int count = *(int *)((uint8_t *)meta + g_bind.array_count);
        offer_start_pick(indices, count, meta, 0);
    }
    g_static_empires(random, meta, parts);
}

extern "C" int startmap_install_hooks(void) {
    g_reorder = (ReorderFn)cheat_hook(g_bind.reorder, (void *)cheat_reorder);
    g_static_empires = (StaticInitFn)cheat_hook(g_bind.static_empires, (void *)cheat_static_empires);
    g_fallen = (FallenGenFn)cheat_hook(g_bind.fallen, (void *)cheat_fallen);
    g_find_suitable = (FindSuitableFn)cheat_hook(g_bind.find_suitable, (void *)cheat_find_suitable);
    g_frame = (FrameFn)cheat_hook(g_bind.frame, (void *)cheat_frame);
    clear_fallen_overrides();
    if (!g_reorder || !g_static_empires || !g_fallen || !g_find_suitable || !g_frame) {
        return 0;
    }
    int guard = startmap_arm_delete_guard();
    if (guard > 0) {
        g_holes_on = 1;
        char line[80];
        snprintf(line, sizeof(line), "start star delete guard %d", guard);
        cheat_log(line);
    } else {
        g_holes_on = 0;
        cheat_log("start star delete guard stayed off");
    }
    return 1;
}

extern "C" void startmap_hooks_ready(void) {
    install_yield_hook();
    if (g_frame) {
        cheat_log("frame hook installed");
    }
}
