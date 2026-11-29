#pragma once

// The window edits this model, then returns. Kept means the game's homes stay.

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int index;
    double x, y, ox, oy;
    int flags;
    int added;
    int deleted;
} MapStar;

typedef struct {
    int from, to;
} MapEdge;

typedef struct {
    int slot;
    int home;
    int human;
} MapEmpire;

typedef struct {
    MapStar *stars;
    int star_count;
    int base_count;
    MapEdge *edges;
    int edge_count;
    int edge_cap;
    MapEdge *original;
    int original_count;
    MapEmpire *empires;
    int empire_count;
    int kept;
} MapModel;

// Blocks on this thread until Play or the window closes.
// Returns 1 when the window was shown. Closing sets model->kept.
int startmap_show(MapModel *model);

#ifdef __cplusplus
}
#endif
