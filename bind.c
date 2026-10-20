// Finds Stellaris functions by exact Mach-O name and field offsets from
// those functions' instructions. One miss and the map does not install.

#include "bind.h"
#include "galaxy.h"

#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <libkern/OSCacheControl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static char g_reason[160] = "not bound";

const char *startmap_bind_reason(void) {
    return g_reason;
}

static void set_reason(const char *text) {
    snprintf(g_reason, sizeof(g_reason), "%s", text ? text : "unknown");
}

static int fail_label(const char *label) {
    snprintf(g_reason, sizeof(g_reason), "missing %s", label);
    return 0;
}

typedef struct {
    uint64_t vm;
    uint32_t name_off;
} Sym;

typedef struct {
    FILE *file;
    uint64_t text_vm;
    uint64_t text_size;
    uint8_t *text;
    Sym *syms;
    int nsyms;
    char *strs;
} Image;

static void image_close(Image *image) {
    if (!image) {
        return;
    }
    free(image->text);
    free(image->syms);
    free(image->strs);
    if (image->file) {
        fclose(image->file);
    }
    memset(image, 0, sizeof(*image));
}

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static int read_at(FILE *file, uint64_t off, void *dst, size_t n) {
    if (fseeko(file, (off_t)off, SEEK_SET) != 0) {
        return 0;
    }
    return fread(dst, 1, n, file) == n;
}

static int load_image(const char *path, Image *image) {
    memset(image, 0, sizeof(*image));
    image->file = fopen(path, "rb");
    if (!image->file) {
        set_reason("game file missing");
        return 0;
    }
    uint8_t ident[8];
    if (!read_at(image->file, 0, ident, sizeof(ident))) {
        set_reason("game file unreadable");
        return 0;
    }
    uint32_t magic = read_be32(ident);
    uint64_t slice = 0;
    if (magic == 0xCAFEBABE || magic == 0xBEBAFECA) {
        uint32_t nfat = read_be32(ident + 4);
        if (nfat == 0 || nfat > 16) {
            set_reason("bad fat header");
            return 0;
        }
        int found = 0;
        for (uint32_t i = 0; i < nfat; i++) {
            uint8_t arch[20];
            if (!read_at(image->file, 8 + (uint64_t)i * 20, arch, sizeof(arch))) {
                set_reason("bad fat header");
                return 0;
            }
            uint32_t cputype = read_be32(arch);
            uint32_t offset = read_be32(arch + 8);
            if (cputype == 0x0100000c) {
                slice = offset;
                found = 1;
                break;
            }
        }
        if (!found) {
            set_reason("no arm64 slice");
            return 0;
        }
    } else if (magic != 0xCFFAEDFE && magic != 0xFEEDFACF) {
        // Little-endian magic reads backwards from the big-endian helper.
        // Accept a thin arm64 by checking the file's own header below.
        slice = 0;
    }

    uint8_t mh[32];
    if (!read_at(image->file, slice, mh, sizeof(mh))) {
        set_reason("bad mach header");
        return 0;
    }
    uint32_t mh_magic = (uint32_t)mh[0] | ((uint32_t)mh[1] << 8) | ((uint32_t)mh[2] << 16) | ((uint32_t)mh[3] << 24);
    if (mh_magic != MH_MAGIC_64) {
        set_reason("not arm64");
        return 0;
    }
    uint32_t ncmds, sizeofcmds;
    memcpy(&ncmds, mh + 16, 4);
    memcpy(&sizeofcmds, mh + 20, 4);
    if (ncmds > 10000 || sizeofcmds > 8 * 1024 * 1024) {
        set_reason("bad load commands");
        return 0;
    }
    uint8_t *cmds = (uint8_t *)malloc(sizeofcmds);
    if (!cmds || !read_at(image->file, slice + 32, cmds, sizeofcmds)) {
        free(cmds);
        set_reason("bad load commands");
        return 0;
    }

    uint32_t symoff = 0, nsyms = 0, stroff = 0, strsize = 0;
    int have_sym = 0;
    int have_text = 0;
    uint64_t text_file = 0;
    uint32_t pos = 0;
    for (uint32_t i = 0; i < ncmds && pos + 8 <= sizeofcmds; i++) {
        uint32_t cmd, cmdsize;
        memcpy(&cmd, cmds + pos, 4);
        memcpy(&cmdsize, cmds + pos + 4, 4);
        if (cmdsize < 8 || pos + cmdsize > sizeofcmds) {
            break;
        }
        if (cmd == LC_SYMTAB && cmdsize >= 24) {
            memcpy(&symoff, cmds + pos + 8, 4);
            memcpy(&nsyms, cmds + pos + 12, 4);
            memcpy(&stroff, cmds + pos + 16, 4);
            memcpy(&strsize, cmds + pos + 20, 4);
            have_sym = 1;
        } else if (cmd == LC_SEGMENT_64 && cmdsize >= 72) {
            char name[17];
            memcpy(name, cmds + pos + 8, 16);
            name[16] = 0;
            uint32_t nsects = 0;
            memcpy(&nsects, cmds + pos + 64, 4);
            if (strcmp(name, "__TEXT") == 0 && nsects < 200) {
                uint32_t sect = pos + 72;
                for (uint32_t s = 0; s < nsects; s++) {
                    if (sect + 80 > pos + cmdsize) {
                        break;
                    }
                    char sectname[17];
                    memcpy(sectname, cmds + sect, 16);
                    sectname[16] = 0;
                    if (strcmp(sectname, "__text") == 0) {
                        uint64_t addr = 0, size = 0;
                        uint32_t offset = 0;
                        memcpy(&addr, cmds + sect + 32, 8);
                        memcpy(&size, cmds + sect + 40, 8);
                        memcpy(&offset, cmds + sect + 48, 4);
                        image->text_vm = addr;
                        image->text_size = size;
                        text_file = slice + offset;
                        have_text = 1;
                    }
                    sect += 80;
                }
            }
        }
        pos += cmdsize;
    }
    free(cmds);
    if (!have_sym || nsyms == 0 || nsyms > 5000000 || strsize > 64 * 1024 * 1024) {
        set_reason("no symbol table");
        return 0;
    }
    if (!have_text || image->text_size < 16 || image->text_size > 128 * 1024 * 1024) {
        set_reason("no text section");
        return 0;
    }
    image->strs = (char *)malloc(strsize + 1);
    image->syms = (Sym *)calloc(nsyms, sizeof(Sym));
    image->text = (uint8_t *)malloc(image->text_size);
    if (!image->strs || !image->syms || !image->text) {
        set_reason("out of memory");
        return 0;
    }
    if (!read_at(image->file, slice + stroff, image->strs, strsize)) {
        set_reason("symbol strings unreadable");
        return 0;
    }
    image->strs[strsize] = 0;
    uint8_t *raw = (uint8_t *)malloc((size_t)nsyms * 16);
    if (!raw || !read_at(image->file, slice + symoff, raw, (size_t)nsyms * 16)) {
        free(raw);
        set_reason("symbol table unreadable");
        return 0;
    }
    int kept = 0;
    for (uint32_t i = 0; i < nsyms; i++) {
        uint32_t n_strx;
        uint8_t n_type;
        uint64_t n_value;
        memcpy(&n_strx, raw + (size_t)i * 16, 4);
        n_type = raw[(size_t)i * 16 + 4];
        memcpy(&n_value, raw + (size_t)i * 16 + 8, 8);
        if ((n_type & N_STAB) == N_STAB) {
            continue;
        }
        if ((n_type & N_TYPE) != N_SECT || n_value == 0 || n_strx >= strsize) {
            continue;
        }
        image->syms[kept].vm = n_value;
        image->syms[kept].name_off = n_strx;
        kept++;
    }
    free(raw);
    image->nsyms = kept;
    if (!read_at(image->file, text_file, image->text, image->text_size)) {
        set_reason("text unreadable");
        return 0;
    }
    return 1;
}

