#include "bind.h"
#include "decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char g_reason[160];

static void set_reason(const char *text) {
    snprintf(g_reason, sizeof(g_reason), "%s", text ? text : "not bound");
}

const char *startmap_bind_reason(void) {
    return g_reason;
}

typedef struct {
    uint32_t va;
    uint32_t span;
    uint32_t raw;
    uint32_t raw_size;
} Section;

typedef struct {
    uint8_t *file;
    size_t size;
    uint64_t preferred;
    Section secs[32];
    int nsec;
    uint32_t pdata_off;
    uint32_t pdata_size;
    uint32_t text_rva;
    uint32_t text_size;
    uint32_t text_off;
} Image;

static uint16_t ru16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t ru32(const uint8_t *p) {
    return (uint32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24));
}

static uint64_t ru64(const uint8_t *p) {
    return (uint64_t)ru32(p) | ((uint64_t)ru32(p + 4) << 32);
}

static int load_image(const char *path, Image *image) {
    memset(image, 0, sizeof(*image));
    FILE *file = fopen(path, "rb");
    if (!file) {
        set_reason("game file missing");
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        set_reason("game file unreadable");
        return 0;
    }
    long bytes = ftell(file);
    if (bytes < 0x200 || bytes > 200L * 1024 * 1024) {
        fclose(file);
        set_reason("game file unreadable");
        return 0;
    }
    rewind(file);
    image->file = (uint8_t *)malloc((size_t)bytes);
    image->size = (size_t)bytes;
    if (!image->file || fread(image->file, 1, (size_t)bytes, file) != (size_t)bytes) {
        fclose(file);
        set_reason("game file unreadable");
        return 0;
    }
    fclose(file);
    if (image->file[0] != 'M' || image->file[1] != 'Z') {
        set_reason("not a windows game");
        return 0;
    }
    uint32_t pe = ru32(image->file + 0x3C);
    if ((size_t)pe + 0x120 > image->size || memcmp(image->file + pe, "PE\0\0", 4) != 0) {
        set_reason("not a windows game");
        return 0;
    }
    if (ru16(image->file + pe + 4) != 0x8664) {
        set_reason("not a 64-bit game");
        return 0;
    }
    uint16_t nsec = ru16(image->file + pe + 6);
    uint16_t opt = ru16(image->file + pe + 20);
    uint8_t *optional = image->file + pe + 24;
    if (nsec > 32 || (size_t)pe + 24 + opt + (size_t)nsec * 40 > image->size) {
        set_reason("game headers unreadable");
        return 0;
    }
    if (ru16(optional) != 0x20B) {
        set_reason("not a 64-bit game");
        return 0;
    }
    image->preferred = ru64(optional + 24);
    uint8_t *sec = optional + opt;
    for (int i = 0; i < nsec; i++) {
        uint8_t *s = sec + i * 40;
        Section *out = &image->secs[image->nsec++];
        out->span = ru32(s + 8);
        out->va = ru32(s + 12);
        out->raw_size = ru32(s + 16);
        out->raw = ru32(s + 20);
        uint32_t bigger = out->span > out->raw_size ? out->span : out->raw_size;
        out->span = bigger;
        char name[9];
        memcpy(name, s, 8);
        name[8] = 0;
        if (strcmp(name, ".pdata") == 0) {
            image->pdata_off = out->raw;
            image->pdata_size = out->raw_size;
        }
        if (strcmp(name, ".text") == 0) {
            image->text_rva = out->va;
            image->text_size = out->raw_size;
            image->text_off = out->raw;
        }
    }
    if (!image->pdata_size || !image->text_size) {
        set_reason("game sections missing");
        return 0;
    }
    return 1;
}

static void close_image(Image *image) {
    free(image->file);
    image->file = NULL;
}

static const uint8_t *rva_ptr(const Image *image, uint32_t rva, uint32_t need) {
    for (int i = 0; i < image->nsec; i++) {
        const Section *s = &image->secs[i];
        if (rva < s->va || rva >= s->va + s->span) {
            continue;
        }
        uint32_t delta = rva - s->va;
        if (delta + need > s->raw_size) {
            return NULL;
        }
        if ((size_t)s->raw + delta + need > image->size) {
            return NULL;
        }
        return image->file + s->raw + delta;
    }
    return NULL;
}

static int file_rva(const Image *image, size_t off, uint32_t *rva) {
    for (int i = 0; i < image->nsec; i++) {
        const Section *s = &image->secs[i];
        if (off >= s->raw && off < (size_t)s->raw + s->raw_size) {
            *rva = s->va + (uint32_t)(off - s->raw);
            return 1;
        }
    }
    return 0;
}

static int func_at(const Image *image, uint32_t rva, uint32_t *begin, uint32_t *end) {
    uint32_t n = image->pdata_size / 12;
    uint32_t lo = 0;
    uint32_t hi = n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const uint8_t *ent = image->file + image->pdata_off + mid * 12;
        if (image->pdata_off + (mid + 1) * 12 > image->size) {
            return 0;
        }
        uint32_t b = ru32(ent);
        uint32_t e = ru32(ent + 4);
        if (rva < b) {
            hi = mid;
        } else if (rva >= e) {
            lo = mid + 1;
        } else {
            if (e <= b || e - b > 0x20000) {
                return 0;
            }
            *begin = b;
            *end = e;
            return 1;
        }
    }
    return 0;
}

static int find_string(const Image *image, const char *text, const char *skip, uint32_t *rva) {
    if (skip && strstr(text, skip)) {
        return 0;
    }
    size_t len = strlen(text);
    int hits = 0;
    uint32_t found = 0;
    const uint8_t *file = image->file;
    for (size_t i = 1; i + len + 1 < image->size; i++) {
        if (file[i - 1] != 0 || memcmp(file + i, text, len) != 0 || file[i + len] != 0) {
            continue;
        }
        uint32_t at = 0;
        if (!file_rva(image, i, &at)) {
            continue;
        }
        hits++;
        found = at;
        if (hits > 1) {
            return 0;
        }
        i += len;
    }
    if (hits != 1) {
        return 0;
    }
    *rva = found;
    return 1;
}

typedef struct {
    uint32_t rva;
    uint32_t begin;
    uint32_t end;
    X64Insn in;
} Hit;

static int reaches(const Image *image, uint32_t begin, uint32_t end, uint32_t site) {
    uint32_t at = begin;
    while (at < end && at <= site) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        if (at == site) {
            return 1;
        }
        at += (uint32_t)len;
    }
    return 0;
}

static int steal_len(const Image *image, uint32_t begin, uint32_t end) {
    uint32_t at = begin;
    int total = 0;
    while (at < end && total < 14) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0 || insn.rip || insn.rel) {
            return 0;
        }
        total += len;
        at += (uint32_t)len;
        if (total > 32) {
            return 0;
        }
    }
    return total >= 14 ? total : 0;
}

static uint32_t rip_target(uint32_t rva, const X64Insn *insn) {
    return (uint32_t)((int64_t)rva + insn->len + insn->disp);
}

static uint32_t rel_target(uint32_t rva, const X64Insn *insn) {
    return (uint32_t)((int64_t)rva + insn->len + insn->imm);
}

typedef struct {
    uint32_t string_rva;
    uint32_t hits[8];
    int n;
} LeaCtx;

static int collect_leas(const Image *image, uint32_t string_rva, uint32_t *hits, int cap) {
    if (image->text_off + image->text_size > image->size) {
        return 0;
    }
    const uint8_t *text = image->file + image->text_off;
    int count = 0;
    for (uint32_t i = 0; i + 7 <= image->text_size; i++) {
        uint8_t rex = text[i];
        if (rex < 0x48 || rex > 0x4F || text[i + 1] != 0x8D || (text[i + 2] & 0xC7) != 0x05) {
            continue;
        }
        int32_t disp = (int32_t)ru32(text + i + 3);
        uint32_t insn = image->text_rva + i;
        uint32_t target = (uint32_t)((int64_t)insn + 7 + disp);
        if (target == string_rva) {
            if (count < cap) {
                hits[count] = insn;
            }
            count++;
        }
    }
    return count;
}

static int string_func(const Image *image, const char *text, const char *skip, uint32_t *begin, uint32_t *end) {
    uint32_t str = 0;
    if (!find_string(image, text, skip, &str)) {
        return 0;
    }
    uint32_t hits[8];
    int n = collect_leas(image, str, hits, 8);
    if (n < 1 || n > 8) {
        return 0;
    }
    LeaCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.n = n > 8 ? 8 : n;
    for (int i = 0; i < ctx.n; i++) {
        ctx.hits[i] = hits[i];
    }
    uint32_t funcs[8];
    uint32_t ends[8];
    int nfunc = 0;
    for (int i = 0; i < ctx.n && i < 8; i++) {
        uint32_t b = 0, e = 0;
        if (!func_at(image, ctx.hits[i], &b, &e) || !reaches(image, b, e, ctx.hits[i])) {
            continue;
        }
        int known = 0;
        for (int j = 0; j < nfunc; j++) {
            if (funcs[j] == b) {
                known = 1;
            }
        }
        if (!known && nfunc < 8) {
            funcs[nfunc] = b;
            ends[nfunc] = e;
            nfunc++;
        }
    }
    if (nfunc != 1) {
        return 0;
    }
    *begin = funcs[0];
    *end = ends[0];
    return 1;
}

