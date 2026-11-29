// Map shown while a new galaxy is still being built.
// This file lives in ~/stellaris-start-map. The right-click menu does not.
// The game writes the star list. This UI writes every empire home
// and any hyperlane the user added or removed.
// Inside Stellaris it fills the loading screen's own window.
// The standalone tool still uses a separate window.
//
// File:
//   2 <star count> <edge count> <empire count>
//   <index> <x> <y> <flags>     flags: 4 hidden
//   <from> <to>
//   <slot> <home> <kind> <human> <title>\t<detail>
//   kind: 0 normal, 1 fallen-flagged preset, 2 nomadic. human: 1 you, 0 AI.
//   detail is one legend word: authority, or government for a fallen-flagged preset.
//   fallen <count>                 optional. -1 means this galaxy is not marked.
//   <index> <x> <y> <owner>        one line per system the placement took.
// A missing fallen section means the placement is still running.
// The side file /tmp/stellaris-fallen.txt uses that same fallen block.
// /tmp/stellaris-fallen.fail means the placement did not finish.
// Scroll zooms toward the cursor. Drag empty space to pan.
// A cut lane is left out of the drawing. The choice file still records it.
// Lane edit: drag from one star to another. The end snaps to a star
// and that lane is added. Right-click a lane to delete it.
// Edit stars: drag a star to move it, click empty space to add one,
// or right-click a star to remove it. An empire home stays.
// Play writes the edits. Closing the map leaves the generated galaxy.
//
// The choice file is -1 to keep the game's picks, or:
//   <empire count>
//   <home index>
//   ...
//   <added> <removed>
//   <from> <to>          added lanes, then removed lanes
//   <moved> <new stars>
//   <index> <x> <y>      moved stars, original index
//   <x> <y>              new stars, in order. Their index is the original count plus this order.
//   <removed stars>
//   <index>              original index. The star stays in this list until the game deletes it.
//   <fallen empires>
//   <call> <home>        home -1 lets the game choose. Otherwise that star is the home.

#import <AppKit/AppKit.h>
#import <CoreVideo/CoreVideo.h>
#import <math.h>
#import <objc/runtime.h>
#import <stdio.h>
#import <stdlib.h>
#import <string.h>

enum { kHidden = 4, kKindNormal = 0, kKindFallen = 1, kKindNomadic = 2 };
enum { kLegendRow = 40 };
enum { kFallenPending = 0, kFallenKnown = 1, kFallenFailed = 2, kFallenSkipped = 3 };

typedef struct {
    int index;
    double x, y;
    double ox, oy;
    int flags;
    int added;
    int deleted;
} Star;

typedef struct {
    int call;
    int natural;
    int home;
    unsigned owner;
} FallenEmp;

typedef struct {
    int from, to;
} Edge;

typedef struct {
    int slot;
    int home;
    int kind;
    int human;
    char title[96];
    char detail[220];
} Empire;

typedef struct {
    int index;
    double x, y;
    unsigned owner;
} FallenSys;

static const double kGalaxyLimit = (double)0x2FAF080;

static Star *g_stars;
static int g_star_count;
static int g_base_count;
static Edge *g_edges;
static int g_edge_count;
static int g_edge_cap;
static Edge *g_original;
static int g_original_count;
static Empire *g_empires;
static int g_empire_count;
static int g_selected = 0;
static int g_lane_mode;
static int g_star_mode;
static int g_lane_from = -1;
static int g_lane_snap = -1;
static int g_lane_dragging;
static NSPoint g_lane_cursor;
static int g_drag_star = -1;
static NSPoint g_down_point;
static int g_down_hit = -1;
static int g_down_button;
static int g_did_drag;
static double g_grab_x;
static double g_grab_y;
static int g_have_bounds;
static double g_bound_min_x, g_bound_max_x, g_bound_min_y, g_bound_max_y;
static FILE *g_choice;
static int g_wrote;
static NSTextField *g_detail;
static NSTextField *g_help;
static NSButton *g_empire_button;
static NSButton *g_lane_button;
static NSButton *g_star_button;
static NSButton *g_done_button;
static FallenSys *g_fallen;
static int g_fallen_count;
static int g_fallen_state;
static int g_fallen_homes[16];
static int g_fallen_home_count;
static FallenEmp g_fallen_empires[16];
static int g_fallen_empire_count;
static int g_fallen_selected = -1;
static int g_pin_gen;
static int g_recalc_applied;
static FallenSys *g_recalc;
static int g_recalc_count;
static unsigned g_recalc_owner[16];
static int g_recalc_have[16];
@class LegendView;
static LegendView *g_legend_view;
static double g_zoom = 1;
static double g_pan_x;
static double g_pan_y;
static int g_panning;
static NSPoint g_pan_last;

static int read_fallen_entries(FILE *file, int count) {
    g_fallen_count = 0;
    free(g_fallen);
    g_fallen = NULL;
    if (count == 0) {
        return 1;
    }
    g_fallen = calloc((size_t)count, sizeof(FallenSys));
    if (!g_fallen) {
        return 0;
    }
    for (int i = 0; i < count; i++) {
        long long x = 0, y = 0;
        unsigned owner = 0;
        if (fscanf(file, "%d %lld %lld %u", &g_fallen[i].index, &x, &y, &owner) != 4 || g_fallen[i].index < 0) {
            return 0;
        }
        g_fallen[i].x = (double)x;
        g_fallen[i].y = (double)y;
        g_fallen[i].owner = owner;
    }
    g_fallen_count = count;
    return 1;
}

static void layout_legend(void);

static void build_fallen_empires(void) {
    g_fallen_empire_count = 0;
    for (int i = 0; i < g_fallen_home_count && g_fallen_empire_count < 16; i++) {
        int index = g_fallen_homes[i];
        if (index < 0) {
            continue;
        }
        FallenEmp *empire = &g_fallen_empires[g_fallen_empire_count];
        empire->call = i;
        empire->natural = index;
        empire->home = -1;
        empire->owner = 0;
        for (int system = 0; system < g_fallen_count; system++) {
            if (g_fallen[system].index == index) {
                empire->owner = g_fallen[system].owner;
                break;
            }
        }
        g_fallen_empire_count++;
    }
    if (g_fallen_selected >= g_fallen_empire_count) {
        g_fallen_selected = -1;
    }
    layout_legend();
}

// homes <count> / <index> follows the fallen systems. A missing block leaves them unmarked.
static void read_fallen_homes(FILE *file) {
    g_fallen_home_count = 0;
    char word[32];
    int count = 0;
    if (fscanf(file, "%31s", word) != 1 || strcmp(word, "homes") != 0) {
        return;
    }
    if (fscanf(file, "%d", &count) != 1 || count < 0 || count > 16) {
        return;
    }
    for (int i = 0; i < count; i++) {
        if (fscanf(file, "%d", &g_fallen_homes[i]) != 1) {
            g_fallen_home_count = 0;
            return;
        }
    }
    g_fallen_home_count = count;
}

static int load_fallen_side(void) {
    FILE *file = fopen("/tmp/stellaris-fallen.txt", "r");
    if (!file) {
        return 0;
    }
    char word[32];
    int count = 0;
    if (fscanf(file, "%31s %d", word, &count) != 2 || strcmp(word, "fallen") != 0 || count < 0 || count > 400 ||
        !read_fallen_entries(file, count)) {
        fclose(file);
        g_fallen_state = kFallenFailed;
        return 1;
    }
    read_fallen_homes(file);
    fclose(file);
    build_fallen_empires();
    g_fallen_state = kFallenKnown;
    return 1;
}

static int poll_fallen(void) {
    if (g_fallen_state != kFallenPending) {
        return 1;
    }
    FILE *fail = fopen("/tmp/stellaris-fallen.fail", "r");
    if (fail) {
        fclose(fail);
        g_fallen_state = kFallenFailed;
        return 1;
    }
    return load_fallen_side();
}

static int load_map(const char *path) {
    FILE *file = fopen(path, "r");
    if (!file) {
        return 0;
    }
    int version = 0;
    if (fscanf(file, "%d %d %d %d", &version, &g_star_count, &g_edge_count, &g_empire_count) != 4 ||
        version != 2) {
        fclose(file);
        return 0;
    }
    if (g_star_count < 1 || g_star_count > 4096 || g_edge_count < 0 || g_edge_count > 16000 ||
        g_empire_count < 1 || g_empire_count > 200) {
        fclose(file);
        return 0;
    }
    g_stars = calloc((size_t)g_star_count, sizeof(Star));
    g_edges = g_edge_count ? calloc((size_t)g_edge_count, sizeof(Edge)) : NULL;
    g_empires = calloc((size_t)g_empire_count, sizeof(Empire));
    if (!g_stars || !g_empires || (g_edge_count > 0 && !g_edges)) {
        fclose(file);
        return 0;
    }
    for (int i = 0; i < g_star_count; i++) {
        long long x = 0, y = 0;
        if (fscanf(file, "%d %lld %lld %d", &g_stars[i].index, &x, &y, &g_stars[i].flags) != 4 ||
            g_stars[i].index != i) {
            fclose(file);
            return 0;
        }
        g_stars[i].x = (double)x;
        g_stars[i].y = (double)y;
        g_stars[i].ox = (double)x;
        g_stars[i].oy = (double)y;
        g_stars[i].added = 0;
    }
    g_base_count = g_star_count;
    for (int i = 0; i < g_edge_count; i++) {
        if (fscanf(file, "%d %d", &g_edges[i].from, &g_edges[i].to) != 2) {
            fclose(file);
            return 0;
        }
    }
    int newline = fgetc(file);
    if (newline != '\n' && newline != EOF) {
        ungetc(newline, file);
    }
    for (int i = 0; i < g_empire_count; i++) {
        char line[512];
        if (!fgets(line, (int)sizeof(line), file)) {
            fclose(file);
            return 0;
        }
        char rest[400];
        rest[0] = 0;
        int slot = -1, home = -1, kind = 0, human = 0;
        int got = sscanf(line, "%d %d %d %d %399[^\n]", &slot, &home, &kind, &human, rest);
        if (got < 4 || slot != i || home < 0 || home >= g_star_count) {
            fclose(file);
            return 0;
        }
        g_empires[i].slot = slot;
        g_empires[i].home = home;
        g_empires[i].kind = kind;
        g_empires[i].human = human;
        char *tab = strchr(rest, '\t');
        if (tab) {
            *tab = 0;
            snprintf(g_empires[i].detail, sizeof(g_empires[i].detail), "%s", tab + 1);
        }
        if (rest[0]) {
            snprintf(g_empires[i].title, sizeof(g_empires[i].title), "%s", rest);
        } else {
            snprintf(g_empires[i].title, sizeof(g_empires[i].title), "Empire %d", i + 1);
        }
    }
    g_fallen_state = kFallenPending;
    char word[32];
    if (fscanf(file, "%31s", word) == 1 && strcmp(word, "fallen") == 0) {
        int count = 0;
        if (fscanf(file, "%d", &count) != 1 || count < -1 || count > 400) {
            fclose(file);
            return 0;
        }
        if (count < 0) {
            g_fallen_state = kFallenSkipped;
        } else if (!read_fallen_entries(file, count)) {
            fclose(file);
            return 0;
        } else {
            read_fallen_homes(file);
            g_fallen_state = kFallenKnown;
        }
    }
    fclose(file);
    if (g_fallen_state == kFallenKnown) {
        build_fallen_empires();
    }
    g_edge_cap = g_edge_count;
    g_original_count = g_edge_count;
    if (g_edge_count > 0) {
        g_original = calloc((size_t)g_edge_count, sizeof(Edge));
        if (!g_original) {
            return 0;
        }
        memcpy(g_original, g_edges, (size_t)g_edge_count * sizeof(Edge));
    }
    return 1;
}

