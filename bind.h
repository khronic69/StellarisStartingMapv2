#pragma once

// Resolved from the running Stellaris binary. A missing name or pattern
// leaves the plugin unloaded. Offsets are not a version list.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct StartmapBind {
    void *game_state;
    void *galactic_db;
    void *reorder;
    void *static_empires;
    void *fallen;
    void *find_suitable;
    void *frame;
    void *add_hyperlane;
    void *remove_hyperlane;
    void *get_owner;
    void *is_fallen;
    void *create_star;
    void *set_coord;
    void *name_ctor;
    void *name_dtor;
    void *insert_ref;
    void *human_owner;
    void *yield_got;
    void *grow_planet_lists;
    ptrdiff_t system_array;
    ptrdiff_t hyperlanes;
    ptrdiff_t coord;
    ptrdiff_t coord_x;
    ptrdiff_t coord_y;
    ptrdiff_t star_class;
    ptrdiff_t human_data;
    ptrdiff_t human_count;
    ptrdiff_t human_stride;
    ptrdiff_t neighbors;
    ptrdiff_t lane_stride;
    ptrdiff_t lane_other;
    ptrdiff_t object_id;
    ptrdiff_t db_entries;
    ptrdiff_t db_count;
    ptrdiff_t db_object;
    ptrdiff_t entry_stride;
    ptrdiff_t array_data;
    ptrdiff_t array_count;
    ptrdiff_t planet_lists;
    uint32_t id_mask;
    int have_neighbors;
    int have_fallen_pin;
    // Hyperlane-count checks that load a galactic object by id. A removed star
    // leaves a null there. A miss leaves the count at 0 and deletes stay off.
    void *hole_site[4];
    void *hole_skip[4];
    void *hole_next[4];
    int hole_reg[4];
    int hole_count;
    // The matrix walk reads one more field. Both branches use the object, so a
    // null writes the skipped slot and leaves the iteration.
    void *slot_site[4];
    void *slot_step[4];
    void *slot_back[4];
    int slot_obj[4];
    int slot_idx[4];
    int slot_out[4];
    int slot_val[4];
    uint32_t slot_load[4];
    int slot_uxtw[4];
    int slot_count;
} StartmapBind;

extern StartmapBind g_bind;

int startmap_bind_file(const char *path, uintptr_t slide, const char *skip, StartmapBind *out);
const char *startmap_bind_reason(void);
int startmap_arm_delete_guard(void);

void cheat_log(const char *text);
void *cheat_hook(void *site, void *replacement);
int cheat_protect_write(void *address, size_t size);
int startmap_hooks_seal(void);

#ifdef __cplusplus
}
#endif
