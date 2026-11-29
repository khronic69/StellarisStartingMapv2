// Map editor in a borderless popup owned by the Stellaris window. It covers that
// window's client area, so it stays on the same screen. A child window is invisible
// under this build's flip-model swap chain, so the editor is an owned popup.
// Stored coordinates stay in game space. The view is turned 180 degrees.

#include "map.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { kHidden = 4, kLegendRow = 40 };
enum { kShapeSquare = 0, kShapeDiamond = 1, kShapeSnowflake = 2 };
static const double kGalaxyLimit = (double)0x2FAF080;
static const double kPi = 3.14159265358979323846;

static MapModel *g_model;
static int g_selected;
static int g_lane_mode;
static int g_star_mode;
static int g_lane_from = -1;
static int g_lane_snap = -1;
static int g_lane_dragging;
static int g_drag_star = -1;
static int g_down_hit = -1;
static int g_down_button;
static int g_did_drag;
static double g_grab_x;
static double g_grab_y;
static POINT g_down_point;
static POINT g_lane_cursor;
static int g_have_bounds;
static double g_bound_min_x, g_bound_max_x, g_bound_min_y, g_bound_max_y;
static double g_zoom = 1;
static double g_pan_x;
static double g_pan_y;
static int g_panning;
static int g_tracking;
static POINT g_pan_last;
static int g_legend_scroll;
static int g_finished;

static RECT g_map_rect;
static RECT g_legend_rect;
static RECT g_empire_btn;
static RECT g_lane_btn;
static RECT g_star_btn;
static RECT g_done_btn;
static RECT g_hub_gen_btn;
static RECT g_hub_shape_btn;
static RECT g_hub_ratio_btn;
static RECT g_hub_bridge_btn;
static RECT g_hub_fe_btn;
static RECT g_hub_grid_btn;
static RECT g_hub_ring_btn;
static RECT g_hub_dist_btn;

static int g_hub_shape = kShapeSquare;
static int g_hub_grid = 0; /* grid spacing selector: 20, 15, 10 */
static int g_hub_ring_spacing = 120; /* outer ring radius in game units */
static int g_hub_cluster_distance = 230; /* player cluster center radius */
static int g_hub_ratio_pct = 20;
static int g_hub_bridges = 0;
static int g_hub_fallen = 0;
static int g_hub_applied = 0;
static uint64_t g_hub_seed = 0;
static int g_hub_fe_stars[16];
static int g_hub_fe_count = 0;