static void order_ends(int *a, int *b) {
    if (*a > *b) {
        int swap = *a;
        *a = *b;
        *b = swap;
    }
}

static int find_edge(Edge *list, int count, int from, int to) {
    order_ends(&from, &to);
    for (int i = 0; i < count; i++) {
        if (list[i].from == from && list[i].to == to) {
            return i;
        }
    }
    return -1;
}

static int add_edge(int from, int to) {
    if (from < 0 || to < 0 || from >= g_star_count || to >= g_star_count || from == to) {
        return 0;
    }
    if (g_stars[from].deleted || g_stars[to].deleted) {
        return 0;
    }
    order_ends(&from, &to);
    if (find_edge(g_edges, g_edge_count, from, to) >= 0) {
        return 0;
    }
    if (g_edge_count >= 16000) {
        return 0;
    }
    if (g_edge_count >= g_edge_cap) {
        int cap = g_edge_cap ? g_edge_cap * 2 : 32;
        if (cap > 16000) {
            cap = 16000;
        }
        Edge *grown = realloc(g_edges, (size_t)cap * sizeof(Edge));
        if (!grown) {
            return 0;
        }
        g_edges = grown;
        g_edge_cap = cap;
    }
    g_edges[g_edge_count].from = from;
    g_edges[g_edge_count].to = to;
    g_edge_count++;
    return 1;
}

static void remove_edge_at(int index) {
    if (index < 0 || index >= g_edge_count) {
        return;
    }
    memmove(&g_edges[index], &g_edges[index + 1], (size_t)(g_edge_count - index - 1) * sizeof(Edge));
    g_edge_count--;
}

static void clear_lane_drag(void) {
    g_lane_from = -1;
    g_lane_snap = -1;
    g_lane_dragging = 0;
}

static void write_keep(void) {
    if (g_wrote || !g_choice) {
        return;
    }
    fprintf(g_choice, "-1\n");
    fclose(g_choice);
    g_choice = NULL;
    g_wrote = 1;
}

static int star_moved(int index);

static void write_homes(void) {
    if (g_wrote || !g_choice) {
        return;
    }
    fprintf(g_choice, "%d\n", g_empire_count);
    for (int i = 0; i < g_empire_count; i++) {
        fprintf(g_choice, "%d\n", g_empires[i].home);
    }
    int added = 0;
    int removed = 0;
    for (int i = 0; i < g_edge_count; i++) {
        if (find_edge(g_original, g_original_count, g_edges[i].from, g_edges[i].to) < 0) {
            added++;
        }
    }
    for (int i = 0; i < g_original_count; i++) {
        if (find_edge(g_edges, g_edge_count, g_original[i].from, g_original[i].to) < 0) {
            removed++;
        }
    }
    fprintf(g_choice, "%d %d\n", added, removed);
    for (int i = 0; i < g_edge_count; i++) {
        if (find_edge(g_original, g_original_count, g_edges[i].from, g_edges[i].to) < 0) {
            fprintf(g_choice, "%d %d\n", g_edges[i].from, g_edges[i].to);
        }
    }
    for (int i = 0; i < g_original_count; i++) {
        if (find_edge(g_edges, g_edge_count, g_original[i].from, g_original[i].to) < 0) {
            fprintf(g_choice, "%d %d\n", g_original[i].from, g_original[i].to);
        }
    }
    int moved = 0;
    int created = 0;
    for (int i = 0; i < g_star_count; i++) {
        if (g_stars[i].deleted) {
            continue;
        }
        if (g_stars[i].added) {
            created++;
        } else if (star_moved(i)) {
            moved++;
        }
    }
    fprintf(g_choice, "%d %d\n", moved, created);
    for (int i = 0; i < g_star_count; i++) {
        if (g_stars[i].added || !star_moved(i)) {
            continue;
        }
        fprintf(g_choice, "%d %lld %lld\n", i, (long long)llround(g_stars[i].x), (long long)llround(g_stars[i].y));
    }
    for (int i = 0; i < g_star_count; i++) {
        if (!g_stars[i].added) {
            continue;
        }
        fprintf(g_choice, "%lld %lld\n", (long long)llround(g_stars[i].x), (long long)llround(g_stars[i].y));
    }
    int removed_stars = 0;
    for (int i = 0; i < g_star_count; i++) {
        if (!g_stars[i].added && g_stars[i].deleted) {
            removed_stars++;
        }
    }
    fprintf(g_choice, "%d\n", removed_stars);
    for (int i = 0; i < g_star_count; i++) {
        if (!g_stars[i].added && g_stars[i].deleted) {
            fprintf(g_choice, "%d\n", i);
        }
    }
    fprintf(g_choice, "%d\n", g_fallen_empire_count);
    for (int i = 0; i < g_fallen_empire_count; i++) {
        fprintf(g_choice, "%d %d\n", g_fallen_empires[i].call, g_fallen_empires[i].home);
    }
    fclose(g_choice);
    g_choice = NULL;
    g_wrote = 1;
}

static double clamp_coord(double value) {
    if (value > kGalaxyLimit) {
        return kGalaxyLimit;
    }
    if (value < -kGalaxyLimit) {
        return -kGalaxyLimit;
    }
    return value;
}

static int star_moved(int index) {
    if (index < 0 || index >= g_star_count || g_stars[index].added || g_stars[index].deleted) {
        return 0;
    }
    long long x = llround(g_stars[index].x);
    long long y = llround(g_stars[index].y);
    return x != llround(g_stars[index].ox) || y != llround(g_stars[index].oy);
}

static int add_star(double x, double y) {
    if (g_star_count >= 4096 || g_star_count - g_base_count >= 256) {
        return -1;
    }
    Star *grown = realloc(g_stars, (size_t)(g_star_count + 1) * sizeof(Star));
    if (!grown) {
        return -1;
    }
    g_stars = grown;
    Star *star = &g_stars[g_star_count];
    memset(star, 0, sizeof(*star));
    star->index = g_star_count;
    star->x = clamp_coord(x);
    star->y = clamp_coord(y);
    star->ox = star->x;
    star->oy = star->y;
    star->added = 1;
    g_star_count++;
    return star->index;
}

static int empire_on_star(int star) {
    for (int i = 0; i < g_empire_count; i++) {
        if (g_empires[i].home == star) {
            return i;
        }
    }
    return -1;
}

static int fallen_on_star(int star) {
    for (int i = 0; i < g_fallen_empire_count; i++) {
        if (g_fallen_empires[i].home == star) {
            return i;
        }
    }
    return -1;
}

static int live_star_count(void) {
    int live = 0;
    for (int i = 0; i < g_star_count; i++) {
        if (!g_stars[i].deleted) {
            live++;
        }
    }
    return live;
}

static void shift_ref(int *value, int removed) {
    if (*value > removed) {
        (*value)--;
    }
}

static void strip_edges(int index, int shift) {
    int write = 0;
    for (int i = 0; i < g_edge_count; i++) {
        int from = g_edges[i].from;
        int to = g_edges[i].to;
        if (from == index || to == index) {
            continue;
        }
        if (shift) {
            shift_ref(&from, index);
            shift_ref(&to, index);
        }
        g_edges[write].from = from;
        g_edges[write].to = to;
        write++;
    }
    g_edge_count = write;
}

static int remove_star(int index) {
    if (index < 0 || index >= g_star_count || g_stars[index].deleted) {
        return 0;
    }
    if (empire_on_star(index) >= 0) {
        g_detail.stringValue = @"That star is an empire home.";
        return 0;
    }
    if (fallen_on_star(index) >= 0) {
        g_detail.stringValue = @"That star is a fallen empire home.";
        return 0;
    }
    if (live_star_count() <= 1) {
        g_detail.stringValue = @"The last star stays.";
        return 0;
    }
    if (g_lane_from == index) {
        g_lane_from = -1;
        g_lane_dragging = 0;
    }
    if (g_lane_snap == index) {
        g_lane_snap = -1;
    }
    if (!g_stars[index].added) {
        g_stars[index].deleted = 1;
        strip_edges(index, 0);
        return 1;
    }
    strip_edges(index, 1);
    for (int i = 0; i < g_empire_count; i++) {
        shift_ref(&g_empires[i].home, index);
    }
    for (int i = 0; i < g_fallen_empire_count; i++) {
        shift_ref(&g_fallen_empires[i].natural, index);
        shift_ref(&g_fallen_empires[i].home, index);
    }
    if (g_lane_from > index) {
        g_lane_from--;
    }
    if (g_lane_snap > index) {
        g_lane_snap--;
    }
    memmove(&g_stars[index], &g_stars[index + 1], (size_t)(g_star_count - index - 1) * sizeof(Star));
    g_star_count--;
    for (int i = index; i < g_star_count; i++) {
        g_stars[i].index = i;
    }
    return 1;
}

static void write_pin_file(void) {
    g_pin_gen++;
    FILE *part = fopen("/tmp/stellaris-fallen-pin.txt.part", "w");
    if (!part) {
        return;
    }
    fprintf(part, "%d %d\n", g_pin_gen, g_fallen_empire_count);
    for (int i = 0; i < g_fallen_empire_count; i++) {
        fprintf(part, "%d %d\n", g_fallen_empires[i].call, g_fallen_empires[i].home);
    }
    if (fclose(part) == 0) {
        rename("/tmp/stellaris-fallen-pin.txt.part", "/tmp/stellaris-fallen-pin.txt");
    }
}