static int sym_less(const void *va, const void *vb) {
    const Sym *a = (const Sym *)va;
    const Sym *b = (const Sym *)vb;
    if (a->vm < b->vm) {
        return -1;
    }
    if (a->vm > b->vm) {
        return 1;
    }
    return 0;
}

static int lookup_one(Image *image, const char *name, const char *label, const char *skip, uint64_t *vm) {
    if (skip && strstr(name, skip)) {
        return fail_label(label);
    }
    int hits = 0;
    uint64_t found = 0;
    for (int i = 0; i < image->nsyms; i++) {
        if (strcmp(image->strs + image->syms[i].name_off, name) == 0) {
            hits++;
            found = image->syms[i].vm;
        }
    }
    if (hits != 1) {
        return fail_label(label);
    }
    *vm = found;
    return 1;
}

static int insn_at(const Image *image, uint64_t pc, uint32_t *out) {
    if (pc < image->text_vm || pc + 4 > image->text_vm + image->text_size) {
        return 0;
    }
    memcpy(out, image->text + (pc - image->text_vm), 4);
    return 1;
}

static const char *symbol_name_at(const Image *image, uint64_t vm) {
    int lo = 0;
    int hi = image->nsyms;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (image->syms[mid].vm <= vm) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) {
        return NULL;
    }
    const Sym *sym = &image->syms[lo - 1];
    if (sym->vm != vm) {
        return NULL;
    }
    return image->strs + sym->name_off;
}

static uint64_t function_end(const Image *image, uint64_t vm) {
    int lo = 0;
    int hi = image->nsyms;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (image->syms[mid].vm <= vm) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    while (lo < image->nsyms && image->syms[lo].vm <= vm) {
        lo++;
    }
    if (lo < image->nsyms) {
        return image->syms[lo].vm;
    }
    return vm + 16;
}

static int load_func(const Image *image, uint64_t vm, uint32_t **out, int *count, uint64_t *end_out) {
    uint64_t end = function_end(image, vm);
    if (end <= vm) {
        return 0;
    }
    uint64_t size = end - vm;
    if (size > 0x10000) {
        size = 0x10000;
        end = vm + size;
    }
    if ((size % 4) != 0 || vm < image->text_vm || end > image->text_vm + image->text_size) {
        return 0;
    }
    int n = (int)(size / 4);
    uint32_t *words = (uint32_t *)malloc((size_t)n * 4);
    if (!words) {
        return 0;
    }
    memcpy(words, image->text + (vm - image->text_vm), size);
    *out = words;
    *count = n;
    if (end_out) {
        *end_out = end;
    }
    return 1;
}

static int decode_add_imm(uint32_t w, int *rd, int *rn, int *imm) {
    if ((w & 0xFF800000) != 0x91000000) {
        return 0;
    }
    int shift = (w >> 22) & 3;
    if (shift > 1) {
        return 0;
    }
    int value = (int)((w >> 10) & 0xFFF);
    if (shift == 1) {
        value <<= 12;
    }
    *rd = (int)(w & 31);
    *rn = (int)((w >> 5) & 31);
    *imm = value;
    return 1;
}

static int is_ldr_w(uint32_t w, int *rt, int *rn, int *imm) {
    if ((w & 0xFFC00000) != 0xB9400000) {
        return 0;
    }
    *rt = (int)(w & 31);
    *rn = (int)((w >> 5) & 31);
    *imm = (int)(((w >> 10) & 0xFFF) << 2);
    return 1;
}

static int is_ldr_x(uint32_t w, int *rt, int *rn, int *imm) {
    if ((w & 0xFFC00000) != 0xF9400000) {
        return 0;
    }
    *rt = (int)(w & 31);
    *rn = (int)((w >> 5) & 31);
    *imm = (int)(((w >> 10) & 0xFFF) << 3);
    return 1;
}

static int is_str_x(uint32_t w, int *rt, int *rn, int *imm) {
    if ((w & 0xFFC00000) != 0xF9000000) {
        return 0;
    }
    *rt = (int)(w & 31);
    *rn = (int)((w >> 5) & 31);
    *imm = (int)(((w >> 10) & 0xFFF) << 3);
    return 1;
}

static int is_mov_reg(uint32_t w, int *rd, int *rm) {
    if ((w & 0xFFE0FFE0) != 0xAA0003E0) {
        return 0;
    }
    *rd = (int)(w & 31);
    *rm = (int)((w >> 16) & 31);
    return 1;
}

static int is_movz_w(uint32_t w, int *rd, int *imm) {
    if ((w & 0xFF800000) != 0x52800000 || ((w >> 21) & 3) != 0) {
        return 0;
    }
    *rd = (int)(w & 31);
    *imm = (int)((w >> 5) & 0xFFFF);
    return 1;
}

static int is_ret(uint32_t w) {
    return w == 0xD65F03C0;
}

static int insn_pcrel(uint32_t w) {
    if ((w >> 26) == 0x05 || (w >> 26) == 0x25) {
        return 1;
    }
    if ((w & 0xFF000010) == 0x54000000) {
        return 1;
    }
    if ((w & 0x7E000000) == 0x34000000) {
        return 1;
    }
    if ((w & 0x7E000000) == 0x36000000) {
        return 1;
    }
    if ((w & 0x9F000000) == 0x10000000 || (w & 0x9F000000) == 0x90000000) {
        return 1;
    }
    if ((w & 0x3B000000) == 0x18000000) {
        return 1;
    }
    return 0;
}

static int prologue_safe(const uint32_t *words) {
    for (int i = 0; i < 4; i++) {
        if (insn_pcrel(words[i])) {
            return 0;
        }
    }
    return 1;
}