static int reg_mov_from(const X64Insn *insn, int src, int *dst) {
    if (insn->op == X64_MOV && !insn->mem && insn->src == src && insn->dst >= 0 && insn->dst != src) {
        *dst = insn->dst;
        return 1;
    }
    return 0;
}

static int mem_base_disp(const X64Insn *insn, int base, int disp, int width) {
    return insn->mem && insn->index < 0 && insn->base == base && insn->disp == disp &&
           (width == 0 || insn->width == width);
}

typedef struct {
    int meta;
    uint32_t target;
    int hits;
} ReorderCtx;

static int reorder_visit(uint32_t rva, const X64Insn *insn, void *ctx) {
    (void)rva;
    (void)insn;
    (void)ctx;
    return 1;
}

static int find_reorder(const Image *image, uint32_t begin, uint32_t end, uint32_t *target, int *meta,
                          uint32_t *site) {
    uint32_t at = begin;
    X64Insn window[20];
    uint32_t wrva[20];
    int wn = 0;
    int hits = 0;
    int found_meta = -1;
    uint32_t found = 0;
    uint32_t found_site = 0;
    while (at < end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        if (wn == 20) {
            memmove(window, window + 1, 19 * sizeof(X64Insn));
            memmove(wrva, wrva + 1, 19 * sizeof(uint32_t));
            wn = 19;
        }
        window[wn] = insn;
        wrva[wn] = at;
        wn++;
        if (insn.op == X64_CALL && insn.rel) {
            int home_reg = -1;
            int count_reg = -1;
            int cluster = 0;
            for (int i = wn - 2; i >= 0; i--) {
                const X64Insn *in = &window[i];
                if (in->op == X64_CALL) {
                    break;
                }
                if (in->op == X64_MOV && in->mem && in->index < 0 && in->dst == 2 && in->width == 8 && in->disp == 8) {
                    home_reg = in->base;
                }
                if (in->op == X64_MOV && in->mem && in->index < 0 && in->dst == 8 && in->width == 4 && in->disp == 0x14) {
                    count_reg = in->base;
                }
                if (in->op == X64_LEA && in->mem && in->index < 0 && in->disp == 0x60) {
                    if (home_reg >= 0 && in->base == home_reg) {
                        cluster = 1;
                    }
                }
            }
            if (home_reg >= 0 && home_reg == count_reg && cluster) {
                hits++;
                found = rel_target(at, &insn);
                found_meta = home_reg;
                found_site = at;
            }
        }
        at += (uint32_t)len;
        (void)wrva;
    }
    if (hits != 1 || found_meta < 0) {
        return 0;
    }
    *target = found;
    *meta = found_meta;
    *site = found_site;
    (void)reorder_visit;
    return 1;
}

static int masked_and(const X64Insn *insn, int *reg) {
    if (insn->mem || insn->imm != 0xffffff) {
        return 0;
    }
    if (insn->op == X64_AND && insn->dst >= 0) {
        *reg = insn->dst;
        return 1;
    }
    if (insn->op == X64_ALU && insn->dst < 0 && !insn->rip && !insn->rel) {
        *reg = 0;
        return 1;
    }
    if (insn->op == X64_ALU && insn->dst >= 0 && !insn->mem) {
        *reg = insn->dst;
        return 1;
    }
    return 0;
}

typedef struct {
    int global_of[16];
    uint32_t global_rva[16];
    int slot_disp[48];
    uint32_t slot_rva[48];
    int nslot;
} Flow;

static void flow_clear_reg(Flow *flow, int reg) {
    if (reg >= 0 && reg < 16) {
        flow->global_of[reg] = 0;
    }
}

static void flow_step(Flow *flow, uint32_t rva, const X64Insn *insn) {
    if (insn->op == X64_CALL) {
        flow_clear_reg(flow, 0);
        flow_clear_reg(flow, 1);
        flow_clear_reg(flow, 2);
        for (int reg = 8; reg <= 11; reg++) {
            flow_clear_reg(flow, reg);
        }
        return;
    }
    if (insn->op == X64_MOV && insn->rip && insn->dst >= 0 && insn->dst < 16) {
        flow->global_of[insn->dst] = 1;
        flow->global_rva[insn->dst] = rip_target(rva, insn);
        return;
    }
    if (insn->op == X64_MOV && !insn->mem && insn->dst >= 0 && insn->dst < 16 && insn->src >= 0 && insn->src < 16) {
        flow->global_of[insn->dst] = flow->global_of[insn->src];
        flow->global_rva[insn->dst] = flow->global_rva[insn->src];
        return;
    }
    if (insn->op == X64_MOV && insn->mem && insn->index < 0 && insn->dst < 0 && insn->src >= 0 && insn->src < 16 &&
        (insn->base == 4 || insn->base == 5) && flow->global_of[insn->src] && flow->nslot < 48) {
        flow->slot_disp[flow->nslot] = insn->disp;
        flow->slot_rva[flow->nslot] = flow->global_rva[insn->src];
        flow->nslot++;
        return;
    }
    if (insn->op == X64_MOV && insn->mem && insn->index < 0 && insn->dst >= 0 && insn->dst < 16 &&
        (insn->base == 4 || insn->base == 5)) {
        flow->global_of[insn->dst] = 0;
        for (int i = flow->nslot - 1; i >= 0; i--) {
            if (flow->slot_disp[i] == insn->disp) {
                flow->global_of[insn->dst] = 1;
                flow->global_rva[insn->dst] = flow->slot_rva[i];
                break;
            }
        }
        return;
    }
    if (!insn->mem && insn->dst >= 0 && insn->dst < 16 && insn->op != X64_TEST && insn->op != X64_CMP) {
        flow_clear_reg(flow, insn->dst);
    }
}

