// Map editor in a borderless popup owned by the Stellaris window. It covers that
// window's client area, so it stays on the same screen. A child window is invisible
// under this build's flip-model swap chain, so the editor is an owned popup.
// Stored coordinates stay in game space. The view is turned 180 degrees.

#include "map.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { kHidden = 4, kLegendRow = 40 };
static const double kGalaxyLimit = (double)0x2FAF080;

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
        return 1;
    }
    strip_edges(index, 1);
    for (int i = 0; i < g_model->empire_count; i++) {
        shift_ref(&g_model->empires[i].home, index);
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
    case WM_LBUTTONDOWN:
        if (point_in(&g_done_btn, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp))) {
            finish(0);
            return 0;
        }
        if (point_in(&g_empire_btn, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp))) {
            enter_empire_move();
            redraw(window);
            return 0;
        }
        if (point_in(&g_lane_btn, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp))) {
            g_lane_mode = 1;
            g_star_mode = 0;
            clear_lane_drag();
            g_drag_star = -1;
            redraw(window);
            return 0;
        }
        if (point_in(&g_star_btn, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp))) {
            g_star_mode = 1;
            g_lane_mode = 0;
            clear_lane_drag();
            g_drag_star = -1;
            redraw(window);
            return 0;
        }
        if (point_in(&g_legend_rect, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp))) {
            on_legend(window, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp));
            return 0;
        }
        map_mouse_down(window, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp), 0);
        return 0;
    case WM_RBUTTONDOWN:
        map_mouse_down(window, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp), 1);
        return 0;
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