static uint64_t decode_bitmask(int n, int immr, int imms) {
    uint32_t combined = ((uint32_t)(n & 1) << 6) | ((~imms) & 0x3f);
    int length = 0;
    for (int bit = 6; bit >= 0; bit--) {
        if (combined & (1u << bit)) {
            length = bit;
            break;
        }
    }
    if (length < 1) {
        return 0;
    }
    int size = 1 << length;
    int levels = size - 1;
    int s = imms & levels;
    int r = immr & levels;
    uint64_t welem = (1ULL << (s + 1)) - 1;
    if (r) {
        welem = ((welem >> r) | (welem << (size - r))) & ((1ULL << size) - 1);
    }
    uint64_t mask = 0;
    for (int i = 0; i < 64 / size; i++) {
        mask |= welem << (i * size);
    }
    return mask;
}

static int is_and_mask(uint32_t w, uint64_t want, int *rd, int *rn) {
    if ((w & 0xFF800000) != 0x92000000) {
        return 0;
    }
    int n = (int)((w >> 22) & 1);
    int immr = (int)((w >> 16) & 0x3f);
    int imms = (int)((w >> 10) & 0x3f);
    if (decode_bitmask(n, immr, imms) != want) {
        return 0;
    }
    *rd = (int)(w & 31);
    *rn = (int)((w >> 5) & 31);
    return 1;
}

static int is_add_lsl(uint32_t w, int *rd, int *rn, int *rm, int *shift) {
    if ((w & 0xFF200000) != 0x8B000000) {
        return 0;
    }
    if (((w >> 22) & 3) != 0) {
        return 0;
    }
    *shift = (int)((w >> 10) & 0x3f);
    *rm = (int)((w >> 16) & 31);
    *rn = (int)((w >> 5) & 31);
    *rd = (int)(w & 31);
    return 1;
}

static int is_store(uint32_t w) {
    if ((w & 0xFFC00000) == 0xF9000000 || (w & 0xFFC00000) == 0xB9000000) {
        return 1;
    }
    if ((w & 0xFFC00000) == 0xA9000000 || (w & 0xFFC00000) == 0xA9800000 || (w & 0xFFC00000) == 0xA8800000) {
        return 1;
    }
    if ((w & 0xFFE00C00) == 0xF8000000 || (w & 0xFFE00C00) == 0xF8000400 || (w & 0xFFE00C00) == 0xF8000C00) {
        return 1;
    }
    return 0;
}

static int writes_reg(uint32_t w, int reg) {
    if (is_store(w) || is_ret(w)) {
        return 0;
    }
    if ((w >> 26) == 0x05) {
        return 0;
    }
    if ((w >> 26) == 0x25) {
        return reg == 30;
    }
    if ((w & 0xFF000010) == 0x54000000 || (w & 0x7E000000) == 0x36000000) {
        return 0;
    }
    if ((int)(w & 31) == reg) {
        return 1;
    }
    if ((w & 0xFFC00000) == 0xA9400000 && (int)((w >> 10) & 31) == reg) {
        return 1;
    }
    return 0;
}

static int find_cpdx_array(const uint32_t *words, int count, int *offset, int *base_reg) {
    int found = -1;
    int hits = 0;
    int base = -1;
    for (int i = 0; i < count; i++) {
        int rd, rn, imm;
        if (!decode_add_imm(words[i], &rd, &rn, &imm)) {
            continue;
        }
        if (rn == 31 || imm < 0x40 || imm > 0x2000 || (imm & 7) != 0) {
            continue;
        }
        int saw_count = 0;
        int saw_data = 0;
        for (int j = 0; j < count; j++) {
            int rt, br, off;
            if (is_ldr_w(words[j], &rt, &br, &off) && br == rn && off == imm + 0x14) {
                saw_count = 1;
            }
            if (is_ldr_x(words[j], &rt, &br, &off) && br == rn && off == imm + 8) {
                saw_data = 1;
            }
        }
        if (saw_count && saw_data) {
            hits++;
            found = imm;
            base = rn;
        }
    }
    if (hits != 1) {
        return 0;
    }
    *offset = found;
    if (base_reg) {
        *base_reg = base;
    }
    return 1;
}

static int find_neighbor(const uint32_t *words, int count, int *offset) {
    int hits = 0;
    int found = -1;
    for (int i = 0; i < count; i++) {
        int imm = -1;
        int array_reg = -1;
        int rd, rn, add_imm;
        if (decode_add_imm(words[i], &rd, &rn, &add_imm) && rn == 0 && add_imm >= 0x40 && add_imm <= 0x2000 &&
            (add_imm & 7) == 0) {
            imm = add_imm;
            array_reg = rd;
        }
        int mrd, mimm;
        if (imm < 0 && is_movz_w(words[i], &mrd, &mimm) && mimm >= 0x40 && mimm <= 0x2000 && (mimm & 7) == 0) {
            for (int j = i + 1; j < count && j < i + 4; j++) {
                uint32_t add = words[j];
                if ((add & 0xFFC00000) == 0x8B000000 && ((add >> 10) & 0x3f) == 0 && ((add >> 16) & 31) == (uint32_t)mrd &&
                    ((add >> 5) & 31) == 0) {
                    imm = mimm;
                    array_reg = (int)(add & 31);
                    break;
                }
            }
        }
        if (imm < 0) {
            continue;
        }
        int saw = 0;
        for (int j = 0; j < count; j++) {
            int rt, br, off;
            if (is_ldr_w(words[j], &rt, &br, &off) &&
                ((br == 0 && off == imm + 0x14) || (br == array_reg && off == 0x14))) {
                saw = 1;
            }
        }
        if (!saw) {
            continue;
        }
        if (found != imm) {
            hits++;
            found = imm;
        }
    }
    if (hits != 1) {
        return 0;
    }
    *offset = found;
    return 1;
}