static int pin_fallen(int star) {
    if (g_fallen_selected < 0 || g_fallen_selected >= g_fallen_empire_count) {
        return 0;
    }
    if (star < 0 || star >= g_star_count || g_stars[star].deleted) {
        return 0;
    }
    if (empire_on_star(star) >= 0) {
        g_detail.stringValue = @"That star is an empire home.";
        return 0;
    }
    int taken = fallen_on_star(star);
    if (taken >= 0 && taken != g_fallen_selected) {
        g_detail.stringValue = @"Another fallen empire is on that star.";
        return 0;
    }
    FallenEmp *empire = &g_fallen_empires[g_fallen_selected];
    if (empire->home == star) {
        empire->home = -1;
        g_detail.stringValue = @"Fallen empire returned to the game's pick.";
    } else {
        empire->home = star;
        g_detail.stringValue = @"Placing its other systems around this star.";
    }
    write_pin_file();
    return 1;
}

static int group_for_call(int call) {
    for (int i = 0; i < g_fallen_empire_count; i++) {
        if (g_fallen_empires[i].call == call) {
            return i;
        }
    }
    return -1;
}

static int recalc_current(void) {
    for (int i = 0; i < g_fallen_empire_count; i++) {
        if (g_fallen_empires[i].home >= 0) {
            return g_recalc_applied == g_pin_gen;
        }
    }
    return 0;
}

static int poll_recalc(void) {
    if (g_pin_gen <= 0 || g_recalc_applied == g_pin_gen) {
        return 0;
    }
    FILE *file = fopen("/tmp/stellaris-fallen-recalc.txt", "r");
    if (!file) {
        return 0;
    }
    char word[32];
    int gen = 0;
    int count = 0;
    if (fscanf(file, "%31s %d %d", word, &gen, &count) != 3 || strcmp(word, "recalc") != 0 ||
        gen != g_pin_gen || count < 0 || count > 400) {
        fclose(file);
        return 0;
    }
    int system_count = count;
    FallenSys *systems = NULL;
    if (system_count > 0) {
        systems = calloc((size_t)system_count, sizeof(FallenSys));
        if (!systems) {
            fclose(file);
            return 0;
        }
    }
    for (int i = 0; i < system_count; i++) {
        long long x = 0;
        long long y = 0;
        unsigned owner = 0;
        if (fscanf(file, "%d %lld %lld %u", &systems[i].index, &x, &y, &owner) != 4) {
            free(systems);
            fclose(file);
            return 0;
        }
        systems[i].x = (double)x;
        systems[i].y = (double)y;
        systems[i].owner = owner;
    }
    if (fscanf(file, "%31s %d", word, &count) != 2 || strcmp(word, "calls") != 0 || count < 0 || count > 16) {
        free(systems);
        fclose(file);
        return 0;
    }
    unsigned owners[16];
    int have[16];
    memset(owners, 0, sizeof(owners));
    memset(have, 0, sizeof(have));
    for (int i = 0; i < count; i++) {
        int call = 0;
        int home = -1;
        unsigned owner = 0;
        if (fscanf(file, "%d %d %u", &call, &home, &owner) != 3) {
            free(systems);
            fclose(file);
            return 0;
        }
        int group = group_for_call(call);
        if (group >= 0) {
            owners[group] = owner;
            have[group] = 1;
        }
    }
    fclose(file);
    free(g_recalc);
    g_recalc = systems;
    g_recalc_count = system_count;
    memcpy(g_recalc_owner, owners, sizeof(owners));
    memcpy(g_recalc_have, have, sizeof(have));
    g_recalc_applied = gen;
    g_detail.stringValue = @"Its other systems moved with the new home.";
    return 1;
}

static NSColor *empire_color(int index) {
    Empire *empire = &g_empires[index];
    if (empire->human) {
        return [NSColor colorWithCalibratedRed:0.95 green:0.78 blue:0.25 alpha:1];
    }
    if (empire->kind == kKindFallen) {
        return [NSColor colorWithCalibratedRed:0.62 green:0.45 blue:0.90 alpha:1];
    }
    if (empire->kind == kKindNomadic) {
        return [NSColor colorWithCalibratedRed:0.95 green:0.55 blue:0.25 alpha:1];
    }
    static const float palette[][3] = {
        {0.35, 0.65, 0.95}, {0.30, 0.80, 0.70}, {0.85, 0.45, 0.65},
        {0.55, 0.78, 0.40}, {0.70, 0.55, 0.90}, {0.45, 0.75, 0.85},
    };
    int slot = index % 6;
    return [NSColor colorWithCalibratedRed:palette[slot][0] green:palette[slot][1] blue:palette[slot][2] alpha:1];
}

@class MapView;
static MapView *g_map;

static void reset_map_state(void) {
    free(g_stars);
    g_stars = NULL;
    g_star_count = 0;
    g_base_count = 0;
    free(g_edges);
    g_edges = NULL;
    g_edge_count = 0;
    g_edge_cap = 0;
    free(g_original);
    g_original = NULL;
    g_original_count = 0;
    free(g_empires);
    g_empires = NULL;
    g_empire_count = 0;
    free(g_fallen);
    g_fallen = NULL;
    g_fallen_count = 0;
    g_fallen_state = kFallenPending;
    g_fallen_home_count = 0;
    g_fallen_empire_count = 0;
    g_fallen_selected = -1;
    g_pin_gen = 0;
    g_recalc_applied = 0;
    free(g_recalc);
    g_recalc = NULL;
    g_recalc_count = 0;
    memset(g_recalc_owner, 0, sizeof(g_recalc_owner));
    memset(g_recalc_have, 0, sizeof(g_recalc_have));
    g_selected = 0;
    g_lane_mode = 0;
    g_star_mode = 0;
    clear_lane_drag();
    g_drag_star = -1;
    g_did_drag = 0;
    g_have_bounds = 0;
    g_zoom = 1;
    g_pan_x = 0;
    g_pan_y = 0;
    g_panning = 0;
    g_wrote = 0;
    if (g_choice) {
        fclose(g_choice);
        g_choice = NULL;
    }
    g_detail = nil;
    g_help = nil;
    g_empire_button = nil;
    g_lane_button = nil;
    g_star_button = nil;
    g_done_button = nil;
    g_legend_view = nil;
    g_map = nil;
}

enum { kButtonIdle = 0, kButtonOn = 1, kButtonDone = 2 };

static void paint_button(NSButton *button, int style) {
    if (!button) {
        return;
    }
    NSColor *fill = [NSColor colorWithSRGBRed:0.07 green:0.09 blue:0.13 alpha:1];
    NSColor *border = [NSColor colorWithSRGBRed:0.40 green:0.33 blue:0.20 alpha:1];
    NSColor *text = [NSColor colorWithSRGBRed:0.76 green:0.68 blue:0.50 alpha:1];
    CGFloat border_width = 1;
    NSFontWeight weight = NSFontWeightRegular;
    if (style == kButtonOn) {
        fill = [NSColor colorWithSRGBRed:0.28 green:0.21 blue:0.09 alpha:1];
        border = [NSColor colorWithSRGBRed:0.90 green:0.74 blue:0.38 alpha:1];
        text = [NSColor colorWithSRGBRed:0.98 green:0.90 blue:0.66 alpha:1];
        border_width = 2;
        weight = NSFontWeightSemibold;
    } else if (style == kButtonDone) {
        fill = [NSColor colorWithSRGBRed:0.64 green:0.49 blue:0.20 alpha:1];
        border = [NSColor colorWithSRGBRed:0.93 green:0.80 blue:0.46 alpha:1];
        text = [NSColor colorWithSRGBRed:0.11 green:0.08 blue:0.04 alpha:1];
        border_width = 2;
        weight = NSFontWeightSemibold;
    }
    button.layer.backgroundColor = fill.CGColor;
    button.layer.borderColor = border.CGColor;
    button.layer.borderWidth = border_width;
    NSMutableParagraphStyle *align = [NSMutableParagraphStyle new];
    align.alignment = NSTextAlignmentCenter;
    CGFloat size = style == kButtonDone ? 20 : 13;
    button.attributedTitle = [[NSAttributedString alloc] initWithString:button.title
                                                              attributes:@{
                                                                  NSFontAttributeName : [NSFont systemFontOfSize:size weight:weight],
                                                                  NSForegroundColorAttributeName : text,
                                                                  NSParagraphStyleAttributeName : align
                                                              }];
}

static void update_mode_buttons(void) {
    paint_button(g_empire_button, (!g_lane_mode && !g_star_mode) ? kButtonOn : kButtonIdle);
    paint_button(g_lane_button, g_lane_mode ? kButtonOn : kButtonIdle);
    paint_button(g_star_button, g_star_mode ? kButtonOn : kButtonIdle);
    paint_button(g_done_button, kButtonDone);
}

static void enter_empire_move_mode(void) {
    g_lane_mode = 0;
    g_star_mode = 0;
    clear_lane_drag();
    g_drag_star = -1;
    g_fallen_selected = -1;
    update_mode_buttons();
}

// Fallen rows are not the numbered empires. Switching mode must keep that row selected.
static void enter_fallen_move_mode(int index) {
    g_lane_mode = 0;
    g_star_mode = 0;
    clear_lane_drag();
    g_drag_star = -1;
    g_selected = -1;
    g_fallen_selected = index;
    update_mode_buttons();
}

static void show_selection(void);

static void unselect_for_escape(void) {
    int changed = 0;
    if (g_lane_mode) {
        if (g_lane_from >= 0 || g_lane_snap >= 0 || g_lane_dragging) {
            clear_lane_drag();
            changed = 1;
        }
    } else if (!g_star_mode) {
        if (g_selected >= 0 || g_fallen_selected >= 0) {
            g_selected = -1;
            g_fallen_selected = -1;
            changed = 1;
        }
    }
    if (!changed) {
        return;
    }
    show_selection();
    [(NSView *)g_map setNeedsDisplay:YES];
    [(NSView *)g_legend_view setNeedsDisplay:YES];
}