static int find_system_list(const Image *image, uint32_t begin, uint32_t end, int meta, StartmapBind *out,
                            uint32_t *game_rva, uint32_t *db_rva) {
    uint32_t at = begin;
    Flow flow;
    memset(&flow, 0, sizeof(flow));
    X64Insn prev[24];
    uint32_t prva[24];
    Flow pflow[24];
    int pn = 0;
    int hits = 0;
    ptrdiff_t data_disp = 0;
    ptrdiff_t count_off = 0;
    ptrdiff_t entries_off = 0;
    ptrdiff_t object_off = 0;
    ptrdiff_t id_off = 0;
    uint32_t mask = 0;
    uint32_t game = 0;
    uint32_t db = 0;
    while (at < end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        int and_reg = -1;
        if (masked_and(&insn, &and_reg) && pn >= 4) {
            int id_reg = and_reg;
            int idx_reg = -1;
            int data_reg = -1;
            ptrdiff_t disp = 0;
            uint32_t game_here = 0;
            for (int i = pn - 1; i >= 0 && i >= pn - 4; i--) {
                const X64Insn *in = &prev[i];
                if (in->op == X64_MOV && !in->mem && in->dst == id_reg && in->src >= 0) {
                    id_reg = in->src;
                }
            }
            for (int i = pn - 1; i >= 0 && i >= pn - 14; i--) {
                const X64Insn *in = &prev[i];
                if (in->op == X64_MOV && in->mem && in->scale == 4 && in->width == 4 && in->dst == id_reg &&
                    idx_reg < 0) {
                    idx_reg = in->index;
                    data_reg = in->base;
                }
                if (data_reg >= 0 && in->op == X64_MOV && in->mem && in->index < 0 && in->dst == data_reg &&
                    in->width == 8 && in->base >= 0 && pflow[i].global_of[in->base]) {
                    disp = in->disp;
                    game_here = pflow[i].global_rva[in->base];
                    break;
                }
            }
            int indexed = 0;
            for (int i = pn - 1; i >= 0 && i >= pn - 16; i--) {
                const X64Insn *in = &prev[i];
                if (in->op == X64_MOVSX && in->mem && in->scale == 4 && in->width == 4 && in->dst == idx_reg) {
                    int homes = in->base;
                    for (int j = i; j >= 0 && j >= i - 6; j--) {
                        const X64Insn *h = &prev[j];
                        if (h->op == X64_MOV && mem_base_disp(h, meta, 8, 8) && h->dst == homes) {
                            indexed = 1;
                        }
                    }
                }
            }
            int db_reg = -1;
            ptrdiff_t db_count = 0;
            ptrdiff_t db_entries = 0;
            ptrdiff_t db_object = 0;
            ptrdiff_t obj_id = 0;
            uint32_t db_here = 0;
            int saw_double = 0;
            int doubled = and_reg;
            if (indexed && game_here && disp > 0x40) {
                uint32_t scan = at + (uint32_t)len;
                int steps = 0;
                int obj_reg = -1;
                while (scan < end && steps < 14 && db_here == 0) {
                    const uint8_t *q = rva_ptr(image, scan, 1);
                    if (!q) {
                        break;
                    }
                    uint32_t qroom = end - scan;
                    if (qroom > 15) {
                        qroom = 15;
                    }
                    X64Insn next;
                    int nlen = x64_decode(q, (int)qroom, &next);
                    if (nlen <= 0) {
                        break;
                    }
                    if (next.op == X64_ALU && !next.mem && next.dst >= 0 && next.dst == next.src) {
                        saw_double = 1;
                        doubled = next.dst;
                    }
                    if (next.op == X64_CMP && next.mem && next.index < 0 && next.width == 4 &&
                        (next.src == and_reg || next.dst == and_reg) && next.base >= 0) {
                        db_reg = next.base;
                        db_count = next.disp;
                    }
                    if (db_reg >= 0 && next.op == X64_MOV && next.mem && next.index < 0 && next.width == 8 &&
                        next.base == db_reg && next.dst >= 0 && next.disp != db_count) {
                        db_entries = next.disp;
                    }
                    if (saw_double && next.op == X64_MOV && next.mem && next.scale == 8 && next.index == doubled &&
                        next.dst >= 0 && next.disp == 8) {
                        obj_reg = next.dst;
                        db_object = 8;
                    }
                    if (obj_reg >= 0 && next.op == X64_CMP && next.mem && next.base == obj_reg && next.width == 4) {
                        obj_id = next.disp;
                        for (int i = pn - 1; i >= 0 && i >= pn - 12; i--) {
                            const X64Insn *in = &prev[i];
                            if (in->op == X64_MOV && in->rip && in->dst == db_reg) {
                                db_here = rip_target(prva[i], in);
                            }
                        }
                        break;
                    }
                    scan += (uint32_t)nlen;
                    steps++;
                }
            }
            if (indexed && game_here && db_here && db_count > 0 && db_entries > 0 && obj_id > 0 && db_object == 8) {
                hits++;
                data_disp = disp;
                count_off = db_count;
                entries_off = db_entries;
                object_off = db_object;
                id_off = obj_id;
                mask = 0xffffff;
                game = game_here;
                db = db_here;
                (void)count_off;
            }
        }
        if (pn == 24) {
            memmove(prev, prev + 1, 23 * sizeof(X64Insn));
            memmove(prva, prva + 1, 23 * sizeof(uint32_t));
            memmove(pflow, pflow + 1, 23 * sizeof(Flow));
            pn = 23;
        }
        prev[pn] = insn;
        prva[pn] = at;
        pflow[pn] = flow;
        pn++;
        flow_step(&flow, at, &insn);
        at += (uint32_t)len;
    }
    if (hits != 1) {
        return 0;
    }
    int saw_count = 0;
    at = begin;
    Flow check;
    memset(&check, 0, sizeof(check));
    ptrdiff_t count_disp = data_disp - 8 + 0x14;
    while (at < end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        if (insn.op == X64_MOV && insn.mem && insn.index < 0 && insn.width == 4 && insn.disp == count_disp &&
            insn.base >= 0 && check.global_of[insn.base] && check.global_rva[insn.base] == game) {
            saw_count = 1;
        }
        flow_step(&check, at, &insn);
        at += (uint32_t)len;
    }
    if (!saw_count || count_disp <= 0) {
        return 0;
    }
    out->system_array = data_disp - 8;
    out->array_data = 8;
    out->array_count = 0x14;
    out->db_count = count_off;
    out->db_entries = entries_off;
    out->db_object = object_off;
    out->entry_stride = 16;
    out->object_id = id_off;
    out->id_mask = mask;
    *game_rva = game;
    *db_rva = db;
    return out->system_array > 0;
}

static int find_coord(const Image *image, uint32_t begin, uint32_t end, ptrdiff_t *disp, ptrdiff_t *slot) {
    uint32_t at = begin;
    X64Insn prev[8];
    int pn = 0;
    int hits = 0;
    ptrdiff_t found_disp = 0;
    ptrdiff_t found_slot = 0;
    int saw_x = 0;
    int saw_y = 0;
    while (at < end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        if (insn.op == X64_CALL && !insn.rel && insn.mem && insn.base == 0 && insn.disp > 0 && insn.disp <= 0x40 &&
            pn >= 2) {
            const X64Insn *load = &prev[pn - 1];
            const X64Insn *add = &prev[pn - 2];
            int ok_add = 0;
            ptrdiff_t add_disp = 0;
            if (add->op == X64_ALU && !add->mem && add->dst >= 0 && add->imm > 0x10 && add->imm < 0x200 &&
                add->dst == load->base) {
                ok_add = 1;
                add_disp = (ptrdiff_t)add->imm;
            }
            if (add->op == X64_LEA && add->mem && add->index < 0 && add->disp > 0x10 && add->disp < 0x200 &&
                add->dst == load->base) {
                ok_add = 1;
                add_disp = add->disp;
            }
            if (ok_add && load->op == X64_MOV && load->mem && load->index < 0 && load->disp == 0 && load->dst == 0 &&
                load->width == 8) {
                if (hits && (found_disp != add_disp || found_slot != insn.disp)) {
                    return 0;
                }
                hits++;
                found_disp = add_disp;
                found_slot = insn.disp;
            }
        }
        const uint8_t *raw = p;
        int sse = 0;
        for (int i = 0; i + 1 < len; i++) {
            if (raw[i] == 0x0F && (raw[i + 1] == 0x10 || raw[i + 1] == 0x11)) {
                sse = 1;
            }
        }
        if (sse && insn.mem && insn.disp == 8) {
            saw_x = 1;
            saw_y = 1;
        }
        if (insn.mem && insn.disp == 8 && insn.width == 8 &&
            (insn.op == X64_MOV || insn.op == X64_ALU || insn.op == X64_CMP)) {
            saw_x = 1;
        }
        if (insn.mem && insn.disp == 0x10 && insn.width == 8 &&
            (insn.op == X64_MOV || insn.op == X64_ALU || insn.op == X64_CMP)) {
            saw_y = 1;
        }
        if (pn == 8) {
            memmove(prev, prev + 1, 7 * sizeof(X64Insn));
            pn = 7;
        }
        prev[pn++] = insn;
        at += (uint32_t)len;
    }
    if (!hits || !saw_x || !saw_y) {
        return 0;
    }
    *disp = found_disp;
    *slot = found_slot;
    return 1;
}

static int find_human(const Image *image, uint32_t begin, uint32_t end, uint32_t *target) {
    uint32_t at = begin;
    X64Insn prev[8];
    int pn = 0;
    int hits = 0;
    uint32_t found = 0;
    while (at < end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        if (insn.op == X64_CALL && insn.rel && pn >= 1) {
            int cmp = 0;
            int cmov = 0;
            uint32_t scan = at + (uint32_t)len;
            for (int step = 0; step < 6 && scan < end; step++) {
                const uint8_t *q = rva_ptr(image, scan, 1);
                if (!q) {
                    break;
                }
                uint32_t qroom = end - scan;
                if (qroom > 15) {
                    qroom = 15;
                }
                X64Insn next;
                int nlen = x64_decode(q, (int)qroom, &next);
                if (nlen <= 0) {
                    break;
                }
                if (next.op == X64_CMP && !next.mem && (next.dst == 0 || next.src == 0)) {
                    cmp = 1;
                }
                const uint8_t *raw = q;
                for (int i = 0; i + 1 < nlen; i++) {
                    if (raw[i] == 0x0F && raw[i + 1] >= 0x40 && raw[i + 1] <= 0x4F) {
                        cmov = 1;
                    }
                }
                scan += (uint32_t)nlen;
            }
            if (cmp && cmov) {
                hits++;
                found = rel_target(at, &insn);
            }
        }
        if (pn == 8) {
            memmove(prev, prev + 1, 7 * sizeof(X64Insn));
            pn = 7;
        }
        prev[pn++] = insn;
        at += (uint32_t)len;
    }
    if (hits != 1) {
        return 0;
    }
    *target = found;
    return 1;
}