static int point_in(const RECT *rect, int x, int y) {
    return x >= rect->left && x < rect->right && y >= rect->top && y < rect->bottom;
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

static void order_ends(int *a, int *b) {
    if (*a > *b) {
        int swap = *a;
        *a = *b;
        *b = swap;
    }
}

static int find_edge(const MapEdge *list, int count, int from, int to) {
    order_ends(&from, &to);
    for (int i = 0; i < count; i++) {
        if (list[i].from == from && list[i].to == to) {
            return i;
        }
    }
    return -1;
}

static int add_edge(int from, int to) {
    MapModel *model = g_model;
    if (!model || from < 0 || to < 0 || from >= model->star_count || to >= model->star_count || from == to) {
        return 0;
    }
    if (model->stars[from].deleted || model->stars[to].deleted) {
        return 0;
    }
    order_ends(&from, &to);
    if (find_edge(model->edges, model->edge_count, from, to) >= 0) {
        return 0;
    }
    if (model->edge_count >= 16000) {
        return 0;
    }
    if (model->edge_count >= model->edge_cap) {
        int cap = model->edge_cap ? model->edge_cap * 2 : 32;
        if (cap > 16000) {
            cap = 16000;
        }
        MapEdge *grown = (MapEdge *)realloc(model->edges, (size_t)cap * sizeof(MapEdge));
        if (!grown) {
            return 0;
        }
        model->edges = grown;
        model->edge_cap = cap;
    }
    model->edges[model->edge_count].from = from;
    model->edges[model->edge_count].to = to;
    model->edge_count++;
    return 1;
}

static void remove_edge_at(int index) {
    MapModel *model = g_model;
    if (!model || index < 0 || index >= model->edge_count) {
        return;
    }
    memmove(&model->edges[index], &model->edges[index + 1],
            (size_t)(model->edge_count - index - 1) * sizeof(MapEdge));
    model->edge_count--;
}

static void clear_lane_drag(void) {
    g_lane_from = -1;
    g_lane_snap = -1;
    g_lane_dragging = 0;
}

static int empire_on_star(int star) {
    if (!g_model) {
        return -1;
    }
    for (int i = 0; i < g_model->empire_count; i++) {
        if (g_model->empires[i].home == star) {
            return i;
        }
    }
    return -1;
}

static int live_star_count(void) {
    int live = 0;
    for (int i = 0; i < g_model->star_count; i++) {
        if (!g_model->stars[i].deleted) {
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
    for (int i = 0; i < g_model->edge_count; i++) {
        int from = g_model->edges[i].from;
        int to = g_model->edges[i].to;
        if (from == index || to == index) {
            continue;
        }
        if (shift) {
            shift_ref(&from, index);
            shift_ref(&to, index);
        }
        g_model->edges[write].from = from;
        g_model->edges[write].to = to;
        write++;
    }
    g_model->edge_count = write;
}

static int remove_star(int index) {
    if (index < 0 || index >= g_model->star_count || g_model->stars[index].deleted) {
        return 0;
    }
    if (empire_on_star(index) >= 0 || live_star_count() <= 1) {
        return 0;
    }
    if (g_lane_from == index) {
        g_lane_from = -1;
        g_lane_dragging = 0;
    }
    if (g_lane_snap == index) {
        g_lane_snap = -1;
    }
    if (!g_model->stars[index].added) {
        g_model->stars[index].deleted = 1;
        strip_edges(index, 0);
        for (int i = 0; i < g_hub_fe_count; i++) {
            if (g_hub_fe_stars[i] == index) {
                g_hub_fe_stars[i] = -1;
            }
        }
        return 1;
    }
    strip_edges(index, 1);
    for (int i = 0; i < g_model->empire_count; i++) {
        shift_ref(&g_model->empires[i].home, index);
    }
    for (int i = 0; i < g_hub_fe_count; i++) {
        if (g_hub_fe_stars[i] == index) {
            g_hub_fe_stars[i] = -1;
        } else {
            shift_ref(&g_hub_fe_stars[i], index);
        }
    }
    if (g_lane_from > index) {
        g_lane_from--;
    }
    if (g_lane_snap > index) {
        g_lane_snap--;
    }
    memmove(&g_model->stars[index], &g_model->stars[index + 1],
            (size_t)(g_model->star_count - index - 1) * sizeof(MapStar));
    g_model->star_count--;
    for (int i = index; i < g_model->star_count; i++) {
        g_model->stars[i].index = i;
    }
    return 1;
}

static int add_star(double x, double y) {
    if (g_model->star_count >= 4096 || g_model->star_count - g_model->base_count >= 256) {
        return -1;
    }
    MapStar *grown = (MapStar *)realloc(g_model->stars, (size_t)(g_model->star_count + 1) * sizeof(MapStar));
    if (!grown) {
        return -1;
    }
    g_model->stars = grown;
    MapStar *star = &g_model->stars[g_model->star_count];
    memset(star, 0, sizeof(*star));
    star->index = g_model->star_count;
    star->x = clamp_coord(x);
    star->y = clamp_coord(y);
    star->ox = star->x;
    star->oy = star->y;
    star->added = 1;
    g_model->star_count++;
    return star->index;
}

typedef struct {
    int *stars;
    int count;
    double cx;
    double cy;
    double ux;
    double uy;
    double radius;
    int is_hub;
} HubGroup;

typedef struct {
    int a;
    int b;
    double d2;
} HubCand;

static uint64_t hub_next_u64(uint64_t *state) {
    uint64_t x = *state;
    if (x == 0) {
        x = 0x9E3779B97F4A7C15ULL;
    }
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static double hub_rand01(uint64_t *state) {
    return (double)(hub_next_u64(state) >> 11) * (1.0 / 9007199254740992.0);
}

static double hub_rand_sym(uint64_t *state) {
    return hub_rand01(state) * 2.0 - 1.0;
}

static int hub_cand_cmp(const void *va, const void *vb) {
    const HubCand *a = (const HubCand *)va;
    const HubCand *b = (const HubCand *)vb;
    if (a->d2 < b->d2) return -1;
    if (a->d2 > b->d2) return 1;
    return 0;
}

static double hub_dist2(int sa, int sb) {
    double dx = g_model->stars[sa].x - g_model->stars[sb].x;
    double dy = g_model->stars[sa].y - g_model->stars[sb].y;
    return dx * dx + dy * dy;
}

static double cross2d(double ax, double ay, double bx, double by, double cx, double cy) {
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

static int segs_intersect(int a, int b, int c, int d) {
    if (a == c || a == d || b == c || b == d) {
        return 0;
    }
    double ax = g_model->stars[a].x, ay = g_model->stars[a].y;
    double bx = g_model->stars[b].x, by = g_model->stars[b].y;
    double cx = g_model->stars[c].x, cy = g_model->stars[c].y;
    double dx = g_model->stars[d].x, dy = g_model->stars[d].y;
    double c1 = cross2d(ax, ay, bx, by, cx, cy);
    double c2 = cross2d(ax, ay, bx, by, dx, dy);
    double c3 = cross2d(cx, cy, dx, dy, ax, ay);
    double c4 = cross2d(cx, cy, dx, dy, bx, by);
    return ((c1 > 0 && c2 < 0) || (c1 < 0 && c2 > 0)) && ((c3 > 0 && c4 < 0) || (c3 < 0 && c4 > 0));
}

static void square_perimeter_point(double t, double half_side, double *out_x, double *out_y) {
    t = t - floor(t);
    double s = half_side;
    double d = t * 4.0;
    if (d < 1.0) {
        *out_x = -s + 2.0 * s * d;
        *out_y = s;
    } else if (d < 2.0) {
        *out_x = s;
        *out_y = s - 2.0 * s * (d - 1.0);
    } else if (d < 3.0) {
        *out_x = s - 2.0 * s * (d - 2.0);
        *out_y = -s;
    } else {
        *out_x = -s;
        *out_y = -s + 2.0 * s * (d - 3.0);
    }
}

static void populate_hub_group(const HubGroup *group, int is_petal, uint64_t *rng) {
    int m = group->count;
    if (m <= 0) {
        return;
    }
    double r_use = group->radius;
    double ux = group->ux;
    double uy = group->uy;
    double tx = -uy;
    double ty = ux;
    for (int k = 0; k < m; k++) {
        int idx = group->stars[k];
        double px = group->cx;
        double py = group->cy;
        if (!group->is_hub && k == 0) {
            double back = (m > 1) ? r_use * 0.28 : 0.0;
            px += ux * back + hub_rand_sym(rng) * r_use * 0.04;
            py += uy * back + hub_rand_sym(rng) * r_use * 0.04;
        } else {
            double frac = group->is_hub ? ((double)k + 0.35) / (double)m : ((double)k + 0.35) / (double)m;
            double r = r_use * sqrt(frac) * (0.86 + 0.22 * hub_rand01(rng));
            double a = (double)k * 2.399963229728653 + hub_rand_sym(rng) * 0.35;
            if (is_petal && !group->is_hub) {
                double rad = r * cos(a) * 1.15;
                double tan = r * sin(a) * 0.82;
                px += ux * rad + tx * tan;
                py += uy * rad + ty * tan;
            } else {
                px += r * cos(a);
                py += r * sin(a);
            }
        }
        g_model->stars[idx].x = clamp_coord(px);
        g_model->stars[idx].y = clamp_coord(py);
    }
    if (m < 2) {
        return;
    }
    double min_sep = r_use / (sqrt((double)m) * 1.35);
    double min_sep2 = min_sep * min_sep;
    for (int iter = 0; iter < 3; iter++) {
        for (int a = 0; a < m; a++) {
            int sa = group->stars[a];
            for (int b = a + 1; b < m; b++) {
                int sb = group->stars[b];
                double dx = g_model->stars[sb].x - g_model->stars[sa].x;
                double dy = g_model->stars[sb].y - g_model->stars[sa].y;
                double d2 = dx * dx + dy * dy;
                if (d2 >= min_sep2) {
                    continue;
                }
                double d = sqrt(d2);
                double nx = d > 1.0 ? dx / d : 1.0;
                double ny = d > 1.0 ? dy / d : 0.0;
                double push = (min_sep - d) * 0.5;
                double wa = (!group->is_hub && a == 0) ? 0.25 : 0.5;
                double wb = 1.0 - wa;
                g_model->stars[sa].x -= nx * push * wa * 2.0;
                g_model->stars[sa].y -= ny * push * wa * 2.0;
                g_model->stars[sb].x += nx * push * wb * 2.0;
                g_model->stars[sb].y += ny * push * wb * 2.0;
            }
        }
        for (int a = 0; a < m; a++) {
            int sa = group->stars[a];
            double ox = g_model->stars[sa].x - group->cx;
            double oy = g_model->stars[sa].y - group->cy;
            double od = sqrt(ox * ox + oy * oy);
            double limit = r_use * 1.08;
            if (od > limit && od > 1.0) {
                g_model->stars[sa].x = group->cx + ox * (limit / od);
                g_model->stars[sa].y = group->cy + oy * (limit / od);
            }
            g_model->stars[sa].x = clamp_coord(g_model->stars[sa].x);
            g_model->stars[sa].y = clamp_coord(g_model->stars[sa].y);
        }
    }
}

static void connect_hub_group(const HubGroup *group) {
    int m = group->count;
    if (m < 2) {
        return;
    }
    int *in_mst = (int *)calloc((size_t)m, sizeof(int));
    int *parent = (int *)malloc((size_t)m * sizeof(int));
    double *best_d2 = (double *)malloc((size_t)m * sizeof(double));
    int *deg = (int *)calloc((size_t)m, sizeof(int));
    int local_cap = m * 4;
    int *lf = (int *)malloc((size_t)local_cap * sizeof(int));
    int *lt = (int *)malloc((size_t)local_cap * sizeof(int));
    int local_n = 0;
    if (!in_mst || !parent || !best_d2 || !deg || !lf || !lt) {
        free(in_mst);
        free(parent);
        free(best_d2);
        free(deg);
        free(lf);
        free(lt);
        return;
    }
    for (int i = 0; i < m; i++) {
        parent[i] = -1;
        best_d2[i] = 1e30;
    }
    best_d2[0] = 0.0;
    double sum_mst = 0.0;
    double max_mst = 0.0;
    for (int step = 0; step < m; step++) {
        int u = -1;
        for (int i = 0; i < m; i++) {
            if (!in_mst[i] && (u < 0 || best_d2[i] < best_d2[u])) {
                u = i;
            }
        }
        if (u < 0) {
            break;
        }
        in_mst[u] = 1;
        if (parent[u] >= 0) {
            int p = parent[u];
            int su = group->stars[u];
            int sp = group->stars[p];
            if (add_edge(su, sp) && local_n < local_cap) {
                lf[local_n] = u;
                lt[local_n] = p;
                local_n++;
                deg[u]++;
                deg[p]++;
            }
            double len = sqrt(best_d2[u]);
            sum_mst += len;
            if (len > max_mst) {
                max_mst = len;
            }
        }
        for (int v = 0; v < m; v++) {
            if (in_mst[v]) {
                continue;
            }
            double d2 = hub_dist2(group->stars[u], group->stars[v]);
            if (d2 < best_d2[v]) {
                best_d2[v] = d2;
                parent[v] = u;
            }
        }
    }
    if (m >= 3) {
        double avg_mst = sum_mst / (double)(m - 1);
        double limit = avg_mst * 1.60;
        if (max_mst > 0.0 && limit > max_mst * 1.35) {
            limit = max_mst * 1.35;
        }
        double limit2 = limit * limit;
        int cand_cap = m * 5;
        HubCand *cands = (HubCand *)malloc((size_t)cand_cap * sizeof(HubCand));
        int cand_n = 0;
        if (cands) {
            for (int a = 0; a < m; a++) {
                HubCand near_list[5];
                int nn = 0;
                for (int b = a + 1; b < m; b++) {
                    double d2 = hub_dist2(group->stars[a], group->stars[b]);
                    if (d2 > limit2) {
                        continue;
                    }
                    if (nn < 5) {
                        near_list[nn].a = a;
                        near_list[nn].b = b;
                        near_list[nn].d2 = d2;
                        nn++;
                    } else {
                        int worst = 0;
                        for (int w = 1; w < 5; w++) {
                            if (near_list[w].d2 > near_list[worst].d2) {
                                worst = w;
                            }
                        }
                        if (d2 < near_list[worst].d2) {
                            near_list[worst].a = a;
                            near_list[worst].b = b;
                            near_list[worst].d2 = d2;
                        }
                    }
                }
                for (int k = 0; k < nn && cand_n < cand_cap; k++) {
                    cands[cand_n++] = near_list[k];
                }
            }
            if (cand_n > 1) {
                qsort(cands, (size_t)cand_n, sizeof(HubCand), hub_cand_cmp);
            }
            for (int c = 0; c < cand_n && local_n < local_cap; c++) {
                int a = cands[c].a;
                int b = cands[c].b;
                if (deg[a] >= 4 || deg[b] >= 4) {
                    continue;
                }
                int sa = group->stars[a];
                int sb = group->stars[b];
                if (find_edge(g_model->edges, g_model->edge_count, sa, sb) >= 0) {
                    continue;
                }
                int crosses = 0;
                for (int e = 0; e < local_n; e++) {
                    if (segs_intersect(sa, sb, group->stars[lf[e]], group->stars[lt[e]])) {
                        crosses = 1;
                        break;
                    }
                }
                if (crosses) {
                    continue;
                }
                if (add_edge(sa, sb)) {
                    lf[local_n] = a;
                    lt[local_n] = b;
                    local_n++;
                    deg[a]++;
                    deg[b]++;
                }
            }
            free(cands);
        }
    }
    free(in_mst);
    free(parent);
    free(best_d2);
    free(deg);
    free(lf);
    free(lt);
}

static void connect_closest_pair(const HubGroup *ga, const HubGroup *gb) {
    if (ga->count <= 0 || gb->count <= 0) {
        return;
    }
    int best_u = ga->stars[0];
    int best_v = gb->stars[0];
    double best_d2 = 1e30;
    for (int i = 0; i < ga->count; i++) {
        int u = ga->stars[i];
        for (int j = 0; j < gb->count; j++) {
            int v = gb->stars[j];
            double d2 = hub_dist2(u, v);
            if (d2 < best_d2) {
                best_d2 = d2;
                best_u = u;
                best_v = v;
            }
        }
    }
    add_edge(best_u, best_v);
}

/* Structured cluster coordinates: all coordinates below are game units, then scaled. */
#define HUB_SCALE 100000.0


typedef struct { double x, y; } GridPt;
static int grid_pt_cmp(const void *aa, const void *bb) {
    const GridPt *a=(const GridPt*)aa, *b=(const GridPt*)bb;
    if (a->x != b->x) return a->x > b->x ? -1 : 1; /* outer/back first */
    if (fabs(a->y) != fabs(b->y)) return fabs(a->y) < fabs(b->y) ? -1 : 1;
    return a->y < b->y ? -1 : (a->y > b->y ? 1 : 0);
}
static double current_grid_step(void) {
    return g_hub_grid==0 ? 20.0 : (g_hub_grid==1 ? 15.0 : 10.0);
}
static int make_grid_points(GridPt *pts, int wanted, int shape) {
    int n=0, limit=64; double step=current_grid_step();
    if (!pts || wanted<=0) return 0;
    /* Square and Diamond use the same square lattice, with Diamond rotated 45 degrees.
       Snowflake uses a hexagonal lattice with six symmetric directions. */
    for (int ring=0; ring<=limit && n<wanted; ring++) {
        for (int i=-ring; i<=ring && n<wanted; i++) {
            for (int j=-ring; j<=ring && n<wanted; j++) {
                if(shape==kShapeSnowflake) {
                    if(abs(i)>ring || abs(j)>ring || abs(i+j)>ring) continue;
                    if(ring>0 && abs(i)!=ring && abs(j)!=ring && abs(i+j)!=ring) continue;
                    pts[n].x=step*(i+j*0.5); pts[n].y=step*(j*0.8660254037844386); n++;
                } else {
                    if(abs(i)!=ring && abs(j)!=ring) continue;
                    if(shape==kShapeDiamond) { pts[n].x=step*(i-j)*0.7071067811865475; pts[n].y=step*(i+j)*0.7071067811865475; }
                    else { pts[n].x=step*i; pts[n].y=step*j; }
                    n++;
                }
            }
        }
    }
    qsort(pts,(size_t)n,sizeof(GridPt),grid_pt_cmp);
    return n;
}
static void lay_grid_group(const HubGroup *g, int shape) {
    if (!g || g->count<=0) return;
    GridPt *pts=(GridPt*)malloc((size_t)g->count*sizeof(GridPt));
    if (!pts) return;
    int n=make_grid_points(pts,g->count,shape);
    double ang=atan2(g->uy,g->ux), c=cos(ang), sn=sin(ang);
    for (int k=0;k<g->count;k++) {
        GridPt p=pts[(k<n)?k:(k%n)];
        double x=p.x*HUB_SCALE, y=p.y*HUB_SCALE;
        g_model->stars[g->stars[k]].x=clamp_coord(g->cx+x*c-y*sn);
        g_model->stars[g->stars[k]].y=clamp_coord(g->cy+x*sn+y*c);
    }
    free(pts);
}
static void connect_grid_group(const HubGroup *g, int shape) {
    double step=current_grid_step();
    double lim=(shape==kShapeSnowflake ? step*1.10 : step*1.43)*HUB_SCALE, lim2=lim*lim;
    for(int a=0;a<g->count;a++) for(int b=a+1;b<g->count;b++)
        if(hub_dist2(g->stars[a],g->stars[b])<=lim2) add_edge(g->stars[a],g->stars[b]);
}
static int nearest_group_star(const HubGroup *a,const HubGroup *b) {
    int best=a->stars[0]; double bd=1e300;
    for(int i=0;i<a->count;i++) for(int j=0;j<b->count;j++) {
        double d=hub_dist2(a->stars[i],b->stars[j]); if(d<bd){bd=d;best=a->stars[i];}
    }
    return best;
}
static void apply_clustered_hub(int reroll) {
    (void)reroll;
    if(!g_model || g_model->empire_count<1) return;
    int *live=(int*)malloc((size_t)g_model->star_count*sizeof(int)); if(!live)return;
    int live_n=0;
    for(int i=0;i<g_model->star_count;i++) if(!g_model->stars[i].deleted && !(g_model->stars[i].flags&kHidden)) live[live_n++]=i;
    int n_reg=g_model->empire_count, n_fe=g_hub_fallen;
    if(n_fe<0)n_fe=0;if(n_fe>6)n_fe=6;
    if(live_n<n_reg+n_fe+1){n_fe=live_n-n_reg-1;if(n_fe<0)n_fe=0;}
    int k_outer=n_reg+n_fe;
    int hub_n=(int)(live_n*(g_hub_ratio_pct/100.0)+0.5);
    if(hub_n<1)hub_n=1;if(live_n-hub_n<k_outer)hub_n=live_n-k_outer;
    if(hub_n<1){free(live);return;}
    /* Keep input-star assignment deterministic, but shuffle the eligible stars. */
    uint64_t rng=GetTickCount64(); if(!rng)rng=1;
    for(int i=live_n-1;i>0;i--){int j=(int)(hub_next_u64(&rng)%(uint64_t)(i+1));int t=live[i];live[i]=live[j];live[j]=t;}
    HubGroup *groups=(HubGroup*)calloc((size_t)(k_outer+1),sizeof(HubGroup)); if(!groups){free(live);return;}
    groups[0].stars=live;groups[0].count=hub_n;groups[0].cx=groups[0].cy=0;groups[0].is_hub=1;
    int rem=live_n-hub_n, offset=hub_n, base= k_outer?rem/k_outer:0, extra=k_outer?rem%k_outer:0;
    const double r_hub_outer=(double)g_hub_ring_spacing*HUB_SCALE;
    const double r_hub_inner=(double)(g_hub_ring_spacing-50)*HUB_SCALE;
    const double r_outer=(double)g_hub_cluster_distance*HUB_SCALE, r_fe=(double)(g_hub_cluster_distance+40)*HUB_SCALE;
    for(int c=0;c<k_outer;c++) {
        HubGroup *g=&groups[c+1];g->stars=live+offset;g->count=base+(c<extra);offset+=g->count;
        int fe=c>=n_reg, fi=c-n_reg; double radius=fe?r_fe:r_outer;
        double angle;
        if(!fe) angle=2.0*kPi*(double)c/(double)n_reg-kPi/2.0;
        else angle=2.0*kPi*((double)fi+0.5)/(double)(n_fe?n_fe:1)-kPi/2.0+ kPi/(double)(n_reg?n_reg:1);
        g->ux=cos(angle);g->uy=sin(angle);g->cx=radius*g->ux;g->cy=radius*g->uy;g->radius=0;
    }
    /* One or two hub rings, safely away from the origin. */
    int inner_n=hub_n/2, outer_n=hub_n-inner_n;
    if(inner_n<0)inner_n=0;
    for(int k=0;k<hub_n;k++) {
        double r=(k<inner_n)?r_hub_inner:r_hub_outer;
        int ring_n=(k<inner_n)?inner_n:outer_n; int ring_k=(k<inner_n)?k:(k-inner_n);
        double a=2.0*kPi*(double)ring_k/(double)(ring_n>0?ring_n:1);
        g_model->stars[live[k]].x=clamp_coord(r*cos(a));g_model->stars[live[k]].y=clamp_coord(r*sin(a));
    }
    /* Circular ring edges and radial spokes between rings. */
    if(inner_n>1) for(int i=0;i<inner_n;i++) add_edge(live[i],live[(i+1)%inner_n]);
    if(outer_n>1) for(int i=inner_n;i<hub_n;i++) add_edge(live[i],live[inner_n+(i-inner_n+1)%outer_n]);
    if(inner_n>0 && outer_n>0) for(int i=0;i<inner_n;i++) add_edge(live[i],live[inner_n+(int)((double)i*outer_n/inner_n)%outer_n]);
    for(int c=0;c<k_outer;c++) lay_grid_group(&groups[c+1],g_hub_shape);
    for(int c=0;c<n_reg;c++) g_model->empires[c].home=groups[c+1].stars[0];
    g_hub_fe_count=n_fe;
    for(int j=0;j<n_fe;j++)g_hub_fe_stars[j]=groups[1+n_reg+j].stars[0];
    g_model->edge_count=0;
    /* Ring links are rebuilt after clearing lanes. */
    if(inner_n>1) for(int i=0;i<inner_n;i++) add_edge(live[i],live[(i+1)%inner_n]);
    if(outer_n>1) for(int i=inner_n;i<hub_n;i++) add_edge(live[i],live[inner_n+(i-inner_n+1)%outer_n]);
    if(inner_n>0 && outer_n>0) for(int i=0;i<inner_n;i++) add_edge(live[i],live[inner_n+(int)((double)i*outer_n/inner_n)%outer_n]);
    for(int c=0;c<k_outer;c++) connect_grid_group(&groups[c+1],g_hub_shape);
    /* One cluster chokepoint to the nearest hub-ring star only. */
    HubGroup hub_group; memset(&hub_group,0,sizeof(hub_group)); hub_group.stars=live; hub_group.count=hub_n;
    for(int c=0;c<k_outer;c++) connect_closest_pair(&groups[c+1],&hub_group);
    if(g_hub_bridges && k_outer>1) for(int c=0;c<k_outer;c++) connect_closest_pair(&groups[c+1],&groups[1+(c+1)%k_outer]);
    g_hub_applied=1;g_have_bounds=0;g_zoom=1.0;g_pan_x=g_pan_y=0;clear_lane_drag();g_drag_star=-1;
    free(groups);free(live);
}

static void layout_fit(const RECT *map, double *min_x, double *min_y, double *scale, double *origin_x,
                       double *origin_y) {
    double minx = 0, maxx = 0, miny = 0, maxy = 0;
    int any = 0;
    for (int i = 0; i < g_model->star_count; i++) {
        if (g_model->stars[i].flags & kHidden) {
            continue;
        }
        if (!any) {
            minx = maxx = g_model->stars[i].x;
            miny = maxy = g_model->stars[i].y;
            any = 1;
        }
        if (g_model->stars[i].x < minx) minx = g_model->stars[i].x;
        if (g_model->stars[i].x > maxx) maxx = g_model->stars[i].x;
        if (g_model->stars[i].y < miny) miny = g_model->stars[i].y;
        if (g_model->stars[i].y > maxy) maxy = g_model->stars[i].y;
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
    double width = (double)(map->right - map->left);
    double height = (double)(map->bottom - map->top);
    double pad = 36;
    double avail_w = width - pad * 2;
    double avail_h = height - pad * 2;
    if (avail_w < 10) avail_w = 10;
    if (avail_h < 10) avail_h = 10;
    double sx = avail_w / spanx;
    double sy = avail_h / spany;
    *scale = sx < sy ? sx : sy;
    *min_x = minx;
    *min_y = miny;
    *origin_x = pad + (avail_w - spanx * (*scale)) / 2.0;
    *origin_y = pad + (avail_h - spany * (*scale)) / 2.0;
}

static void point_for(double x, double y, double *out_x, double *out_y) {
    double minx, miny, scale, ox, oy;
    layout_fit(&g_map_rect, &minx, &miny, &scale, &ox, &oy);
    x = g_bound_min_x + g_bound_max_x - x;
    y = g_bound_min_y + g_bound_max_y - y;
    double fit_x = ox + (x - minx) * scale;
    double fit_y = oy + (y - miny) * scale;
    double height = (double)(g_map_rect.bottom - g_map_rect.top);
    double width = (double)(g_map_rect.right - g_map_rect.left);
    fit_y = height - fit_y;
    double cx = width / 2.0;
    double cy = height / 2.0;
    *out_x = cx + (fit_x - cx) * g_zoom + g_pan_x;
    *out_y = cy + (fit_y - cy) * g_zoom + g_pan_y;
}

static void galaxy_at(double px, double py, double *out_x, double *out_y) {
    double minx, miny, scale, ox, oy;
    layout_fit(&g_map_rect, &minx, &miny, &scale, &ox, &oy);
    double height = (double)(g_map_rect.bottom - g_map_rect.top);
    double width = (double)(g_map_rect.right - g_map_rect.left);
    double cx = width / 2.0;
    double cy = height / 2.0;
    double fit_x = cx + (px - g_pan_x - cx) / g_zoom;
    double fit_y = cy + (py - g_pan_y - cy) / g_zoom;
    fit_y = height - fit_y;
    *out_x = minx + (fit_x - ox) / scale;
    *out_y = miny + (fit_y - oy) / scale;
    *out_x = g_bound_min_x + g_bound_max_x - *out_x;
    *out_y = g_bound_min_y + g_bound_max_y - *out_y;
}

static void zoom_at(double cursor_x, double cursor_y, double factor) {
    if (factor <= 0) {
        return;
    }
    double next = g_zoom * factor;
    if (next < 0.25) next = 0.25;
    if (next > 12) next = 12;
    if (next == g_zoom) {
        return;
    }
    double width = (double)(g_map_rect.right - g_map_rect.left);
    double height = (double)(g_map_rect.bottom - g_map_rect.top);
    double cx = width / 2.0;
    double cy = height / 2.0;
    double ratio = next / g_zoom;
    g_pan_x = (cursor_x - cx) * (1.0 - ratio) + g_pan_x * ratio;
    g_pan_y = (cursor_y - cy) * (1.0 - ratio) + g_pan_y * ratio;
    g_zoom = next;
}

static int star_near(double px, double py, double normal, double empire) {
    int best = -1;
    double best_dist = empire > normal ? empire * empire : normal * normal;
    for (int i = 0; i < g_model->star_count; i++) {
        if (g_model->stars[i].deleted || (g_model->stars[i].flags & kHidden)) {
            continue;
        }
        double sx, sy;
        point_for(g_model->stars[i].x, g_model->stars[i].y, &sx, &sy);
        double dx = sx - px;
        double dy = sy - py;
        double dist = dx * dx + dy * dy;
        double limit = empire_on_star(i) >= 0 ? empire * empire : normal * normal;
        if (dist < limit && dist < best_dist) {
            best_dist = dist;
            best = i;
        }
    }
    return best;
}

static int lane_at(double px, double py) {
    int best = -1;
    double best_dist = 8.0 * 8.0;
    for (int i = 0; i < g_model->edge_count; i++) {
        int a = g_model->edges[i].from;
        int b = g_model->edges[i].to;
        if (a < 0 || b < 0 || a >= g_model->star_count || b >= g_model->star_count) {
            continue;
        }
        if (g_model->stars[a].deleted || g_model->stars[b].deleted ||
            ((g_model->stars[a].flags | g_model->stars[b].flags) & kHidden)) {
            continue;
        }
        double ax, ay, bx, by;
        point_for(g_model->stars[a].x, g_model->stars[a].y, &ax, &ay);
        point_for(g_model->stars[b].x, g_model->stars[b].y, &bx, &by);
        double dx = bx - ax;
        double dy = by - ay;
        double len2 = dx * dx + dy * dy;
        if (len2 < 1.0) {
            continue;
        }
        double len = 0;
        {
            double guess = len2;
            for (int step = 0; step < 8; step++) {
                guess = (guess + len2 / guess) / 2.0;
            }
            len = guess;
        }
        double cap_a = empire_on_star(a) >= 0 ? 14.0 : 6.0;
        double cap_b = empire_on_star(b) >= 0 ? 14.0 : 6.0;
        if (len <= cap_a + cap_b) {
            continue;
        }
        double t = ((px - ax) * dx + (py - ay) * dy) / len2;
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
        double along = t * len;
        if (along < cap_a || along > len - cap_b) {
            continue;
        }
        double qx = ax + t * dx;
        double qy = ay + t * dy;
        double dist = (px - qx) * (px - qx) + (py - qy) * (py - qy);
        if (dist <= best_dist) {
            best_dist = dist;
            best = i;
        }
    }
    return best;
}

static void enter_empire_move(void) {
    g_lane_mode = 0;
    g_star_mode = 0;
    clear_lane_drag();
    g_drag_star = -1;
}

static void finish(int kept) {
    g_model->kept = kept;
    g_finished = 1;
    PostQuitMessage(0);
}

static void layout_window(int width, int height) {
    int header = 36;
    int play_w = 200;
    int play_h = 48;
    int margin = 14;
    int bottom = margin + play_h + 10;
    int gap = 12;
    int legend_w = 384;
    if (width < 1100) {
        legend_w = (int)(width * 0.30);
    }
    if (legend_w < 200) legend_w = 200;
    int map_w = width - gap * 3 - legend_w;
    if (map_w < 200) {
        legend_w = (int)(width * 0.28);
        if (legend_w < 160) legend_w = 160;
        map_w = width - gap * 3 - legend_w;
    }
    int map_top = header + 8;
    int map_h = height - map_top - bottom;
    if (map_h < 80) map_h = 80;
    g_map_rect.left = gap;
    g_map_rect.top = map_top;
    g_map_rect.right = gap + map_w;
    g_map_rect.bottom = map_top + map_h;
    g_legend_rect.left = gap * 2 + map_w;
    g_legend_rect.top = map_top;
    g_legend_rect.right = g_legend_rect.left + legend_w;
    g_legend_rect.bottom = map_top + map_h;

    int stars_w = 118, lanes_w = 118, empires_w = 132;
    int mode_h = 32;
    int mode_gap = 4, group_gap = 16;
    int right = width - 16;
    int play_top = height - margin - play_h;
    g_done_btn.left = right - play_w;
    g_done_btn.right = right;
    g_done_btn.top = play_top;
    g_done_btn.bottom = play_top + play_h;
    right = g_done_btn.left;
    int top = g_done_btn.bottom - mode_h;
    g_star_btn.left = right - group_gap - stars_w;
    g_star_btn.right = right - group_gap;
    g_star_btn.top = top;
    g_star_btn.bottom = top + 32;
    right = g_star_btn.left;
    g_lane_btn.left = right - mode_gap - lanes_w;
    g_lane_btn.right = right - mode_gap;
    g_lane_btn.top = top;
    g_lane_btn.bottom = top + 32;
    right = g_lane_btn.left;
    g_empire_btn.left = right - mode_gap - empires_w;
    g_empire_btn.right = right - mode_gap;
    g_empire_btn.top = top;
    g_empire_btn.bottom = top + 32;

    int hdr_top = 7;
    int hdr_h = 28;
    int hdr_gap = 6;
    int hdr_right = width - 16;
    int gen_w = 108, shape_w = 100, ratio_w = 70, bridge_w = 88, fe_w = 54, grid_w = 72, ring_w=92, dist_w=92;
    g_hub_gen_btn.left = hdr_right - gen_w;
    g_hub_gen_btn.right = hdr_right;
    g_hub_gen_btn.top = hdr_top;
    g_hub_gen_btn.bottom = hdr_top + hdr_h;
    hdr_right = g_hub_gen_btn.left - hdr_gap;
    g_hub_shape_btn.left = hdr_right - shape_w;
    g_hub_shape_btn.right = hdr_right;
    g_hub_shape_btn.top = hdr_top;
    g_hub_shape_btn.bottom = hdr_top + hdr_h;
    hdr_right = g_hub_shape_btn.left - hdr_gap;
    g_hub_ratio_btn.left = hdr_right - ratio_w;
    g_hub_ratio_btn.right = hdr_right;
    g_hub_ratio_btn.top = hdr_top;
    g_hub_ratio_btn.bottom = hdr_top + hdr_h;
    hdr_right = g_hub_ratio_btn.left - hdr_gap;
    g_hub_bridge_btn.left = hdr_right - bridge_w;
    g_hub_bridge_btn.right = hdr_right;
    g_hub_bridge_btn.top = hdr_top;
    g_hub_bridge_btn.bottom = hdr_top + hdr_h;
    hdr_right = g_hub_bridge_btn.left - hdr_gap;
    g_hub_fe_btn.left = hdr_right - fe_w;
    g_hub_fe_btn.right = hdr_right;
    g_hub_fe_btn.top = hdr_top;
    g_hub_fe_btn.bottom = hdr_top + hdr_h;
    hdr_right = g_hub_fe_btn.left - hdr_gap;
    g_hub_grid_btn.left = hdr_right - grid_w; g_hub_grid_btn.right = hdr_right;
    g_hub_grid_btn.top = hdr_top; g_hub_grid_btn.bottom = hdr_top + hdr_h;
    hdr_right = g_hub_grid_btn.left - hdr_gap;
    g_hub_ring_btn.left=hdr_right-ring_w; g_hub_ring_btn.right=hdr_right; g_hub_ring_btn.top=hdr_top; g_hub_ring_btn.bottom=hdr_top+hdr_h;
    hdr_right=g_hub_ring_btn.left-hdr_gap;
    g_hub_dist_btn.left=hdr_right-dist_w; g_hub_dist_btn.right=hdr_right; g_hub_dist_btn.top=hdr_top; g_hub_dist_btn.bottom=hdr_top+hdr_h;
}

static COLORREF empire_color(int index) {
    if (g_model->empires[index].human) {
        return RGB(242, 199, 64);
    }
    static const COLORREF palette[6] = {
        RGB(89, 166, 242), RGB(77, 204, 179), RGB(217, 115, 166),
        RGB(140, 199, 102), RGB(179, 140, 230), RGB(115, 191, 217),
    };
    return palette[index % 6];
}

static void fill_rect(HDC dc, const RECT *rect, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, rect, brush);
    DeleteObject(brush);
}

static void draw_button(HDC dc, const RECT *rect, const char *text, int style) {
    COLORREF fill = RGB(18, 23, 33);
    COLORREF border = RGB(102, 84, 51);
    COLORREF text_color = RGB(194, 173, 128);
    int thick = 1;
    if (style == 1) {
        fill = RGB(71, 54, 23);
        border = RGB(230, 189, 97);
        text_color = RGB(250, 230, 168);
        thick = 2;
    } else if (style == 2) {
        fill = RGB(163, 125, 51);
        border = RGB(237, 204, 117);
        text_color = RGB(28, 20, 10);
        thick = 2;
    }
    fill_rect(dc, rect, fill);
    HPEN pen = CreatePen(PS_SOLID, thick, border);
    HPEN old = (HPEN)SelectObject(dc, pen);
    HBRUSH old_brush = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, rect->left, rect->top, rect->right, rect->bottom);
    SelectObject(dc, old_brush);
    SelectObject(dc, old);
    DeleteObject(pen);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text_color);
    RECT box = *rect;
    DrawTextA(dc, text, -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void paint_all(HDC dc, int width, int height) {
    RECT all = {0, 0, width, height};
    fill_rect(dc, &all, RGB(10, 13, 23));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(235, 235, 235));
    TextOutA(dc, 16, 14, "Set Starting Position & Edit Map", 32);

    fill_rect(dc, &g_map_rect, RGB(10, 13, 23));
    fill_rect(dc, &g_legend_rect, RGB(18, 20, 31));

    int saved = SaveDC(dc);
    IntersectClipRect(dc, g_map_rect.left, g_map_rect.top, g_map_rect.right, g_map_rect.bottom);
    SetViewportOrgEx(dc, g_map_rect.left, g_map_rect.top, NULL);

    HPEN lane = CreatePen(PS_SOLID, 1, RGB(64, 97, 140));
    SelectObject(dc, lane);
    for (int i = 0; i < g_model->edge_count; i++) {
        int a = g_model->edges[i].from;
        int b = g_model->edges[i].to;
        if (a < 0 || b < 0 || a >= g_model->star_count || b >= g_model->star_count) continue;
        if (g_model->stars[a].deleted || g_model->stars[b].deleted) continue;
        if ((g_model->stars[a].flags | g_model->stars[b].flags) & kHidden) continue;
        double ax, ay, bx, by;
        point_for(g_model->stars[a].x, g_model->stars[a].y, &ax, &ay);
        point_for(g_model->stars[b].x, g_model->stars[b].y, &bx, &by);
        MoveToEx(dc, (int)ax, (int)ay, NULL);
        LineTo(dc, (int)bx, (int)by);
    }
    if (g_lane_dragging && g_lane_from >= 0 && g_lane_from < g_model->star_count &&
        !g_model->stars[g_lane_from].deleted) {
        double fx, fy;
        point_for(g_model->stars[g_lane_from].x, g_model->stars[g_lane_from].y, &fx, &fy);
        int tx = g_lane_cursor.x;
        int ty = g_lane_cursor.y;
        int snapped = g_lane_snap >= 0 && g_lane_snap < g_model->star_count && !g_model->stars[g_lane_snap].deleted;
        if (snapped) {
            double sx, sy;
            point_for(g_model->stars[g_lane_snap].x, g_model->stars[g_lane_snap].y, &sx, &sy);
            tx = (int)sx;
            ty = (int)sy;
        }
        HPEN preview = CreatePen(snapped ? PS_SOLID : PS_DASH, 2, RGB(89, 217, 242));
        SelectObject(dc, preview);
        MoveToEx(dc, (int)fx, (int)fy, NULL);
        LineTo(dc, tx, ty);
        DeleteObject(preview);
    }
    SelectObject(dc, GetStockObject(NULL_PEN));
    for (int i = 0; i < g_model->star_count; i++) {
        if (g_model->stars[i].deleted || (g_model->stars[i].flags & kHidden)) continue;
        double sx, sy;
        point_for(g_model->stars[i].x, g_model->stars[i].y, &sx, &sy);
        int empire = empire_on_star(i);
        int radius = empire >= 0 ? 11 : 3;
        COLORREF fill = empire >= 0 ? empire_color(empire) : RGB(209, 224, 242);
        HBRUSH brush = CreateSolidBrush(fill);
        HBRUSH old_brush = (HBRUSH)SelectObject(dc, brush);
        Ellipse(dc, (int)sx - radius, (int)sy - radius, (int)sx + radius, (int)sy + radius);
        SelectObject(dc, old_brush);
        DeleteObject(brush);
        if (empire >= 0 && empire == g_selected) {
            HPEN ring = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
            HPEN old_pen = (HPEN)SelectObject(dc, ring);
            HBRUSH old_null = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
            Ellipse(dc, (int)sx - radius - 4, (int)sy - radius - 4, (int)sx + radius + 4, (int)sy + radius + 4);
            SelectObject(dc, old_null);
            SelectObject(dc, old_pen);
            DeleteObject(ring);
        }
        if (g_lane_dragging && (i == g_lane_from || i == g_lane_snap)) {
            HPEN ring = CreatePen(PS_SOLID, 2, RGB(89, 217, 242));
            HPEN old_pen = (HPEN)SelectObject(dc, ring);
            HBRUSH old_null = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
            Ellipse(dc, (int)sx - radius - 5, (int)sy - radius - 5, (int)sx + radius + 5, (int)sy + radius + 5);
            SelectObject(dc, old_null);
            SelectObject(dc, old_pen);
            DeleteObject(ring);
        }
        if (empire >= 0) {
            char number[16];
            snprintf(number, sizeof(number), "%d", g_model->empires[empire].slot + 1);
            SetTextColor(dc, RGB(13, 13, 13));
            SIZE size;
            GetTextExtentPoint32A(dc, number, (int)strlen(number), &size);
            TextOutA(dc, (int)sx - size.cx / 2, (int)sy - size.cy / 2, number, (int)strlen(number));
        }
    }
    for (int f = 0; f < g_hub_fe_count; f++) {
        int fi = g_hub_fe_stars[f];
        if (fi < 0 || fi >= g_model->star_count || g_model->stars[fi].deleted ||
            (g_model->stars[fi].flags & kHidden)) {
            continue;
        }
        double fx, fy;
        point_for(g_model->stars[fi].x, g_model->stars[fi].y, &fx, &fy);
        HPEN fe_pen = CreatePen(PS_SOLID, 2, RGB(184, 138, 240));
        HPEN old_pen = (HPEN)SelectObject(dc, fe_pen);
        HBRUSH old_null = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, (int)fx - 10, (int)fy - 10, (int)fx + 10, (int)fy + 10);
        SelectObject(dc, old_null);
        SelectObject(dc, old_pen);
        DeleteObject(fe_pen);
        char tag[16];
        snprintf(tag, sizeof(tag), "F%d", f + 1);
        SetTextColor(dc, RGB(184, 138, 240));
        SIZE tsz;
        GetTextExtentPoint32A(dc, tag, (int)strlen(tag), &tsz);
        TextOutA(dc, (int)fx - tsz.cx / 2, (int)fy - 24, tag, (int)strlen(tag));
    }
    SelectObject(dc, GetStockObject(NULL_PEN));
    DeleteObject(lane);
    RestoreDC(dc, saved);

    saved = SaveDC(dc);
    IntersectClipRect(dc, g_legend_rect.left, g_legend_rect.top, g_legend_rect.right, g_legend_rect.bottom);
    SetTextColor(dc, RGB(235, 235, 235));
    for (int i = 0; i < g_model->empire_count; i++) {
        int y = g_legend_rect.top + 8 + i * kLegendRow - g_legend_scroll;
        RECT row = {g_legend_rect.left + 8, y, g_legend_rect.right - 8, y + kLegendRow - 4};
        if (i == g_selected) {
            fill_rect(dc, &row, RGB(41, 51, 77));
        }
        HBRUSH brush = CreateSolidBrush(empire_color(i));
        HBRUSH old_brush = (HBRUSH)SelectObject(dc, brush);
        SelectObject(dc, GetStockObject(NULL_PEN));
        Ellipse(dc, row.left + 8, row.top + 10, row.left + 22, row.top + 24);
        SelectObject(dc, old_brush);
        DeleteObject(brush);
        char line[64];
        snprintf(line, sizeof(line), "(%d) %s", g_model->empires[i].slot + 1,
                 g_model->empires[i].human ? "You" : "AI");
        TextOutA(dc, row.left + 30, row.top + 8, line, (int)strlen(line));
    }
    RestoreDC(dc, saved);

    char shape_label[32], ratio_label[32], bridge_label[32], fe_label[32], grid_label[32], ring_label[32], dist_label[32];
    snprintf(shape_label, sizeof(shape_label), "Shape: %s", g_hub_shape == kShapeSquare ? "Square" : (g_hub_shape == kShapeDiamond ? "Diamond" : "Snowflake"));
    snprintf(ratio_label, sizeof(ratio_label), "Hub: %d%%", g_hub_ratio_pct);
    snprintf(bridge_label, sizeof(bridge_label), "Bridges: %s", g_hub_bridges ? "On" : "Off");
    snprintf(fe_label, sizeof(fe_label), "FE: %d", g_hub_fallen);
    snprintf(grid_label,sizeof(grid_label),"Grid: %.0f",current_grid_step());
    snprintf(ring_label,sizeof(ring_label),"Ring: %d",g_hub_ring_spacing);
    snprintf(dist_label,sizeof(dist_label),"Cluster: %d",g_hub_cluster_distance);
    draw_button(dc, &g_hub_fe_btn, fe_label, g_hub_fallen > 0 ? 1 : 0);
    draw_button(dc, &g_hub_bridge_btn, bridge_label, g_hub_bridges ? 1 : 0);
    draw_button(dc, &g_hub_ratio_btn, ratio_label, 0);
    draw_button(dc, &g_hub_shape_btn, shape_label, 0);
    draw_button(dc, &g_hub_gen_btn, "Cluster Hub", g_hub_applied ? 1 : 0);
    draw_button(dc, &g_hub_grid_btn, grid_label, 0);
    draw_button(dc,&g_hub_ring_btn,ring_label,0);
    draw_button(dc,&g_hub_dist_btn,dist_label,0);

    draw_button(dc, &g_empire_btn, "Move empires", (!g_lane_mode && !g_star_mode) ? 1 : 0);
    draw_button(dc, &g_lane_btn, "Edit lanes", g_lane_mode ? 1 : 0);
    draw_button(dc, &g_star_btn, "Edit stars", g_star_mode ? 1 : 0);
    HFONT play_font = CreateFontA(22, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, "Segoe UI");
    HFONT previous = (HFONT)SelectObject(dc, play_font);
    draw_button(dc, &g_done_btn, "Play", 2);
    SelectObject(dc, previous);
    DeleteObject(play_font);
}

static void on_paint(HWND window) {
    PAINTSTRUCT paint;
    HDC dc = BeginPaint(window, &paint);
    RECT client;
    GetClientRect(window, &client);
    HDC buffer = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
    HBITMAP old = (HBITMAP)SelectObject(buffer, bitmap);
    HFONT font = CreateFontA(15, 0, 0, 0, FW_MEDIUM, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, "Segoe UI");
    HFONT old_font = (HFONT)SelectObject(buffer, font);
    paint_all(buffer, client.right, client.bottom);
    BitBlt(dc, 0, 0, client.right, client.bottom, buffer, 0, 0, SRCCOPY);
    SelectObject(buffer, old_font);
    DeleteObject(font);
    SelectObject(buffer, old);
    DeleteObject(bitmap);
    DeleteDC(buffer);
    EndPaint(window, &paint);
}

static void redraw(HWND window) {
    InvalidateRect(window, NULL, FALSE);
}

static void map_mouse_down(HWND window, int x, int y, int button) {
    if (!point_in(&g_map_rect, x, y)) {
        return;
    }
    double px = (double)(x - g_map_rect.left);
    double py = (double)(y - g_map_rect.top);
    int hit = star_near(px, py, 12, 18);
    g_down_point.x = (LONG)px;
    g_down_point.y = (LONG)py;
    g_down_hit = hit;
    g_down_button = button;
    g_did_drag = 0;
    g_drag_star = -1;
    if (button == 1) {
        if (hit >= 0 && g_star_mode) {
            remove_star(hit);
            redraw(window);
        } else if (g_lane_mode) {
            int edge = lane_at(px, py);
            if (edge >= 0) {
                remove_edge_at(edge);
            }
            redraw(window);
        }
        return;
    }
    g_tracking = 1;
    int home = hit >= 0 ? empire_on_star(hit) : -1;
    int in_move = !g_lane_mode && !g_star_mode;
    if (home >= 0 && !g_lane_mode && !in_move) {
        g_selected = home;
        g_panning = 0;
        enter_empire_move();
        redraw(window);
        return;
    }
    if (hit >= 0 && g_star_mode) {
        double gx, gy;
        galaxy_at(px, py, &gx, &gy);
        g_drag_star = hit;
        g_grab_x = g_model->stars[hit].x - gx;
        g_grab_y = g_model->stars[hit].y - gy;
        g_panning = 0;
        SetCapture(window);
        return;
    }
    if (hit < 0) {
        g_panning = 1;
        g_pan_last.x = (LONG)px;
        g_pan_last.y = (LONG)py;
        SetCapture(window);
        return;
    }
    g_panning = 0;
    if (g_lane_mode) {
        g_lane_from = hit;
        g_lane_snap = -1;
        g_lane_cursor.x = (LONG)px;
        g_lane_cursor.y = (LONG)py;
        g_lane_dragging = 1;
        SetCapture(window);
        redraw(window);
        return;
    }
    if (g_selected < 0 || g_selected >= g_model->empire_count) {
        return;
    }
    int occupied = empire_on_star(hit);
    if (occupied == g_selected) {
        return;
    }
    if (occupied >= 0) {
        int swap = g_model->empires[g_selected].home;
        g_model->empires[g_selected].home = g_model->empires[occupied].home;
        g_model->empires[occupied].home = swap;
    } else {
        g_model->empires[g_selected].home = hit;
    }
    redraw(window);
}

static void map_mouse_move(HWND window, int x, int y) {
    if (!g_tracking) {
        return;
    }
    double px = (double)(x - g_map_rect.left);
    double py = (double)(y - g_map_rect.top);
    if (g_lane_dragging && g_lane_from >= 0) {
        g_lane_cursor.x = (LONG)px;
        g_lane_cursor.y = (LONG)py;
        if (px - g_down_point.x > 3 || g_down_point.x - px > 3 || py - g_down_point.y > 3 ||
            g_down_point.y - py > 3) {
            g_did_drag = 1;
        }
        int snap = star_near(px, py, 16, 22);
        g_lane_snap = snap == g_lane_from ? -1 : snap;
        redraw(window);
        return;
    }
    if (g_drag_star >= 0 && g_drag_star < g_model->star_count) {
        g_did_drag = 1;
        double gx, gy;
        galaxy_at(px, py, &gx, &gy);
        g_model->stars[g_drag_star].x = clamp_coord(gx + g_grab_x);
        g_model->stars[g_drag_star].y = clamp_coord(gy + g_grab_y);
        redraw(window);
        return;
    }
    if (!g_panning) {
        return;
    }
    if (px - g_down_point.x > 3 || g_down_point.x - px > 3 || py - g_down_point.y > 3 || g_down_point.y - py > 3) {
        g_did_drag = 1;
    }
    g_pan_x += px - g_pan_last.x;
    g_pan_y += py - g_pan_last.y;
    g_pan_last.x = (LONG)px;
    g_pan_last.y = (LONG)py;
    redraw(window);
}

static void map_mouse_up(HWND window, int x, int y) {
    if (!g_tracking) {
        return;
    }
    g_tracking = 0;
    double px = (double)(x - g_map_rect.left);
    double py = (double)(y - g_map_rect.top);
    if (g_lane_dragging) {
        int from = g_lane_from;
        int dragged = g_did_drag;
        int snap = -1;
        if (dragged) {
            snap = star_near(px, py, 16, 22);
            if (snap == from) snap = -1;
        }
        clear_lane_drag();
        g_drag_star = -1;
        g_panning = 0;
        ReleaseCapture();
        if (dragged && from >= 0 && snap >= 0) {
            add_edge(from, snap);
        }
        redraw(window);
        return;
    }
    int was_drag = g_drag_star;
    int was_hit = g_down_hit;
    int dragged = g_did_drag;
    int button = g_down_button;
    g_drag_star = -1;
    g_panning = 0;
    ReleaseCapture();
    if (g_star_mode && was_drag < 0 && was_hit < 0 && !dragged && button == 0) {
        double gx, gy;
        galaxy_at(px, py, &gx, &gy);
        if (add_star(gx, gy) >= 0) {
            redraw(window);
        }
    }
}

static void on_legend(HWND window, int x, int y) {
    (void)x;
    int row = (y - g_legend_rect.top - 8 + g_legend_scroll) / kLegendRow;
    if (row < 0 || row >= g_model->empire_count) {
        return;
    }
    g_selected = row;
    enter_empire_move();
    redraw(window);
}

static LRESULT CALLBACK map_wndproc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE: {
        RECT client;
        GetClientRect(window, &client);
        layout_window(client.right, client.bottom);
        InvalidateRect(window, NULL, FALSE);
        return 0;
    }
    case WM_PAINT:
        on_paint(window);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        SetCursor(LoadCursor(NULL, IDC_ARROW));
        return TRUE;
    case WM_LBUTTONDOWN: {
        int mx = (int)(short)LOWORD(lp);
        int my = (int)(short)HIWORD(lp);
        if (point_in(&g_hub_grid_btn, mx, my)) {
            g_hub_grid=(g_hub_grid+1)%3; if (g_hub_applied) apply_clustered_hub(0); redraw(window); return 0;
        }
        if(point_in(&g_hub_ring_btn,mx,my)){
            g_hub_ring_spacing=(g_hub_ring_spacing==100)?120:(g_hub_ring_spacing==120?140:100);
            if(g_hub_applied) apply_clustered_hub(0); redraw(window); return 0;
        }
        if(point_in(&g_hub_dist_btn,mx,my)){
            g_hub_cluster_distance=(g_hub_cluster_distance==210)?230:(g_hub_cluster_distance==230?250:210);
            if(g_hub_applied) apply_clustered_hub(0); redraw(window); return 0;
        }
        if (point_in(&g_hub_gen_btn, mx, my)) {
            apply_clustered_hub(1);
            redraw(window);
            return 0;
        }
        if (point_in(&g_hub_shape_btn, mx, my)) {
            g_hub_shape = (g_hub_shape + 1) % 3;
            if (g_hub_applied) {
                apply_clustered_hub(0);
            }
            redraw(window);
            return 0;
        }
        if (point_in(&g_hub_ratio_btn, mx, my)) {
            g_hub_ratio_pct = (g_hub_ratio_pct == 15) ? 20 : ((g_hub_ratio_pct == 20) ? 25 : 15);
            if (g_hub_applied) {
                apply_clustered_hub(0);
            }
            redraw(window);
            return 0;
        }
        if (point_in(&g_hub_bridge_btn, mx, my)) {
            g_hub_bridges = !g_hub_bridges;
            if (g_hub_applied) {
                apply_clustered_hub(0);
            }
            redraw(window);
            return 0;
        }
        if (point_in(&g_hub_fe_btn, mx, my)) {
            g_hub_fallen = (g_hub_fallen + 1) % 7;
            if (g_hub_applied) {
                apply_clustered_hub(0);
            }
            redraw(window);
            return 0;
        }
        if (point_in(&g_done_btn, mx, my)) {
            finish(0);
            return 0;
        }
        if (point_in(&g_empire_btn, mx, my)) {
            enter_empire_move();
            redraw(window);
            return 0;
        }
        if (point_in(&g_lane_btn, mx, my)) {
            g_lane_mode = 1;
            g_star_mode = 0;
            clear_lane_drag();
            g_drag_star = -1;
            redraw(window);
            return 0;
        }
        if (point_in(&g_star_btn, mx, my)) {
            g_star_mode = 1;
            g_lane_mode = 0;
            clear_lane_drag();
            g_drag_star = -1;
            redraw(window);
            return 0;
        }
        if (point_in(&g_legend_rect, mx, my)) {
            on_legend(window, mx, my);
            return 0;
        }
        map_mouse_down(window, mx, my, 0);
        return 0;
    }
    case WM_RBUTTONDOWN: {
        int mx = (int)(short)LOWORD(lp);
        int my = (int)(short)HIWORD(lp);
        if (point_in(&g_hub_fe_btn, mx, my)) {
            g_hub_fallen = (g_hub_fallen + 6) % 7;
            if (g_hub_applied) {
                apply_clustered_hub(0);
            }
            redraw(window);
            return 0;
        }
        map_mouse_down(window, mx, my, 1);
        return 0;
    }
    case WM_MOUSEMOVE:
        map_mouse_move(window, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp));
        return 0;
    case WM_LBUTTONUP:
        map_mouse_up(window, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp));
        return 0;
    case WM_MOUSEWHEEL: {
        POINT cursor = { (int)(short)LOWORD(lp), (int)(short)HIWORD(lp) };
        ScreenToClient(window, &cursor);
        int delta = (short)HIWORD(wp);
        if (point_in(&g_legend_rect, cursor.x, cursor.y)) {
            g_legend_scroll -= delta / 4;
            if (g_legend_scroll < 0) g_legend_scroll = 0;
            int max_scroll = g_model->empire_count * kLegendRow + 16 - (g_legend_rect.bottom - g_legend_rect.top);
            if (max_scroll < 0) max_scroll = 0;
            if (g_legend_scroll > max_scroll) g_legend_scroll = max_scroll;
            redraw(window);
            return 0;
        }
        if (point_in(&g_map_rect, cursor.x, cursor.y)) {
            double factor = 1.0 + (delta / 120.0) * 0.12;
            if (factor < 0.2) factor = 0.2;
            zoom_at((double)(cursor.x - g_map_rect.left), (double)(cursor.y - g_map_rect.top), factor);
            redraw(window);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            if (g_lane_mode) {
                if (g_lane_from >= 0 || g_lane_snap >= 0 || g_lane_dragging) {
                    clear_lane_drag();
                    redraw(window);
                }
            } else if (!g_star_mode && g_selected >= 0) {
                g_selected = -1;
                redraw(window);
            }
        }
        return 0;
    case WM_CLOSE:
        finish(1);
        return 0;
    case WM_DESTROY:
        return 0;
    default:
        return DefWindowProcA(window, msg, wp, lp);
    }
}

