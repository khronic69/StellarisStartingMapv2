#include "decode.h"

#include <string.h>

static int reg_of(int rex_bit, int field) {
    return field + (rex_bit ? 8 : 0);
}

static int parse_mem(const uint8_t *p, int max, int i, int rex, int modrm, X64Insn *out) {
    int mod = (modrm >> 6) & 3;
    int rm = modrm & 7;
    out->base = -1;
    out->index = -1;
    out->scale = 1;
    out->disp = 0;
    out->mem = mod != 3;
    if (mod == 3) {
        out->src = reg_of(rex & 1, rm);
        return i;
    }
    if (rm == 4) {
        if (i >= max) {
            return -1;
        }
        int sib = p[i++];
        int scale = 1 << ((sib >> 6) & 3);
        int index = (sib >> 3) & 7;
        int base = sib & 7;
        out->scale = scale;
        if (index != 4) {
            out->index = reg_of((rex >> 1) & 1, index);
        }
        if (mod == 0 && base == 5) {
            if (i + 4 > max) {
                return -1;
            }
            out->disp = (int)(int32_t)(uint32_t)(p[i] | (p[i + 1] << 8) | (p[i + 2] << 16) | (p[i + 3] << 24));
            i += 4;
            return i;
        }
        out->base = reg_of(rex & 1, base);
    } else if (mod == 0 && rm == 5) {
        if (i + 4 > max) {
            return -1;
        }
        out->disp = (int)(int32_t)(uint32_t)(p[i] | (p[i + 1] << 8) | (p[i + 2] << 16) | (p[i + 3] << 24));
        i += 4;
        out->rip = 1;
        return i;
    } else {
        out->base = reg_of(rex & 1, rm);
    }
    if (mod == 1) {
        if (i >= max) {
            return -1;
        }
        out->disp = (int8_t)p[i++];
    } else if (mod == 2) {
        if (i + 4 > max) {
            return -1;
        }
        out->disp = (int)(int32_t)(uint32_t)(p[i] | (p[i + 1] << 8) | (p[i + 2] << 16) | (p[i + 3] << 24));
        i += 4;
    }
    return i;
}

static int imm_at(const uint8_t *p, int i, int n, int64_t *out) {
    uint64_t value = 0;
    for (int b = 0; b < n; b++) {
        value |= (uint64_t)p[i + b] << (8 * b);
    }
    if (n == 1) {
        *out = (int8_t)value;
    } else if (n == 2) {
        *out = (int16_t)value;
    } else if (n == 4) {
        *out = (int32_t)value;
    } else {
        *out = (int64_t)value;
    }
    return i + n;
}