static int body_has_hyper_insert(const Image *image, uint32_t begin, uint32_t end, ptrdiff_t *array_at) {
    uint32_t at = begin;
    X64Insn prev[6];
    int pn = 0;
    int hits = 0;
    ptrdiff_t found = 0;
    int saw_square = 0;
    while (at < end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        if (insn.op == X64_ALU && !insn.mem && insn.dst >= 0 && insn.dst == insn.src) {
            saw_square = 1;
        }
        if (insn.op == X64_MOV && insn.mem && insn.index < 0 && insn.base == 1 && insn.disp == 0x14 &&
            insn.width == 4 && pn >= 1) {
            int lea_at = -1;
            for (int back = pn - 1; back >= 0 && back >= pn - 4; back--) {
                const X64Insn *prev_insn = &prev[back];
                if (prev_insn->op == X64_LEA && prev_insn->mem && prev_insn->index < 0 && prev_insn->dst == 1 &&
                    prev_insn->disp >= 0x40 && prev_insn->disp <= 0x2000 && (prev_insn->disp % 8) == 0) {
                    lea_at = (int)prev_insn->disp;
                    break;
                }
            }
            if (lea_at >= 0) {
                hits++;
                found = lea_at;
            }
        }
        if (pn == 6) {
            memmove(prev, prev + 1, 5 * sizeof(X64Insn));
            pn = 5;
        }
        prev[pn++] = insn;
        at += (uint32_t)len;
    }
    if (hits != 1 || !saw_square) {
        return 0;
    }
    *array_at = found;
    return 1;
}

static int body_has_hyper_remove(const Image *image, uint32_t begin, uint32_t end, ptrdiff_t array_at, ptrdiff_t *stride,
                                 ptrdiff_t *other) {
    uint32_t at = begin;
    int saw_count = 0;
    int saw_data = 0;
    int saw_stride = 0;
    int saw_other = 0;
    ptrdiff_t stride_at = 0;
    ptrdiff_t other_at = 0;
    while (at < end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        if ((insn.op == X64_MOV || insn.op == X64_MOVSX) && insn.mem && insn.base == 1 &&
            insn.disp == array_at + 0x14 && insn.width == 4) {
            saw_count = 1;
        }
        if (insn.op == X64_MOV && insn.mem && insn.base == 1 && insn.disp == array_at + 8 && insn.width == 8) {
            saw_data = 1;
        }
        if (insn.op == X64_ALU && !insn.mem && insn.dst >= 0 && insn.imm >= 0x10 && insn.imm <= 0x80 &&
            (insn.imm % 8) == 0) {
            saw_stride = 1;
            stride_at = (ptrdiff_t)insn.imm;
        }
        if (insn.op == X64_CMP && insn.mem && insn.disp >= 0 && insn.disp < 0x20 && insn.width == 4) {
            saw_other = 1;
            other_at = insn.disp;
        }
        at += (uint32_t)len;
    }
    if (!saw_count || !saw_data || !saw_stride || !saw_other) {
        return 0;
    }
    *stride = stride_at;
    *other = other_at;
    return 1;
}

static int callee_matches(const Image *image, uint32_t effect_begin, uint32_t effect_end,
                          int (*match)(const Image *, uint32_t, uint32_t, void *), void *ctx, uint32_t *target) {
    uint32_t at = effect_begin;
    uint32_t seen[24];
    int count[24];
    int n = 0;
    while (at < effect_end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = effect_end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        if (insn.op == X64_CALL && insn.rel) {
            uint32_t tgt = rel_target(at, &insn);
            int slot = -1;
            for (int i = 0; i < n; i++) {
                if (seen[i] == tgt) {
                    slot = i;
                }
            }
            if (slot < 0 && n < 24) {
                seen[n] = tgt;
                count[n] = 1;
                n++;
            } else if (slot >= 0) {
                count[slot]++;
            }
        }
        at += (uint32_t)len;
    }
    int hits = 0;
    uint32_t found = 0;
    for (int i = 0; i < n; i++) {
        if (count[i] < 2) {
            continue;
        }
        uint32_t b = 0, e = 0;
        if (!func_at(image, seen[i], &b, &e)) {
            continue;
        }
        if (match(image, b, e, ctx)) {
            hits++;
            found = b;
        }
    }
    if (hits != 1) {
        return 0;
    }
    *target = found;
    return 1;
}

typedef struct {
    ptrdiff_t array_at;
} AddCtx;

static int match_add(const Image *image, uint32_t begin, uint32_t end, void *ctx) {
    AddCtx *out = ctx;
    ptrdiff_t at = 0;
    if (!body_has_hyper_insert(image, begin, end, &at)) {
        return 0;
    }
    out->array_at = at;
    return 1;
}

typedef struct {
    ptrdiff_t array_at;
    ptrdiff_t stride;
    ptrdiff_t other;
} RemCtx;

static int match_remove(const Image *image, uint32_t begin, uint32_t end, void *ctx) {
    RemCtx *out = ctx;
    ptrdiff_t stride = 0, other = 0;
    if (!body_has_hyper_remove(image, begin, end, out->array_at, &stride, &other)) {
        return 0;
    }
    out->stride = stride;
    out->other = other;
    return 1;
}

static int find_static(const Image *image, const char *skip, uint32_t *begin, uint32_t *end) {
    uint32_t place_b = 0, place_e = 0;
    if (!string_func(image,
                     "Could not find starting systems for all empires. Too few systems have spawn_weight!", skip,
                     &place_b, &place_e)) {
        return 0;
    }
    uint32_t raw_sites[32];
    int raw_n = 0;
    uint32_t text_end = image->text_rva + image->text_size;
    for (uint32_t rva = image->text_rva; rva + 5 < text_end && raw_n < 32; rva++) {
        const uint8_t *p = rva_ptr(image, rva, 5);
        if (!p || p[0] != 0xE8) {
            continue;
        }
        int32_t rel = (int32_t)ru32(p + 1);
        uint32_t tgt = (uint32_t)((int64_t)rva + 5 + rel);
        if (tgt != place_b) {
            continue;
        }
        raw_sites[raw_n++] = rva;
    }
    uint32_t callers[4];
    uint32_t caller_end[4];
    int ncall = 0;
    for (int i = 0; i < raw_n; i++) {
        uint32_t b = 0, e = 0;
        if (!func_at(image, raw_sites[i], &b, &e) || !reaches(image, b, e, raw_sites[i])) {
            continue;
        }
        int known = 0;
        for (int j = 0; j < ncall; j++) {
            if (callers[j] == b) {
                known = 1;
            }
        }
        if (!known && ncall < 4) {
            callers[ncall] = b;
            caller_end[ncall] = e;
            ncall++;
        }
    }
    if (ncall != 1) {
        return 0;
    }
    uint32_t marker = 0;
    if (!find_string(image, "invalid initializer \"%s\"", skip, &marker)) {
        return 0;
    }
    uint32_t lea_sites[8];
    int nlea = collect_leas(image, marker, lea_sites, 8);
    if (nlea < 1 || nlea > 8) {
        return 0;
    }
    uint32_t seen[48];
    int nseen = 0;
    int hits = 0;
    uint32_t found_b = 0, found_e = 0;
    uint32_t at = callers[0];
    while (at < caller_end[0]) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = caller_end[0] - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        if (insn.op == X64_CALL && insn.rel) {
            uint32_t tgt = rel_target(at, &insn);
            int known = 0;
            for (int i = 0; i < nseen; i++) {
                if (seen[i] == tgt) {
                    known = 1;
                }
            }
            if (!known) {
                if (nseen == 48) {
                    return 0;
                }
                seen[nseen++] = tgt;
                uint32_t b = 0, e = 0;
                if (func_at(image, tgt, &b, &e)) {
                    int inside = 0;
                    for (int site = 0; site < nlea; site++) {
                        if (lea_sites[site] < b || lea_sites[site] >= e) {
                            continue;
                        }
                        const uint8_t *lp = rva_ptr(image, lea_sites[site], 7);
                        X64Insn lea;
                        int llen = lp ? x64_decode(lp, 15, &lea) : 0;
                        if (llen > 0 && lea.op == X64_LEA && lea.rip && rip_target(lea_sites[site], &lea) == marker) {
                            inside = 1;
                        }
                    }
                    if (inside) {
                        hits++;
                        found_b = b;
                        found_e = e;
                    }
                }
            }
        }
        at += (uint32_t)len;
    }
    if (hits != 1) {
        return 0;
    }
    int saved = -1;
    at = found_b;
    int steps = 0;
    int saw_data = 0;
    int saw_count = 0;
    while (at < found_e && steps < 400) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = found_e - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        int dst = -1;
        if (steps < 30 && reg_mov_from(&insn, 2, &dst)) {
            saved = dst;
        }
        if (saved >= 0 && insn.op == X64_MOV && mem_base_disp(&insn, saved, 8, 8)) {
            saw_data = 1;
        }
        if (saved >= 0 && (insn.op == X64_MOV || insn.op == X64_MOVSX) && mem_base_disp(&insn, saved, 0x14, 4)) {
            saw_count = 1;
        }
        at += (uint32_t)len;
        steps++;
    }
    if (!saw_data || !saw_count) {
        return 0;
    }
    *begin = found_b;
    *end = found_e;
    return 1;
}

static uint8_t *based(uint32_t rva, uintptr_t base) {
    if (!rva) {
        return NULL;
    }
    return (uint8_t *)(base + rva);
}