static void show_selection(void) {
    if (!g_detail) {
        return;
    }
    if (g_star_mode) {
        g_detail.stringValue = @"Star edit. Drag a star to move it. Click empty space to add one. Right-click a star to remove it.";
        return;
    }
    if (g_fallen_selected >= 0 && g_fallen_selected < g_fallen_empire_count) {
        FallenEmp *empire = &g_fallen_empires[g_fallen_selected];
        if (empire->home >= 0) {
            g_detail.stringValue = [NSString stringWithFormat:@"Fallen %d on star %d. The game builds its other systems around that star. Click the star again to unpin it.",
                                                              g_fallen_selected + 1, empire->home];
        } else {
            g_detail.stringValue = [NSString stringWithFormat:@"Fallen %d. Original home is star %d. Click a star to move it. The game builds the other systems around the new home.",
                                                              g_fallen_selected + 1, empire->natural];
        }
        return;
    }
    if (g_lane_mode) {
        g_detail.stringValue = @"Lanes. Drag from one star to another to add a lane. Right-click a lane to delete it.";
        return;
    }
    if (g_selected < 0 || g_selected >= g_empire_count) {
        g_detail.stringValue = @"Select an empire, then a star.";
        return;
    }
    Empire *empire = &g_empires[g_selected];
    g_detail.stringValue = [NSString stringWithFormat:@"%d selected. Click a star to move it. %s",
                                                      empire->slot + 1, empire->detail];
}

static void refresh_help(void) {
    if (!g_help) {
        return;
    }
    g_help.stringValue = @"Set Starting Position & Edit Map";
}

static NSColor *fallen_color(unsigned owner) {
    static const float shades[][3] = {
        {0.72, 0.45, 0.95}, {0.55, 0.32, 0.92}, {0.82, 0.58, 1.00},
        {0.46, 0.25, 0.78}, {0.66, 0.40, 0.84}, {0.88, 0.64, 0.96},
    };
    int slot = (int)(owner % 6);
    return [NSColor colorWithCalibratedRed:shades[slot][0] green:shades[slot][1] blue:shades[slot][2] alpha:1];
}

@class LegendView;

@interface MapView : NSView
@property(nonatomic, weak) LegendView *legend;
@end

@interface LegendView : NSView
@property(nonatomic, weak) MapView *map;
@end

@implementation MapView

- (BOOL)isFlipped {
    return YES;
}

- (void)layoutOfMinX:(double *)min_x minY:(double *)min_y scale:(double *)scale origin:(NSPoint *)origin {
    double minx = 0, maxx = 0, miny = 0, maxy = 0;
    int any = 0;
    for (int i = 0; i < g_star_count; i++) {
        if (g_stars[i].flags & kHidden) {
            continue;
        }
        if (!any) {
            minx = maxx = g_stars[i].x;
            miny = maxy = g_stars[i].y;
            any = 1;
        }
        if (g_stars[i].x < minx) minx = g_stars[i].x;
        if (g_stars[i].x > maxx) maxx = g_stars[i].x;
        if (g_stars[i].y < miny) miny = g_stars[i].y;
        if (g_stars[i].y > maxy) maxy = g_stars[i].y;
    }
    if (g_fallen_state == kFallenKnown) {
        for (int i = 0; i < g_fallen_count; i++) {
            double x = g_fallen[i].x;
            double y = g_fallen[i].y;
            if (!any) {
                minx = maxx = x;
                miny = maxy = y;
                any = 1;
            }
            if (x < minx) minx = x;
            if (x > maxx) maxx = x;
            if (y < miny) miny = y;
            if (y > maxy) maxy = y;
        }
    }
    double spanx = maxx - minx;
    double spany = maxy - miny;
    if (spanx < 1) spanx = 1;
    if (spany < 1) spany = 1;
    if (!g_have_bounds) {
        g_bound_min_x = minx;
        g_bound_max_x = maxx;
        g_bound_min_y = miny;
        g_bound_max_y = maxy;
        g_have_bounds = any;
    } else {
        if (minx < g_bound_min_x) g_bound_min_x = minx;
        if (maxx > g_bound_max_x) g_bound_max_x = maxx;
        if (miny < g_bound_min_y) g_bound_min_y = miny;
        if (maxy > g_bound_max_y) g_bound_max_y = maxy;
        minx = g_bound_min_x;
        maxx = g_bound_max_x;
        miny = g_bound_min_y;
        maxy = g_bound_max_y;
        spanx = maxx - minx;
        spany = maxy - miny;
        if (spanx < 1) spanx = 1;
        if (spany < 1) spany = 1;
    }
    NSRect bounds = self.bounds;
    double pad = 36;
    double avail_w = bounds.size.width - pad * 2;
    double avail_h = bounds.size.height - pad * 2;
    if (avail_w < 10) avail_w = 10;
    if (avail_h < 10) avail_h = 10;
    double sx = avail_w / spanx;
    double sy = avail_h / spany;
    *scale = sx < sy ? sx : sy;
    *min_x = minx;
    *min_y = miny;
    origin->x = pad + (avail_w - spanx * (*scale)) / 2.0;
    origin->y = pad + (avail_h - spany * (*scale)) / 2.0;
}

- (BOOL)acceptsFirstResponder {
    return YES;
}

- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    (void)event;
    return YES;
}

- (void)resetCursorRects {
    [super resetCursorRects];
    [self addCursorRect:self.bounds cursor:[NSCursor arrowCursor]];
}

- (void)keyDown:(NSEvent *)event {
    if (event.keyCode == 53) {
        unselect_for_escape();
        return;
    }
    [super keyDown:event];
}

- (void)cancelOperation:(id)sender {
    (void)sender;
    unselect_for_escape();
}

- (NSPoint)pointForX:(double)x y:(double)y minX:(double)minx minY:(double)miny scale:(double)scale origin:(NSPoint)origin {
    // The in-game galaxy is turned 180 degrees from this view's natural axes.
    // Stored coordinates stay in game space.
    x = g_bound_min_x + g_bound_max_x - x;
    y = g_bound_min_y + g_bound_max_y - y;
    NSPoint fit;
    fit.x = origin.x + (x - minx) * scale;
    fit.y = origin.y + (y - miny) * scale;
    fit.y = self.bounds.size.height - fit.y;
    NSPoint center = NSMakePoint(NSMidX(self.bounds), NSMidY(self.bounds));
    return NSMakePoint(center.x + (fit.x - center.x) * g_zoom + g_pan_x,
                        center.y + (fit.y - center.y) * g_zoom + g_pan_y);
}

- (NSPoint)pointForStar:(Star)star minX:(double)minx minY:(double)miny scale:(double)scale origin:(NSPoint)origin {
    return [self pointForX:star.x y:star.y minX:minx minY:miny scale:scale origin:origin];
}

- (void)zoomAt:(NSPoint)cursor factor:(double)factor {
    if (factor <= 0) {
        return;
    }
    double next = g_zoom * factor;
    if (next < 0.25) {
        next = 0.25;
    }
    if (next > 12) {
        next = 12;
    }
    if (next == g_zoom) {
        return;
    }
    double ratio = next / g_zoom;
    NSPoint center = NSMakePoint(NSMidX(self.bounds), NSMidY(self.bounds));
    g_pan_x = (cursor.x - center.x) * (1.0 - ratio) + g_pan_x * ratio;
    g_pan_y = (cursor.y - center.y) * (1.0 - ratio) + g_pan_y * ratio;
    g_zoom = next;
}

- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    [[NSColor colorWithCalibratedRed:0.04 green:0.05 blue:0.09 alpha:1] setFill];
    NSRectFill(self.bounds);
    double minx, miny, scale;
    NSPoint origin;
    [self layoutOfMinX:&minx minY:&miny scale:&scale origin:&origin];
    NSBezierPath *lanes = [NSBezierPath bezierPath];
    lanes.lineWidth = 1;
    for (int i = 0; i < g_edge_count; i++) {
        int a = g_edges[i].from;
        int b = g_edges[i].to;
        if (a < 0 || b < 0 || a >= g_star_count || b >= g_star_count) {
            continue;
        }
        if (g_stars[a].deleted || g_stars[b].deleted) {
            continue;
        }
        if ((g_stars[a].flags | g_stars[b].flags) & kHidden) {
            continue;
        }
        NSPoint pa = [self pointForStar:g_stars[a] minX:minx minY:miny scale:scale origin:origin];
        NSPoint pb = [self pointForStar:g_stars[b] minX:minx minY:miny scale:scale origin:origin];
        [lanes moveToPoint:pa];
        [lanes lineToPoint:pb];
    }
    [[NSColor colorWithCalibratedRed:0.25 green:0.38 blue:0.55 alpha:0.85] setStroke];
    [lanes stroke];
    if (g_lane_dragging && g_lane_from >= 0 && g_lane_from < g_star_count && !g_stars[g_lane_from].deleted) {
        NSPoint from = [self pointForStar:g_stars[g_lane_from] minX:minx minY:miny scale:scale origin:origin];
        NSPoint to = g_lane_cursor;
        int snapped = g_lane_snap >= 0 && g_lane_snap < g_star_count && !g_stars[g_lane_snap].deleted;
        if (snapped) {
            to = [self pointForStar:g_stars[g_lane_snap] minX:minx minY:miny scale:scale origin:origin];
        }
        NSBezierPath *preview = [NSBezierPath bezierPath];
        preview.lineWidth = 2;
        if (!snapped) {
            CGFloat dash[] = {4, 3};
            [preview setLineDash:dash count:2 phase:0];
        }
        [preview moveToPoint:from];
        [preview lineToPoint:to];
        [[NSColor colorWithCalibratedRed:0.35 green:0.85 blue:0.95 alpha:snapped ? 1 : 0.75] setStroke];
        [preview stroke];
    }
    if (g_fallen_state == kFallenKnown) {
        NSFont *mark_font = [NSFont boldSystemFontOfSize:10];
        for (int i = 0; i < g_fallen_count; i++) {
            double x = g_fallen[i].x;
            double y = g_fallen[i].y;
            int known = g_fallen[i].index >= 0 && g_fallen[i].index < g_base_count &&
                        !g_stars[g_fallen[i].index].deleted &&
                        !(g_stars[g_fallen[i].index].flags & kHidden);
            if (recalc_current()) {
                continue;
            }
            int pinned = 0;
            for (int group = 0; group < g_fallen_empire_count; group++) {
                if (g_fallen_empires[group].owner == g_fallen[i].owner && g_fallen_empires[group].home >= 0) {
                    pinned = 1;
                }
            }
            if (pinned) {
                continue;
            }
            if (known) {
                x = g_stars[g_fallen[i].index].x;
                y = g_stars[g_fallen[i].index].y;
            }
            NSPoint point = [self pointForX:x y:y minX:minx minY:miny scale:scale origin:origin];
            NSColor *color = fallen_color(g_fallen[i].owner);
            [color setStroke];
            CGFloat radius = 14;
            NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:
                NSMakeRect(point.x - radius, point.y - radius, radius * 2, radius * 2)];
            ring.lineWidth = 2;
            [ring stroke];
            if (!known) {
                [color setFill];
                [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(point.x - 3.2, point.y - 3.2, 6.4, 6.4)] fill];
            }
            if (!known || empire_on_star(g_fallen[i].index) < 0) {
                NSDictionary *mark_attrs = @{
                    NSFontAttributeName : mark_font,
                    NSForegroundColorAttributeName : color
                };
                NSString *mark = @"F";
                NSSize mark_size = [mark sizeWithAttributes:mark_attrs];
                [mark drawAtPoint:NSMakePoint(point.x - mark_size.width / 2.0, point.y - 26)
                    withAttributes:mark_attrs];
            }
        }
        if (recalc_current()) {
            for (int i = 0; i < g_recalc_count; i++) {
                int group = -1;
                for (int candidate = 0; candidate < g_fallen_empire_count; candidate++) {
                    if (g_recalc_have[candidate] && g_recalc_owner[candidate] == g_recalc[i].owner) {
                        group = candidate;
                        break;
                    }
                }
                if (group < 0) {
                    continue;
                }
                double x = g_recalc[i].x;
                double y = g_recalc[i].y;
                int index = g_recalc[i].index;
                if (index >= 0 && index < g_base_count && !g_stars[index].deleted &&
                    !(g_stars[index].flags & kHidden)) {
                    x = g_stars[index].x;
                    y = g_stars[index].y;
                }
                NSPoint point = [self pointForX:x y:y minX:minx minY:miny scale:scale origin:origin];
                NSColor *color = fallen_color(g_fallen_empires[group].owner);
                [color setStroke];
                NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:
                    NSMakeRect(point.x - 14, point.y - 14, 28, 28)];
                ring.lineWidth = 2;
                [ring stroke];
            }
        }
        for (int group = 0; group < g_fallen_empire_count; group++) {
            int home = g_fallen_empires[group].home;
            if (home < 0 || home >= g_star_count || g_stars[home].deleted) {
                continue;
            }
            NSPoint point = [self pointForStar:g_stars[home] minX:minx minY:miny scale:scale origin:origin];
            NSColor *color = fallen_color(g_fallen_empires[group].owner);
            [color setStroke];
            CGFloat radius = 16;
            NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:
                NSMakeRect(point.x - radius, point.y - radius, radius * 2, radius * 2)];
            ring.lineWidth = group == g_fallen_selected ? 3 : 2;
            [ring stroke];
            NSDictionary *mark_attrs = @{
                NSFontAttributeName : mark_font,
                NSForegroundColorAttributeName : color
            };
            NSString *mark = [NSString stringWithFormat:@"F%d", group + 1];
            NSSize mark_size = [mark sizeWithAttributes:mark_attrs];
            [mark drawAtPoint:NSMakePoint(point.x - mark_size.width / 2.0, point.y - 28)
                withAttributes:mark_attrs];
        }
    }
    NSFont *font = [NSFont boldSystemFontOfSize:11];
    NSDictionary *label = @{
        NSFontAttributeName : font,
        NSForegroundColorAttributeName : [NSColor colorWithCalibratedWhite:0.05 alpha:1]
    };
    for (int i = 0; i < g_star_count; i++) {
        if (g_stars[i].deleted || (g_stars[i].flags & kHidden)) {
            continue;
        }
        NSPoint point = [self pointForStar:g_stars[i] minX:minx minY:miny scale:scale origin:origin];
        int empire = empire_on_star(i);
        CGFloat radius = empire >= 0 ? 11 : 3.2;
        NSColor *fill = [NSColor colorWithCalibratedRed:0.82 green:0.88 blue:0.95 alpha:1];
        if (empire >= 0) {
            fill = empire_color(empire);
        }
        NSRect dot = NSMakeRect(point.x - radius, point.y - radius, radius * 2, radius * 2);
        [fill setFill];
        [[NSBezierPath bezierPathWithOvalInRect:dot] fill];
        if (empire >= 0 && empire == g_selected) {
            [[NSColor whiteColor] setStroke];
            NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(dot, -4, -4)];
            ring.lineWidth = 2;
            [ring stroke];
        }
        if (empire >= 0) {
            NSString *number = [NSString stringWithFormat:@"%d", g_empires[empire].slot + 1];
            NSSize size = [number sizeWithAttributes:label];
            [number drawAtPoint:NSMakePoint(point.x - size.width / 2.0, point.y - size.height / 2.0)
                 withAttributes:label];
        }
        if (g_lane_dragging && (i == g_lane_from || i == g_lane_snap)) {
            [[NSColor colorWithCalibratedRed:0.35 green:0.85 blue:0.95 alpha:1] setStroke];
            NSBezierPath *ring = [NSBezierPath bezierPathWithOvalInRect:NSInsetRect(dot, -5, -5)];
            ring.lineWidth = 2;
            [ring stroke];
        }
    }
}

- (void)galaxyAt:(NSPoint)point x:(double *)out_x y:(double *)out_y {
    double minx, miny, scale;
    NSPoint origin;
    [self layoutOfMinX:&minx minY:&miny scale:&scale origin:&origin];
    NSPoint center = NSMakePoint(NSMidX(self.bounds), NSMidY(self.bounds));
    double fit_x = center.x + (point.x - g_pan_x - center.x) / g_zoom;
    double fit_y = center.y + (point.y - g_pan_y - center.y) / g_zoom;
    fit_y = self.bounds.size.height - fit_y;
    *out_x = minx + (fit_x - origin.x) / scale;
    *out_y = miny + (fit_y - origin.y) / scale;
    *out_x = g_bound_min_x + g_bound_max_x - *out_x;
    *out_y = g_bound_min_y + g_bound_max_y - *out_y;
}

- (int)starNear:(NSPoint)point normal:(double)normal empire:(double)empire {
    double minx, miny, scale;
    NSPoint origin;
    [self layoutOfMinX:&minx minY:&miny scale:&scale origin:&origin];
    int best = -1;
    double best_dist = empire > normal ? empire * empire : normal * normal;
    for (int i = 0; i < g_star_count; i++) {
        if (g_stars[i].deleted || (g_stars[i].flags & kHidden)) {
            continue;
        }
        NSPoint star = [self pointForStar:g_stars[i] minX:minx minY:miny scale:scale origin:origin];
        double dx = star.x - point.x;
        double dy = star.y - point.y;
        double dist = dx * dx + dy * dy;
        double limit = empire_on_star(i) >= 0 ? empire * empire : normal * normal;
        if (dist < limit && dist < best_dist) {
            best_dist = dist;
            best = i;
        }
    }
    return best;
}

- (int)starAt:(NSPoint)point {
    return [self starNear:point normal:12 empire:18];
}

- (int)snapStarAt:(NSPoint)point {
    return [self starNear:point normal:16 empire:22];
}

- (int)laneAt:(NSPoint)point {
    double minx, miny, scale;
    NSPoint origin;
    [self layoutOfMinX:&minx minY:&miny scale:&scale origin:&origin];
    int best = -1;
    double best_dist = 8.0;
    for (int i = 0; i < g_edge_count; i++) {
        int a = g_edges[i].from;
        int b = g_edges[i].to;
        if (a < 0 || b < 0 || a >= g_star_count || b >= g_star_count) {
            continue;
        }
        if (g_stars[a].deleted || g_stars[b].deleted || ((g_stars[a].flags | g_stars[b].flags) & kHidden)) {
            continue;
        }
        NSPoint pa = [self pointForStar:g_stars[a] minX:minx minY:miny scale:scale origin:origin];
        NSPoint pb = [self pointForStar:g_stars[b] minX:minx minY:miny scale:scale origin:origin];
        double dx = pb.x - pa.x;
        double dy = pb.y - pa.y;
        double len2 = dx * dx + dy * dy;
        if (len2 < 1.0) {
            continue;
        }
        double len = sqrt(len2);
        double cap_a = empire_on_star(a) >= 0 ? 14.0 : 6.0;
        double cap_b = empire_on_star(b) >= 0 ? 14.0 : 6.0;
        if (len <= cap_a + cap_b) {
            continue;
        }
        double t = ((point.x - pa.x) * dx + (point.y - pa.y) * dy) / len2;
        if (t < 0.0) {
            t = 0.0;
        } else if (t > 1.0) {
            t = 1.0;
        }
        double along = t * len;
        if (along < cap_a || along > len - cap_b) {
            continue;
        }
        double dist = hypot(point.x - (pa.x + t * dx), point.y - (pa.y + t * dy));
        if (dist <= best_dist) {
            best_dist = dist;
            best = i;
        }
    }
    return best;
}

- (void)deleteLaneAt:(NSPoint)point {
    int edge = [self laneAt:point];
    if (edge < 0) {
        return;
    }
    remove_edge_at(edge);
    [self setNeedsDisplay:YES];
}

- (void)mouseDown:(NSEvent *)event {
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    int hit = [self starAt:point];
    g_down_point = point;
    g_down_hit = hit;
    g_down_button = (int)event.buttonNumber;
    g_did_drag = 0;
    g_drag_star = -1;
    int home_empire = hit >= 0 ? empire_on_star(hit) : -1;
    int home_fallen = hit >= 0 ? fallen_on_star(hit) : -1;
    int in_empire_move = !g_lane_mode && !g_star_mode && g_fallen_selected < 0;
    if (home_fallen >= 0 && event.buttonNumber == 0 && !g_lane_mode &&
        (g_star_mode || g_fallen_selected != home_fallen)) {
        g_panning = 0;
        enter_fallen_move_mode(home_fallen);
        show_selection();
        [self setNeedsDisplay:YES];
        [self.legend setNeedsDisplay:YES];
        return;
    }
    if (home_empire >= 0 && event.buttonNumber == 0 && !g_lane_mode && !in_empire_move) {
        g_selected = home_empire;
        g_panning = 0;
        enter_empire_move_mode();
        show_selection();
        [self setNeedsDisplay:YES];
        [self.legend setNeedsDisplay:YES];
        return;
    }
    if (hit >= 0 && g_star_mode && event.buttonNumber == 1) {
        remove_star(hit);
        show_selection();
        [self setNeedsDisplay:YES];
        [self.legend setNeedsDisplay:YES];
        return;
    }
    if (g_lane_mode && event.buttonNumber == 1) {
        [self deleteLaneAt:point];
        return;
    }
    if (hit >= 0 && g_star_mode && event.buttonNumber == 0) {
        double gx = 0, gy = 0;
        [self galaxyAt:point x:&gx y:&gy];
        g_drag_star = hit;
        g_grab_x = g_stars[hit].x - gx;
        g_grab_y = g_stars[hit].y - gy;
        g_panning = 0;
        return;
    }
    if (hit < 0) {
        g_panning = 1;
        g_pan_last = point;
        return;
    }
    g_panning = 0;
    if (g_lane_mode && event.buttonNumber == 0) {
        g_lane_from = hit;
        g_lane_snap = -1;
        g_lane_cursor = point;
        g_lane_dragging = 1;
        show_selection();
        [self setNeedsDisplay:YES];
        return;
    }
    if (g_fallen_selected >= 0) {
        if (pin_fallen(hit)) {
            show_selection();
        }
        [self setNeedsDisplay:YES];
        [self.legend setNeedsDisplay:YES];
        return;
    }
    if (hit < 0 || g_selected < 0 || g_selected >= g_empire_count) {
        return;
    }
    int occupied = empire_on_star(hit);
    if (occupied == g_selected) {
        return;
    }
    if (occupied >= 0) {
        int swap = g_empires[g_selected].home;
        g_empires[g_selected].home = g_empires[occupied].home;
        g_empires[occupied].home = swap;
    } else {
        g_empires[g_selected].home = hit;
    }
    show_selection();
    [self setNeedsDisplay:YES];
    [self.legend setNeedsDisplay:YES];
}