static int find_lane(const uint32_t *words, int count, int hyper, int *stride, int *other) {
    int hits = 0;
    int got_stride = 0;
    int got_other = 0;
    for (int i = 0; i < count; i++) {
        int rt, rn, imm;
        if (!is_ldr_x(words[i], &rt, &rn, &imm) || imm != hyper + 8 || rt == 31) {
            continue;
        }
        int saw_other = 0;
        int saw_stride = 0;
        int other_off = 0;
        int stride_off = 0;
        int reg = rt;
        for (int j = i + 1; j < count && j < i + 16; j++) {
            if (writes_reg(words[j], reg) && j > i) {
                int rd, rm;
                int ard, arn, aimm;
                int lrt, lrn, loff;
                int consumed = 0;
                if (is_ldr_w(words[j], &lrt, &lrn, &loff) && lrn == reg && loff >= 0 && loff < 0x20) {
                    saw_other = 1;
                    other_off = loff;
                    consumed = 1;
                }
                if (decode_add_imm(words[j], &ard, &arn, &aimm) && ard == reg && arn == reg && aimm >= 0x10 &&
                    aimm <= 0x80 && (aimm & 7) == 0) {
                    saw_stride = 1;
                    stride_off = aimm;
                    consumed = 1;
                }
                if (!consumed && !(is_mov_reg(words[j], &rd, &rm) && rm == reg)) {
                    break;
                }
            } else {
                int lrt, lrn, loff;
                int ard, arn, aimm;
                if (is_ldr_w(words[j], &lrt, &lrn, &loff) && lrn == reg && loff >= 0 && loff < 0x20) {
                    saw_other = 1;
                    other_off = loff;
                }
                if (decode_add_imm(words[j], &ard, &arn, &aimm) && ard == reg && arn == reg && aimm >= 0x10 &&
                    aimm <= 0x80 && (aimm & 7) == 0) {
                    saw_stride = 1;
                    stride_off = aimm;
                }
            }
        }
        if (saw_other && saw_stride) {
            hits++;
            got_stride = stride_off;
            got_other = other_off;
        }
    }
    if (hits != 1) {
        return 0;
    }
    *stride = got_stride;
    *other = got_other;
    return 1;
}

static int find_object_id(const uint32_t *words, int count, int base, int *offset) {
    int seen[8];
    int nseen = 0;
    for (int i = 0; i < count; i++) {
        int rt, rn, imm;
        if (!is_ldr_w(words[i], &rt, &rn, &imm) || rn != base || imm < 0 || imm >= 0x40) {
            continue;
        }
        int known = 0;
        for (int s = 0; s < nseen; s++) {
            if (seen[s] == imm) {
                known = 1;
            }
        }
        if (!known && nseen < 8) {
            seen[nseen++] = imm;
        }
    }
    if (nseen != 1) {
        return 0;
    }
    *offset = seen[0];
    return 1;
}

static int find_coordinate(const uint32_t *words, int count, int *offset) {
    if (count < 2) {
        return 0;
    }
    int rd, rn, imm;
    if (!decode_add_imm(words[0], &rd, &rn, &imm) || rd != 0 || rn != 0 || imm < 0x40 || (imm & 7) != 0) {
        return 0;
    }
    if (!is_ret(words[1])) {
        return 0;
    }
    *offset = imm;
    return 1;
}

static int find_star_class(const uint32_t *words, int count, int *offset) {
    if (count < 1) {
        return 0;
    }
    int rt, rn, imm;
    if (!is_str_x(words[0], &rt, &rn, &imm) || rn != 0 || imm < 0x40) {
        return 0;
    }
    *offset = imm;
    return 1;
}

static int find_human(const uint32_t *words, int count, int *data, int *ncount, int *stride) {
    int data_hits = 0;
    int count_hits = 0;
    int stride_hits = 0;
    int data_off = 0;
    int count_off = 0;
    int stride_off = 0;
    for (int i = 0; i < count; i++) {
        int rt, rn, imm;
        if (is_ldr_w(words[i], &rt, &rn, &imm) && rn == 0 && imm < 0x100) {
            count_hits++;
            count_off = imm;
        }
        if (is_ldr_x(words[i], &rt, &rn, &imm) && rn == 0 && imm < 0x100) {
            data_hits++;
            data_off = imm;
        }
        int rd, arn, aimm;
        if (decode_add_imm(words[i], &rd, &arn, &aimm) && rd == arn && rd != 31 && aimm >= 0x20 && (aimm & 7) == 0) {
            stride_hits++;
            stride_off = aimm;
        }
    }
    if (data_hits != 1 || count_hits != 1 || stride_hits != 1) {
        return 0;
    }
    *data = data_off;
    *ncount = count_off;
    *stride = stride_off;
    return 1;
}

static int find_coord_fields(const uint32_t *words, int count, int *x_off, int *y_off) {
    int xreg = -1;
    int yreg = -1;
    int got_x = 0;
    int got_y = 0;
    for (int i = 0; i < count; i++) {
        int rt, rn, imm;
        if (is_ldr_x(words[i], &rt, &rn, &imm) && imm == 0 && rn == 1 && xreg < 0) {
            xreg = rt;
        }
        if (is_ldr_x(words[i], &rt, &rn, &imm) && imm == 0 && rn == 2 && yreg < 0) {
            yreg = rt;
        }
        if (is_str_x(words[i], &rt, &rn, &imm) && rn == 0 && xreg >= 0 && rt == xreg && !got_x && imm < 0x40) {
            *x_off = imm;
            got_x = 1;
        }
        if (is_str_x(words[i], &rt, &rn, &imm) && rn == 0 && yreg >= 0 && rt == yreg && !got_y && imm < 0x40) {
            *y_off = imm;
            got_y = 1;
        }
    }
    return got_x && got_y && *x_off != *y_off;
}

static int find_db_template(const uint32_t *words, int count, StartmapBind *out) {
    for (int i = 0; i < count; i++) {
        int idx_rd, idx_rn;
        if (!is_and_mask(words[i], 0xffffff, &idx_rd, &idx_rn)) {
            continue;
        }
        for (int c = 0; c < count; c++) {
            int crt, crn, coff;
            if (!is_ldr_w(words[c], &crt, &crn, &coff) || coff <= 0 || coff >= 0x80) {
                continue;
            }
            for (int e = c + 1; e < count && e < c + 6; e++) {
                int ert, ern, eoff;
                if (!is_ldr_x(words[e], &ert, &ern, &eoff) || ern != crn || eoff <= 0 || eoff >= 0x80 || eoff == coff) {
                    continue;
                }
                for (int a = e + 1; a < count && a < e + 4; a++) {
                    int ard, arn, arm, shift;
                    if (!is_add_lsl(words[a], &ard, &arn, &arm, &shift) || arn != ert || arm != idx_rd || shift < 1 ||
                        shift > 5) {
                        continue;
                    }
                    for (int o = a + 1; o < count && o < a + 3; o++) {
                        int ort, orn, ooff;
                        if (!is_ldr_x(words[o], &ort, &orn, &ooff) || orn != ard || ooff < 0 || ooff >= 0x20) {
                            continue;
                        }
                        out->db_count = coff;
                        out->db_entries = eoff;
                        out->db_object = ooff;
                        out->entry_stride = (ptrdiff_t)(1 << shift);
                        out->id_mask = 0xffffff;
                        return 1;
                    }
                }
            }
        }
    }
    return 0;
}

static int bl_target(uint64_t pc, uint32_t w, uint64_t *target) {
    if ((w >> 26) != 0x25) {
        return 0;
    }
    int32_t imm = (int32_t)(w << 6) >> 6;
    *target = pc + ((int64_t)imm << 2);
    return 1;
}