// A removed star is gone from the id list, so the id-indexed object array keeps
// a null there. These checks then read that object's hyperlane count.
// More than four matches leaves the count at zero so nothing is patched.
static void find_lane_holes(const Image *image, uintptr_t base, StartmapBind *out) {
    out->hole_count = 0;
    if (!image->text_off || image->text_size < 32 || image->text_off + image->text_size > image->size) {
        return;
    }
    const uint8_t *text = image->file + image->text_off;
    uint32_t size = image->text_size;
    uint32_t off = 0;
    X64Insn prev;
    int prev_ok = 0;
    memset(&prev, 0, sizeof(prev));
    int hits = 0;
    while (off + 16 < size) {
        X64Insn in;
        int len = x64_decode(text + off, 15, &in);
        if (len <= 0) {
            off++;
            prev_ok = 0;
            continue;
        }
        int lane = in.op == X64_CMP && in.mem && in.disp == 0x59C && in.width == 4 && in.imm == 0 && in.base >= 0 &&
                   in.base != 4 && in.index < 0;
        int from_array = prev_ok && prev.op == X64_MOV && prev.width == 8 && prev.mem && prev.dst == in.base &&
                         prev.index >= 0 && prev.scale == 8;
        if (lane && from_array && off + (uint32_t)len + 2 <= size && text[off + len] == 0x74 && hits < 4) {
            uint32_t rva = image->text_rva + off;
            int8_t rel = (int8_t)text[off + len + 1];
            uint32_t jz_at = rva + (uint32_t)len;
            out->hole_site[hits] = based(rva, base);
            out->hole_skip[hits] = based(jz_at + 2 + (uint32_t)(int32_t)rel, base);
            out->hole_next[hits] = based(jz_at + 2, base);
            out->hole_reg[hits] = in.base;
            out->hole_len[hits] = len + 2;
            hits++;
        } else if (lane && from_array && off + (uint32_t)len < size && text[off + len] == 0x74) {
            hits++;
        }
        prev = in;
        prev_ok = 1;
        off += (uint32_t)len;
    }
    out->hole_count = hits > 0 && hits <= 4 ? hits : 0;
}

// The object pointer is loaded, then a field at +0x5BC is compared. The
// taken and untaken branches both read the object. The bytes after the taken
// branch clear one output slot and then advance the loop. A null uses that
// advance, after clearing the same slot by the loop index.
static void find_null_slots(const Image *image, uintptr_t base, StartmapBind *out) {
    out->slot_count = 0;
    if (!image->text_off || image->text_size < 32 || image->text_off + image->text_size > image->size) {
        return;
    }
    static const uint8_t clear_slot[] = {
        0x41, 0x8B, 0x45, 0x08, 0x25, 0xFF, 0xFF, 0xFF, 0x00, 0x48, 0xC7, 0x04, 0xC6, 0x00, 0x00, 0x00, 0x00,
    };
    const uint8_t *text = image->file + image->text_off;
    uint32_t size = image->text_size;
    uint32_t off = 0;
    X64Insn hist[4];
    int filled = 0;
    int hits = 0;
    memset(hist, 0, sizeof(hist));
    while (off + 16 < size) {
        X64Insn in;
        int len = x64_decode(text + off, 15, &in);
        if (len <= 0) {
            off++;
            filled = 0;
            continue;
        }
        int cmp = in.op == X64_CMP && in.mem && in.disp == 0x5BC && in.width == 4 && in.imm == 0 && in.base == 13 &&
                  in.index < 0;
        int mov_rax = filled == 4 && hist[0].op == X64_MOV && hist[0].width == 8 && hist[0].dst == 0 && hist[0].mem &&
                      hist[0].base == 8 && hist[0].disp == 8 && hist[0].index < 0;
        int mov_obj = filled == 4 && hist[1].op == X64_MOV && hist[1].width == 8 && hist[1].dst == 13 && hist[1].mem &&
                      hist[1].base == 14 && hist[1].index == 0 && hist[1].scale == 1 && hist[1].disp == 0;
        int mov_glob = filled == 4 && hist[2].op == X64_MOV && hist[2].width == 8 && hist[2].dst == 12 && hist[2].rip;
        int mov_rbx = filled == 4 && hist[3].op == X64_MOV && hist[3].width == 8 && !hist[3].mem && hist[3].dst == 3 &&
                      hist[3].src == 1;
        int shaped = cmp && mov_rax && mov_obj && mov_glob && mov_rbx && off + (uint32_t)len + 6 <= size &&
                     text[off + (uint32_t)len] == 0x0F && text[off + (uint32_t)len + 1] == 0x85;
        if (shaped && hits < 4) {
            uint32_t rva = image->text_rva + off;
            uint32_t jne_at = rva + (uint32_t)len;
            uint32_t rel_at = off + (uint32_t)len + 2;
            uint32_t rel_u = (uint32_t)text[rel_at] | ((uint32_t)text[rel_at + 1] << 8) |
                             ((uint32_t)text[rel_at + 2] << 16) | ((uint32_t)text[rel_at + 3] << 24);
            uint32_t taken = jne_at + 6 + rel_u;
            const uint8_t *clear = rva_ptr(image, taken, (uint32_t)sizeof(clear_slot));
            if (clear && memcmp(clear, clear_slot, sizeof(clear_slot)) == 0) {
                out->slot_site[hits] = based(rva, base);
                out->slot_skip[hits] = based(taken, base);
                out->slot_next[hits] = based(jne_at + 6, base);
                out->slot_step[hits] = based(taken + (uint32_t)sizeof(clear_slot), base);
                out->slot_reg[hits] = in.base;
                out->slot_len[hits] = len + 6;
                hits++;
            }
        } else if (shaped) {
            hits++;
        }
        if (filled < 4) {
            hist[filled++] = in;
        } else {
            memmove(hist, hist + 1, 3 * sizeof(hist[0]));
            hist[3] = in;
        }
        off += (uint32_t)len;
    }
    out->slot_count = hits > 0 && hits <= 4 ? hits : 0;
}

typedef struct {
    uint32_t rva;
    X64Insn in;
} StarIns;

static int begins_with_jmp(const Image *image, uint32_t rva) {
    const uint8_t *p = rva_ptr(image, rva, 1);
    return p && p[0] == 0xE9;
}

static int walk_ins(const Image *image, uint32_t begin, uint32_t end, StarIns *out, int cap) {
    int count = 0;
    uint32_t at = begin;
    while (at < end && count < cap) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            break;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            break;
        }
        out[count].rva = at;
        out[count].in = insn;
        count++;
        at += (uint32_t)len;
    }
    return count;
}