static void map_log(const char *text) {
    HMODULE module = NULL;
    if (!text || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                     (LPCSTR)startmap_show, &module)) {
        return;
    }
    wchar_t path[MAX_PATH];
    DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
    if (!length || length >= MAX_PATH) {
        return;
    }
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash || slash - path + 24 >= MAX_PATH) {
        return;
    }
    slash[1] = 0;
    wcscat(path, L"stellaris-win.log");
    FILE *file = _wfopen(path, L"a");
    if (!file) {
        return;
    }
    fprintf(file, "%s\n", text);
    fclose(file);
}

typedef struct {
    DWORD pid;
    HWND best;
    HWND owned;
    LONG best_area;
    LONG owned_area;
} HostSearch;

static BOOL CALLBACK pick_host(HWND hwnd, LPARAM param) {
    HostSearch *search = (HostSearch *)param;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != search->pid || !IsWindowVisible(hwnd)) {
        return TRUE;
    }
    if (GetWindowLong(hwnd, GWL_STYLE) & WS_CHILD) {
        return TRUE;
    }
    char name[64];
    if (GetClassNameA(hwnd, name, (int)sizeof(name)) > 0 && strcmp(name, "StellarisStartMap") == 0) {
        return TRUE;
    }
    RECT client;
    if (!GetClientRect(hwnd, &client)) {
        return TRUE;
    }
    LONG width = client.right - client.left;
    LONG height = client.bottom - client.top;
    if (width < 320 || height < 240) {
        return TRUE;
    }
    LONG area = width * height;
    if (GetWindow(hwnd, GW_OWNER)) {
        if (area > search->owned_area) {
            search->owned_area = area;
            search->owned = hwnd;
        }
        return TRUE;
    }
    if (area > search->best_area) {
        search->best_area = area;
        search->best = hwnd;
    }
    return TRUE;
}

