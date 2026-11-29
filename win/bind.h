#pragma once

// Resolved from the Windows Stellaris binary. A missing sentence or shape
// leaves that feature off. Offsets are not a version list.

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct StartmapBind {
    uint8_t *game_state;
    uint8_t *galactic_db;
    uint8_t *reorder;
    uint8_t *static_empires;
    uint8_t *add_hyperlane;
    uint8_t *remove_hyperlane;
    uint8_t *human_count;
    uint8_t *create_star;
    uint8_t *name_header;
    uint8_t *name_tail;
    uint8_t *array_new;
    uint8_t *array_free;
    uint8_t *grow_planet_lists;
    ptrdiff_t system_array;
    ptrdiff_t hyperlanes;
    ptrdiff_t coord_disp;
    ptrdiff_t coord_slot;
    ptrdiff_t coord_x;
    ptrdiff_t coord_y;
    ptrdiff_t lane_stride;
    ptrdiff_t lane_other;
    ptrdiff_t object_id;
    ptrdiff_t db_entries;
    ptrdiff_t db_count;
    ptrdiff_t db_object;
    ptrdiff_t entry_stride;
    ptrdiff_t array_data;
    ptrdiff_t array_count;
    ptrdiff_t array_cap;
    ptrdiff_t star_class;
    ptrdiff_t coord_at;
    ptrdiff_t planet_lists;
    uint32_t id_mask;
    int steal_reorder;
    int steal_static;
    int have_static;
    int have_lanes;
    int have_humans;
    int have_create;
    int meta_reg;
    int static_resizes;
    int static_calls_reorder;
    // Lane-distance checks that load a galactic object by id and read its
    // hyperlane count. A removed star leaves a null at that id.
    uint8_t *hole_site[4];
    uint8_t *hole_skip[4];
    uint8_t *hole_next[4];
    int hole_reg[4];
    int hole_len[4];
    int hole_count;
    // The matrix walk reads one more field of each object. Both of its
    // branches use that object, so a null has to leave the iteration.
    uint8_t *slot_site[4];
    uint8_t *slot_skip[4];
    uint8_t *slot_next[4];
    uint8_t *slot_step[4];
    int slot_reg[4];
    int slot_len[4];
    int slot_count;
} StartmapBind;

int startmap_bind(const char *path, uintptr_t base, const char *skip, StartmapBind *out);
const char *startmap_bind_reason(void);

#ifdef __cplusplus
}
#endif