// The creator is the call beside "Creating Star!" whose result is clamped to the
// galaxy edge. Its body hands out an id and stores the star class. The name
// object and the array allocator are the bytes around that same call.
static void find_added_star(const Image *image, uintptr_t base, uint32_t db_rva, StartmapBind *out) {
    uint32_t begin = 0, end = 0;
    if (!string_func(image, "Creating Star! Random: ", NULL, &begin, &end) || !db_rva) {
        return;
    }
    StarIns *ins = (StarIns *)malloc(8000 * sizeof(StarIns));
    if (!ins) {
        return;
    }
    int count = walk_ins(image, begin, end, ins, 8000);
    int call_at = -1;
    uint32_t create = 0;
    ptrdiff_t klass = 0;
    int hits = 0;
    for (int i = 0; i < count; i++) {
        if (ins[i].in.op != X64_CALL || !ins[i].in.rel) {
            continue;
        }
        int near_limit = 0;
        for (int j = i + 1; j < count && j < i + 50; j++) {
            if (ins[j].in.imm == 0x2FAF080) {
                near_limit = 1;
            }
        }
        if (!near_limit) {
            continue;
        }
        uint32_t target = rel_target(ins[i].rva, &ins[i].in);
        StarIns body[900];
        int bn = walk_ins(image, target, target + 0x300, body, 900);
        int saw_mask = 0;
        int saw_db = 0;
        int stores = 0;
        ptrdiff_t disp = 0;
        int saved = 8;
        for (int b = 0; b < bn; b++) {
            X64Insn *in = &body[b].in;
            if (in->imm == 0xffffff) {
                saw_mask = 1;
            }
            if (in->rip && rip_target(body[b].rva, in) == db_rva) {
                saw_db = 1;
            }
            if (!in->mem && in->op == X64_MOV && in->src == saved && in->dst >= 0 && in->dst != saved) {
                saved = in->dst;
            }
            if (saw_db && in->mem && in->op == X64_MOV && in->src == saved && in->disp >= 0x80 && in->disp <= 0x800) {
                stores++;
                disp = in->disp;
            }
        }
        if (saw_mask && saw_db && stores == 1) {
            hits++;
            call_at = i;
            create = target;
            klass = disp;
        }
    }
    if (hits != 1 || call_at < 0) {
        free(ins);
        return;
    }
    int name_base = -1;
    ptrdiff_t name_disp = 0;
    for (int i = call_at - 1; i >= 0 && i >= call_at - 4; i--) {
        X64Insn *in = &ins[i].in;
        if (in->op == X64_LEA && in->mem && in->index < 0 && in->dst == 2 && in->base >= 0) {
            name_base = in->base;
            name_disp = in->disp;
            break;
        }
    }
    uint32_t header = 0;
    uint32_t tail = 0;
    if (name_base >= 0) {
        for (int i = call_at - 1; i >= 0 && i >= call_at - 40; i--) {
            X64Insn *in = &ins[i].in;
            if (in->op != X64_MOV || !in->mem || in->base != name_base || in->src < 0) {
                continue;
            }
            uint32_t *slot = NULL;
            if (in->disp == name_disp) {
                slot = &header;
            } else if (in->disp == name_disp + 0x40) {
                slot = &tail;
            }
            if (!slot || *slot) {
                continue;
            }
            for (int j = i; j >= 0 && j >= i - 30; j--) {
                X64Insn *src = &ins[j].in;
                if (src->op == X64_LEA && src->rip && src->dst == in->src) {
                    *slot = rip_target(ins[j].rva, src);
                    break;
                }
                if (!src->mem && src->dst == in->src && src->op != X64_LEA) {
                    break;
                }
            }
        }
    }
    ptrdiff_t coord_at = 0;
    int coord_hits = 0;
    for (int i = call_at + 1; i < count; i++) {
        X64Insn *in = &ins[i].in;
        if (in->op != X64_LEA || !in->mem || in->index >= 0 || in->dst < 0 || in->disp < 0x100 || in->disp > 0x800) {
            continue;
        }
        int saw_flag = 0;
        int saw_limit = 0;
        for (int j = i + 1; j < count && j < i + 30; j++) {
            X64Insn *next = &ins[j].in;
            if (!next->mem && next->op == X64_MOV && next->dst >= 0 && next->imm == -1) {
                for (int k = j + 1; k < count && k < j + 4; k++) {
                    X64Insn *store = &ins[k].in;
                    if (store->op == X64_MOV && store->mem && store->base == in->dst && store->disp == 0x20 &&
                        store->src == next->dst) {
                        saw_flag = 1;
                    }
                }
            }
            if (next->imm == 0x2FAF080) {
                saw_limit = 1;
            }
        }
        if (saw_flag && saw_limit) {
            coord_hits++;
            coord_at = in->disp;
        }
    }
    int alloc_hits = 0;
    uint32_t alloc = 0;
    for (int i = call_at + 1; i < count; i++) {
        if (ins[i].in.op != X64_MOV || ins[i].in.mem || ins[i].in.dst != 0 || ins[i].in.imm != 8) {
            continue;
        }
        for (int j = i + 1; j < count && j < i + 8; j++) {
            if (ins[j].in.op == X64_CALL && ins[j].in.rel) {
                uint32_t target = rel_target(ins[j].rva, &ins[j].in);
                if (begins_with_jmp(image, target)) {
                    alloc_hits++;
                    alloc = target;
                }
                break;
            }
        }
    }
    int grow_hits = 0;
    uint32_t grow = 0;
    ptrdiff_t cap_disp = 0;
    for (int i = 0; i < count; i++) {
        if (ins[i].in.op != X64_LEA || !ins[i].in.rip) {
            continue;
        }
        uint32_t target = rip_target(ins[i].rva, &ins[i].in);
        StarIns grow_ins[80];
        int gn = walk_ins(image, target, target + 0x80, grow_ins, 80);
        int saw_count = 0;
        ptrdiff_t other = 0;
        int others = 0;
        for (int g = 0; g < gn; g++) {
            X64Insn *in = &grow_ins[g].in;
            if (!in->mem || in->width != 4 || (in->base != 1 && in->base != 3) || in->disp <= 0 || in->disp > 0x40) {
                continue;
            }
            if (in->disp == out->array_count) {
                saw_count = 1;
            } else if (others == 0) {
                other = in->disp;
                others++;
            } else if (in->disp != other) {
                others++;
            }
        }
        if (!saw_count || others != 1) {
            continue;
        }
        grow_hits++;
        grow = target;
        cap_disp = other;
    }
    int free_hits = 0;
    uint32_t freer = 0;
    if (grow_hits == 1) {
        StarIns grow_ins[80];
        int gn = walk_ins(image, grow, grow + 0x80, grow_ins, 80);
        for (int g = 0; g < gn; g++) {
            if (grow_ins[g].in.op != X64_CALL || !grow_ins[g].in.rel) {
                continue;
            }
            uint32_t target = rel_target(grow_ins[g].rva, &grow_ins[g].in);
            if (!begins_with_jmp(image, target)) {
                continue;
            }
            free_hits++;
            freer = target;
        }
    }
    if (!header || !tail || header == tail || coord_hits != 1 || alloc_hits != 1 || grow_hits != 1 || free_hits != 1 ||
        !cap_disp) {
        free(ins);
        return;
    }
    out->create_star = based(create, base);
    out->name_header = based(header, base);
    out->name_tail = based(tail, base);
    out->array_new = based(alloc, base);
    out->array_free = based(freer, base);
    out->star_class = klass;
    out->coord_at = coord_at;
    out->array_cap = cap_disp;
    out->have_create = 1;
    free(ins);
}

// A register the reorder stub can push and pop. Volatile registers still hold
// the caller's value on entry, but the count argument already occupies r8.
static int meta_reg_copyable(int reg) {
    return reg == 3 || reg == 5 || reg == 6 || reg == 7 || (reg >= 12 && reg <= 15);
}

static int writes_reg(const X64Insn *insn, int reg) {
    if (reg < 0 || reg > 15) {
        return 0;
    }
    if (insn->op == X64_CALL) {
        return reg == 0 || reg == 1 || reg == 2 || (reg >= 8 && reg <= 11);
    }
    if (insn->dst != reg) {
        return 0;
    }
    if (insn->op == X64_TEST || insn->op == X64_CMP || insn->op == X64_JMP || insn->op == X64_JCC) {
        return 0;
    }
    return 1;
}

static void step_meta(uint8_t *live, const X64Insn *insn) {
    if (insn->op == X64_CALL) {
        live[0] = 0;
        live[1] = 0;
        live[2] = 0;
        live[8] = 0;
        live[9] = 0;
        live[10] = 0;
        live[11] = 0;
        return;
    }
    if (insn->op == X64_MOV && !insn->mem && insn->width == 8 && insn->dst >= 0 && insn->dst < 16 && insn->src >= 0 &&
        insn->src < 16) {
        live[insn->dst] = live[insn->src];
        return;
    }
    if (writes_reg(insn, insn->dst)) {
        live[insn->dst] = 0;
    }
}

typedef struct {
    uint32_t rva;
    X64Insn in;
    Flow flow;
    uint8_t meta[16];
} GrowSnap;

static void push_snap(GrowSnap *win, int *wn, uint32_t rva, const X64Insn *insn, const Flow *flow,
                      const uint8_t *meta) {
    if (*wn == 32) {
        memmove(win, win + 1, 31 * sizeof(GrowSnap));
        *wn = 31;
    }
    win[*wn].rva = rva;
    win[*wn].in = *insn;
    win[*wn].flow = *flow;
    memcpy(win[*wn].meta, meta, 16);
    (*wn)++;
}

// this is lea rcx, [live metadata + imm]. edx is the system count, either
// through the game global or as a rip-relative load of that word.
static int match_planet_grow(const GrowSnap *win, int wn, uint32_t game_rva, ptrdiff_t count_disp, int *imm) {
    int have_lea = 0;
    int have_count = 0;
    int found = 0;
    for (int i = wn - 1; i >= 0; i--) {
        const X64Insn *in = &win[i].in;
        if (in->op == X64_CALL) {
            break;
        }
        if (!have_lea && in->op == X64_LEA && in->mem && in->index < 0 && in->dst == 1 && in->base >= 0 &&
            in->base < 16 && in->disp > 0 && in->disp < 0x200 && (in->disp % 8) == 0 && win[i].meta[in->base]) {
            int killed = 0;
            for (int k = i + 1; k < wn; k++) {
                if (writes_reg(&win[k].in, 1)) {
                    killed = 1;
                }
            }
            if (!killed) {
                have_lea = 1;
                found = in->disp;
            }
        }
        if (!have_count && in->op == X64_MOV && in->mem && in->width == 4 && in->dst == 2) {
            int is_count = 0;
            if (in->rip && rip_target(win[i].rva, in) == game_rva + (uint32_t)count_disp) {
                is_count = 1;
            }
            if (!in->rip && in->index < 0 && in->disp == (int)count_disp && in->base >= 0 && in->base < 16 &&
                win[i].flow.global_of[in->base] && win[i].flow.global_rva[in->base] == game_rva) {
                is_count = 1;
            }
            int killed = 0;
            for (int k = i + 1; k < wn; k++) {
                if (writes_reg(&win[k].in, 2)) {
                    killed = 1;
                }
            }
            if (!killed && is_count) {
                have_count = 1;
            }
        }
    }
    if (!have_lea || !have_count) {
        return 0;
    }
    *imm = found;
    return 1;
}