static HWND find_host(int *owned_fallback) {
    HostSearch search;
    memset(&search, 0, sizeof(search));
    search.pid = GetCurrentProcessId();
    EnumWindows(pick_host, (LPARAM)&search);
    if (search.best) {
        *owned_fallback = 0;
        return search.best;
    }
    if (search.owned) {
        *owned_fallback = 1;
        return search.owned;
    }
    *owned_fallback = 0;
    return NULL;
}

static int show_editor_cursor(void) {
    int bumps = 0;
    while (bumps < 32) {
        int count = ShowCursor(TRUE);
        bumps++;
        if (count >= 0) {
            break;
        }
    }
    return bumps;
}

static void restore_editor_cursor(int bumps) {
    while (bumps > 0) {
        ShowCursor(FALSE);
        bumps--;
    }
}

int startmap_show(MapModel *model) {
    if (!model || model->star_count < 2 || model->empire_count < 1) {
        return 0;
    }
    g_model = model;
    g_selected = 0;
    g_lane_mode = 0;
    g_star_mode = 0;
    clear_lane_drag();
    g_drag_star = -1;
    g_panning = 0;
    g_have_bounds = 0;
    g_zoom = 1;
    g_pan_x = 0;
    g_pan_y = 0;
    g_legend_scroll = 0;
    g_tracking = 0;
    g_finished = 0;
    g_hub_applied = 0;
    g_hub_fe_count = 0;
    model->kept = 1;

    int owned_fallback = 0;
    HWND host = find_host(&owned_fallback);
    if (!host) {
        map_log("start map host missing");
        return 0;
    }
    RECT client;
    if (!GetClientRect(host, &client)) {
        map_log("start map host missing");
        return 0;
    }
    POINT origin = {0, 0};
    ClientToScreen(host, &origin);
    int width = client.right - client.left;
    int height = client.bottom - client.top;
    if (width < 320 || height < 240) {
        map_log("start map host missing");
        return 0;
    }

    WNDCLASSA klass;
    memset(&klass, 0, sizeof(klass));
    klass.lpfnWndProc = map_wndproc;
    klass.hInstance = GetModuleHandleA(NULL);
    klass.lpszClassName = "StellarisStartMap";
    klass.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassA(&klass);

    BOOL host_was_enabled = IsWindowEnabled(host);
    if (host_was_enabled) {
        EnableWindow(host, FALSE);
    }
    HWND window = CreateWindowExA(WS_EX_TOOLWINDOW, "StellarisStartMap", "",
                                  WS_POPUP | WS_VISIBLE, origin.x, origin.y, width, height,
                                  host, NULL, GetModuleHandleA(NULL), NULL);
    if (!window) {
        if (host_was_enabled && IsWindow(host)) {
            EnableWindow(host, TRUE);
        }
        map_log("start map overlay failed");
        return 0;
    }
    SetWindowPos(window, HWND_TOP, origin.x, origin.y, width, height, SWP_SHOWWINDOW);
    GetClientRect(window, &client);
    layout_window(client.right - client.left, client.bottom - client.top);
    RECT previous_clip;
    GetClipCursor(&previous_clip);
    ClipCursor(NULL);
    int cursor_bumps = show_editor_cursor();
    SetCursor(LoadCursor(NULL, IDC_ARROW));
    SetForegroundWindow(window);
    SetFocus(window);
    if (owned_fallback) {
        map_log("start map overlay owned host");
    } else {
        map_log("start map overlay");
    }

    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    restore_editor_cursor(cursor_bumps);
    ClipCursor(&previous_clip);
    if (host_was_enabled && IsWindow(host)) {
        EnableWindow(host, TRUE);
    }
    if (IsWindow(window)) {
        DestroyWindow(window);
    }
    if (IsWindow(host)) {
        SetForegroundWindow(host);
    }
    g_model = NULL;
    return 1;
}
