/*
 * Programs that ask for a newer x86-64 processor: CPUID says that it has SSE4.1, SSE4.2
 * and POPCNT, which unix/emulate_v2.c emulates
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

#include <stdarg.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winnt.h"
#include "winternl.h"
#include "ntdll_misc.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(cpuemu);

BOOL emulate_cpu = FALSE;

#if defined(__x86_64__) && !defined(__arm64ec__)

#include <intrin.h>

/* CPUID cannot be intercepted, but UD2 has the same length and always traps. So in the
 * program's code in memory each CPUID becomes a UD2, which the Unix side answers. */
static const BYTE cpuid_insn[] = { 0x0f, 0xa2 }, ud2_insn[] = { 0x0f, 0x0b };

/* The length of modrm, sib and displacement; 0 if they are not within the code. */
static unsigned int modrm_length( const BYTE *p, const BYTE *end )
{
    BYTE mod, rm;
    unsigned int len = 1;

    if (p >= end) return 0;
    mod = p[0] >> 6;
    rm = p[0] & 7;
    if (mod == 3) return 1;
    if (rm == 4)
    {
        if (p + 1 >= end) return 0;
        rm = p[1] & 7;
        len++;
    }
    if (mod == 1) return len + 1;
    if (mod == 2 || rm == 5) return len + 4;
    return len;
}

/* The length of a 64-bit instruction, 0 if it is not a valid one. */
static unsigned int instruction_length( const BYTE *code, const BYTE *end )
{
    const BYTE *p = code;
    BOOL opsize = FALSE, addrsize = FALSE, wide = FALSE, modrm = FALSE;
    unsigned int imm = 0, immz, len, map = 0;
    BYTE op;

    for (;; p++)
    {
        if (p >= end) return 0;
        if (*p == 0x66) opsize = TRUE;
        else if (*p == 0x67) addrsize = TRUE;
        else if (*p != 0xf0 && *p != 0xf2 && *p != 0xf3 && *p != 0x2e && *p != 0x36 &&
                 *p != 0x3e && *p != 0x26 && *p != 0x64 && *p != 0x65) break;
    }
    if ((*p & 0xf0) == 0x40)
    {
        wide = (*p++ & 8) != 0;
        if (p >= end) return 0;
    }
    immz = opsize && !wide ? 2 : 4;
    op = *p++;

    if (op == 0xc4 || op == 0xc5 || op == 0x62)  /* VEX and EVEX */
    {
        unsigned int payload = op == 0xc5 ? 1 : op == 0xc4 ? 2 : 3;

        if (p + payload >= end) return 0;
        map = op == 0xc5 ? 1 : op == 0xc4 ? p[0] & 0x1f : p[0] & 7;
        p += payload;
        op = *p++;
        modrm = !(map == 1 && op == 0x77);
        if (map == 3 || (map == 1 && ((op >= 0x70 && op <= 0x73) || op == 0xc2 || (op >= 0xc4 && op <= 0xc6)))) imm = 1;
        if (!map || map == 4 || map > 6) return 0;
    }
    else if (op == 0x8f && p < end && (*p & 0x1f) >= 8)  /* AMD's XOP */
    {
        if (p + 2 >= end) return 0;
        map = p[0] & 0x1f;
        p += 3;
        modrm = TRUE;
        imm = map == 8 ? 1 : map == 10 ? 4 : 0;
    }
    else if (op == 0x0f)
    {
        if (p >= end) return 0;
        op = *p++;
        modrm = TRUE;
        if (op == 0x38 || op == 0x3a)
        {
            if (op == 0x3a) imm = 1;
            if (p++ >= end) return 0;
        }
        else if (op >= 0x80 && op <= 0x8f) { modrm = FALSE; imm = 4; }
        else if ((op >= 0x05 && op <= 0x09) || op == 0x0b || op == 0x0e || (op >= 0x30 && op <= 0x37) || op == 0x77 ||
                 (op >= 0xa0 && op <= 0xa2) || (op >= 0xa8 && op <= 0xaa) || (op >= 0xc8 && op <= 0xcf)) modrm = FALSE;
        else if ((op >= 0x70 && op <= 0x73) || op == 0xa4 || op == 0xac || op == 0xba || op == 0xc2 ||
                 (op >= 0xc4 && op <= 0xc6) || op == 0x0f) imm = 1;
        else if (op == 0x04 || op == 0x0a || op == 0x0c || (op >= 0x24 && op <= 0x27) || (op >= 0x39 && op <= 0x3f))
            return 0;
    }
    else if (op < 0x40)
    {
        switch (op & 7)
        {
        case 4: imm = 1; break;
        case 5: imm = immz; break;
        case 6: case 7: return 0;
        default: modrm = TRUE; break;
        }
    }
    else switch (op)
    {
    case 0x60: case 0x61: case 0x82: case 0x9a: case 0xce: case 0xd4: case 0xd5: case 0xd6: case 0xea:
        return 0;
    case 0x63: case 0x84: case 0x85: case 0x86: case 0x87: case 0x88: case 0x89: case 0x8a: case 0x8b: case 0x8c:
    case 0x8d: case 0x8e: case 0x8f: case 0xd0: case 0xd1: case 0xd2: case 0xd3: case 0xd8: case 0xd9: case 0xda:
    case 0xdb: case 0xdc: case 0xdd: case 0xde: case 0xdf: case 0xfe: case 0xff:
        modrm = TRUE;
        break;
    case 0x69: case 0x81: case 0xc7:
        modrm = TRUE;
        imm = immz;
        break;
    case 0x6b: case 0x80: case 0x83: case 0xc0: case 0xc1: case 0xc6:
        modrm = TRUE;
        imm = 1;
        break;
    case 0xf6: case 0xf7:  /* only TEST has an immediate */
        if (p >= end) return 0;
        modrm = TRUE;
        if (!(*p & 0x30)) imm = op == 0xf6 ? 1 : immz;
        break;
    case 0x68: case 0xa9: imm = immz; break;
    case 0xe8: case 0xe9: imm = 4; break;
    case 0xa0: case 0xa1: case 0xa2: case 0xa3: imm = addrsize ? 4 : 8; break;
    case 0xc2: case 0xca: imm = 2; break;
    case 0xc8: imm = 3; break;
    case 0x6a: case 0xa8: case 0xcd: case 0xeb: imm = 1; break;
    default:
        if ((op >= 0x70 && op <= 0x7f) || (op >= 0xb0 && op <= 0xb7) || (op >= 0xe0 && op <= 0xe7)) imm = 1;
        else if (op >= 0xb8 && op <= 0xbf) imm = wide ? 8 : immz;
        break;
    }
    if (modrm)
    {
        if (!(len = modrm_length( p, end ))) return 0;
        p += len;
    }
    p += imm;
    return p <= end ? p - code : 0;
}