// A qword load of the planet-list data pointer before reorder means the game
// cached the buffer. Growing would free it out from under that register.
static int cached_planet_data(const Image *image, uint32_t begin, uint32_t end, int planet_off) {
    uint8_t meta[16];
    uint8_t arr[16];
    memset(meta, 0, sizeof(meta));
    memset(arr, 0, sizeof(arr));
    meta[8] = 1;
    uint32_t at = begin;
    while (at < end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 1;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 1;
        }
        if (insn.op == X64_MOV && insn.mem && insn.index < 0 && insn.width == 8 && insn.base >= 0 && insn.base < 16) {
            if (meta[insn.base] && insn.disp == planet_off + 8) {
                return 1;
            }
            if (arr[insn.base] && insn.disp == 8) {
                return 1;
            }
        }
        if (insn.op == X64_CALL) {
            meta[0] = meta[1] = meta[2] = 0;
            meta[8] = meta[9] = meta[10] = meta[11] = 0;
            arr[0] = arr[1] = arr[2] = 0;
            arr[8] = arr[9] = arr[10] = arr[11] = 0;
        } else if (insn.op == X64_MOV && !insn.mem && insn.width == 8 && insn.dst >= 0 && insn.dst < 16 &&
                   insn.src >= 0 && insn.src < 16) {
            meta[insn.dst] = meta[insn.src];
            arr[insn.dst] = arr[insn.src];
        } else if (insn.op == X64_LEA && insn.mem && insn.index < 0 && insn.dst >= 0 && insn.dst < 16 &&
                   insn.base >= 0 && insn.base < 16 && meta[insn.base] && insn.disp == planet_off) {
            arr[insn.dst] = 1;
            meta[insn.dst] = 0;
        } else if (writes_reg(&insn, insn.dst)) {
            meta[insn.dst] = 0;
            arr[insn.dst] = 0;
        }
        at += (uint32_t)len;
    }
    return 0;
}

// One resize of the per-star planet lists before reorder. Zero or two leaves
// the grow unset. The metadata register has to still be the one copied from r8.
static int find_planet_lists(const Image *image, uint32_t begin, uint32_t end, uint32_t reorder_site, int meta_reg,
                             uint32_t game_rva, ptrdiff_t count_disp, uint32_t *grow, int *offset) {
    if (!reorder_site || reorder_site <= begin || reorder_site >= end || !meta_reg_copyable(meta_reg) || !game_rva ||
        count_disp <= 0) {
        return 0;
    }
    GrowSnap win[32];
    int wn = 0;
    Flow flow;
    memset(&flow, 0, sizeof(flow));
    uint8_t meta[16];
    memset(meta, 0, sizeof(meta));
    meta[8] = 1;
    int matches = 0;
    int found_imm = 0;
    uint32_t found_tgt = 0;
    int saw_site = 0;
    int live = 0;
    uint32_t at = begin;
    while (at < end) {
        if (at == reorder_site) {
            saw_site = 1;
            live = meta[meta_reg];
            break;
        }
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return 0;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return 0;
        }
        if (insn.op == X64_CALL && insn.rel) {
            int imm = 0;
            if (match_planet_grow(win, wn, game_rva, count_disp, &imm)) {
                uint32_t tgt = rel_target(at, &insn);
                if (matches > 0 && (found_imm != imm || found_tgt != tgt)) {
                    return 0;
                }
                found_imm = imm;
                found_tgt = tgt;
                matches++;
            }
        }
        push_snap(win, &wn, at, &insn, &flow, meta);
        flow_step(&flow, at, &insn);
        step_meta(meta, &insn);
        at += (uint32_t)len;
    }
    if (!saw_site || !live || matches != 1 || found_imm <= 0) {
        return 0;
    }
    if (cached_planet_data(image, begin, reorder_site, found_imm)) {
        return 0;
    }
    *grow = found_tgt;
    *offset = found_imm;
    return 1;
}

static int count_resize_shapes(const Image *image, uint32_t begin, uint32_t end, int entry_reg, uint32_t game_rva,
                               ptrdiff_t count_disp, uint32_t grow, int planet_off) {
    GrowSnap win[32];
    int wn = 0;
    Flow flow;
    memset(&flow, 0, sizeof(flow));
    uint8_t meta[16];
    memset(meta, 0, sizeof(meta));
    if (entry_reg >= 0 && entry_reg < 16) {
        meta[entry_reg] = 1;
    }
    int matches = 0;
    uint32_t at = begin;
    while (at < end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return -1;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return -1;
        }
        if (insn.op == X64_CALL && insn.rel && rel_target(at, &insn) == grow) {
            int imm = 0;
            if (match_planet_grow(win, wn, game_rva, count_disp, &imm) && imm == planet_off) {
                matches++;
            }
        }
        push_snap(win, &wn, at, &insn, &flow, meta);
        flow_step(&flow, at, &insn);
        step_meta(meta, &insn);
        at += (uint32_t)len;
    }
    return matches;
}

static int count_calls_to(const Image *image, uint32_t begin, uint32_t end, uint32_t target) {
    int hits = 0;
    uint32_t at = begin;
    while (at < end) {
        const uint8_t *p = rva_ptr(image, at, 1);
        if (!p) {
            return -1;
        }
        uint32_t room = end - at;
        if (room > 15) {
            room = 15;
        }
        X64Insn insn;
        int len = x64_decode(p, (int)room, &insn);
        if (len <= 0) {
            return -1;
        }
        if (insn.op == X64_CALL && insn.rel && rel_target(at, &insn) == target) {
            hits++;
        }
        at += (uint32_t)len;
    }
    return hits;
}

int startmap_bind(const char *path, uintptr_t base, const char *skip, StartmapBind *out) {
    memset(out, 0, sizeof(*out));
    set_reason("not bound");
    Image image;
    if (!load_image(path, &image)) {
        close_image(&image);
        return 0;
    }
    if (!base) {
        base = (uintptr_t)image.preferred;
    }
    uint32_t init_b = 0, init_e = 0;
    if (!string_func(&image, "Invalid star class, skipping system", skip, &init_b, &init_e)) {
        set_reason("empire init missing");
        close_image(&image);
        return 0;
    }
    uint32_t reorder = 0;
    uint32_t reorder_site = 0;
    int meta = -1;
    if (!find_reorder(&image, init_b, init_e, &reorder, &meta, &reorder_site)) {
        set_reason("reorder shape missing");
        close_image(&image);
        return 0;
    }
    uint32_t reorder_b = 0, reorder_e = 0;
    if (!func_at(&image, reorder, &reorder_b, &reorder_e) || reorder_b != reorder) {
        set_reason("reorder bounds missing");
        close_image(&image);
        return 0;
    }
    int steal = steal_len(&image, reorder_b, reorder_e);
    if (!steal) {
        set_reason("reorder prologue");
        close_image(&image);
        return 0;
    }
    uint32_t game_rva = 0, db_rva = 0;
    if (!find_system_list(&image, init_b, init_e, meta, out, &game_rva, &db_rva)) {
        set_reason("system list missing");
        close_image(&image);
        return 0;
    }
    ptrdiff_t coord_disp = 0, coord_slot = 0;
    if (!find_coord(&image, reorder_b, reorder_e, &coord_disp, &coord_slot)) {
        set_reason("coordinate missing");
        close_image(&image);
        return 0;
    }
    uint32_t human = 0;
    int have_human = find_human(&image, reorder_b, reorder_e, &human);

    uint32_t static_b = 0, static_e = 0;
    int have_static = find_static(&image, skip, &static_b, &static_e);
    int steal_static = have_static ? steal_len(&image, static_b, static_e) : 0;

    ptrdiff_t lanes = 0, stride = 0, other = 0;
    uint32_t add = 0, remove = 0;
    uint32_t add_b = 0, add_e = 0, rem_b = 0, rem_e = 0;
    int have_lanes = 0;
    if (string_func(&image, "Error in add_hyperlane effect at %s, from system is invalid object", skip, &add_b,
                    &add_e) &&
        string_func(&image, "Error in remove_hyperlane effect at %s, from system is invalid object", skip, &rem_b,
                    &rem_e)) {
        AddCtx add_ctx;
        memset(&add_ctx, 0, sizeof(add_ctx));
        RemCtx rem_ctx;
        memset(&rem_ctx, 0, sizeof(rem_ctx));
        if (callee_matches(&image, add_b, add_e, match_add, &add_ctx, &add)) {
            rem_ctx.array_at = add_ctx.array_at;
            if (callee_matches(&image, rem_b, rem_e, match_remove, &rem_ctx, &remove)) {
                lanes = add_ctx.array_at;
                stride = rem_ctx.stride;
                other = rem_ctx.other;
                have_lanes = lanes > 0 && stride > 0;
            }
        }
    }

    out->game_state = based(game_rva, base);
    out->galactic_db = based(db_rva, base);
    out->reorder = based(reorder, base);
    out->static_empires = have_static && steal_static ? based(static_b, base) : NULL;
    out->add_hyperlane = have_lanes ? based(add, base) : NULL;
    out->remove_hyperlane = have_lanes ? based(remove, base) : NULL;
    out->human_count = have_human ? based(human, base) : NULL;
    out->hyperlanes = have_lanes ? lanes : 0;
    out->coord_disp = coord_disp;
    out->coord_slot = coord_slot;
    out->coord_x = 8;
    out->coord_y = 0x10;
    out->lane_stride = have_lanes ? stride : 0;
    out->lane_other = have_lanes ? other : 0;
    out->steal_reorder = steal;
    out->steal_static = have_static ? steal_static : 0;
    out->have_static = out->static_empires != NULL;
    out->have_lanes = have_lanes;
    out->have_humans = have_human;
    find_added_star(&image, base, db_rva, out);
    out->meta_reg = meta;
    uint32_t grow_rva = 0;
    int planet_off = 0;
    ptrdiff_t count_disp = out->system_array + out->array_count;
    int have_grow = find_planet_lists(&image, init_b, init_e, reorder_site, meta, game_rva, count_disp, &grow_rva,
                                      &planet_off);
    out->grow_planet_lists = have_grow ? based(grow_rva, base) : NULL;
    out->planet_lists = have_grow ? planet_off : 0;
    int static_calls = have_static ? count_calls_to(&image, static_b, static_e, reorder) : 0;
    out->static_calls_reorder = static_calls > 0;
    out->static_resizes = 0;
    if (have_static && have_grow) {
        int shapes = count_resize_shapes(&image, static_b, static_e, 2, game_rva, count_disp, grow_rva, planet_off);
        out->static_resizes = shapes == 1;
    }
    find_lane_holes(&image, base, out);
    find_null_slots(&image, base, out);
    set_reason("ok");
    close_image(&image);
    return 1;
}