int x64_decode(const uint8_t *code, int max, X64Insn *out) {
    memset(out, 0, sizeof(*out));
    out->dst = -1;
    out->src = -1;
    out->base = -1;
    out->index = -1;
    out->scale = 1;
    if (!code || max < 1) {
        return 0;
    }
    int i = 0;
    int operand16 = 0;
    int address32 = 0;
    int rex = 0;
    while (i < max) {
        uint8_t b = code[i];
        if (b == 0x66) {
            operand16 = 1;
            i++;
            continue;
        }
        if (b == 0x67) {
            address32 = 1;
            i++;
            continue;
        }
        if (b == 0xF0 || b == 0xF2 || b == 0xF3 || b == 0x2E || b == 0x36 || b == 0x3E || b == 0x26 || b == 0x64 ||
            b == 0x65) {
            i++;
            continue;
        }
        if (b >= 0x40 && b <= 0x4F) {
            rex = b;
            i++;
            continue;
        }
        break;
    }
    if (i >= max) {
        return 0;
    }
    if (code[i] == 0xC4 || code[i] == 0xC5) {
        return 0;
    }
    (void)address32;
    int rex_w = (rex >> 3) & 1;
    uint8_t op = code[i++];
    int two = 0;
    if (op == 0x0F) {
        if (i >= max) {
            return 0;
        }
        op = code[i++];
        two = 1;
    }

    int modrm_needed = 0;
    int imm = 0;
    int opkind = X64_OTHER;
    int width = rex_w ? 8 : (operand16 ? 2 : 4);
    int dst_from_reg = 0;
    int group_ff = 0;
    int group_f6 = 0;

    if (!two) {
        if (op >= 0x50 && op <= 0x5F) {
            out->op = X64_OTHER;
            out->len = i;
            return out->len;
        }
        if (op == 0x90 || op == 0x98 || op == 0x99 || op == 0x9B || op == 0x9E || op == 0x9F || op == 0xC3 ||
            op == 0xC9 || op == 0xF5 || op == 0xF8 || op == 0xF9 || op == 0xFC || op == 0xFD) {
            out->len = i;
            return out->len;
        }
        if (op >= 0x91 && op <= 0x97) {
            out->len = i;
            return out->len;
        }
        if (op == 0xC2) {
            imm = 2;
        } else if (op == 0xE8 || op == 0xE9) {
            opkind = op == 0xE8 ? X64_CALL : X64_JMP;
            out->rel = 1;
            imm = 4;
        } else if (op == 0xEB || (op >= 0x70 && op <= 0x7F) || (op >= 0xE0 && op <= 0xE3)) {
            opkind = op == 0xEB ? X64_JMP : X64_JCC;
            out->rel = 1;
            imm = 1;
        } else if (op >= 0xB8 && op <= 0xBF) {
            opkind = X64_MOV;
            out->dst = reg_of(rex & 1, op & 7);
            imm = rex_w ? 8 : (operand16 ? 2 : 4);
        } else if (op >= 0xB0 && op <= 0xB7) {
            opkind = X64_MOV;
            out->dst = reg_of(rex & 1, op & 7);
            out->width = 1;
            imm = 1;
        } else if (op == 0x68) {
            imm = operand16 ? 2 : 4;
        } else if (op == 0x6A) {
            imm = 1;
        } else if ((op & 0xC7) == 0x05 || (op & 0xC7) == 0x04) {
            imm = (op & 1) ? (operand16 ? 2 : 4) : 1;
            opkind = (op & 0xF8) == 0x38 ? X64_CMP : X64_ALU;
        } else if (op == 0xA8) {
            imm = 1;
            opkind = X64_TEST;
        } else if (op == 0xA9) {
            imm = operand16 ? 2 : 4;
            opkind = X64_TEST;
        } else if (op >= 0xA0 && op <= 0xA3) {
            imm = rex_w ? 8 : 4;
            opkind = X64_MOV;
        } else if (op >= 0xA4 && op <= 0xA7) {
            imm = 0;
        } else if (op == 0x63) {
            modrm_needed = 1;
            opkind = X64_MOVSX;
            dst_from_reg = 1;
            width = 4;
        } else if (op == 0x69) {
            modrm_needed = 1;
            dst_from_reg = 1;
            imm = operand16 ? 2 : 4;
            opkind = X64_ALU;
        } else if (op == 0x6B) {
            modrm_needed = 1;
            dst_from_reg = 1;
            imm = 1;
            opkind = X64_ALU;
        } else if (op == 0x80 || op == 0x82) {
            modrm_needed = 1;
            imm = 1;
            group_f6 = 1;
        } else if (op == 0x81) {
            modrm_needed = 1;
            imm = operand16 ? 2 : 4;
            group_f6 = 1;
        } else if (op == 0x83) {
            modrm_needed = 1;
            imm = 1;
            group_f6 = 1;
        } else if (op == 0xC0 || op == 0xC1) {
            modrm_needed = 1;
            imm = 1;
        } else if (op == 0xC6) {
            modrm_needed = 1;
            imm = 1;
            opkind = X64_MOV;
        } else if (op == 0xC7) {
            modrm_needed = 1;
            imm = operand16 ? 2 : 4;
            opkind = X64_MOV;
        } else if (op == 0xF6) {
            modrm_needed = 1;
            group_ff = 2;
        } else if (op == 0xF7) {
            modrm_needed = 1;
            group_ff = 3;
        } else if (op == 0xFE || op == 0xFF) {
            modrm_needed = 1;
            group_ff = 1;
        } else if (op == 0x8F || op == 0xD0 || op == 0xD1 || op == 0xD2 || op == 0xD3) {
            modrm_needed = 1;
        } else if ((op & 0xC4) == 0x00 && (op & 0x07) <= 3 && op < 0x40) {
            modrm_needed = 1;
            dst_from_reg = (op & 2) != 0;
            if ((op & 0xF8) == 0x38) {
                opkind = X64_CMP;
            } else if ((op & 0xF8) == 0x20) {
                opkind = X64_AND;
            } else if ((op & 0xF8) == 0x84) {
                opkind = X64_TEST;
            } else {
                opkind = X64_ALU;
            }
            width = (op & 1) ? width : 1;
        } else if (op >= 0x84 && op <= 0x8B) {
            modrm_needed = 1;
            dst_from_reg = (op == 0x8A || op == 0x8B || op == 0x86);
            opkind = (op == 0x84 || op == 0x85) ? X64_TEST : X64_MOV;
            width = (op & 1) ? width : 1;
        } else if (op == 0x8D) {
            modrm_needed = 1;
            dst_from_reg = 1;
            opkind = X64_LEA;
        } else {
            return 0;
        }
    } else {
        if (op >= 0x80 && op <= 0x8F) {
            out->op = X64_JCC;
            out->rel = 1;
            if (i + 4 > max) {
                return 0;
            }
            int32_t rel = (int32_t)(uint32_t)(code[i] | (code[i + 1] << 8) | (code[i + 2] << 16) | (code[i + 3] << 24));
            out->imm = rel;
            out->len = i + 4;
            return out->len;
        }
        if (op >= 0xC8 && op <= 0xCF) {
            out->len = i;
            return out->len;
        }
        if (op == 0x05 || op == 0x31 || op == 0xA2) {
            out->len = i;
            return out->len;
        }
        if (op == 0x38 || op == 0x3A) {
            return 0;
        }
        if (op == 0x1F || (op >= 0x10 && op <= 0x1F) || (op >= 0x28 && op <= 0x2F) || (op >= 0x40 && op <= 0x4F) ||
            (op >= 0x54 && op <= 0x77) || (op >= 0x7E && op <= 0x7F) || (op >= 0x90 && op <= 0x9F) ||
            (op >= 0xA3 && op <= 0xA5) || op == 0xAB || op == 0xAC || op == 0xAD || op == 0xAF ||
            (op >= 0xB0 && op <= 0xBF) || (op >= 0xC0 && op <= 0xC7) || (op >= 0xD0 && op <= 0xFE)) {
            modrm_needed = 1;
            if (op == 0xAF || (op >= 0x40 && op <= 0x4F) || (op >= 0xB6 && op <= 0xB7) || (op >= 0xBE && op <= 0xBF)) {
                dst_from_reg = 1;
                opkind = op == 0xAF ? X64_ALU : (op >= 0x40 ? X64_MOV : X64_MOVSX);
                if (op >= 0x40 && op <= 0x4F) {
                    opkind = X64_MOV;
                }
            }
            if (op == 0xBA || op == 0xC2 || op == 0xC4 || op == 0xC5 || op == 0xC6 || op == 0x70 || op == 0x71 ||
                op == 0x72 || op == 0x73 || op == 0xA4 || op == 0xAC) {
                imm = 1;
            }
            if (op >= 0xB6 && op <= 0xB7) {
                width = op == 0xB6 ? 1 : 2;
            }
        } else {
            return 0;
        }
    }

    if (modrm_needed) {
        if (i >= max) {
            return 0;
        }
        int modrm = code[i++];
        int reg = (modrm >> 3) & 7;
        int full = reg_of((rex >> 2) & 1, reg);
        int next = parse_mem(code, max, i, rex, modrm, out);
        if (next < 0) {
            return 0;
        }
        i = next;
        if (dst_from_reg) {
            out->dst = full;
        } else if (out->mem) {
            out->dst = -1;
            out->src = full;
        } else {
            out->dst = out->src;
            out->src = full;
        }
        if (group_f6) {
            int sub = reg;
            if (sub == 7) {
                opkind = X64_CMP;
            } else if (sub == 4) {
                opkind = X64_AND;
            } else {
                opkind = X64_ALU;
            }
        }
        if (group_ff == 2 || group_ff == 3) {
            if (reg == 0) {
                imm = group_ff == 2 ? 1 : (operand16 ? 2 : 4);
                opkind = X64_TEST;
            }
        }
        if (group_ff == 1 && (reg == 2 || reg == 4)) {
            opkind = X64_CALL;
        }
        if (group_ff == 1 && (reg == 3 || reg == 5)) {
            opkind = X64_JMP;
        }
        out->width = width;
    }

    if (imm) {
        if (i + imm > max) {
            return 0;
        }
        i = imm_at(code, i, imm, &out->imm);
    }
    out->op = opkind == X64_OTHER ? out->op : opkind;
    if (out->op == 0 && opkind != X64_OTHER) {
        out->op = opkind;
    }
    out->len = i;
    return out->len > 0 && out->len <= max ? out->len : 0;
}