/* Whether an instruction starts at an address: its function is read from the start. */
static BOOL is_instruction( BYTE *base, const RUNTIME_FUNCTION *funcs, unsigned int count, ULONG rva )
{
    unsigned int min = 0, max = count, len;
    const BYTE *p, *end;

    while (min < max)
    {
        unsigned int pos = (min + max) / 2;

        if (rva < funcs[pos].BeginAddress) max = pos;
        else if (rva >= funcs[pos].EndAddress) min = pos + 1;
        else
        {
            end = base + funcs[pos].EndAddress;
            for (p = base + funcs[pos].BeginAddress; p < base + rva; p += len)
                if (!(len = instruction_length( p, end ))) return FALSE;
            return p == base + rva;
        }
    }
    return FALSE;
}

static void replace_insn( BYTE *addr )
{
    void *page = addr;
    SIZE_T size = sizeof(ud2_insn);
    ULONG prot;

    /* the Unix side first has to know that this UD2 is not the program's */
    if (NtSetInformationProcess( GetCurrentProcess(), ProcessWineEmulateCpu, &addr, sizeof(addr) )) return;
    if (NtProtectVirtualMemory( GetCurrentProcess(), &page, &size, PAGE_EXECUTE_READWRITE, &prot )) return;
    memcpy( addr, ud2_insn, sizeof(ud2_insn) );
    NtProtectVirtualMemory( GetCurrentProcess(), &page, &size, prot, &prot );
}

/***********************************************************************
 *           replace_cpuid
 *
 * The two bytes also occur within other instructions and in data. CPUID changes rbx, which
 * a function must keep, so every compiled function with it is in the exception table: that
 * says where to start reading.
 */
void replace_cpuid( void *module )
{
    const IMAGE_NT_HEADERS *nt = RtlImageNtHeader( module );
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION( nt );
    const RUNTIME_FUNCTION *funcs;
    unsigned int i, found = 0, others = 0;
    BYTE *base = module, *p, *end;
    ULONG size;

    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return;
    /* managed code has no way to say CPUID, and its files are large */
    if (RtlImageDirectoryEntryToData( module, TRUE, IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR, &size )) return;
    if (!(funcs = RtlImageDirectoryEntryToData( module, TRUE, IMAGE_DIRECTORY_ENTRY_EXCEPTION, &size ))) return;

    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++)
    {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        if (sec->VirtualAddress >= nt->OptionalHeader.SizeOfImage) continue;
        p = base + sec->VirtualAddress;
        end = p + min( min( sec->Misc.VirtualSize, sec->SizeOfRawData ), nt->OptionalHeader.SizeOfImage - sec->VirtualAddress );
        while (p + 1 < end && (p = memchr( p, cpuid_insn[0], end - p - 1 )))
        {
            if (p[1] == cpuid_insn[1])
            {
                if (is_instruction( base, funcs, size / sizeof(*funcs), p - base ))
                {
                    TRACE( "CPUID at %p\n", p );
                    replace_insn( p );
                    found++;
                }
                else others++;
            }
            p++;
        }
    }
    if (found || others) TRACE( "module %p: %u CPUID replaced, the bytes %u times elsewhere\n", module, found, others );
}

/***********************************************************************
 *           enable_cpu_emulation
 */
void enable_cpu_emulation(void)
{
    static const unsigned int features = (1 << 19) | (1 << 20) | (1 << 23);  /* SSE4.1, SSE4.2, POPCNT */
    int regs[4];

    __cpuid( regs, 1 );
    if ((regs[2] & features) == features) return;  /* nothing to emulate */
    if (NtSetInformationProcess( GetCurrentProcess(), ProcessWineEmulateCpu, NULL, 0 )) return;
    TRACE( "emulating SSE4.1, SSE4.2 and POPCNT\n" );
    emulate_cpu = TRUE;
}

#else

void replace_cpuid( void *module )
{
}

void enable_cpu_emulation(void)
{
    TRACE( "only for 64-bit programs\n" );
}

#endif