- (void)mouseDragged:(NSEvent *)event {
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    if (g_lane_dragging && g_lane_from >= 0) {
        g_lane_cursor = point;
        if (fabs(point.x - g_down_point.x) > 3 || fabs(point.y - g_down_point.y) > 3) {
            g_did_drag = 1;
        }
        int snap = [self snapStarAt:point];
        g_lane_snap = snap == g_lane_from ? -1 : snap;
        [self setNeedsDisplay:YES];
        return;
    }
    if (g_drag_star >= 0 && g_drag_star < g_star_count) {
        g_did_drag = 1;
        double gx = 0, gy = 0;
        [self galaxyAt:point x:&gx y:&gy];
        g_stars[g_drag_star].x = clamp_coord(gx + g_grab_x);
        g_stars[g_drag_star].y = clamp_coord(gy + g_grab_y);
        [self setNeedsDisplay:YES];
        return;
    }
    if (!g_panning) {
        return;
    }
    if (fabs(point.x - g_down_point.x) > 3 || fabs(point.y - g_down_point.y) > 3) {
        g_did_drag = 1;
    }
    g_pan_x += point.x - g_pan_last.x;
    g_pan_y += point.y - g_pan_last.y;
    g_pan_last = point;
    [self setNeedsDisplay:YES];
}

- (void)rightMouseDown:(NSEvent *)event {
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    if (g_lane_mode) {
        [self deleteLaneAt:point];
        return;
    }
    if (!g_star_mode) {
        return;
    }
    int hit = [self starAt:point];
    if (hit < 0) {
        return;
    }
    remove_star(hit);
    show_selection();
    [self setNeedsDisplay:YES];
    [self.legend setNeedsDisplay:YES];
}

- (void)mouseUp:(NSEvent *)event {
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    if (g_lane_dragging) {
        int from = g_lane_from;
        int dragged = g_did_drag;
        int snap = -1;
        if (dragged) {
            snap = [self snapStarAt:point];
            if (snap == from) {
                snap = -1;
            }
        }
        clear_lane_drag();
        g_drag_star = -1;
        g_panning = 0;
        if (dragged && from >= 0 && snap >= 0) {
            add_edge(from, snap);
        }
        show_selection();
        [self setNeedsDisplay:YES];
        return;
    }
    int was_drag = g_drag_star;
    int was_hit = g_down_hit;
    int dragged = g_did_drag;
    int button = g_down_button;
    g_drag_star = -1;
    g_panning = 0;
    if (g_star_mode && was_drag < 0 && was_hit < 0 && !dragged && button == 0) {
        double gx = 0, gy = 0;
        [self galaxyAt:point x:&gx y:&gy];
        if (add_star(gx, gy) >= 0) {
            show_selection();
            [self setNeedsDisplay:YES];
        }
    }
}

- (void)scrollWheel:(NSEvent *)event {
    double delta = event.scrollingDeltaY;
    if (!event.hasPreciseScrollingDeltas) {
        delta *= 8.0;
    }
    double factor = 1.0 + delta * 0.008;
    if (factor < 0.2) {
        factor = 0.2;
    }
    NSPoint cursor = [self convertPoint:event.locationInWindow fromView:nil];
    [self zoomAt:cursor factor:factor];
    [self setNeedsDisplay:YES];
}

- (void)magnifyWithEvent:(NSEvent *)event {
    NSPoint cursor = [self convertPoint:event.locationInWindow fromView:nil];
    [self zoomAt:cursor factor:1.0 + event.magnification];
    [self setNeedsDisplay:YES];
}

@end

@implementation LegendView

- (BOOL)isFlipped {
    return YES;
}

- (void)resetCursorRects {
    [super resetCursorRects];
    [self addCursorRect:self.bounds cursor:[NSCursor arrowCursor]];
}

- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    [[NSColor colorWithCalibratedRed:0.07 green:0.08 blue:0.12 alpha:1] setFill];
    NSRectFill(self.bounds);
    NSFont *font = [NSFont systemFontOfSize:13 weight:NSFontWeightMedium];
    NSDictionary *text_attrs = @{
        NSFontAttributeName : font,
        NSForegroundColorAttributeName : [NSColor colorWithCalibratedWhite:0.92 alpha:1]
    };
    int rows = g_empire_count + g_fallen_empire_count;
    for (int i = 0; i < rows; i++) {
        NSRect row = NSMakeRect(8, 8 + i * kLegendRow, self.bounds.size.width - 16, kLegendRow - 4);
        int fallen_row = i >= g_empire_count;
        int fallen_index = i - g_empire_count;
        if ((!fallen_row && i == g_selected) || (fallen_row && fallen_index == g_fallen_selected)) {
            [[NSColor colorWithCalibratedRed:0.16 green:0.20 blue:0.30 alpha:1] setFill];
            [[NSBezierPath bezierPathWithRoundedRect:row xRadius:6 yRadius:6] fill];
        }
        NSColor *color;
        NSString *text;
        if (fallen_row) {
            color = fallen_color(g_fallen_empires[fallen_index].owner);
            text = [NSString stringWithFormat:@"(F%d) Fallen Empire", fallen_index + 1];
        } else {
            Empire *empire = &g_empires[i];
            color = empire_color(i);
            NSString *who = @"AI";
            if (empire->human) {
                who = @"You";
            } else if (empire->kind == kKindFallen) {
                who = @"AI Fallen";
            } else if (empire->kind == kKindNomadic) {
                who = @"AI Nomadic";
            }
            if (!empire->human && empire->detail[0]) {
                NSString *trait = [NSString stringWithUTF8String:empire->detail] ?: @"";
                text = [NSString stringWithFormat:@"(%d) %@ - %@", empire->slot + 1, who, trait];
            } else {
                text = [NSString stringWithFormat:@"(%d) %@", empire->slot + 1, who];
            }
        }
        NSRect dot = NSMakeRect(row.origin.x + 8, row.origin.y + (row.size.height - 14) / 2.0, 14, 14);
        [color setFill];
        [[NSBezierPath bezierPathWithOvalInRect:dot] fill];
        NSSize text_size = [text sizeWithAttributes:text_attrs];
        CGFloat text_y = row.origin.y + (row.size.height - text_size.height) / 2.0;
        [text drawAtPoint:NSMakePoint(row.origin.x + 30, text_y) withAttributes:text_attrs];
    }
}

- (void)mouseDown:(NSEvent *)event {
    NSPoint point = [self convertPoint:event.locationInWindow fromView:nil];
    int row = (int)((point.y - 8) / kLegendRow);
    if (row < 0 || row >= g_empire_count + g_fallen_empire_count) {
        return;
    }
    if (row >= g_empire_count) {
        enter_fallen_move_mode(row - g_empire_count);
    } else {
        g_selected = row;
        enter_empire_move_mode();
    }
    show_selection();
    [self setNeedsDisplay:YES];
    [self.map setNeedsDisplay:YES];
}

@end

static void layout_legend(void) {
    if (!g_legend_view) {
        return;
    }
    int rows = g_empire_count + g_fallen_empire_count;
    [g_legend_view setFrame:NSMakeRect(0, 0, 364, 8 + rows * kLegendRow)];
}

// Frames are in the root view, which fills the loading-screen window.
// The map grows with that window. Buttons stay on the bottom edge.
static void layout_picker(NSView *root) {
    CGFloat width = root.bounds.size.width;
    CGFloat height = root.bounds.size.height;
    if (width < 64 || height < 64) {
        return;
    }
    NSTextField *help = nil;
    NSTextField *detail = nil;
    NSView *map = nil;
    NSView *scroll = nil;
    NSButton *empires = nil;
    NSButton *stars = nil;
    NSButton *lanes = nil;
    NSButton *done = nil;
    for (NSView *sub in root.subviews) {
        if ([sub isKindOfClass:[MapView class]]) {
            map = sub;
        } else if ([sub isKindOfClass:[NSScrollView class]]) {
            scroll = sub;
        } else if ([sub isKindOfClass:[NSButton class]]) {
            if (sub.tag == 3) stars = (NSButton *)sub;
            else if (sub.tag == 4) lanes = (NSButton *)sub;
            else if (sub.tag == 5) done = (NSButton *)sub;
            else if (sub.tag == 7) empires = (NSButton *)sub;
        } else if ([sub isKindOfClass:[NSTextField class]]) {
            if (sub.tag == 2) help = (NSTextField *)sub;
            else if (sub.tag == 1) detail = (NSTextField *)sub;
        }
    }
    CGFloat help_h = 36;
    if (help) {
        help.frame = NSMakeRect(16, height - help_h - 8, width * 0.62, help_h);
    }
    CGFloat play_h = 48;
    CGFloat margin = 14;
    CGFloat map_bottom = margin + play_h + 10;
    CGFloat map_h = height - help_h - 8 - 8 - map_bottom;
    if (map_h < 80) {
        map_h = 80;
    }
    CGFloat legend_w = 384;
    if (width < 1100) {
        legend_w = floor(width * 0.30);
    }
    if (legend_w < 200) {
        legend_w = 200;
    }
    CGFloat gap = 12;
    CGFloat map_w = width - gap * 3 - legend_w;
    if (map_w < 200) {
        legend_w = width * 0.28;
        if (legend_w < 160) {
            legend_w = 160;
        }
        map_w = width - gap * 3 - legend_w;
    }
    if (map) {
        map.frame = NSMakeRect(gap, map_bottom, map_w, map_h);
    }
    if (scroll) {
        scroll.frame = NSMakeRect(gap * 2 + map_w, map_bottom, legend_w, map_h);
    }
    CGFloat play_w = 200;
    CGFloat lanes_w = 118;
    CGFloat stars_w = 118;
    CGFloat empires_w = 132;
    CGFloat mode_h = 32;
    CGFloat mode_gap = 4;
    CGFloat group_gap = 16;
    CGFloat right = width - 16;
    CGFloat play_top = margin;
    if (done) {
        done.frame = NSMakeRect(right - play_w, play_top, play_w, play_h);
        right = NSMinX(done.frame);
    }
    CGFloat mode_top = play_top + play_h - mode_h;
    if (stars) {
        stars.frame = NSMakeRect(right - group_gap - stars_w, mode_top, stars_w, mode_h);
        right = NSMinX(stars.frame);
    }
    if (lanes) {
        lanes.frame = NSMakeRect(right - mode_gap - lanes_w, mode_top, lanes_w, mode_h);
        right = NSMinX(lanes.frame);
    }
    if (empires) {
        empires.frame = NSMakeRect(right - mode_gap - empires_w, mode_top, empires_w, mode_h);
        right = NSMinX(empires.frame);
    }
    (void)detail;
}

