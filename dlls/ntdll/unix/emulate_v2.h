/*
 * Emulation of the x86-64-v2 instructions that older processors lack: SSE4.1, SSE4.2, POPCNT
 *
 * Copyright 2026 LunaticOS
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#ifndef EMULATE_V2_H
#define EMULATE_V2_H

#include <stdint.h>

union emu_xmm
{
    uint8_t  b[16];
    uint16_t w[8];
    uint32_t d[4];
    uint64_t q[2];
};

struct emu_state
{
    uint64_t gpr[16];        /* rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8 to r15 */
    uint64_t rip;
    uint32_t eflags;
    uint32_t mxcsr;
    union emu_xmm *xmm;      /* 16 of them, 8 in 32-bit code; changed in place */
    uint64_t fs_base, gs_base;
    int      code32;         /* 32-bit code */
    uint64_t fault;          /* the address of an EMU_FAULT */
    int      fault_write;
    /* Copy to and from the program's memory; 0 if it cannot be accessed, with *fault set to where. */
    int    (*read)( void *to, uint64_t from, unsigned int size, uint64_t *fault );
    int    (*write)( uint64_t to, const void *from, unsigned int size, uint64_t *fault );
};

enum emu_result
{
    EMU_UNKNOWN,             /* not one of these instructions: nothing changed */
    EMU_DONE,                /* done, rip is behind it */
    EMU_FAULT,               /* its memory operand cannot be accessed: nothing changed */
    EMU_ALIGNMENT            /* its memory operand is not aligned: nothing changed (#GP on a CPU) */
};

enum emu_result emulate_v2( struct emu_state *state );

#endif