static int find_calls(const Image *image, uint64_t dest, uint64_t *first, int *nhits) {
    int hits = 0;
    uint64_t found = 0;
    uint64_t pc = image->text_vm;
    uint64_t end = image->text_vm + image->text_size;
    while (pc + 4 <= end) {
        uint32_t w;
        if (!insn_at(image, pc, &w)) {
            break;
        }
        uint64_t target = 0;
        if (bl_target(pc, w, &target) && target == dest) {
            if (hits == 0) {
                found = pc;
            }
            hits++;
        }
        pc += 4;
    }
    *nhits = hits;
    *first = found;
    return hits == 1;
}

static int lookup_soft(const Image *image, const char *name, uint64_t *vm) {
    int hits = 0;
    uint64_t found = 0;
    for (int i = 0; i < image->nsyms; i++) {
        if (strcmp(image->strs + image->syms[i].name_off, name) == 0) {
            hits++;
            found = image->syms[i].vm;
        }
    }
    if (hits != 1) {
        return 0;
    }
    *vm = found;
    return 1;
}

// InitEmpireSystems sizes the per-star planet lists to the system count
// before it calls reorder. One add feeds that resize. Two shapes, or a
// shape that is not the metadata register, leaves the grow unset.
static int find_planet_lists(const Image *image, uint64_t init_vm, uint64_t reorder_vm, uint64_t grow_vm,
                             int system_count_off, int *offset) {
    uint64_t call = 0;
    int hits = 0;
    if (!find_calls(image, reorder_vm, &call, &hits)) {
        return 0;
    }
    uint32_t *words = NULL;
    int count = 0;
    if (!load_func(image, init_vm, &words, &count, NULL)) {
        return 0;
    }
    int call_index = (int)((call - init_vm) / 4);
    if (call_index < 1 || call_index >= count) {
        free(words);
        return 0;
    }
    int mov_at = -1;
    for (int i = 0; i < call_index; i++) {
        int rd, rm;
        if (is_mov_reg(words[i], &rd, &rm) && rd == 22 && rm == 2) {
            if (mov_at >= 0) {
                free(words);
                return 0;
            }
            mov_at = i;
        }
    }
    if (mov_at < 0) {
        free(words);
        return 0;
    }
    int found = -1;
    int matches = 0;
    for (int i = 0; i < call_index; i++) {
        uint64_t target = 0;
        if (!bl_target(init_vm + (uint64_t)i * 4, words[i], &target) || target != grow_vm) {
            continue;
        }
        int add_at = -1;
        int imm = 0;
        int base = -1;
        for (int j = i - 1; j >= 0 && i - j <= 16; j--) {
            int rd, rn, add_imm;
            if (decode_add_imm(words[j], &rd, &rn, &add_imm) && rd == 0) {
                add_at = j;
                imm = add_imm;
                base = rn;
                break;
            }
            if (writes_reg(words[j], 0)) {
                break;
            }
        }
        int count_at = -1;
        if (add_at >= 0) {
            for (int k = add_at + 1; k < i; k++) {
                int rt, rn, off;
                if (is_ldr_w(words[k], &rt, &rn, &off) && rt == 1 && off == system_count_off) {
                    count_at = k;
                } else if (writes_reg(words[k], 1)) {
                    count_at = -1;
                }
            }
        }
        int live = 0;
        if (add_at >= 0 && base == 2) {
            live = 1;
            for (int k = 0; k < add_at; k++) {
                if (writes_reg(words[k], 2)) {
                    live = 0;
                    break;
                }
            }
        } else if (add_at > mov_at && base == 22) {
            live = 1;
            for (int k = mov_at + 1; k < add_at; k++) {
                if (writes_reg(words[k], 22)) {
                    live = 0;
                    break;
                }
            }
        }
        if (add_at < 0 || count_at < 0 || !live || imm <= 0 || imm >= 0x200 || (imm & 7) != 0) {
            free(words);
            return 0;
        }
        if (matches > 0 && found != imm) {
            free(words);
            return 0;
        }
        found = imm;
        matches++;
    }
    free(words);
    if (matches != 1) {
        return 0;
    }
    *offset = found;
    return 1;
}

static int check_meta_register(const Image *image, uint64_t reorder_vm, uint64_t init_vm) {
    uint64_t call = 0;
    int hits = 0;
    if (!find_calls(image, reorder_vm, &call, &hits)) {
        set_reason(hits == 0 ? "reorder has no caller" : "reorder has many callers");
        return 0;
    }
    const char *owner = NULL;
    int lo = 0;
    int hi = image->nsyms;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (image->syms[mid].vm <= call) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo > 0) {
        owner = image->strs + image->syms[lo - 1].name_off;
    }
    if (!owner || image->syms[lo - 1].vm != init_vm) {
        set_reason("reorder caller moved");
        return 0;
    }
    uint32_t *words = NULL;
    int count = 0;
    if (!load_func(image, init_vm, &words, &count, NULL)) {
        set_reason("reorder caller unreadable");
        return 0;
    }
    int call_index = (int)((call - init_vm) / 4);
    if (call_index < 0 || call_index >= count) {
        free(words);
        set_reason("reorder call outside caller");
        return 0;
    }
    int mov_at = -1;
    for (int i = 0; i < call_index; i++) {
        int rd, rm;
        if (is_mov_reg(words[i], &rd, &rm) && rd == 22 && rm == 2) {
            if (mov_at >= 0) {
                free(words);
                set_reason("metadata register unclear");
                return 0;
            }
            mov_at = i;
        }
    }
    if (mov_at < 0) {
        free(words);
        set_reason("metadata register missing");
        return 0;
    }
    for (int i = mov_at + 1; i < call_index; i++) {
        if (writes_reg(words[i], 22)) {
            free(words);
            set_reason("metadata register overwritten");
            return 0;
        }
    }
    int saw_data = 0;
    int saw_count = 0;
    int from = call_index > 8 ? call_index - 8 : 0;
    for (int i = from; i < call_index; i++) {
        int rt, rn, imm;
        if (is_ldr_x(words[i], &rt, &rn, &imm) && rn == 22 && imm == 8) {
            saw_data = 1;
        }
        if (is_ldr_w(words[i], &rt, &rn, &imm) && rn == 22 && imm == 0x14) {
            saw_count = 1;
        }
    }
    free(words);
    if (!saw_data || !saw_count) {
        set_reason("home list layout missing");
        return 0;
    }
    return 1;
}