@interface PickerRoot : NSView
@end

@implementation PickerRoot

- (void)setFrame:(NSRect)frame {
    [super setFrame:frame];
    layout_picker(self);
}

- (void)resetCursorRects {
    [super resetCursorRects];
    [self addCursorRect:self.bounds cursor:[NSCursor arrowCursor]];
}

- (void)drawRect:(NSRect)dirty {
    (void)dirty;
    [[NSColor colorWithCalibratedRed:0.04 green:0.05 blue:0.09 alpha:1] setFill];
    NSRectFill(self.bounds);
}

- (BOOL)acceptsFirstMouse:(NSEvent *)event {
    (void)event;
    return YES;
}

@end

@interface PickController : NSObject <NSWindowDelegate>
@property(nonatomic, assign) NSWindow *window;
@property(nonatomic, assign) BOOL embedded;
@property(nonatomic, assign) BOOL finished;
@end

@implementation PickController

- (void)done:(id)sender {
    (void)sender;
    write_homes();
    if (self.embedded) {
        self.finished = YES;
        return;
    }
    [NSApp stopModal];
    [self.window close];
}

- (void)showEmpires:(id)sender {
    (void)sender;
    g_lane_mode = 0;
    g_star_mode = 0;
    clear_lane_drag();
    g_drag_star = -1;
    update_mode_buttons();
    show_selection();
    [g_map setNeedsDisplay:YES];
}

- (void)toggleLanes:(id)sender {
    (void)sender;
    g_lane_mode = 1;
    g_star_mode = 0;
    clear_lane_drag();
    g_drag_star = -1;
    update_mode_buttons();
    show_selection();
    [g_map setNeedsDisplay:YES];
}

- (void)toggleStars:(id)sender {
    (void)sender;
    g_star_mode = 1;
    g_lane_mode = 0;
    clear_lane_drag();
    g_drag_star = -1;
    update_mode_buttons();
    show_selection();
    [g_map setNeedsDisplay:YES];
}

- (void)windowWillClose:(NSNotification *)note {
    (void)note;
    write_keep();
    if (self.embedded) {
        self.finished = YES;
        return;
    }
    [NSApp stopModal];
}

@end

static void ui_log(NSString *line) {
    if (!line) {
        return;
    }
    FILE *file = fopen("/tmp/stellaris-cheat-menu.log", "a");
    if (!file) {
        return;
    }
    fprintf(file, "%s\n", line.UTF8String);
    fclose(file);
}

static void log_window_list(NSWindow *chosen) {
    int count = 0;
    for (NSWindow *window in NSApp.windows) {
        if (count >= 12) {
            ui_log(@"start map window list truncated");
            break;
        }
        count++;
        NSString *content = window.contentView ? NSStringFromClass([window.contentView class]) : @"none";
        NSMutableString *subs = [NSMutableString string];
        NSInteger shown = 0;
        for (NSView *sub in window.contentView.subviews) {
            if (shown >= 4) {
                break;
            }
            if (shown) {
                [subs appendString:@","];
            }
            [subs appendString:NSStringFromClass([sub class])];
            shown++;
        }
        ui_log([NSString stringWithFormat:@"start map window%@ \"%@\" %.0fx%.0f visible %d level %ld %@ content %@ subs %@",
                                          window == chosen ? @" chosen" : @"",
                                          window.title ?: @"",
                                          window.frame.size.width,
                                          window.frame.size.height,
                                          window.isVisible ? 1 : 0,
                                          (long)window.level,
                                          NSStringFromClass([window class]),
                                          content,
                                          subs]);
    }
}

// The loading screen is the game's own window. Prefer one titled Stellaris.
static NSWindow *game_host_window(void) {
    NSWindow *titled = nil;
    CGFloat titled_area = 0;
    NSWindow *best = nil;
    CGFloat best_area = 0;
    for (NSWindow *candidate in NSApp.windows) {
        if (!candidate.isVisible || [candidate isKindOfClass:[NSPanel class]]) {
            continue;
        }
        CGFloat width = candidate.frame.size.width;
        CGFloat height = candidate.frame.size.height;
        if (width < 400 || height < 300) {
            continue;
        }
        CGFloat area = width * height;
        NSString *title = candidate.title ?: @"";
        if ([title rangeOfString:@"tellaris" options:NSCaseInsensitiveSearch].location != NSNotFound &&
            area > titled_area) {
            titled_area = area;
            titled = candidate;
        }
        if (area > best_area) {
            best_area = area;
            best = candidate;
        }
    }
    return titled ?: best;
}

static PickerRoot *build_picker_root(PickController *controller, NSRect frame) {
    PickerRoot *root = [[PickerRoot alloc] initWithFrame:frame];
    root.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    root.wantsLayer = YES;
    root.layer.backgroundColor = [[NSColor colorWithSRGBRed:0.04 green:0.05 blue:0.09 alpha:1] CGColor];
    root.layer.opaque = YES;
    if (@available(macOS 10.14, *)) {
        root.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    }

    NSTextField *label = [NSTextField labelWithString:@"Set Starting Position & Edit Map"];
    label.translatesAutoresizingMaskIntoConstraints = YES;
    label.tag = 2;
    label.maximumNumberOfLines = 1;
    label.font = [NSFont systemFontOfSize:18 weight:NSFontWeightSemibold];
    label.textColor = [NSColor colorWithSRGBRed:0.93 green:0.84 blue:0.55 alpha:1];
    label.lineBreakMode = NSLineBreakByTruncatingTail;
    g_help = label;
    refresh_help();

    MapView *map = [[MapView alloc] initWithFrame:NSMakeRect(12, 52, 860, 752)];
    map.translatesAutoresizingMaskIntoConstraints = YES;
    int legend_rows = g_empire_count + g_fallen_empire_count;
    LegendView *legend = [[LegendView alloc] initWithFrame:NSMakeRect(0, 0, 364, 8 + legend_rows * kLegendRow)];
    legend.translatesAutoresizingMaskIntoConstraints = YES;
    map.legend = legend;
    legend.map = map;
    g_legend_view = legend;
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(884, 52, 384, 752)];
    scroll.translatesAutoresizingMaskIntoConstraints = YES;
    scroll.hasVerticalScroller = YES;
    scroll.drawsBackground = NO;
    scroll.borderType = NSNoBorder;
    scroll.documentView = legend;

    NSButton *done = [NSButton buttonWithTitle:@"Play" target:controller action:@selector(done:)];
    done.translatesAutoresizingMaskIntoConstraints = YES;
    done.tag = 5;
    done.bordered = NO;
    done.wantsLayer = YES;
    g_done_button = done;
    NSButton *empires = [NSButton buttonWithTitle:@"Move empires" target:controller action:@selector(showEmpires:)];
    empires.translatesAutoresizingMaskIntoConstraints = YES;
    empires.tag = 7;
    empires.bordered = NO;
    empires.wantsLayer = YES;
    g_empire_button = empires;
    NSButton *lanes = [NSButton buttonWithTitle:@"Edit lanes" target:controller action:@selector(toggleLanes:)];
    lanes.translatesAutoresizingMaskIntoConstraints = YES;
    lanes.tag = 4;
    lanes.bordered = NO;
    lanes.wantsLayer = YES;
    g_lane_button = lanes;
    NSButton *stars = [NSButton buttonWithTitle:@"Edit stars" target:controller action:@selector(toggleStars:)];
    stars.translatesAutoresizingMaskIntoConstraints = YES;
    stars.tag = 3;
    stars.bordered = NO;
    stars.wantsLayer = YES;
    g_star_button = stars;
    g_map = map;
    g_detail = nil;

    [root addSubview:label];
    [root addSubview:map];
    [root addSubview:scroll];
    [root addSubview:empires];
    [root addSubview:lanes];
    [root addSubview:stars];
    [root addSubview:done];
    update_mode_buttons();
    layout_picker(root);
    return root;
}

static NSTimer *make_fallen_timer(void) {
    NSTimer *fallen_timer = [NSTimer timerWithTimeInterval:0.4 repeats:YES block:^(NSTimer *tick) {
        int changed = 0;
        if (g_fallen_state == kFallenPending && poll_fallen()) {
            changed = 1;
        }
        if (poll_recalc()) {
            changed = 1;
        }
        if (!changed) {
            return;
        }
        refresh_help();
        [g_map setNeedsDisplay:YES];
        [g_legend_view setNeedsDisplay:YES];
        (void)tick;
    }];
    [[NSRunLoop currentRunLoop] addTimer:fallen_timer forMode:NSRunLoopCommonModes];
    return fallen_timer;
}

// The loading screen is an OpenGL drawable on SDLView. Removing that view
// from the window destroys the drawable, and Play then crashes on the next
// frame. Leave SDLView in place. Drop the drawable while the picker is up,
// then update the same context so the game can draw again.
static id object_ivar(id object, const char *name) {
    if (!object) {
        return nil;
    }
    Ivar ivar = class_getInstanceVariable(object_getClass(object), name);
    if (!ivar) {
        return nil;
    }
    const char *type = ivar_getTypeEncoding(ivar);
    if (!type || type[0] != '@') {
        return nil;
    }
    return object_getIvar(object, ivar);
}

static void *raw_ivar(id object, const char *name) {
    if (!object) {
        return NULL;
    }
    Ivar ivar = class_getInstanceVariable(object_getClass(object), name);
    if (!ivar) {
        return NULL;
    }
    return *(void **)((uint8_t *)(__bridge void *)object + ivar_getOffset(ivar));
}