#ifdef STARTMAP_BINDCHECK
static int expect_ptr(const char *name, void *got, uint64_t want) {
    uint64_t value = (uint64_t)(uintptr_t)got;
    if (value != want) {
        printf("FAIL %s %llx want %llx\n", name, (unsigned long long)value, (unsigned long long)want);
        return 1;
    }
    printf("ok %s %llx\n", name, (unsigned long long)value);
    return 0;
}

static int expect_off(const char *name, ptrdiff_t got, ptrdiff_t want) {
    if (got != want) {
        printf("FAIL %s %llx want %llx\n", name, (unsigned long long)got, (unsigned long long)want);
        return 1;
    }
    printf("ok %s %llx\n", name, (unsigned long long)got);
    return 0;
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1]
                                : "/Volumes/Storage/CrossOverSteamLibrary/steamapps/common/Stellaris/stellaris.exe";
    const char *skip = argc > 2 ? argv[2] : NULL;
    StartmapBind bind;
    int bound = startmap_bind(path, 0, skip, &bind);
    if (skip) {
        if (bound) {
            printf("FAIL still bound when missing %s\n", skip);
            return 1;
        }
        printf("MISS stayed out: %s\n", startmap_bind_reason());
        return 0;
    }
    if (!bound) {
        printf("FAIL %s\n", startmap_bind_reason());
        return 1;
    }
    int bad = 0;
    bad += expect_ptr("game", bind.game_state, 0x143114700);
    bad += expect_ptr("db", bind.galactic_db, 0x143114e30);
    bad += expect_ptr("reorder", bind.reorder, 0x140985e00);
    bad += expect_ptr("static", bind.static_empires, 0x14097ff30);
    bad += expect_ptr("human", bind.human_count, 0x140975c00);
    bad += expect_ptr("add", bind.add_hyperlane, 0x14086d140);
    bad += expect_ptr("remove", bind.remove_hyperlane, 0x14086d2c0);
    bad += expect_off("systems", bind.system_array, 0x588);
    bad += expect_off("hyperlanes", bind.hyperlanes, 0x588);
    bad += expect_off("coord", bind.coord_disp, 0x28);
    bad += expect_off("coord_slot", bind.coord_slot, 8);
    bad += expect_off("coord_x", bind.coord_x, 8);
    bad += expect_off("coord_y", bind.coord_y, 0x10);
    bad += expect_off("lane_stride", bind.lane_stride, 0x20);
    bad += expect_off("lane_other", bind.lane_other, 8);
    bad += expect_off("object_id", bind.object_id, 8);
    bad += expect_off("db_entries", bind.db_entries, 0x18);
    bad += expect_off("db_count", bind.db_count, 0x20);
    bad += expect_off("db_object", bind.db_object, 8);
    bad += expect_off("entry_stride", bind.entry_stride, 16);
    bad += expect_off("array_data", bind.array_data, 8);
    bad += expect_off("array_count", bind.array_count, 0x14);
    bad += expect_ptr("create", bind.create_star, 0x140267ff0);
    bad += expect_ptr("name", bind.name_header, 0x1423447b8);
    bad += expect_ptr("name_tail", bind.name_tail, 0x142344830);
    bad += expect_ptr("array_new", bind.array_new, 0x1420218ac);
    bad += expect_ptr("array_free", bind.array_free, 0x1420218a4);
    bad += expect_off("array_cap", bind.array_cap, 0x10);
    bad += expect_off("star_class", bind.star_class, 0x430);
    bad += expect_off("coord_at", bind.coord_at, 0x408);
    bad += expect_ptr("grow", bind.grow_planet_lists, 0x14098ee00);
    bad += expect_off("planet_lists", bind.planet_lists, 0x18);
    bad += expect_off("meta_reg", bind.meta_reg, 14);
    if (!bind.static_resizes) {
        printf("FAIL static resize missing\n");
        bad++;
    } else {
        printf("ok static_resizes\n");
    }
    bad += expect_off("static_calls_reorder", bind.static_calls_reorder, 0);
    if (bind.hole_count != 3) {
        printf("FAIL hole_count %d\n", bind.hole_count);
        bad++;
    } else {
        printf("ok hole_count 3\n");
        bad += expect_ptr("hole0", bind.hole_site[0], 0x140A539D8);
        bad += expect_ptr("hole1", bind.hole_site[1], 0x140A543BC);
        bad += expect_ptr("hole2", bind.hole_site[2], 0x140A55DD0);
        bad += expect_ptr("hole0_skip", bind.hole_skip[0], 0x140A53A3A);
        bad += expect_ptr("hole1_skip", bind.hole_skip[1], 0x140A5440B);
        bad += expect_ptr("hole2_skip", bind.hole_skip[2], 0x140A55E20);
        bad += expect_ptr("hole0_next", bind.hole_next[0], 0x140A539E1);
        bad += expect_ptr("hole1_next", bind.hole_next[1], 0x140A543C6);
        bad += expect_ptr("hole2_next", bind.hole_next[2], 0x140A55DDA);
        bad += expect_off("hole0_reg", bind.hole_reg[0], 2);
        bad += expect_off("hole1_reg", bind.hole_reg[1], 8);
        bad += expect_off("hole2_reg", bind.hole_reg[2], 8);
        bad += expect_off("hole0_len", bind.hole_len[0], 9);
        bad += expect_off("hole1_len", bind.hole_len[1], 10);
        bad += expect_off("hole2_len", bind.hole_len[2], 10);
    }
    if (bind.slot_count != 1) {
        printf("FAIL slot_count %d\n", bind.slot_count);
        bad++;
    } else {
        printf("ok slot_count 1\n");
        bad += expect_ptr("slot0", bind.slot_site[0], 0x140A53EC2);
        bad += expect_ptr("slot0_skip", bind.slot_skip[0], 0x140A53F97);
        bad += expect_ptr("slot0_next", bind.slot_next[0], 0x140A53ED0);
        bad += expect_ptr("slot0_step", bind.slot_step[0], 0x140A53FA8);
        bad += expect_off("slot0_reg", bind.slot_reg[0], 13);
        bad += expect_off("slot0_len", bind.slot_len[0], 14);
    }
    if (bind.id_mask != 0xffffff || !bind.have_static || !bind.have_lanes || !bind.have_humans || !bind.have_create ||
        bind.steal_reorder < 14 || bind.steal_static < 14) {
        printf("FAIL flags mask %x static %d lanes %d human %d create %d steal %d %d\n", bind.id_mask,
               bind.have_static, bind.have_lanes, bind.have_humans, bind.have_create, bind.steal_reorder,
               bind.steal_static);
        bad++;
    } else {
        printf("ok flags\n");
    }
    if (bad) {
        printf("FAIL %d mismatches\n", bad);
        return 1;
    }
    printf("PASS\n");
    return 0;
}
#endif