static int check_fallen_pin(const Image *image, uint64_t suitable_vm, uint64_t fallen_vm) {
    uint64_t call = 0;
    int hits = 0;
    if (!find_calls(image, suitable_vm, &call, &hits)) {
        return 0;
    }
    uint64_t end = 0;
    uint32_t *words = NULL;
    int count = 0;
    if (!load_func(image, fallen_vm, &words, &count, &end)) {
        return 0;
    }
    if (call < fallen_vm || call >= end) {
        free(words);
        return 0;
    }
    int index = (int)((call - fallen_vm) / 4);
    if (index + 1 >= count) {
        free(words);
        return 0;
    }
    int rd, rm;
    if (!is_mov_reg(words[index + 1], &rd, &rm) || rd != 28 || rm != 0) {
        free(words);
        return 0;
    }
    int saw_cmn = 0;
    int saw_branch = 0;
    for (int i = index + 1; i < count && i < index + 5; i++) {
        uint32_t w = words[i];
        if ((w & 0xFF800000) == 0x31000000 && ((w >> 10) & 0xFFF) == 1 && ((w >> 5) & 31) == 0 && (w & 31) == 31) {
            saw_cmn = 1;
        }
        if ((w & 0xFF000010) == 0x54000000) {
            saw_branch = 1;
        }
    }
    if (!saw_cmn || !saw_branch) {
        free(words);
        return 0;
    }
    int pinned = 0;
    for (int i = index; i < count; i++) {
        if (!is_mov_reg(words[i], &rd, &rm) || rd != 0 || rm != 28) {
            continue;
        }
        for (int j = i + 1; j < count && j < i + 6; j++) {
            uint64_t target = 0;
            if (!bl_target(fallen_vm + (uint64_t)j * 4, words[j], &target)) {
                continue;
            }
            const char *name = symbol_name_at(image, target);
            static const char whole_tree[] = "__ZL19InitializeWholeTree";
            if (name && strncmp(name, whole_tree, sizeof(whole_tree) - 1) == 0) {
                pinned = 1;
            }
        }
    }
    free(words);
    return pinned;
}

static void *slide_ptr(uint64_t vm, uintptr_t slide) {
    return (void *)(uintptr_t)(vm + slide);
}

