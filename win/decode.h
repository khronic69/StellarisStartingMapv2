#pragma once

#include <stdint.h>

enum {
    X64_OTHER = 0,
    X64_MOV,
    X64_LEA,
    X64_MOVSX,
    X64_ALU,
    X64_CMP,
    X64_TEST,
    X64_AND,
    X64_CALL,
    X64_JMP,
    X64_JCC
};

typedef struct X64Insn {
    int len;
    int op;
    int rip;
    int rel;
    int mem;
    int width;
    int dst;
    int src;
    int base;
    int index;
    int scale;
    int disp;
    int64_t imm;
} X64Insn;

int x64_decode(const uint8_t *code, int max, X64Insn *out);