static NSArray *window_gl_contexts(NSWindow *window) {
    NSMutableArray *found = [NSMutableArray array];
    id data = object_ivar(window.delegate, "_data");
    id contexts = object_ivar(data, "_nscontexts");
    if ([contexts isKindOfClass:[NSArray class]]) {
        for (id context in contexts) {
            if ([context isKindOfClass:[NSOpenGLContext class]]) {
                [found addObject:context];
            }
        }
    }
    NSOpenGLContext *current = [NSOpenGLContext currentContext];
    if (current && ![found containsObject:current]) {
        [found addObject:current];
    }
    ui_log([NSString stringWithFormat:@"start map gl contexts %lu delegate %@",
                                      (unsigned long)found.count,
                                      NSStringFromClass([window.delegate class])]);
    return found;
}

static NSArray<NSNumber *> *pause_gl(NSArray *contexts, NSWindow *host) {
    NSMutableArray<NSNumber *> *running = [NSMutableArray array];
    for (NSOpenGLContext *context in contexts) {
        if (context.view.window && context.view.window != host) {
            [running addObject:@0];
            continue;
        }
        CVDisplayLinkRef link = (CVDisplayLinkRef)raw_ivar(context, "displayLink");
        int was_running = link && CVDisplayLinkIsRunning(link);
        [running addObject:@(was_running)];
        if (was_running) {
            CVDisplayLinkStop(link);
        }
        [context clearDrawable];
    }
    return running;
}

static void resume_gl(NSArray *contexts, NSArray<NSNumber *> *running, NSView *view, NSWindow *host) {
    NSUInteger index = 0;
    for (NSOpenGLContext *context in contexts) {
        if (context.view.window && context.view.window != host) {
            index++;
            continue;
        }
        if (context.view == nil && view) {
            [context setView:view];
        }
        [context update];
        int was_running = index < running.count ? running[index].intValue : 0;
        index++;
        if (!was_running) {
            continue;
        }
        CVDisplayLinkRef link = (CVDisplayLinkRef)raw_ivar(context, "displayLink");
        if (link) {
            CVDisplayLinkStart(link);
        }
    }
}

static id g_cursor_monitor;
static id g_key_monitor;

static void install_map_monitors(void) {
    if (!g_cursor_monitor) {
        NSEventMask moved = NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged |
                            NSEventMaskRightMouseDragged | NSEventMaskOtherMouseDragged |
                            NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown |
                            NSEventMaskMouseEntered | NSEventMaskCursorUpdate;
        g_cursor_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:moved handler:^NSEvent *(NSEvent *event) {
            [[NSCursor arrowCursor] set];
            return event;
        }];
    }
    if (!g_key_monitor) {
        g_key_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown handler:^NSEvent *(NSEvent *event) {
            if (event.keyCode != 53) {
                return event;
            }
            unselect_for_escape();
            return nil;
        }];
    }
}

static void remove_map_monitors(void) {
    if (g_cursor_monitor) {
        [NSEvent removeMonitor:g_cursor_monitor];
        g_cursor_monitor = nil;
    }
    if (g_key_monitor) {
        [NSEvent removeMonitor:g_key_monitor];
        g_key_monitor = nil;
    }
}

// A modal session on the game window can leave the click that closed the map
// without a mouse-up, and can leave the game view out of the responder chain.
// Put both back or every later click needs a second click.
static void release_stuck_mouse(NSWindow *host, NSView *content, NSResponder *first) {
    if (!host) {
        return;
    }
    [NSApp activateIgnoringOtherApps:YES];
    [host makeKeyAndOrderFront:nil];
    NSResponder *responder = first;
    if (!responder || responder == (NSResponder *)g_map) {
        responder = content;
    }
    if (responder) {
        [host makeFirstResponder:responder];
    }
    NSEventMask mice = NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp | NSEventMaskRightMouseDown |
                       NSEventMaskRightMouseUp | NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp |
                       NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged | NSEventMaskRightMouseDragged |
                       NSEventMaskOtherMouseDragged;
    [NSApp discardEventsMatchingMask:mice beforeEvent:nil];
    if (!content) {
        return;
    }
    NSPoint local = [host convertPointFromScreen:[NSEvent mouseLocation]];
    NSEvent *up = [NSEvent mouseEventWithType:NSEventTypeLeftMouseUp
                                     location:local
                                modifierFlags:0
                                    timestamp:[NSProcessInfo processInfo].systemUptime
                                 windowNumber:host.windowNumber
                                      context:nil
                                  eventNumber:0
                                   clickCount:1
                                     pressure:0];
    if (up) {
        [content mouseUp:up];
    }
}

static void restore_game_clicks(NSWindow *host, NSView *content, NSResponder *old_first,
                                NSResponder *content_next, NSResponder *window_next) {
    if (content && content_next && content.nextResponder != content_next) {
        content.nextResponder = content_next;
    }
    if (window_next && host.nextResponder != window_next) {
        host.nextResponder = window_next;
    }
    release_stuck_mouse(host, content, old_first);
}

// The frame that follows the map can stick the mouse again. Call this
// once that frame has returned.
void startmap_release_mouse(void) {
    NSWindow *host = game_host_window();
    if (!host) {
        return;
    }
    release_stuck_mouse(host, host.contentView, host.firstResponder);
}

static void attach_picker(NSWindow *host, PickerRoot *root, PickController *controller) {
    controller.embedded = YES;
    controller.window = host;
    controller.finished = NO;
    NSView *content = host.contentView;
    NSArray *contexts = window_gl_contexts(host);
    NSArray<NSNumber *> *links_running = nil;
    int pushed = 0;
    NSModalSession session = nil;
    BOOL old_moved = host.acceptsMouseMovedEvents;
    NSResponder *old_first = host.firstResponder;
    NSResponder *content_next = content.nextResponder;
    NSResponder *window_next = host.nextResponder;
    @try {
        links_running = pause_gl(contexts, host);
        ui_log(@"start map covering the loading view");
        root.frame = NSMakeRect(0, 0, content.bounds.size.width, content.bounds.size.height);
        root.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [content addSubview:root positioned:NSWindowAbove relativeTo:nil];
        [host makeKeyAndOrderFront:nil];
        [host makeFirstResponder:g_map];
        host.acceptsMouseMovedEvents = YES;
        [NSCursor unhide];
        [[NSCursor arrowCursor] push];
        [[NSCursor arrowCursor] set];
        pushed = 1;
        install_map_monitors();
        [host invalidateCursorRectsForView:root];
        session = [NSApp beginModalSessionForWindow:host];
        while (!controller.finished && host.isVisible) {
            @autoreleasepool {
                if (root.superview != content) {
                    [content addSubview:root positioned:NSWindowAbove relativeTo:nil];
                }
                NSModalResponse response = [NSApp runModalSession:session];
                if (response != NSModalResponseContinue) {
                    break;
                }
            }
            [[NSCursor arrowCursor] set];
            [NSThread sleepForTimeInterval:0.02];
        }
        if (!controller.finished) {
            write_keep();
        }
    } @finally {
        if (old_first && old_first != g_map) {
            [host makeFirstResponder:old_first];
        }
        [root removeFromSuperview];
        resume_gl(contexts, links_running, content, host);
        if (session) {
            [NSApp endModalSession:session];
        }
        remove_map_monitors();
        host.acceptsMouseMovedEvents = old_moved;
        if (pushed) {
            [NSCursor pop];
        }
        restore_game_clicks(host, content, old_first, content_next, window_next);
        ui_log(@"start map restored the loading view");
    }
}

static void present_in_own_window(PickerRoot *root, PickController *controller) {
    NSRect frame = NSMakeRect(0, 0, 1280, 900);
    [root setFrame:frame];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:frame
                                                   styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                     backing:NSBackingStoreBuffered
                                                       defer:NO];
    window.title = @"Choose starting systems";
    window.releasedWhenClosed = NO;
    window.backgroundColor = [NSColor colorWithCalibratedRed:0.04 green:0.05 blue:0.09 alpha:1];
    controller.embedded = NO;
    controller.window = window;
    window.delegate = controller;
    window.contentView = root;
#ifdef STARTMAP_STANDALONE
    window.level = NSFloatingWindowLevel;
    window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                                NSWindowCollectionBehaviorFullScreenAuxiliary;
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [window center];
    [window makeKeyAndOrderFront:nil];
    [window makeFirstResponder:g_map];
    [NSApp activateIgnoringOtherApps:YES];
#else
    window.level = NSModalPanelWindowLevel;
    window.collectionBehavior = NSWindowCollectionBehaviorFullScreenAuxiliary;
    [window center];
    [window makeKeyAndOrderFront:nil];
    [window makeFirstResponder:g_map];
#endif
    window.acceptsMouseMovedEvents = YES;
    [[NSCursor arrowCursor] set];
    install_map_monitors();
    [NSApp runModalForWindow:window];
    remove_map_monitors();
}

int present_start_map(const char *map_path, const char *choice_path) {
    reset_map_state();
    if (!map_path || !choice_path || !load_map(map_path)) {
        return 1;
    }
    g_choice = fopen(choice_path, "w");
    if (!g_choice) {
        return 1;
    }
    @autoreleasepool {
        [NSApplication sharedApplication];
        PickController *controller = [PickController new];
#ifdef STARTMAP_STANDALONE
        NSWindow *host = nil;
#else
        NSWindow *host = game_host_window();
        log_window_list(host);
        if (host && !host.contentView) {
            ui_log(@"start map host has no content view");
            host = nil;
        }
#endif
        NSRect frame = NSMakeRect(0, 0, 1280, 900);
        if (host && host.contentView) {
            NSSize size = host.contentView.bounds.size;
            frame = NSMakeRect(0, 0, size.width, size.height);
            if (frame.size.width < 64 || frame.size.height < 64) {
                frame = NSMakeRect(0, 0, 1280, 900);
            }
        }
        PickerRoot *root = build_picker_root(controller, frame);
        NSTimer *fallen_timer = make_fallen_timer();
        if (host) {
            ui_log([NSString stringWithFormat:@"start map attached to \"%@\"", host.title ?: @""]);
            attach_picker(host, root, controller);
        } else {
#ifndef STARTMAP_STANDALONE
            ui_log(@"start map separate window");
#endif
            present_in_own_window(root, controller);
        }
        [fallen_timer invalidate];
        write_keep();
    }
    return g_wrote ? 0 : 1;
}

#ifdef STARTMAP_STANDALONE
int main(int argc, char **argv) {
    if (argc < 3) {
        return 1;
    }
    return present_start_map(argv[1], argv[2]);
}
#endif