int startmap_bind_file(const char *path, uintptr_t slide, const char *skip, StartmapBind *out) {
    memset(out, 0, sizeof(*out));
    set_reason("not bound");
    if (!path) {
        set_reason("game path missing");
        return 0;
    }
    Image image;
    if (!load_image(path, &image)) {
        image_close(&image);
        return 0;
    }
    qsort(image.syms, (size_t)image.nsyms, sizeof(Sym), sym_less);

    uint64_t game = 0, db = 0, reorder = 0, static_empires = 0, fallen = 0, suitable = 0, frame = 0;
    uint64_t add_lane = 0, remove_lane = 0, owner = 0, is_fallen = 0, create = 0, set_coord = 0;
    uint64_t name_ctor = 0, name_dtor = 0, insert = 0, human = 0, map = 0, coordinate = 0;
    uint64_t star_class = 0, access = 0, neighbor = 0, init = 0;
    struct {
        const char *name;
        const char *label;
        uint64_t *vm;
    } needed[] = {
        {"_g_CurrentGameState", "game state", &game},
        {"__ZN7TPdxRefI15CGalacticObjectE10_pDatabaseE", "galactic database", &db},
        {"__ZL22ReorderPlayerLocations22EGalaxyPlayerLocationsPiiR12CCrudeRandomRK9CPdxArrayIP22CGalacticObjectClusteriE",
         "reorder", &reorder},
        {"__ZL38InitializeEmpireSystemsForStaticGalaxyR12CCrudeRandomR25SGalaxyGenerationMetaDataR21SGalaxyPartitionsData",
         "static empires", &static_empires},
        {"__ZL21GenerateFallenEmpiresR27SGalaxyGenerationParametersR12CCrudeRandomR25SGalaxyGenerationMetaDataR21SGalaxyPartitionsDataii",
         "fallen empires", &fallen},
        {"__ZL30FindSuitableFallenEmpireSystemR27SGalaxyGenerationParametersR12CCrudeRandomR25SGalaxyGenerationMetaData",
         "fallen search", &suitable},
        {"__ZN12CApplication14UpdateOneFrameEb", "frame", &frame},
        {"__ZN15CGalacticObject12AddHyperlaneEPKS_", "add lane", &add_lane},
        {"__ZN15CGalacticObject15RemoveHyperlaneERK7TPdxRefIS_E", "remove lane", &remove_lane},
        {"__ZNK15CGalacticObject8GetOwnerEv", "owner", &owner},
        {"__ZNK8CCountry14IsFallenEmpireEv", "fallen test", &is_fallen},
        {"__ZN10CGameState13CreateNewStarERK15CPersistentNamePK10CStarClass", "create star", &create},
        {"__ZN20CCelestialCoordinate24SetGalaxySpaceCoordinateERK11CFixedPointS2_b", "set coordinate", &set_coord},
        {"__ZN15CPersistentNameC1EPKcb", "name", &name_ctor},
        {"__ZN15CPersistentNameD1Ev", "name cleanup", &name_dtor},
        {"__ZN9CPdxArrayI7TPdxRefI15CGalacticObjectEiE15InsertAtEmplaceIJRKS2_EEERS2_iDpOT_", "insert star", &insert},
        {"__ZNK6CHuman20ShouldBeCountryOwnerEv", "human", &human},
        {"__ZN10CGameState19GenerateGalacticMapEv", "galaxy map", &map},
        {"__ZNK15CGalacticObject13GetCoordinateEv", "coordinate", &coordinate},
        {"__ZN15CGalacticObject12SetStarClassEPK10CStarClass", "star class", &star_class},
        {"__ZN10CGameState11AccessHumanEi", "human list", &access},
        {"__ZN15CGalacticObject11AddNeighborE7TPdxRefIS_E", "neighbor", &neighbor},
        {"__ZL17InitEmpireSystemsRK27SGalaxyGenerationParametersR12CCrudeRandomR25SGalaxyGenerationMetaDataR21SGalaxyPartitionsData",
         "empire init", &init},
    };
    for (size_t i = 0; i < sizeof(needed) / sizeof(needed[0]); i++) {
        if (!lookup_one(&image, needed[i].name, needed[i].label, skip, needed[i].vm)) {
            image_close(&image);
            return 0;
        }
    }

    uint32_t *add_words = NULL, *map_words = NULL, *coord_words = NULL, *class_words = NULL;
    uint32_t *human_words = NULL, *set_words = NULL, *owner_words = NULL, *near_words = NULL;
    int add_n = 0, map_n = 0, coord_n = 0, class_n = 0, human_n = 0, set_n = 0, owner_n = 0, near_n = 0;
    int ok = load_func(&image, add_lane, &add_words, &add_n, NULL) &&
             load_func(&image, map, &map_words, &map_n, NULL) &&
             load_func(&image, coordinate, &coord_words, &coord_n, NULL) &&
             load_func(&image, star_class, &class_words, &class_n, NULL) &&
             load_func(&image, access, &human_words, &human_n, NULL) &&
             load_func(&image, set_coord, &set_words, &set_n, NULL) &&
             load_func(&image, owner, &owner_words, &owner_n, NULL) &&
             load_func(&image, neighbor, &near_words, &near_n, NULL);
    if (!ok) {
        set_reason("function unreadable");
    }

    int hyper = 0, base = 0, systems = 0, coord = 0, klass = 0;
    int hdata = 0, hcount = 0, hstride = 0, cx = 0, cy = 0, lane_stride = 0, lane_other = 0, obj_id = 0;
    int neighbors = 0;
    if (ok && !find_cpdx_array(add_words, add_n, &hyper, &base)) {
        set_reason("hyperlane layout");
        ok = 0;
    }
    if (ok && !find_cpdx_array(map_words, map_n, &systems, NULL)) {
        set_reason("system list layout");
        ok = 0;
    }
    if (ok && !find_lane(add_words, add_n, hyper, &lane_stride, &lane_other)) {
        set_reason("lane element layout");
        ok = 0;
    }
    if (ok && !find_object_id(add_words, add_n, base, &obj_id)) {
        set_reason("star id layout");
        ok = 0;
    }
    if (ok && !find_coordinate(coord_words, coord_n, &coord)) {
        set_reason("coordinate layout");
        ok = 0;
    }
    if (ok && !find_star_class(class_words, class_n, &klass)) {
        set_reason("star class layout");
        ok = 0;
    }
    if (ok && !find_human(human_words, human_n, &hdata, &hcount, &hstride)) {
        set_reason("human list layout");
        ok = 0;
    }
    if (ok && !find_coord_fields(set_words, set_n, &cx, &cy)) {
        set_reason("coordinate fields");
        ok = 0;
    }
    if (ok && !find_db_template(owner_words, owner_n, out)) {
        set_reason("database layout");
        ok = 0;
    }
    if (ok && !check_meta_register(&image, reorder, init)) {
        ok = 0;
    }
    int have_neighbors = 0;
    if (ok && find_neighbor(near_words, near_n, &neighbors)) {
        have_neighbors = 1;
    }
    int have_pin = 0;
    if (ok && check_fallen_pin(&image, suitable, fallen)) {
        have_pin = 1;
    }
    uint64_t grow = 0;
    int planet_off = 0;
    int have_grow = 0;
    if (ok && lookup_soft(&image, "__ZN9CPdxArrayIS_IP7CPlanetiEiE17SetSizeAndEmplaceIJEEEviDpRKT_", &grow) &&
        find_planet_lists(&image, init, reorder, grow, systems + 0x14, &planet_off)) {
        have_grow = 1;
    }

    uint64_t sites[] = {reorder, static_empires, fallen, suitable, frame};
    const char *site_names[] = {"reorder", "static empires", "fallen empires", "fallen search", "frame"};
    for (int i = 0; ok && i < 5; i++) {
        uint32_t words[4];
        for (int b = 0; b < 4; b++) {
            if (!insn_at(&image, sites[i] + (uint64_t)b * 4, &words[b])) {
                set_reason("hook site unreadable");
                ok = 0;
                break;
            }
        }
        if (ok && !prologue_safe(words)) {
            snprintf(g_reason, sizeof(g_reason), "%s prologue unsafe", site_names[i]);
            ok = 0;
        }
    }

    free(add_words);
    free(map_words);
    free(coord_words);
    free(class_words);
    free(human_words);
    free(set_words);
    free(owner_words);
    free(near_words);
    image_close(&image);
    if (!ok) {
        memset(out, 0, sizeof(*out));
        return 0;
    }

    out->game_state = slide_ptr(game, slide);
    out->galactic_db = slide_ptr(db, slide);
    out->reorder = slide_ptr(reorder, slide);
    out->static_empires = slide_ptr(static_empires, slide);
    out->fallen = slide_ptr(fallen, slide);
    out->find_suitable = slide_ptr(suitable, slide);
    out->frame = slide_ptr(frame, slide);
    out->add_hyperlane = slide_ptr(add_lane, slide);
    out->remove_hyperlane = slide_ptr(remove_lane, slide);
    out->get_owner = slide_ptr(owner, slide);
    out->is_fallen = slide_ptr(is_fallen, slide);
    out->create_star = slide_ptr(create, slide);
    out->set_coord = slide_ptr(set_coord, slide);
    out->name_ctor = slide_ptr(name_ctor, slide);
    out->name_dtor = slide_ptr(name_dtor, slide);
    out->insert_ref = slide_ptr(insert, slide);
    out->human_owner = slide_ptr(human, slide);
    out->yield_got = NULL;
    out->system_array = systems;
    out->hyperlanes = hyper;
    out->coord = coord;
    out->coord_x = cx;
    out->coord_y = cy;
    out->star_class = klass;
    out->human_data = hdata;
    out->human_count = hcount;
    out->human_stride = hstride;
    out->neighbors = have_neighbors ? neighbors : 0;
    out->lane_stride = lane_stride;
    out->lane_other = lane_other;
    out->object_id = obj_id;
    out->array_data = 8;
    out->array_count = 0x14;
    out->grow_planet_lists = have_grow ? slide_ptr(grow, slide) : NULL;
    out->planet_lists = have_grow ? planet_off : 0;
    out->have_neighbors = have_neighbors;
    out->have_fallen_pin = have_pin;
    set_reason("ok");
    return 1;
}

static void cheat_log_file(const char *text) {
    FILE *file = fopen("/tmp/stellaris-cheat-menu.log", "a");
    if (!file) {
        return;
    }
    fprintf(file, "%s\n", text);
    fclose(file);
}

void cheat_log(const char *text) {
    cheat_log_file(text);
}

static int protect_write(void *address, size_t size) {
    vm_size_t page = 0;
    host_page_size(mach_host_self(), &page);
    uintptr_t start = (uintptr_t)address & ~((uintptr_t)page - 1);
    uintptr_t end = ((uintptr_t)address + size + page - 1) & ~((uintptr_t)page - 1);
    kern_return_t result = vm_protect(mach_task_self(), start, end - start, 0,
                                      VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    return result == KERN_SUCCESS;
}

static void protect_execute(void *address, size_t size) {
    vm_size_t page = 0;
    host_page_size(mach_host_self(), &page);
    uintptr_t start = (uintptr_t)address & ~((uintptr_t)page - 1);
    uintptr_t end = ((uintptr_t)address + size + page - 1) & ~((uintptr_t)page - 1);
    vm_protect(mach_task_self(), start, end - start, 0, VM_PROT_READ | VM_PROT_EXECUTE);
    sys_icache_invalidate((char *)start, end - start);
}

static void write_jump(void *site, void *target) {
    uint32_t *words = (uint32_t *)site;
    uint64_t address = (uint64_t)target;
    words[0] = 0x58000050;
    words[1] = 0xD61F0200;
    memcpy(words + 2, &address, sizeof(address));
}

static uint8_t *g_tramp_page;
static int g_tramp_used;

static void *hook_site(void *site, void *replacement) {
    if (!site || !replacement) {
        return NULL;
    }
    uint32_t head[4];
    memcpy(head, site, sizeof(head));
    if (!prologue_safe(head)) {
        return NULL;
    }
    if (!g_tramp_page) {
        g_tramp_page = (uint8_t *)mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (g_tramp_page == MAP_FAILED) {
            g_tramp_page = NULL;
            return NULL;
        }
    }
    if (g_tramp_used + 32 > 16384) {
        return NULL;
    }
    uint8_t *block = g_tramp_page + g_tramp_used;
    g_tramp_used += 32;
    memcpy(block, site, 16);
    write_jump(block + 16, (uint8_t *)site + 16);
    if (!protect_write(site, 16)) {
        return NULL;
    }
    write_jump(site, replacement);
    protect_execute(site, 16);
    sys_icache_invalidate(block, 32);
    return block;
}

void *cheat_hook(void *site, void *replacement) {
    return hook_site(site, replacement);
}

int cheat_protect_write(void *address, size_t size) {
    return protect_write(address, size);
}

int startmap_hooks_seal(void) {
    if (!g_tramp_page) {
        return 1;
    }
    vm_size_t page = 0;
    host_page_size(mach_host_self(), &page);
    uintptr_t start = (uintptr_t)g_tramp_page & ~((uintptr_t)page - 1);
    uintptr_t end = ((uintptr_t)g_tramp_page + 16384 + page - 1) & ~((uintptr_t)page - 1);
    if (vm_protect(mach_task_self(), start, end - start, 0, VM_PROT_READ | VM_PROT_EXECUTE) != KERN_SUCCESS) {
        return 0;
    }
    sys_icache_invalidate((char *)start, end - start);
    return 1;
}

static const char *game_path(uintptr_t *slide) {
    uint32_t count = _dyld_image_count();
    for (uint32_t index = 0; index < count; index++) {
        const char *name = _dyld_get_image_name(index);
        if (!name) {
            continue;
        }
        const char *base = strrchr(name, '/');
        base = base ? base + 1 : name;
        if (strcmp(base, "stellaris") != 0) {
            continue;
        }
        if (slide) {
            *slide = (uintptr_t)_dyld_get_image_vmaddr_slide(index);
        }
        return name;
    }
    return NULL;
}

StartmapBind g_bind;

#ifndef STARTMAP_BINDCHECK
__attribute__((constructor)) static void startmap_load(void) {
    uintptr_t slide = 0;
    const char *path = game_path(&slide);
    if (!path || !startmap_bind_file(path, slide, NULL, &g_bind)) {
        char line[200];
        snprintf(line, sizeof(line), "start map stayed out: %s", startmap_bind_reason());
        cheat_log(line);
        return;
    }
    if (!startmap_install_hooks()) {
        cheat_log("start map stayed out: hooks failed");
        return;
    }
    if (!startmap_hooks_seal()) {
        cheat_log("start map stayed out: seal failed");
        return;
    }
    startmap_hooks_ready();
    cheat_log("start map ready");
}
#endif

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
                                : "/Volumes/Storage/SteamLibrary/steamapps/common/Stellaris/stellaris.app/Contents/MacOS/stellaris";
    const char *skip = argc > 2 ? argv[2] : NULL;
    StartmapBind bind;
    int bound = startmap_bind_file(path, 0, skip, &bind);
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
    bad += expect_ptr("game", bind.game_state, 0x1032ed460);
    bad += expect_ptr("db", bind.galactic_db, 0x1032a2768);
    bad += expect_ptr("reorder", bind.reorder, 0x1005d71e4);
    bad += expect_ptr("static", bind.static_empires, 0x1005d36b8);
    bad += expect_ptr("fallen", bind.fallen, 0x1005cfb74);
    bad += expect_ptr("suitable", bind.find_suitable, 0x1005db484);
    bad += expect_ptr("frame", bind.frame, 0x10225ea70);
    bad += expect_ptr("add", bind.add_hyperlane, 0x100592c60);
    bad += expect_ptr("remove", bind.remove_hyperlane, 0x100592e94);
    bad += expect_ptr("owner", bind.get_owner, 0x1005865d0);
    bad += expect_ptr("is_fallen", bind.is_fallen, 0x100265c20);
    bad += expect_ptr("create", bind.create_star, 0x100745990);
    bad += expect_ptr("set_coord", bind.set_coord, 0x10010509c);
    bad += expect_ptr("name_ctor", bind.name_ctor, 0x100a1bd98);
    bad += expect_ptr("name_dtor", bind.name_dtor, 0x10008efac);
    bad += expect_ptr("insert", bind.insert_ref, 0x1000cd0d4);
    bad += expect_ptr("human", bind.human_owner, 0x10085da64);
    bad += expect_off("systems", bind.system_array, 0x558);
    bad += expect_off("hyperlanes", bind.hyperlanes, 0x580);
    bad += expect_off("coord", bind.coord, 0x408);
    bad += expect_off("coord_x", bind.coord_x, 8);
    bad += expect_off("coord_y", bind.coord_y, 16);
    bad += expect_off("star_class", bind.star_class, 0x430);
    bad += expect_off("human_data", bind.human_data, 0x18);
    bad += expect_off("human_count", bind.human_count, 0x24);
    bad += expect_off("human_stride", bind.human_stride, 0x60);
    bad += expect_off("neighbors", bind.neighbors, 0x1168);
    bad += expect_off("lane_stride", bind.lane_stride, 0x20);
    bad += expect_off("lane_other", bind.lane_other, 8);
    bad += expect_off("object_id", bind.object_id, 8);
    bad += expect_off("db_entries", bind.db_entries, 0x18);
    bad += expect_off("db_count", bind.db_count, 0x20);
    bad += expect_off("db_object", bind.db_object, 8);
    bad += expect_off("entry_stride", bind.entry_stride, 16);
    bad += expect_off("array_data", bind.array_data, 8);
    bad += expect_off("array_count", bind.array_count, 0x14);
    bad += expect_ptr("planet_lists_fn", bind.grow_planet_lists, 0x1005d8fdc);
    bad += expect_off("planet_lists", bind.planet_lists, 0x18);
    if (bind.id_mask != 0xffffff || !bind.have_neighbors || !bind.have_fallen_pin || bind.yield_got) {
        printf("FAIL flags mask %x neighbors %d pin %d yield %p\n", bind.id_mask, bind.have_neighbors,
               bind.have_fallen_pin, bind.yield_got);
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
