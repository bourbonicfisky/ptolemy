// SPDX-License-Identifier: GPL-2.0-or-later
// Snow Leopard AArch64 block translator. The only executable input is our
// emitter's instruction stream. All x86 targets return to checked dispatch.
#define _DARWIN_C_SOURCE
#include "x86-dbt.h"
#include "x86-flags.h"
#include <arm_neon.h>
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <time.h>

#ifdef __aarch64__
#define PT_NO_SIMD __attribute__((target("+nofp,+nosimd")))
#else
#define PT_NO_SIMD
#endif

_Static_assert(offsetof(X86System,frame.gpr)==0,"X86System.frame.gpr must be at offset 0");
_Static_assert(offsetof(X86System,xmm)<4096,"XMM offset exceeds ADD immediate");
_Static_assert(offsetof(X86System,st_fp64)<4096 && (offsetof(X86System,st_fp64)&7)==0,"st_fp64 offset");

enum { MAX_INS=48, MAX_BYTES=192, MAX_WORDS=2048, SETS=65536, WAYS=4,
       NONE=16, HIGH_BYTE=17, SP=4,
       CACHE_BANKS=64, BANK_HINTS=256,
       SINGLE_BITS=14, SINGLE_SLOTS=1<<SINGLE_BITS,
       TLB_BITS=12, TLB_SIZE=1<<TLB_BITS, TLB_MASK=TLB_SIZE-1, DIRTY_CAP=TLB_SIZE,
       L1_JC_BITS=13, L1_JC_SIZE=1<<L1_JC_BITS, L1_JC_MASK=L1_JC_SIZE-1,
       L2_JC_SET_BITS=14, L2_JC_SETS=1<<L2_JC_SET_BITS, L2_JC_MASK=L2_JC_SETS-1, L2_JC_DIRTY_CAP=L2_JC_SETS,
       LINK_SET_BITS=13, LINK_SETS=1<<LINK_SET_BITS, LINK_MASK=LINK_SETS-1, LINK_WAYS=4,
       FETCH_BITS=10, FETCH_SIZE=1<<FETCH_BITS, FETCH_MASK=FETCH_SIZE-1,
       RECENT_BITS=13, RECENT_SIZE=1<<RECENT_BITS, RECENT_MASK=RECENT_SIZE-1,
       ROLE_CODE=1, ROLE_PT=2, ROLE_WRITABLE=4, ROLE_MIXED=8,
       HEAT_MASK=3, HEAT_STORE=0x80,
       TRAMP_ENTER=0, TRAMP_DISPATCH=1, TRAMP_EXIT=2, TRAMP_FLAGS=3, TRAMP_SYNC=4,
       TRAMP_RAM=5, TRAMP_IDX_MISS=6, TRAMP_STACK_MISS=7, TRAMP_FAIL=8, TRAMP_NOSIMD=9,
       TRAMP_BUDGET=10, TRAMP_CF=11, TRAMP_X87_LD80=12, TRAMP_MISS=13, TRAMP_COUNT=14 };
#ifdef PT_DBT_TEST_ROLLOVER
enum { ARENA_WORDS=MAX_WORDS, SCRATCH_END=0 };
#else
enum { ARENA_WORDS=32<<20, SCRATCH_END=2<<20 };
#endif
typedef enum {
    ADD, OR, ADC, SBB, AND, SUB, XOR, CMP, TEST, INC, DEC, SHL, SHR, SAR,
    ROL, ROR, IMUL, MUL_PAIR, IMUL_PAIR, NEG, INVERT, BSWAP, BSF, BSR, DIV32, IDIV32, VECTOR, MMX, MOV, EXTEND, LEA, CMOV, SET, CMPXCHG, XADD, FENCE, RDTSC, SHRD, SHLD, NOP, DIV_WIDE, BIT, PROBE_READ, CMP_PAIR, PUSH_MEMORY, POP_MEMORY, PORT_IO, FP_HELPER, X87_REG, X87_OP, X87_TRANSFER, X87_ARITH, XCHG, DESCRIPTOR, SEG_READ, CLTS, SIGN_PAIR, SEG_LOAD, TABLE_LOAD, FX_MEMORY, MSR, CPU_ID, MONITOR_WAIT, INVALIDATE_CACHE, CONTROL_WRITE, CONTROL_READ, SWAP_GS, CLEAR_FLAG, ENABLE_IRQ, PUSH, PUSHFLAGS, POPFLAGS, POP, LEAVE, CALL, RET, JMP, JCC, INDIRECT, SOFTWARE_INT, SYSCALL64, SYSRET64, SYSENTER32, SYSEXIT32, IRET64, FAR_RETURN, COPY, FILL, CMPS, SCAS
} Kind;
typedef struct {
    unsigned base, index, scale;
    uint64_t disp;
    bool gs, narrow;
} Address;
typedef struct {
    Kind kind;
    unsigned dst, src, width, read, cc;
    uint64_t imm, next;
    Address addr;
    uint32_t neon, fp;
    enum { SIMPLE, FP_COMPARE, FP_SELECT, ROUND_FP, FROM_INT, TO_INT, FLOAT_MASK, PACK_COMPARE, PACK_SELECT, PACK_CAST, PACK_RECIP, INT_DOUBLE, DUP_DOUBLE, WORD_SHUFFLE, PACK_MATH, CAST_FP, CMP_MASK, SHUFFLE_PAIR, NARROW, PACK_SHIFT, VARIABLE_SHIFT, ALIGN_BYTES, BYTE_MASK, EXTRACT, INSERT, TO_GPR, FROM_GPR, LOW_QUAD, HALF, SATURATE, SHUFFLE, MUL_EVEN, MADD, HIGH_SIGNED, HIGH_UNSIGNED, TABLE, MADD_BYTES } lanes;
    bool load, store, preserve, aligned, variable, call, immediate_product, keep_nzcv, keep_cf, locked;
} Ins;
static inline bool is_x87_cw(const Ins *i)
{
    return i->kind==X87_OP && (i->imm>>8)==0xd9 && (i->load || i->store) &&
           (((i->imm>>3)&7)==5 || ((i->imm>>3)&7)==7);
}
// Needs the vector unit: the guest's CR0.TS and EM are the block's to check.
static inline bool is_simd(const Ins *i) { return i->kind==VECTOR || i->kind==MMX; }
// MMX conversions round, and raise flags, under MXCSR like scalar SSE.
static inline bool is_mmx_convert(const Ins *i)
{
    return i->kind==MMX && (i->cc==0x2a || i->cc==0x2c || i->cc==0x2d);
}
static inline bool is_mxcsr_op(const Ins *i)
{
    return i->kind==FX_MEMORY && (i->imm==2 || i->imm==3);
}
typedef struct {
    const uint8_t *p;
    unsigned pos, end;
    bool failed;
} Reader;

static uint64_t take(Reader *r, unsigned n)
{
    uint64_t v=0;
    if (r->pos+n>r->end) r->failed=true;
    else {
        memcpy(&v,r->p+r->pos,n);
        r->pos+=n;
    }
    return v;
}

static uint64_t immediate(Reader *r, unsigned width)
{
    if (width==8) return (int32_t)take(r,4);
    return take(r,width);
}

static bool canonical(uint64_t va)
{
    return !(va>>47) || (va>>47)==0x1ffff;
}

// XMM bitwise operations and packed integer lanes map exactly to NEON.
// Floating-point instructions retain the precise MXCSR and NaN path.
static bool vector(Ins *i, unsigned op, bool small, bool repeat,
                   unsigned reg, unsigned rm, bool mem)
{
    if (repeat && (small || (op!=0x16f && op!=0x17f))) return false;
    if (op>=0x160 && !small && !repeat && op!=0x1c6) return false;
    bool reverse=false;
    switch (op) {
    case 0x170: i->lanes=SHUFFLE; break;
    case 0x1c6: i->lanes=SHUFFLE_PAIR; i->cc=small; break;
    case 0x163: case 0x167: case 0x16b:
        i->lanes=NARROW;
        i->neon=op==0x163 ? 0x0e214822 : op==0x167 ? 0x2e212822 : 0x0e614822;
        break;
    case 0x164: case 0x165: case 0x166: i->neon=0x4e203420 | ((op&3)<<22); break;
    case 0x1f4: i->lanes=MUL_EVEN; break;
    case 0x1da: i->neon=0x6e206c20; break; // umin
    case 0x1de: i->neon=0x6e206420; break; // umax
    case 0x1e0: i->neon=0x6e201420; break; // urhadd
    case 0x1e3: i->neon=0x6e601420; break; // PAVGW: urhadd v0.8h
    case 0x1ea: i->neon=0x4e606c20; break; // smin v0.8h,v1.8h,v0.8h
    case 0x1ee: i->neon=0x4e606420; break; // smax
    case 0x1d5: i->neon=0x4e609c20; break; // mul v0.8h,v1.8h,v0.8h
    case 0x1f5: i->lanes=MADD; break;
    case 0x1e5: i->lanes=HIGH_SIGNED; break;
    case 0x1e4: i->lanes=HIGH_UNSIGNED; break;
    case 0x1e7: case 0x12b: // MOVNTDQ and MOVNTPS/PD, serialized guest RAM
        if (!mem) return false;
        reverse=true;
        break;
    case 0x111: case 0x129: case 0x17f: reverse=true; break;
    case 0x110: case 0x128: case 0x16f: break;
    case 0x114: case 0x115:
    case 0x160: case 0x161: case 0x162: case 0x16c:
    case 0x168: case 0x169: case 0x16a: case 0x16d: {
        unsigned lane=op<0x160 ? (small ? 3 : 2) : op>=0x16c ? 3 : op&3;
        bool high=(op<0x160 || op>=0x16c) ? op&1 : op&8;
        i->neon=0x4e003820 | (lane<<22) | (high<<14); // zip1/zip2 v0,v1,v0
        break;
    }
    case 0x1d8: case 0x1d9: case 0x1dc: case 0x1dd:
    case 0x1e8: case 0x1e9: case 0x1ec: case 0x1ed:
        i->lanes=SATURATE;
        i->neon=(op<0x1e0 ? 0x6e200c20 : 0x4e200c20) |
                ((op&1)<<22) | (op&4 ? 0 : 0x2000); // UQ/SQ ADD/SUB
        break;
    case 0x154: case 0x1db: i->neon=0x4e201c20; break;
    case 0x155: case 0x1df: i->neon=0x4e611c00; break;
    case 0x156: case 0x1eb: i->neon=0x4ea01c20; break;
    case 0x157: case 0x1ef: i->neon=0x6e201c20; break;
    case 0x174: case 0x175: case 0x176: i->neon=0x6e208c20 | ((op&3)<<22); break;
    case 0x1fc: case 0x1fd: case 0x1fe: i->neon=0x4e208420 | ((op&3)<<22); break;
    case 0x1d4: i->neon=0x4ee08420; break;
    case 0x1f8: case 0x1f9: case 0x1fa: case 0x1fb:
        i->neon=0x6e208420 | ((op&3)<<22);
        break;
    default: return false;
    }
    i->kind=VECTOR;
    i->width=i->read=16;
    i->aligned=!repeat && op!=0x110 && op!=0x111;
    i->load=mem && !reverse;
    i->store=mem && reverse;
    i->dst=reverse ? rm : reg;
    i->src=reverse ? reg : rm;
    return true;
}

// MMX: opcodes of the 0F map without a prefix, on the low 64 bits of the x87
// registers by number. cc keeps the opcode, neon the operation on v1 (the
// destination's old value) and v0 (the source) into v0. MASKMOVQ, SSSE3 on MMX
// registers and the moves to and from XMM registers stay with the interpreter.
static bool mmx(Ins *i, Reader *r, unsigned op, unsigned rex, unsigned m,
                unsigned reg, unsigned rm, bool mem)
{
    unsigned to=(m>>3)&7, from=m&7; // no REX extension for MMX registers
    Ins v={0};
    i->kind=MMX;
    i->cc=op&255;
    i->width=i->read=8;
    i->dst=to;
    i->src=mem ? NONE : from;
    i->load=mem;
    switch (op) {
    case 0x12a: i->dst=reg; i->neon=0x0e21d800; return true; // CVTPI2PS: scvtf v0.2s
    case 0x12c: case 0x12d: // CVTTPS2PI, CVTPS2PI: fcvtzs / fcvtns v0.2s
        i->src=mem ? NONE : rm;
        i->neon=op==0x12c ? 0x0ea1b800 : 0x0e21a800;
        return true;
    case 0x16e: // MOVD, MOVQ from a general register or memory
        i->src=mem ? NONE : rm;
        i->read=rex&8 ? 8 : 4;
        return true;
    case 0x16f: return true;
    case 0x17e: // MOVD, MOVQ to a general register or memory
        i->read=rex&8 ? 8 : 4;
        i->src=to;
        i->dst=mem ? NONE : rm;
        i->load=false;
        i->store=mem;
        return true;
    case 0x1e7: // MOVNTQ
        if (!mem) return false;
        // fall through
    case 0x17f:
        i->src=to;
        i->dst=mem ? NONE : from;
        i->load=false;
        i->store=mem;
        return true;
    case 0x170: i->imm=take(r,1); return true; // PSHUFW
    case 0x171: case 0x172: case 0x173: { // shifts by an immediate, on the r/m register
        if (mem || (to!=2 && to!=6 && !(to==4 && op!=0x173))) return false;
        unsigned amount=(unsigned)take(r,1), bits=16u<<(op-0x171);
        i->imm=amount;
        i->dst=from;
        if (!amount) return true;
        if (amount>=bits && to!=4) i->neon=0x6f00e400; // movi v0.2d,#0
        else if (to==6) i->neon=0x4f005400 | ((bits+amount)<<16);
        else {
            if (amount>bits) amount=bits;
            i->neon=(to==2 ? 0x6f000400 : 0x4f000400) | ((2*bits-amount)<<16);
        }
        return true;
    }
    case 0x1c4: // PINSRW
        i->src=mem ? NONE : rm;
        i->read=2;
        i->imm=take(r,1)&3;
        return true;
    case 0x1c5: case 0x1d7: // PEXTRW, PMOVMSKB
        if (mem) return false;
        i->dst=reg;
        if (op==0x1c5) i->imm=take(r,1)&3;
        return true;
    case 0x1d1: case 0x1d2: case 0x1d3: case 0x1e1: case 0x1e2: case 0x1f1: case 0x1f2: case 0x1f3:
        i->neon=((op&0xf0)==0xe0 ? 0x4e204420 : 0x6e204420) | ((op&3)<<22); // sshl / ushl
        return true;
    case 0x163: i->neon=0x0e214820; return true; // PACKSSWB: sqxtn v0.8b,v1.8h
    case 0x167: i->neon=0x2e212820; return true; // PACKUSWB: sqxtun
    case 0x16b: i->neon=0x0e614820; return true; // PACKSSDW: sqxtn v0.4h,v1.4s
    case 0x1e3: i->neon=0x2e601420; return true; // PAVGW: urhadd v0.4h
    case 0x1e4: i->neon=0x2e60c020; return true; // PMULHUW: umull v0.4s
    case 0x1e5: case 0x1f5: i->neon=0x0e60c020; return true; // PMULHW, PMADDWD: smull
    case 0x1f4: i->neon=0x2ea0c020; return true; // PMULUDQ: umull v0.2d
    case 0x1f6: i->neon=0x2e207420; return true; // PSADBW: uabd v0.8b
    case 0x16c: case 0x16d: return false; // XMM only
    default:
        // The rest is lane by lane as in SSE2, at half the length. Whole
        // quadwords have no such form, and need none.
        if (op<0x160 || !vector(&v,op,true,false,0,0,false) || !v.neon ||
            (v.lanes!=SIMPLE && v.lanes!=SATURATE)) return false;
        i->neon=op==0x1d4 || op==0x1fb ? v.neon : v.neon&~0x40000000u;
        return true;
    }
}

static bool binary_fp_op(unsigned op)
{
    return op==0x158 || op==0x159 || op==0x15c || op==0x15e;
}

static bool decode(Reader *r, uint64_t pc, bool wide, Ins *i)
{
    unsigned start=r->pos;
    bool small=false, gs=false, addr32=false, repeat=false, f2=false, lock=false;
    unsigned op=take(r,1);
    while (op==0xf2 || op==0xf0 || op==0xf3 || op==0x66 || op==0x65 || op==0x2e || (wide && op==0x67)) {
        lock |= op==0xf0;
        repeat |= op==0xf3;
        f2 |= op==0xf2;
        small |= op==0x66;
        gs |= op==0x65;
        addr32 |= op==0x67;
        if (r->pos-start>=15) return false;
        op=take(r,1);
    }
    unsigned rex=0;
    if (wide && (op&0xf0)==0x40) { rex=op; op=take(r,1); }
    if (op==15) op=256+take(r,1);
    bool math=binary_fp_op(op);
    bool scalar=(repeat || f2) && (op==0x110 || op==0x111 || op==0x12a || op==0x12c || op==0x12d || op==0x15a || op==0x151 || op==0x1c2 || op==0x15d || op==0x15f || math);
    if (!lock && !gs && !addr32 && (repeat!=f2) && (op&0xf6)==0xa6) {
        *i=(Ins){.kind=op<0xae ? CMPS : SCAS,.cc=repeat,
                 .width=!(op&1) ? 1 : rex&8 ? 8 : small ? 2 : 4};
        return !r->failed && r->pos-start<=15;
    }
    bool packed_f2=!small && (op==0x1e6 || op==0x170 || op==0x112 || op==0x17c);
    if ((f2 && (!(scalar || packed_f2) || repeat)) || (scalar && small)) return false;
    bool exchange=(op&~1u)==0x86 || (op&~1u)==0x1b0 || (op&~1u)==0x1c0;
    bool locked_alu=(op<0x38 && (op&7)<2) || op==0x80 || op==0x81 || op==0x83 ||
                    op==0xfe || op==0xff;
    bool bit=op==0x1a3 || op==0x1ab || op==0x1b3 || op==0x1bb || op==0x1ba;
    if (lock && !exchange && !locked_alu && !bit && op!=0x1c7) return false;
    if (!gs && !addr32 && (op==0xa4 || op==0xa5 || op==0xaa || op==0xab)) {
        *i=(Ins){.kind=op<0xaa ? COPY : FILL,.cc=!repeat,
                 .width=!(op&1) ? 1 : rex&8 ? 8 : small ? 2 : 4};
        return !r->failed && r->pos-start<=15;
    }
    // PAUSE is a NOP on this single serialized CPU.
    if (repeat && !scalar && op!=0xc3 && op!=0x152 && op!=0x153 && !(op==0x90 && !rex) && op!=0x16f && op!=0x17f && op!=0x17e && op!=0x15b && op!=0x170 && op!=0x1e6 && op!=0x112 && op!=0x116 && op!=0x1bc && op!=0x1bd) return false; // TZCNT is BSF, LZCNT BSR
    unsigned size=rex&8 ? 8 : small ? 2 : 4;
    unsigned index=(op&7)+((rex&1)<<3), stack=wide ? 8 : 4;
    *i=(Ins){.width=size,.dst=NONE,.src=NONE};
    bool relative=false;
    if (op==0x90 && !(rex&1)) i->kind=NOP;
    else if (op==0xcd) { i->kind=SOFTWARE_INT; i->imm=take(r,1); }
    else if ((op&~3u)==0xec || (op&~3u)==0xe4) {
        i->kind=PORT_IO;
        i->imm=(!(op&1) ? 1 : small ? 2 : 4) | ((op&2)<<2);
        if (op<0xe8) i->imm|=16 | (take(r,1)<<8);
    }
    else if (op>=0x90 && op<=0x97) { i->kind=XCHG; i->dst=0; i->src=index; }
    else if (op==0x9b) { i->kind=X87_OP; i->imm=op; }
    else if (op==0xfc || op==0xfd || (wide && op==0xfa)) {
        i->kind=CLEAR_FLAG;
        i->imm=op==0xfa ? 512 : DF;
        i->cc=op==0xfd;
    } else if (wide && op==0xfb) i->kind=ENABLE_IRQ;
    else if (op==0x9d && !small) {
        i->kind=POPFLAGS;
        i->width=stack;
        i->load=true;
    }
    else if (wide && !small && (op==0x105 || (op==0x107 && size==8)))
        i->kind=op==0x105 ? SYSCALL64 : SYSRET64;
    else if (wide && op==0x106 && !small) i->kind=CLTS;
    else if (!wide && op==0xcb && !small) i->kind=FAR_RETURN;
    else if (op==0x1a2) i->kind=CPU_ID;
    else if (op==0x177 && !small && !repeat && !lock) { i->kind=MMX; i->cc=0x77; } // EMMS
    else if (op==0x109 && wide) i->kind=INVALIDATE_CACHE;
    else if (wide && op==0xcf && size==8) i->kind=IRET64;
    else if (!wide && op==0x134 && !small) i->kind=SYSENTER32;
    else if (wide && op==0x135 && size==4) i->kind=SYSEXIT32;
    else if (!small && !gs && (op==0x130 || op==0x132)) {
        i->kind=MSR;
        i->imm=op&255;
    }
    else if (op==0x99) i->kind=SIGN_PAIR;
    else if (op==0x131 && !small) i->kind=RDTSC;
    else if (op>=0x1c8 && op<=0x1cf && size>=4) {
        i->kind=BSWAP;
        i->dst=i->src=index;
    } else if (op>=0xa0 && op<=0xa3) {
        // MOV moffs embeds an absolute offset. Address size controls
        // its length independently of the accumulator operand width.
        i->kind=MOV;
        if (!(op&1)) i->width=1;
        i->addr=(Address){.base=NONE,.index=NONE,.gs=gs,
                          .disp=take(r,wide && !addr32 ? 8 : 4)};
        if (op&2) { i->store=true; i->src=0; }
        else { i->load=true; i->dst=0; }
    } else if (op==0x98) {
        i->kind=EXTEND;
        i->dst=i->src=0;
        i->read=size/2;
    }
    else if ((op>=0x70 && op<0x80) || (op>=0x180 && op<0x190) ||
             op==0xe8 || op==0xe9 || op==0xeb) {
        if (small) return false;
        i->kind=op==0xe8 ? CALL : op==0xe9 || op==0xeb ? JMP : JCC;
        i->cc=op&15;
        int64_t delta=op<0x80 || op==0xeb ? (int8_t)take(r,1) : (int32_t)take(r,4);
        i->imm=pc+r->pos+delta;
        if (!wide) i->imm=(uint32_t)i->imm;
        if (!canonical(i->imm)) return false;
        i->width=stack;
        i->store=i->kind==CALL;
    } else if (op>=0xb0 && op<0xc0) {
        i->kind=MOV;
        i->dst=index;
        if (op<0xb8) i->width=1;
        i->imm=take(r,i->width);
    } else if (!wide && op>=0x40 && op<0x50) {
        i->kind=op<0x48 ? INC : DEC;
        i->dst=index;
        i->imm=1;
    } else if (op==0x9c && !small) {
        i->kind=PUSHFLAGS;
        i->width=stack;
        i->store=true;
    } else if ((op>=0x50 && op<0x60) || op==0x68 || op==0x6a ||
               op==0xc3 || op==0xc2 || op==0xc9) {
        if (small) return false;
        i->width=stack;
        if (op<0x58 || op==0x68 || op==0x6a) {
            i->kind=PUSH;
            i->store=true;
            if (op<0x58) i->src=index;
            else i->imm=op==0x68 ? (int32_t)take(r,4) : (int8_t)take(r,1);
        } else {
            i->load=true;
            i->kind=op<0x60 ? POP : op==0xc9 ? LEAVE : RET;
            if (op==0xc2) i->imm=take(r,2);
            if (i->kind!=RET) i->dst=op==0xc9 ? 5 : index;
        }
    } else if ((op<0x40 && (op&6)==4) || op==0xa8 || op==0xa9) {
        i->kind=op>=0xa8 ? TEST : (Kind)(op>>3);
        i->dst=0;
        if (!(op&1)) i->width=1;
        i->imm=immediate(r,i->width);
    } else {
        unsigned third=op==0x13a || op==0x138 ? take(r,1) : 0;
        unsigned m=take(r,1), mod=m>>6, field=(m>>3)&7, base=m&7;
        unsigned reg=field+((rex&4)<<1), rm=base+((rex&1)<<3);
        bool mem=mod<3;
        if (mem) {
            Address *a=&i->addr;
            *a=(Address){.base=NONE,.index=NONE,.gs=gs,.narrow=!wide || addr32};
            bool sib=base==4;
            if (sib) {
                unsigned b=take(r,1);
                base=b&7;
                a->scale=b>>6;
                unsigned x=((b>>3)&7)+((rex&2)<<2);
                if (x!=SP) a->index=x;
            }
            if (!mod && base==5) relative=wide && !sib;
            else a->base=base+((rex&1)<<3);
            if (mod==1) a->disp=(int8_t)take(r,1);
            if (mod==2 || (!mod && base==5)) a->disp=(int32_t)take(r,4);
            rm=NONE;
        }
        // LOCK is valid only for supported read-modify-write operations.
        // A single CPU owns RAM until the terminal store completes.
        if (lock && (!mem || (op==0xff && field>1) ||
            ((op==0x80 || op==0x81 || op==0x83) && field==7))) return false;
        if ((op==0x138 && small && !lock) || (repeat && !small && !f2 && (op==0x112 || op==0x116))) {
            // The SSSE3 and SSE4.1 instructions graphics code lives on.
            uint32_t neon=0;
            if (op==0x112) neon=0x4e802800;      // MOVSLDUP: trn1 v.4s
            else if (op==0x116) neon=0x4e806800; // MOVSHDUP: trn2 v.4s
            else switch (third) {
            case 0x00: i->lanes=TABLE; break;      // PSHUFB
            case 0x04: i->lanes=MADD_BYTES; break; // PMADDUBSW
            case 0x01: neon=0x4e60bc20; break; // PHADDW: addp v0.8h,v1.8h,v0.8h
            case 0x02: neon=0x4ea0bc20; break; // PHADDD
            case 0x29: neon=0x6ee08c20; break; // PCMPEQQ
            case 0x38: neon=0x4e206c20; break; // PMINSB
            case 0x39: neon=0x4ea06c20; break; // PMINSD
            case 0x3a: neon=0x6e606c20; break; // PMINUW
            case 0x3b: neon=0x6ea06c20; break; // PMINUD
            case 0x3c: neon=0x4e206420; break; // PMAXSB
            case 0x3d: neon=0x4ea06420; break; // PMAXSD
            case 0x3e: neon=0x6e606420; break; // PMAXUW
            case 0x3f: neon=0x6ea06420; break; // PMAXUD
            case 0x40: neon=0x4ea09c20; break; // PMULLD
            default: return false;
            }
            i->kind=VECTOR;
            i->neon=neon;
            i->width=16;
            i->aligned=true;
            i->src=rm;
            i->dst=reg;
            i->load=mem;
        } else if (op==0x13a && small && !lock && ((third>=0x15 && third<=0x17) || third==0x22)) {
            // PEXTRW, PEXTRD/Q, EXTRACTPS and PINSRD/Q
            bool insert=third==0x22, whole=third!=0x15 && third!=0x17 && (rex&8);
            i->kind=VECTOR;
            i->lanes=insert ? INSERT : TO_GPR;
            i->width=16;
            i->read=third==0x15 ? 2 : whole ? 8 : 4;
            i->src=insert ? rm : reg;
            i->dst=insert ? reg : rm;
            i->load=mem && insert;
            i->store=mem && !insert;
            i->imm=take(r,1)&(16/i->read-1);
        } else if (op==0x8f && !field && mem && !small && !lock) {
            i->kind=POP_MEMORY;
            i->width=stack;
            i->store=true;
            // The address is taken after the stack pointer has moved.
            if (i->addr.base==SP) i->addr.disp+=stack;
        } else if (op==0x13a && small && third>=8 && third<=11) {
            i->kind=VECTOR;
            i->lanes=ROUND_FP;
            i->width=third&2 ? (third&1 ? 8 : 4) : 16;
            i->src=rm;
            i->dst=reg;
            i->load=mem;
            i->aligned=i->width==16;
            i->imm=(third<<8)|take(r,1);
        } else if (op==0x13a && small && third==15) {
            i->kind=VECTOR;
            i->lanes=ALIGN_BYTES;
            i->width=16;
            i->src=rm;
            i->dst=reg;
            i->imm=take(r,1);
            i->load=mem;
            i->aligned=true;
        } else if (small && ((op>=0x1d1 && op<=0x1d3) ||
                    (op>=0x1e1 && op<=0x1e2) || (op>=0x1f1 && op<=0x1f3))) {
            i->kind=VECTOR;
            i->lanes=VARIABLE_SHIFT;
            i->width=16;
            i->src=rm;
            i->dst=reg;
            i->load=mem;
            i->aligned=true;
            i->cc=op<0x1f1;
            i->neon=((op&0xf0)==0xe0 ? 0x4e204420 : 0x6e204420) | ((op&3)<<22);
        } else if (bit) {
            unsigned sub=op==0x1ba ? field : (op>>3)&7;
            if (sub<4 || (lock && sub==4)) return false;
            i->kind=BIT;
            i->cc=sub;
            i->dst=rm;
            if (op==0x1ba) i->imm=take(r,1)&(size*8-1);
            else i->src=reg;
            i->load=mem;
            i->store=mem && sub!=4;
        } else if (op==0x170 && !small && (repeat || f2)) {
            i->kind=VECTOR;
            i->lanes=WORD_SHUFFLE;
            i->cc=repeat ? 4 : 0;
            i->imm=take(r,1);
            i->width=16;
            i->aligned=true;
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if ((op==0x17c && !repeat && (small || f2)) ||
                   (op==0x15b && !small && !repeat && !f2)) {
            i->kind=VECTOR;
            i->lanes=PACK_MATH;
            i->cc=small;
            i->neon=op==0x15b ? 0x4e21d800 : small ? 0x6e60d420 : 0x6e20d420; // scvtf / faddp
            i->width=16;
            i->aligned=true;
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (!repeat && !f2 && (op==0x112 || op==0x113 || op==0x116 || op==0x117)) {
            if (!mem && ((op&1) || small)) return false;
            i->kind=VECTOR;
            i->lanes=HALF;
            i->width=16;
            i->read=8;
            i->dst=reg;
            i->src=rm;
            i->imm=op>=0x116 ? 8 : 0;
            i->load=mem && !(op&1);
            i->store=mem && (op&1);
        } else if (!mem && ((op==0xd9 && (m<0xd0 || m==0xe0 || m==0xe1 || m==0xe8 || m==0xee)) ||
                   (op==0xdd && (m&0xf8)==0xd8) ||
                   ((op==0xdb || op==0xdf) && m>=0xe8 && m<0xf8) ||
                   ((op==0xda || op==0xdb) && m<0xe0))) {
            i->kind=X87_REG;
            i->imm=(op<<8)|m;
        } else if (mem && (((op==0xdb || op==0xdf) && field>=1 && field<=3) ||
                   (op==0xdd && field==1) || (op==0xdf && field==7))) {
            i->kind=X87_TRANSFER;
            i->store=true;
            i->cc=field==1 ? X87_FISTTP : field==2 ? X87_FIST : X87_FISTP;
            i->width=op==0xdd || field==7 ? 8 : op==0xdb ? 4 : 2;
        } else if (mem && ((op==0xdb && (!field || field==5 || field==7)) ||
                    (op==0xdf && field==5) ||
                    ((op==0xdd || op==0xd9) && (!field || field==2 || field==3)))) {
            i->kind=X87_TRANSFER;
            i->load=!field || field==5;
            i->store=!i->load;
            i->cc=i->load ? (((op==0xdb && !field) || (op==0xdf && field==5)) ? X87_INTEGER : X87_LOAD) :
                            (field==2 ? X87_STORE : X87_POP);
            i->width=(op==0xdd || (op==0xdf && field==5)) ? 8 : field>=5 ? 10 : 4;
        } else if ((op==0xd8 || op==0xdc || (op==0xde && !mem)) &&
                   (field==0 || field==1 || field>=4)) {
            i->kind=X87_ARITH;
            i->load=mem;
            i->width=op==0xdc ? 8 : 4;
            i->imm=(op<<8)|m;
        } else if (op==0xd9 && !small && mem && (field==5 || field==7)) {
            i->kind=X87_OP;
            i->width=2;
            i->load=(field==5);
            i->store=(field==7);
            i->imm=(op<<8)|m;
        } else if (((op==0xd8 || op==0xdc || op==0xde || (op==0xda && mem)) &&
                    (field<2 || field>=4)) ||
                   (op==0xd9 && !small && (mem ? field>=4 :
                    ((m>=0xe9 && m<=0xed) || m==0xf0 || m==0xf1 || m==0xf3 ||
                     m==0xf8 || m==0xf9 || m==0xfa || m>=0xfc))) ||
                   (op==0xdf && (m==0xe0 || (mem && (!field || field==5)))) ||
                   (op==0xdb && m==0xe3)) {
            i->kind=X87_OP;
            i->load=mem;
            i->imm=(op<<8)|m;
        } else if (!scalar && !repeat && !f2 && (op==0x15d || op==0x15f)) {
            i->kind=VECTOR;
            i->lanes=PACK_SELECT;
            i->width=16;
            i->aligned=true;
            i->cc=(small ? 2 : 0) | (op==0x15f ? 1 : 0);
            i->neon=1;
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (!scalar && !repeat && !f2 && op==0x15a) {
            i->kind=VECTOR;
            i->lanes=PACK_CAST;
            i->width=16;
            i->read=small ? 16 : 8;
            i->aligned=small;
            i->cc=small;
            i->neon=small ? 0x0e616800 : 0x0e617800; // fcvtn / fcvtl
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (!scalar && !small && !f2 && (op==0x152 || op==0x153)) {
            i->kind=VECTOR;
            i->lanes=PACK_RECIP;
            i->width=repeat ? 4 : 16;
            i->aligned=!repeat;
            i->cc=(op==0x152 ? 1 : 0);
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (!scalar && (op==0x152 || op==0x153 ||
                   ((op==0x17d || op==0x1d0) && small))) {
            i->kind=FP_HELPER;
        } else if (!scalar && (math || op==0x151)) {
            i->kind=VECTOR;
            i->lanes=PACK_MATH;
            i->width=16;
            i->cc=small;
            i->dst=reg;
            i->src=rm;
            i->load=mem;
            i->aligned=true;
            i->neon=op==0x158 ? 0x4e20d420 : op==0x15c ? 0x4ea0d420 :
                    op==0x159 ? 0x6e20dc20 : op==0x15e ? 0x6e20fc20 : 0x6ea1f800;
            if (small) i->neon|=1u<<22;
        } else if (small && !repeat && !mem && op>=0x171 && op<=0x173) {
            if (reg!=2 && reg!=6 && !(reg==4 && op!=0x173) &&
                !(op==0x173 && (reg==3 || reg==7))) return false;
            i->kind=VECTOR;
            i->lanes=PACK_SHIFT;
            i->src=i->dst=rm;
            i->width=16;
            i->cc=reg;
            i->imm=take(r,1);
            unsigned bits=16u<<(op-0x171);
            if (reg!=3 && reg!=7 && i->imm) {
                unsigned amount=i->imm;
                if (amount>=bits && reg!=4) i->neon=0x6e201c00; // eor v0,v0,v0
                else if (reg==6) i->neon=0x4f005400 | ((bits+amount)<<16);
                else {
                    if (amount>bits) amount=bits;
                    i->neon=(reg==2 ? 0x6f000400 : 0x4f000400) | ((2*bits-amount)<<16);
                }
            }
        } else if (small && !repeat && (op==0x1d7 || op==0x1c5 || op==0x1c4)) {
            if (mem && op!=0x1c4) return false;
            i->kind=VECTOR;
            i->lanes=op==0x1d7 ? BYTE_MASK : op==0x1c5 ? EXTRACT : INSERT;
            i->width=16;
            i->read=2;
            i->src=rm;
            i->dst=reg;
            i->load=mem;
            if (op!=0x1d7) i->imm=take(r,1)&7;
        } else if ((small && !repeat && (op==0x16e || op==0x17e || op==0x1d6)) ||
                   (repeat && !small && op==0x17e)) {
            bool reverse=small && op!=0x16e;
            i->kind=VECTOR;
            i->lanes=repeat || op==0x1d6 ? LOW_QUAD : reverse ? TO_GPR : FROM_GPR;
            i->width=16;
            i->read=i->lanes==LOW_QUAD || (rex&8) ? 8 : 4;
            i->src=reverse ? reg : rm;
            i->dst=reverse ? rm : reg;
            i->load=mem && !reverse;
            i->store=mem && reverse;
        } else if (op==0x150 && !mem && !repeat) {
            i->kind=VECTOR;
            i->lanes=FLOAT_MASK;
            i->width=16;
            i->cc=small;
            i->dst=reg;
            i->src=rm;
        } else if (op==0x1c2 && !scalar) {
            i->kind=VECTOR;
            i->lanes=PACK_COMPARE;
            i->width=16;
            i->aligned=true;
            i->cc=small;
            i->imm=take(r,1)&7;
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if ((op==0x1e6 && !small && repeat) || (op==0x112 && f2)) {
            i->kind=VECTOR;
            i->lanes=f2 ? DUP_DOUBLE : INT_DOUBLE;
            i->width=16;
            i->read=8;
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (op==0x1e6 && !repeat && (small || f2)) {
            i->kind=VECTOR;
            i->lanes=PACK_MATH;
            i->width=16;
            i->aligned=true;
            i->neon=small ? 0x4ee1b800 : 0x4e61a800; // fcvtzs / fcvtns v0.2d
            i->cc=3;
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (op==0x15b && (repeat!=small)) {
            i->kind=VECTOR;
            i->lanes=PACK_MATH;
            i->width=16;
            i->aligned=true;
            i->neon=repeat ? 0x4ea1b800 : 0x4e21a800; // fcvtzs / fcvtns v0.4s
            i->cc=2;
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (scalar && (op==0x12c || op==0x12d)) {
            i->kind=VECTOR;
            i->lanes=TO_INT;
            i->width=f2 ? 8 : 4;
            i->neon=(op==0x12c ? 0x1e380022 : 0x1e200022) |
                    (f2 ? 1u<<22 : 0) | (size==8 ? 1u<<31 : 0);
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (scalar && op==0x12a) {
            i->kind=VECTOR;
            i->lanes=FROM_INT;
            i->width=f2 ? 8 : 4;
            i->read=size;
            i->neon=0x1e220040 | (f2 ? 1u<<22 : 0) | (size==8 ? 1u<<31 : 0); // scvtf s0/d0,w2/x2
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (op==0x1bc || op==0x1bd) {
            i->kind=op==0x1bc ? BSF : BSR;
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if ((op==0xf6 || op==0xf7) && (op==0xf6 || size!=4) &&
                   (field==6 || (op==0xf7 && size==8 && field==7))) {
            i->kind=DIV_WIDE;
            if (op==0xf6) i->width=1;
            i->src=rm;
            i->load=mem;
            i->cc=field==7;
        } else if (op==0xf7 && size==4 && field>=6) {
            i->kind=field==6 ? DIV32 : IDIV32;
            i->src=rm;
            i->load=mem;
        } else if (op==0x12e || op==0x12f) {
            // UCOMIS[S/D] and COMIS[S/D] agree for ordered operands.
            i->kind=VECTOR;
            i->lanes=FP_COMPARE;
            i->width=i->read=small ? 8 : 4;
            i->neon=small ? 0x1e612000 : 0x1e212000; // fcmp d0,d1 or s0,s1
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (scalar) {
            bool reverse=op==0x111;
            i->kind=VECTOR;
            i->width=i->read=f2 ? 8 : 4;
            if (op==0x15a) {
                i->lanes=CAST_FP;
                i->neon=f2 ? 0x1e624020 : 0x1e22c020; // fcvt s0,d1 / d0,s1
            } else if (op==0x151) {
                i->neon=f2 ? 0x1e61c020 : 0x1e21c020; // fsqrt
            } else if (op==0x15d || op==0x15f) {
                i->lanes=FP_SELECT;
                i->neon=f2 ? 0x1e612000 : 0x1e212000;
                i->cc=op==0x15f;
            } else if (op==0x1c2) {
                i->lanes=CMP_MASK;
                i->neon=f2 ? 0x1e612000 : 0x1e212000;
                i->imm=take(r,1)&7;
            } else if (math) {
                // Scalar FADD, FMUL, FSUB and FDIV, with the upper XMM lanes intact.
                i->neon=op==0x158 ? 0x1e212800 : op==0x159 ? 0x1e210800 :
                        op==0x15c ? 0x1e213800 : 0x1e211800;
                if (f2) i->neon|=1u<<22;
            }
            i->load=mem && !reverse;
            i->store=mem && reverse;
            i->dst=reverse ? rm : reg;
            i->src=reverse ? reg : rm;
        } else if (op==0x1ae && !small && mem &&
                   ((wide && field<=1) || field==2 || field==3 || field==7)) {
            i->kind=FX_MEMORY;
            i->imm=field;
            if (field==2 || field==3) {
                i->width=4;
                i->load=(field==2);
                i->store=(field==3);
            }
        } else if (op==0x1ae && !small && (m==0xe8 || m==0xf0 || m==0xf8)) {
            // Same single-owner ordering as the interpreter. Never fold
            // memory forms (MXCSR, state save/restore, CLFLUSH) into fences.
            i->kind=FENCE;
            i->imm=field-5;
        } else if ((op&~9u)==0x1a4) {
            i->kind=op&8 ? SHRD : SHLD;
            i->variable=op&1;
            if (!i->variable) {
                i->imm=take(r,1)&(size==8 ? 63 : 31);
                if (!i->imm) return false;
            }
            i->load=i->store=mem;
            i->src=reg;
            i->dst=rm;
        } else if (op==0x86 || op==0x87) {
            if (!mem && lock) return false;
            i->kind=XCHG;
            i->dst=rm;
            i->src=reg;
            i->load=i->store=mem;
            if (op==0x86) i->width=1;
        } else if (op==0x8c && reg<6) {
            i->kind=SEG_READ;
            i->dst=rm;
            i->imm=reg;
            i->store=mem;
            if (mem) i->width=2;
        } else if (op==0x8e && field<6 && field!=1) {
            i->kind=SEG_LOAD;
            i->load=mem;
            i->src=rm;
            i->imm=field;
        } else if (!small && !gs && op==0x101 && wide && (m==0xc8 || m==0xc9)) {
            i->kind=MONITOR_WAIT;
            i->imm=m;
            i->cc=addr32;
        } else if (!small && !gs && (field==2 || field==3) &&
                   ((op==0x100 && wide) || (op==0x101 && mem))) {
            i->kind=TABLE_LOAD;
            i->imm=field+(op==0x101 ? 4 : 0);
            i->src=rm;
            i->load=mem;
        } else if (!small && !gs && op==0x122 && !mem && (reg==0 || reg==3 || reg==4)) {
            i->kind=CONTROL_WRITE;
            i->read=wide ? 8 : 4;
            i->src=rm;
            i->imm=reg;
        } else if (!small && !gs && op==0x120 && !mem && (reg==0 || (reg>=2 && reg<=4))) {
            i->kind=CONTROL_READ;
            i->width=wide ? 8 : 4;
            i->dst=rm;
            i->imm=reg;
        } else if (op==0x101 && !small && mem && field<2) {
            // Darwin commpage SGDT/SIDT, contiguous unaligned pseudo-descriptor.
            i->kind=DESCRIPTOR;
            i->cc=field;
            i->store=true;
            i->width=wide ? 10 : 6;
        } else if (wide && op==0x101 && m==0xf8 && !rex) {
            i->kind=SWAP_GS;
        } else if (exchange) {
            if (!mem) return false;
            i->kind=op<0x1c0 ? CMPXCHG : XADD;
            i->load=i->store=true;
            i->src=reg;
            if (!(op&1)) i->width=1;
        } else if ((op==0x11f && !field) || (op==0x118 && mem && field<4)) i->kind=NOP;
        else if (op==0x8d && mem) {
            i->kind=LEA;
            i->dst=reg;
            i->addr.gs=false;
        } else if (op==0x63 || op==0x1b6 || op==0x1b7 || op==0x1be || op==0x1bf ||
                   (op>=0x140 && op<0x150)) {
            if (op==0x63 && size!=8) return false;
            i->kind=op==0x63 || op>=0x1be ? EXTEND : op>=0x1b6 ? MOV : CMOV;
            i->cc=op&15;
            i->read=op==0x63 ? 4 : i->kind==CMOV ? size : 1+(op&1);
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if ((op<0x40 && (op&7)<4) || (op>=0x88 && op<=0x8b) || op==0x84 || op==0x85) {
            if (!(op&1)) i->width=1;
            i->kind=op<0x40 ? (Kind)(op>>3) : op>=0x88 ? MOV : TEST;
            i->dst=op&2 ? reg : rm;
            i->src=op&2 ? rm : reg;
            i->store=mem && !(op&2) && i->kind==MOV;
            i->load=mem && !i->store;
        } else if ((op==0xf7 || op==0xf6) && (field==4 || field==5)) {
            if (op==0xf6) i->width=1;
            i->kind=field==4 ? MUL_PAIR : IMUL_PAIR;
            i->src=rm;
            i->load=mem;
        } else if ((op==0xf6 || op==0xf7) && (field==2 || field==3)) {
            i->kind=field==2 ? INVERT : NEG;
            i->dst=i->src=rm;
            i->load=i->store=mem;
            if (op==0xf6) i->width=1;
        } else if (op==0x1c7 && mem && field==1) {
            i->kind=CMP_PAIR;
            i->width=size==8 ? 16 : 8;
            i->aligned=size==8;
            i->load=i->store=true;
        } else if (op==0xff && !small && field==6) {
            i->kind=mem ? PUSH_MEMORY : PUSH;
            i->width=stack;
            i->src=rm;
            i->load=mem;
            i->store=!mem;
        } else if (op==0xff && !small && (field==2 || field==4)) {
            i->kind=INDIRECT;
            i->call=field==2;
            i->src=rm;
            i->width=stack;
            i->load=mem;
        } else if (op==0x80 || op==0x81 || op==0x83 || op==0xf6 || op==0xf7 ||
                   op==0xc6 || op==0xc7) {
            if (op>=0xc6 && field) return false;
            i->kind=op>=0xf6 ? TEST : op>=0xc6 ? MOV : (Kind)field;
            if (!(op&1)) i->width=1;
            i->imm=op==0x83 ? (uint64_t)(int64_t)(int8_t)take(r,1) : immediate(r,i->width);
            i->dst=rm;
            i->store=mem && i->kind==MOV;
            i->load=mem && !i->store;
        } else if (op>=0x190 && op<0x1a0) {
            i->kind=SET;
            i->store=mem;
            i->cc=op&15;
            i->dst=rm;
            i->width=1;
        } else if ((op==0xff || op==0xfe) && field<=1) {
            i->kind=field ? DEC : INC;
            i->load=mem;
            if (op==0xfe) i->width=1;
            i->dst=rm;
            i->imm=1;
        } else if ((op==0xc0 || op==0xc1 || op==0xd0 || op==0xd1 || (op==0xd3 && size>=4) ||
                    ((op==0xd2 || op==0xd3) && field<=1)) &&
                   (field<=1 || field==4 || field==5 || field==7)) {
            i->kind=field==0 ? ROL : field==1 ? ROR : field==4 ? SHL : field==5 ? SHR : SAR;
            i->dst=rm;
            if (!(op&1)) i->width=1;
            if (op==0xd3 || op==0xd2) { i->variable=true; i->load=i->store=mem; }
            else {
                i->imm=(op>=0xd0 ? 1 : take(r,1)) & (i->width==8 ? 63 : 31);
                if (i->imm>=i->width*8) return false;
                // A zero-count memory shift still has to fault on a bad read.
                // One of a 32-bit register clears its upper half.
                if (!i->imm && !mem && i->width==4) { i->kind=MOV; i->src=rm; }
                else if (!i->imm) i->kind=mem ? PROBE_READ : NOP;
                i->load=mem;
                i->store=mem && i->imm;
            }
        } else if (op==0x1af || op==0x69 || op==0x6b) {
            if (op!=0x1af) {
                i->immediate_product=true;
                i->imm=op==0x6b ? (int8_t)take(r,1) : size==2 ? (int16_t)take(r,2) : (int32_t)take(r,4);
            }
            i->kind=IMUL;
            i->dst=reg;
            i->src=rm;
            i->load=mem;
        } else if (!small && !repeat && !f2 && !lock && op!=0x1c6 &&
                   (op>=0x160 || op==0x12a || op==0x12c || op==0x12d)) {
            if (!mmx(i,r,op,rex,m,reg,rm,mem)) return false;
        } else if (!vector(i,op,small,repeat,reg,rm,mem)) return false;
        else if (i->lanes==SHUFFLE || i->lanes==SHUFFLE_PAIR) i->imm=take(r,1);
        if (i->kind==FP_HELPER || (i->kind==VECTOR && (i->lanes==PACK_MATH ||
            i->lanes==PACK_SELECT || i->lanes==PACK_CAST ||
            i->lanes==PACK_COMPARE || (i->width<16 && i->neon && i->lanes!=ROUND_FP)))) {
            i->fp=op | (small<<9) | (repeat<<10) | (f2<<11) | ((rex&8)<<12) |
                  ((rm&15)<<16) | (reg<<20) | (mem<<24) | ((i->imm&7)<<25);
        }
    }
    if (r->failed || r->pos-start>15) return false;
    // A writable RAM hit already proves read permission and dirty state.
    // Keep read-modify-write indivisible and terminate after its store.
    if (i->load && i->dst==NONE && i->kind<=DEC && i->kind!=CMP && i->kind!=TEST)
        i->store=true;
    i->locked=lock || (i->kind==XCHG && i->store) || i->kind==CMP_PAIR;
    if (!i->read) i->read=i->width;
    // Without REX the four upper-byte registers alias bits 8..15.
    if (!rex && i->width==1 && i->dst>=4 && i->dst<8) i->dst+=HIGH_BYTE-4;
    if (!rex && i->read==1 && i->src>=4 && i->src<8) i->src+=HIGH_BYTE-4;
    i->next=pc+r->pos;
    if (relative) i->addr.disp+=i->next;
    if (!wide) i->next=(uint32_t)i->next;
    return true;
}

static void compare_pair(X86System *s,uint8_t *ram,unsigned width)
{
    uint64_t *g=s->frame.gpr;
    if (s->smp) {
        bool match;
        if (width==16) {
            __uint128_t exp128=((__uint128_t)g[2]<<64)|g[0];
            __uint128_t new128=((__uint128_t)g[1]<<64)|g[3];
            match=__atomic_compare_exchange_n((__uint128_t *)ram,&exp128,new128,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);
            if (!match) { g[0]=(uint64_t)exp128; g[2]=(uint64_t)(exp128>>64); }
        } else if (!((uintptr_t)ram&7)) {
            uint64_t exp64=(g[2]<<32)|(uint32_t)g[0];
            uint64_t new64=(g[1]<<32)|(uint32_t)g[3];
            match=__atomic_compare_exchange_n((uint64_t *)ram,&exp64,new64,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);
            if (!match) { g[0]=(uint32_t)exp64; g[2]=exp64>>32; }
        } else {
            os_unfair_lock_lock(&s->smp->platform_lock);
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            uint64_t cur=0;
            memcpy(&cur,ram,8);
            uint64_t exp64=(g[2]<<32)|(uint32_t)g[0];
            match=(cur==exp64);
            if (match) {
                uint64_t new64=(g[1]<<32)|(uint32_t)g[3];
                memcpy(ram,&new64,8);
            } else { g[0]=(uint32_t)cur; g[2]=cur>>32; }
            __atomic_thread_fence(__ATOMIC_SEQ_CST);
            os_unfair_lock_unlock(&s->smp->platform_lock);
        }
        s->frame.rflags=(s->frame.rflags & ~(uint64_t)ZF) | (match ? ZF : 0);
        return;
    }
    uint64_t pair[2]={0};
    memcpy(pair,ram,width);
    bool match;
    if (width==16) {
        match=pair[0]==g[0] && pair[1]==g[2];
        if (match) { pair[0]=g[3]; pair[1]=g[1]; }
        else { g[0]=pair[0]; g[2]=pair[1]; }
    } else {
        match=pair[0]==((g[2]<<32)|(uint32_t)g[0]);
        if (match) pair[0]=(g[1]<<32)|(uint32_t)g[3];
        else { g[0]=(uint32_t)pair[0]; g[2]=pair[0]>>32; }
    }
    memcpy(ram,pair,width);
    s->frame.rflags=(s->frame.rflags & ~(uint64_t)ZF) | (match ? ZF : 0);
}

// Slice-local direct-mapped software TLB. Invalid sentinel for slot i is
// ((i ^ 1) << 12), which can never match any VA hashing to slot i because
// (va - tag) <= 4096 - w iff (va & ~4095) == tag && (va & 4095) <= 4096 - w.
typedef struct {
    uint64_t tag;
    uint8_t *host;
} TLBEntry;

typedef struct {
    TLBEntry entries[TLB_SIZE];
    uint16_t dirty[DIRTY_CAP];
    unsigned dirty_count;
} FastTLB;

typedef struct {
    uint64_t pc;
    void *entry;
} JumpSlot;

typedef struct {
    JumpSlot slots[L1_JC_SIZE];
    bool dirty;
} FastL1JC;

typedef struct {
    JumpSlot way[2];
} JumpSet;

typedef struct {
    JumpSet sets[L2_JC_SETS];
    uint16_t dirty[L2_JC_DIRTY_CAP];
    unsigned dirty_count;
} FastL2JC;

typedef struct {
    uint64_t vpn;
    const uint8_t *page;
    uint32_t gen;
} FetchEntry;

static inline uint64_t l1_jc_invalid_pc(unsigned idx) { return (uint64_t)(idx^1u); }
static inline uint64_t l2_jc_invalid_pc(unsigned idx) { return (uint64_t)(idx^1u); }

static void l1_jc_init(FastL1JC *jc)
{
    for (unsigned i=0;i<L1_JC_SIZE;i++)
        jc->slots[i]=(JumpSlot){.pc=l1_jc_invalid_pc(i),.entry=NULL};
    jc->dirty=false;
}

static inline void l1_jc_flush(FastL1JC *jc)
{
    if (!jc->dirty) return;
    for (unsigned i=0;i<L1_JC_SIZE;i++) jc->slots[i].pc=l1_jc_invalid_pc(i);
    jc->dirty=false;
}

static void l2_jc_init(FastL2JC *jc)
{
    for (unsigned i=0;i<L2_JC_SETS;i++) {
        jc->sets[i].way[0]=(JumpSlot){.pc=l2_jc_invalid_pc(i),.entry=NULL};
        jc->sets[i].way[1]=(JumpSlot){.pc=l2_jc_invalid_pc(i),.entry=NULL};
    }
    jc->dirty_count=0;
}

static inline void l2_jc_flush(FastL2JC *jc)
{
    unsigned n=jc->dirty_count;
    if (!n) return;
    if (n<=L2_JC_DIRTY_CAP) {
        for (unsigned k=0;k<n;k++) {
            unsigned idx=jc->dirty[k];
            uint64_t inv=l2_jc_invalid_pc(idx);
            jc->sets[idx].way[0].pc=inv;
            jc->sets[idx].way[1].pc=inv;
        }
    } else {
        for (unsigned i=0;i<L2_JC_SETS;i++) {
            uint64_t inv=l2_jc_invalid_pc(i);
            jc->sets[i].way[0].pc=inv;
            jc->sets[i].way[1].pc=inv;
        }
    }
    jc->dirty_count=0;
}

static inline void jc_insert(FastL1JC *l1, FastL2JC *l2, uint64_t pc, void *entry)
{
    unsigned idx1=(unsigned)((pc^(pc>>L1_JC_BITS))&L1_JC_MASK);
    l1->slots[idx1]=(JumpSlot){.pc=pc,.entry=entry};
    l1->dirty=true;
    unsigned idx2=(unsigned)((pc^(pc>>L2_JC_SET_BITS))&L2_JC_MASK);
    JumpSet *set=&l2->sets[idx2];
    if (set->way[0].pc==pc) { set->way[0].entry=entry; return; }
    if (set->way[0].pc==l2_jc_invalid_pc(idx2)) {
        if (l2->dirty_count<L2_JC_DIRTY_CAP) l2->dirty[l2->dirty_count++]=(uint16_t)idx2;
        else l2->dirty_count=L2_JC_DIRTY_CAP+1;
        set->way[0]=(JumpSlot){.pc=pc,.entry=entry};
        return;
    }
    set->way[1]=set->way[0];
    set->way[0]=(JumpSlot){.pc=pc,.entry=entry};
}

static inline void *l2_jc_lookup(const FastL2JC *l2, uint64_t pc)
{
    unsigned idx=(unsigned)((pc^(pc>>L2_JC_SET_BITS))&L2_JC_MASK);
    const JumpSet *set=&l2->sets[idx];
    if (set->way[0].pc==pc) return set->way[0].entry;
    if (set->way[1].pc==pc) return set->way[1].entry;
    return NULL;
}

static inline PT_NO_SIMD uint64_t tlb_invalid_tag(unsigned idx)
{
    return (uint64_t)(idx^1u)<<12;
}

static void tlb_init(FastTLB *t)
{
    for (unsigned i=0;i<TLB_SIZE;i++) {
        t->entries[i].tag=tlb_invalid_tag(i);
        t->entries[i].host=NULL;
    }
    t->dirty_count=0;
}

static inline PT_NO_SIMD void tlb_flush(FastTLB *t)
{
    unsigned n=t->dirty_count;
    if (!n) return;
    if (n<=DIRTY_CAP) {
        for (unsigned k=0;k<n;k++) {
            unsigned idx=t->dirty[k];
            t->entries[idx].tag=tlb_invalid_tag(idx);
        }
    } else {
        for (unsigned i=0;i<TLB_SIZE;i++) t->entries[i].tag=tlb_invalid_tag(i);
    }
    t->dirty_count=0;
}

// The page-table entry with this index, in whichever table, no longer maps
// this host page. The index is the low bits of the page number, which leaves
// a few places where a translation that came from it can be.
static inline PT_NO_SIMD void tlb_drop_entry(FastTLB *t, unsigned index, const uint8_t *host_page)
{
    if (!t->dirty_count) return;
    for (unsigned idx=index&511u;idx<TLB_SIZE;idx+=512)
        if (t->entries[idx].host==host_page) t->entries[idx].tag=tlb_invalid_tag(idx);
}

static inline PT_NO_SIMD void tlb_insert(FastTLB *t, uint64_t va_page, uint8_t *host_page)
{
    unsigned idx=(va_page>>12)&TLB_MASK;
    if (t->entries[idx].tag==tlb_invalid_tag(idx)) {
        if (t->dirty_count<DIRTY_CAP) t->dirty[t->dirty_count++]=(uint16_t)idx;
        else t->dirty_count=DIRTY_CAP+1;
    }
    t->entries[idx].tag=va_page;
    t->entries[idx].host=host_page;
}

// Private to one dispatch slice. Reads cannot update page-table bits
// on this path. write_tlb excludes physical pages marked ROLE_CODE or ROLE_PT.
typedef struct Slice Slice;
struct Slice {
    TLBEntry *read_tlb;      // offset 0
    TLBEntry *write_tlb;     // offset 8
    JumpSlot *jump_cache;    // offset 16 (L1 64 KiB 1-way)
    const void *helpers;     // offset 24
    uint64_t ticks_end;      // offset 32
    int64_t remaining;       // offset 40
    uint64_t saved_lr;       // offset 48
    uint64_t tmp;            // offset 56
    const void *exit_block;  // offset 64
    uint32_t exit_reason;    // offset 72
    uint32_t exit_ins;       // offset 76
    uint64_t fl_a;           // offset 80
    uint64_t fl_b;           // offset 88
    uint64_t fl_res;         // offset 96
    uint64_t fl_op;          // offset 104: 0=clean, else (cls<<2)|ctz(w)
    JumpSet *l2_jc;          // offset 112 (L2 32K-slot 2-way)
    uint8_t xmm_mode;        // offset 120: 0=none, 1=XMM0..7 (32-bit), 2=XMM0..15 (64-bit)
    uint64_t tlb_tag;        // offset 128: last TLB-filled va_page (or 1<<48 if uncacheable)
    uint8_t *tlb_host;       // offset 136: last TLB-filled host_page (or ptr if uncacheable)
    uint64_t stack_tlb_tag;  // offset 144: persistent cross-block stack write_tlb tag (or 1<<48)
    uint8_t *stack_tlb_host; // offset 152: persistent cross-block stack write_tlb host_page
    uint32_t fpcr;           // offset 160: nonzero while the guest flushes subnormals (sse_fpcr)
    uint32_t daz;            // offset 164: nonzero while it reads them as zero
    X86DBT *dbt;
    X86Memory *mem;
    uint8_t *written;
    uint64_t missed_va;
    uint64_t sens_pfn, sens_old_pte;
    uint8_t *sens_pte_ptr;
    uint16_t sens_off;
    uint8_t sens_role, sens_len;
    uint8_t sens_old_bytes[16];
    bool recovery, rmw, invert, vector_access, special_read, special_store;
    bool sensitive_retry, sens_active, written_sensitive, device_fallback;
    unsigned device_store;
    unsigned split;
    X86Operand operand;
    X86Step failure;
    _Alignas(16) uint8_t scratch[16];
    // Pages of code or page tables that a store went to, whole or in part,
    // without passing slice_ram_miss (written is not set for them).
    uint32_t touched[2], touched_n;
    // What a recovery step stored to, for the peers: they hear of it afterwards.
    struct { uint64_t pa; unsigned len; } stored[4];
    unsigned stored_n;
};

_Static_assert(offsetof(Slice,read_tlb)==0 && offsetof(Slice,write_tlb)==8 &&
               offsetof(Slice,jump_cache)==16 && offsetof(Slice,helpers)==24 &&
               offsetof(Slice,ticks_end)==32 && offsetof(Slice,remaining)==40 &&
               offsetof(Slice,saved_lr)==48 && offsetof(Slice,tmp)==56 &&
               offsetof(Slice,exit_block)==64 && offsetof(Slice,exit_reason)==72 &&
               offsetof(Slice,exit_ins)==76 && offsetof(Slice,fl_a)==80 &&
               offsetof(Slice,fl_b)==88 && offsetof(Slice,fl_res)==96 &&
               offsetof(Slice,fl_op)==104 && offsetof(Slice,l2_jc)==112 &&
               offsetof(Slice,xmm_mode)==120 && offsetof(Slice,tlb_tag)==128 &&
               offsetof(Slice,tlb_host)==136 && offsetof(Slice,stack_tlb_tag)==144 &&
               offsetof(Slice,stack_tlb_host)==152 && offsetof(Slice,fpcr)==160 &&
               offsetof(Slice,daz)==164,
               "Slice fixed layout offsets must match JIT trampoline");

static void flush_lazy_flags(X86System *s, Slice *slice)
{
    uint32_t op=(uint32_t)slice->fl_op;
    slice->fl_op=0;
    unsigned w=1u<<(op&3u);
    unsigned cls=op>>2;
    if (cls==1) {
        uint64_t sign=UINT64_C(1)<<(w*8-1);
        uint64_t res=slice->fl_res&(sign|(sign-1));
        s->frame.rflags=(s->frame.rflags&~(uint64_t)(CF|PF|AF|ZF|SF|OF)) |
            (__builtin_parity((uint8_t)res) ? 0 : PF) | (res ? 0 : ZF) |
            ((res&sign) ? SF : 0);
    } else if (cls==8) {
        uint64_t sign=UINT64_C(1)<<(w*8-1);
        uint64_t res=slice->fl_res&(sign|(sign-1));
        uint64_t cf=(slice->fl_a>>slice->fl_b)&1u;
        uint64_t of=((slice->fl_a^res)&sign) ? OF : 0;
        s->frame.rflags=(s->frame.rflags&~(uint64_t)(CF|PF|AF|ZF|SF|OF)) |
            cf | (__builtin_parity((uint8_t)res) ? 0 : PF) | (res ? 0 : ZF) |
            ((res&sign) ? SF : 0) | of;
    } else {
        uint64_t old_cf=s->frame.rflags&CF;
        uint64_t next=arithmetic_flags(s->frame.rflags,slice->fl_a,slice->fl_b,
                                       slice->fl_res,w,(cls&1)!=0);
        if (cls>=4) next=(next&~(uint64_t)CF)|old_cf;
        s->frame.rflags=next;
    }
}

static PT_NO_SIMD uint8_t *slice_ram_miss(Slice *slice, X86System *s, uint64_t va, unsigned w, unsigned flags);
static bool is_sensitive_pfn(const X86DBT *c, uint64_t pfn);
static bool slice_x87_op(X86System *s, X86Memory *mem, uint64_t va, uint32_t op, X86Step *failure);
static bool slice_fx(X86System *s, X86Memory *mem, uint64_t va, unsigned kind, X86Step *failure);
static bool slice_sw_trap(X86System *s, X86Memory *mem, unsigned vector, uint64_t next, Slice *slice);

#ifdef PT_XNU_PRIMARY
static inline bool dbt_bus_video(const X86System *s, uint64_t pa, void *buf, unsigned n, bool store)
{
    if (s->smp) os_unfair_lock_lock(&s->smp->platform_lock);
    bool ok=s->bus->video(s->bus,pa,buf,n,store);
    if (s->smp) os_unfair_lock_unlock(&s->smp->platform_lock);
    return ok;
}
#endif

static uint8_t *slice_ram(Slice *slice,X86System *s,uint64_t va,unsigned w,bool store)
{
    if (slice->recovery && (s->cr0&0x80000000)) {
        // A/D updates can alias the instruction or page tables. This entry
        // retires just one instruction and never reuses a fetch mapping.
        if (!w || w>16) return NULL;
        slice->missed_va=va;
        // The reference issues the read first. A missing copy-on-write
        // page can fault once for reading and again for write protection.
        if (store && slice->rmw) {
            X86Operand src=x86_operand(slice->mem,va,w,X86_READ,(s->segment[1]&3)==3);
            if (src.status==X86_FALLBACK && slice->invert && (va&4095)<=4096-w) {
                // NOT updates no flags. Stage the new word until the bus
                // accepts the write, leaving the CPU restartable.
                uint64_t v;
                if (x86_block_data(s,slice->mem,va,w,&v,false).status) return NULL;
                memcpy(slice->scratch,&v,w);
                slice->device_store=w;
                return slice->scratch;
            }
            if (src.status!=X86_MAPPED) { slice->operand=src; return NULL; }
        }
        X86Operand m=x86_operand(slice->mem,va,w,store ? X86_WRITE : X86_READ,
                                 (s->segment[1]&3)==3);
#ifdef PT_XNU_PRIMARY
        if (m.status==X86_FALLBACK && slice->vector_access && s->bus && s->bus->video &&
            (va&4095)<=4096-w) {
            if (store) {
                slice->device_store=w;
                return slice->scratch;
            }
            X86Walk video=x86_video_walk(slice->mem,va,X86_READ,(s->segment[1]&3)==3);
            if (video.status==X86_MAPPED && dbt_bus_video(s,video.physical,slice->scratch,w,false))
                return slice->scratch;
        }
#endif
        if (m.status==X86_FALLBACK && w<=8 && (va&4095)<=4096-w) {
            if (store && slice->special_store) {
                slice->device_store=w;
                return slice->scratch;
            }
            if (!store && slice->special_read) {
                uint64_t v;
                if (x86_block_data(s,slice->mem,va,w,&v,false).status) return NULL;
                memcpy(slice->scratch,&v,w);
                return slice->scratch;
            }
        }
        if (m.status!=X86_MAPPED) { slice->operand=m; return NULL; }
        if (store && s->monitor_armed) {
            for (unsigned j=0;j<(m.first_bytes<w ? 2u : 1u);j++)
                if (m.physical[j]<s->monitored_line+64 &&
                    m.physical[j]+(j ? w-m.first_bytes : m.first_bytes)>s->monitored_line)
                    s->monitor_armed=false;
        }
        if (store && s->smp) {
            for (unsigned j=0;j<(m.first_bytes<w ? 2u : 1u);j++) {
                if (slice->stored_n==4) { // an earlier store has landed by now
                    x86_smp_notify_write(s->smp,s->apic_id,slice->stored[0].pa,slice->stored[0].len);
                    memmove(slice->stored,slice->stored+1,3*sizeof *slice->stored);
                    slice->stored_n=3;
                }
                slice->stored[slice->stored_n].pa=m.physical[j];
                slice->stored[slice->stored_n++].len=j ? w-m.first_bytes : m.first_bytes;
            }
        }
        if (store) {
            slice->touched_n=0;
            for (unsigned j=0;j<(m.first_bytes<w ? 2u : 1u);j++)
                if (is_sensitive_pfn(slice->dbt,m.physical[j]>>12)) {
                    slice->written_sensitive=true;
                    slice->touched[slice->touched_n++]=(uint32_t)(m.physical[j]>>12);
                }
        }
        uint8_t *first=slice->mem->ram+m.physical[0];
        if (m.first_bytes==w) return first;
        memcpy(slice->scratch,first,m.first_bytes);
        memcpy(slice->scratch+m.first_bytes,slice->mem->ram+m.physical[1],w-m.first_bytes);
        if (store) {
            slice->operand=m;
            slice->split=w;
        }
        return slice->scratch;
    }
    return slice_ram_miss(slice,s,va,w,(store ? 1u : 0u)|2u);
}

static uint8_t *aligned_ram(Slice *slice,X86System *s,uint64_t va,unsigned w,bool store)
{
    return va&15 ? NULL : slice_ram(slice,s,va,w,store);
}

// Check the guest branch target and the stack before committing either.
static uint8_t *call_stack(Slice *slice, X86System *s, uint64_t target)
{
    if (!canonical(target)) return NULL;
    unsigned w=s->code64 ? 8 : 4;
    uint64_t sp=s->frame.gpr[SP]-w;
    uint64_t va=s->code64 ? sp : (uint32_t)sp;
    if (!slice->recovery && slice->write_tlb) {
        TLBEntry *e=&slice->write_tlb[(va>>12)&TLB_MASK];
        uint64_t off=va-e->tag;
        if (off<=4096-w) return e->host+off;
    }
    return slice_ram(slice,s,va,w,true);
}

// ARM64 lacks a 128-by-64 divide instruction. Keep all quotient and
// remainder checks ahead of the first guest register write.
static bool divide_pair(X86System *s, uint64_t divisor, unsigned width, bool sign)
{
    if (!divisor) return false;
    uint64_t *g=s->frame.gpr;
    if (width==8) {
        __uint128_t bits=((__uint128_t)g[2]<<64)|g[0];
        if (sign) {
            if (divisor==UINT64_MAX && bits==((__uint128_t)1<<127)) return false;
            __int128 dividend=(__int128)bits;
            __int128 q=dividend/(int64_t)divisor;
            if (q<INT64_MIN || q>INT64_MAX) return false;
            g[0]=(uint64_t)q;
            g[2]=(uint64_t)(dividend%(int64_t)divisor);
        } else {
            if (g[2]>=divisor) return false;
            g[0]=bits/divisor;
            g[2]=bits%divisor;
        }
    } else {
        uint32_t dividend=(uint16_t)g[0];
        if (width==2) dividend|=(uint32_t)g[2]<<16;
        unsigned q=dividend/(unsigned)divisor, r=dividend%(unsigned)divisor;
        if (q>width_mask(width)) return false;
        if (width==1) q|=r<<8;
        else g[2]=(g[2]&~UINT64_C(65535))|r;
        g[0]=(g[0]&~UINT64_C(65535))|q;
    }
    return true;
}

// Terminal transfers between XNU and native or compatibility tasks.
// Validate the complete transition before committing any guest state.
static bool syscall_gate(X86System *s, uint64_t next, Kind gate)
{
    if (gate==SYSENTER32 || gate==SYSEXIT32) {
        uint16_t cs=s->sysenter[0]&0xfffc;
        if (!cs) return false;
        if (gate==SYSENTER32) {
            if (!(s->efer&1024) || !canonical(s->sysenter[1]) || !canonical(s->sysenter[2]))
                return false;
            s->code64=true;
            s->segment[1]=cs;
            s->segment[2]=cs+8;
            s->frame.gpr[SP]=s->sysenter[1];
            s->frame.rflags&=~UINT64_C(0x30200);
            s->frame.rip=s->sysenter[2];
        } else {
            s->code64=false;
            s->segment[1]=(cs+16)|3;
            s->segment[2]=(cs+24)|3;
            s->frame.gpr[SP]=(uint32_t)s->frame.gpr[1];
            s->frame.rip=(uint32_t)s->frame.gpr[2];
        }
        return true;
    }
    if (!(s->efer&1)) return false;
    uint64_t *g=s->frame.gpr;
    if (gate==SYSRET64) {
        if (!canonical(g[1]) || (g[11]&0x40100)) return false;
        uint16_t base=(s->star>>48)|3;
        s->segment[1]=base+16;
        s->segment[2]=base+8;
        s->frame.rflags=(g[11]&0x203ed5)|2;
        s->frame.rip=g[1];
    } else {
        uint16_t cs=(s->star>>32)&0xfffc;
        if (!cs || !canonical(s->lstar)) return false;
        g[1]=next;
        g[11]=s->frame.rflags&~UINT64_C(65536);
        s->frame.rflags=(g[11]&~s->sfmask)|2;
        s->segment[1]=cs;
        s->segment[2]=cs+8;
        s->frame.rip=s->lstar;
    }
    return true;
}

// Keep the 80-bit register payload intact. No conversion through host
// double, including compares of adjacent extended-precision values.
static bool x87_nan_trace;

static PT_NO_SIMD bool stack_register(X86System *s, unsigned encoding)
{
    if (!s->fpu_initialized || (s->cr0&12)) return false;
    unsigned op=encoding>>8, m=encoding&255;
    if (s->fast_x87 && (op==0xda || op==0xdb) && m<0xe0) {
        unsigned top=(s->fsw>>11)&7, src=(top+m)&7;
        if (!(s->ftw&(1u<<top)) || !(s->ftw&(1u<<src))) return false;
        static const unsigned masks[]={1,64,65,4};
        if (!!(s->frame.rflags&masks[(m>>3)&3]) != (op==0xdb)) {
            if (s->st_fp64_mask&(1u<<src)) {
                s->st_fp64[top]=s->st_fp64[src];
                s->st_fp64_mask|=(uint8_t)(1u<<top);
            } else {
                memmove(s->st[top],s->st[src],10);
                s->st_fp64_mask&=(uint8_t)~(1u<<top);
            }
        }
        return true;
    }
    x86_x87_sync(s);
    unsigned top=(s->fsw>>11)&7, src=(top+encoding)&7;
    uint8_t *a=s->st[top], *b=s->st[src];
    if (op==0xd9 && (m<0xc8 || m==0xe8 || m==0xee)) {
        unsigned dst=(top+7)&7;
        if (s->ftw&(1u<<dst)) return false;
        if (m<0xc8) {
            if (!(s->ftw&(1u<<src))) return false;
            memcpy(s->st[dst],b,10);
        } else {
            memset(s->st[dst],0,10);
            if (m==0xe8) {
                s->st[dst][7]=128;
                s->st[dst][8]=255;
                s->st[dst][9]=63;
            }
        }
        s->ftw|=1u<<dst;
        s->fsw=(s->fsw&~0x3800)|(dst<<11);
        return true;
    }
    if (!(s->ftw&(1u<<top))) return false;
    if (op==0xdd) {
        memmove(b,a,10);
        s->ftw|=1u<<src;
    } else if (op==0xd9 && m>=0xe0) {
        a[9]=m==0xe0 ? a[9]^128 : a[9]&127;
        return true;
    } else {
        if (!(s->ftw&(1u<<src))) return false;
        if (op==0xd9) {
            uint8_t tmp[10];
            memcpy(tmp,a,10);
            memmove(a,b,10);
            memcpy(b,tmp,10);
            return true;
        }
        if (m<0xe0) {
            static const unsigned masks[]={1,64,65,4};
            if (!!(s->frame.rflags&masks[(m>>3)&3]) != (op==0xdb)) memmove(a,b,10);
            return true;
        }
        uint64_t x,y;
        uint16_t ex,ey;
        memcpy(&x,a,8); memcpy(&y,b,8);
        memcpy(&ex,a+8,2); memcpy(&ey,b+8,2);
        // Infinities order like any other value. A NaN compares unordered
        // (ZF, PF and CF set); FCOMI flags any NaN as invalid, FUCOMI only a
        // signalling one. Same rules as the interpreter, which would
        // otherwise take every NaN compare as a precise step.
        bool nan_x=(ex&32767)==32767 && (x<<1), nan_y=(ey&32767)==32767 && (y<<1);
        bool unordered=nan_x || nan_y;
        if (unordered && x87_nan_trace) return false;
        if (unordered) {
            bool signalling=(nan_x && !(x&(UINT64_C(1)<<62))) || (nan_y && !(y&(UINT64_C(1)<<62)));
            if ((m&0xf8)==0xf0 || signalling) {
                if (!(s->fcw&1)) return false;
                s->fsw|=1;
            }
        }
        bool equal=(!x && !y) || (ex==ey && x==y);
        bool less=(ex^ey)&32768 ? ex>>15 : ((ex==ey ? x<y : ex<ey) ^ (ex>>15));
        s->frame.rflags=(s->frame.rflags&~UINT64_C(0x8d5))|(unordered ? 0x45 : equal ? 64 : less ? 1 : 0);
        if (op!=0xdf) return true;
    }
    s->ftw&=~(1u<<top);
    s->fsw=(s->fsw&~0x3800)|(((top+1)&7)<<11);
    return true;
}

// These writes terminate the slice, so neither a cached translation nor
// a SIMD permission check can outlive a change to the guest controls.
static uint64_t helper_rdtsc(const X86System *s)
{
    return s->smp ? x86_smp_now_ticks(s->smp) : s->ticks;
}

static void flush_all_banks_smp(X86DBT *c, uint64_t tlb_flushes);

static bool write_control(X86System *s, Slice *slice, uint64_t value, unsigned reg)
{
    if (reg==3) {
        if ((value&4095) || value>=slice->mem->size) return false;
        slice->mem->cr3=value;
        s->cr3_writes++;
        s->tlb_flushes++;
        if (s->smp && slice->dbt) {
            if (s->smp->ncpu>1) flush_all_banks_smp(slice->dbt,s->tlb_flushes); // see run_blocks
            slice->written_sensitive=true;
        }
    } else if (reg==4) {
        if ((value&~UINT64_C(0x7ff)) || ((s->cr0&0x80000000) && !(value&32))) return false;
        s->cr4=value;
        s->tlb_flushes++;
        if (s->smp && slice->dbt) {
            if (s->smp->ncpu>1) flush_all_banks_smp(slice->dbt,s->tlb_flushes); // see run_blocks
            slice->written_sensitive=true;
        }
    } else {
        if ((value&~UINT64_C(0xe005003f)) || (value&0x80010001)!=0x80010001 ||
            !(s->cr4&32) || !(s->efer&0x100)) return false;
        s->cr0=value;
        s->efer|=0x400;
        s->tlb_flushes++;
        if (s->smp && slice->dbt) {
            if (s->smp->ncpu>1) flush_all_banks_smp(slice->dbt,s->tlb_flushes); // see run_blocks
            slice->written_sensitive=true;
        }
    }
    return true;
}

// SSE4.1 ROUND, using the IEEE representation to preserve signed zeros,
// NaN payloads and per-instruction rounding independently of host FPCR.
static bool round_lanes(X86System *s, const uint8_t *src, unsigned dst, unsigned control)
{
    unsigned width=(control&256) ? 8 : 4, length=(control&512) ? width : 16;
    unsigned fraction=width==8 ? 52 : 23, bias=width==8 ? 1023 : 127;
    unsigned mode=((control&4) ? s->mxcsr>>13 : control)&3;
    uint64_t sign=UINT64_C(1)<<(width*8-1), one=(uint64_t)bias<<fraction;
    unsigned raised=0;
    uint8_t result[16];
    for (unsigned j=0;j<length;j+=width) {
        uint64_t bits=0;
        memcpy(&bits,src+j,width);
        uint64_t mag=bits&~sign;
        unsigned exponent=mag>>fraction;
        if (exponent==2*bias+1) {
            uint64_t quiet=UINT64_C(1)<<(fraction-1);
            if ((mag&(quiet-1)) && !(mag&quiet)) {
                raised|=1;
                mag|=quiet;
            }
        } else if (!exponent && (s->mxcsr&64)) mag=0;
        else if (mag && exponent<bias+fraction) {
            bool away=mode==((bits&sign) ? 1u : 2u);
            if (exponent<bias) {
                uint64_t half=(uint64_t)(bias-1)<<fraction;
                mag=(away || (!mode && mag>half)) ? one : 0;
                if (!(control&8)) raised|=32;
            } else {
                uint64_t unit=UINT64_C(1)<<(bias+fraction-exponent);
                uint64_t rem=mag&(unit-1);
                mag-=rem;
                if (rem && !(control&8)) raised|=32;
                if ((away && rem) || (!mode && (rem>unit/2 || (rem==unit/2 && (mag&unit)))))
                    mag+=unit;
            }
        }
        bits=(bits&sign)|mag;
        memcpy(result+j,&bits,width);
    }
    if (raised&~(s->mxcsr>>7)) return false;
    s->mxcsr|=raised;
    memcpy(s->xmm[dst],result,length);
    return true;
}

// Flush-to-zero (MXCSR.FTZ) and denormals-are-zero (DAZ) run translated code
// under an FPCR with the same meaning. Audio code sets both on its threads:
// every filter and mixer in Core Audio runs this way. With FEAT_AFP,
// FPCR.AH gives the x86 rules exactly (FZ flushes results after rounding, FIZ
// flushes inputs, separately). An older core has one bit for both, tests
// the result before rounding and does not report Inexact with Underflow:
// only used when the guest asks for both. Returns false when MXCSR has no FPCR
// that matches (another rounding mode): those instructions are interpreted.
// The fast x87 path computes in the same mode, so a subnormal double there
// reads as zero while the guest has these set.
#define FPCR_FIZ 1u
#define FPCR_AH 2u
#define FPCR_FZ (1u<<24)
static bool sse_fpcr(uint32_t mxcsr, uint32_t *fpcr)
{
    static _Atomic int afp;
    int have=atomic_load_explicit(&afp,memory_order_relaxed);
    if (!have) {
        int value=0;
        size_t size=sizeof value;
        have=!sysctlbyname("hw.optional.arm.FEAT_AFP",&value,&size,NULL,0) && value ? 2 : 1;
        atomic_store_explicit(&afp,have,memory_order_relaxed);
    }
    *fpcr=0;
    if (!(mxcsr&0xe040)) return true;
    if (mxcsr&0x6000) return false;
    if (have==2) {
        *fpcr=FPCR_AH | (mxcsr&0x8000 ? FPCR_FZ : 0) | (mxcsr&0x40 ? FPCR_FIZ : 0);
        return true;
    }
    *fpcr=FPCR_FZ;
    return (mxcsr&0x8040)==0x8040;
}

#ifdef PT_X86_HVF
// The hypervisor path takes the other rounding modes too: 2007 games switch
// to rounding toward zero around the loop that moves a model's vertices. x87
// instructions, which round by their own control word, are kept out of blocks
// for those (see compile_hvf). FPCR.RMode has up and down the other way round.
static bool hvf_fpcr(uint32_t mxcsr, uint32_t *fpcr)
{
    if (!sse_fpcr(mxcsr&~0x6000u,fpcr)) return false;
    *fpcr|=(mxcsr&0x2000)<<10 | (mxcsr&0x4000)<<8;
    return true;
}
#endif

// Collect what translated code raised. A flushed result is always inexact.
static inline void sse_raise(X86System *s, uint64_t fpsr)
{
    s->mxcsr|=(uint32_t)((fpsr&0x1eu)<<1);
    if ((fpsr&8) && (s->mxcsr&0x8000)) s->mxcsr|=0x20;
}

typedef struct {
    __typeof__(&round_lanes) round;
    __typeof__(&write_control) control;
    __typeof__(&stack_register) stack_reg;
    __typeof__(&x86_block_cpuid) cpuid;
    __typeof__(&x86_block_far_return) far_return;
    __typeof__(&x86_block_table) table;
    __typeof__(&x86_block_monitor) monitor;
    __typeof__(&x86_block_msr) msr;
    __typeof__(&x86_block_iret) iret;
    __typeof__(&x86_block_segment) segment;
    __typeof__(&x86_block_fx) fx;
    __typeof__(&syscall_gate) gate;
    __typeof__(&divide_pair) divide;
    __typeof__(&slice_ram) ram;
    __typeof__(&aligned_ram) aligned;
    __typeof__(&slice_ram_miss) ram_miss;
    __typeof__(&call_stack) stack;
    __typeof__(&x86_stack_transfer) x87;
    __typeof__(&x86_stack_arith) x87_arith;
    __typeof__(&x86_block_x87) x87_op;
    __typeof__(&x86_block_fp) fp;
    __typeof__(&compare_pair) pair;
    __typeof__(&x86_block_port) port;
    __typeof__(&slice_sw_trap) trap;
    __typeof__(&helper_rdtsc) rdtsc;
} Helpers;
static const Helpers helpers={round_lanes,write_control,stack_register,
    x86_block_cpuid,x86_block_far_return,x86_block_table,x86_block_monitor,
    x86_block_msr,x86_block_iret,x86_block_segment,slice_fx,syscall_gate,divide_pair,slice_ram,aligned_ram,slice_ram_miss,call_stack,x86_stack_transfer,x86_stack_arith,slice_x87_op,x86_block_fp,compare_pair,x86_block_port,slice_sw_trap,helper_rdtsc};

// Persistent JIT frame:
//   x19=CPU, x20=Slice, x21..x28=RAX..RDI (callee-saved across C helpers),
//   x12=remaining budget, x13=read_tlb, x14=write_tlb, x15=jump_cache.
typedef void (*TrampEnter)(X86System *, Slice *, void *, int64_t);
typedef struct {
    unsigned br_idx, align_idx, resume_idx, width, flags;
    bool active, indexed, reuse, stack_tlb, keep_nzcv;
} SlowMiss;

typedef struct {
    uint16_t pos;
    uint8_t target;
    bool link;
} TrampPatch;

typedef struct {
    uint64_t target_pc;
    uint32_t target_word;
    uint16_t pos;
    bool resolved;
} DirectEdge;

typedef struct {
    uint8_t start, end;
    uint16_t br_idx, br_idx2, resume_idx;
} RunFallback;

typedef struct {
    uint16_t branch, resume;
    uint32_t access;
    bool store;
} UnalignedAccess;

enum { MAX_PATCHES=128, MAX_EDGES=16, MAX_RUNS=8 };

typedef struct {
    unsigned len, fail[MAX_INS], retry[MAX_INS], taken[MAX_INS], irq_exit[MAX_INS], slow_fail[MAX_INS], guard_fail[MAX_INS], guard_fail2[MAX_INS], terminal_fail;
    SlowMiss slow[MAX_INS];
    UnalignedAccess unaligned[2*MAX_INS];
    unsigned unaligned_count;
    bool cold_unaligned, direct_lea;
    RunFallback runs[MAX_RUNS];
    unsigned run_count;
    TrampPatch patches[MAX_PATCHES];
    unsigned patch_count;
    DirectEdge edges[MAX_EDGES];
    unsigned edge_count;
    bool allow_direct;
    uint32_t direct_vtag;
    const FastL2JC *direct_l2;
    const uint32_t *arena_base;
    uint64_t hvf_code_va;
    unsigned block_count;
    int nzcv, tlb_live;
    unsigned tlb_base;
    int64_t tlb_disp;
    uint32_t words[MAX_WORDS];
    bool overflow, recovery, flags_clean, fast_x87, hvf, hvf_wide, smp;
    // SMP stack policy (PT_XNU_SMP_STACK): 0 orders every guest access,
    // 1 uses plain accesses for RSP-relative operands, 2 also for RBP
    // frames within 2 KiB. plain marks the current instruction's operand.
    uint8_t smp_stack;
    // ordered: enforce x86 total store order on guest RAM (PT_XNU_SMP_ORDER).
    // LOCK atomics, fences and REP barriers apply under SMP either way.
    bool ordered, plain, vec_ordered, integer_runs;
    uint8_t pinned[2]; // guest R8..R15 held in x16/x17 within a register-only run
    uint8_t user_safe; // 64-bit HVF: resident GPRs 0..7 proven bit 63 == 0
    uint8_t mmx_run; // 1: the x87 registers hold their 80-bit form, 2: also tagged in use
    uint16_t xmm_z64, xmm_z32; // XMM regs proven zero in bits 127..64 / 127..32
    bool hvf_tsc; // the hypervisor guest can compute the SMP clock itself
    bool daz; // HVF: compiled for a guest that reads subnormals as zero (MXCSR.DAZ)
    bool directed; // HVF: compiled for SSE not rounding to nearest (MXCSR.RC)
} Emit;

static void word(Emit *e, uint32_t w)
{
    if (e->len==MAX_WORDS) e->overflow=true;
    else e->words[e->len++]=w;
}

static void mov(Emit *e, unsigned d, unsigned s)
{
    if (d!=s) word(e,0xaa0003e0 | (s<<16) | d);
}

static void literal(Emit *e, unsigned d, uint64_t n)
{
    // MOVZ or MOVN, then patch just the differing halfwords.
    bool neg=(n>>48)==65535;
    uint64_t bits=neg ? ~n : n;
    word(e,(neg ? 0x92800000 : 0xd2800000) | ((bits&65535)<<5) | d);
    for (unsigned j=1;j<4;j++)
        if ((bits>>(16*j))&65535)
            word(e,0xf2800000 | (j<<21) | (((n>>(16*j))&65535)<<5) | d);
}

static void emit_tramp(Emit *e, uint8_t target, bool link)
{
    if (e->patch_count==MAX_PATCHES) { e->overflow=true; return; }
    e->patches[e->patch_count++]=(TrampPatch){.pos=(uint16_t)e->len,.target=target,.link=link};
    word(e,link ? 0x94000000 : 0x14000000);
}

static void invoke(Emit *e, unsigned offset)
{
    if (e->hvf) { e->overflow=true; return; }
    word(e,0xf9400e90); // ldr x16,[x20,#24] (slice->helpers)
    word(e,0xf9400210 | ((offset/8)<<10)); // ldr x16,[x16,#offset]
    emit_tramp(e,TRAMP_SYNC,true);
}

static void invoke_nosimd(Emit *e, unsigned offset)
{
    if (e->hvf) { e->overflow=true; return; }
    word(e,0xf9400e90); // ldr x16,[x20,#24] (slice->helpers)
    word(e,0xf9400210 | ((offset/8)<<10)); // ldr x16,[x16,#offset]
    emit_tramp(e,TRAMP_NOSIMD,true);
}

static void emit_jc_dispatch(Emit *e)
{
    // Dynamic target PC in x2 (RET / INDIRECT). Inline 8192-slot L1 jump cache
    // (128 KiB, L1D-resident on M4). Misses fall into pure-ARM64 L2 TRAMP_DISPATCH!
    word(e,0xca423449); // eor x9,x2,x2,lsr #13
    _Static_assert(L1_JC_BITS==13 && sizeof(JumpSlot)==16,"L1 jump dispatch layout");
    word(e,0x92403129); // and x9,x9,#8191
    word(e,0x8b0911e9); // add x9,x15,x9,lsl #4
    word(e,0xa9402d2a); // ldp x10,x11,[x9]
    word(e,0xeb02015f); // cmp x10,x2
    word(e,0x54000041); // b.ne +8 (miss -> L2 TRAMP_DISPATCH)
    word(e,0xd61f0160); // br x11
    emit_tramp(e,TRAMP_DISPATCH,false);
}

static void emit_const_dispatch(Emit *e, uint64_t target_pc)
{
    if (e->allow_direct && e->edge_count<MAX_EDGES) {
        void *ent=l2_jc_lookup(e->direct_l2,target_pc);
        if (ent) {
            uint32_t tw=e->hvf ? (uint32_t)(((uintptr_t)ent-e->hvf_code_va)/4u)
                               : (uint32_t)((const uint32_t *)ent-e->arena_base);
            e->edges[e->edge_count++]=(DirectEdge){.target_pc=target_pc,.target_word=tw,.pos=(uint16_t)e->len,.resolved=true};
            word(e,0x14000000u); // b target_word (patched in publish)
            return;
        }
        e->edges[e->edge_count++]=(DirectEdge){.target_pc=target_pc,.pos=(uint16_t)e->len,.resolved=false};
    }
    // Compile-time-indexed 8192-slot L1 jump cache (128 KiB).
    unsigned slot=(unsigned)((target_pc^(target_pc>>L1_JC_BITS))&L1_JC_MASK);
    unsigned off=slot*sizeof(JumpSlot), base=15;
    if (off>=32768) {
        unsigned pages=off>>15;
        word(e,0x914001e9u | ((pages*8u)<<10)); // add x9,x15,#(pages*8),lsl #12
        base=9;
        off-=pages*32768u;
    }
    word(e,0xf940000a | (base<<5) | ((off/8)<<10));
    word(e,0xf940000b | (base<<5) | (((off+8)/8)<<10));
    literal(e,2,target_pc);
    word(e,0xeb02015f); // cmp x10,x2
    word(e,0x54000041); // b.ne +8 (miss -> L2 TRAMP_DISPATCH)
    word(e,0xd61f0160); // br x11
    emit_tramp(e,TRAMP_DISPATCH,false);
}

static void emit_unaligned(Emit *e, bool store, uint32_t access)
{
    if (store) word(e,0xd5033abfu); // dmb ishst
    word(e,access);
    if (!store) word(e,0xd50339bfu); // dmb ishld
}

// Ordered loads and stores need a barrier fallback on unaligned addresses.
// Keep the aligned case straight-line. Neither path may change NZCV.
static void ordered_fallback(Emit *e, unsigned branch, bool store, uint32_t access)
{
    if (e->overflow) return;
    if (e->cold_unaligned && e->unaligned_count<2*MAX_INS) {
        e->unaligned[e->unaligned_count++]=(UnalignedAccess){branch,e->len,access,store};
        return;
    }
    e->words[branch]|=(e->len+1-branch)<<5;
    word(e,0x14000003u); // skip the two inline fallback instructions
    emit_unaligned(e,store,access);
}

static void transfer(Emit *e, bool store, unsigned reg, unsigned base, unsigned off, unsigned size)
{
    unsigned scale=__builtin_ctz(size);
    // In SMP mode, enforce exact x86 TSO ordering on all guest RAM accesses
    // (x0/x1 base, off==0) without clobbering NZCV:
    //   - 1-byte: LDAPR / STLR (always aligned, 1 instruction)
    //   - 2/4/8-byte aligned fast path: ARMv8.4 FEAT_LRCPC2 LDAPUR / STLUR
    //     (~0.28 ns on Apple Silicon, 6.8x faster than DMB)
    //   - 2/4/8-byte unaligned slow path: ldr+dmb ishld / dmb ishst+str
    //     (100% safe across 16-byte and cache-line boundaries)
    if (e->ordered && !e->plain && (base==0 || base==1) && off==0) {
        if (size==1) {
            word(e,(store ? 0x089ffc00u : 0x38bfc000u) | (base<<5) | reg);
            return;
        }
        unsigned branch=e->len;
        if (size==2) {
            word(e,0x37000000u | base); // tbnz x(base),#0,unaligned
        } else {
            unsigned tmp=(reg==17) ? 16u : 17u;
            word(e,0x92400000u | ((scale-1u)<<10) | (base<<5) | tmp); // and x(tmp),x(base),#(size-1)
            branch=e->len;
            word(e,0xb5000000u | tmp); // cbnz x(tmp),unaligned
        }
        word(e,(store ? 0x19000000u : 0x19400000u) | (scale<<30) | (base<<5) | reg); // stlur/ldapur
        ordered_fallback(e,branch,store,(store ? 0x39000000u : 0x39400000u) |
                         (scale<<30) | (base<<5) | reg);
        return;
    }
    word(e,0x39000000u | (scale<<30) | (!store<<22) | ((off>>scale)<<10) | (base<<5) | reg);
}

// 16-byte vector load or store at [x(base)]. Under SMP an 8-byte aligned operand
// uses two ordered 64-bit accesses. A barrier next to a store costs several
// nanoseconds on Apple cores, so it is kept for unaligned operands only.
static void vector16_at(Emit *e, bool store, unsigned v, unsigned base)
{
    if (!e->ordered || e->plain) {
        word(e,(store ? 0x3d800000u : 0x3dc00000u) | (base<<5) | v);
        return;
    }
    word(e,0x92400811u | (base<<5)); // and x17,x(base),#7
    unsigned branch=e->len;
    word(e,0xb5000011u); // cbnz x17,unaligned
    if (store) {
        word(e,0x9e660010u | (v<<5)); // fmov x16,d(v)
        word(e,0x4e183c11u | (v<<5)); // umov x17,v.d[1]
        word(e,0xd9000010u | (base<<5)); // stlur x16,[x(base)]
        word(e,0xd9008011u | (base<<5)); // stlur x17,[x(base),#8]
        ordered_fallback(e,branch,true,(0x3d800000u | (base<<5) | v)); // str q(v),[x(base)]
    } else {
        word(e,0xd9400010u | (base<<5)); // ldapur x16,[x(base)]
        word(e,0xd9408011u | (base<<5)); // ldapur x17,[x(base),#8]
        word(e,0x9e670200u | v); // fmov d(v),x16
        word(e,0x4e181e20u | v); // ins v.d[1],x17
        ordered_fallback(e,branch,false,(0x3dc00000u | (base<<5) | v)); // ldr q(v),[x(base)]
        e->vec_ordered=true;
    }
}

static void vector16(Emit *e, bool store, unsigned v)
{
    vector16_at(e,store,v,0);
}

#define SLOT(n) (offsetof(X86System,frame.gpr)+(n)*8)
#define RIP offsetof(X86System,frame.rip)
static unsigned resident_gpr(const Emit *e, unsigned slot)
{
    if (slot<8) return 21+slot;
    if (slot==e->pinned[0]) return 16;
    if (slot==e->pinned[1]) return 17;
    return 0;
}

static void get(Emit *e, unsigned d, unsigned slot, unsigned size)
{
    if (slot>=HIGH_BYTE) {
        unsigned r=21+(slot-HIGH_BYTE);
        word(e,0xd3483c00 | (r<<5) | d); // ubfx xd,xr,#8,#8
        return;
    }
    unsigned r=resident_gpr(e,slot);
    if (r) {
        if (size==8) mov(e,d,r);
        else if (size==4) word(e,0x2a0003e0 | (r<<16) | d); // mov wd,wr
        else if (size==2) word(e,0x53003c00 | (r<<5) | d);  // uxth wd,wr
        else word(e,0x53001c00 | (r<<5) | d);               // uxtb wd,wr
        return;
    }
    transfer(e,false,d,19,SLOT(slot),size);
}

static void put(Emit *e, unsigned s, unsigned slot, unsigned size)
{
    if (slot>=HIGH_BYTE) {
        unsigned r=21+(slot-HIGH_BYTE);
        word(e,0xb3781c00 | (s<<5) | r); // bfi xr,xs,#8,#8
        return;
    }
    unsigned r=resident_gpr(e,slot);
    if (r) {
        if (size==8) mov(e,r,s);
        else if (size==4) word(e,0x2a0003e0 | (s<<16) | r); // mov wr,ws (zero-extends)
        else if (size==2) word(e,0xb3403c00 | (s<<5) | r);  // bfi xr,xs,#0,#16
        else word(e,0xb3401c00 | (s<<5) | r);               // bfi xr,xs,#0,#8
        return;
    }
    if (size==4) word(e,0x2a0003e0 | (s<<16) | s); // zero upper half
    transfer(e,true,s,19,SLOT(slot),size==4 ? 8 : size);
}

// Full GPR moves can use the resident register directly. Use x2 for a
// spilled register once its effective address has been consumed.
static unsigned memory_gpr(Emit *e, unsigned slot, bool store, unsigned size)
{
    if (slot<8) return 21+slot;
    if (store) get(e,2,slot,size);
    return 2;
}

static void finish_gpr_load(Emit *e, unsigned slot)
{
    // W-register loads and extensions already cleared the upper half.
    if (slot>=8) transfer(e,true,2,19,SLOT(slot),8);
}

static void offset_from(Emit *e, unsigned dst, unsigned src, uint64_t amount, bool narrow)
{
    uint32_t wide=narrow ? 0 : 0x80000000;
    if (amount<4096)
        word(e,wide | 0x11000000 | (amount<<10) | (src<<5) | dst);
    else if (-amount<4096)
        word(e,wide | 0x51000000 | ((-amount)<<10) | (src<<5) | dst);
    else {
        literal(e,9,amount);
        word(e,wide | 0x0b090000 | (src<<5) | dst);
    }
}

static void offset(Emit *e, unsigned reg, uint64_t amount, bool narrow)
{
    offset_from(e,reg,reg,amount,narrow);
}

static void effective_into(Emit *e, const Address *a, unsigned dst)
{
    // W-register arithmetic wraps the effective offset at 32 bits and
    // zero-extends it before the full-width GS base is added.
    unsigned wide=a->narrow ? 0 : 0x80000000u;
    unsigned base=dst;
    if (a->base==NONE) {
        literal(e,dst,a->narrow ? (uint32_t)a->disp : a->disp);
    } else {
        if (a->base<8) base=21+a->base;
        else get(e,dst,a->base,a->narrow ? 4 : 8);
        if (a->disp) {
            offset_from(e,dst,base,a->disp,a->narrow);
            base=dst;
        }
    }
    if (a->index!=NONE) {
        unsigned xr;
        if (a->index<8) xr=21+a->index;
        else { get(e,9,a->index,8); xr=9; }
        word(e,wide | 0x0b000000u | (base<<5) | (xr<<16) | (a->scale<<10) | dst);
    } else if (base!=dst) {
        word(e,wide | 0x2a0003e0u | (base<<16) | dst);
    }
    if (a->gs) {
        transfer(e,false,9,19,offsetof(X86System,gs_base),8);
        word(e,((e->hvf && !e->hvf_wide) ? 0x0b090000u : 0x8b090000u) | (dst<<5) | dst);
    }
}

static void effective(Emit *e, const Address *a)
{
    effective_into(e,a,2);
}

// In 64-bit HVF mode, ensure guest memory pointers never have bit 63 set so
// they cannot touch the HVF engine mapped in TTBR1_EL1 (HVF_ENG_VA).
// TBNZ preserves NZCV and adds zero latency on the address dependency chain.
static void hvf_guard_user(Emit *e, unsigned reg, unsigned n)
{
    if (!e->hvf_wide) return;
    if (reg>=21u && reg<=28u && (e->user_safe&(1u<<(reg-21u)))) return;
    if (!e->guard_fail[n]) e->guard_fail[n]=e->len;
    else if (!e->guard_fail2[n]) e->guard_fail2[n]=e->len;
    else e->overflow=true;
    word(e,0xb7f80000u | reg); // tbnz x(reg),#63,fail
    if (reg>=21u && reg<=28u) e->user_safe|=(uint8_t)(1u<<(reg-21u));
}

// Compute an HVF guest address: use [x(21+base), #disp] directly for
// non-negative aligned displacements and [-256, 255] signed LDUR/STUR offsets,
// or materialize the VA into x0.
static void hvf_addr(Emit *e, const Address *a, unsigned size, unsigned n, unsigned *base_out, int *off_out)
{
    if (!a->gs && !(e->hvf_wide && a->narrow) && a->base<8 && a->index==NONE) {
        int64_t sd=a->narrow ? (int64_t)(int32_t)a->disp : (int64_t)a->disp;
        unsigned sh=(unsigned)__builtin_ctz(size);
        if ((sd>=0 && ((uint64_t)sd&(size-1u))==0 && ((uint64_t)sd>>sh)<4096u) ||
            (sd>=-256 && sd<=255)) {
            hvf_guard_user(e,21u+a->base,n);
            *base_out=21u+a->base;
            *off_out=(int)sd;
            return;
        }
    }
    if (!a->gs && !(e->hvf_wide && a->narrow) && a->base<8 && a->index<8) {
        int64_t sd=a->narrow ? (int64_t)(int32_t)a->disp : (int64_t)a->disp;
        unsigned sh=(unsigned)__builtin_ctz(size);
        if (sd && ((sd>0 && ((uint64_t)sd&(size-1u))==0 && ((uint64_t)sd>>sh)<4096u) ||
                   (sd>=-256 && sd<=255))) {
            uint32_t op=e->hvf_wide ? 0x8b000000u : 0x0b000000u;
            word(e,op | ((21u+a->base)<<5) | ((21u+a->index)<<16) | (a->scale<<10) | 0u);
            hvf_guard_user(e,0,n);
            *base_out=0;
            *off_out=(int)sd;
            return;
        }
    }
    effective_into(e,a,0);
    if (e->hvf_wide && !a->narrow && !(a->base==NONE && a->index==NONE && !a->gs && !(a->disp>>63)))
        hvf_guard_user(e,0,n);
    *base_out=0;
    *off_out=0;
}

static void hvf_transfer(Emit *e, bool store, unsigned reg, unsigned base, int off, unsigned size)
{
    unsigned scale=(unsigned)__builtin_ctz(size);
    if (off>=0 && ((unsigned)off&(size-1u))==0 && ((unsigned)off>>scale)<4096u) {
        transfer(e,store,reg,base,(unsigned)off,size);
    } else {
        uint32_t imm9=((uint32_t)off)&0x1ffu;
        word(e,0x38000000u | (scale<<30) | ((!store)<<22) | (imm9<<12) | (base<<5) | reg);
    }
}

static void hvf_vtransfer(Emit *e, bool store, unsigned vreg, unsigned base, int off, unsigned size)
{
    unsigned scale=(unsigned)__builtin_ctz(size);
    if (off>=0 && ((unsigned)off&(size-1u))==0 && ((unsigned)off>>scale)<4096u) {
        uint32_t vop=size==4 ? (store ? 0xbd000000u : 0xbd400000u) :
                     size==8 ? (store ? 0xfd000000u : 0xfd400000u) :
                               (store ? 0x3d800000u : 0x3dc00000u);
        word(e,vop | (((unsigned)off>>scale)<<10) | (base<<5) | vreg);
    } else {
        uint32_t vop=size==4 ? (store ? 0xbc000000u : 0xbc400000u) :
                     size==8 ? (store ? 0xfc000000u : 0xfc400000u) :
                               (store ? 0x3c800000u : 0x3cc00000u);
        uint32_t imm9=((uint32_t)off)&0x1ffu;
        word(e,vop | (imm9<<12) | (base<<5) | vreg);
    }
}

// Specialize the condition at translation time. x0 is a Boolean result.
// The guest flags stay intact, including the parity bit.
static void flag_bit(Emit *e, unsigned dst, unsigned bit)
{
    word(e,0xd3400120 | (bit<<16) | (bit<<10) | dst); // ubfx xd,x9,#bit,#1
}

static void emit_flush_flags(Emit *e)
{
    if (e->flags_clean || e->recovery) return;
    if (e->hvf) {
        word(e,0xb4000052u); // cbz x18,+8
    } else {
        transfer(e,false,9,20,offsetof(Slice,fl_op),8);
        word(e,0xb4000049); // cbz x9,+8
    }
    emit_tramp(e,TRAMP_FLAGS,true);
    e->flags_clean=true;
}

static void emit_flush_cf(Emit *e)
{
    if (e->flags_clean || e->recovery) return;
    if (e->hvf) {
        word(e,0xb4000052u); // cbz x18,+8
        emit_tramp(e,TRAMP_CF,true);
        return;
    }
    emit_flush_flags(e);
}

static void emit_clear_lazy_flags(Emit *e)
{
    if (e->flags_clean || e->recovery) return;
    if (e->hvf) word(e,0xd2800012u); // movz x18,#0
    else transfer(e,true,31,20,offsetof(Slice,fl_op),8); // str xzr,[x20,#fl_op]
    e->flags_clean=true;
}

static void emit_lazy_ab(Emit *e, unsigned a_reg, unsigned b_reg)
{
    if (e->hvf) {
        mov(e,13,a_reg);
        mov(e,14,b_reg);
    } else {
        word(e,0xa9050280u | (b_reg<<10) | a_reg); // stp x(a),x(b),[x20,#80]
    }
}

static void emit_lazy_res_op(Emit *e, unsigned res_reg, unsigned cls, unsigned wc)
{
    if (e->hvf) {
        mov(e,29,res_reg);
        word(e,0x52800012u | (((cls<<2)|wc)<<5)); // movz w18,#((cls<<2)|wc)
    } else {
        word(e,0x52800009u | (((cls<<2)|wc)<<5)); // movz w9,#((cls<<2)|wc)
        word(e,0xa9062680u | res_reg); // stp x(res),x9,[x20,#96]
    }
}

static void emit_lazy_flags(Emit *e, Kind k, unsigned w, bool need_nzcv)
{
    unsigned wc=(unsigned)__builtin_ctz(w);
    if (k==AND || k==OR || k==XOR || k==TEST) {
        if (need_nzcv) {
            if (w==8) word(e,0xf100007f); // cmp x3,#0
            else if (w==4) word(e,0x7100007f); // cmp w3,#0
            else {
                unsigned sh=32-w*8;
                word(e,0x5300006a | ((32-sh)<<16) | ((31-sh)<<10)); // lsl w10,w3,#sh
                word(e,0x7100015f); // cmp w10,#0
            }
        }
        emit_lazy_res_op(e,3,1u,wc);
        e->flags_clean=false;
        return;
    }
    unsigned cls=k==ADD ? 2u : k==INC ? 4u : k==DEC ? 5u : 3u;
    emit_lazy_ab(e,1,2);
    emit_lazy_res_op(e,3,cls,wc);
    e->flags_clean=false;
}

static void check(Emit *e, unsigned cc)
{
    emit_flush_flags(e);
    static const unsigned first[]={11,0,6,0,7,2,7,7};
    unsigned pair=cc>>1;
    transfer(e,false,9,19,offsetof(X86System,frame.rflags),8);
    flag_bit(e,0,first[pair]);
    if (pair>=6) {
        flag_bit(e,10,11);
        word(e,0xca0a0000); // SF xor OF
    }
    if (pair==3 || pair==7) {
        flag_bit(e,10,6);
        word(e,0xaa0a0000); // include ZF
    }
    if (cc&1) word(e,0xd2400000); // eor x0,x0,#1
}

// Map an x86 condition code directly to an ARM64 NZCV condition when the
// preceding ALU op left live NZCV:
//   1 = SUBS/logic (all non-parity conditions),
//   2 = ADDS (all non-parity except BE/A),
//   3 = INC/DEC (ZF/SF/OF only; CF was preserved from prior flags),
//   4 = UCOMIS/COMIS (unsigned & equality cc 2..7 only: B/AE/E/NE/BE/A).
// Returns -1 if rflags must be inspected.
static int arm_cond(unsigned cc, int nzcv_mode)
{
    if (!nzcv_mode || (cc&14)==10) return -1;
    if (nzcv_mode==2 && (cc&14)==6) return -1;
    if (nzcv_mode==3 && ((cc&14)==2 || (cc&14)==6)) return -1;
    if (nzcv_mode==4 && (cc<2 || cc>7)) return -1;
    if (nzcv_mode==5 && (cc&14)!=4 && (cc&14)!=8) return -1;
    static const int sub_map[16]={6,7,3,2,0,1,9,8,4,5,-1,-1,11,10,13,12};
    static const int add_map[16]={6,7,2,3,0,1,-1,-1,4,5,-1,-1,11,10,13,12};
    return (nzcv_mode==1 || nzcv_mode==4 || nzcv_mode==5) ? sub_map[cc] : add_map[cc];
}

// Append even parity (PF, bit 2) of the low byte of w3 into x9 without
// disturbing ARM64 NZCV. Uses w10 and w11 as scratch.
static void emit_parity(Emit *e)
{
    word(e,0x4a43106a); // eor w10,w3,w3,lsr #4
    word(e,0x12000d4a); // and w10,w10,#0xf
    word(e,0x5292cd2b); // movz w11,#0x9669
    word(e,0x1aca256a); // lsrv w10,w11,w10
    word(e,0xb37e0149); // bfi x9,x10,#2,#1
}

// Inline x86 rflags update matching flags() bit-for-bit, preserving NZCV
// whenever nzcv_live is true (all non-flag-setting instructions).
// Inputs: x1=a, x2=b (or count_reg for variable shift), x3=result (masked).
static void emit_flags(Emit *e, Kind k, unsigned w, bool variable, unsigned count_reg, uint64_t count_imm)
{
    if (k==ROL || k==ROR) {
        unsigned top=w*8-1;
        transfer(e,false,9,19,offsetof(X86System,frame.rflags),8);
        literal(e,10,CF|OF);
        word(e,0x8a2a0129); // bic x9,x9,x10
        if (k==ROL) word(e,0x9240006a); // and x10,x3,#1
        else word(e,0xd340006a | (top<<16) | (top<<10)); // ubfx x10,x3,#top,#1
        word(e,0xaa0a0129); // orr x9,x9,x10 (CF)
        word(e,0xca03002a); // eor x10,x1,x3
        word(e,0xd340014a | (top<<16) | (top<<10)); // ubfx x10,x10,#top,#1
        word(e,0xaa0a2d29); // orr x9,x9,x10,lsl #11 (OF)
        transfer(e,true,9,19,offsetof(X86System,frame.rflags),8);
        return;
    }
    if (k==AND || k==OR || k==XOR || k==TEST || (k>=SHL && k<=SAR)) {
        // Compute ZF and SF with SUBS-compatible NZCV (C=1, V=0).
        if (w==8) word(e,0xf100007f); // cmp x3,#0
        else if (w==4) word(e,0x7100007f); // cmp w3,#0
        else {
            unsigned sh=32-w*8;
            word(e,0x5300006a | ((32-sh)<<16) | ((31-sh)<<10)); // lsl w10,w3,#sh
            word(e,0x7100015f); // cmp w10,#0
        }
        transfer(e,false,9,19,offsetof(X86System,frame.rflags),8);
        literal(e,10,CF|PF|AF|ZF|SF|OF);
        word(e,0x8a2a0129); // bic x9,x9,x10
        word(e,0x1a9f17ea); // cset w10,eq
        word(e,0xaa0a1929); // orr x9,x9,x10,lsl #6 (ZF)
        word(e,0x1a9f57eb); // cset w11,mi
        word(e,0xaa0b1d29); // orr x9,x9,x11,lsl #7 (SF)
        emit_parity(e);
        if (k>=SHL && k<=SAR) {
            unsigned top=w*8-1;
            if (variable) {
                if (k==SHL) {
                    word(e,0x5280000a | ((w*8)<<5)); // mov w10,#(w*8)
                    word(e,0x4b00014a | (count_reg<<16)); // sub w10,w10,w_cnt
                } else {
                    word(e,0x5100040a | (count_reg<<5)); // sub w10,w_cnt,#1
                }
                word(e,w==2 ? 0x1aca242a : 0x9aca242a); // wrap word pair index at 32
                word(e,0x9240014a); // and x10,x10,#1
            } else {
                unsigned bit=k==SHL ? w*8-(unsigned)count_imm : (unsigned)count_imm-1;
                if (w==2) bit&=31;
                word(e,0xd340002a | (bit<<16) | (bit<<10)); // ubfx x10,x1,#bit,#1
            }
            word(e,0xaa0a0129); // orr x9,x9,x10 (CF)
            word(e,0xca03002a); // eor x10,x1,x3
            word(e,0xd340014a | (top<<16) | (top<<10)); // ubfx x10,x10,#top,#1
            word(e,0xaa0a2d29); // orr x9,x9,x10,lsl #11 (OF)
        }
        transfer(e,true,9,19,offsetof(X86System,frame.rflags),8);
        return;
    }
    // ADD, SUB, CMP, INC, DEC, ADC, SBB.
    bool sub=k!=ADD && k!=INC && k!=ADC;
    bool keep_cf=k==INC || k==DEC;
    if ((k==ADC || k==SBB) && w<4) {
        // Narrow ADC/SBB: compute flags directly from x1=a, x2=b, x3=res, old CF.
        transfer(e,false,9,19,offsetof(X86System,frame.rflags),8);
        word(e,0x92400128); // and x8,x9,#1 (old CF)
        literal(e,10,CF|PF|AF|ZF|SF|OF);
        word(e,0x8a2a0129); // bic x9,x9,x10
        unsigned sh=32-w*8;
        word(e,0x5300006a | ((32-sh)<<16) | ((31-sh)<<10)); // lsl w10,w3,#sh
        word(e,0x7100015f); // cmp w10,#0
        word(e,0x1a9f17ea); // cset w10,eq
        word(e,0xaa0a1929); // orr x9,x9,x10,lsl #6 (ZF)
        word(e,0x1a9f57eb); // cset w11,mi
        word(e,0xaa0b1d29); // orr x9,x9,x11,lsl #7 (SF)
        if (k==ADC) {
            word(e,0x6b01007f); // cmp w3,w1
        } else {
            word(e,0x53000047 | ((w*8-1)<<10)); // uxtb/uxth w7,w2
            word(e,0x6b07003f); // cmp w1,w7
        }
        word(e,0x1a9f27ea); // cset w10,lo
        word(e,0x1a9f17e7); // cset w7,eq
        word(e,0x0a0800e7); // and w7,w7,w8
        word(e,0x2a07014a); // orr w10,w10,w7
        word(e,0xaa0a0129); // orr x9,x9,x10 (CF)
        word(e,0x4a03002a); // eor w10,w1,w3
        word(e,0x4a02002b); // eor w11,w1,w2
        if (k==ADC) word(e,0x2a2b03eb); // mvn w11,w11
        word(e,0x0a0b014a); // and w10,w10,w11
        unsigned top=w*8-1;
        word(e,0x5300014a | (top<<16) | (top<<10)); // ubfx w10,w10,#top,#1
        word(e,0xaa0a2d29); // orr x9,x9,x10,lsl #11 (OF)
        word(e,0x4a02002a); // eor w10,w1,w2
        word(e,0x4a03014a); // eor w10,w10,w3
        word(e,0x121c014a); // and w10,w10,#0x10
        word(e,0xaa0a0129); // orr x9,x9,x10 (AF)
        emit_parity(e);
        transfer(e,true,9,19,offsetof(X86System,frame.rflags),8);
        return;
    }
    // NZCV is already set by ADDS/SUBS/ADCS/SBCS (with shifted operands for w<4).
    // Preserve NZCV through every instruction below so a following JCC/CMOV/SET can fuse!
    transfer(e,false,9,19,offsetof(X86System,frame.rflags),8);
    literal(e,10,keep_cf ? (PF|AF|ZF|SF|OF) : (CF|PF|AF|ZF|SF|OF));
    word(e,0x8a2a0129); // bic x9,x9,x10
    if (!keep_cf) {
        word(e,sub ? 0x1a9f27e7 : 0x1a9f37e7); // cset w7,cc (sub) or cs (add)
        word(e,0xaa070129); // orr x9,x9,x7 (CF)
    }
    word(e,0x1a9f17ea); // cset w10,eq (ZF)
    word(e,0xaa0a1929); // orr x9,x9,x10,lsl #6
    word(e,0x1a9f57eb); // cset w11,mi (SF)
    word(e,0xaa0b1d29); // orr x9,x9,x11,lsl #7
    word(e,0x1a9f77e7); // cset w7,vs (OF)
    word(e,0xaa072d29); // orr x9,x9,x7,lsl #11
    word(e,0x4a02002a); // eor w10,w1,w2
    word(e,0x4a03014a); // eor w10,w10,w3
    word(e,0x121c014a); // and w10,w10,#0x10
    word(e,0xaa0a0129); // orr x9,x9,x10 (AF)
    emit_parity(e);
    transfer(e,true,9,19,offsetof(X86System,frame.rflags),8);
}

// Inline CF/OF update for IMUL/MUL_PAIR/IMUL_PAIR matching product_flags().
// x1=low, x2=high (when unsigned or w==8). width==0 means unsigned MUL_PAIR.
static void emit_product_flags(Emit *e, unsigned width)
{
    if (!width) word(e,0xf100005f); // cmp x2,#0
    else if (width==8) word(e,0xeb81fc5f); // cmp x2,x1,asr #63
    else if (width==4) word(e,0xeb21c03f); // cmp x1,w1,sxtw
    else if (width==2) word(e,0xeb21a03f); // cmp x1,w1,sxth
    else word(e,0xeb21803f); // cmp x1,w1,sxtb
    transfer(e,false,9,19,offsetof(X86System,frame.rflags),8);
    literal(e,10,CF|OF);
    word(e,0x8a2a0129); // bic x9,x9,x10
    word(e,0x9a9f114a); // csel x10,x10,xzr,ne
    word(e,0xaa0a0129); // orr x9,x9,x10
    transfer(e,true,9,19,offsetof(X86System,frame.rflags),8);
}

static void check_target(Emit *e)
{
    word(e,0x93400000 | (47u<<16) | (63u<<10) | (2u<<5) | 9);
    word(e,0x91000529);
    word(e,0xf100053f);
    e->terminal_fail=e->len;
    word(e,0x54000008); // b.hi retry for noncanonical target
}

// CVTSS2SI and the like round by MXCSR, CVTTSS2SI toward zero. AArch64 has
// no conversion by FPCR's mode: FRINTX rounds so, and raises Inexact, then
// FCVTZS is exact. neon is either form as FCVTNS or FCVTZS.
static void convert_to_integer(Emit *e, uint32_t neon)
{
    bool scalar=(neon&0x1f000000u)==0x1e000000u;
    uint32_t toward_zero=scalar ? 0x180000u : 0x801000u, n=neon>>5&31;
    if (!(neon&toward_zero)) {
        if (scalar) word(e,0x1e274000u | (neon&0x400000u) | n<<5 | n); // frintx s/d(n)
        else word(e,0x2e219800u | (neon&0x40400000u) | n<<5 | n); // frintx v(n)
    }
    word(e,neon|toward_zero);
}

// Only masked operations enter here, rounding by FPCR as MXCSR asks.
// Host FPSR is saved/cleared once per SIMD slice and merged into MXCSR
// on exit, so hot FP ops execute with zero serializing MRS/MSR FPSR barriers.
static void float_to_integer(Emit *e, const Ins *i, unsigned n)
{
    if (i->lanes==TO_INT) {
        // Scalar CVTTSS2SI/CVTSS2SI/CVTTSD2SI/CVTSD2SI.
        // Pre-check finite in-range magnitude before fcvt so retries never touch FPSR.
        bool wide_int=(i->neon>>31)!=0;
        bool dbl_src=((i->neon>>22)&1)!=0;
        if (!dbl_src) {
            word(e,0x1e260027); // fmov w7,s1
            word(e,0x120078e7); // and w7,w7,#0x7fffffff
            literal(e,8,wide_int ? 0x5f000000u : 0x4f000000u);
            word(e,0x6b0800ff); // cmp w7,w8
        } else {
            word(e,0x9e660027); // fmov x7,d1
            word(e,0x9240f8e7); // and x7,x7,#0x7fffffffffffffff
            word(e,0xd360fce7); // lsr x7,x7,#32
            // < 0x43e00000 (|x| < 2^63) for 64-bit, < 0x41df0000 (|x| < 2^31 - 2^11) for 32-bit.
            literal(e,8,wide_int ? 0x43e00000u : 0x41df0000u);
            word(e,0x6b0800ff); // cmp w7,w8
        }
        e->retry[n]=e->len;
        word(e,0x54000002); // b.hs retry
        convert_to_integer(e,i->neon); // w2/x2, s1/d1
        return;
    }
    // Packed CVTPS2DQ/CVTTPS2DQ (cc==2) or CVTPD2DQ/CVTTPD2DQ (cc==3).
    // Pre-check all lanes finite and strictly in-range before fcvt.
    bool narrow=i->cc==3;
    if (!narrow) {
        word(e,0x4f215402); // shl v2.4s,v0.4s,#1
        word(e,0x6eb0a842); // umaxv s2,v2.4s
        word(e,0x0e043c47); // umov w7,v2.s[0]
        literal(e,8,0x9e000000u); // 2^31 << 1
        word(e,0x6b0800ff); // cmp w7,w8
        e->retry[n]=e->len;
        word(e,0x54000002); // b.hs retry
        convert_to_integer(e,i->neon); // v0.4s
    } else {
        word(e,0x4e805802); // uzp2 v2.4s,v0.4s,v0.4s (high 32-bit halves)
        word(e,0x4f215442); // shl v2.4s,v2.4s,#1
        word(e,0x6eb0a842); // umaxv s2,v2.4s
        word(e,0x0e043c47); // umov w7,v2.s[0]
        literal(e,8,0x83be0000u); // 0x41df0000 << 1
        word(e,0x6b0800ff); // cmp w7,w8
        e->retry[n]=e->len;
        word(e,0x54000002); // b.hs retry
        convert_to_integer(e,i->neon); // v0.2d
        word(e,0x0ea14800); // sqxtn v0.2s,v0.2d, clear upper lanes
    }
}

static void xmm_mov_q(Emit *e, unsigned vd, unsigned vs)
{
    word(e,0x4ea01c00u | (vs<<16) | (vs<<5) | vd); // mov vd.16b,vs.16b
}

static void xmm_ins_lane(Emit *e, unsigned vd, unsigned d_idx, unsigned vs, unsigned s_idx, unsigned size)
{
    unsigned imm5=size==2 ? ((d_idx<<2)|2u) : size==4 ? ((d_idx<<3)|4u) : ((d_idx<<4)|8u);
    unsigned imm4=size==2 ? (s_idx<<1) : size==4 ? (s_idx<<2) : (s_idx<<3);
    word(e,0x6e000400u | (imm5<<16) | (imm4<<11) | (vs<<5) | vd);
}

static void xmm_umov(Emit *e, unsigned rd, unsigned vs, unsigned idx, unsigned size)
{
    unsigned imm5=size==2 ? ((idx<<2)|2u) : size==4 ? ((idx<<3)|4u) : ((idx<<4)|8u);
    word(e,(size==8 ? 0x4e003c00u : 0x0e003c00u) | (imm5<<16) | (vs<<5) | rd);
}

static void xmm_ins_gpr(Emit *e, unsigned vd, unsigned idx, unsigned rn, unsigned size)
{
    unsigned imm5=size==2 ? ((idx<<2)|2u) : size==4 ? ((idx<<3)|4u) : ((idx<<4)|8u);
    word(e,0x4e001c00u | (imm5<<16) | (rn<<5) | vd);
}

static void emit_xmm_sync(Emit *e, bool store, unsigned base)
{
    uint32_t op=store ? 0xad000000u : 0xad400000u;
    word(e,0x3940028au | ((uint32_t)offsetof(Slice,xmm_mode)<<10)); // ldrb w10,[x20,#xmm_mode]
    word(e,0x3400016au); // cbz w10,+44 (skip all 8 pairs + cmp + b.eq)
    for (unsigned k=0;k<4;k++)
        word(e,op | ((2u*k)<<15) | ((17u+2u*k)<<10) | (base<<5) | (16u+2u*k));
    word(e,0x7100055fu); // cmp w10,#1
    word(e,0x540000a0u); // b.eq +20 (skip high 4 pairs)
    for (unsigned k=4;k<8;k++)
        word(e,op | ((2u*k)<<15) | ((17u+2u*k)<<10) | (base<<5) | (16u+2u*k));
}

// HVF runs SMP blocks only with hardware TSO enabled. LDR S/D also
// clears the high lanes, as required by a memory-source MOVSS/MOVSD.
static void scalar_load_at(Emit *e, unsigned v, unsigned width, unsigned base)
{
    if (e->smp && !e->hvf) {
        transfer(e,false,2,base,0,width);
        word(e,(width==4 ? 0x1e270040u : 0x9e670040u) | v); // fmov s/d(v),w2/x2
    } else {
        word(e,(width==4 ? 0xbd400000u : 0xfd400000u) | (base<<5) | v); // ldr s/d(v),[x(base)]
    }
}

static void scalar_load(Emit *e, unsigned v, unsigned width)
{
    scalar_load_at(e,v,width,0);
}

// Write a scalar result from src_v into XMM register dst_slot, using 0-cycle
// FMOV when upper lanes are proven zero instead of 2-3 cycle NEON INS.
static void xmm_write_scalar(Emit *e, unsigned dst_slot, unsigned src_v, unsigned width)
{
    unsigned vd=16u+dst_slot;
    if (width==8 && (e->xmm_z64&(1u<<dst_slot))) {
        word(e,0x1e604000u | (src_v<<5) | vd); // fmov d(vd),d(src_v)
        e->xmm_z32&=(uint16_t)~(1u<<dst_slot);
    } else if (width==4 && (e->xmm_z32&(1u<<dst_slot))) {
        word(e,0x1e204000u | (src_v<<5) | vd); // fmov s(vd),s(src_v)
    } else {
        xmm_ins_lane(e,vd,0,src_v,0,width);
        if (width==8) e->xmm_z32&=(uint16_t)~(1u<<dst_slot);
    }
}

// Check both inputs before doing any FP arithmetic. If one lane needs
// interpreter retry, another must not have updated FPSR in the meantime.
static void packed_binary(Emit *e, const Ins *i, unsigned n, unsigned vd, unsigned src, int prev_nzcv)
{
    bool wide=i->cc!=0, div=(i->neon&~0x400000u)==0x6e20fc20;
    if (div) {
        // Both magnitudes zero in any lane, including opposite signed zeros.
        word(e,0x4ea01c03u | (vd<<16) | (src<<5)); // orr v3.16b,src,vd
        word(e,wide ? 0x4f415463 : 0x4f215463); // shl v3.2d/4s,v3,#1
        word(e,wide ? 0x4ee09863 : 0x4ea09863); // cmeq v3.2d/4s,v3,#0
        word(e,0x6eb0a863); // umaxv s3,v3.4s
        word(e,0x0e043c68); // umov w8,v3.s[0]
    }
    // Gather the upper half of every lane and discard the signs. The
    // nonfinite range starts at 0xff00 for singles or 0xffe00000 for
    // doubles. Adding the corresponding bias carries out of the lane
    // precisely when one of the inputs is nonfinite.
    word(e,(wide ? 0x4e805802u : 0x4e405802u) | (vd<<16) | (src<<5)); // uzp2
    word(e,wide ? 0x4f215442 : 0x4f115442); // shl v2.4s/8h,v2,#1
    word(e,wide ? 0x6eb0a842 : 0x6e70a842); // umaxv s2/h2,v2
    if (!div && !i->load && prev_nzcv && i->keep_nzcv) {
        // A loop comparison can precede the final add. Test the carry
        // in a wider register so the branch can still use that comparison.
        word(e,wide ? 0x0e043c47 : 0x0e023c47); // umov w7,v2.s[0] / h[0]
        word(e,wide ? 0x914800e7 : 0x110400e7); // add x7,x7,#0x200000 / w7,w7,#0x100
        e->retry[n]=e->len;
        word(e,wide ? 0xb7000007 : 0x37800007); // tbnz x7,#32 / w7,#16
        e->nzcv=prev_nzcv;
    } else {
        word(e,wide ? 0x0e043c47 : 0x0e022c47); // umov w7,v2.s[0] / smov w7,v2.h[0]
        word(e,wide ? 0x314800ff : 0x310400ff); // cmn w7,#0x200000 / #0x100
        if (div) word(e,0x7a403900); // ccmp w8,#0,#0,cc
        e->retry[n]=e->len;
        word(e,div ? 0x54000001 : 0x54000002); // b.ne / b.cs retry
    }
    word(e,(i->neon&~0x001f03ffu) | (src<<16) | (vd<<5) | vd);
}

static void scalar_math(Emit *e, const Ins *i, unsigned n, bool preloaded, int prev_nzcv)
{
    unsigned vd=16+i->dst, vs=16+i->src;
    uint32_t sz=i->width==8 ? (1u<<22) : 0;
    if (i->lanes==FROM_INT) {
        if (i->load) transfer(e,false,2,0,0,i->read);
        else get(e,2,i->src,i->read);
        word(e,i->neon);
        xmm_write_scalar(e,i->dst,0,i->width);
        return;
    }
    if (i->lanes==TO_INT) {
        if (!i->load) word(e,0x1e204001u | sz | (vs<<5)); // fmov s1/d1,s/d(vs)
        else if (!preloaded) scalar_load(e,1,i->width);
        float_to_integer(e,i,n);
        put(e,2,i->dst,8); // w2 destination already zero-extends
        return;
    }
    unsigned src_v=i->load ? 1u : vs;
    if (i->load && !preloaded) scalar_load(e,1,i->width);
    if (i->lanes==CMP_MASK) {
        // CSETM encodes the inverse condition. ARM LO and LS exclude NaNs.
        static const unsigned inverse[]={1,2,8,7};
        word(e,(i->neon&~0x001f03e0u) | (src_v<<16) | (vd<<5));
        unsigned cc=inverse[i->imm&3]^(i->imm>>2);
        word(e,0xda9f03e2 | (cc<<12));
        xmm_ins_gpr(e,vd,0,2,i->width);
        if (i->width==8) e->xmm_z32&=(uint16_t)~(1u<<i->dst);
        return;
    }
    if (i->lanes==FP_COMPARE || i->lanes==FP_SELECT) {
        word(e,(i->neon&~0x001f03e0u) | (src_v<<16) | (vd<<5));
        e->retry[n]=e->len;
        word(e,0x54000006); // b.vs retry NaNs before changing guest flags
        if (i->lanes==FP_SELECT) {
            // Strict compare selects the second operand on +/- zero ties.
            word(e,(i->cc ? 0x1e20cc00u : 0x1e203c00u) | sz | (src_v<<16) | (vd<<5));
            // The selected operand unchanged, or zero for a subnormal
            // one while the guest runs with denormals-are-zero. (With
            // flush-to-zero alone it stays: nothing was computed.)
            if (!e->hvf) {
                transfer(e,false,2,20,offsetof(Slice,daz),4);
                word(e,0x34000062u); // cbz w2,+12
            }
            if (!e->hvf || e->daz) {
                word(e,0x1e2e1001u | sz); // fmov s1/d1,#1.0
                word(e,0x1e210800u | sz); // fmul s0/d0,s0,s1
            }
            xmm_write_scalar(e,i->dst,0,i->width);
            return;
        }
        if (i->preserve) {
            emit_clear_lazy_flags(e);
            word(e,0x1a9f27eb); // cset w11,lo
            word(e,0x1a9f17e7); // cset w7,eq
            transfer(e,false,10,19,offsetof(X86System,frame.rflags),8);
            literal(e,8,0x8d5);
            word(e,0x8a28014a); // bic x10,x10,x8
            word(e,0xaa0b014a); // orr x10,x10,x11 (CF)
            word(e,0xaa07194a); // orr x10,x10,x7,lsl #6 (ZF)
            transfer(e,true,10,19,offsetof(X86System,frame.rflags),8);
        }
        e->nzcv=4; // LO/HS/EQ/NE/LS/HI live in NZCV for following JCC/SET/CMOV
        return;
    }
    bool unary=i->lanes==CAST_FP || i->neon==0x1e21c020 || i->neon==0x1e61c020;
    if (unary) word(e,(i->neon&~0x3e0u) | (src_v<<5));
    else word(e,(i->neon&~0x001f03e0u) | (src_v<<16) | (vd<<5));
    unsigned result=i->lanes==CAST_FP ? 12-i->width : i->width;
    if (!i->load && prev_nzcv && i->keep_nzcv) {
        // Compare into a scratch lane instead of clobbering NZCV.
        word(e,result==4 ? 0x5e20e401 : 0x5e60e401); // fcmeq s1,s0,s0 / d1,d0,d0
        word(e,0x1e260027); // fmov w7,s1
        e->retry[n]=e->len;
        word(e,0x34000007); // cbz w7,retry
        e->nzcv=prev_nzcv;
    } else {
        word(e,result==4 ? 0x1e202000 : 0x1e602000); // fcmp s0,s0 or d0,d0
        e->retry[n]=e->len;
        word(e,0x54000006); // b.vs retry
    }
    xmm_write_scalar(e,i->dst,0,result);
}

typedef struct { unsigned pos[16], n; } FailBr;

static inline void fail_br(Emit *e, FailBr *fb, uint32_t ins)
{
    if (fb->n<16) fb->pos[fb->n++]=e->len;
    else e->overflow=true;
    word(e,ins);
}

static inline unsigned emit_slow_begin(Emit *e, FailBr *fb)
{
    unsigned skip=e->len;
    word(e,0x14000000u); // b done
    for (unsigned k=0;k<fb->n;k++)
        if (!e->overflow) e->words[fb->pos[k]]|=((e->len-fb->pos[k])&0x7ffffu)<<5;
    return skip;
}

static inline void emit_slow_end(Emit *e, unsigned skip)
{
    if (!e->overflow) e->words[skip]|=(e->len-skip)&0x3ffffffu;
}

static inline void emit_fail_tail(Emit *e, FailBr *fb, unsigned n)
{
    unsigned skip=emit_slow_begin(e,fb);
    e->retry[n]=e->len;
    word(e,0x5400000eu); // b.al retry[n]
    emit_slow_end(e,skip);
}

static void emit_x87_guard(Emit *e, FailBr *fb, bool check_fcw, bool allow_any_rc)
{
    transfer(e,false,9,19,offsetof(X86System,cr0),1);
    word(e,0x121e0529u); // and w9,w9,#12 (EM|TS)
    transfer(e,false,11,19,offsetof(X86System,fpu_initialized),1);
    word(e,0x5200016bu); // eor w11,w11,#1
    word(e,0x2a0b0129u); // orr w9,w9,w11
    fail_br(e,fb,0x35000009u); // cbnz w9,fail
    if (check_fcw) {
        transfer(e,false,9,19,offsetof(X86System,fcw),2);
        literal(e,11,allow_any_rc ? 0x23fu : 0xe3fu);
        word(e,0x0a0b0129u); // and w9,w9,w11
        word(e,0x7108fd3fu); // cmp w9,#0x23f
        fail_br(e,fb,0x54000001u); // b.ne fail
    }
}

static void emit_x87_finite_d0(Emit *e, FailBr *fb)
{
    word(e,0x9e660001u); // fmov x1,d0
    word(e,0xd374f821u); // ubfx x1,x1,#52,#11
    word(e,0xf11ffc3fu); // cmp x1,#0x7ff
    fail_br(e,fb,0x54000000u); // b.eq fail
}

static void emit_st80_addr(Emit *e, unsigned dst, unsigned idx_reg)
{
    word(e,0x91000260u | ((uint32_t)offsetof(X86System,st)<<10) | dst); // add x(dst),x19,#st
    word(e,0x8b00080au | (idx_reg<<16) | (idx_reg<<5)); // add x10,x(idx),x(idx),lsl #2
    word(e,0x8b0a0400u | (dst<<5) | dst); // add x(dst),x(dst),x10,lsl #1
}

static void emit_x87_fast_transfer(Emit *e, const Ins *i, unsigned n)
{
    unsigned w=i->width, action=i->cc;
    FailBr fb={0};
    if (action==X87_LOAD || action==X87_INTEGER) {
        emit_x87_guard(e,&fb,false,true);
        if (action==X87_LOAD) {
            transfer(e,false,9,19,offsetof(X86System,fcw),2);
            literal(e,11,0x3fu);
            word(e,0x0a0b0129u); // and w9,w9,w11
            word(e,0x7100fd3fu); // cmp w9,#0x3f
            fail_br(e,&fb,0x54000001u); // b.ne fail
        }
        transfer(e,false,3,19,offsetof(X86System,fsw),2);
        word(e,0x530b3467u); // ubfx w7,w3,#11,#3 (top)
        word(e,0x11001ce7u); // add w7,w7,#7
        word(e,0x120008e7u); // and w7,w7,#7 (new_top)
        transfer(e,false,4,19,offsetof(X86System,ftw),1);
        word(e,0x5280002au); // movz w10,#1
        word(e,0x1ac72149u); // lsl w9,w10,w7
        word(e,0x6a09009fu); // tst w4,w9
        fail_br(e,&fb,0x54000001u); // b.ne fail (stack overflow)
        if (action==X87_INTEGER) {
            if (w==8) {
                word(e,0xf9400002u); // ldr x2,[x0]
                word(e,0x9374fc41u); // asr x1,x2,#52
                word(e,0x91000421u); // add x1,x1,#1
                word(e,0xf100083fu); // cmp x1,#2 (require |x2| < 2^52 => exact in FP64)
                fail_br(e,&fb,0x54000002u); // b.hs fail
                word(e,0x9e620040u); // scvtf d0,x2
            } else {
                word(e,0xb9400002u); // ldr w2,[x0]
                word(e,0x1e620040u); // scvtf d0,w2
            }
        } else if (w==10) {
            // Exact FP64 fast path when lossless, plus inline 10-byte 80-bit load
            // when low 11 mantissa bits or wide exponent require true 80-bit storage!
            unsigned raw_br[4], nraw=0;
            word(e,0xf9400001u); // ldr x1,[x0] (64-bit significand)
            word(e,0x79401002u); // ldrh w2,[x0,#8] (16-bit exp_sign)
            word(e,0x2a0203f1u); // mov w17,w2 (preserve raw exp_sign)
            word(e,0x1200384bu); // and w11,w2,#0x7fff
            word(e,0x530f7c42u); // lsr w2,w2,#15
            word(e,0xd3410042u); // lsl x2,x2,#63
            unsigned not_zero=e->len;
            word(e,0x3500000bu); // cbnz w11,not_zero
            raw_br[nraw++]=e->len;
            word(e,0xb5000001u); // cbnz x1,raw10 (subnormal)
            word(e,0x9e670040u); // fmov d0,x2
            unsigned done_ld10=e->len;
            word(e,0x14000000u); // b done_ld10
            if (!e->overflow) e->words[not_zero]|=((e->len-not_zero)&0x7ffffu)<<5;
            raw_br[nraw++]=e->len;
            word(e,0xb6f80001u); // tbz x1,#63,raw10 (unnormal)
            word(e,0xf240283fu); // tst x1,#0x7ff (require lossless FP64!)
            raw_br[nraw++]=e->len;
            word(e,0x54000001u); // b.ne raw10 (true 80-bit -> store raw 10 bytes inline)
            literal(e,10,15360);
            word(e,0x4b0a016bu); // sub w11,w11,w10
            word(e,0x5100056au); // sub w10,w11,#1
            word(e,0x711ff55fu); // cmp w10,#2045
            raw_br[nraw++]=e->len;
            word(e,0x54000008u); // b.hi raw10
            word(e,0xd34bf82au); // ubfx x10,x1,#11,#52
            word(e,0xaa0bd042u); // orr x2,x2,x11,lsl #52
            word(e,0xaa0a0042u); // orr x2,x2,x10
            word(e,0x9e670040u); // fmov d0,x2
            if (!e->overflow) e->words[done_ld10]|=(e->len-done_ld10)&0x3ffffffu;
            word(e,0x91000268u | ((uint32_t)offsetof(X86System,st_fp64)<<10)); // add x8,x19,#st_fp64
            word(e,0xfc277900u); // str d0,[x8,x7,lsl #3]
            transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
            word(e,0x2a090210u); // orr w16,w16,w9
            unsigned finish_ld10=e->len;
            word(e,0x14000000u); // b finish_ld10
            for (unsigned rk=0;rk<nraw;rk++) {
                if (!e->overflow) {
                    uint32_t insn=e->words[raw_br[rk]];
                    if ((insn&0x7e000000u)==0x36000000u)
                        e->words[raw_br[rk]]|=((e->len-raw_br[rk])&0x3fffu)<<5;
                    else
                        e->words[raw_br[rk]]|=((e->len-raw_br[rk])&0x7ffffu)<<5;
                }
            }
            emit_st80_addr(e,8,7);
            word(e,0xf9000101u); // str x1,[x8]
            word(e,0x79001111u); // strh w17,[x8,#8]
            transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
            word(e,0x0a290210u); // bic w16,w16,w9
            if (!e->overflow) e->words[finish_ld10]|=(e->len-finish_ld10)&0x3ffffffu;
            transfer(e,true,16,19,offsetof(X86System,st_fp64_mask),1);
            word(e,0x2a090084u); // orr w4,w4,w9
            transfer(e,true,4,19,offsetof(X86System,ftw),1);
            word(e,0x331508e3u); // bfi w3,w7,#11,#3
            transfer(e,true,3,19,offsetof(X86System,fsw),2);
            if (e->hvf) { emit_fail_tail(e,&fb,n); return; }
            unsigned skip=emit_slow_begin(e,&fb);
            mov(e,1,0);
            mov(e,0,19);
            literal(e,2,w);
            literal(e,3,action);
            invoke_nosimd(e,offsetof(Helpers,x87));
            e->retry[n]=e->len;
            word(e,0x34000000u); // cbz w0,retry
            emit_slow_end(e,skip);
            return;
        } else if (w==4) {
            word(e,0xbd400001u); // ldr s1,[x0]
            word(e,0x1e22c020u); // fcvt d0,s1
            emit_x87_finite_d0(e,&fb);
        } else {
            word(e,0xfd400000u); // ldr d0,[x0]
            emit_x87_finite_d0(e,&fb);
        }
        word(e,0x91000268u | ((uint32_t)offsetof(X86System,st_fp64)<<10)); // add x8,x19,#st_fp64
        word(e,0xfc277900u); // str d0,[x8,x7,lsl #3]
        word(e,0x2a090084u); // orr w4,w4,w9
        transfer(e,true,4,19,offsetof(X86System,ftw),1);
        transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x2a090210u); // orr w16,w16,w9
        transfer(e,true,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x331508e3u); // bfi w3,w7,#11,#3
        transfer(e,true,3,19,offsetof(X86System,fsw),2);
        if (e->hvf) { emit_fail_tail(e,&fb,n); return; }
        unsigned skip=emit_slow_begin(e,&fb);
        mov(e,1,0);
        mov(e,0,19);
        literal(e,2,w);
        literal(e,3,action);
        invoke_nosimd(e,offsetof(Helpers,x87));
        e->retry[n]=e->len;
        word(e,0x34000000u); // cbz w0,retry
        emit_slow_end(e,skip);
        return;
    }
    bool is_int=action>=X87_FIST;
    emit_x87_guard(e,&fb,true,is_int);
    transfer(e,false,3,19,offsetof(X86System,fsw),2);
    word(e,0x530b3467u); // ubfx w7,w3,#11,#3 (top)
    transfer(e,false,4,19,offsetof(X86System,ftw),1);
    transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
    word(e,0x5280002au); // movz w10,#1
    word(e,0x1ac72149u); // lsl w9,w10,w7
    unsigned raw80_br=0, raw80_done=0;
    if (!is_int && (w==8 || w==10)) {
        word(e,0x6a09009fu); // tst w4,w9
        fail_br(e,&fb,0x54000000u); // b.eq fail (empty slot)
        word(e,0x6a09021fu); // tst w16,w9
        raw80_br=e->len;
        word(e,0x54000000u); // b.eq raw80 (80-bit slot!)
    } else if (e->hvf && is_int) {
        word(e,0x6a09009fu); // tst w4,w9
        fail_br(e,&fb,0x54000000u); // b.eq fail (empty slot)
    } else {
        word(e,0x0a10008bu); // and w11,w4,w16
        word(e,0x6a09017fu); // tst w11,w9
        fail_br(e,&fb,0x54000000u); // b.eq fail (empty or 80-bit slot)
    }
    word(e,0x91000268u | ((uint32_t)offsetof(X86System,st_fp64)<<10)); // add x8,x19,#st_fp64
    if (e->hvf && is_int) {
        word(e,0x6a09021fu); // tst w16,w9
        unsigned int_raw=e->len;
        word(e,0x54000000u); // b.eq int_raw
        word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3]
        unsigned int_have=e->len;
        word(e,0x14000000u); // b int_have
        if (!e->overflow) e->words[int_raw]|=((e->len-int_raw)&0x7ffffu)<<5;
        word(e,0x2a0703eau); // mov w10,w7
        emit_tramp(e,TRAMP_X87_LD80,true);
        fail_br(e,&fb,0x3400000au); // cbz w10,fail
        word(e,0x1e604040u); // fmov d0,d2
        if (!e->overflow) e->words[int_have]|=(e->len-int_have)&0x3ffffffu;
    } else {
        word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3]
    }
    if (is_int) {
        word(e,0x1e602000u); // fcmp d0,d0
        fail_br(e,&fb,0x54000006u); // b.vs fail (NaN)
        word(e,0xd53b442au); // mrs x10,fpsr
        if (action==X87_FISTTP) {
            word(e,0x9e780002u); // fcvtzs x2,d0
        } else {
            // Support all 4 x87 RC modes (RN=0, RD=1, RU=2, RZ=3) natively (zero ftol retries!).
            transfer(e,false,1,19,offsetof(X86System,fcw),2);
            word(e,0x530a2c2bu); // ubfx w11,w1,#10,#2
            unsigned not_rn=e->len;
            word(e,0x3500000bu); // cbnz w11,not_rn
            word(e,0x9e600002u); // fcvtns x2,d0
            unsigned done_rn=e->len;
            word(e,0x14000000u); // b done_cvt
            if (!e->overflow) e->words[not_rn]|=((e->len-not_rn)&0x7ffffu)<<5;
            word(e,0x71000d7fu); // cmp w11,#3
            unsigned not_rz=e->len;
            word(e,0x54000001u); // b.ne not_rz
            word(e,0x9e780002u); // fcvtzs x2,d0
            unsigned done_rz=e->len;
            word(e,0x14000000u); // b done_cvt
            if (!e->overflow) e->words[not_rz]|=((e->len-not_rz)&0x7ffffu)<<5;
            word(e,0x7100057fu); // cmp w11,#1
            unsigned is_ru=e->len;
            word(e,0x54000001u); // b.ne is_ru
            word(e,0x9e700002u); // fcvtms x2,d0
            unsigned done_rd=e->len;
            word(e,0x14000000u); // b done_cvt
            if (!e->overflow) e->words[is_ru]|=((e->len-is_ru)&0x7ffffu)<<5;
            word(e,0x9e680002u); // fcvtps x2,d0
            if (!e->overflow) {
                e->words[done_rn]|=(e->len-done_rn)&0x3ffffffu;
                e->words[done_rz]|=(e->len-done_rz)&0x3ffffffu;
                e->words[done_rd]|=(e->len-done_rd)&0x3ffffffu;
            }
        }
        word(e,0xd51b442au); // msr fpsr,x10
        if (w==8) {
            word(e,0x9e660001u); // fmov x1,d0
            word(e,0xd374f821u); // ubfx x1,x1,#52,#11
            word(e,0xf110d03fu); // cmp x1,#1076 (|d0| < 2^53 => exact int64)
            fail_br(e,&fb,0x54000002u); // b.hs fail
            word(e,0xf9000002u); // str x2,[x0]
        } else {
            word(e,w==4 ? 0x93407c41u : 0x93403c41u); // sxtw/sxth x1,w2
            word(e,0xeb01005fu); // cmp x2,x1
            fail_br(e,&fb,0x54000001u); // b.ne fail (overflow/Inf)
            word(e,w==4 ? 0xb9000002u : 0x79000002u); // str/strh w2,[x0]
        }
    } else if (w==10) {
        // Lossless bit-exact FP64 -> 80-bit extended store!
        if (e->hvf) {
            word(e,0x92402c0au); // and x10,x0,#4095
            word(e,0xf13fd95fu); // cmp x10,#4086
            fail_br(e,&fb,0x54000008u); // b.hi fail (page boundary -> host)
        }
        emit_x87_finite_d0(e,&fb);
        word(e,0x9e660001u); // fmov x1,d0
        word(e,0xd37ffc22u); // lsr x2,x1,#63
        word(e,0x53114042u); // lsl w2,w2,#15
        word(e,0xd374f82bu); // ubfx x11,x1,#52,#11
        unsigned nz_st10=e->len;
        word(e,0x3500000bu); // cbnz w11,nz_st10
        word(e,0xd37ff82au); // lsl x10,x1,#1
        fail_br(e,&fb,0xb500000au); // cbnz x10,fail (subnormal)
        word(e,0xf900001fu); // str xzr,[x0]
        word(e,0x79001002u); // strh w2,[x0,#8]
        unsigned done_st10=e->len;
        word(e,0x14000000u); // b done_st10
        if (!e->overflow) e->words[nz_st10]|=((e->len-nz_st10)&0x7ffffu)<<5;
        literal(e,10,15360);
        word(e,0x0b0a016bu); // add w11,w11,w10
        word(e,0x2a02016bu); // orr w11,w11,w2
        word(e,0xd375d021u); // lsl x1,x1,#11
        word(e,0xb2410021u); // orr x1,x1,#(1ULL<<63)
        word(e,0xf9000001u); // str x1,[x0]
        word(e,0x7900100bu); // strh w11,[x0,#8]
        if (!e->overflow) e->words[done_st10]|=(e->len-done_st10)&0x3ffffffu;
    } else if (w==4) {
        word(e,0xd53b442au); // mrs x10,fpsr
        word(e,0x1e624000u); // fcvt s0,d0
        word(e,0xd51b442au); // msr fpsr,x10
        word(e,0x1e260001u); // fmov w1,s0
        word(e,0x53177821u); // ubfx w1,w1,#23,#8
        word(e,0x7103fc3fu); // cmp w1,#0xff
        fail_br(e,&fb,0x54000000u); // b.eq fail (float32 overflow/Inf/NaN)
        word(e,0xbd000000u); // str s0,[x0]
        word(e,0x12167863u); // and w3,w3,#~0x200 (clear C1)
        if (action==X87_STORE) transfer(e,true,3,19,offsetof(X86System,fsw),2);
    } else {
        emit_x87_finite_d0(e,&fb);
        word(e,0xfd000000u); // str d0,[x0]
    }
    if (raw80_br) {
        raw80_done=e->len;
        word(e,0x14000000u); // b raw80_done
        if (!e->overflow) e->words[raw80_br]|=((e->len-raw80_br)&0x7ffffu)<<5;
        if (w==10) {
            if (e->hvf) {
                word(e,0x92402c0au); // and x10,x0,#4095
                word(e,0xf13fd95fu); // cmp x10,#4086
                fail_br(e,&fb,0x54000008u); // b.hi fail (page boundary -> host)
            }
            emit_st80_addr(e,8,7);
            word(e,0xf9400101u); // ldr x1,[x8]
            word(e,0x79401102u); // ldrh w2,[x8,#8]
            word(e,0xf9000001u); // str x1,[x0]
            word(e,0x79001002u); // strh w2,[x0,#8]
        } else {
            // Bit-exact IEEE-754 RN 80-bit -> binary64 store (matches extended_to_double).
            emit_st80_addr(e,8,7);
            word(e,0xf9400101u); // ldr x1,[x8]
            word(e,0x79401102u); // ldrh w2,[x8,#8]
            word(e,0x1200384bu); // and w11,w2,#0x7fff
            word(e,0x530f7c42u); // lsr w2,w2,#15
            word(e,0xd3410042u); // lsl x2,x2,#63
            unsigned nz_r8=e->len;
            word(e,0x3500000bu); // cbnz w11,nz_r8
            fail_br(e,&fb,0xb5000001u); // cbnz x1,fail (subnormal)
            word(e,0xf9000002u); // str x2,[x0]
            unsigned z_done=e->len;
            word(e,0x14000000u); // b z_done
            if (!e->overflow) e->words[nz_r8]|=((e->len-nz_r8)&0x7ffffu)<<5;
            fail_br(e,&fb,0xb6f80001u); // tbz x1,#63,fail (unnormal)
            literal(e,10,15360);
            word(e,0x4b0a016bu); // sub w11,w11,w10 (e)
            word(e,0x5100056bu); // sub w11,w11,#1 (e - 1)
            word(e,0x711ff17fu); // cmp w11,#2044 (require 1 <= e <= 2045 => finite normal)
            fail_br(e,&fb,0x54000008u); // b.hi fail
            word(e,0xd34bfc2au); // lsr x10,x1,#11 (53-bit mantissa with leading 1)
            word(e,0x92402821u); // and x1,x1,#0x7ff (low 11 bits)
            word(e,0x92400148u); // and x8,x10,#1 (lsb for round-to-even)
            word(e,0x8b080021u); // add x1,x1,x8
            word(e,0xf110003fu); // cmp x1,#0x400
            word(e,0x9a8a954au); // cinc x10,x10,hi
            word(e,0x8b0bd042u); // add x2,x2,x11,lsl #52
            word(e,0x8b0a0042u); // add x2,x2,x10
            word(e,0xf9000002u); // str x2,[x0]
            if (!e->overflow) e->words[z_done]|=(e->len-z_done)&0x3ffffffu;
        }
        if (!e->overflow) e->words[raw80_done]|=(e->len-raw80_done)&0x3ffffffu;
    }
    if (action!=X87_STORE && action!=X87_FIST) {
        word(e,0x0a290084u); // bic w4,w4,w9
        transfer(e,true,4,19,offsetof(X86System,ftw),1);
        word(e,0x0a290210u); // bic w16,w16,w9
        transfer(e,true,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x110004e7u); // add w7,w7,#1
        word(e,0x120008e7u); // and w7,w7,#7
        word(e,0x331508e3u); // bfi w3,w7,#11,#3
        transfer(e,true,3,19,offsetof(X86System,fsw),2);
    }
    if (e->hvf) { emit_fail_tail(e,&fb,n); return; }
    unsigned skip=emit_slow_begin(e,&fb);
    mov(e,1,0);
    mov(e,0,19);
    literal(e,2,w);
    literal(e,3,action);
    invoke_nosimd(e,offsetof(Helpers,x87));
    e->retry[n]=e->len;
    word(e,0x34000000u); // cbz w0,retry
    emit_slow_end(e,skip);
}

static void emit_x87_fast_arith(Emit *e, const Ins *i, unsigned n)
{
    unsigned op=(unsigned)(i->imm>>8), m=(unsigned)(i->imm&255), field=(m>>3)&7;
    bool mem=i->load, dest_i=!mem && op!=0xd8;
    bool reverse=field>=4 && ((field&1)^dest_i);
    FailBr fb={0};
    emit_x87_guard(e,&fb,true,false);
    transfer(e,false,3,19,offsetof(X86System,fsw),2);
    word(e,0x530b3467u); // ubfx w7,w3,#11,#3 (top)
    transfer(e,false,4,19,offsetof(X86System,ftw),1);
    transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
    word(e,0x5280002au); // movz w10,#1
    word(e,0x1ac72149u); // lsl w9,w10,w7 (1<<top)
    if (e->hvf) {
        word(e,0x6a09009fu); // tst w4,w9
        fail_br(e,&fb,0x54000000u); // b.eq fail (empty top)
    } else {
        word(e,0x0a100091u); // and w17,w4,w16
        word(e,0x6a09023fu); // tst w17,w9
        fail_br(e,&fb,0x54000000u); // b.eq fail
    }
    word(e,0x91000268u | ((uint32_t)offsetof(X86System,st_fp64)<<10)); // add x8,x19,#st_fp64
    if (mem) {
        if (e->hvf) {
            word(e,0x6a09021fu); // tst w16,w9
            unsigned m_raw=e->len;
            word(e,0x54000000u); // b.eq m_raw
            word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3]
            unsigned m_have=e->len;
            word(e,0x14000000u); // b m_have
            if (!e->overflow) e->words[m_raw]|=((e->len-m_raw)&0x7ffffu)<<5;
            word(e,0x2a0703eau); // mov w10,w7
            emit_tramp(e,TRAMP_X87_LD80,true);
            fail_br(e,&fb,0x3400000au); // cbz w10,fail
            word(e,0x1e604040u); // fmov d0,d2
            if (!e->overflow) e->words[m_have]|=(e->len-m_have)&0x3ffffffu;
        } else {
            word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3] (st[top])
        }
        if (op==0xdc) word(e,0xfd400001u); // ldr d1,[x0]
        else { word(e,0xbd400001u); word(e,0x1e22c021u); } // ldr s1,[x0]; fcvt d1,s1
    } else {
        unsigned off=m&7;
        if (off) {
            word(e,0x110000eb | (off<<10)); // add w11,w7,#off
            word(e,0x1200096bu); // and w11,w11,#7 (idx)
            word(e,0x1acb2141u); // lsl w1,w10,w11 (1<<idx)
            if (e->hvf) {
                word(e,0x6a01009fu); // tst w4,w1
                fail_br(e,&fb,0x54000000u); // b.eq fail (empty idx)
            } else {
                word(e,0x6a01023fu); // tst w17,w1
                fail_br(e,&fb,0x54000000u); // b.eq fail
            }
        } else {
            word(e,0x2a0703ebu); // mov w11,w7
        }
        if (e->hvf) {
            // Load st[top] into d1 (or d0 if !dest_i) and st[idx] into the other,
            // converting 80-bit slots inline via TRAMP_X87_LD80 (zero VM-exits!).
            unsigned top_d=dest_i ? 1u : 0u;
            word(e,0x6a09021fu); // tst w16,w9
            unsigned t_raw=e->len;
            word(e,0x54000000u); // b.eq t_raw
            word(e,0xfc677900u | top_d); // ldr d(top_d),[x8,x7,lsl #3]
            unsigned t_have=e->len;
            word(e,0x14000000u); // b t_have
            if (!e->overflow) e->words[t_raw]|=((e->len-t_raw)&0x7ffffu)<<5;
            word(e,0x2a0703eau); // mov w10,w7
            emit_tramp(e,TRAMP_X87_LD80,true);
            fail_br(e,&fb,0x3400000au); // cbz w10,fail
            word(e,0x1e604040u | top_d); // fmov d(top_d),d2
            if (!e->overflow) e->words[t_have]|=(e->len-t_have)&0x3ffffffu;
            if (off) {
                unsigned idx_d=dest_i ? 0u : 1u;
                word(e,0x5280002au); // movz w10,#1
                word(e,0x1acb2141u); // lsl w1,w10,w11 (1<<idx)
                word(e,0x6a01021fu); // tst w16,w1
                unsigned i_raw=e->len;
                word(e,0x54000000u); // b.eq i_raw
                word(e,0xfc6b7900u | idx_d); // ldr d(idx_d),[x8,x11,lsl #3]
                unsigned i_have=e->len;
                word(e,0x14000000u); // b i_have
                if (!e->overflow) e->words[i_raw]|=((e->len-i_raw)&0x7ffffu)<<5;
                word(e,0x2a0b03eau); // mov w10,w11
                emit_tramp(e,TRAMP_X87_LD80,true);
                fail_br(e,&fb,0x3400000au); // cbz w10,fail
                word(e,0x1e604040u | idx_d); // fmov d(idx_d),d2
                if (!e->overflow) e->words[i_have]|=(e->len-i_have)&0x3ffffffu;
            } else {
                word(e,dest_i ? 0x1e604020u : 0x1e604001u); // fmov d0,d1 / d1,d0
            }
        } else if (dest_i) {
            word(e,0xfc6b7900u); // ldr d0,[x8,x11,lsl #3] (dst=idx)
            word(e,0xfc677901u); // ldr d1,[x8,x7,lsl #3] (other=top)
        } else {
            word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3] (dst=top)
            word(e,0xfc6b7901u); // ldr d1,[x8,x11,lsl #3] (other=idx)
        }
    }
    word(e,0xd53b442au); // mrs x10,fpsr
    if (field==0) word(e,0x1e612800u); // fadd d0,d0,d1
    else if (field==1) word(e,0x1e610800u); // fmul d0,d0,d1
    else if (field==4 || field==5) word(e,reverse ? 0x1e603820u : 0x1e613800u); // fsub
    else word(e,reverse ? 0x1e601820u : 0x1e611800u); // fdiv
    word(e,0xd51b442au); // msr fpsr,x10
    emit_x87_finite_d0(e,&fb);
    word(e,dest_i ? 0xfc2b7900u : 0xfc277900u); // str d0,[x8,x(dst),lsl #3]
    if (e->hvf) {
        if (dest_i) {
            word(e,0x5280002au); // movz w10,#1
            word(e,0x1acb2141u); // lsl w1,w10,w11 (1<<idx)
            word(e,0x2a010210u); // orr w16,w16,w1
        } else {
            word(e,0x2a090210u); // orr w16,w16,w9
        }
        if (op!=0xde) transfer(e,true,16,19,offsetof(X86System,st_fp64_mask),1);
    }
    if (op==0xde) {
        word(e,0x0a290084u); // bic w4,w4,w9
        transfer(e,true,4,19,offsetof(X86System,ftw),1);
        word(e,0x0a290210u); // bic w16,w16,w9
        transfer(e,true,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x110004e7u); // add w7,w7,#1
        word(e,0x120008e7u); // and w7,w7,#7
        word(e,0x331508e3u); // bfi w3,w7,#11,#3
        transfer(e,true,3,19,offsetof(X86System,fsw),2);
    }
    if (e->hvf) {
        emit_fail_tail(e,&fb,n);
    } else if (field<6) {
        unsigned skip=emit_slow_begin(e,&fb);
        if (mem) mov(e,1,0);
        else word(e,0xd2800001u); // mov x1,#0
        mov(e,0,19);
        literal(e,2,i->imm);
        invoke_nosimd(e,offsetof(Helpers,x87_arith));
        e->retry[n]=e->len;
        word(e,0x34000000u); // cbz w0,retry
        emit_slow_end(e,skip);
    } else if (!mem) {
        unsigned skip=emit_slow_begin(e,&fb);
        mov(e,0,19);
        transfer(e,false,1,20,offsetof(Slice,mem),8);
        literal(e,2,0);
        literal(e,3,i->imm);
        word(e,0x91000284u | (offsetof(Slice,failure)<<10)); // add x4,x20,#failure
        invoke(e,offsetof(Helpers,x87_op));
        e->retry[n]=e->len;
        word(e,0x34000000u); // cbz w0,retry
        emit_slow_end(e,skip);
    } else {
        emit_fail_tail(e,&fb,n);
    }
}

static void emit_x87_reg_slow(Emit *e, FailBr *fb, const Ins *i, unsigned n)
{
    if (e->hvf) { emit_fail_tail(e,fb,n); return; }
    unsigned skip=emit_slow_begin(e,fb);
    mov(e,0,19);
    literal(e,1,i->imm);
    invoke_nosimd(e,offsetof(Helpers,stack_reg));
    e->retry[n]=e->len;
    word(e,0x34000000u); // cbz w0,retry
    emit_slow_end(e,skip);
}

static bool emit_x87_fast_reg(Emit *e, const Ins *i, unsigned n)
{
    unsigned op=(unsigned)(i->imm>>8), m=(unsigned)(i->imm&255);
    FailBr fb={0};
    if ((op==0xda || op==0xdb) && m<0xe0) {
        // Inline FCMOVB/E/BE/U (0xda) / FCMOVNB/NE/NBE/NU (0xdb)
        emit_flush_flags(e);
        emit_x87_guard(e,&fb,false,true);
        transfer(e,false,3,19,offsetof(X86System,fsw),2);
        word(e,0x530b3467u); // ubfx w7,w3,#11,#3 (top)
        transfer(e,false,4,19,offsetof(X86System,ftw),1);
        transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x5280002au); // movz w10,#1
        word(e,0x1ac72149u); // lsl w9,w10,w7 (1<<top)
        word(e,0x6a09009fu); // tst w4,w9
        fail_br(e,&fb,0x54000000u); // b.eq fail (top empty)
        unsigned off=m&7;
        if (off) {
            word(e,0x110000ebu | (off<<10)); // add w11,w7,#off
            word(e,0x1200096bu); // and w11,w11,#7 (src)
        } else {
            word(e,0x2a0703ebu); // mov w11,w7
        }
        word(e,0x0a100091u); // and w17,w4,w16
        word(e,0x1acb2141u); // lsl w1,w10,w11 (1<<src)
        word(e,0x6a01023fu); // tst w17,w1
        fail_br(e,&fb,0x54000000u); // b.eq fail (src empty or 80-bit)
        static const unsigned masks[]={1,64,65,4};
        transfer(e,false,2,19,offsetof(X86System,frame.rflags),4);
        literal(e,1,masks[(m>>3)&3]);
        word(e,0x6a01005fu); // tst w2,w1
        unsigned skip_mv=e->len;
        word(e,op==0xdb ? 0x54000001u : 0x54000000u); // b.ne / b.eq skip_mv
        word(e,0x91000268u | ((uint32_t)offsetof(X86System,st_fp64)<<10)); // add x8,x19,#st_fp64
        word(e,0xfc6b7900u); // ldr d0,[x8,x11,lsl #3]
        word(e,0xfc277900u); // str d0,[x8,x7,lsl #3]
        word(e,0x2a090210u); // orr w16,w16,w9
        transfer(e,true,16,19,offsetof(X86System,st_fp64_mask),1);
        if (!e->overflow) e->words[skip_mv]|=((e->len-skip_mv)&0x7ffffu)<<5;
        emit_x87_reg_slow(e,&fb,i,n);
        return true;
    }
    bool is_fcomi=(op==0xdb || op==0xdf) && m>=0xe8;
    if (is_fcomi) emit_flush_flags(e);
    emit_x87_guard(e,&fb,false,true);
    transfer(e,false,3,19,offsetof(X86System,fsw),2);
    word(e,0x530b3467u); // ubfx w7,w3,#11,#3 (top)
    transfer(e,false,4,19,offsetof(X86System,ftw),1);
    transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
    word(e,0x5280002au); // movz w10,#1
    word(e,0x91000268u | ((uint32_t)offsetof(X86System,st_fp64)<<10)); // add x8,x19,#st_fp64
    if (op==0xd9 && (m<0xc8 || m==0xe8 || m==0xee)) {
        // FLD st(i), FLD1, FLDZ (handles both FP64 and 80-bit source slots!)
        word(e,0x11001cebu); // add w11,w7,#7
        word(e,0x1200096bu); // and w11,w11,#7 (dst=new_top)
        word(e,0x1acb2141u); // lsl w1,w10,w11 (1<<dst)
        word(e,0x6a01009fu); // tst w4,w1
        fail_br(e,&fb,0x54000001u); // b.ne fail (stack overflow)
        if (m<0xc8) {
            unsigned off=m&7;
            if (off) {
                word(e,0x110000e7u | (off<<10)); // add w7,w7,#off
                word(e,0x120008e7u); // and w7,w7,#7 (src)
            }
            word(e,0x1ac72149u); // lsl w9,w10,w7 (1<<src)
            word(e,0x6a09009fu); // tst w4,w9
            fail_br(e,&fb,0x54000000u); // b.eq fail (empty src)
            word(e,0x6a09021fu); // tst w16,w9
            unsigned raw_fld=e->len;
            word(e,0x54000000u); // b.eq raw_fld
            word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3]
            word(e,0xfc2b7900u); // str d0,[x8,x11,lsl #3]
            word(e,0x2a010210u); // orr w16,w16,w1
            unsigned done_fld=e->len;
            word(e,0x14000000u); // b done_fld
            if (!e->overflow) e->words[raw_fld]|=((e->len-raw_fld)&0x7ffffu)<<5;
            emit_st80_addr(e,8,7);
            word(e,0xf9400102u); // ldr x2,[x8]
            word(e,0x79401111u); // ldrh w17,[x8,#8]
            emit_st80_addr(e,8,11);
            word(e,0xf9000102u); // str x2,[x8]
            word(e,0x79001111u); // strh w17,[x8,#8]
            word(e,0x0a210210u); // bic w16,w16,w1
            if (!e->overflow) e->words[done_fld]|=(e->len-done_fld)&0x3ffffffu;
        } else {
            word(e,m==0xe8 ? 0x1e6e1000u : 0x9e6703e0u); // fmov d0,#1.0 / xzr
            word(e,0xfc2b7900u); // str d0,[x8,x11,lsl #3]
            word(e,0x2a010210u); // orr w16,w16,w1
        }
        word(e,0x2a010084u); // orr w4,w4,w1
        transfer(e,true,4,19,offsetof(X86System,ftw),1);
        transfer(e,true,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x33150963u); // bfi w3,w11,#11,#3
        transfer(e,true,3,19,offsetof(X86System,fsw),2);
        emit_x87_reg_slow(e,&fb,i,n);
        return true;
    }
    word(e,0x1ac72149u); // lsl w9,w10,w7 (1<<top)
    if (op==0xd9 && (m==0xe0 || m==0xe1)) {
        // FCHS / FABS (handles both FP64 and 80-bit slots!)
        word(e,0x6a09009fu); // tst w4,w9
        fail_br(e,&fb,0x54000000u); // b.eq fail
        word(e,0x6a09021fu); // tst w16,w9
        unsigned raw_sgn=e->len;
        word(e,0x54000000u); // b.eq raw_sgn
        word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3]
        word(e,m==0xe0 ? 0x1e614000u : 0x1e60c000u); // fneg / fabs d0,d0
        word(e,0xfc277900u); // str d0,[x8,x7,lsl #3]
        unsigned done_sgn=e->len;
        word(e,0x14000000u); // b done_sgn
        if (!e->overflow) e->words[raw_sgn]|=((e->len-raw_sgn)&0x7ffffu)<<5;
        emit_st80_addr(e,8,7);
        word(e,0x39402501u); // ldrb w1,[x8,#9]
        word(e,m==0xe0 ? 0x52190021u : 0x12001821u); // eor w1,w1,#0x80 / and w1,w1,#0x7f
        word(e,0x39002501u); // strb w1,[x8,#9]
        if (!e->overflow) e->words[done_sgn]|=(e->len-done_sgn)&0x3ffffffu;
        emit_x87_reg_slow(e,&fb,i,n);
        return true;
    }
    unsigned off=m&7;
    if (off) {
        word(e,0x110000ebu | (off<<10)); // add w11,w7,#off
        word(e,0x1200096bu); // and w11,w11,#7 (src)
    } else {
        word(e,0x2a0703ebu); // mov w11,w7
    }
    word(e,0x1acb2141u); // lsl w1,w10,w11 (1<<src)
    if (op==0xdd) {
        // FSTP st(i) (handles both FP64 and 80-bit slots!)
        word(e,0x6a09009fu); // tst w4,w9
        fail_br(e,&fb,0x54000000u); // b.eq fail (empty top)
        if (off) {
            word(e,0x6a09021fu); // tst w16,w9
            unsigned raw_fstp=e->len;
            word(e,0x54000000u); // b.eq raw_fstp
            word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3]
            word(e,0xfc2b7900u); // str d0,[x8,x11,lsl #3]
            word(e,0x2a010210u); // orr w16,w16,w1
            unsigned done_fstp=e->len;
            word(e,0x14000000u); // b done_fstp
            if (!e->overflow) e->words[raw_fstp]|=((e->len-raw_fstp)&0x7ffffu)<<5;
            emit_st80_addr(e,8,7);
            word(e,0xf9400102u); // ldr x2,[x8]
            word(e,0x79401111u); // ldrh w17,[x8,#8]
            emit_st80_addr(e,8,11);
            word(e,0xf9000102u); // str x2,[x8]
            word(e,0x79001111u); // strh w17,[x8,#8]
            word(e,0x0a210210u); // bic w16,w16,w1
            if (!e->overflow) e->words[done_fstp]|=(e->len-done_fstp)&0x3ffffffu;
        }
        word(e,0x2a010084u); // orr w4,w4,w1
        word(e,0x0a290084u); // bic w4,w4,w9
        transfer(e,true,4,19,offsetof(X86System,ftw),1);
        word(e,0x0a290210u); // bic w16,w16,w9
        transfer(e,true,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x110004e7u); // add w7,w7,#1
        word(e,0x120008e7u); // and w7,w7,#7
        word(e,0x331508e3u); // bfi w3,w7,#11,#3
        transfer(e,true,3,19,offsetof(X86System,fsw),2);
        emit_x87_reg_slow(e,&fb,i,n);
        return true;
    }
    word(e,0x0a100091u); // and w17,w4,w16
    word(e,0x6a09023fu); // tst w17,w9
    fail_br(e,&fb,0x54000000u); // b.eq fail
    word(e,0x6a01023fu); // tst w17,w1
    fail_br(e,&fb,0x54000000u); // b.eq fail
    word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3]
    word(e,0xfc6b7901u); // ldr d1,[x8,x11,lsl #3]
    if (op==0xd9) {
        // FXCH st(i)
        word(e,0xfc2b7900u); // str d0,[x8,x11,lsl #3]
        word(e,0xfc277901u); // str d1,[x8,x7,lsl #3]
        emit_x87_reg_slow(e,&fb,i,n);
        return true;
    }
    // FCOMI/FCOMIP/FUCOMI/FUCOMIP
    word(e,0x1e612000u); // fcmp d0,d1
    fail_br(e,&fb,0x54000006u); // b.vs fail (NaN)
    word(e,0x1a9f27e2u); // cset w2,lo (CF)
    word(e,0x1a9f17e1u); // cset w1,eq (ZF)
    word(e,0x2a011842u); // orr w2,w2,w1,lsl #6
    transfer(e,false,10,19,offsetof(X86System,frame.rflags),8);
    literal(e,8,0x8d5);
    word(e,0x8a28014au); // bic x10,x10,x8
    word(e,0xaa02014au); // orr x10,x10,x2
    transfer(e,true,10,19,offsetof(X86System,frame.rflags),8);
    if (op==0xdf) {
        word(e,0x0a290084u); // bic w4,w4,w9
        transfer(e,true,4,19,offsetof(X86System,ftw),1);
        word(e,0x0a290210u); // bic w16,w16,w9
        transfer(e,true,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x110004e7u); // add w7,w7,#1
        word(e,0x120008e7u); // and w7,w7,#7
        word(e,0x331508e3u); // bfi w3,w7,#11,#3
        transfer(e,true,3,19,offsetof(X86System,fsw),2);
    }
    emit_x87_reg_slow(e,&fb,i,n);
    return true;
}

static void emit_x87_fast_sqrt(Emit *e, unsigned n)
{
    FailBr fb={0};
    emit_x87_guard(e,&fb,true,false);
    transfer(e,false,3,19,offsetof(X86System,fsw),2);
    word(e,0x530b3467u); // ubfx w7,w3,#11,#3 (top)
    transfer(e,false,4,19,offsetof(X86System,ftw),1);
    transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
    word(e,0x0a100091u); // and w17,w4,w16
    word(e,0x5280002au); // movz w10,#1
    word(e,0x1ac72149u); // lsl w9,w10,w7
    word(e,0x6a09023fu); // tst w17,w9
    fail_br(e,&fb,0x54000000u); // b.eq fail
    word(e,0x91000268u | ((uint32_t)offsetof(X86System,st_fp64)<<10)); // add x8,x19,#st_fp64
    word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3]
    word(e,0x1e602008u); // fcmp d0,#0.0
    fail_br(e,&fb,0x5400000bu); // b.lt fail (negative or NaN)
    word(e,0xd53b442au); // mrs x10,fpsr
    word(e,0x1e61c000u); // fsqrt d0,d0
    word(e,0xd51b442au); // msr fpsr,x10
    emit_x87_finite_d0(e,&fb);
    word(e,0xfc277900u); // str d0,[x8,x7,lsl #3]
    if (e->hvf) { emit_fail_tail(e,&fb,n); return; }
    unsigned skip=emit_slow_begin(e,&fb);
    mov(e,0,19);
    transfer(e,false,1,20,offsetof(Slice,mem),8);
    literal(e,2,0);
    literal(e,3,0xd9fa);
    word(e,0x91000284u | (offsetof(Slice,failure)<<10)); // add x4,x20,#failure
    invoke(e,offsetof(Helpers,x87_op));
    e->retry[n]=e->len;
    word(e,0x34000000u); // cbz w0,retry
    emit_slow_end(e,skip);
}

static void emit_x87_fast_fprem(Emit *e, unsigned n)
{
    FailBr fb={0};
    emit_x87_guard(e,&fb,true,false);
    transfer(e,false,3,19,offsetof(X86System,fsw),2);
    word(e,0x530b3467u); // ubfx w7,w3,#11,#3 (top)
    transfer(e,false,4,19,offsetof(X86System,ftw),1);
    transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
    word(e,0x0a100091u); // and w17,w4,w16
    word(e,0x5280002au); // movz w10,#1
    word(e,0x1ac72149u); // lsl w9,w10,w7 (1<<top)
    word(e,0x6a09023fu); // tst w17,w9
    fail_br(e,&fb,0x54000000u); // b.eq fail
    word(e,0x110004ebu); // add w11,w7,#1
    word(e,0x1200096bu); // and w11,w11,#7 (st1)
    word(e,0x1acb2141u); // lsl w1,w10,w11 (1<<st1)
    word(e,0x6a01023fu); // tst w17,w1
    fail_br(e,&fb,0x54000000u); // b.eq fail
    word(e,0x91000268u | ((uint32_t)offsetof(X86System,st_fp64)<<10)); // add x8,x19,#st_fp64
    word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3] (st0)
    word(e,0xfc6b7901u); // ldr d1,[x8,x11,lsl #3] (st1)
    word(e,0x1e602028u); // fcmp d1,#0.0
    fail_br(e,&fb,0x54000000u); // b.eq fail (div0)
    fail_br(e,&fb,0x54000006u); // b.vs fail (NaN)
    word(e,0xd53b442au); // mrs x10,fpsr
    word(e,0x1e611802u); // fdiv d2,d0,d1
    word(e,0x1e65c043u); // frintz d3,d2
    word(e,0x9e780062u); // fcvtzs x2,d3
    word(e,0x1f418060u); // fmsub d0,d3,d1,d0
    word(e,0xd51b442au); // msr fpsr,x10
    word(e,0x9e660041u); // fmov x1,d2
    word(e,0xd374f821u); // ubfx x1,x1,#52,#11
    word(e,0xf110cc3fu); // cmp x1,#1075 (|q| >= 2^52 or Inf/NaN -> exact fallback)
    fail_br(e,&fb,0x54000002u); // b.hs fail
    emit_x87_finite_d0(e,&fb);
    word(e,0x1e602008u); // fcmp d0,#0.0
    fail_br(e,&fb,0x54000000u); // b.eq fail (exact zero remainder -> exact signed zero fallback)
    word(e,0xfc277900u); // str d0,[x8,x7,lsl #3]
    word(e,0xf100005fu); // cmp x2,#0
    word(e,0xda82a442u); // cneg x2,x2,lt (|q|)
    literal(e,1,0x4700);
    word(e,0x0a210063u); // bic w3,w3,w1 (clear C3,C2,C1,C0)
    word(e,0x33170043u); // bfi w3,w2,#9,#1 (C1 = q&1)
    word(e,0x53017c42u); // lsr w2,w2,#1
    word(e,0x33120043u); // bfi w3,w2,#14,#1 (C3 = (q>>1)&1)
    word(e,0x53017c42u); // lsr w2,w2,#1
    word(e,0x33180043u); // bfi w3,w2,#8,#1 (C0 = (q>>2)&1)
    transfer(e,true,3,19,offsetof(X86System,fsw),2);
    if (e->hvf) { emit_fail_tail(e,&fb,n); return; }
    unsigned skip=emit_slow_begin(e,&fb);
    mov(e,0,19);
    transfer(e,false,1,20,offsetof(Slice,mem),8);
    literal(e,2,0);
    literal(e,3,0xd9f8);
    word(e,0x91000284u | (offsetof(Slice,failure)<<10));
    invoke(e,offsetof(Helpers,x87_op));
    e->retry[n]=e->len;
    word(e,0x34000000u);
    emit_slow_end(e,skip);
}

// x9 = the place of an MMX register in the x87 registers. Leaves NZCV alone.
static void mmx_address(Emit *e, unsigned reg)
{
    word(e,0x91000269u | ((uint32_t)(offsetof(X86System,st)+10*reg)<<10)); // add x9,x19,#st[reg]
}

static void mmx_load(Emit *e, unsigned v, unsigned reg)
{
    mmx_address(e,reg);
    word(e,0xfd400120u | v); // ldr d(v),[x9]
}

// v0 to an MMX register. Sign and exponent of the x87 register become ones.
static void mmx_write(Emit *e, unsigned reg)
{
    mmx_address(e,reg);
    word(e,0xfd000120u); // str d0,[x9]
    word(e,0x529fffebu); // mov w11,#0xffff
    word(e,0x7900112bu); // strh w11,[x9,#8]
}

// One MMX instruction, its memory operand at x0. The interpreter takes over
// while the FPU is not the program's, and once when the x87 registers are in
// the translator's double form: its step converts them. Nothing is changed
// before the last access that can fault.
static void emit_mmx(Emit *e, const Ins *i, unsigned n, int prev_nzcv)
{
    FailBr fb={0};
    unsigned op=i->cc;
    bool flags=true; // NZCV survives
    if (i->load) {
        if (i->read==2) transfer(e,false,2,0,0,2);
        else scalar_load(e,0,i->read);
    }
    if (!e->mmx_run) {
        transfer(e,false,9,19,offsetof(X86System,cr0),1);
        word(e,0x121e0529u); // and w9,w9,#12 (EM|TS)
        transfer(e,false,11,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x2a0b0129u); // orr w9,w9,w11
        fail_br(e,&fb,0x35000009u); // cbnz w9,fail
        e->mmx_run=1;
    }
    if (op==0x77) {
        transfer(e,true,31,19,offsetof(X86System,ftw),1);
        e->mmx_run=1;
        goto done;
    }
    bool write=true;
    switch (op) {
    case 0x7e: case 0x7f: case 0xe7:
        mmx_load(e,0,i->src);
        if (i->store) {
            word(e,i->read==4 ? 0x1e260002u : 0x9e660002u); // fmov w2/x2,s0/d0
            transfer(e,true,2,0,0,i->read);
        } else if (op==0x7e) {
            word(e,i->read==4 ? 0x1e260002u : 0x9e660002u);
            put(e,2,i->dst,8);
        } else mmx_write(e,i->dst);
        write=false;
        break;
    case 0x6e:
        if (!i->load) {
            get(e,2,i->src,i->read);
            word(e,0x9e670040u); // fmov d0,x2
        }
        break;
    case 0x6f:
        if (!i->load) mmx_load(e,0,i->src);
        break;
    case 0xc4:
        if (!i->load) get(e,2,i->src,2);
        mmx_load(e,0,i->dst);
        xmm_ins_gpr(e,0,(unsigned)i->imm,2,2);
        break;
    case 0xc5:
        mmx_load(e,0,i->src);
        xmm_umov(e,2,0,(unsigned)i->imm,2);
        put(e,2,i->dst,8);
        write=false;
        break;
    case 0xd7:
        mmx_load(e,0,i->src);
        word(e,0x2f090400u); // ushr v0.8b,v0.8b,#7
        word(e,0x2f191400u); // usra v0.4h,v0.4h,#7
        word(e,0x2f321400u); // usra v0.2s,v0.2s,#14
        word(e,0x7f641400u); // usra d0,d0,#28
        word(e,0x0e013c02u); // umov w2,v0.b[0]
        put(e,2,i->dst,8);
        write=false;
        break;
    case 0x70: {
        uint64_t table=0;
        for (unsigned j=0;j<8;j++)
            table|=(uint64_t)(2*((i->imm>>(2*(j/2)))&3)+(j&1))<<(8*j);
        if (!i->load) mmx_load(e,0,i->src);
        literal(e,9,table);
        word(e,0x9e670122u); // fmov d2,x9
        word(e,0x0e020000u); // tbl v0.8b,{v0.16b},v2.8b
        break;
    }
    case 0x71: case 0x72: case 0x73:
        mmx_load(e,0,i->dst);
        if (i->neon) word(e,i->neon);
        break;
    case 0x2a:
        if (!i->load) mmx_load(e,0,i->src);
        word(e,i->neon);
        xmm_ins_lane(e,16+i->dst,0,0,0,8);
        e->xmm_z32&=(uint16_t)~(1u<<i->dst);
        write=false;
        // From memory it leaves the x87 state alone.
        if (i->load) goto done;
        break;
    case 0x2c: case 0x2d:
        // Both lanes in range before either can raise a flag.
        if (!i->load) word(e,0x1e604000u | ((16+i->src)<<5)); // fmov d0,d(src)
        word(e,0x4f215402u); // shl v2.4s,v0.4s,#1
        word(e,0x6eb0a842u); // umaxv s2,v2.4s
        word(e,0x0e043c47u); // umov w7,v2.s[0]
        literal(e,8,0x9e000000u); // 2^31 << 1
        word(e,0x6b0800ffu); // cmp w7,w8
        fail_br(e,&fb,0x54000002u); // b.hs fail
        convert_to_integer(e,i->neon);
        flags=false;
        break;
    default:
        if (!i->load) mmx_load(e,0,i->src);
        mmx_load(e,1,i->dst);
        if (op==0x63 || op==0x67 || op==0x6b) {
            word(e,0x6e180401u); // mov v1.d[1],v0.d[0]
        } else if ((op>=0xd1 && op<=0xd3) || op==0xe1 || op==0xe2 || (op>=0xf1 && op<=0xf3)) {
            // The whole quadword is the count: clamp it, NEON reads a byte.
            word(e,0x9e660002u); // fmov x2,d0
            word(e,0xd2800809u); // mov x9,#64
            word(e,0xeb09005fu); // cmp x2,x9
            word(e,0x9a893042u); // csel x2,x2,x9,lo
            if (op<0xf0) word(e,0xcb0203e2u); // neg x2,x2
            word(e,0x4e010c40u); // dup v0.16b,w2
            flags=false;
        }
        word(e,i->neon);
        if (op==0xe4 || op==0xe5) word(e,0x0f108400u); // shrn v0.4h,v0.4s,#16
        else if (op==0xf5) word(e,0x4ea0bc00u); // addp v0.4s,v0.4s,v0.4s
        else if (op==0xf6) word(e,0x2e303800u); // uaddlv h0,v0.8b
        break;
    }
    if (write) mmx_write(e,i->dst);
    if (e->mmx_run<2) {
        word(e,0x52801fe9u); // mov w9,#0xff
        transfer(e,true,9,19,offsetof(X86System,ftw),1);
        transfer(e,false,9,19,offsetof(X86System,fsw),2);
        word(e,0x12127129u); // and w9,w9,#~0x3800 (top = 0)
        transfer(e,true,9,19,offsetof(X86System,fsw),2);
        e->mmx_run=2;
    }
done:
    if (fb.n) emit_fail_tail(e,&fb,n);
    // The software address check compares; a hardware one does not.
    if (flags && (e->hvf || (!i->load && !i->store))) e->nzcv=prev_nzcv;
}

static void emit_one(Emit *e, const Ins *i, unsigned n)
{
    Kind k=i->kind;
    // What may touch the x87 registers, or whose they are, ends a run of MMX.
    if (k>POP_MEMORY && k!=XCHG && k!=SIGN_PAIR && !(k>=PUSH && k<=INDIRECT)) e->mmx_run=0;
    unsigned w=i->width;
    unsigned move_limit=16;
    int prev_nzcv=e->nzcv;
    int prev_tlb=e->tlb_live;
    unsigned prev_tlb_base=e->tlb_base;
    int64_t prev_tlb_disp=e->tlb_disp;
    e->nzcv=0;
    e->tlb_live=0;
    e->plain=false;
    if (k==NOP) { e->nzcv=prev_nzcv; e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; return; }
    if (k==PORT_IO || k==SOFTWARE_INT) {
        mov(e,0,19);
        transfer(e,false,1,20,offsetof(Slice,mem),8);
        literal(e,2,i->imm);
        if (k==SOFTWARE_INT) {
            literal(e,3,i->next);
            mov(e,4,20);
            invoke(e,offsetof(Helpers,trap));
        } else invoke(e,offsetof(Helpers,port));
        e->retry[n]=e->len;
        word(e,0x34000000);
        return;
    }
    if (k==X87_OP && i->imm==0x9b) {
        // Inline FWAIT: matches x86_wait_vector(s)==0 ((cr0&10)!=10 && !(fsw&128)), preserving NZCV & TLB.
        transfer(e,false,9,19,offsetof(X86System,cr0),1);
        word(e,0x53027d2au); // lsr w10,w9,#2 (bit 3 TS -> bit 1)
        word(e,0x0a0a0129u); // and w9,w9,w10 (bit 1 = MP & TS)
        word(e,0x121f0129u); // and w9,w9,#2
        transfer(e,false,10,19,offsetof(X86System,fsw),1);
        word(e,0x1219014au); // and w10,w10,#128 (ES)
        word(e,0x2a0a0129u); // orr w9,w9,w10
        e->retry[n]=e->len;
        word(e,0x35000009u); // cbnz w9,retry
        e->nzcv=prev_nzcv;
        e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp;
        return;
    }
    if (k==X87_OP && i->imm==0xdfe0) {
        // Inline FNSTSW AX: preserves NZCV, stack TLB (x5/x6), and x10/x0 TLB.
        transfer(e,false,9,19,offsetof(X86System,cr0),1);
        word(e,0x121e0529); // and w9,w9,#12 (EM|TS)
        transfer(e,false,11,19,offsetof(X86System,fpu_initialized),1);
        word(e,0x5200016b); // eor w11,w11,#1
        word(e,0x2a0b0129); // orr w9,w9,w11
        e->retry[n]=e->len;
        word(e,0x35000009); // cbnz w9,retry
        transfer(e,false,9,19,offsetof(X86System,fsw),2);
        word(e,0xb3403d35); // bfi x21,x9,#0,#16
        e->nzcv=prev_nzcv;
        if (prev_tlb_base!=0) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
        return;
    }
    if (k==X87_ARITH && !i->load) {
        if (e->fast_x87) {
            emit_x87_fast_arith(e,i,n);
            return;
        }
        mov(e,0,19);
        word(e,0xd2800001); // mov x1,#0
        literal(e,2,i->imm);
        invoke_nosimd(e,offsetof(Helpers,x87_arith));
        e->retry[n]=e->len;
        word(e,0x34000000); // cbz w0,retry
        return;
    }
    if (k==X87_OP && i->imm==0xd9fa && e->fast_x87) {
        emit_x87_fast_sqrt(e,n);
        return;
    }
    if (k==X87_OP && i->imm==0xd9f8 && e->fast_x87) {
        emit_x87_fast_fprem(e,n);
        return;
    }
    if (k==X87_OP && e->fast_x87 && (i->imm>>8)==0xd9 && (i->imm&255)>=0xe9 && (i->imm&255)<=0xed) {
        // Inline bit-exact 80-bit FLDL2T/FLDL2E/FLDPI/FLDLG2/FLDLN2 (zero BRK #2 VM-exits!)
        unsigned idx=(unsigned)(i->imm&255)-0xe9u;
        static const uint64_t mantissa[5]={
            0xd49a784bcd1b8afeull, 0xb8aa3b295c17f0bcull,
            0xc90fdaa22168c235ull, 0x9a209a84fbcff799ull,
            0xb17217f7d1cf79acull
        };
        static const uint16_t exp[5]={16384,16383,16384,16381,16382};
        FailBr fb={0};
        emit_x87_guard(e,&fb,false,true);
        transfer(e,false,9,19,offsetof(X86System,fcw),2);
        word(e,0x7216053fu); // tst w9,#0xc00 (require default RN)
        fail_br(e,&fb,0x54000001u); // b.ne fail
        transfer(e,false,3,19,offsetof(X86System,fsw),2);
        word(e,0x530b3467u); // ubfx w7,w3,#11,#3
        word(e,0x11001ce7u); // add w7,w7,#7
        word(e,0x120008e7u); // and w7,w7,#7 (new_top)
        transfer(e,false,4,19,offsetof(X86System,ftw),1);
        word(e,0x5280002au); // movz w10,#1
        word(e,0x1ac72149u); // lsl w9,w10,w7
        word(e,0x6a09009fu); // tst w4,w9
        fail_br(e,&fb,0x54000001u); // b.ne fail (stack overflow)
        emit_st80_addr(e,8,7);
        literal(e,1,mantissa[idx]);
        literal(e,2,exp[idx]);
        word(e,0xf9000101u); // str x1,[x8]
        word(e,0x79001102u); // strh w2,[x8,#8]
        word(e,0x2a090084u); // orr w4,w4,w9
        transfer(e,true,4,19,offsetof(X86System,ftw),1);
        transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x0a290210u); // bic w16,w16,w9
        transfer(e,true,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x331508e3u); // bfi w3,w7,#11,#3
        transfer(e,true,3,19,offsetof(X86System,fsw),2);
        if (e->hvf) { emit_fail_tail(e,&fb,n); return; }
        unsigned skip=emit_slow_begin(e,&fb);
        mov(e,0,19);
        transfer(e,false,1,20,offsetof(Slice,mem),8);
        literal(e,2,0);
        literal(e,3,i->imm);
        word(e,0x91000284u | (offsetof(Slice,failure)<<10));
        invoke(e,offsetof(Helpers,x87_op));
        e->retry[n]=e->len;
        word(e,0x34000000u);
        emit_slow_end(e,skip);
        return;
    }
    if (k==X87_OP && e->fast_x87 && i->imm==0xd9fc) {
        // Inline FRNDINT (all 4 RC modes; falls back to BRK #2 / x87_op on 80-bit or non-finite!)
        FailBr fb={0};
        emit_x87_guard(e,&fb,true,true);
        transfer(e,false,3,19,offsetof(X86System,fsw),2);
        word(e,0x530b3467u); // ubfx w7,w3,#11,#3
        transfer(e,false,4,19,offsetof(X86System,ftw),1);
        transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x0a100091u); // and w17,w4,w16
        word(e,0x5280002au); // movz w10,#1
        word(e,0x1ac72149u); // lsl w9,w10,w7
        word(e,0x6a09023fu); // tst w17,w9
        fail_br(e,&fb,0x54000000u); // b.eq fail
        word(e,0x91000268u | ((uint32_t)offsetof(X86System,st_fp64)<<10));
        word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3]
        emit_x87_finite_d0(e,&fb);
        transfer(e,false,1,19,offsetof(X86System,fcw),2);
        word(e,0x530a2c2bu); // ubfx w11,w1,#10,#2
        word(e,0xd53b442au); // mrs x10,fpsr
        unsigned not_rn=e->len;
        word(e,0x3500000bu); // cbnz w11,not_rn
        word(e,0x1e644000u); // frintn d0,d0
        unsigned d_rn=e->len;
        word(e,0x14000000u);
        if (!e->overflow) e->words[not_rn]|=((e->len-not_rn)&0x7ffffu)<<5;
        word(e,0x71000d7fu); // cmp w11,#3
        unsigned not_rz=e->len;
        word(e,0x54000001u); // b.ne not_rz
        word(e,0x1e65c000u); // frintz d0,d0
        unsigned d_rz=e->len;
        word(e,0x14000000u);
        if (!e->overflow) e->words[not_rz]|=((e->len-not_rz)&0x7ffffu)<<5;
        word(e,0x7100057fu); // cmp w11,#1
        unsigned is_ru=e->len;
        word(e,0x54000001u); // b.ne is_ru
        word(e,0x1e654000u); // frintm d0,d0
        unsigned d_rd=e->len;
        word(e,0x14000000u);
        if (!e->overflow) e->words[is_ru]|=((e->len-is_ru)&0x7ffffu)<<5;
        word(e,0x1e64c000u); // frintp d0,d0
        if (!e->overflow) {
            e->words[d_rn]|=(e->len-d_rn)&0x3ffffffu;
            e->words[d_rz]|=(e->len-d_rz)&0x3ffffffu;
            e->words[d_rd]|=(e->len-d_rd)&0x3ffffffu;
        }
        word(e,0xd51b442au); // msr fpsr,x10
        word(e,0xfc277900u); // str d0,[x8,x7,lsl #3]
        unsigned skip=emit_slow_begin(e,&fb);
        if (e->hvf) {
            literal(e,0,0xd9fc);
            word(e,0xd4200040u); // brk #2
        } else {
            mov(e,0,19);
            transfer(e,false,1,20,offsetof(Slice,mem),8);
            literal(e,2,0);
            literal(e,3,0xd9fc);
            word(e,0x91000284u | (offsetof(Slice,failure)<<10));
            invoke(e,offsetof(Helpers,x87_op));
            e->retry[n]=e->len;
            word(e,0x34000000u);
        }
        emit_slow_end(e,skip);
        return;
    }
    if (k==X87_OP && e->fast_x87 && i->imm==0xd9fd) {
        // Inline FSCALE (normal non-zero FP64 st(0), |st(1)| < 1024, normal result!)
        FailBr fb={0};
        emit_x87_guard(e,&fb,true,true);
        transfer(e,false,3,19,offsetof(X86System,fsw),2);
        word(e,0x530b3467u); // ubfx w7,w3,#11,#3
        transfer(e,false,4,19,offsetof(X86System,ftw),1);
        transfer(e,false,16,19,offsetof(X86System,st_fp64_mask),1);
        word(e,0x0a100091u); // and w17,w4,w16
        word(e,0x5280002au); // movz w10,#1
        word(e,0x1ac72149u); // lsl w9,w10,w7
        word(e,0x6a09023fu); // tst w17,w9
        fail_br(e,&fb,0x54000000u); // b.eq fail
        word(e,0x110004ebu); // add w11,w7,#1
        word(e,0x1200096bu); // and w11,w11,#7
        word(e,0x1acb2141u); // lsl w1,w10,w11
        word(e,0x6a01023fu); // tst w17,w1
        fail_br(e,&fb,0x54000000u); // b.eq fail
        word(e,0x91000268u | ((uint32_t)offsetof(X86System,st_fp64)<<10));
        word(e,0xfc677900u); // ldr d0,[x8,x7,lsl #3]
        word(e,0xfc6b7901u); // ldr d1,[x8,x11,lsl #3]
        word(e,0x9e660001u); // fmov x1,d0
        word(e,0xd374f822u); // ubfx x2,x1,#52,#11 (e0)
        word(e,0xd100044au); // sub x10,x2,#1
        word(e,0xf11ff55fu); // cmp x10,#2045 (require normal non-zero st0)
        fail_br(e,&fb,0x54000008u); // b.hi fail
        word(e,0x9e66002au); // fmov x10,d1
        word(e,0xd374f94au); // ubfx x10,x10,#52,#11 (exp of st1)
        word(e,0xf110215fu); // cmp x10,#1032 (require |st1| < 1024 and finite)
        fail_br(e,&fb,0x54000002u); // b.hs fail
        word(e,0xd53b4429u); // mrs x9,fpsr
        word(e,0x9e78002au); // fcvtzs x10,d1
        word(e,0xd51b4429u); // msr fpsr,x9
        word(e,0x8b0a0042u); // add x2,x2,x10 (e_new)
        word(e,0xd100044au); // sub x10,x2,#1
        word(e,0xf11ff55fu); // cmp x10,#2045 (require normal result)
        fail_br(e,&fb,0x54000008u); // b.hi fail
        word(e,0xb34c2841u); // bfi x1,x2,#52,#11
        word(e,0x9e670020u); // fmov d0,x1
        word(e,0xfc277900u); // str d0,[x8,x7,lsl #3]
        unsigned skip=emit_slow_begin(e,&fb);
        if (e->hvf) {
            literal(e,0,0xd9fd);
            word(e,0xd4200040u); // brk #2
        } else {
            mov(e,0,19);
            transfer(e,false,1,20,offsetof(Slice,mem),8);
            literal(e,2,0);
            literal(e,3,0xd9fd);
            word(e,0x91000284u | (offsetof(Slice,failure)<<10));
            invoke(e,offsetof(Helpers,x87_op));
            e->retry[n]=e->len;
            word(e,0x34000000u);
        }
        emit_slow_end(e,skip);
        return;
    }
    if (k==X87_OP && e->hvf && e->fast_x87 && ((i->imm>>8)==0xd9) &&
        ((i->imm&255)==0xf0 || (i->imm&255)==0xf1 ||
         (i->imm&255)==0xf3 || (i->imm&255)==0xf9 || (i->imm&255)>=0xfe)) {
        literal(e,0,i->imm);
        word(e,0xd4200040u); // brk #2 (in-place HVF transcendental/constant!)
        e->nzcv=prev_nzcv;
        return;
    }
    if (is_x87_cw(i)) {
        // Inline FLDCW/FNSTCW: check #NM / uninitialized FPU BEFORE memory access!
        transfer(e,false,9,19,offsetof(X86System,cr0),1);
        word(e,0x121e0529u); // and w9,w9,#12 (EM|TS)
        transfer(e,false,11,19,offsetof(X86System,fpu_initialized),1);
        word(e,0x5200016bu); // eor w11,w11,#1
        word(e,0x2a0b0129u); // orr w9,w9,w11
        e->retry[n]=e->len;
        word(e,0x35000009u); // cbnz w9,retry
    } else if (k==X87_OP || k==FP_HELPER) {
        mov(e,0,19);
        transfer(e,false,1,20,offsetof(Slice,mem),8);
        if (k==FP_HELPER ? (i->fp&(1u<<24))!=0 : i->load) effective(e,&i->addr);
        else literal(e,2,0);
        literal(e,3,k==FP_HELPER ? i->fp : i->imm);
        word(e,0x91000284 | (offsetof(Slice,failure)<<10)); // add x4,x20,#failure
        invoke(e,k==FP_HELPER ? offsetof(Helpers,fp) : offsetof(Helpers,x87_op));
        e->retry[n]=e->len;
        word(e,0x34000000);
        return;
    }
    if (k==X87_REG) {
        if (e->fast_x87 && emit_x87_fast_reg(e,i,n)) return;
        unsigned op=(unsigned)(i->imm>>8), m=(unsigned)(i->imm&255);
        if (op==0xdb && m<0xe0) emit_flush_flags(e);
        else if (op==0xdb || op==0xdf) emit_clear_lazy_flags(e);
        mov(e,0,19);
        literal(e,1,i->imm);
        invoke_nosimd(e,offsetof(Helpers,stack_reg));
        e->retry[n]=e->len;
        word(e,0x34000000);
        return;
    }
    if (k==INVALIDATE_CACHE) return; // coherent on this single CPU
    if (k==CPU_ID) {
        mov(e,0,19);
        transfer(e,false,1,20,offsetof(Slice,mem),8);
        invoke(e,offsetof(Helpers,cpuid));
        return;
    }
    if (k==IRET64 || k==FAR_RETURN || k==SEG_LOAD || k==TABLE_LOAD ||
        (k==FX_MEMORY && !(e->hvf && is_mxcsr_op(i))) || k==MSR || k==MONITOR_WAIT) {
        mov(e,0,19);
        if (k==MSR) {
            literal(e,1,i->imm);
            invoke(e,offsetof(Helpers,msr));
        } else {
            transfer(e,false,1,20,offsetof(Slice,mem),8);
            if (k==IRET64) invoke(e,offsetof(Helpers,iret));
            else if (k==FAR_RETURN) invoke(e,offsetof(Helpers,far_return));
            else if (k==MONITOR_WAIT) {
                literal(e,2,i->imm);
                literal(e,3,i->cc);
                invoke(e,offsetof(Helpers,monitor));
            } else {
                if ((k==SEG_LOAD || k==TABLE_LOAD) && !i->load) get(e,2,i->src,2);
                else effective(e,&i->addr);
                literal(e,3,i->imm);
                if (k==SEG_LOAD || k==TABLE_LOAD) literal(e,4,i->load);
                if (k==FX_MEMORY) word(e,0x91000284 | (offsetof(Slice,failure)<<10));
                invoke(e,k==SEG_LOAD ? offsetof(Helpers,segment) :
                         k==TABLE_LOAD ? offsetof(Helpers,table) : offsetof(Helpers,fx));
            }
        }
        e->retry[n]=e->len;
        word(e,0x34000000);
        return;
    }
    if (k==SYSCALL64 || k==SYSRET64 || k==SYSENTER32 || k==SYSEXIT32) {
        mov(e,0,19);
        literal(e,1,i->next);
        literal(e,2,k);
        invoke(e,offsetof(Helpers,gate));
        e->retry[n]=e->len;
        word(e,0x34000000); // cbz w0,retry
        return;
    }
    if (k==CLEAR_FLAG || k==ENABLE_IRQ) {
        emit_flush_flags(e);
        transfer(e,false,1,19,offsetof(X86System,frame.rflags),8);
        if (k==ENABLE_IRQ) {
            word(e,0xf277003f); // tst x1,#512
            word(e,0x1a9f17e3); // cset w3,eq
            transfer(e,true,3,19,offsetof(X86System,shadow),1);
            literal(e,2,512);
            word(e,0xaa020021); // orr x1,x1,x2
        } else {
            literal(e,2,i->imm);
            word(e,i->cc ? 0xaa020021 : 0x8a220021); // orr / bic
        }
        transfer(e,true,1,19,offsetof(X86System,frame.rflags),8);
        return;
    }
    if (k==FENCE) {
        if (e->smp) word(e,0xd5033bbfu); // dmb ish
#ifdef PT_XNU_PROFILE
        unsigned off=offsetof(X86System,translated_fences)+8*i->imm;
        transfer(e,false,9,19,off,8);
        word(e,0x91000529); // add x9,x9,#1
        transfer(e,true,9,19,off,8);
#endif
        e->nzcv=prev_nzcv;
        e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp;
        return;
    }
    if (k==RDTSC) {
        if (e->smp) {
#if defined(__aarch64__)
            uint64_t frq=0;
            __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
            if (frq==1000000000ull && !e->hvf) {
                transfer(e,false,1,19,offsetof(X86System,smp),8);
                word(e,0xd53be040u); // mrs x0,cntvct_el0
                transfer(e,false,2,1,offsetof(X86SMP,host_t0_cnt),8);
                transfer(e,false,3,1,offsetof(X86SMP,tsc_offset),8);
                word(e,0xcb020000u); // sub x0,x0,x2
                word(e,0x8b000460u); // add x0,x3,x0,lsl #1
                word(e,0xd360fc02u); // lsr x2,x0,#32
                put(e,0,0,4);
                put(e,2,2,4);
                return;
            }
#endif
            if (e->hvf && e->hvf_tsc) {
                // x86_smp_now_ticks: (counter - t0) * 2 GHz / 24 MHz + offset
                word(e,0xd53be040u); // mrs x0,cntvct_el0
                word(e,0xf9440282u); // ldr x2,[x20,#2048] (host_t0_cnt)
                word(e,0xf9440683u); // ldr x3,[x20,#2056] (tsc_offset)
                word(e,0xcb020000u); // sub x0,x0,x2
                word(e,0xd2801f42u); // mov x2,#250
                word(e,0x9b027c00u); // mul x0,x0,x2
                word(e,0xd2800062u); // mov x2,#3
                word(e,0x9ac20800u); // udiv x0,x0,x2
                word(e,0x8b030000u); // add x0,x0,x3
                word(e,0xd360fc02u); // lsr x2,x0,#32
                put(e,0,0,4);
                put(e,2,2,4);
                return;
            }
            mov(e,0,19);
            invoke(e,offsetof(Helpers,rdtsc));
            word(e,0xd360fc02u); // lsr x2,x0,#32
            put(e,0,0,4);
            put(e,2,2,4);
            return;
        }
        // Current architectural tick = ticks_end - remaining_at_start + n.
        // In !recovery, subs x12,#block_count already ran at block entry.
        transfer(e,false,1,20,offsetof(Slice,ticks_end),8);
        word(e,0xcb0c0021); // sub x1,x1,x12
        if (!e->recovery) {
            unsigned back=e->block_count-n;
            if (back) word(e,0xd1000021 | (back<<10)); // sub x1,x1,#(count-n)
        } else if (n) word(e,0x91000021 | (n<<10)); // add x1,x1,#n
        word(e,0xd360fc22); // lsr x2,x1,#32
        put(e,1,0,4);
        put(e,2,2,4);
        return;
    }
    if (k==LEA) {
        const Address *a=&i->addr;
        bool small_self=w>=4 && i->dst<8 && a->base==i->dst && a->index==NONE &&
                        !a->gs && (w==4 || !a->narrow);
        unsigned dst=resident_gpr(e,i->dst), base=resident_gpr(e,a->base);
        unsigned index=resident_gpr(e,a->index);
        if (small_self || (e->direct_lea && w>=4 && dst && base && !a->gs && (a->index==NONE || index))) {
            // Consume both inputs before writing the displacement. The result
            // can alias either input, and a W write also clears the upper bits.
            bool narrow=w==4 || a->narrow;
            if (a->index!=NONE) {
                word(e,(narrow ? 0x0b000000u : 0x8b000000u) |
                       (index<<16) | (a->scale<<10) | (base<<5) | dst);
                if (a->disp) offset(e,dst,a->disp,narrow);
            } else if (a->disp) {
                offset_from(e,dst,base,a->disp,narrow);
            } else if (dst!=base || narrow) {
                word(e,(narrow ? 0x2a0003e0u : 0xaa0003e0u) | (base<<16) | dst);
            }
        } else {
            effective(e,&i->addr);
            put(e,2,i->dst,w);
        }
        e->nzcv=prev_nzcv;
        if (i->dst!=prev_tlb_base || (small_self && ((int64_t)i->addr.disp>=-256 && (int64_t)i->addr.disp<=256))) {
            e->tlb_live=prev_tlb;
            e->tlb_base=prev_tlb_base;
            e->tlb_disp=(i->dst==prev_tlb_base) ? prev_tlb_disp-(int64_t)i->addr.disp : prev_tlb_disp;
        }
        return;
    }
    if (k==MOV && !i->load && !i->store && w>=4 && resident_gpr(e,i->dst)) {
        unsigned dr=resident_gpr(e,i->dst);
        if (i->src==NONE) literal(e,dr,w==4 ? (uint32_t)i->imm : i->imm);
        else get(e,dr,i->src,i->read);
        e->nzcv=prev_nzcv;
        if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
        return;
    }
    if (k==MOV && !i->load && !i->store && w>=4 && i->dst>=8 && i->dst<16) {
        if (i->src==NONE) literal(e,2,w==4 ? (uint32_t)i->imm : i->imm);
        else get(e,2,i->src,i->read);
        transfer(e,true,2,19,SLOT(i->dst),8);
        e->nzcv=prev_nzcv;
        if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
        return;
    }
    if (k==EXTEND && !i->load && !i->store && w>=4 && resident_gpr(e,i->dst) && i->src<8) {
        unsigned dr=resident_gpr(e,i->dst), sr=21+i->src;
        word(e,(w==8 ? 0x93400000u : 0x13000000u) | ((i->read*8u-1u)<<10) | (sr<<5) | dr);
        e->nzcv=prev_nzcv;
        if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
        return;
    }
    if (k==EXTEND && !i->load && !i->store && w>=4 && i->dst>=8 && i->dst<16 && i->src<8) {
        unsigned sr=21+i->src;
        word(e,(w==8 ? 0x93400000u : 0x13000000u) | ((i->read*8u-1u)<<10) | (sr<<5) | 2u);
        transfer(e,true,2,19,SLOT(i->dst),8);
        e->nzcv=prev_nzcv;
        if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
        return;
    }
    if (!i->preserve && !i->load && !i->store && w>=4 && resident_gpr(e,i->dst)) {
        unsigned dr=resident_gpr(e,i->dst);
        if (k==IMUL && i->src<8) {
            unsigned sr=21+i->src;
            if (i->immediate_product) {
                literal(e,2,w==4 ? (uint32_t)i->imm : i->imm);
                word(e,(w==8 ? 0x9b007c00u : 0x1b007c00u) | (2u<<16) | (sr<<5) | dr);
            } else {
                word(e,(w==8 ? 0x9b007c00u : 0x1b007c00u) | (sr<<16) | (dr<<5) | dr);
            }
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if (k==NEG) {
            word(e,(w==8 ? 0xcb0003e0u : 0x4b0003e0u) | (dr<<16) | dr);
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if ((k==ADD || k==SUB || k==INC || k==DEC) && i->src==NONE) {
            int64_t delta=(int64_t)((k==SUB || k==DEC) ? -i->imm : i->imm);
            offset(e,dr,(uint64_t)delta,w==4);
            if (i->dst!=prev_tlb_base || (delta>=-256 && delta<=256)) {
                e->tlb_live=prev_tlb;
                e->tlb_base=prev_tlb_base;
                e->tlb_disp=(i->dst==prev_tlb_base) ? prev_tlb_disp-delta : prev_tlb_disp;
            }
            return;
        }
        if ((k==ADD || k==SUB || k==AND || k==OR || k==XOR) && resident_gpr(e,i->src)) {
            unsigned sr=resident_gpr(e,i->src);
            uint32_t wide=w==8 ? 0x80000000u : 0;
            uint32_t op=k==ADD ? 0x0b000000u : k==SUB ? 0x4b000000u :
                        k==AND ? 0x0a000000u : k==OR ? 0x2a000000u : 0x4a000000u;
            word(e,wide | op | (sr<<16) | (dr<<5) | dr);
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if ((k==ADC || k==SBB) && (prev_nzcv==1 || prev_nzcv==2) && (i->src<8 || i->src==NONE)) {
            unsigned sr=i->src<8 ? 21u+i->src : 31u;
            uint32_t sf=w==8 ? 0x80000000u : 0;
            if (i->src==NONE) {
                uint64_t imm=w==4 ? (uint32_t)i->imm : i->imm;
                if (imm!=0) { literal(e,2,imm); sr=2; }
            }
            if (k==ADC) {
                if (prev_nzcv==1) { word(e,0x1a9f27e9u); word(e,0x7100053fu); }
                word(e,sf | 0x1a000000u | (sr<<16) | (dr<<5) | dr);
            } else {
                if (prev_nzcv==2) { word(e,0x1a9f37e9u); word(e,0x6b0903ffu); }
                word(e,sf | 0x5a000000u | (sr<<16) | (dr<<5) | dr);
            }
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if ((k==AND || k==OR || k==XOR) && i->src==NONE) {
            uint64_t imm=w==4 ? (uint32_t)i->imm : i->imm;
            if (k==AND && (imm==0xff || imm==0xffff)) {
                word(e,(imm==0xff ? 0x53001c00u : 0x53003c00u) | (dr<<5) | dr);
            } else {
                uint32_t sf=w==8 ? 0x80000000u : 0;
                uint32_t op=k==AND ? 0x0a000000u : k==OR ? 0x2a000000u : 0x4a000000u;
                literal(e,2,imm);
                word(e,sf | op | (2u<<16) | (dr<<5) | dr);
            }
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if (!i->variable && (k==SHL || k==SHR || k==SAR)) {
            unsigned bits=w==8 ? 64u : 32u;
            unsigned sh=(unsigned)(i->imm&(bits-1));
            if (!sh) { e->nzcv=prev_nzcv; e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; return; }
            if (k==SHL) {
                word(e,(w==8 ? 0xd3400000u : 0x53000000u) |
                       (((bits-sh)&(bits-1))<<16) | ((bits-1-sh)<<10) | (dr<<5) | dr);
            } else if (k==SHR) {
                word(e,(w==8 ? 0xd340fc00u : 0x53007c00u) | (sh<<16) | (dr<<5) | dr);
            } else {
                word(e,(w==8 ? 0x9340fc00u : 0x13007c00u) | (sh<<16) | (dr<<5) | dr);
            }
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if (!i->variable && (k==ROL || k==ROR)) {
            unsigned bits=w==8 ? 64u : 32u;
            unsigned sh=(unsigned)(i->imm&(bits-1));
            if (!sh) { e->nzcv=prev_nzcv; e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; return; }
            unsigned ror_amt=k==ROR ? sh : (bits-sh);
            word(e,(w==8 ? 0x93c00000u : 0x13800000u) |
                   (dr<<16) | (ror_amt<<10) | (dr<<5) | dr); // extr x/w(dr),x/w(dr),x/w(dr),#ror_amt
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if (i->variable && k>=SHL && k<=ROR) {
            uint32_t sf=w==8 ? 0x80000000u : 0;
            unsigned cnt=22u; // ECX/RCX in w22/x22; ARM64 LSLV/LSRV/ASRV/RORV masks count automatically
            if (k==ROL) {
                word(e,sf | 0x4b1603e2u); // neg x/w2,x/w22
                cnt=2u;
            }
            uint32_t sop=k==SHL ? 0x1ac02000u : k==SHR ? 0x1ac02400u :
                         k==SAR ? 0x1ac02800u : 0x1ac02c00u;
            word(e,sf | sop | (cnt<<16) | (dr<<5) | dr);
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
    }
    if (!e->recovery && !i->load && !i->store && w>=4 && resident_gpr(e,i->dst)) {
        unsigned dr=resident_gpr(e,i->dst), wc=(unsigned)__builtin_ctz(w);
        uint32_t sf=w==8 ? 0x80000000u : 0;
        if (!i->variable && (k==SHL || k==SHR || k==SAR)) {
            unsigned bits=w==8 ? 64u : 32u;
            unsigned sh=(unsigned)(i->imm&(bits-1));
            if (!sh) { e->nzcv=prev_nzcv; e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; return; }
            unsigned bit=k==SHL ? bits-sh : sh-1;
            if (e->hvf) {
                mov(e,13,dr);
                literal(e,14,bit);
            } else {
                literal(e,2,bit);
                word(e,0xa9050a80u | dr); // stp x(dr),x2,[x20,#80] (fl_a=old, fl_b=bit)
            }
            if (k==SHL) {
                word(e,(w==8 ? 0xd3400000u : 0x53000000u) |
                       (((bits-sh)&(bits-1))<<16) | ((bits-1-sh)<<10) | (dr<<5) | dr);
            } else if (k==SHR) {
                word(e,(w==8 ? 0xd340fc00u : 0x53007c00u) | (sh<<16) | (dr<<5) | dr);
            } else {
                word(e,(w==8 ? 0x9340fc00u : 0x13007c00u) | (sh<<16) | (dr<<5) | dr);
            }
            emit_lazy_res_op(e,dr,8u,wc);
            if (i->keep_nzcv) {
                word(e,sf | 0x7100001fu | (dr<<5)); // cmp x/w(dr),#0
                e->nzcv=5;
            }
            e->flags_clean=false;
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if (!i->variable && (k==ROL || k==ROR)) {
            unsigned bits=w==8 ? 64u : 32u;
            unsigned sh=(unsigned)(i->imm&(bits-1));
            if (!sh) { e->nzcv=prev_nzcv; e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; return; }
            unsigned ror_amt=k==ROR ? sh : (bits-sh);
            emit_flush_flags(e);
            mov(e,1,dr);
            word(e,(w==8 ? 0x93c00000u : 0x13800000u) |
                   (dr<<16) | (ror_amt<<10) | (dr<<5) | dr); // extr x/w(dr),x/w(dr),x/w(dr),#ror_amt
            mov(e,3,dr);
            emit_flags(e,k,w,false,0,sh);
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if (k==TEST && i->src==i->dst) {
            if (i->keep_nzcv) {
                word(e,(w==8 ? 0xf100001fu : 0x7100001fu) | (dr<<5)); // cmp x/w(dr),#0
                e->nzcv=1;
            }
            emit_lazy_res_op(e,dr,1u,wc);
            e->flags_clean=false;
            e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base;
            return;
        }
        if (k==XOR && i->src==i->dst) {
            word(e,0x2a1f03e0u | dr); // mov w(dr),wzr (zeros upper 32 bits too)
            if (i->keep_nzcv) {
                word(e,0x6b1f03ffu); // cmp wzr,wzr (Z=1,N=0,C=1,V=0)
                e->nzcv=1;
            }
            emit_lazy_res_op(e,31,1u,wc);
            e->flags_clean=false;
            if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if (k==CMP && i->src==NONE && i->imm==0) {
            if (i->keep_nzcv) {
                word(e,(w==8 ? 0xf100001fu : 0x7100001fu) | (dr<<5)); // cmp x/w(dr),#0
                e->nzcv=1;
            }
            emit_lazy_ab(e,dr,31);
            emit_lazy_res_op(e,dr,3u,wc);
            e->flags_clean=false;
            e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base;
            return;
        }
        if ((k==AND || k==OR || k==XOR || k==TEST) && resident_gpr(e,i->src)) {
            unsigned sr=resident_gpr(e,i->src);
            uint32_t op=k==OR ? 0x2a000000u : k==XOR ? 0x4a000000u : 0x0a000000u;
            unsigned rd=k==TEST ? (e->hvf ? 29u : 3u) : dr;
            word(e,sf | op | (sr<<16) | (dr<<5) | rd);
            if (i->keep_nzcv) {
                word(e,sf | 0x7100001fu | (rd<<5)); // cmp x/w(rd),#0
                e->nzcv=1;
            }
            emit_lazy_res_op(e,rd,1u,wc);
            e->flags_clean=false;
            if (k==TEST || i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if ((k==AND || k==OR || k==XOR || k==TEST) && i->src==NONE) {
            uint64_t imm=w==4 ? (uint32_t)i->imm : i->imm;
            uint32_t op=k==OR ? 0x2a000000u : k==XOR ? 0x4a000000u : 0x0a000000u;
            unsigned rd=k==TEST ? (e->hvf ? 29u : 3u) : dr;
            literal(e,2,imm);
            word(e,sf | op | (2u<<16) | (dr<<5) | rd);
            if (i->keep_nzcv) {
                word(e,sf | 0x7100001fu | (rd<<5)); // cmp x/w(rd),#0
                e->nzcv=1;
            }
            emit_lazy_res_op(e,rd,1u,wc);
            e->flags_clean=false;
            if (k==TEST || i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if ((k==ADD || k==SUB || k==CMP) && resident_gpr(e,i->src)) {
            unsigned sr=resident_gpr(e,i->src), rd=k==CMP ? (e->hvf ? 29u : 3u) : dr;
            unsigned cls=k==ADD ? 2u : 3u;
            emit_lazy_ab(e,dr,sr);
            word(e,sf | (k==ADD ? 0x2b000000u : 0x6b000000u) | (sr<<16) | (dr<<5) | rd);
            emit_lazy_res_op(e,rd,cls,wc);
            e->flags_clean=false;
            e->nzcv=k==ADD ? 2 : 1;
            if (k==CMP || i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
            return;
        }
        if ((k==ADD || k==SUB || k==CMP || k==INC || k==DEC) && i->src==NONE) {
            if ((k==INC || k==DEC) && i->keep_cf) {
                if (prev_nzcv==1 || prev_nzcv==2) {
                    word(e,prev_nzcv==2 ? 0x1a9f37e9u : 0x1a9f27e9u); // cset w9,cs/cc
                    transfer(e,false,10,19,offsetof(X86System,frame.rflags),8);
                    word(e,0xb340012au); // bfi x10,x9,#0,#1
                    transfer(e,true,10,19,offsetof(X86System,frame.rflags),8);
                } else if (prev_nzcv!=3) emit_flush_cf(e);
            }
            uint64_t imm=w==4 ? (uint32_t)i->imm : i->imm;
            unsigned rd=k==CMP ? (e->hvf ? 29u : 3u) : dr;
            unsigned cls=k==ADD ? 2u : k==INC ? (i->keep_cf ? 4u : 2u) : k==DEC ? (i->keep_cf ? 5u : 3u) : 3u;
            bool is_add=k==ADD || k==INC;
            unsigned imm_reg=e->hvf ? 14u : 2u;
            literal(e,imm_reg,imm);
            if (e->hvf) mov(e,13,dr);
            else word(e,0xa9050a80u | dr); // stp x(dr),x2,[x20,#80]
            if (imm<4096)
                word(e,sf | (is_add ? 0x31000000u : 0x71000000u) | ((uint32_t)imm<<10) | (dr<<5) | rd);
            else
                word(e,sf | (is_add ? 0x2b000000u : 0x6b000000u) | (imm_reg<<16) | (dr<<5) | rd);
            emit_lazy_res_op(e,rd,cls,wc);
            e->flags_clean=false;
            e->nzcv=k==ADD ? 2 : (k==INC || k==DEC) ? 3 : 1;
            if (k!=INC && k!=DEC && (k==CMP || i->dst!=prev_tlb_base || ((int64_t)i->imm>=-256 && (int64_t)i->imm<=256))) {
                int64_t delta=(k==SUB) ? -(int64_t)i->imm : (int64_t)i->imm;
                e->tlb_live=prev_tlb;
                e->tlb_base=prev_tlb_base;
                e->tlb_disp=(k!=CMP && i->dst==prev_tlb_base) ? prev_tlb_disp-delta : prev_tlb_disp;
            }
            return;
        }
    }
    if (k==JMP || k==JCC) {
        if (k==JCC) {
            int cond=arm_cond(i->cc,prev_nzcv);
            literal(e,1,i->next);
            literal(e,2,i->imm);
            if (cond>=0) {
                word(e,0x9a810042 | ((unsigned)cond<<12)); // csel x2,x2,x1,cond
            } else {
                check(e,i->cc);
                word(e,0xf100001f); // cmp x0,#0
                word(e,0x9a811042); // csel x2,x2,x1,ne
            }
        }
        return;
    }
    if (k==CLTS) {
        transfer(e,false,1,19,offsetof(X86System,cr0),8);
        literal(e,2,8);
        word(e,i->cc ? 0xaa020021 : 0x8a220021); // orr / bic
        transfer(e,true,1,19,offsetof(X86System,cr0),8);
        return;
    }
    if (k==CONTROL_WRITE) {
        mov(e,0,19);
        mov(e,1,20);
        get(e,2,i->src,i->read);
        literal(e,3,i->imm);
        invoke(e,offsetof(Helpers,control));
        e->retry[n]=e->len;
        word(e,0x34000000);
        return;
    }
    if (k==SIGN_PAIR) {
        if (w==4) {
            word(e,0x131f7ea0u | 23u); // asr w23,w21,#31 (CDQ)
            e->nzcv=prev_nzcv;
            return;
        }
        if (w==8) {
            word(e,0x937ffea0u | 23u); // asr x23,x21,#63 (CQO)
            e->nzcv=prev_nzcv;
            return;
        }
        get(e,2,0,w);
        word(e,0x93400042 | ((8*w-1)<<16) | ((8*w-1)<<10)); // sbfx x2,x2,#sign,#1
        put(e,2,2,w);
        e->nzcv=prev_nzcv;
        return;
    }
    if (k==CONTROL_READ) {
        if (i->imm==3) {
            transfer(e,false,1,20,offsetof(Slice,mem),8);
            transfer(e,false,2,1,offsetof(X86Memory,cr3),8);
        } else {
            unsigned off=i->imm==0 ? offsetof(X86System,cr0) :
                         i->imm==2 ? offsetof(X86System,cr2) : offsetof(X86System,cr4);
            transfer(e,false,2,19,off,8);
        }
        put(e,2,i->dst,w);
        return;
    }
    if (k==SWAP_GS) {
        transfer(e,false,1,19,offsetof(X86System,gs_base),8);
        transfer(e,false,2,19,offsetof(X86System,kernel_gs_base),8);
        transfer(e,true,2,19,offsetof(X86System,gs_base),8);
        transfer(e,true,1,19,offsetof(X86System,kernel_gs_base),8);
        return;
    }
    if (k==SET && !i->store) {
        int cond=arm_cond(i->cc,prev_nzcv);
        if (cond>=0) word(e,0x1a9f07e0 | (((unsigned)cond^1u)<<12)); // cset w0,cond
        else check(e,i->cc);
        put(e,0,i->dst,1);
        if (cond>=0) e->nzcv=prev_nzcv;
        return;
    }
    bool sse_preloaded=false;
    if (i->load || i->store) {
        if (e->hvf) {
            // Fast HVF hardware-MMU paths using direct [xBase, #pos_imm] or x0 addressing.
            if (k>=PUSH && k!=INDIRECT && (w==4 || w==8) && k!=PUSHFLAGS) {
                uint32_t stur_sp=w==8 ? 0xf81f8320u : 0xb81fc320u; // stur x/w(rt),[x25,#-8/#-4]
                uint32_t sub_sp =w==8 ? 0xd1002339u : 0x51001339u; // sub x/w25,x/w25,#8/#4
                uint32_t add_sp =w==8 ? 0x91002339u : 0x11001339u; // add x/w25,x/w25,#8/#4
                if (k==PUSH) {
                    hvf_guard_user(e,25u,n);
                    if (i->src<8) word(e,stur_sp | (21u+i->src));
                    else if (i->src<16) { get(e,2,i->src,w); word(e,stur_sp | 2u); }
                    else { literal(e,2,w==8 ? i->imm : (uint32_t)i->imm); word(e,stur_sp | 2u); }
                    word(e,sub_sp);
                    e->nzcv=prev_nzcv;
                    return;
                }
                if (k==CALL) {
                    hvf_guard_user(e,25u,n);
                    literal(e,2,w==8 ? i->next : (uint32_t)i->next);
                    word(e,stur_sp | 2u);
                    word(e,sub_sp);
                    return;
                }
                if (k==POP && i->dst<16) {
                    hvf_guard_user(e,25u,n);
                    unsigned reg=memory_gpr(e,i->dst,false,w);
                    transfer(e,false,reg,25u,0,w); // ldr x/w(reg),[x25]
                    finish_gpr_load(e,i->dst);
                    if (i->dst!=SP) word(e,add_sp);
                    e->nzcv=prev_nzcv;
                    return;
                }
                if (k==RET) {
                    hvf_guard_user(e,25u,n);
                    transfer(e,false,2,25u,0,w); // ldr x/w2,[x25]
                    if (w==8) check_target(e);
                    offset_from(e,25u,25u,(uint64_t)w+i->imm,w==4);
                    return;
                }
                if (k==LEAVE) {
                    hvf_guard_user(e,26u,n);
                    transfer(e,false,2,26u,0,w); // ldr x/w2,[x26] (faults before mutating SP/BP)
                    word(e,w==8 ? 0x91002359u : 0x11001359u); // add x/w25,x/w26,#8/#4
                    word(e,w==8 ? 0xaa0203fau : 0x2a0203fau); // mov x/w26,x/w2
                    e->nzcv=prev_nzcv;
                    return;
                }
            }
            if (k==INDIRECT && i->load && !i->aligned && (w==4 || w==8)) {
                unsigned base; int off;
                hvf_addr(e,&i->addr,w,n,&base,&off);
                hvf_transfer(e,false,2,base,off,w);
                if (w==8) check_target(e);
                if (i->call) {
                    hvf_guard_user(e,25u,n);
                    literal(e,1,w==8 ? i->next : (uint32_t)i->next);
                    word(e,w==8 ? 0xf81f8321u : 0xb81fc321u); // stur x/w1,[x25,#-8/#-4]
                    word(e,w==8 ? 0xd1002339u : 0x51001339u); // sub x/w25,x/w25,#8/#4
                }
                return;
            }
            if (k==MOV && !i->store && !i->aligned && i->dst<16 && (w==4 || w==8)) {
                unsigned base; int off;
                hvf_addr(e,&i->addr,i->read,n,&base,&off);
                unsigned reg=memory_gpr(e,i->dst,false,i->read);
                hvf_transfer(e,false,reg,base,off,i->read);
                finish_gpr_load(e,i->dst);
                e->nzcv=prev_nzcv;
                return;
            }
            if (k==MOV && !i->store && !i->aligned && i->dst<8 && (w==1 || w==2) && i->read==w) {
                unsigned base; int off;
                hvf_addr(e,&i->addr,w,n,&base,&off);
                hvf_transfer(e,false,2,base,off,w);
                word(e,(w==1 ? 0xb3401c40u : 0xb3403c40u) | (21u+i->dst)); // bfxil x(dr),x2,#0,#8/#16
                e->nzcv=prev_nzcv;
                return;
            }
            if (k==MOV && i->store && !i->load && !i->aligned && (i->src<16 || i->src==NONE)) {
                unsigned base; int off;
                hvf_addr(e,&i->addr,w,n,&base,&off);
                if (i->src==NONE) {
                    uint64_t imm=w==8 ? i->imm : w==4 ? (uint32_t)i->imm : w==2 ? (uint16_t)i->imm : (uint8_t)i->imm;
                    if (imm==0) hvf_transfer(e,true,31u,base,off,w);
                    else { literal(e,2,imm); hvf_transfer(e,true,2,base,off,w); }
                } else if (i->src<8) {
                    hvf_transfer(e,true,21u+i->src,base,off,w);
                } else {
                    get(e,2,i->src,w);
                    hvf_transfer(e,true,2,base,off,w);
                }
                e->nzcv=prev_nzcv;
                return;
            }
            if (k==POP_MEMORY) {
                // Both accesses can fault: RSP moves after them.
                unsigned base; int off;
                hvf_addr(e,&i->addr,w,n,&base,&off);
                hvf_guard_user(e,25u,n);
                if (w==8) word(e,0xf9400322u); // ldr x2,[x25]
                else {
                    word(e,0x2a1903e3u); // mov w3,w25
                    word(e,0xb9400062u); // ldr w2,[x3]
                }
                hvf_transfer(e,true,2,base,off,w);
                word(e,w==8 ? 0x91002339u : 0x11001339u); // add x/w25,x/w25,#8/#4
                e->nzcv=prev_nzcv;
                return;
            }
            if (k==EXTEND && i->load && !i->aligned && i->dst<16 && (w==4 || w==8) && i->read<w) {
                unsigned base; int off;
                hvf_addr(e,&i->addr,i->read,n,&base,&off);
                unsigned reg=memory_gpr(e,i->dst,false,i->read);
                unsigned sh=(unsigned)__builtin_ctz(i->read);
                if (off>=0 && ((unsigned)off&(i->read-1u))==0 && ((unsigned)off>>sh)<4096u) {
                    uint32_t eop=i->read==4 ? 0xb9800000u :
                                 i->read==2 ? (w==8 ? 0x79800000u : 0x79c00000u) :
                                              (w==8 ? 0x39800000u : 0x39c00000u);
                    word(e,eop | (((unsigned)off>>sh)<<10) | (base<<5) | reg);
                } else {
                    uint32_t eop=i->read==4 ? 0xb8800000u :
                                 i->read==2 ? (w==8 ? 0x78800000u : 0x78c00000u) :
                                              (w==8 ? 0x38800000u : 0x38c00000u);
                    word(e,eop | ((((uint32_t)off)&0x1ffu)<<12) | (base<<5) | reg);
                }
                finish_gpr_load(e,i->dst);
                e->nzcv=prev_nzcv;
                return;
            }
            if (i->load && !i->store && !i->aligned && i->dst<8 && (w==4 || w==8) && i->read==w &&
                (k==ADD || k==SUB || k==CMP || k==AND || k==OR || k==XOR || k==TEST)) {
                unsigned base, dr=21u+i->dst, wc=w==8 ? 3u : 2u; int off;
                uint32_t sf=w==8 ? 0x80000000u : 0u;
                hvf_addr(e,&i->addr,w,n,&base,&off);
                hvf_transfer(e,false,2,base,off,w);
                if (!i->preserve) {
                    if (k==CMP) {
                        word(e,sf | 0x6b02001fu | (dr<<5)); // cmp x/w(dr),x/w2
                        e->nzcv=1;
                    } else if (k==TEST) {
                        word(e,sf | 0x0a020003u | (dr<<5)); // and x/w3,x/w(dr),x/w2
                        word(e,sf | 0x7100007fu); // cmp x/w3,#0
                        e->nzcv=1;
                    } else {
                        uint32_t op=k==ADD ? 0x0b020000u : k==SUB ? 0x4b020000u :
                                    k==AND ? 0x0a020000u : k==OR ? 0x2a020000u : 0x4a020000u;
                        word(e,sf | op | (dr<<5) | dr);
                    }
                } else if (k==AND || k==OR || k==XOR || k==TEST) {
                    uint32_t op=k==OR ? 0x2a020000u : k==XOR ? 0x4a020000u : 0x0a020000u;
                    unsigned rd=k==TEST ? 29u : dr;
                    word(e,sf | op | (dr<<5) | rd);
                    if (i->keep_nzcv) {
                        word(e,sf | 0x7100001fu | (rd<<5)); // cmp x/w(rd),#0
                        e->nzcv=1;
                    }
                    emit_lazy_res_op(e,rd,1u,wc);
                    e->flags_clean=false;
                } else {
                    unsigned rd=k==CMP ? 29u : dr;
                    emit_lazy_ab(e,dr,2);
                    word(e,sf | (k==ADD ? 0x2b020000u : 0x6b020000u) | (dr<<5) | rd);
                    emit_lazy_res_op(e,rd,k==ADD ? 2u : 3u,wc);
                    e->flags_clean=false;
                    e->nzcv=k==ADD ? 2 : 1;
                }
                return;
            }
            if (i->load && !i->store && !i->aligned && i->dst==NONE && (k==CMP || k==TEST) &&
                (w==8 || w==4 || w==1) && i->read==w && (i->src<8 || i->src==NONE)) {
                unsigned base, wc=(unsigned)__builtin_ctz(w); int off;
                uint32_t sf=w==8 ? 0x80000000u : 0u;
                uint64_t imm_v=w==8 ? i->imm : w==4 ? (uint32_t)i->imm : (uint8_t)i->imm;
                hvf_addr(e,&i->addr,w,n,&base,&off);
                hvf_transfer(e,false,1,base,off,w);
                if (!i->preserve) {
                    if (k==TEST) {
                        if (i->src<8) word(e,sf | 0x0a000023u | ((21u+i->src)<<16));
                        else { literal(e,2,imm_v); word(e,sf | 0x0a020023u); }
                        if (w==1) { word(e,0x53081c69u); word(e,0x7100013fu); }
                        else word(e,sf | 0x7100007fu);
                    } else if (w==1) {
                        if (i->src<8) word(e,0x12001c02u | ((21u+i->src)<<5));
                        else literal(e,2,(uint8_t)i->imm);
                        word(e,0x53081c29u);
                        word(e,0x53081c51u);
                        word(e,0x6b11013fu);
                    } else if (i->src==NONE && imm_v<4096u) {
                        word(e,sf | 0x7100003fu | ((uint32_t)imm_v<<10));
                    } else if (i->src<8) {
                        word(e,sf | 0x6b00003fu | ((21u+i->src)<<16));
                    } else {
                        literal(e,2,imm_v);
                        word(e,sf | 0x6b02003fu);
                    }
                    e->nzcv=1;
                    return;
                }
                if (k==TEST) {
                    if (i->src<8) word(e,sf | 0x0a00003du | ((21u+i->src)<<16)); // and x/w29,x/w1,x/w(sr)
                    else { literal(e,2,imm_v); word(e,sf | 0x0a02003du); }
                    if (i->keep_nzcv) {
                        if (w==1) { word(e,0x53081fa9u); word(e,0x7100013fu); }
                        else word(e,sf | 0x710003bfu); // cmp x/w29,#0
                        e->nzcv=1;
                    }
                    emit_lazy_res_op(e,29u,1u,wc);
                } else if (w==1) {
                    if (i->src<8) word(e,0x12001c0eu | ((21u+i->src)<<5));
                    else literal(e,14,(uint8_t)i->imm);
                    mov(e,13,1);
                    word(e,0x53081c29u);
                    word(e,0x53081dd1u);
                    word(e,0x6b11013fu);
                    word(e,0x4b0e003du);
                    word(e,0x53001fbdu);
                    emit_lazy_res_op(e,29u,3u,0u);
                    e->nzcv=1;
                } else if (i->src==NONE && imm_v==0) {
                    if (i->keep_nzcv) { word(e,sf | 0x7100003fu); e->nzcv=1; }
                    emit_lazy_ab(e,1,31);
                    emit_lazy_res_op(e,1,3u,wc);
                } else if (i->src<8) {
                    unsigned sr=21u+i->src;
                    emit_lazy_ab(e,1,sr);
                    word(e,sf | 0x6b00003du | (sr<<16)); // subs x/w29,x/w1,x/w(sr)
                    emit_lazy_res_op(e,29u,3u,wc);
                    e->nzcv=1;
                } else {
                    mov(e,13,1);
                    literal(e,14,imm_v);
                    if (imm_v<4096u) word(e,sf | 0x7100003du | ((uint32_t)imm_v<<10));
                    else word(e,sf | 0x6b0e003du);
                    emit_lazy_res_op(e,29u,3u,wc);
                    e->nzcv=1;
                }
                e->flags_clean=false;
                return;
            }
            if (i->load && i->store && !i->aligned && !i->locked && i->dst==NONE && (w==4 || w==8) && i->read==w &&
                (i->src<8 || i->src==NONE) &&
                (k==ADD || k==SUB || k==AND || k==OR || k==XOR || k==INC || k==DEC)) {
                unsigned base, wc=w==8 ? 3u : 2u; int off;
                uint32_t sf=w==8 ? 0x80000000u : 0u;
                bool inc_keep_cf=(k==INC || k==DEC) && i->preserve && i->keep_cf;
                if (inc_keep_cf) {
                    if (prev_nzcv==1 || prev_nzcv==2) {
                        word(e,prev_nzcv==2 ? 0x1a9f37e9u : 0x1a9f27e9u); // cset w9,cs/cc
                        transfer(e,false,10,19,offsetof(X86System,frame.rflags),8);
                        word(e,0xb340012au); // bfi x10,x9,#0,#1
                        transfer(e,true,10,19,offsetof(X86System,frame.rflags),8);
                    } else if (prev_nzcv!=3) emit_flush_cf(e);
                }
                hvf_addr(e,&i->addr,w,n,&base,&off);
                hvf_transfer(e,false,1,base,off,w);
                bool is_logic=(k==AND || k==OR || k==XOR);
                bool is_add=(k==ADD || k==INC);
                uint64_t imm=w==8 ? i->imm : (uint32_t)i->imm;
                // Compute result and store BEFORE modifying lazy-flag regs so RO->RW/write faults stay exact!
                if (i->src<8) {
                    unsigned sr=21u+i->src;
                    uint32_t op=k==ADD ? 0x0b000023u : k==SUB ? 0x4b000023u :
                                k==AND ? 0x0a000023u : k==OR ? 0x2a000023u : 0x4a000023u;
                    word(e,sf | op | (sr<<16));
                } else if (!is_logic && imm<4096u) {
                    word(e,sf | (is_add ? 0x11000023u : 0x51000023u) | ((uint32_t)imm<<10));
                } else {
                    literal(e,2,imm);
                    uint32_t op=is_add ? 0x0b020023u : !is_logic ? 0x4b020023u :
                                k==AND ? 0x0a020023u : k==OR ? 0x2a020023u : 0x4a020023u;
                    word(e,sf | op);
                }
                hvf_transfer(e,true,3,base,off,w);
                if (i->preserve) {
                    if (is_logic) {
                        if (i->keep_nzcv) { word(e,sf | 0x7100007fu); e->nzcv=1; }
                        emit_lazy_res_op(e,3,1u,wc);
                    } else {
                        unsigned cls=inc_keep_cf ? (k==INC ? 4u : 5u) : (is_add ? 2u : 3u);
                        mov(e,13,1);
                        if (i->src<8) mov(e,14,21u+i->src);
                        else if (imm<4096u) literal(e,14,imm);
                        else mov(e,14,2);
                        if (i->keep_nzcv) {
                            if (i->src<8) word(e,sf | (is_add ? 0x2b00003fu : 0x6b00003fu) | ((21u+i->src)<<16));
                            else if (imm<4096u) word(e,sf | (is_add ? 0x3100003fu : 0x7100003fu) | ((uint32_t)imm<<10));
                            else word(e,sf | (is_add ? 0x2b02003fu : 0x6b02003fu));
                            e->nzcv=(k==INC || k==DEC) ? 3 : is_add ? 2 : 1;
                        }
                        emit_lazy_res_op(e,3,cls,wc);
                    }
                    e->flags_clean=false;
                }
                return;
            }
            if (k==IMUL && i->load && !i->store && !i->aligned && i->dst<8 && (w==4 || w==8) && i->read==w && !i->preserve) {
                unsigned base, dr=21u+i->dst; int off;
                uint32_t sf=w==8 ? 0x80000000u : 0u;
                hvf_addr(e,&i->addr,w,n,&base,&off);
                hvf_transfer(e,false,2,base,off,w);
                if (i->immediate_product) {
                    literal(e,3,w==8 ? i->imm : (uint32_t)i->imm);
                    word(e,sf | 0x1b037c40u | dr);
                } else {
                    word(e,sf | 0x1b027c00u | (dr<<5) | dr);
                }
                return;
            }
            if (k==CMOV && i->load && !i->store && !i->aligned && i->dst<8 && (w==4 || w==8) && i->read==w &&
                arm_cond(i->cc,prev_nzcv)>=0) {
                unsigned base, dr=21u+i->dst, cond=(unsigned)arm_cond(i->cc,prev_nzcv); int off;
                uint32_t sf=w==8 ? 0x80000000u : 0u;
                hvf_addr(e,&i->addr,w,n,&base,&off);
                hvf_transfer(e,false,2,base,off,w);
                word(e,sf | 0x1a800040u | (dr<<16) | (cond<<12) | dr);
                e->nzcv=prev_nzcv;
                return;
            }
            if (k==VECTOR && !i->lanes && !i->neon && !i->aligned && (w==4 || w==8 || w==16) && (i->load ^ i->store)) {
                unsigned base, vr=16u+(i->store ? i->src : i->dst); int off;
                hvf_addr(e,&i->addr,w,n,&base,&off);
                hvf_vtransfer(e,i->store,vr,base,off,w);
                if (!i->store) {
                    if (w==4) { e->xmm_z64|=(uint16_t)(1u<<i->dst); e->xmm_z32|=(uint16_t)(1u<<i->dst); }
                    else if (w==8) { e->xmm_z64|=(uint16_t)(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst); }
                    else { e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst); }
                }
                e->nzcv=prev_nzcv;
                return;
            }
            if (k==VECTOR && i->load && !i->store && !i->aligned && i->lanes!=ROUND_FP && (
                (w<16 && i->neon && i->lanes!=FROM_INT && (w==4 || w==8) && i->read==w) ||
                (w==16 && i->read==16 && i->lanes!=HALF && i->lanes!=EXTRACT && i->lanes!=TO_GPR &&
                 i->lanes!=INSERT && i->lanes!=FROM_GPR && i->lanes!=LOW_QUAD && i->lanes!=INT_DOUBLE && i->lanes!=DUP_DOUBLE))) {
                unsigned base; int off;
                hvf_addr(e,&i->addr,w,n,&base,&off);
                hvf_vtransfer(e,false,w==16 ? 0u : 1u,base,off,w);
                sse_preloaded=true;
            } else {
            // Fallback HVF address materialization directly into x0 (no mov x0,x2).
            if (k>=PUSH && k!=INDIRECT) {
                if (w>=4 && k!=LEAVE && i->store)
                    word(e,(w==8 ? 0xd1000000u : 0x51000000u) | (w<<10) | (25u<<5)); // sub x/w0,x/w25,#w
                else {
                    get(e,0,k==LEAVE ? 5 : SP,w);
                    if (i->store) offset(e,0,-(uint64_t)w,w==4);
                }
                hvf_guard_user(e,0,n);
            } else if (k==BIT && i->src!=NONE) {
                Address a=i->addr;
                a.gs=false;
                effective_into(e,&a,0);
                get(e,3,i->src,w);
                if (w!=8) word(e,0x93400063 | ((w*8-1)<<10));
                word(e,0x9343fc63);
                word(e,w==8 ? 0x927df063 : w==4 ? 0x927ef463 : 0x927ff863);
                word(e,(a.narrow ? 0x0b030000u : 0x8b030000u)); // add w0/x0,w0/x0,w3/x3
                if (i->addr.gs) {
                    transfer(e,false,9,19,offsetof(X86System,gs_base),8);
                    word(e,((e->hvf_wide) ? 0x8b090000u : 0x0b090000u)); // add x0/w0,x0/w0,x9/w9
                }
                hvf_guard_user(e,0,n);
            } else {
                effective_into(e,&i->addr,0);
                if (e->hvf_wide && !i->addr.narrow && !(i->addr.base==NONE && i->addr.index==NONE && !i->addr.gs && !(i->addr.disp>>63)))
                    hvf_guard_user(e,0,n);
            }
            if (i->aligned) {
                word(e,0xf2400c1fu); // tst x0,#15
                e->fail[n]=e->len;
                word(e,0x54000001u); // b.ne fail[n]
            }
            }
        } else {
        if (k>=PUSH && k!=INDIRECT) {
            if (!e->recovery && w>=4 && k!=LEAVE && i->store)
                word(e,(w==8 ? 0xd1000002u : 0x51000002u) | (w<<10) | (25u<<5)); // sub x/w2,x/w25,#w
            else {
                get(e,2,k==LEAVE ? 5 : SP,w);
                if (i->store) offset(e,2,-(uint64_t)w,w==4);
            }
        } else if (k==BIT && i->src!=NONE) {
            Address a=i->addr;
            a.gs=false;
            effective(e,&a);
            get(e,3,i->src,w);
            if (w!=8) word(e,0x93400063 | ((w*8-1)<<10)); // sign extend bit index
            word(e,0x9343fc63); // asr x3,x3,#3
            word(e,w==8 ? 0x927df063 : w==4 ? 0x927ef463 : 0x927ff863);
            word(e,0x8b030042);
            if (a.narrow) word(e,0x2a0203e2);
            if (i->addr.gs) {
                transfer(e,false,9,19,offsetof(X86System,gs_base),8);
                word(e,0x8b090042);
            }
        } else effective(e,&i->addr);
        bool dynamic_store=i->variable && i->store && k>=SHL && k<=ROR;
        bool is_last=(n+1==e->block_count);
        if (!e->recovery && !dynamic_store && i->read>=1 && i->read<=16) {
            // Inline direct-mapped TLB check: 7 ARM64 instructions using x13/x14 directly.
            SlowMiss *m=&e->slow[n];
            m->active=true;
            m->width=i->read;
            m->flags=(i->store ? 1u : 0u) | (is_last ? 2u : 0u) | (i->aligned ? 4u : 0u);
            m->align_idx=0;
            if (i->aligned) {
                word(e,0xf2400c5f); // tst x2,#15
                m->align_idx=e->len;
                word(e,0x54000001); // b.ne slow_miss
            }
            _Static_assert(TLB_BITS==12,"inline TLB ubfx width");
            unsigned cur_base=(k>=PUSH && k!=INDIRECT && k!=LEAVE) ? SP :
                              (!i->addr.gs && i->addr.index==NONE && i->addr.base<16) ? i->addr.base : NONE;
            int64_t cur_disp=(k>=PUSH && k!=INDIRECT && k!=LEAVE) ? (i->store ? -(int64_t)w : 0) :
                             (i->addr.narrow ? (int64_t)(int32_t)i->addr.disp : (int64_t)i->addr.disp);
            int64_t disp_diff=cur_disp-prev_tlb_disp;
            bool will_idx_mov=k==MOV && (i->store ? (!i->load && (i->src<move_limit || i->src==NONE)) : (i->dst<move_limit && w>=4));
            bool will_idx_ext=k==EXTEND && i->load && i->dst<move_limit && w>=4 && i->read<w;
            bool will_idx_push=w>=4 && ((k==PUSH && (i->src<8 || i->src==NONE)) || k==CALL);
            bool will_idx_pop=w>=4 && ((k==POP && i->dst<8) || k==RET);
            bool will_idx_vsimple=k==VECTOR && !i->lanes && !i->neon && (w==4 || w==8 || w==16) && (i->load ^ i->store);
            bool will_idx_alu=i->load && !i->store && i->dst<8 && w>=4 && i->read==w &&
                              (k==ADD || k==SUB || k==CMP || k==AND || k==OR || k==XOR || k==TEST);
            bool will_idx_cmp_mem=i->load && !i->store && i->dst==NONE && (k==CMP || k==TEST) &&
                                  (w==4 || w==8 || w==1) && i->read==w && (i->src<8 || i->src==NONE);
            bool will_idx_rmw=i->load && i->store && i->dst==NONE && w>=4 && i->read==w &&
                              (i->src<8 || i->src==NONE) &&
                              (k==ADD || k==SUB || k==AND || k==OR || k==XOR ||
                               ((k==INC || k==DEC) && (!i->preserve || !i->keep_cf)));
            bool will_idx_cmov=k==CMOV && i->load && !i->store && i->dst<8 && w>=4 && i->read==w &&
                               arm_cond(i->cc,prev_nzcv)>=0;
            bool will_idx_set_mem=k==SET && i->store && !i->load && i->read==1 &&
                                  arm_cond(i->cc,prev_nzcv)>=0;
            bool will_idx_imul=k==IMUL && i->load && !i->store && i->dst<8 && w>=4 && i->read==w && !i->preserve;
            bool will_idx_vsse=k==VECTOR && i->load && !i->store && !will_idx_vsimple && i->lanes!=ROUND_FP && (
                (w<16 && i->neon && i->lanes!=FROM_INT && (w==4 || w==8) && i->read==w) ||
                (w==16 && i->read==16 && i->lanes!=HALF && i->lanes!=EXTRACT && i->lanes!=TO_GPR &&
                 i->lanes!=INSERT && i->lanes!=FROM_GPR && i->lanes!=LOW_QUAD && i->lanes!=INT_DOUBLE && i->lanes!=DUP_DOUBLE));
            // The thread's own stack needs no cross-CPU ordering and depends
            // on store-to-load forwarding, which ordered accesses defeat.
            e->plain=e->ordered && e->smp_stack && !i->locked &&
                     (cur_base==SP || (e->smp_stack>=2 && cur_base==5 && cur_disp>=-2048 && cur_disp<=2048));
            bool will_ord_mov=false, will_ord_ext=false, will_ord_vsimple=false, will_ord_vsse=false;
            if (e->ordered && !e->plain) {
                // Keep x0=host_page and x10=tag intact across ordered accesses by
                // addressing [x1] = [x0 + x11] with TSO LDAPUR/STLUR, enabling TLB reuse!
                if (!i->aligned) {
                    will_ord_mov=will_idx_mov;
                    will_ord_ext=will_idx_ext;
                    will_ord_vsimple=will_idx_vsimple;
                    will_ord_vsse=will_idx_vsse && w<16;
                }
                will_idx_mov=will_idx_ext=will_idx_push=will_idx_pop=will_idx_vsimple=false;
                will_idx_alu=will_idx_cmp_mem=will_idx_rmw=will_idx_cmov=will_idx_set_mem=false;
                will_idx_imul=will_idx_vsse=false;
            }
            bool will_idx=(!e->ordered || e->plain) && (will_idx_mov || will_idx_ext || will_idx_push || will_idx_pop ||
                          will_idx_vsimple || will_idx_alu || will_idx_cmp_mem || will_idx_rmw ||
                          will_idx_cmov || will_idx_set_mem || will_idx_imul || will_idx_vsse);
            bool use_stack_tlb=(will_idx || e->smp) && (cur_base==SP || (cur_base==5 && cur_disp>=-2048 && cur_disp<=2048));
            bool reuse=!use_stack_tlb && cur_base<16 && cur_base==prev_tlb_base && prev_tlb>=(i->store ? 2 : 1) &&
                       disp_diff>=-512 && disp_diff<=512;
            bool will_idx_nzcv=!i->aligned && prev_nzcv>0 && (
                will_idx_cmov || will_idx_set_mem ||
                (i->keep_nzcv && (will_idx_mov || will_idx_ext || will_idx_push ||
                                  (w>=4 && k==POP && i->dst<8) || will_idx_vsimple ||
                                  will_ord_mov || will_ord_ext || will_ord_vsimple)));
            unsigned base_reg=use_stack_tlb ? 6u : 0u;
            m->stack_tlb=use_stack_tlb;
            m->reuse=reuse;
            m->keep_nzcv=will_idx_nzcv;
            if (use_stack_tlb) {
                word(e,0xcb05004b); // sub x11,x2,x5 (persistent cross-block stack write_tlb!)
            } else {
                if (!reuse) {
                    word(e,0xd34c5c49); // ubfx x9,x2,#12,#12
                    word(e,i->store ? 0x8b0911c9 : 0x8b0911a9); // add x9,x14/x13,x9,lsl #4
                    word(e,0xa940012a); // ldp x10,x0,[x9] (tag, host_page)
                }
                word(e,0xcb0a004b); // sub x11,x2,x10
            }
            if (will_idx_nzcv) {
                if (i->read==1) {
                    word(e,0xd34cfd69); // lsr x9,x11,#12
                } else {
                    word(e,0x91000169u | ((i->read-1u)<<10)); // add x9,x11,#(w-1)
                    word(e,0xaa090169); // orr x9,x11,x9
                    word(e,0xd34cfd29); // lsr x9,x9,#12
                }
                m->br_idx=e->len;
                word(e,0xb5000009); // cbnz x9,slow_miss (preserves NZCV!)
            } else {
                word(e,0xf100017f | ((4096u-i->read)<<10)); // cmp x11,#(4096-w)
                m->br_idx=e->len;
                word(e,0x54000008); // b.hi slow_miss
            }
            int next_tlb=i->store ? 2 : 1;
            // For integer MOV operands let the load/store address
            // unit add the validated page offset. A miss returns a complete
            // pointer in x0, so its rejoin path refills (x10, x0, x11) or (x5, x6, x11).
            if (will_idx_mov) {
                unsigned size=i->store ? w : i->read;
                m->indexed=true;
                m->resume_idx=e->len;
                if (i->store && i->src==NONE) {
                    uint64_t imm=w==4 ? (uint32_t)i->imm : i->imm;
                    if (imm==0) {
                        word(e,0x382b681fu | ((unsigned)__builtin_ctz(size)<<30) | (base_reg<<5));
                    } else {
                        literal(e,3,imm);
                        word(e,0x382b6803u | ((unsigned)__builtin_ctz(size)<<30) | (base_reg<<5));
                    }
                } else {
                    unsigned reg=memory_gpr(e,i->store ? i->src : i->dst,i->store,size);
                    word(e,(i->store ? 0x382b6800u : 0x386b6800u) |
                           ((unsigned)__builtin_ctz(size)<<30) | (base_reg<<5) | reg);
                    if (!i->store) finish_gpr_load(e,i->dst);
                }
                if (use_stack_tlb) {
                    if (i->store || i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                } else if (cur_base<16 && (i->store || i->dst!=cur_base)) {
                    e->tlb_live=next_tlb;
                    e->tlb_base=cur_base;
                    e->tlb_disp=cur_disp;
                }
                if (will_idx_nzcv) e->nzcv=prev_nzcv;
                return;
            }
            if (will_idx_ext) {
                unsigned reg=memory_gpr(e,i->dst,false,i->read);
                m->indexed=true;
                m->resume_idx=e->len;
                uint32_t eop=i->read==4 ? 0xb8ab6800u :
                             i->read==2 ? (w==8 ? 0x78ab6800u : 0x78eb6800u) :
                                          (w==8 ? 0x38ab6800u : 0x38eb6800u);
                word(e,eop | (base_reg<<5) | reg);
                finish_gpr_load(e,i->dst);
                if (use_stack_tlb) {
                    if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                } else if (cur_base<16 && i->dst!=cur_base) {
                    e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp;
                }
                if (will_idx_nzcv) e->nzcv=prev_nzcv;
                return;
            }
            if (will_idx_push) {
                m->indexed=true;
                m->resume_idx=e->len;
                if (k==PUSH && i->src<8) {
                    word(e,(w==8 ? 0xf82b6800u : 0xb82b6800u) | (base_reg<<5) | (21u+i->src));
                } else {
                    literal(e,3,k==CALL ? i->next : (w==4 ? (uint32_t)i->imm : i->imm));
                    word(e,(w==8 ? 0xf82b6803u : 0xb82b6803u) | (base_reg<<5));
                }
                offset(e,25,-(uint64_t)w,w==4);
                if (use_stack_tlb) {
                    if (prev_tlb_base!=SP) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                } else {
                    e->tlb_live=next_tlb;
                    e->tlb_base=SP;
                    e->tlb_disp=0;
                }
                if (will_idx_nzcv) e->nzcv=prev_nzcv;
                return;
            }
            if (will_idx_pop) {
                m->indexed=true;
                m->resume_idx=e->len;
                if (k==POP) {
                    word(e,(w==8 ? 0xf86b6800u : 0xb86b6800u) | (base_reg<<5) | (21u+i->dst));
                    if (i->dst!=SP) {
                        offset(e,25,w,w==4);
                        if (use_stack_tlb) {
                            if (prev_tlb_base!=SP && i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                        } else {
                            e->tlb_live=next_tlb;
                            e->tlb_base=SP;
                            e->tlb_disp=-(int64_t)w;
                        }
                    }
                    if (will_idx_nzcv) e->nzcv=prev_nzcv;
                } else {
                    word(e,(w==8 ? 0xf86b6802u : 0xb86b6802u) | (base_reg<<5));
                    if (w==8) check_target(e);
                    offset(e,25,w+i->imm,w==4);
                }
                return;
            }
            if (will_idx_vsimple) {
                unsigned vr=16+(i->store ? i->src : i->dst);
                m->indexed=true;
                m->resume_idx=e->len;
                uint32_t vop=w==4 ? (i->store ? 0xbc2b6800u : 0xbc6b6800u) :
                             w==8 ? (i->store ? 0xfc2b6800u : 0xfc6b6800u) :
                                    (i->store ? 0x3cab6800u : 0x3ceb6800u);
                word(e,vop | (base_reg<<5) | vr);
                if (!i->store) {
                    if (w==4) { e->xmm_z64|=(uint16_t)(1u<<i->dst); e->xmm_z32|=(uint16_t)(1u<<i->dst); }
                    else if (w==8) { e->xmm_z64|=(uint16_t)(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst); }
                    else { e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst); }
                }
                if (use_stack_tlb) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                else if (cur_base<16) { e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp; }
                if (will_idx_nzcv) e->nzcv=prev_nzcv;
                return;
            }
            if (will_idx_alu) {
                unsigned dr=21+i->dst, wc=(unsigned)__builtin_ctz(w);
                uint32_t sf=w==8 ? 0x80000000u : 0;
                m->indexed=true;
                m->resume_idx=e->len;
                word(e,(w==8 ? 0xf86b6802u : 0xb86b6802u) | (base_reg<<5)); // ldr x/w2,[x0/x6,x11]
                if (!i->preserve) {
                    if (k==CMP) {
                        word(e,sf | 0x6b02001fu | (dr<<5)); // cmp x/w(dr),x/w2
                        e->nzcv=1;
                    } else if (k==TEST) {
                        word(e,sf | 0x0a020003u | (dr<<5)); // and x/w3,x/w(dr),x/w2
                        word(e,sf | 0x7100007fu); // cmp x/w3,#0
                        e->nzcv=1;
                    } else {
                        uint32_t op=k==ADD ? 0x0b000000u : k==SUB ? 0x4b000000u :
                                    k==AND ? 0x0a000000u : k==OR ? 0x2a000000u : 0x4a000000u;
                        word(e,sf | op | (2u<<16) | (dr<<5) | dr);
                    }
                } else if (k==AND || k==OR || k==XOR || k==TEST) {
                    uint32_t op=k==OR ? 0x2a000000u : k==XOR ? 0x4a000000u : 0x0a000000u;
                    unsigned rd=k==TEST ? 3u : dr;
                    word(e,sf | op | (2u<<16) | (dr<<5) | rd);
                    if (i->keep_nzcv) {
                        word(e,sf | 0x7100001fu | (rd<<5)); // cmp x/w(rd),#0
                        e->nzcv=1;
                    }
                    word(e,0x52800009u | (((1u<<2)|wc)<<5));
                    word(e,0xa9062680u | rd); // stp x(rd),x9,[x20,#96]
                    e->flags_clean=false;
                } else {
                    unsigned rd=k==CMP ? 3u : dr;
                    unsigned cls=k==ADD ? 2u : 3u;
                    word(e,0xa9050a80u | dr); // stp x(dr),x2,[x20,#80]
                    word(e,sf | (k==ADD ? 0x2b000000u : 0x6b000000u) | (2u<<16) | (dr<<5) | rd);
                    word(e,0x52800009u | (((cls<<2)|wc)<<5));
                    word(e,0xa9062680u | rd); // stp x(rd),x9,[x20,#96]
                    e->flags_clean=false;
                    e->nzcv=k==ADD ? 2 : 1;
                }
                if (use_stack_tlb) {
                    if (k==CMP || k==TEST || i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                } else if (cur_base<16 && (k==CMP || k==TEST || i->dst!=cur_base)) {
                    e->tlb_live=next_tlb;
                    e->tlb_base=cur_base;
                    e->tlb_disp=cur_disp;
                }
                return;
            }
            if (will_idx_cmp_mem) {
                unsigned wc=(unsigned)__builtin_ctz(w);
                uint32_t sf=w==8 ? 0x80000000u : 0;
                m->indexed=true;
                m->resume_idx=e->len;
                uint32_t lop=w==8 ? 0xf86b6801u : w==4 ? 0xb86b6801u : 0x386b6801u;
                word(e,lop | (base_reg<<5)); // ldr x/w/b 1,[x0/x6,x11]
                if (!i->preserve) {
                    if (k==TEST) {
                        if (i->src<8) word(e,sf | 0x0a000003u | ((21u+i->src)<<16) | (1u<<5));
                        else {
                            uint64_t imm=w==8 ? i->imm : (w==4 ? (uint32_t)i->imm : (uint8_t)i->imm);
                            literal(e,2,imm);
                            word(e,sf | 0x0a020023u);
                        }
                        if (w==1) { word(e,0x53081c69u); word(e,0x7100013fu); }
                        else word(e,sf | 0x7100007fu);
                    } else if (w==1) {
                        if (i->src<8) word(e,0x12001c02u | ((21u+i->src)<<5));
                        else literal(e,2,(uint8_t)i->imm);
                        word(e,0x53081c29u);
                        word(e,0x53081c51u);
                        word(e,0x6b11013fu);
                    } else if (i->src==NONE && (w==4 ? (uint32_t)i->imm : i->imm)<4096) {
                        uint32_t imm=(uint32_t)(w==4 ? (uint32_t)i->imm : i->imm);
                        word(e,sf | 0x7100003fu | (imm<<10)); // cmp x/w1,#imm
                    } else if (i->src<8) {
                        word(e,sf | 0x6b00003fu | ((21u+i->src)<<16)); // cmp x/w1,x/w(sr)
                    } else {
                        literal(e,2,w==4 ? (uint32_t)i->imm : i->imm);
                        word(e,sf | 0x6b02003fu); // cmp x/w1,x/w2
                    }
                    e->nzcv=1;
                    if (use_stack_tlb) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                    else if (cur_base<16) { e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp; }
                    return;
                }
                if (k==TEST) {
                    if (i->src<8) {
                        unsigned sr=21+i->src;
                        word(e,sf | 0x0a000003u | (sr<<16) | (1u<<5)); // and x/w3,x/w1,x/w(sr)
                    } else {
                        uint64_t imm=w==8 ? i->imm : (w==4 ? (uint32_t)i->imm : (uint8_t)i->imm);
                        literal(e,2,imm);
                        word(e,sf | 0x0a020023u); // and x/w3,x/w1,x/w2
                    }
                    if (i->keep_nzcv) {
                        if (w==1) {
                            word(e,0x53081c69u); // lsl w9,w3,#24
                            word(e,0x7100013fu); // cmp w9,#0
                        } else {
                            word(e,sf | 0x7100007fu); // cmp x/w3,#0
                        }
                        e->nzcv=1;
                    }
                    word(e,0x52800009u | (((1u<<2)|wc)<<5));
                    word(e,0xa9062683u); // stp x3,x9,[x20,#96]
                    e->flags_clean=false;
                    if (use_stack_tlb) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                    else if (cur_base<16) { e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp; }
                    return;
                } else if (w==1) {
                    if (i->src<8) word(e,0x12001c02u | ((21u+i->src)<<5)); // and w2,w(sr),#255
                    else literal(e,2,(uint8_t)i->imm);
                    word(e,0xa9050a81u); // stp x1,x2,[x20,#80]
                    word(e,0x53081c29u); // lsl w9,w1,#24
                    word(e,0x53081c51u); // lsl w17,w2,#24
                    word(e,0x6b11013fu); // subs wzr,w9,w17
                    word(e,0x4b020023u); // sub w3,w1,w2
                    word(e,0x53001c63u); // uxtb w3,w3
                    word(e,0x52800009u | ((3u<<2)<<5));
                    word(e,0xa9062683u); // stp x3,x9,[x20,#96]
                } else if (i->src==NONE && i->imm==0) {
                    word(e,sf | 0x7100003fu); // cmp x/w1,#0
                    word(e,0xa9057e81u); // stp x1,xzr,[x20,#80]
                    word(e,0x52800009u | (((3u<<2)|wc)<<5));
                    word(e,0xa9062681u); // stp x1,x9,[x20,#96]
                } else if (i->src<8) {
                    unsigned sr=21+i->src;
                    word(e,0xa9050281u | (sr<<10)); // stp x1,x(sr),[x20,#80]
                    word(e,sf | 0x6b000023u | (sr<<16)); // subs x/w3,x/w1,x/w(sr)
                    word(e,0x52800009u | (((3u<<2)|wc)<<5));
                    word(e,0xa9062683u); // stp x3,x9,[x20,#96]
                } else {
                    uint64_t imm=w==4 ? (uint32_t)i->imm : i->imm;
                    literal(e,2,imm);
                    word(e,0xa9050a81u); // stp x1,x2,[x20,#80]
                    word(e,sf | 0x6b020023u); // subs x/w3,x/w1,x/w2
                    word(e,0x52800009u | (((3u<<2)|wc)<<5));
                    word(e,0xa9062683u); // stp x3,x9,[x20,#96]
                }
                e->flags_clean=false;
                e->nzcv=1;
                if (use_stack_tlb) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                else if (cur_base<16) { e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp; }
                return;
            }
            if (will_idx_rmw) {
                unsigned wc=(unsigned)__builtin_ctz(w);
                uint32_t sf=w==8 ? 0x80000000u : 0;
                m->indexed=true;
                m->resume_idx=e->len;
                word(e,(w==8 ? 0xf86b6801u : 0xb86b6801u) | (base_reg<<5)); // ldr x/w1,[x0/x6,x11]
                bool is_logic=(k==AND || k==OR || k==XOR);
                bool is_add=(k==ADD || k==INC);
                uint64_t imm=w==4 ? (uint32_t)i->imm : i->imm;
                if (!i->preserve) {
                    if (i->src<8) {
                        unsigned sr=21+i->src;
                        uint32_t op=k==ADD ? 0x0b000000u : k==SUB ? 0x4b000000u :
                                    k==AND ? 0x0a000000u : k==OR ? 0x2a000000u : 0x4a000000u;
                        word(e,sf | op | (sr<<16) | (1u<<5) | 3u);
                    } else if (!is_logic && imm<4096) {
                        word(e,sf | (is_add ? 0x11000023u : 0x51000023u) | ((uint32_t)imm<<10));
                    } else {
                        literal(e,2,imm);
                        uint32_t op=is_add ? 0x0b020023u : !is_logic ? 0x4b020023u :
                                    k==AND ? 0x0a020023u : k==OR ? 0x2a020023u : 0x4a020023u;
                        word(e,sf | op);
                    }
                    word(e,(w==8 ? 0xf82b6803u : 0xb82b6803u) | (base_reg<<5)); // str x/w3,[x0/x6,x11]
                } else if (is_logic) {
                    uint32_t op=k==OR ? 0x2a000000u : k==XOR ? 0x4a000000u : 0x0a000000u;
                    if (i->src<8) {
                        word(e,sf | op | ((21u+i->src)<<16) | (1u<<5) | 3u);
                    } else {
                        literal(e,2,imm);
                        word(e,sf | op | (2u<<16) | (1u<<5) | 3u);
                    }
                    word(e,(w==8 ? 0xf82b6803u : 0xb82b6803u) | (base_reg<<5));
                    if (i->keep_nzcv) {
                        word(e,sf | 0x7100007fu); // cmp x/w3,#0
                        e->nzcv=1;
                    }
                    word(e,0x52800009u | (((1u<<2)|wc)<<5));
                    word(e,0xa9062683u); // stp x3,x9,[x20,#96]
                    e->flags_clean=false;
                } else {
                    unsigned cls=is_add ? 2u : 3u;
                    if (i->src<8) {
                        unsigned sr=21+i->src;
                        word(e,0xa9050281u | (sr<<10)); // stp x1,x(sr),[x20,#80]
                        word(e,sf | (is_add ? 0x2b000023u : 0x6b000023u) | (sr<<16));
                    } else {
                        literal(e,2,imm);
                        word(e,0xa9050a81u); // stp x1,x2,[x20,#80]
                        if (imm<4096)
                            word(e,sf | (is_add ? 0x31000023u : 0x71000023u) | ((uint32_t)imm<<10));
                        else
                            word(e,sf | (is_add ? 0x2b020023u : 0x6b020023u));
                    }
                    word(e,(w==8 ? 0xf82b6803u : 0xb82b6803u) | (base_reg<<5));
                    word(e,0x52800009u | (((cls<<2)|wc)<<5));
                    word(e,0xa9062683u); // stp x3,x9,[x20,#96]
                    e->flags_clean=false;
                    e->nzcv=is_add ? 2 : 1;
                }
                if (use_stack_tlb) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                else if (cur_base<16) { e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp; }
                return;
            }
            if (will_idx_imul) {
                unsigned dr=21u+i->dst;
                m->indexed=true;
                m->resume_idx=e->len;
                word(e,(w==8 ? 0xf86b6802u : 0xb86b6802u) | (base_reg<<5)); // ldr x/w2,[x0/x6,x11]
                if (i->immediate_product) {
                    literal(e,3,w==4 ? (uint32_t)i->imm : i->imm);
                    word(e,(w==8 ? 0x9b037c40u : 0x1b037c40u) | dr); // mul x/w(dr),x/w2,x/w3
                } else {
                    word(e,(w==8 ? 0x9b027c00u : 0x1b027c00u) | (dr<<5) | dr); // mul x/w(dr),x/w(dr),x/w2
                }
                if (use_stack_tlb) {
                    if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                } else if (cur_base<16 && i->dst!=cur_base) {
                    e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp;
                }
                return;
            }
            if (will_idx_cmov) {
                unsigned dr=21u+i->dst, cond=(unsigned)arm_cond(i->cc,prev_nzcv);
                m->indexed=true;
                m->resume_idx=e->len;
                word(e,(w==8 ? 0xf86b6802u : 0xb86b6802u) | (base_reg<<5)); // ldr x/w2,[x0/x6,x11]
                word(e,(w==8 ? 0x9a800040u : 0x1a800040u) | (dr<<16) | (cond<<12) | dr); // csel x/w(dr),x/w2,x/w(dr),cond
                e->nzcv=prev_nzcv;
                if (use_stack_tlb) {
                    if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                } else if (cur_base<16 && i->dst!=cur_base) {
                    e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp;
                }
                return;
            }
            if (will_idx_set_mem) {
                unsigned cond=(unsigned)arm_cond(i->cc,prev_nzcv);
                m->indexed=true;
                m->resume_idx=e->len;
                word(e,0x1a9f07e3u | ((cond^1u)<<12)); // cset w3,cond
                word(e,0x382b6803u | (base_reg<<5)); // strb w3,[x0/x6,x11]
                e->nzcv=prev_nzcv;
                if (use_stack_tlb) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                else if (cur_base<16) { e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp; }
                return;
            }
            if (will_ord_mov) {
                unsigned size=i->store ? w : i->read;
                m->indexed=true;
                m->resume_idx=e->len;
                word(e,0x8b0b0001u | (base_reg<<5)); // add x1,x0/x6,x11 (preserves x0=host_page, x10=tag)
                if (i->store && i->src==NONE) {
                    uint64_t imm=w==4 ? (uint32_t)i->imm : i->imm;
                    if (imm==0) transfer(e,true,31,1,0,size);
                    else { literal(e,3,imm); transfer(e,true,3,1,0,size); }
                } else {
                    unsigned reg=memory_gpr(e,i->store ? i->src : i->dst,i->store,size);
                    transfer(e,i->store,reg,1,0,size);
                    if (!i->store) finish_gpr_load(e,i->dst);
                }
                if (use_stack_tlb) {
                    if (i->store || i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                } else if (cur_base<16 && (i->store || i->dst!=cur_base)) {
                    e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp;
                }
                if (will_idx_nzcv) e->nzcv=prev_nzcv;
                return;
            }
            if (will_ord_ext) {
                unsigned reg=memory_gpr(e,i->dst,false,i->read);
                m->indexed=true;
                m->resume_idx=e->len;
                word(e,0x8b0b0001u | (base_reg<<5)); // add x1,x0/x6,x11
                transfer(e,false,reg,1,0,i->read);
                word(e,(w==8 ? 0x93400000u : 0x13000000u) | ((i->read*8u-1u)<<10) | (reg<<5) | reg);
                finish_gpr_load(e,i->dst);
                if (use_stack_tlb) {
                    if (i->dst!=prev_tlb_base) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                } else if (cur_base<16 && i->dst!=cur_base) {
                    e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp;
                }
                if (will_idx_nzcv) e->nzcv=prev_nzcv;
                return;
            }
            if (will_ord_vsimple) {
                unsigned vr=16u+(i->store ? i->src : i->dst);
                m->indexed=true;
                m->resume_idx=e->len;
                word(e,0x8b0b0001u | (base_reg<<5)); // add x1,x0/x6,x11
                if (w==16) {
                    vector16_at(e,i->store,vr,1);
                } else if (i->store) {
                    word(e,(w==4 ? 0x1e260002u : 0x9e660002u) | (vr<<5)); // fmov w2/x2,s/d(vr)
                    transfer(e,true,2,1,0,w);
                } else {
                    scalar_load_at(e,vr,w,1);
                }
                if (!i->store) {
                    if (w==4) { e->xmm_z64|=(uint16_t)(1u<<i->dst); e->xmm_z32|=(uint16_t)(1u<<i->dst); }
                    else if (w==8) { e->xmm_z64|=(uint16_t)(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst); }
                    else { e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst); }
                }
                if (use_stack_tlb) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                else if (cur_base<16) { e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp; }
                if (will_idx_nzcv) e->nzcv=prev_nzcv;
                return;
            }
            if (will_ord_vsse) {
                m->indexed=true;
                m->resume_idx=e->len;
                word(e,0x8b0b0001u | (base_reg<<5)); // add x1,x0/x6,x11
                scalar_load_at(e,1,w,1);
                bool keep_tlb_sse=i->lanes==SIMPLE || i->lanes==CAST_FP || i->lanes==FP_SELECT;
                if (keep_tlb_sse) {
                    if (use_stack_tlb) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                    else if (cur_base<16) { e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp; }
                }
                sse_preloaded=true;
            } else if (will_idx_vsse) {
                m->indexed=true;
                m->resume_idx=e->len;
                uint32_t lop=w==4 ? 0xbc6b6801u : w==8 ? 0xfc6b6801u : 0x3ceb6800u;
                word(e,lop | (base_reg<<5)); // ldr s1/d1/q0,[x0/x6,x11]
                bool keep_tlb_sse=i->lanes==SIMPLE || i->lanes==CAST_FP || i->lanes==FP_SELECT ||
                                  i->lanes==PACK_MATH || i->lanes==SHUFFLE || i->lanes==SHUFFLE_PAIR ||
                                  i->lanes==SATURATE;
                if (keep_tlb_sse) {
                    if (use_stack_tlb) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->tlb_disp=prev_tlb_disp; }
                    else if (cur_base<16) { e->tlb_live=next_tlb; e->tlb_base=cur_base; e->tlb_disp=cur_disp; }
                }
                sse_preloaded=true;
            } else if (use_stack_tlb) {
                m->resume_idx=e->len;
                word(e,0x8b0b00c0u); // add x0,x6,x11
            } else {
                word(e,0x8b0b0000u); // add x0,x0,x11
                m->resume_idx=e->len;
            }
        } else {
            mov(e,0,20);
            mov(e,1,19);
            literal(e,3,i->read);
            if (dynamic_store) {
                // CL zero reads the operand without requesting write permission.
                get(e,4,1,1);
                word(e,w==8 ? 0x92401484 : 0x92401084);
                word(e,0xf100009f); // cmp x4,#0
                word(e,0x1a9f07e4); // cset w4,ne
                if (!e->recovery) {
                    if (is_last) word(e,0xb27f0084); // orr x4,x4,#2
                    if (i->aligned) word(e,0xb27e0084); // orr x4,x4,#4
                }
            } else literal(e,4,i->store);
            invoke(e,(!e->recovery && dynamic_store) ? offsetof(Helpers,ram_miss) :
                     i->aligned ? offsetof(Helpers,aligned) : offsetof(Helpers,ram));
            e->fail[n]=e->len;
            word(e,0xb4000000); // cbz x0, retry this instruction
        }
        }
        if (k==PROBE_READ) {
            if (e->hvf) {
                transfer(e,false,2,0,0,i->read);
                e->nzcv=prev_nzcv;
            }
            return;
        }
        if (k==DESCRIPTOR) {
            if (e->hvf) {
                word(e,0x92402c09u); // and x9,x0,#4095
                word(e,0xf100013fu | ((4096u-w)<<10)); // cmp x9,#(4096-w)
                e->fail[n]=e->len;
                word(e,0x54000008u); // b.hi fail[n] (page boundary -> host)
            }
            transfer(e,false,1,19,i->cc ? offsetof(X86System,idt_limit) : offsetof(X86System,gdt_limit),2);
            transfer(e,true,1,0,0,2);
            word(e,0x91000800); // add x0,x0,#2
            transfer(e,false,1,19,i->cc ? offsetof(X86System,idt) : offsetof(X86System,gdt),w-2);
            transfer(e,true,1,0,0,w-2);
            return;
        }
        if (k==CMP_PAIR) {
            mov(e,1,0);
            mov(e,0,19);
            literal(e,2,w);
            invoke(e,offsetof(Helpers,pair));
            return;
        }
        if (k==X87_TRANSFER) {
            if (e->fast_x87) {
                emit_x87_fast_transfer(e,i,n);
                return;
            }
            mov(e,1,0);
            mov(e,0,19);
            literal(e,2,w);
            literal(e,3,i->cc);
            invoke_nosimd(e,offsetof(Helpers,x87));
            e->retry[n]=e->len;
            word(e,0x34000000); // cbz w0,retry
            return;
        }
        if (k==X87_ARITH) {
            if (e->fast_x87) {
                emit_x87_fast_arith(e,i,n);
                return;
            }
            mov(e,1,0);
            mov(e,0,19);
            literal(e,2,i->imm);
            invoke_nosimd(e,offsetof(Helpers,x87_arith));
            e->retry[n]=e->len;
            word(e,0x34000000); // cbz w0,retry
            return;
        }
        if (k==MOV && !i->store && i->dst<move_limit && w>=4) {
            unsigned reg=memory_gpr(e,i->dst,false,i->read);
            transfer(e,false,reg,0,0,i->read);
            finish_gpr_load(e,i->dst);
            if (e->hvf && !i->aligned) e->nzcv=prev_nzcv;
            return;
        }
        if (k==MOV && i->store && !i->load && i->src<move_limit) {
            unsigned reg=memory_gpr(e,i->src,true,w);
            transfer(e,true,reg,0,0,w);
            if (e->hvf && !i->aligned) e->nzcv=prev_nzcv;
            return;
        }
        if (i->load && k!=VECTOR && !(e->smp && i->locked)) transfer(e,false,2,0,0,i->read);
    }
    if (k==SET) {
        if (e->hvf && !i->aligned) {
            int cond=arm_cond(i->cc,prev_nzcv);
            if (cond>=0) {
                word(e,0x1a9f07e3u | (((unsigned)cond^1u)<<12)); // cset w3,cond
                transfer(e,true,3,0,0,1);
                e->nzcv=prev_nzcv;
                return;
            }
        }
        mov(e,1,0);
        check(e,i->cc);
        transfer(e,true,0,1,0,1);
        return;
    }
    if (k==BIT) {
        if (e->smp && i->locked && i->store) {
            emit_flush_flags(e);
            if (i->src==NONE) literal(e,1,i->imm);
            else {
                get(e,1,i->src,w);
                unsigned bits=w==8 ? 6 : w==4 ? 5 : 4;
                word(e,0x53000021 | ((bits-1)<<10));
            }
            // Operate atomically on the single containing byte (always aligned!).
            word(e,0xd343fc2au); // lsr x10,x1,#3
            word(e,0x8b0a000au); // add x10,x0,x10
            word(e,0x9240082bu); // and x11,x1,#7
            literal(e,3,1);
            word(e,0x9acb2063u); // lslv x3,x3,x11
            word(e,0xd5033bbfu); // dmb ish (full x86 LOCK barrier)
            unsigned loop=e->len;
            word(e,0x085ffd42u); // ldaxrb w2,[x10]
            word(e,i->cc==5 ? 0x2a030044u : i->cc==6 ? 0x0a230044u : 0x4a030044u); // orr/bic/eor w4,w2,w3
            word(e,0x0809fd44u); // stlxrb w9,w4,[x10]
            word(e,0x35000009u | (((loop-e->len)&0x7ffffu)<<5)); // cbnz w9,loop
            word(e,0xd5033bbfu); // dmb ish
            word(e,0x1acb2444u); // lsrv w4,w2,w11
            transfer(e,false,5,19,offsetof(X86System,frame.rflags),8);
            word(e,0xb3400085); // bfi x5,x4,#0,#1
            transfer(e,true,5,19,offsetof(X86System,frame.rflags),8);
            return;
        }
        emit_flush_flags(e);
        if (!i->load) get(e,2,i->dst,w);
        if (i->src==NONE) literal(e,1,i->imm);
        else {
            get(e,1,i->src,w);
            unsigned bits=w==8 ? 6 : w==4 ? 5 : 4;
            word(e,0x53000021 | ((bits-1)<<10)); // index modulo operand bits
        }
        word(e,0x9ac12444); // lsrv x4,x2,x1
        transfer(e,false,5,19,offsetof(X86System,frame.rflags),8);
        word(e,0xb3400085); // bfi x5,x4,#0,#1
        transfer(e,true,5,19,offsetof(X86System,frame.rflags),8);
        if (i->cc!=4) {
            literal(e,3,1);
            word(e,0x9ac12063); // lslv x3,x3,x1
            word(e,i->cc==5 ? 0xaa030042 : i->cc==6 ? 0x8a230042 : 0xca030042);
            if (i->store) transfer(e,true,2,0,0,w);
            else put(e,2,i->dst,w);
        }
        return;
    }
    if (k==SEG_READ) {
        transfer(e,false,2,19,offsetof(X86System,segment)+2*i->imm,2);
        if (i->store) transfer(e,true,2,0,0,2);
        else put(e,2,i->dst,w);
        if (!i->store || e->hvf) e->nzcv=prev_nzcv;
        return;
    }
    if (is_x87_cw(i)) {
        if (i->store) {
            transfer(e,false,2,19,offsetof(X86System,fcw),2);
            transfer(e,true,2,0,0,2);
        } else {
            transfer(e,true,2,19,offsetof(X86System,fcw),2);
        }
        if (e->hvf) e->nzcv=prev_nzcv;
        return;
    }
    if (e->hvf && is_mxcsr_op(i)) {
        if (i->store) {
            transfer(e,false,2,19,offsetof(X86System,mxcsr),4);
            word(e,0xd53b4429u); // mrs x9,fpsr
            word(e,0x121f0d29u); // and w9,w9,#0x1e
            word(e,0x2a090442u); // orr w2,w2,w9,lsl #1
            transfer(e,true,2,0,0,4);
        } else {
            transfer(e,false,9,19,offsetof(X86System,mxcsr),4);
            word(e,0x4a090049u); // eor w9,w2,w9
            word(e,0x53067d29u); // lsr w9,w9,#6 (control/reserved bits diff?)
            e->retry[n]=e->len;
            word(e,0x35000009u); // cbnz w9,retry
            transfer(e,true,2,19,offsetof(X86System,mxcsr),4);
            word(e,0xd51b443fu); // msr fpsr,xzr
        }
        e->nzcv=prev_nzcv;
        return;
    }
    if (k==XCHG) {
        if (e->smp && i->store) {
            unsigned scale=(unsigned)__builtin_ctz(w);
            if (w>1) {
                word(e,0xf240001fu | ((scale-1u)<<10)); // tst x0,#(w-1)
                e->retry[n]=e->len;
                word(e,0x54000001u); // b.ne retry
            }
            get(e,1,i->src,w);
            word(e,0xd5033bbfu); // dmb ish (full x86 LOCK barrier)
            unsigned loop=e->len;
            word(e,0x085ffc02u | (scale<<30)); // ldaxr x2,[x0]
            word(e,0x0809fc01u | (scale<<30)); // stlxr w9,x1,[x0]
            word(e,0x35000009u | (((loop-e->len)&0x7ffffu)<<5)); // cbnz w9,loop
            word(e,0xd5033bbfu); // dmb ish
            put(e,2,i->src,w);
            return;
        }
        if (!i->load) get(e,2,i->dst,w);
        get(e,1,i->src,w);
        if (i->store) transfer(e,true,1,0,0,w);
        else put(e,1,i->dst,w);
        put(e,2,i->src,w);
        return;
    }
    if (k==SHRD || k==SHLD) {
        emit_flush_flags(e);
        if (i->load) mov(e,1,2);
        else get(e,1,i->dst,w);
        get(e,2,i->src,w);
        unsigned skip=0;
        if (i->variable) {
            get(e,5,1,1);
            word(e,w==8 ? 0x924014a5 : 0x924010a5);
            if (w==4 && !i->store) put(e,1,i->dst,4); // as for the shifts
            skip=e->len;
            word(e,0xb4000005); // cbz x5,done
        }
        if (w==2) {
            word(e,0x2a024021); // orr w1,w1,w2,lsl #16 (src:dst)
            if (i->variable) {
                if (k==SHLD) word(e,0x4b0503e6); // neg w6,w5
                word(e,k==SHRD ? 0x1ac52c23 : 0x1ac62c23); // rorv w3,w1,w5 or w6
            } else {
                unsigned count=k==SHRD ? i->imm : 32-i->imm;
                word(e,0x13810023 | (count<<10)); // ror w3,w1,#count
            }
            word(e,0x53003c63); // uxth w3,w3
        } else if (i->variable) {
            unsigned wide=w==8 ? 0x80000000u : 0;
            word(e,(k==SHRD ? 0x1ac52423 : 0x1ac52023)|wide);
            word(e,0xcb0503e6); // neg x6,x5, complementary masked shift
            word(e,(k==SHRD ? 0x1ac62046 : 0x1ac62446)|wide);
            word(e,0xaa060063);
        } else {
            unsigned count=k==SHRD ? i->imm : w*8-i->imm;
            word(e,(w==8 ? 0x93c00000 : 0x13800000) | (count<<10) |
                   (k==SHRD ? 0x10043 : 0x20023));
        }
        if (i->store) transfer(e,true,3,0,0,w);
        else put(e,3,i->dst,w);
        emit_flags(e,k==SHRD ? SHR : SHL,w,i->variable,5,i->imm);
        if (skip) e->words[skip]|=(e->len-skip)<<5;
        return;
    }
    if (k==BSF || k==BSR) {
        emit_flush_flags(e);
        if (!i->load) get(e,2,i->src,w);
        transfer(e,false,5,19,offsetof(X86System,frame.rflags),8);
        word(e,0xf100005f); // cmp x2,#0
        word(e,0x9a9f17e4); // cset x4,eq
        word(e,0xb37a0085); // bfi x5,x4,#6,#1 (ZF only)
        transfer(e,true,5,19,offsetof(X86System,frame.rflags),8);
        unsigned skip=e->len;
        word(e,0x54000000); // b.eq preserve the entire destination on zero
        if (k==BSF) {
            word(e,0xdac00043); // rbit x3,x2
            word(e,0xdac01063); // clz x3,x3
        } else {
            word(e,0xdac01043); // clz x3,x2
            word(e,0xd2401463); // eor x3,x3,#63
        }
        put(e,3,i->dst,w);
        if (!e->overflow) e->words[skip]|=(e->len-skip)<<5;
        return;
    }
    if (k==DIV_WIDE) {
        if (e->hvf && w==8) {
            // Fast 64-bit inline DIV/IDIV for the 99.9% 64/64 case (RDX==0 or sign-ext of RAX).
            // True 128-bit dividends, div-by-zero, and INT64_MIN/-1 fall back cleanly via retry[n].
            FailBr fb={0};
            if (!i->load) get(e,2,i->src,8);
            fail_br(e,&fb,0xb4000002u); // cbz x2,fail (div by 0)
            if (!i->cc) {
                fail_br(e,&fb,0xb5000017u); // cbnz x23,fail (RDX != 0 -> 128-bit)
                word(e,0x9ac20aa3u); // udiv x3,x21,x2
            } else {
                word(e,0x937ffea9u); // asr x9,x21,#63
                word(e,0xeb0902ffu); // cmp x23,x9
                fail_br(e,&fb,0x54000001u); // b.ne fail (128-bit signed)
                word(e,0xb100045fu); // cmn x2,#1
                word(e,0x540000a1u); // b.ne +20 (skip INT64_MIN/-1 check)
                word(e,0xd2800029u); // movz x9,#1
                word(e,0xd3410129u); // lsl x9,x9,#63
                word(e,0xeb0902bfu); // cmp x21,x9
                fail_br(e,&fb,0x54000000u); // b.eq fail (INT64_MIN/-1 overflow)
                word(e,0x9ac20ea3u); // sdiv x3,x21,x2
            }
            word(e,0x9b02d464u); // msub x4,x3,x2,x21
            mov(e,21,3);
            mov(e,23,4);
            emit_fail_tail(e,&fb,n);
            return;
        }
        if (i->load) mov(e,1,2);
        else get(e,1,i->src,w);
        mov(e,0,19);
        literal(e,2,w);
        literal(e,3,i->cc);
        invoke(e,offsetof(Helpers,divide));
        e->retry[n]=e->len;
        word(e,0x34000000);
        return;
    }
    if (k==DIV32 || k==IDIV32) {
        // Snapshot the divisor before modifying either half of EDX:EAX.
        if (!i->load) get(e,2,i->src,4);
        get(e,1,0,4);
        get(e,4,2,4);
        word(e,0xaa048021); // orr x1,x1,x4,lsl #32
        if (k==DIV32) {
            word(e,0x6b02009f); // cmp w4,w2 (high >= divisor includes zero)
            e->retry[n]=e->len;
            word(e,0x54000002); // b.hs retry
            word(e,0x9ac20823); // udiv x3,x1,x2
        } else {
            word(e,0x93407c42); // sxtw x2,w2
            word(e,0x9ac20c23); // sdiv x3,x1,x2
            word(e,0xeb23c07f); // cmp x3,w3,sxtw
            word(e,0xfa400844); // ccmp x2,#0,#4,eq (Z on overflow or zero)
            e->retry[n]=e->len;
            word(e,0x54000000); // b.eq retry
        }
        word(e,0x9b028464); // msub x4,x3,x2,x1
        put(e,3,0,4);
        put(e,4,2,4);
        return;
    }
    if (k==MUL_PAIR || k==IMUL_PAIR) {
        // Capture both inputs before overwriting DX:AX. The source can
        // itself be DX, AX or memory addressed through either register.
        emit_flush_flags(e);
        bool sign=k==IMUL_PAIR;
        get(e,1,0,w);
        if (!i->load) get(e,2,i->src,w);
        if (w<4) {
            // Byte products replace AX only. Word products replace DX:AX.
            // Keep the full signed product for the CF/OF range comparison.
            if (sign) {
                uint32_t ext=w==1 ? 0x93401c00u : 0x93403c00u;
                word(e,ext | 0x21); // sxtb/sxth x1,w1
                word(e,ext | 0x42); // sxtb/sxth x2,w2
            }
            word(e,0x9b027c21); // mul x1,x1,x2
            if (!sign || w==2) word(e,w==1 ? 0xd348fc22u : 0xd350fc22u); // lsr x2,x1,#8/16
            put(e,1,0,2);
            if (w==2) put(e,2,2,2);
            emit_product_flags(e,sign ? w : 0);
            return;
        }
        if (w==8) {
            word(e,0x9b027c23); // mul x3,x1,x2
            word(e,sign ? 0x9b427c22 : 0x9bc27c22); // smulh/umulh
        } else {
            word(e,sign ? 0x9b227c23 : 0x9ba27c23); // smull/umull
            word(e,0xd360fc62); // lsr x2,x3,#32
        }
        mov(e,1,3);
        put(e,3,0,w);
        put(e,2,2,w);
        emit_product_flags(e,sign ? w : 0);
        return;
    }
    if (k==CMPXCHG || k==XADD) {
        // This machine serializes CPU and DMA. The checked writable hit
        // covers the entire operand, including the failed comparison store.
        // x0 is the RAM pointer and x2 holds the old memory value.
        if (k==CMPXCHG) {
            if (e->smp) {
                unsigned scale=(unsigned)__builtin_ctz(w);
                if (w>1) {
                    word(e,0xf240001fu | ((scale-1u)<<10)); // tst x0,#(w-1)
                    e->retry[n]=e->len;
                    word(e,0x54000001u); // b.ne retry
                }
                get(e,1,0,w);
                get(e,4,i->src,w);
                word(e,0xd5033bbfu); // dmb ish (full x86 LOCK barrier)
                unsigned loop=e->len;
                word(e,0x085ffc02u | (scale<<30)); // ldaxr x2,[x0]
                word(e,w==8 ? 0xeb02003fu : 0x6b02003fu); // cmp x1,x2 / w1,w2
                unsigned ne_br=e->len;
                word(e,0x54000001u); // b.ne fail_cas
                word(e,0x0809fc04u | (scale<<30)); // stlxr w9,x4,[x0]
                word(e,0x35000009u | (((loop-e->len)&0x7ffffu)<<5)); // cbnz w9,loop
                word(e,0xd5033bbfu); // dmb ish
                unsigned done_br=e->len;
                word(e,0x14000000u); // b done_cas
                if (!e->overflow) e->words[ne_br]|=(e->len-ne_br)<<5;
                word(e,0xd5033f5fu); // clrex
                word(e,0xd5033bbfu); // dmb ish
                put(e,2,0,w);
                if (!e->overflow) e->words[done_br]|=(e->len-done_br)&0x3ffffffu;
                if (w==8) word(e,0xeb020023u); // subs x3,x1,x2
                else if (w==4) word(e,0x6b020023u); // subs w3,w1,w2
                else {
                    unsigned sh=32-w*8;
                    word(e,0x5300002au | ((32-sh)<<16) | ((31-sh)<<10));
                    word(e,0x5300004bu | ((32-sh)<<16) | ((31-sh)<<10));
                    word(e,0x6b0b015fu);
                    word(e,0x4b020023u);
                    word(e,0x53000063u | ((w*8-1)<<10));
                }
            } else {
                get(e,1,0,w);
                get(e,4,i->src,w);
                if (w==8) word(e,0xeb020023); // subs x3,x1,x2
                else if (w==4) word(e,0x6b020023); // subs w3,w1,w2
                else {
                    unsigned sh=32-w*8;
                    word(e,0x5300002a | ((32-sh)<<16) | ((31-sh)<<10)); // lsl w10,w1,#sh
                    word(e,0x5300004b | ((32-sh)<<16) | ((31-sh)<<10)); // lsl w11,w2,#sh
                    word(e,0x6b0b015f); // subs wzr,w10,w11
                    word(e,0x4b020023); // sub w3,w1,w2
                    word(e,0x53000063 | ((w*8-1)<<10)); // uxtb/uxth w3,w3
                }
                word(e,0x9a820084); // csel x4,x4,x2,eq
                transfer(e,true,4,0,0,w);
                // On success even the upper half of RAX is unchanged.
                unsigned skip_rax=e->len;
                word(e,0xb4000003); // cbz x3,skip
                put(e,2,0,w);
                if (!e->overflow) e->words[skip_rax]|=(e->len-skip_rax)<<5;
            }
        } else {
            if (e->smp) {
                unsigned scale=(unsigned)__builtin_ctz(w);
                if (w>1) {
                    word(e,0xf240001fu | ((scale-1u)<<10)); // tst x0,#(w-1)
                    e->retry[n]=e->len;
                    word(e,0x54000001u); // b.ne retry
                }
                get(e,1,i->src,w);
                word(e,0xd5033bbfu); // dmb ish (full x86 LOCK barrier)
                unsigned loop=e->len;
                word(e,0x085ffc02u | (scale<<30)); // ldaxr x2,[x0]
                word(e,w==8 ? 0x8b020023u : 0x0b020023u); // add x3/w3,x1,x2
                word(e,0x0809fc03u | (scale<<30)); // stlxr w9,x3,[x0]
                word(e,0x35000009u | (((loop-e->len)&0x7ffffu)<<5)); // cbnz w9,loop
                word(e,0xd5033bbfu); // dmb ish
                if (w==8) word(e,0xab020023u); // adds x3,x1,x2
                else if (w==4) word(e,0x2b020023u); // adds w3,w1,w2
                else {
                    unsigned sh=32-w*8;
                    word(e,0x5300002au | ((32-sh)<<16) | ((31-sh)<<10));
                    word(e,0x5300004bu | ((32-sh)<<16) | ((31-sh)<<10));
                    word(e,0x2b0b015fu);
                    word(e,0x0b020023u);
                    word(e,0x53000063u | ((w*8-1)<<10));
                }
                put(e,2,i->src,w);
            } else {
                get(e,1,i->src,w);
                if (w==8) word(e,0xab020023); // adds x3,x1,x2
                else if (w==4) word(e,0x2b020023); // adds w3,w1,w2
                else {
                    unsigned sh=32-w*8;
                    word(e,0x5300002a | ((32-sh)<<16) | ((31-sh)<<10));
                    word(e,0x5300004b | ((32-sh)<<16) | ((31-sh)<<10));
                    word(e,0x2b0b015f); // adds wzr,w10,w11
                    word(e,0x0b020023); // add w3,w1,w2
                    word(e,0x53000063 | ((w*8-1)<<10));
                }
                transfer(e,true,3,0,0,w);
                put(e,2,i->src,w);
            }
        }
        if (!e->recovery) emit_lazy_flags(e,k==CMPXCHG ? CMP : ADD,w,true);
        else emit_flags(e,k==CMPXCHG ? CMP : ADD,w,false,0,0);
        e->nzcv=k==CMPXCHG ? 1 : 2;
        return;
    }
    if (k==MMX) { emit_mmx(e,i,n,prev_nzcv); return; }
    if (k==VECTOR) {
        bool scalar_move_smp=e->smp && w<16 && !i->neon && i->lanes!=ROUND_FP && i->lanes!=PACK_RECIP;
        // 16-byte stores order themselves in vector16() or transfer().
        if (e->ordered && !e->plain && i->store && !scalar_move_smp && w<16) word(e,0xd5033abfu); // dmb ishst before vector store
        unsigned vd=16+i->dst, vs=16+i->src;
        if (i->lanes==ROUND_FP) {
            if (!e->recovery) {
                // Fast native ARM64 FRINT path when MXCSR has default RN,
                // masked exceptions, non-DAZ/FTZ and all inputs are non-NaN.
                unsigned third=(unsigned)(i->imm>>8), imm8=(unsigned)(i->imm&255);
                unsigned mode=(imm8&4) ? 0 : (imm8&3);
                bool suppress_pe=(imm8&8)!=0;
                bool is_scalar=third>=10, is_dbl=(third&1)!=0;
                uint32_t sz=is_dbl ? (1u<<22) : 0;
                transfer(e,false,7,19,offsetof(X86System,mxcsr),4);
                literal(e,8,0xffc0);
                word(e,0x0a0800e7); // and w7,w7,w8
                literal(e,8,0x1f80);
                word(e,0x6b0800ff); // cmp w7,w8
                unsigned slow_mxcsr=e->len;
                word(e,0x54000001); // b.ne slow_round
                unsigned slow_nan=0;
                if (is_scalar) {
                    if (i->load) word(e,is_dbl ? 0xfd400001u : 0xbd400001u);
                    else word(e,0x1e204001u | sz | (vs<<5)); // fmov s1/d1,s/d(vs)
                    word(e,0x1e212020 | sz); // fcmp s1,s1 / d1,d1
                    slow_nan=e->len;
                    word(e,0x54000006); // b.vs slow_round
                    static const uint32_t sfrint[4]={0x1e244020,0x1e254020,0x1e24c020,0x1e25c020};
                    word(e,sfrint[mode] | sz);
                    if (!suppress_pe) {
                        word(e,0x1e212000 | sz); // fcmp s0,s1
                        unsigned exact_br=e->len;
                        word(e,0x54000000); // b.eq exact
                        transfer(e,false,7,19,offsetof(X86System,mxcsr),4);
                        word(e,0x321b00e7); // orr w7,w7,#32 (PE)
                        transfer(e,true,7,19,offsetof(X86System,mxcsr),4);
                        if (!e->overflow) e->words[exact_br]|=(e->len-exact_br)<<5;
                    }
                    xmm_ins_lane(e,vd,0,0,0,is_dbl ? 8 : 4);
                } else {
                    if (i->load) vector16(e,false,0); // ldr q0,[x0]
                    else xmm_mov_q(e,0,vs);
                    word(e,0x4e20e402 | sz); // fcmeq v2,v0,v0
                    word(e,0x6e31a842); // uminv b2,v2.16b
                    word(e,0x0e013c47); // umov w7,v2.b[0]
                    slow_nan=e->len;
                    word(e,0x34000007); // cbz w7,slow_round
                    static const uint32_t vfrint[4]={0x4e218800,0x4e219800,0x4ea18800,0x4ea19800};
                    if (suppress_pe) {
                        word(e,vfrint[mode] | sz);
                    } else {
                        word(e,0x4ea01c01); // mov v1.16b,v0.16b
                        word(e,vfrint[mode] | sz);
                        word(e,0x4e21e402 | sz); // fcmeq v2,v0,v1
                        word(e,0x6e31a842); // uminv b2,v2.16b
                        word(e,0x0e013c47); // umov w7,v2.b[0]
                        unsigned exact_br=e->len;
                        word(e,0x35000007); // cbnz w7,exact
                        transfer(e,false,7,19,offsetof(X86System,mxcsr),4);
                        word(e,0x321b00e7); // orr w7,w7,#32 (PE)
                        transfer(e,true,7,19,offsetof(X86System,mxcsr),4);
                        if (!e->overflow) e->words[exact_br]|=(e->len-exact_br)<<5;
                    }
                    xmm_mov_q(e,vd,0);
                }
                unsigned done_round=e->len;
                word(e,0x14000000); // b done_round
                if (!e->overflow) {
                    e->words[slow_mxcsr]|=(e->len-slow_mxcsr)<<5;
                    e->words[slow_nan]|=(e->len-slow_nan)<<5;
                }
                if (e->hvf) {
                    e->retry[n]=e->len;
                    word(e,0x5400000eu); // b.al retry[n]
                    if (!e->overflow) e->words[done_round]|=e->len-done_round;
                    return;
                }
                if (i->load) mov(e,1,0);
                else {
                    word(e,0x91000269 | (offsetof(X86System,xmm)<<10));
                    word(e,0x91000121 | ((16*i->src)<<10));
                }
                mov(e,0,19);
                literal(e,2,i->dst);
                literal(e,3,i->imm);
                invoke(e,offsetof(Helpers,round));
                e->retry[n]=e->len;
                word(e,0x34000000);
                if (!e->overflow) e->words[done_round]|=e->len-done_round;
                return;
            }
            if (i->load) mov(e,1,0);
            else {
                word(e,0x91000269 | (offsetof(X86System,xmm)<<10));
                word(e,0x91000121 | ((16*i->src)<<10));
            }
            mov(e,0,19);
            literal(e,2,i->dst);
            literal(e,3,i->imm);
            invoke(e,offsetof(Helpers,round));
            e->retry[n]=e->len;
            word(e,0x34000000);
            return;
        }
        if (i->lanes==PACK_RECIP) {
            // Exact RSQRTPS/RCPPS (w==16) and RSQRTSS/RCPSS (w==4):
            // flushes subnormal inputs and outputs to signed zero, preserves FPSR/MXCSR.
            if (i->load) {
                if (w==16) { if (!sse_preloaded) vector16(e,false,0); } // ldr q0,[x0]
                else word(e,0xbd400000u); // ldr s0,[x0]
            } else {
                if (w==16) xmm_mov_q(e,0,vs);
                else word(e,0x1e204000u | (vs<<5)); // fmov s0,s(vs)
            }
            word(e,0xd53b442bu); // mrs x11,fpsr
            word(e,0x52aff009u); // movz w9,#0x7f80,lsl #16 (exponent mask)
            word(e,0x52b0000au); // movz w10,#0x8000,lsl #16 (sign mask)
            word(e,0x4e040d22u); // dup v2.4s,w9
            word(e,0x4e040d44u); // dup v4.4s,w10
            word(e,0x4ea28c03u); // cmtst v3.4s,v0.4s,v2.4s
            word(e,0x4ea41c63u); // orr v3.16b,v3.16b,v4.16b
            word(e,0x4e231c00u); // and v0.16b,v0.16b,v3.16b
            if (e->directed) {
                // An estimate is the same whatever MXCSR says.
                word(e,0xd53b440au); // mrs x10,fpcr
                word(e,0xd51b441fu); // msr fpcr,xzr
            }
            word(e,0x4f03f601u); // fmov v1.4s,#1.0
            if (i->cc&1) word(e,0x6ea1f800u); // fsqrt v0.4s,v0.4s
            word(e,0x6e20fc20u); // fdiv v0.4s,v1.4s,v0.4s
            if (e->directed) word(e,0xd51b440au); // msr fpcr,x10
            word(e,0x4ea28c03u); // cmtst v3.4s,v0.4s,v2.4s
            word(e,0x4ea41c63u); // orr v3.16b,v3.16b,v4.16b
            word(e,0x4e231c00u); // and v0.16b,v0.16b,v3.16b
            word(e,0xd51b442bu); // msr fpsr,x11
            if (w==16) { xmm_mov_q(e,vd,0); e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst); }
            else xmm_write_scalar(e,i->dst,0,4);
            if (!i->load) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->nzcv=prev_nzcv; }
            return;
        }
        if (w<16) {
            if (i->neon) {
                scalar_math(e,i,n,sse_preloaded,prev_nzcv);
                if (!i->load && i->lanes==SIMPLE) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; }
                return;
            }
            // Scalar moves copy raw bits. Only a memory load clears the
            // upper lanes. Register copies preserve them, even for NaNs.
            if (i->load) {
                scalar_load(e,vd,w);
                if (w==4) { e->xmm_z64|=(uint16_t)(1u<<i->dst); e->xmm_z32|=(uint16_t)(1u<<i->dst); }
                else { e->xmm_z64|=(uint16_t)(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst); }
                if (e->hvf && !i->aligned) e->nzcv=prev_nzcv;
            } else if (i->store) {
                if (e->smp && !e->hvf) {
                    word(e,(w==4 ? 0x1e260002u : 0x9e660002u) | (vs<<5)); // fmov w2/x2,s/d(vs)
                    transfer(e,true,2,0,0,w);
                } else {
                    word(e,(w==4 ? 0xbd000000u : 0xfd000000u) | vs);
                    if (e->hvf && !i->aligned) e->nzcv=prev_nzcv;
                }
            } else {
                xmm_write_scalar(e,i->dst,vs,w);
                e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->nzcv=prev_nzcv;
            }
            return;
        }
        if (i->lanes==HALF) {
            unsigned d_lane=(unsigned)(i->imm>>3);
            if (i->store) {
                xmm_umov(e,2,vd,d_lane,8);
                transfer(e,true,2,0,0,8);
            } else if (i->load) {
                transfer(e,false,2,0,0,8);
                xmm_ins_gpr(e,vd,d_lane,2,8);
                e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst);
            } else {
                xmm_ins_lane(e,vd,d_lane,vs,(unsigned)((8-i->imm)>>3),8);
                e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst);
            }
            return;
        }
        if (i->lanes==EXTRACT || i->lanes==TO_GPR) {
            xmm_umov(e,2,vs,(unsigned)i->imm,i->read);
            if (i->store) transfer(e,true,2,0,0,i->read);
            else put(e,2,i->dst,8);
            return;
        }
        if (i->lanes==INSERT || i->lanes==FROM_GPR || i->lanes==LOW_QUAD) {
            if (i->load) transfer(e,false,2,0,0,i->read);
            else if (i->lanes==LOW_QUAD) xmm_umov(e,2,vs,0,8);
            else get(e,2,i->src,i->read);
            if (i->store) transfer(e,true,2,0,0,8);
            else if (i->lanes==INSERT) { xmm_ins_gpr(e,vd,(unsigned)i->imm,2,i->read); e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst); }
            else {
                word(e,0x9e670040u | vd); // fmov d(vd),x2 (zeros upper 64 bits)
                e->xmm_z64|=(uint16_t)(1u<<i->dst);
                if (i->read==4) e->xmm_z32|=(uint16_t)(1u<<i->dst);
                else e->xmm_z32&=(uint16_t)~(1u<<i->dst);
            }
            return;
        }
        if (i->lanes==PACK_CAST) {
            if (!i->cc) {
                // CVTPS2PD: 8-byte load, 2 floats -> 2 doubles.
                if (i->load) word(e,0xfd400000); // ldr d0,[x0]
                else word(e,0x1e604000u | (vs<<5)); // fmov d0,d(vs)
                word(e,0x0e20e402); // fcmeq v2.2s,v0.2s,v0.2s
                word(e,0x2e31a842); // uminv b2,v2.8b
                word(e,0x0e013c47); // umov w7,v2.b[0]
                e->retry[n]=e->len;
                word(e,0x34000007); // cbz w7,retry
                word(e,0x0e617800); // fcvtl v0.2d,v0.2s
                e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst);
            } else {
                // CVTPD2PS: 16-byte load, 2 doubles -> 2 floats (zeros upper 64 bits).
                if (i->load) { if (!sse_preloaded) vector16(e,false,0); } // ldr q0,[x0]
                else xmm_mov_q(e,0,vs);
                word(e,0x4e60e402); // fcmeq v2.2d,v0.2d,v0.2d
                word(e,0x6e31a842); // uminv b2,v2.16b
                word(e,0x0e013c47); // umov w7,v2.b[0]
                e->retry[n]=e->len;
                word(e,0x34000007); // cbz w7,retry
                word(e,0x0e616800); // fcvtn v0.2s,v0.2d
                e->xmm_z64|=(uint16_t)(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst);
            }
            xmm_mov_q(e,vd,0);
            return;
        }
        if (i->lanes==INT_DOUBLE || i->lanes==DUP_DOUBLE) {
            // The memory operand is only eight bytes, even at a page end.
            if (i->load) word(e,0xfd400000); // ldr d0,[x0]
            else word(e,0x1e604000u | (vs<<5)); // fmov d0,d(vs)
            if (i->lanes==DUP_DOUBLE) word(e,0x4e080400); // dup v0.2d,v0.d[0]
            else {
                word(e,0x0f20a400); // sshll v0.2d,v0.2s,#0
                word(e,0x4e61d800); // scvtf v0.2d,v0.2d (exact)
            }
            xmm_mov_q(e,vd,0);
            e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst);
            return;
        }
        if (!i->lanes && !i->neon) {
            if (i->store) { vector16(e,true,vs); if (e->hvf && !i->aligned) e->nzcv=prev_nzcv; }
            else if (i->load) {
                vector16(e,false,vd);
                e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst);
                if (e->hvf && !i->aligned) e->nzcv=prev_nzcv;
            } else {
                if (vd!=vs) xmm_mov_q(e,vd,vs);
                if (e->xmm_z64&(1u<<i->src)) e->xmm_z64|=(uint16_t)(1u<<i->dst); else e->xmm_z64&=(uint16_t)~(1u<<i->dst);
                if (e->xmm_z32&(1u<<i->src)) e->xmm_z32|=(uint16_t)(1u<<i->dst); else e->xmm_z32&=(uint16_t)~(1u<<i->dst);
                e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->nzcv=prev_nzcv;
            }
            return;
        }
        if ((!i->lanes || i->lanes==SATURATE) && i->neon && !i->store) {
            unsigned src_v=i->load ? 0u : vs;
            if (i->load && !sse_preloaded) vector16(e,false,0); // ldr q0,[x0]
            unsigned rn=((i->neon>>5)&31u)==1u ? vd : src_v;
            unsigned rm=((i->neon>>16)&31u)==1u ? vd : src_v;
            word(e,(i->neon&~0x001f03ffu) | (rm<<16) | (rn<<5) | vd);
            if (!i->lanes && i->neon==0x6e201c00u && !i->load && i->src==i->dst) {
                e->xmm_z64|=(uint16_t)(1u<<i->dst); e->xmm_z32|=(uint16_t)(1u<<i->dst);
            } else {
                e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst);
            }
            if (!i->load) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->nzcv=prev_nzcv; }
            return;
        }
            if (i->dst<16) { e->xmm_z64&=(uint16_t)~(1u<<i->dst); e->xmm_z32&=(uint16_t)~(1u<<i->dst); }
            if (i->lanes==SHUFFLE && !i->store &&
            ((i->imm&0xffu)==0x00u || (i->imm&0xffu)==0x55u ||
             (i->imm&0xffu)==0xaau || (i->imm&0xffu)==0xffu)) {
            unsigned src_v=i->load ? 0u : vs;
            if (i->load && !sse_preloaded) vector16(e,false,0); // ldr q0,[x0]
            word(e,0x4e040400u | (((unsigned)i->imm&3u)<<19) | (src_v<<5) | vd);
            if (!i->load) { e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->nzcv=prev_nzcv; }
            return;
        }
        if (i->lanes==SHUFFLE_PAIR && !i->cc && !i->load && !i->store && vd==vs &&
            ((i->imm&0xffu)==0x00u || (i->imm&0xffu)==0x55u ||
             (i->imm&0xffu)==0xaau || (i->imm&0xffu)==0xffu)) {
            word(e,0x4e040400u | (((unsigned)i->imm&3u)<<19) | (vd<<5) | vd);
            e->tlb_live=prev_tlb; e->tlb_base=prev_tlb_base; e->nzcv=prev_nzcv;
            return;
        }
        if (i->lanes==PACK_MATH && i->cc<2 && !i->store &&
            i->neon!=0x4e21d800 && (i->neon&~0x400000u)!=0x6ea1f800) {
            if (i->load && !sse_preloaded) vector16(e,false,0);
            packed_binary(e,i,n,vd,i->load ? 0u : vs,prev_nzcv);
            return;
        }
        if (i->load) { if (!sse_preloaded) vector16(e,false,0); } // ldr q0,[x0]
        else xmm_mov_q(e,0,vs);
        if (i->lanes==FLOAT_MASK) {
            word(e,i->cc ? 0x6f410400 : 0x6f210400); // ushr by 63 or 31
            if (!i->cc) word(e,0x6f611400); // usra v0.2d,v0.2d,#31
            word(e,0x0e043c02);
            word(e,0x0e143c03);
            word(e,i->cc ? 0x2a030442 : 0x2a030842);
            put(e,2,i->dst,8);
            return;
        }
        if (i->lanes==VARIABLE_SHIFT) {
            xmm_mov_q(e,1,vd);
            // SSE uses the entire low quadword. Clamp before DUP since
            // NEON only inspects the signed low byte of each lane.
            word(e,0x4e083c02); // umov x2,v0.d[0]
            word(e,0xd2800803); // mov x3,#64
            word(e,0xeb03005f);
            word(e,0x9a833042); // csel x2,x2,x3,lo
            if (i->cc) word(e,0xcb0203e2);
            word(e,0x4e010c40); // dup v0.16b,w2
            word(e,i->neon);
        } else if (i->lanes==ALIGN_BYTES) {
            xmm_mov_q(e,1,vd);
            if (i->imm<16) word(e,0x6e010000 | (i->imm<<11));
            else if (i->imm<32) {
                word(e,0x4f00e402); // movi v2.16b,#0
                word(e,0x6e020020 | ((i->imm-16)<<11));
            } else word(e,0x4f00e400);
        } else if (i->lanes==PACK_SELECT) {
            uint32_t sz=(i->cc&2) ? (1u<<22) : 0;
            xmm_mov_q(e,1,vd);
            word(e,0x4e20e402 | sz); // fcmeq v2,v0,v0
            word(e,0x4e21e423 | sz); // fcmeq v3,v1,v1
            word(e,0x4e231c42); // and v2.16b,v2.16b,v3.16b
            word(e,0x6e31a842); // uminv b2,v2.16b
            word(e,0x0e013c47); // umov w7,v2.b[0]
            e->retry[n]=e->len;
            word(e,0x34000007); // cbz w7,retry
            word(e,((i->cc&1) ? 0x6ea0e422 : 0x6ea1e402) | sz); // fcmgt v2,v1,v0 or v0,v1
            word(e,0x6e601c22); // bsl v2.16b,v1.16b,v0.16b
            word(e,0x4ea21c40); // mov v0.16b,v2.16b
            // As in the scalar form: denormals-are-zero covers the result.
            if (!e->hvf) {
                transfer(e,false,7,20,offsetof(Slice,daz),4);
                word(e,0x34000067u); // cbz w7,+12
            }
            if (!e->hvf || e->daz) {
                word(e,sz ? 0x6f03f601 : 0x4f03f601); // fmov v1.2d/4s,#1.0
                word(e,0x6e21dc00 | sz); // fmul v0,v0,v1
            }
        } else if (i->lanes==PACK_COMPARE) {
            unsigned shape=i->cc ? 1u<<22 : 0;
            unsigned pred=i->imm&3;
            xmm_mov_q(e,1,vd);
            if (pred==3) {
                // Ordered iff both lanes equal themselves.
                word(e,0x4e20e402 | shape);
                word(e,0x4e21e423 | shape);
                word(e,0x4e231c42);
            } else {
                word(e,(pred==0 ? 0x4e20e422 : pred==1 ? 0x6ea1e402 : 0x6e21e402) | shape);
            }
            word(e,((pred==3) != !!(i->imm&4)) ? 0x6e205840 : 0x4ea21c40);
        } else if (i->lanes==TABLE) {
            // TBL answers an index beyond the table with zero, as PSHUFB
            // does one with its top bit set.
            xmm_mov_q(e,1,vd);
            word(e,0x4f04e5e2); // movi v2.16b,#0x8f
            word(e,0x4e221c00); // and v0.16b,v0.16b,v2.16b
            word(e,0x4e000020); // tbl v0.16b,{v1.16b},v0.16b
        } else if (i->lanes==MADD_BYTES) {
            xmm_mov_q(e,1,vd);
            word(e,0x2f08a422); // ushll v2.8h,v1.8b,#0
            word(e,0x0f08a403); // sshll v3.8h,v0.8b,#0
            word(e,0x4e639c42); // mul v2.8h,v2.8h,v3.8h
            word(e,0x6f08a421); // ushll2 v1.8h,v1.16b,#0
            word(e,0x4f08a400); // sshll2 v0.8h,v0.16b,#0
            word(e,0x4e609c21); // mul v1.8h,v1.8h,v0.8h
            word(e,0x4e411840); // uzp1 v0.8h,v2.8h,v1.8h
            word(e,0x4e415841); // uzp2 v1.8h,v2.8h,v1.8h
            word(e,0x4e610c00); // sqadd v0.8h,v0.8h,v1.8h
        } else if (i->lanes==MUL_EVEN) {
            xmm_mov_q(e,1,vd);
            word(e,0x4e801800); // uzp1 v0.4s,v0.4s,v0.4s
            word(e,0x4e811821);
            word(e,0x2ea0c020); // umull v0.2d,v1.2s,v0.2s
        } else if (i->lanes==WORD_SHUFFLE) {
            word(e,0x4ea01c01); // preserve original lanes in v1
            for (unsigned j=0;j<4;j++) {
                unsigned src=i->cc+((i->imm>>(2*j))&3), dst=i->cc+j;
                if (src!=dst) word(e,0x6e020420 | (dst<<18) | (src<<12));
            }
        } else if (i->lanes==PACK_MATH && i->cc>=2) {
            float_to_integer(e,i,n);
        } else if (i->lanes==PACK_MATH) {
            if (i->neon==0x4e21d800) {
                // CVTDQ2PS (scvtf v0.4s,v0.4s): integer input, never retries.
                word(e,i->neon);
            } else {
                // SQRTPS / SQRTPD: require all lanes >= 0.0 and non-NaN.
                word(e,i->cc ? 0x6ee0c802 : 0x6ea0c802); // fcmge v2,v0,#0.0
                word(e,0x6e31a842); // uminv b2,v2.16b
                word(e,0x0e013c47); // umov w7,v2.b[0]
                e->retry[n]=e->len;
                word(e,0x34000007); // cbz w7,retry
                word(e,i->neon);
            }
        } else if (i->lanes==BYTE_MASK) {
            // Move sign bits into adjacent positions in each 64-bit half.
            word(e,0x6f090400); // ushr v0.16b,v0.16b,#7
            word(e,0x6f191400); // usra v0.8h,v0.8h,#7
            word(e,0x6f321400); // usra v0.4s,v0.4s,#14
            word(e,0x6f641400); // usra v0.2d,v0.2d,#28
            word(e,0x0e013c02); // umov w2,v0.b[0]
            word(e,0x0e113c03); // umov w3,v0.b[8]
            word(e,0x2a032042); // orr w2,w2,w3,lsl #8
            put(e,2,i->dst,8);
            return;
        } else if (i->lanes==NARROW) {
            xmm_mov_q(e,1,vd);
            word(e,i->neon); // sqxtn/sqxtun v2 from v1
            word(e,(i->neon&~0x20u)|0x40000000); // upper half from v0
            word(e,0x4ea21c40); // mov v0.16b,v2.16b
        } else if (i->lanes==PACK_SHIFT) {
            if (i->neon) word(e,i->neon);
            else if (i->imm>=16) word(e,0x6e201c00);
            else if (i->imm) {
                word(e,0x4f00e401); // zero v1
                if (i->cc==3) word(e,0x6e010000 | (i->imm<<11)); // ext v0,v0,v1
                else word(e,0x6e000020 | ((16-i->imm)<<11)); // ext v0,v1,v0
            }
        } else if (i->lanes==SHUFFLE || i->lanes==SHUFFLE_PAIR) {
            // PSHUFD selects four independent words. Build byte indices
            // once at translation time and apply a single table lookup.
            bool pair=i->lanes==SHUFFLE_PAIR;
            if (pair) xmm_mov_q(e,1,vd);
            uint64_t mask[2]={0};
            for (unsigned j=0;j<16;j++) {
                uint64_t idx=4*((i->imm>>(2*(j/4)))&3)+(j&3);
                if (pair && i->cc) idx=8*((i->imm>>(j/8))&1)+(j&7);
                if (pair && j<8) idx+=16;
                mask[j/8]|=idx<<(8*(j&7));
            }
            literal(e,1,mask[0]);
            literal(e,2,mask[1]);
            word(e,0x9e670022); // fmov d2,x1
            word(e,0x4e181c42); // mov v2.d[1],x2
            word(e,pair ? 0x4e022000 : 0x4e020000); // tbl v0.16b,{v0.16b},v2.16b
        } else if (i->lanes==MADD || i->lanes==HIGH_SIGNED || i->lanes==HIGH_UNSIGNED) {
            uint32_t u=i->lanes==HIGH_UNSIGNED ? 0x20000000 : 0;
            xmm_mov_q(e,1,vd);
            word(e,0x0e60c022|u); // widen low products into v2
            word(e,0x4e60c020|u); // widen high products into v0
            if (i->lanes==MADD) word(e,0x4ea0bc40); // addp v0.4s,v2.4s,v0.4s
            else {
                word(e,0x0f108443); // shrn v3.4h,v2.4s,#16
                word(e,0x4f108403); // shrn2 v3.8h,v0.4s,#16
                word(e,0x4ea31c60); // mov v0.16b,v3.16b
            }
        } else if (i->neon) {
            xmm_mov_q(e,1,vd);
            word(e,i->neon);
        }
        if (i->store) vector16(e,true,0); // str q0,[x0]
        else xmm_mov_q(e,vd,0);
        if (!i->load && !i->store && (i->lanes==SIMPLE || i->lanes==SHUFFLE || i->lanes==SHUFFLE_PAIR ||
            i->lanes==PACK_SHIFT || i->lanes==NARROW || i->lanes==SATURATE))
            e->nzcv=prev_nzcv;
        return;
    }
    if (k==PUSH_MEMORY) {
        if (e->hvf) {
            if (w==8) {
                hvf_guard_user(e,25u,n);
                word(e,0xf81f8322u); // stur x2,[x25,#-8] (faults before mutating RSP)
                word(e,0xd1002339u); // sub x25,x25,#8
            } else {
                word(e,0x51001323u); // sub w3,w25,#4 (zero-extended 32-bit stack VA)
                word(e,0xb9000062u); // str w2,[x3] (faults before mutating ESP)
                word(e,0x2a0303f9u); // mov w25,w3
            }
            e->nzcv=prev_nzcv;
            return;
        }
        transfer(e,true,2,20,offsetof(Slice,tmp),8);
        mov(e,0,20);
        mov(e,1,19);
        literal(e,2,0);
        invoke(e,offsetof(Helpers,stack));
        e->terminal_fail=e->len;
        word(e,0xb4000000);
        transfer(e,false,2,20,offsetof(Slice,tmp),8);
        transfer(e,true,2,0,0,w);
        get(e,1,SP,w);
        offset(e,1,-(uint64_t)w,w==4);
        put(e,1,SP,w);
        return;
    }
    if (k==INDIRECT) {
        if (!i->load) get(e,2,i->src,w);
        if (i->call) {
            if (e->hvf) {
                if (w==8) check_target(e);
                hvf_guard_user(e,25u,n);
                literal(e,1,w==8 ? i->next : (uint32_t)i->next);
                word(e,w==8 ? 0xf81f8321u : 0xb81fc321u); // stur x/w1,[x25,#-8/#-4] (faults before mutating SP)
                word(e,w==8 ? 0xd1002339u : 0x51001339u); // sub x/w25,x/w25,#8/#4
                return;
            }
            if (!e->recovery) {
                // Fast inline write_tlb path for CALL reg / CALL [mem] (no C call_stack!).
                unsigned slow_canon=0;
                if (w==8) {
                    word(e,0x93400000 | (47u<<16) | (63u<<10) | (2u<<5) | 9);
                    word(e,0x91000529);
                    word(e,0xf100053f);
                    slow_canon=e->len;
                    word(e,0x54000008); // b.hi slow_cs
                }
                mov(e,7,2); // save target PC in x7 (preserve persistent stack cache x5,x6!)
                get(e,2,SP,w);
                offset(e,2,-(uint64_t)w,w==4);
                word(e,0xcb05004b); // sub x11,x2,x5
                word(e,0xf100017f | ((4096u-w)<<10)); // cmp x11,#(4096-w)
                unsigned slow_wtlb=e->len;
                word(e,0x54000008); // b.hi slow_wtlb
                unsigned store_ret=e->len;
                literal(e,1,i->next);
                word(e,0x382b68c1u | ((unsigned)__builtin_ctz(w)<<30)); // str w1/x1,[x6,x11]
                put(e,2,SP,w);
                mov(e,2,7);
                unsigned done_cs=e->len;
                word(e,0x14000000); // b done_cs
                if (!e->overflow) e->words[slow_wtlb]|=(e->len-slow_wtlb)<<5;
                word(e,0xd34c5c49); // ubfx x9,x2,#12,#12
                word(e,0x8b0911c9); // add x9,x14,x9,lsl #4 (write_tlb)
                word(e,0xa9404129); // ldp x9,x16,[x9]
                word(e,0xcb09004b); // sub x11,x2,x9
                word(e,0xf100017f | ((4096u-w)<<10)); // cmp x11,#(4096-w)
                unsigned slow_cs=e->len;
                word(e,0x54000008); // b.hi slow_cs
                mov(e,5,9);
                mov(e,6,16);
                word(e,0x14000000 | ((store_ret-e->len)&0x3ffffffu)); // b store_ret
                if (!e->overflow) e->words[slow_cs]|=(e->len-slow_cs)<<5;
                mov(e,2,7);
                if (slow_canon && !e->overflow) e->words[slow_canon]|=(e->len-slow_canon)<<5;
                transfer(e,true,2,20,offsetof(Slice,tmp),8);
                mov(e,0,20);
                mov(e,1,19);
                invoke(e,offsetof(Helpers,stack));
                e->terminal_fail=e->len;
                word(e,0xb4000000);
                literal(e,1,i->next);
                transfer(e,true,1,0,0,w);
                get(e,3,SP,w);
                offset(e,3,-(uint64_t)w,w==4);
                put(e,3,SP,w);
                transfer(e,false,2,20,offsetof(Slice,tmp),8);
                if (!e->overflow) e->words[done_cs]|=(e->len-done_cs)&0x3ffffff;
            } else {
                transfer(e,true,2,20,offsetof(Slice,tmp),8);
                mov(e,0,20);
                mov(e,1,19);
                invoke(e,offsetof(Helpers,stack));
                e->terminal_fail=e->len;
                word(e,0xb4000000);
                literal(e,1,i->next);
                transfer(e,true,1,0,0,w);
                get(e,3,SP,w);
                offset(e,3,-(uint64_t)w,w==4);
                put(e,3,SP,w);
                transfer(e,false,2,20,offsetof(Slice,tmp),8);
            }
        } else if (w==8) check_target(e);
        return;
    }
    if (k>=PUSH) {
        if (k==RET && w==8) check_target(e);
        if (k==POPFLAGS) {
            literal(e,3,0x44100);
            word(e,0xea03005f); // tst x2,x3
            e->retry[n]=e->len;
            word(e,0x54000001); // b.ne retry TF, NT, AC before changing SP
            // User POPF cannot alter IF or IOPL. The same cached entry
            // can be reached in either ring, so test CS at execution time.
            transfer(e,false,3,19,offsetof(X86System,segment)+2,2);
            word(e,0x360000c3); // tbz w3,#0,+24
            literal(e,3,0x3200);
            transfer(e,false,4,19,offsetof(X86System,frame.rflags),8);
            word(e,0x8a230042); // bic x2,x2,x3
            word(e,0x8a030084); // and x4,x4,x3
            word(e,0xaa040042); // orr x2,x2,x4
            literal(e,3,0x203ed5);
            word(e,0x8a030042); // and x2,x2,x3
            word(e,0xb27f0042); // orr x2,x2,#2
            transfer(e,true,2,19,offsetof(X86System,frame.rflags),8);
            emit_clear_lazy_flags(e);
        }
        if (i->store) {
            if (k==PUSHFLAGS) {
                emit_flush_flags(e);
                transfer(e,false,2,19,offsetof(X86System,frame.rflags),8);
                literal(e,3,~UINT64_C(0x30000)); // exclude VM and RF
                word(e,0x8a030042); // and x2,x2,x3
            } else if (i->src!=NONE) get(e,2,i->src,w);
            else literal(e,2,k==CALL ? i->next : i->imm);
            transfer(e,true,2,0,0,w);
        }
        get(e,1,k==LEAVE ? 5 : SP,w);
        offset(e,1,i->store ? -(uint64_t)w : w+(k==RET ? i->imm : 0),w==4);
        put(e,1,SP,w);
        if (k==POPFLAGS && !e->recovery) {
            transfer(e,false,3,19,offsetof(X86System,pending),1); // ldrb w3,[x19,#pending]
            e->irq_exit[n]=e->len;
            word(e,0x35000003); // cbnz w3,irq_exit
        }
        if (k!=RET && k!=CALL && i->load && k!=POPFLAGS) put(e,2,i->dst,w);
        if (e->hvf && (k==PUSH || k==POP || k==LEAVE)) e->nzcv=prev_nzcv;
        return;
    }
    if (k==CMOV) {
        int cond=(!i->load || (e->hvf && !i->aligned)) ? arm_cond(i->cc,prev_nzcv) : -1;
        if (!i->load) get(e,2,i->src,w);
        get(e,1,i->dst,w);
        if (cond>=0) {
            word(e,0x9a810042 | ((unsigned)cond<<12)); // csel x2,x2,x1,cond
            put(e,2,i->dst,w);
            e->nzcv=prev_nzcv;
            return;
        }
        check(e,i->cc);
        word(e,0xf100001f);
        word(e,0x9a811042);
        put(e,2,i->dst,w);
        return;
    }
    if (i->load && i->dst==NONE) mov(e,1,2);
    else if (i->immediate_product) literal(e,1,i->imm);
    else if (k<=IMUL) get(e,1,i->dst,w);
    if (i->src!=NONE) get(e,2,i->src,i->read);
    else if (!i->load || (i->dst==NONE && k!=NEG && k!=INVERT)) literal(e,2,i->imm);
    if (i->store && !i->load) {
        transfer(e,true,2,0,0,w);
        if (e->hvf && !i->aligned) e->nzcv=prev_nzcv;
        return;
    }
    if (k==NEG) {
        if (!i->preserve) {
            word(e,w==8 ? 0xcb0203e3u : 0x4b0203e3u); // neg x/w3,x/w2
            if (w<4) word(e,0x53000063u | ((w*8-1)<<10));
            if (i->store) transfer(e,true,3,0,0,w);
            else put(e,3,i->dst,w);
            return;
        }
        if (w==8) word(e,0xeb0203e3); // subs x3,xzr,x2
        else if (w==4) word(e,0x6b0203e3); // subs w3,wzr,w2
        else {
            unsigned sh=32-w*8;
            word(e,0x5300004b | ((32-sh)<<16) | ((31-sh)<<10));
            word(e,0x6b0b03ff); // subs wzr,wzr,w11
            word(e,0x4b0203e3); // neg w3,w2
            word(e,0x53000063 | ((w*8-1)<<10));
        }
        if (i->store) transfer(e,true,3,0,0,w);
        else put(e,3,i->dst,w);
        literal(e,1,0);
        if (!e->recovery) emit_lazy_flags(e,SUB,w,true);
        else emit_flags(e,SUB,w,false,0,0);
        e->nzcv=1;
        return;
    }
    if (k==MOV || k==EXTEND || k==INVERT || k==BSWAP) {
        if (k==BSWAP) word(e,w==8 ? 0xdac00c42 : 0x5ac00842); // rev x2,x2 or w2,w2
        if (k==INVERT) word(e,0xaa2203e2); // mvn x2,x2
        if (k==EXTEND) word(e,0x93400042 | ((i->read*8-1)<<10)); // sbfx
        if (i->store) transfer(e,true,2,0,0,w);
        else put(e,2,i->dst,w);
        if ((!i->load && !i->store) || (e->hvf && !i->aligned)) e->nzcv=prev_nzcv;
        return;
    }
    if (k==IMUL) {
        if (!i->preserve) {
            word(e,w==8 ? 0x9b027c23u : 0x1b027c23u); // mul x/w3,x/w1,x/w2
            put(e,3,i->dst,w);
            return;
        }
        emit_flush_flags(e);
        if (w==2) { word(e,0x13003c21); word(e,0x13003c42); }
        word(e,w==8 ? 0x9b027c23 : 0x9b227c23); // mul x3 or smull x3
        if (w==8) word(e,0x9b427c22); // smulh x2,x1,x2
        mov(e,1,3);
        put(e,3,i->dst,w);
        emit_product_flags(e,w);
        return;
    }
    bool lazy_ok=!e->recovery && (k==ADD || k==SUB || k==CMP || k==AND || k==OR || k==XOR || k==TEST || k==INC || k==DEC);
    bool overwrites_all=!i->variable && (k==SHL || k==SHR || k==SAR) && (i->imm&(w==8 ? 63u : 31u))!=0;
    bool adc_live_cf=(k==ADC || k==SBB) && w>=4 && !i->load && !i->store && (prev_nzcv==1 || prev_nzcv==2);
    if ((k==ADC || k==SBB) && !adc_live_cf) emit_flush_flags(e);
    else if (adc_live_cf) { if (i->preserve) emit_clear_lazy_flags(e); }
    else if (i->preserve && (k==INC || k==DEC) && i->keep_cf) {
        if (!i->load && !i->store && (prev_nzcv==1 || prev_nzcv==2)) {
            word(e,prev_nzcv==2 ? 0x1a9f37e9u : 0x1a9f27e9u); // cset w9,cs/cc
            transfer(e,false,10,19,offsetof(X86System,frame.rflags),8);
            word(e,0xb340012au); // bfi x10,x9,#0,#1
            transfer(e,true,10,19,offsetof(X86System,frame.rflags),8);
        } else if (i->load || i->store || prev_nzcv!=3) emit_flush_cf(e);
    }
    else if (i->preserve && !lazy_ok) {
        if (overwrites_all) emit_clear_lazy_flags(e);
        else emit_flush_flags(e);
    }
    unsigned skip=0;
    if (i->variable) {
        get(e,2,1,1);
        word(e,w==8 ? 0x92401442 : 0x92401042); // mask CL to 6 or 5 bits
        // A zero count preserves the value and the flags; a 32-bit register is
        // still written, which clears its upper half.
        if (w==4 && !i->store) put(e,1,i->dst,4);
        skip=e->len;
        word(e,0xb4000002);
    }
    bool flag_arith=i->preserve && (k==ADD || k==SUB || k==CMP || k==INC || k==DEC ||
                    ((k==ADC || k==SBB) && w>=4));
    uint32_t op;
    switch (k) {
    case ADC: case SBB:
        if (adc_live_cf) {
            if (k==ADC && prev_nzcv==1) { word(e,0x1a9f27e9u); word(e,0x7100053fu); }
            else if (k==SBB && prev_nzcv==2) { word(e,0x1a9f37e9u); word(e,0x6b0903ffu); }
        } else {
            transfer(e,false,9,19,offsetof(X86System,frame.rflags),4);
            word(e,0x12000129); // and w9,w9,#1
            // ARM C is carry on addition and no-borrow on subtraction.
            word(e,k==ADC ? 0x7100053f : 0x6b0903ff); // cmp w9,#1 or cmp wzr,w9
        }
        op=k==ADC ? (flag_arith ? 0xba000000 : 0x9a000000) :
                    (flag_arith ? 0xfa000000 : 0xda000000);
        break;
    case OR: op=0xaa000000; break;
    case TEST: case AND: op=0x8a000000; break;
    case CMP: case SUB: case DEC: op=(flag_arith && w>=4) ? 0xeb000000 : 0xcb000000; break;
    case XOR: op=0xca000000; break;
    case SHL: op=0x9ac02000; break;
    case SHR: op=0x9ac02400; break;
    case ROL: word(e,0xcb0203e2); // neg x2,x2 (RORV masks the count)
        /* fall through */
    case ROR: op=0x9ac02c00; break;
    case SAR: op=0x9ac02800; break;
    default: op=(flag_arith && w>=4) ? 0xab000000 : 0x8b000000; break;
    }
    if (w!=8) op&=0x7fffffff;
    if (e->smp && i->locked && i->store) {
        unsigned scale=(unsigned)__builtin_ctz(w);
        if (w>1) {
            word(e,0xf240001fu | ((scale-1u)<<10)); // tst x0,#(w-1)
            e->retry[n]=e->len;
            word(e,0x54000001u); // b.ne retry
        }
        word(e,0xd5033bbfu); // dmb ish (full x86 LOCK barrier)
        unsigned loop=e->len;
        word(e,0x085ffc01u | (scale<<30)); // ldaxr{b/h/w/x} x1,[x0]
        word(e,op | (2<<16) | (1<<5) | 3);
        if (w<4) word(e,0x53000063u | ((w*8-1)<<10));
        word(e,0x0809fc03u | (scale<<30)); // stlxr{b/h/w/x} w9,x3,[x0]
        word(e,0x35000009u | (((loop-e->len)&0x7ffffu)<<5)); // cbnz w9,loop
        word(e,0xd5033bbfu); // dmb ish
    } else {
        if (w<4 && (k==ROL || k==ROR)) {
            // Repeat the narrow operand across W3 for a 32-bit rotate.
            word(e,0x2a014023);
            if (w==1) word(e,0x2a032063);
            word(e,0x1ac22c63);
        } else if (w<4 && k==SAR) {
            word(e,w==1 ? 0x13001c23 : 0x13003c23);
            word(e,0x1ac22863);
        } else word(e,op | (2<<16) | (1<<5) | 3);
        if (w<4) word(e,0x53000063 | ((w*8-1)<<10)); // uxtb/uxth
        if (i->store) transfer(e,true,3,0,0,w);
        else if (k!=TEST && k!=CMP) put(e,3,i->dst,w);
    }
    if (i->preserve) {
        if (flag_arith && w<4) {
            unsigned sh=32-w*8;
            word(e,0x5300002a | ((32-sh)<<16) | ((31-sh)<<10)); // lsl w10,w1,#sh
            word(e,0x5300004b | ((32-sh)<<16) | ((31-sh)<<10)); // lsl w11,w2,#sh
            bool is_sub=k==SUB || k==CMP || k==DEC;
            word(e,(is_sub ? 0x6b0b015f : 0x2b0b015f)); // subs/adds wzr,w10,w11
        }
        if (lazy_ok) emit_lazy_flags(e,((k==INC || k==DEC) && !i->keep_cf) ? (k==INC ? ADD : SUB) : k,w,i->keep_nzcv);
        else emit_flags(e,k,w,i->variable,2,i->imm);
        if (k==SUB || k==CMP || (k==SBB && w>=4))
            e->nzcv=1;
        else if (k==AND || k==OR || k==XOR || k==TEST)
            e->nzcv=(!lazy_ok || i->keep_nzcv) ? 1 : 0;
        else if (k==ADD || (k==ADC && w>=4)) e->nzcv=2;
        else if (k==INC || k==DEC) e->nzcv=3;
    } else if (i->load && !i->store && (k==CMP || k==TEST) && !e->recovery && (w==1 || w>=4)) {
        // The block pass drops the flag record of a memory compare whose
        // only reader is the next branch. Leave that branch live NZCV.
        uint32_t sf=w==8 ? 0x80000000u : 0;
        if (k==TEST) {
            word(e,sf | 0x0a020023u); // and x/w3,x/w1,x/w2
            if (w==1) { word(e,0x53081c69u); word(e,0x7100013fu); } // lsl w9,w3,#24; cmp w9,#0
            else word(e,sf | 0x7100007fu); // cmp x/w3,#0
        } else if (w==1) {
            word(e,0x53081c29u); // lsl w9,w1,#24
            word(e,0x53081c51u); // lsl w17,w2,#24
            word(e,0x6b11013fu); // cmp w9,w17
        } else word(e,sf | 0x6b02003fu); // cmp x/w1,x/w2
        e->nzcv=1;
    }
    if (skip && !e->overflow) e->words[skip]|=(e->len-skip)<<5;
}

enum {
    BF_ONCE=1u<<0, BF_INVERT=1u<<1, BF_LAZY=1u<<2, BF_FWAIT=1u<<3,
    BF_VECTOR_ACCESS=1u<<4, BF_SPECIAL_READ=1u<<5, BF_SPECIAL_STORE=1u<<6,
    BF_RMW=1u<<7, BF_RECOVERY=1u<<8, BF_WIDE=1u<<9, BF_SIMD=1u<<10,
    BF_COPY=1u<<11, BF_COMPARE=1u<<12, BF_EQUAL=1u<<13, BF_SCALAR=1u<<14,
    BF_TIMESTAMP=1u<<15, BF_MATH=1u<<16, BF_KERNEL=1u<<17, BF_USER_ONLY=1u<<18,
    BF_IRQ_BOUNDARY=1u<<19, BF_SHADOW_BLOCK=1u<<20, BF_MONITOR=1u<<21,
    BF_SHADOW_SAFE=1u<<22, BF_BOOT_OK=1u<<23, BF_FLUSH_AFTER=1u<<24,
    BF_DEV_STORE=1u<<25,
    BF_REP_SHIFT=26, BF_DIRECT=1u<<29, BF_DEVW_SHIFT=30
};
typedef struct {
    uint8_t bytes[MAX_BYTES];
    uint8_t offsets[MAX_INS];
} BlockData;
typedef struct {
    uint64_t pc;
    BlockData *data;
    uint32_t entry;
    uint32_t flags;
    uint32_t valid_gen;
    uint8_t len, count, heat, device_reg;
} Block;
_Static_assert(sizeof(Block)==32,"Block must fit 4 ways per 128-byte cache line");
static inline unsigned blk_repeat(const Block *b) { unsigned v=(b->flags>>BF_REP_SHIFT)&7u; return v ? (1u<<(v-1)) : 0; }
// An OUT by itself: only the data port of PCI configuration changes what an
// address means. Devices announce what they write to memory themselves.
enum { PORT_BLOCK=0xff };
static inline bool port_flushes(const Block *b, const X86System *s)
{
    return b->device_reg!=PORT_BLOCK || (s->frame.gpr[2]&0xfffcu)==0xcfcu;
}
static inline unsigned blk_dev_width(const Block *b)
{
    unsigned v=(b->flags>>BF_DEVW_SHIFT)&3u;
    if (!v) return 0;
    if (b->device_reg&0x20u) return v;
    return v==3 ? 16u : v<<2;
}

typedef struct {
    Block *b;
    uint32_t gen;
} RecentEntry;

typedef struct {
    bool valid, jc_has_math, jc_has_simd;
    bool wide, user, has_watch;
    uint32_t valid_tag;
    uint32_t user_steps;
    uint64_t lru;
    uint64_t cr3, cr0, cr4, efer, region32;
    uint32_t mxcsr_ctl;
    const uint8_t *ram;
    size_t ram_size;
    FastTLB read_tlb, write_tlb;
    FastL1JC l1_jc;
    FastL2JC l2_jc;
    FetchEntry fetch_cache[FETCH_SIZE];
    uint32_t fetch_gen;
    RecentEntry recent[RECENT_SIZE];
    uint32_t recent_gen;
    // 32-bit programs ran under the hypervisor with this bank current: the
    // pages their translations and shadow tables depend on are tracked by it.
    bool hvf_used;
    uint8_t tracker; // the bank that does this for the same program, plus one
} CacheBank;


typedef struct {
    uint64_t target_pc;
    uint32_t patch_word;
    uint32_t valid_tag;
} PendingLink;

struct X86HVF;

// A peer announced a store to this page-table entry, which has not changed yet.
// seq: each peer's slice_seq when that was seen.
enum { UNSETTLED=32 };
typedef struct UnsettledEntry { uint64_t old; uint32_t pfn, off, seq[X86_MAX_VCPUS]; } UnsettledEntry;

struct X86DBT {
    uint32_t *arena;
    unsigned used, scratch_used;
    unsigned tramp[TRAMP_COUNT], tramp_words;
    X86DBTStats stats;
#ifdef PT_XNU_PROFILE
    X86DBTReason reason;
#endif
    bool coherent, watch_regions, fast_x87, smp, scalar_chains, integer_runs, pin_gprs, cold_unaligned, direct_lea;
    bool hvf_group, hvf64;
    uint8_t smp_stack, smp_order, smp_hvf;
    unsigned pt_write_exits;
    uint64_t stats_reclaims;
    // Cross-vCPU code invalidations received: [0] whole-cache, [1] per-bank,
    // [2] bank flushes applied at slice entry, [3] mid-slice.
    uint64_t xflush[4];
    // Why translations were rebuilt (see x86_dbt_compile_stats).
    uint64_t cstat[16];
    uint64_t hvf_rebound, pages_overwritten, stale_copies;
    uint64_t peer_marks[2]; // without and with a writable translation to drop
    uint64_t marks_withdrawn, store_waits, store_races;
    UnsettledEntry unsettled[UNSETTLED]; // see peer_store_landed
    unsigned unsettled_n;
    struct { uint32_t line; uint64_t n; } flush_site[16];
    // Page-table writes in a line that maps code: [0] all, [1] the entry
    // itself mapped neither code nor a table, [2] of [0] accessed-bit clears.
    uint64_t ptstat[4];
    uint8_t pt_refine;
    // Interpreter steps: [0] whole flush, [1] targeted, [2] pages invalidated.
    uint64_t step_stat[3];
    bool step_flush_all;
    struct { uint32_t pfn, n; uint8_t role, whole; } xtop[64];
    X86SMP *smp_ptr;
    uint8_t apic_id;
    uint64_t last_tlb_flushes;
#ifdef PT_X86_HVF
    struct X86HVF *hvf;
#endif
    uint64_t bank_clock;
    uint32_t bank_tag_gen;
    CacheBank *cur;
    CacheBank banks[CACHE_BANKS];
    uint8_t bank_hints[BANK_HINTS]; // the bank a key was last found in, by bank_hint
    FastTLB empty_tlb;
    FastL1JC empty_l1;
    FastL2JC empty_l2;
    _Atomic uint64_t external_flush_banks;
    // Pages of code a peer or a device wrote to, with external_flush_banks
    // under the same lock. More than 64 of them: the banks alone count.
    os_unfair_lock ext_lock;
    uint32_t ext_code_n;
    uint32_t ext_code_pfns[64];
    // The entry of a page table that was about to change and what it held, for
    // a single store; EXT_WHOLE_PAGE when more may have changed.
    uint16_t ext_code_off[64];
    uint64_t ext_code_old[64];
    const uint8_t *_Atomic ext_ram;
    uint64_t ext_entries, ext_tables;
    _Atomic uint8_t external_flush;
    _Atomic size_t page_role_cap_a;
    _Atomic uint32_t role_gen_a;
    uint32_t *page_role;
    uint64_t *code_lines;
    uint64_t *code_banks;
    uint64_t *pt_banks;
    uint64_t *code_pt_banks;
    uint32_t *code_lines_gen;
    size_t page_role_cap;
    uint32_t role_gen;
    uint8_t victims[SETS];
    PendingLink links[LINK_SETS][LINK_WAYS];
    BlockData *single_data, *recovery_data, *blocks_data;
    Block single[SINGLE_SLOTS], recovery[4096];
    Block blocks[SETS][WAYS];
};

enum { HVF_TAIL_OWNER=7, HVF_TAIL_START=8, HVF_TAIL_DOOR=9, HVF_TAIL_WORDS=10 };
#include "x86-hvf.h"

static void bank_init(CacheBank *bk)
{
    tlb_init(&bk->read_tlb);
    tlb_init(&bk->write_tlb);
    l1_jc_init(&bk->l1_jc);
    l2_jc_init(&bk->l2_jc);
    memset(bk->fetch_cache,0,sizeof bk->fetch_cache);
    memset(bk->recent,0,sizeof bk->recent);
    bk->fetch_gen=1;
    bk->recent_gen=1;
    bk->valid=bk->jc_has_math=bk->jc_has_simd=false;
}

static inline void fetch_flush(CacheBank *bk)
{
    if (++bk->fetch_gen==0) {
        memset(bk->fetch_cache,0,sizeof bk->fetch_cache);
        bk->fetch_gen=1;
    }
}

static inline void fetch_insert(CacheBank *bk, uint64_t vpn, const uint8_t *page)
{
    unsigned idx=(unsigned)((vpn^(vpn>>8))&FETCH_MASK);
    bk->fetch_cache[idx]=(FetchEntry){.vpn=vpn,.page=page,.gen=bk->fetch_gen};
}

static inline void recent_flush(CacheBank *bk)
{
    if (++bk->recent_gen==0) {
        memset(bk->recent,0,sizeof bk->recent);
        bk->recent_gen=1;
    }
}

static inline void recent_insert(CacheBank *bk, unsigned slot, Block *b)
{
    bk->recent[slot]=(RecentEntry){.b=b,.gen=bk->recent_gen};
}

static inline void bank_clear(CacheBank *bk)
{
    tlb_flush(&bk->read_tlb);
    tlb_flush(&bk->write_tlb);
    l1_jc_flush(&bk->l1_jc);
    l2_jc_flush(&bk->l2_jc);
    fetch_flush(bk);
    recent_flush(bk);
    bk->valid_tag=0;
    bk->user_steps=0;
    bk->valid=bk->jc_has_math=bk->jc_has_simd=false;
}

static __attribute__((noinline)) PT_NO_SIMD void flush_all_write_tlbs(X86DBT *c)
{
    for (unsigned i=0;i<CACHE_BANKS;i++) tlb_flush(&c->banks[i].write_tlb);
}

// Page pfn may be writable in the hypervisor path's shadow tables: end that.
static inline PT_NO_SIMD void hvf_protect_page(X86DBT *c, uint64_t pfn)
{
#ifdef PT_X86_HVF
    if (c->hvf && !hvf_revoke_writable(c->hvf,pfn)) hvf_mark_pt_dirty(c->hvf);
#else
    (void)c; (void)pfn;
#endif
}

static inline void flush_all_code_caches(X86DBT *c)
{
    for (unsigned i=0;i<CACHE_BANKS;i++) {
        recent_flush(&c->banks[i]);
        l1_jc_flush(&c->banks[i].l1_jc);
        l2_jc_flush(&c->banks[i].l2_jc);
        c->banks[i].jc_has_math=c->banks[i].jc_has_simd=false;
    }
    memset(c->links,0,sizeof c->links);
}

static inline void patch_pending_links(X86DBT *c, uint32_t vtag, uint64_t pc, uint32_t target_word)
{
    unsigned set=(unsigned)((pc^(pc>>LINK_SET_BITS))&LINK_MASK);
    PendingLink *row=c->links[set];
    bool any=false;
    for (unsigned k=0;k<LINK_WAYS;k++) {
        if (row[k].valid_tag==vtag && row[k].target_pc==pc) { any=true; break; }
    }
    if (!any) return;
    pthread_jit_write_protect_np(0);
    for (unsigned k=0;k<LINK_WAYS;k++) {
        if (row[k].valid_tag==vtag && row[k].target_pc==pc) {
            uint32_t pw=row[k].patch_word;
            int32_t delta=(int32_t)target_word-(int32_t)pw;
            c->arena[pw]=0x14000000u | ((uint32_t)delta & 0x3ffffffu);
            sys_icache_invalidate(c->arena+pw,4);
            row[k].valid_tag=0;
        }
    }
    pthread_jit_write_protect_np(1);
}

static inline void ensure_role_cap(X86DBT *c, size_t ram_size)
{
    size_t pages=ram_size>>12;
    if (pages<=c->page_role_cap) return;
    uint32_t *next=calloc(pages,sizeof(uint32_t));
    uint64_t *lines=calloc(pages,sizeof(uint64_t));
    uint64_t *cbanks=calloc(pages,sizeof(uint64_t));
    uint64_t *pbanks=calloc(pages,sizeof(uint64_t));
    uint64_t *cpbanks=calloc(pages,sizeof(uint64_t));
    uint32_t *lgen=calloc(pages,sizeof(uint32_t));
    if (!next || !lines || !cbanks || !pbanks || !cpbanks || !lgen) {
        free(next); free(lines); free(cbanks); free(pbanks); free(cpbanks); free(lgen); return;
    }
    if (c->page_role) {
        memcpy(next,c->page_role,c->page_role_cap*sizeof(uint32_t));
        memcpy(lines,c->code_lines,c->page_role_cap*sizeof(uint64_t));
        memcpy(cbanks,c->code_banks,c->page_role_cap*sizeof(uint64_t));
        memcpy(pbanks,c->pt_banks,c->page_role_cap*sizeof(uint64_t));
        memcpy(cpbanks,c->code_pt_banks,c->page_role_cap*sizeof(uint64_t));
        memcpy(lgen,c->code_lines_gen,c->page_role_cap*sizeof(uint32_t));
        free(c->page_role);
        free(c->code_lines);
        free(c->code_banks);
        free(c->pt_banks);
        free(c->code_pt_banks);
        free(c->code_lines_gen);
    }
    c->page_role=next;
    c->code_lines=lines;
    c->code_banks=cbanks;
    c->pt_banks=pbanks;
    c->code_pt_banks=cpbanks;
    c->code_lines_gen=lgen;
    c->page_role_cap=pages;
    atomic_store_explicit(&c->page_role_cap_a,pages,memory_order_release);
}

// True when one of the lines is new: see code_settled.
static inline bool mark_code_lines(X86DBT *c, uint64_t pfn, unsigned off, unsigned len)
{
    if (!len || pfn>=c->page_role_cap) return false;
    if (c->code_lines_gen[pfn]!=c->role_gen) {
        atomic_store_explicit((_Atomic uint64_t *)&c->code_lines[pfn],0,memory_order_relaxed);
        atomic_store_explicit((_Atomic uint64_t *)&c->code_banks[pfn],0,memory_order_relaxed);
        atomic_store_explicit((_Atomic uint64_t *)&c->pt_banks[pfn],0,memory_order_relaxed);
        atomic_store_explicit((_Atomic uint64_t *)&c->code_pt_banks[pfn],0,memory_order_relaxed);
        atomic_store_explicit((_Atomic uint32_t *)&c->code_lines_gen[pfn],c->role_gen,memory_order_release);
    }
    unsigned end=off+len-1;
    if (end>4095) end=4095;
    uint64_t mask=0;
    for (unsigned b=off>>6;b<=end>>6;b++) mask|=UINT64_C(1)<<b;
    bool fresh=(mask&~c->code_lines[pfn])!=0;
    atomic_store_explicit((_Atomic uint64_t *)&c->code_lines[pfn],c->code_lines[pfn]|mask,memory_order_release);
    unsigned bi=(unsigned)(c->cur-c->banks);
    if (bi<CACHE_BANKS)
        atomic_store_explicit((_Atomic uint64_t *)&c->code_banks[pfn],
                              c->code_banks[pfn]|(UINT64_C(1)<<bi),memory_order_release);
    return fresh;
}

static inline PT_NO_SIMD void mark_pt_bank(X86DBT *c, uint64_t pfn, bool for_code)
{
    if (pfn>=c->page_role_cap) return;
    if (c->code_lines_gen[pfn]!=c->role_gen) {
        c->code_lines[pfn]=0;
        atomic_store_explicit((_Atomic uint64_t *)&c->code_banks[pfn],0,memory_order_relaxed);
        atomic_store_explicit((_Atomic uint64_t *)&c->pt_banks[pfn],0,memory_order_relaxed);
        atomic_store_explicit((_Atomic uint64_t *)&c->code_pt_banks[pfn],0,memory_order_relaxed);
        atomic_store_explicit((_Atomic uint32_t *)&c->code_lines_gen[pfn],c->role_gen,memory_order_release);
    }
    unsigned bi=(unsigned)(c->cur-c->banks);
    if (bi<CACHE_BANKS) {
        uint64_t bit=UINT64_C(1)<<bi;
        atomic_store_explicit((_Atomic uint64_t *)&c->pt_banks[pfn],c->pt_banks[pfn]|bit,memory_order_relaxed);
        if (for_code) atomic_store_explicit((_Atomic uint64_t *)&c->code_pt_banks[pfn],c->code_pt_banks[pfn]|bit,memory_order_relaxed);
    }
}

static inline uint64_t get_code_banks(const X86DBT *c, uint64_t pfn)
{
    if (pfn>=c->page_role_cap || c->code_lines_gen[pfn]!=c->role_gen) return 0;
    return c->code_banks[pfn];
}

static inline uint64_t get_pt_banks(const X86DBT *c, uint64_t pfn)
{
    if (pfn>=c->page_role_cap || c->code_lines_gen[pfn]!=c->role_gen) return 0;
    return c->pt_banks[pfn];
}

static inline uint64_t get_code_pt_banks(const X86DBT *c, uint64_t pfn)
{
    if (pfn>=c->page_role_cap || c->code_lines_gen[pfn]!=c->role_gen) return 0;
    return c->code_pt_banks[pfn];
}

static inline __attribute__((unused)) uint64_t get_code_lines(const X86DBT *c, uint64_t pfn)
{
    if (pfn>=c->page_role_cap || c->code_lines_gen[pfn]!=c->role_gen) return 0;
    return c->code_lines[pfn];
}

static inline PT_NO_SIMD uint8_t get_role(const X86DBT *c, uint64_t pfn)
{
    if (pfn>=c->page_role_cap) return 0;
    uint32_t v=c->page_role[pfn];
    return (v>>4)==c->role_gen ? (uint8_t)(v&15u) : 0;
}

static bool is_sensitive_pfn(const X86DBT *c, uint64_t pfn)
{
    return c->coherent && (get_role(c,pfn)&(ROLE_CODE|ROLE_PT))!=0;
}

static inline PT_NO_SIMD uint8_t mark_role(X86DBT *c, uint64_t pfn, uint8_t bit)
{
    if (pfn>=c->page_role_cap) return 0;
    uint32_t v=c->page_role[pfn];
    uint8_t old=(v>>4)==c->role_gen ? (uint8_t)(v&15u) : 0;
    if ((v>>4)!=c->role_gen || !(old&bit)) {
        uint32_t nv=(c->role_gen<<4)|(uint32_t)(old|bit);
        atomic_store_explicit((_Atomic uint32_t *)&c->page_role[pfn],nv,memory_order_release);
    }
    return old;
}

static inline PT_NO_SIMD void clear_role_bit(X86DBT *c, uint64_t pfn, uint8_t bit)
{
    if (pfn>=c->page_role_cap) return;
    uint32_t v=c->page_role[pfn];
    if ((v>>4)==c->role_gen && (v&bit)) {
        uint32_t nv=v&~(uint32_t)bit;
        atomic_store_explicit((_Atomic uint32_t *)&c->page_role[pfn],nv,memory_order_release);
    }
}

static inline PT_NO_SIMD void clear_writable(X86DBT *c, uint64_t pfn)
{
    clear_role_bit(c,pfn,ROLE_WRITABLE);
}

static inline void clear_roles(X86DBT *c)
{
    c->pt_write_exits=0;
    if (++c->role_gen>=0x10000000u) {
        if (c->page_role) memset(c->page_role,0,c->page_role_cap*sizeof(uint32_t));
        c->role_gen=1;
    }
    atomic_store_explicit(&c->role_gen_a,c->role_gen,memory_order_relaxed);
}

// This vCPU has dropped all that it made from a page (its role is gone too).
// Withdraw its marks in the shared table, or peers would be refused every
// store to the page, however it is used next, for nobody's benefit. A mark
// that shadow tables depend on stays (see pt_mark).
static void withdraw_marks(X86DBT *c, uint64_t pfn)
{
    X86SMP *smp=c->smp_ptr;
    if (!smp || pfn>=smp->code_pages_cap || (get_role(c,pfn)&(ROLE_CODE|ROLE_PT))) return;
    uint8_t bits=(uint8_t)(0x11u<<c->apic_id);
#ifdef PT_X86_HVF
    const X86HVF *h=c->hvf;
    if (h && h->pt_mark && pfn<h->pt_mark_cap && __atomic_load_n(&h->pt_mark[pfn],__ATOMIC_SEQ_CST))
        bits=(uint8_t)(1u<<c->apic_id);
#endif
    if (!(__atomic_load_n(&smp->code_pages[pfn],__ATOMIC_RELAXED)&bits)) return;
    __atomic_fetch_and(&smp->code_pages[pfn],(uint8_t)~bits,__ATOMIC_SEQ_CST);
    c->marks_withdrawn++;
}

// The same after a flush, which leaves no page with a role.
static void withdraw_all_marks(X86DBT *c)
{
    X86SMP *smp=c->smp_ptr;
    if (!smp || smp->ncpu<2 || !smp->code_pages) return;
    const uint64_t mine=UINT64_C(0x0101010101010101)*(uint8_t)(0x11u<<c->apic_id);
    size_t n=smp->code_pages_cap;
    for (size_t i=0;i<n;i+=8) {
        uint64_t w=0;
        size_t len=n-i<8 ? n-i : 8;
        memcpy(&w,smp->code_pages+i,len);
        if (!(w&mine)) continue;
        for (size_t j=0;j<len;j++) withdraw_marks(c,i+j);
    }
}

// Let this vCPU store to a page without announcing it. False when a peer has
// marked the page by now: either it sees the role and waits for this slice to
// end (peers_storing), or this vCPU sees its mark.
static PT_NO_SIMD bool grant_write(X86DBT *c, uint64_t pfn)
{
    mark_role(c,pfn,ROLE_WRITABLE);
    const X86SMP *smp=c->smp_ptr;
    if (!smp || pfn>=smp->code_pages_cap) return true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint8_t m=__atomic_load_n(&smp->code_pages[pfn],__ATOMIC_SEQ_CST);
    return !(((m|(m>>4))&0x0fu)&~(1u<<c->apic_id));
}

static inline PT_NO_SIMD bool mark_pt_path(X86DBT *c, const X86Path *path)
{
    bool conflict=false;
    for (unsigned j=0;j<path->count;j++) {
        uint64_t pfn=path->slots[j]>>12;
        mark_pt_bank(c,pfn,false);
        if (mark_role(c,pfn,ROLE_PT)&ROLE_WRITABLE) { conflict=true; hvf_protect_page(c,pfn); }
    }
    if (conflict) {
        flush_all_write_tlbs(c);
        for (unsigned j=0;j<path->count;j++) clear_writable(c,path->slots[j]>>12);
    }
    return conflict;
}

// A peer now runs code from some pages or walks page tables in them. True
// when this vCPU may still store to one without announcing it: the caller
// drops every writable translation of its own. The hypervisor path's are
// dropped here, page by page when the pages are known.
static bool peer_marked_writable(X86DBT *c, X86SMP *smp)
{
    X86SMPVCPU *v=&smp->vcpu[c->apic_id];
    if (!__atomic_load_n(&v->write_tlb_flush_req,__ATOMIC_SEQ_CST)) return false;
    bool all=__atomic_exchange_n(&v->write_tlb_flush_req,0u,__ATOMIC_SEQ_CST)!=1u, writable=false;
    for (unsigned k=0;k<16;k++) {
        uint32_t e=__atomic_exchange_n(&v->marked_pfns[k],0u,__ATOMIC_SEQ_CST);
        if (!e) continue;
        if (e-1u>=c->page_role_cap) all=true;
        else if (get_role(c,e-1u)&ROLE_WRITABLE) { writable=true; hvf_protect_page(c,e-1u); clear_writable(c,e-1u); }
    }
    writable|=all;
#ifdef PT_X86_HVF
    if (all) hvf_mark_pt_dirty(c->hvf);
#endif
    c->peer_marks[writable]++;
    return writable;
}

static void flush_all_banks_smp(X86DBT *c, uint64_t tlb_flushes)
{
    if (!c) return;
    c->last_tlb_flushes=tlb_flushes;
    // CR3/INVLPG flushes data/fetch TLBs across all banks while preserving
    // compiled BF_DIRECT blocks & jump caches; cross-vCPU code or code-PT
    // mutations trigger a full flush_slice_caches() via code_flush_req.
    for (unsigned i=0;i<CACHE_BANKS;i++) {
        CacheBank *bk=&c->banks[i];
        if (!bk->valid) continue;
        tlb_flush(&bk->read_tlb);
        tlb_flush(&bk->write_tlb);
        fetch_flush(bk);
    }
}

// Whether a peer can still store to a page that this vCPU has just marked
// without saying so again: in the slice it is in, it has the page writable or
// is about to do a store it announced. Marks and lines are set before this.
static bool peers_storing(const X86DBT *c, uint64_t pfn)
{
    const X86SMP *smp=c->smp_ptr;
    if (!smp) return false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (unsigned i=0;i<smp->ncpu;i++) {
        const X86SMPVCPU *v=&smp->vcpu[i];
        if (i==c->apic_id || !(__atomic_load_n(&v->slice_seq,__ATOMIC_SEQ_CST)&1u)) continue;
        if (__atomic_load_n(&v->storing_pfn,__ATOMIC_ACQUIRE)==(uint32_t)pfn+1u) return true;
        const X86DBT *o=(const X86DBT *)__atomic_load_n(&v->dbt,__ATOMIC_ACQUIRE);
        if (!o || pfn>=atomic_load_explicit(&o->page_role_cap_a,memory_order_acquire)) continue;
        uint32_t r=atomic_load_explicit((const _Atomic uint32_t *)&o->page_role[pfn],memory_order_acquire);
        if ((r&ROLE_WRITABLE) && (r>>4)==atomic_load_explicit(&o->role_gen_a,memory_order_relaxed)) return true;
    }
    return false;
}

// Afterwards every store to the page has either landed or will be announced.
static void settle_stores(X86DBT *c, uint64_t pfn)
{
    if (!peers_storing(c,pfn)) return;
    c->store_waits++;
    x86_smp_quiesce(c->smp_ptr,c->apic_id);
    // Peers saw this vCPU leave its slice. Make that true for its own
    // writable translations as well.
    if (peer_marked_writable(c,c->smp_ptr)) flush_all_write_tlbs(c);
}

static bool page_overwritten(X86DBT *c, uint64_t pfn);
static inline void flush_slice_caches_at(X86DBT *c, unsigned line);
#define flush_slice_caches(c) flush_slice_caches_at(c,__LINE__)

// Code was read from a page, and then its lines were marked. A store from a
// peer in between was not announced for them. True when the bytes are still
// those; if not, all that came from the page is dropped.
static bool code_settled(X86DBT *c, const uint8_t *ram, const uint8_t *at, const uint8_t *was, unsigned n)
{
    if (!c->smp_ptr) return true;
    uint64_t pfn=(uint64_t)(at-ram)>>12;
    settle_stores(c,pfn);
    if (!memcmp(at,was,n)) return true;
    c->store_races++;
    if (!page_overwritten(c,pfn)) flush_slice_caches(c);
    return false;
}

// True when the table entry the page was found by has to be read again.
static inline bool mark_code_and_path(X86DBT *c, uint64_t code_pfn, const X86Path *path)
{
    bool again=false;
    if (c->smp_ptr) {
        x86_smp_mark_code_page(c->smp_ptr,c->apic_id,code_pfn);
        if (path->count)
            again=x86_smp_mark_code_pt_page(c->smp_ptr,c->apic_id,path->slots[path->count-1]>>12);
    }
    if (code_pfn<c->page_role_cap) {
        if (c->code_lines_gen[code_pfn]!=c->role_gen) {
            c->code_lines[code_pfn]=0;
            atomic_store_explicit((_Atomic uint64_t *)&c->code_banks[code_pfn],0,memory_order_relaxed);
            atomic_store_explicit((_Atomic uint64_t *)&c->pt_banks[code_pfn],0,memory_order_relaxed);
            atomic_store_explicit((_Atomic uint64_t *)&c->code_pt_banks[code_pfn],0,memory_order_relaxed);
            atomic_store_explicit((_Atomic uint32_t *)&c->code_lines_gen[code_pfn],c->role_gen,memory_order_release);
        }
        unsigned bi=(unsigned)(c->cur-c->banks);
        if (bi<CACHE_BANKS)
            atomic_store_explicit((_Atomic uint64_t *)&c->code_banks[code_pfn],
                                  c->code_banks[code_pfn]|(UINT64_C(1)<<bi),memory_order_release);
    }
    uint8_t old_code=mark_role(c,code_pfn,ROLE_CODE);
    bool conflict=(old_code&ROLE_WRITABLE)!=0;
    if (conflict) { mark_role(c,code_pfn,ROLE_MIXED); hvf_protect_page(c,code_pfn); }
    for (unsigned j=0;j<path->count;j++) {
        uint64_t pfn=path->slots[j]>>12;
        mark_pt_bank(c,pfn,true);
        if (pfn<c->page_role_cap) {
            uint64_t line=UINT64_C(1)<<((path->slots[j]&4095)>>6);
            if (j+1u==path->count && !(c->code_lines[pfn]&line)) again=true;
            atomic_store_explicit((_Atomic uint64_t *)&c->code_lines[pfn],c->code_lines[pfn]|line,memory_order_release);
        }
        if (mark_role(c,pfn,ROLE_PT)&ROLE_WRITABLE) { conflict=true; hvf_protect_page(c,pfn); }
    }
    if (conflict) {
        flush_all_write_tlbs(c);
        clear_writable(c,code_pfn);
        for (unsigned j=0;j<path->count;j++) clear_writable(c,path->slots[j]>>12);
    }
    if (!again || !c->smp_ptr) return false;
    settle_stores(c,path->slots[path->count-1]>>12);
    return true;
}

static bool va_range_sensitive(X86DBT *c, X86Memory *mem, const X86System *s,
                               uint64_t va, unsigned len, bool use_tlb)
{
    if (!c->coherent) return false;
    if (!(s->cr0&0x80000000)) return true;
    bool user=(s->segment[1]&3)==3;
    uint64_t mask=s->code64 ? UINT64_MAX : UINT32_MAX;
    uint64_t p0=(va&mask)&~UINT64_C(4095);
    uint64_t p1=((va+len-1)&mask)&~UINT64_C(4095);
    CacheBank *bk=c->cur;
    for (uint64_t p=p0;;p=(p+4096)&mask) {
        if (!use_tlb || bk->write_tlb.entries[(p>>12)&TLB_MASK].tag!=p) {
            X86Walk w=x86_walk(mem,p,X86_WRITE,user);
            if (w.status!=X86_MAPPED || is_sensitive_pfn(c,w.physical>>12)) return true;
        }
        if (p==p1) break;
    }
    return false;
}

// Why a program's hypervisor translations were discarded, by cause: [0] a
// peer's write, [1] and [3] external flush requests, [2] eviction of a bank
// that tracked them, [4] a write to translated code, [5] a page-table write
// that maps code, [6] evictions that discarded nothing. Diagnostics only.
uint64_t x86_dbt_dirty_sites[8];

static bool slice_x87_op(X86System *s, X86Memory *mem, uint64_t va, uint32_t op, X86Step *failure)
{
    if (!x86_block_x87(s,mem,va,op,failure)) return false;
    unsigned hi=op>>8, field=(op>>3)&7;
    if ((hi==0xd9 || hi==0xdd) && (op&0xc0)!=0xc0 && field>=6) {
        Slice *slice=(Slice *)((uint8_t *)failure-offsetof(Slice,failure));
        unsigned len=(field==7) ? 2 : (hi==0xd9 ? 28 : 108);
        if (va_range_sensitive(slice->dbt,mem,s,va,len,true)) {
            flush_slice_caches(slice->dbt);
            slice->written=NULL;
            slice->written_sensitive=true;
        }
    }
    return true;
}

static bool slice_fx(X86System *s, X86Memory *mem, uint64_t va, unsigned kind, X86Step *failure)
{
    if (!x86_block_fx(s,mem,va,kind,failure)) return false;
    if (kind==0 || kind==3) {
        Slice *slice=(Slice *)((uint8_t *)failure-offsetof(Slice,failure));
        if (va_range_sensitive(slice->dbt,mem,s,va,kind==0 ? 512 : 4,true)) {
            flush_slice_caches(slice->dbt);
            slice->written=NULL;
            slice->written_sensitive=true;
        }
    }
    return true;
}

static bool slice_sw_trap(X86System *s, X86Memory *mem, unsigned vector, uint64_t next, Slice *slice)
{
    if (!x86_block_trap(s,mem,vector,next,NULL,true)) return false;
    if (va_range_sensitive(slice->dbt,mem,s,s->frame.gpr[4],48,false)) {
        flush_slice_caches(slice->dbt);
        slice->written=NULL;
        slice->written_sensitive=true;
    }
    return true;
}

static PT_NO_SIMD uint8_t *slice_ram_miss(Slice *slice, X86System *s, uint64_t va, unsigned w, unsigned flags)
{
    bool store=(flags&1u)!=0;
    bool is_last=(flags&2u)!=0;
    bool aligned=(flags&4u)!=0;
    if (aligned && (va&15)) return NULL;
    X86Memory *mem=slice->mem;
    if (!(s->cr0&0x80000000)) {
        if (va<mem->size && w<=mem->size-va) {
            uint8_t *p=mem->ram+va;
            slice->tlb_tag=UINT64_C(1)<<48;
            slice->tlb_host=p;
            return p;
        }
        slice->missed_va=va;
        return NULL;
    }
    if (!w || w>16 || (va&4095)>4096-w) {
#ifdef PT_XNU_PROFILE
        x86_retry=RETRY_SPLIT;
#endif
        slice->missed_va=va;
        return NULL;
    }
    X86Path path;
    X86Walk walk=x86_walk_ready(mem,va,store ? X86_WRITE : X86_READ,(s->segment[1]&3)==3,&path);
    if (walk.status!=X86_MAPPED) {
        slice->missed_va=va;
        slice->device_fallback=(walk.status==X86_FALLBACK);
        return NULL;
    }
    X86DBT *c=slice->dbt;
    CacheBank *bk=c->cur;
    if (mark_pt_path(c,&path)) slice->stack_tlb_tag=UINT64_C(1)<<48;
    uint64_t pfn=walk.physical>>12;
    uint64_t va_page=va&~UINT64_C(4095);
    uint8_t *host_page=mem->ram+(pfn<<12);
    uint8_t *ptr=mem->ram+walk.physical;
    if (!store) {
        tlb_insert(&bk->read_tlb,va_page,host_page);
        if (flags&16u) {
            // Stack-slot read: populate write_tlb & x5 only if already writable, dirty, and non-sensitive.
            if (walk.writable && walk.dirty && !s->monitor_armed &&
                !(get_role(c,pfn)&(ROLE_CODE|ROLE_PT)) && grant_write(c,pfn)) {
                tlb_insert(&bk->write_tlb,va_page,host_page);
                slice->tlb_tag=va_page;
            } else {
                slice->tlb_tag=UINT64_C(1)<<48;
            }
            slice->tlb_host=host_page;
            return ptr;
        }
        slice->tlb_tag=va_page;
        slice->tlb_host=host_page;
        return ptr;
    }
    if (s->smp) {
        x86_smp_snoop(s->smp,walk.physical,w);
        __atomic_store_n(&s->smp->vcpu[s->apic_id].storing_pfn,(uint32_t)pfn+1u,__ATOMIC_SEQ_CST);
        x86_smp_announce(s->smp,s->apic_id,walk.physical,w,true);
    } else if (s->monitor_armed && walk.physical<s->monitored_line+64 &&
        walk.physical+w>s->monitored_line) s->monitor_armed=false;
    uint8_t role=get_role(c,pfn)&(ROLE_CODE|ROLE_PT);
    if (!role) {
        if (s->smp) {
            uint8_t cmask=pfn<s->smp->code_pages_cap ? __atomic_load_n(&s->smp->code_pages[pfn],__ATOMIC_ACQUIRE) : 0;
            bool peer_code=(((cmask | (cmask>>4)) & 0x0fu) & ~(1u<<s->apic_id))!=0;
            bool any_mon=false;
            for (unsigned vi=0;vi<s->smp->ncpu;vi++) {
                if (__atomic_load_n(&s->smp->vcpu[vi].monitor_armed,__ATOMIC_RELAXED) &&
                    pfn==(__atomic_load_n(&s->smp->vcpu[vi].monitored_line,__ATOMIC_RELAXED)>>12)) {
                    any_mon=true; break;
                }
            }
            if (peer_code || any_mon) {
                slice->tlb_tag=UINT64_C(1)<<48;
                slice->tlb_host=ptr;
                return ptr;
            }
        }
        if (s->monitor_armed) {
            slice->tlb_tag=UINT64_C(1)<<48;
            slice->tlb_host=ptr;
            return ptr;
        }
        if (!grant_write(c,pfn)) {
            // Marked since the announcement, which its owner did not get.
            x86_smp_announce(s->smp,s->apic_id,walk.physical,w,true);
            slice->tlb_tag=UINT64_C(1)<<48;
            slice->tlb_host=ptr;
            return ptr;
        }
        tlb_insert(&bk->write_tlb,va_page,host_page);
        tlb_insert(&bk->read_tlb,va_page,host_page);
        slice->tlb_tag=va_page;
        slice->tlb_host=host_page;
        return ptr;
    }
    if (!slice->sens_active) {
        slice->sensitive_retry=true;
        return NULL;
    }
    (void)is_last;
    slice->tlb_tag=UINT64_C(1)<<48;
    slice->tlb_host=ptr;
    slice->written=ptr;
    slice->written_sensitive=true;
    slice->sens_pfn=pfn;
    slice->sens_role=role;
    slice->sens_len=(uint8_t)w;
    slice->sens_off=(uint16_t)(walk.physical&4095);
    for (unsigned k=0;k<w;k++) slice->sens_old_bytes[k]=ptr[k];
    if (role&ROLE_PT) {
        uint8_t *pte_ptr=mem->ram+(walk.physical&~UINT64_C(7));
        slice->sens_pte_ptr=pte_ptr;
        uint64_t old_pte=0;
        for (unsigned k=0;k<8;k++) old_pte|=(uint64_t)pte_ptr[k]<<(k*8);
        slice->sens_old_pte=old_pte;
    }
    return ptr;
}

// Call the C helper in x16 with the host's own floating-point rules: while the
// guest flushes subnormals, slice->fpcr holds the mode to come back to.
static void emit_c_call(Emit *e)
{
    transfer(e,false,17,20,offsetof(Slice,fpcr),4);
    word(e,0x34000051u); // cbz w17,+8
    word(e,0xd51b441fu); // msr fpcr,xzr
    word(e,0xd63f0200u); // blr x16
    transfer(e,false,17,20,offsetof(Slice,fpcr),4);
    word(e,0x34000051u); // cbz w17,+8
    word(e,0xd51b4411u); // msr fpcr,x17
}

static void init_trampoline(X86DBT *c)
{
    Emit e={0};
    // TRAMP_ENTER: void enter(X86System *s, Slice *slice, void *entry, int64_t budget)
    c->tramp[TRAMP_ENTER]=e.len;
    word(&e,0xa9ba7bfd); // stp fp,lr,[sp,#-96]!
    word(&e,0x910003fd); // mov fp,sp
    word(&e,0xa90153f3); // stp x19,x20,[sp,#16]
    word(&e,0xa9025bf5); // stp x21,x22,[sp,#32]
    word(&e,0xa90363f7); // stp x23,x24,[sp,#48]
    word(&e,0xa9046bf9); // stp x25,x26,[sp,#64]
    word(&e,0xa90573fb); // stp x27,x28,[sp,#80]
    mov(&e,19,0);
    mov(&e,20,1);
    mov(&e,16,2);
    mov(&e,12,3);
    word(&e,0xa9403a8d); // ldp x13,x14,[x20,#0] (read_tlb, write_tlb)
    word(&e,0xf9400a8f); // ldr x15,[x20,#16] (jump_cache)
    word(&e,0xa9405a75); // ldp x21,x22,[x19,#0] (RAX, RCX)
    word(&e,0xa9416277); // ldp x23,x24,[x19,#16] (RDX, RBX)
    word(&e,0xa9426a79); // ldp x25,x26,[x19,#32] (RSP, RBP)
    word(&e,0xa943727b); // ldp x27,x28,[x19,#48] (RSI, RDI)
    word(&e,0x91000269 | (offsetof(X86System,xmm)<<10)); // add x9,x19,#xmm
    emit_xmm_sync(&e,false,9); // load XMM0..XMM15 into v16..v31
    word(&e,0xd2e00025); // movz x5,#1,lsl #48 (invalidate persistent stack TLB cache)
    word(&e,0xd61f0200); // br x16

    // TRAMP_DISPATCH: L1 jump-cache miss with next PC in x2.
    // Pure ARM64 2-way L2 jump-cache lookup (32K slots) + L1 refill (zero C exit!).
    c->tramp[TRAMP_DISPATCH]=e.len;
    _Static_assert(L2_JC_SET_BITS==14 && sizeof(JumpSet)==32,"L2 jump dispatch layout");
    transfer(&e,false,16,20,offsetof(Slice,l2_jc),8); // ldr x16,[x20,#112]
    word(&e,0xca423849); // eor x9,x2,x2,lsr #14
    word(&e,0x92403529); // and x9,x9,#16383
    word(&e,0x8b091609); // add x9,x16,x9,lsl #5
    word(&e,0xa9402d2a); // ldp x10,x11,[x9] (L2 way 0)
    word(&e,0xeb02015f); // cmp x10,x2
    word(&e,0x54000080); // b.eq +16 (l2_hit)
    word(&e,0xa9412d2a); // ldp x10,x11,[x9,#16] (L2 way 1)
    word(&e,0xeb02015f); // cmp x10,x2
    word(&e,0x540000c1); // b.ne +24 (l2_miss)
    // l2_hit: refill L1 slot in x15 and jump directly to x11!
    word(&e,0xca423449); // eor x9,x2,x2,lsr #13
    word(&e,0x92403129); // and x9,x9,#8191
    word(&e,0x8b0911e9); // add x9,x15,x9,lsl #4
    word(&e,0xa9002d22); // stp x2,x11,[x9]
    word(&e,0xd61f0160); // br x11
    // l2_miss: exit to C run_blocks().
    transfer(&e,true,2,19,RIP,8);
    word(&e,0xd2800000); // movz x0,#0 (exit_reason=0)
    // Fall through into TRAMP_EXIT.

    // TRAMP_EXIT: exit to C with exit_reason in x0, RIP already stored.
    c->tramp[TRAMP_EXIT]=e.len;
    word(&e,0xa9005a75); // stp x21,x22,[x19,#0]
    word(&e,0xa9016277); // stp x23,x24,[x19,#16]
    word(&e,0xa9026a79); // stp x25,x26,[x19,#32]
    word(&e,0xa903727b); // stp x27,x28,[x19,#48]
    word(&e,0x91000269 | (offsetof(X86System,xmm)<<10)); // add x9,x19,#xmm
    emit_xmm_sync(&e,true,9); // store v16..v31 into XMM0..XMM15
    transfer(&e,true,12,20,offsetof(Slice,remaining),8);
    transfer(&e,true,0,20,offsetof(Slice,exit_reason),4);
    word(&e,0xa94573fb); // ldp x27,x28,[sp,#80]
    word(&e,0xa9446bf9); // ldp x25,x26,[sp,#64]
    word(&e,0xa94363f7); // ldp x23,x24,[sp,#48]
    word(&e,0xa9425bf5); // ldp x21,x22,[sp,#32]
    word(&e,0xa94153f3); // ldp x19,x20,[sp,#16]
    word(&e,0xa8c67bfd); // ldp fp,lr,[sp],#96
    word(&e,0xd65f03c0); // ret

    // TRAMP_FLAGS: pure ARM64 lazy flag materialization (zero C call, zero stack spill!).
    // Preserves x0..x8, x12..x15, x16, x19..x28, sp, lr. Clobbers x9..x11, x17, NZCV.
    c->tramp[TRAMP_FLAGS]=e.len;
    transfer(&e,false,17,20,offsetof(Slice,fl_op),8); // ldr x17,[x20,#104]
    transfer(&e,true,31,20,offsetof(Slice,fl_op),8);  // str xzr,[x20,#104]
    transfer(&e,false,9,19,offsetof(X86System,frame.rflags),8);
    // Ultra-fast straight-line 32-bit SUB/CMP (w17==14): 0 taken branches, 0 fl_res load!
    word(&e,0x71003a3f);                              // cmp w17,#14
    unsigned br_not_sub32=e.len;
    word(&e,0x54000001);                              // b.ne not_sub32
    word(&e,0xa9452e8a);                              // ldp x10,x11,[x20,#80] (fl_a, fl_b)
    word(&e,0xd2800011 | ((CF|PF|AF|ZF|SF|OF)<<5));   // movz x17,#0x8d5
    word(&e,0x8a310129);                              // bic x9,x9,x17
    word(&e,0x6b0b0151);                              // subs w17,w10,w11
    word(&e,0x4a0b014a);                              // eor w10,w10,w11
    word(&e,0x4a11014a);                              // eor w10,w10,w17
    word(&e,0x121c014a);                              // and w10,w10,#0x10
    word(&e,0xaa0a0129);                              // orr x9,x9,x10 (AF)
    word(&e,0x1a9f27ea);                              // cset w10,cc (CF)
    word(&e,0xaa0a0129);                              // orr x9,x9,x10
    word(&e,0x1a9f17ea);                              // cset w10,eq (ZF)
    word(&e,0xaa0a1929);                              // orr x9,x9,x10,lsl #6
    word(&e,0x1a9f57eb);                              // cset w11,mi (SF)
    word(&e,0xaa0b1d29);                              // orr x9,x9,x11,lsl #7
    word(&e,0x1a9f77ea);                              // cset w10,vs (OF)
    word(&e,0xaa0a2d29);                              // orr x9,x9,x10,lsl #11
    word(&e,0x4a51122b);                              // eor w11,w17,w17,lsr #4 (PF)
    word(&e,0x12000d6b);                              // and w11,w11,#15
    word(&e,0x5292cd2a);                              // movz w10,#0x9669
    word(&e,0x1acb254a);                              // lsrv w10,w10,w11
    word(&e,0xb37e0149);                              // bfi x9,x10,#2,#1
    transfer(&e,true,9,19,offsetof(X86System,frame.rflags),8);
    word(&e,0xd65f03c0);                              // ret
    // Ultra-fast straight-line 32-bit ADD (w17==10): 0 fl_res load!
    e.words[br_not_sub32]|=(e.len-br_not_sub32)<<5;
    word(&e,0x71002a3f);                              // cmp w17,#10
    unsigned br_not_add32=e.len;
    word(&e,0x54000001);                              // b.ne not_add32
    word(&e,0xa9452e8a);                              // ldp x10,x11,[x20,#80]
    word(&e,0xd2800011 | ((CF|PF|AF|ZF|SF|OF)<<5));   // movz x17,#0x8d5
    word(&e,0x8a310129);                              // bic x9,x9,x17
    word(&e,0x2b0b0151);                              // adds w17,w10,w11
    word(&e,0x4a0b014a);                              // eor w10,w10,w11
    word(&e,0x4a11014a);                              // eor w10,w10,w17
    word(&e,0x121c014a);                              // and w10,w10,#0x10
    word(&e,0xaa0a0129);                              // orr x9,x9,x10 (AF)
    word(&e,0x1a9f37ea);                              // cset w10,cs (CF)
    word(&e,0xaa0a0129);                              // orr x9,x9,x10
    word(&e,0x1a9f17ea);                              // cset w10,eq (ZF)
    word(&e,0xaa0a1929);                              // orr x9,x9,x10,lsl #6
    word(&e,0x1a9f57eb);                              // cset w11,mi (SF)
    word(&e,0xaa0b1d29);                              // orr x9,x9,x11,lsl #7
    word(&e,0x1a9f77ea);                              // cset w10,vs (OF)
    word(&e,0xaa0a2d29);                              // orr x9,x9,x10,lsl #11
    word(&e,0x4a51122b);                              // eor w11,w17,w17,lsr #4 (PF)
    word(&e,0x12000d6b);                              // and w11,w11,#15
    word(&e,0x5292cd2a);                              // movz w10,#0x9669
    word(&e,0x1acb254a);                              // lsrv w10,w10,w11
    word(&e,0xb37e0149);                              // bfi x9,x10,#2,#1
    transfer(&e,true,9,19,offsetof(X86System,frame.rflags),8);
    word(&e,0xd65f03c0);                              // ret
    // Ultra-fast straight-line 32-bit LOGIC (w17==6): 1 load, 15 insns!
    e.words[br_not_add32]|=(e.len-br_not_add32)<<5;
    word(&e,0x71001a3f);                              // cmp w17,#6
    unsigned br_not_log32=e.len;
    word(&e,0x54000001);                              // b.ne generic_flags
    transfer(&e,false,17,20,offsetof(Slice,fl_res),4); // ldr w17,[x20,#96]
    word(&e,0xd280000a | ((CF|PF|AF|ZF|SF|OF)<<5));   // movz x10,#0x8d5
    word(&e,0x8a2a0129);                              // bic x9,x9,x10
    word(&e,0x7100023f);                              // cmp w17,#0
    word(&e,0x1a9f17ea);                              // cset w10,eq (ZF)
    word(&e,0xaa0a1929);                              // orr x9,x9,x10,lsl #6
    word(&e,0x1a9f57eb);                              // cset w11,mi (SF)
    word(&e,0xaa0b1d29);                              // orr x9,x9,x11,lsl #7
    word(&e,0x4a51122b);                              // eor w11,w17,w17,lsr #4 (PF)
    word(&e,0x12000d6b);                              // and w11,w11,#15
    word(&e,0x5292cd2a);                              // movz w10,#0x9669
    word(&e,0x1acb254a);                              // lsrv w10,w10,w11
    word(&e,0xb37e0149);                              // bfi x9,x10,#2,#1
    transfer(&e,true,9,19,offsetof(X86System,frame.rflags),8);
    word(&e,0xd65f03c0);                              // ret
    // Generic path (INC/DEC, 8/16/64-bit, shifts):
    e.words[br_not_log32]|=(e.len-br_not_log32)<<5;
    word(&e,0xd280000a | ((CF|PF|AF|ZF|SF|OF)<<5));   // movz x10,#0x8d5
    word(&e,0x721c023f);                              // tst w17,#16 (INC/DEC preserve CF)
    word(&e,0x54000060);                              // b.eq +12
    word(&e,0xd280000a | ((PF|AF|ZF|SF|OF)<<5));      // movz x10,#0x8d4
    word(&e,0xb2410129);                              // orr x9,x9,#(1<<63) (keep_cf marker)
    word(&e,0x8a2a0129);                              // bic x9,x9,x10
    transfer(&e,false,10,20,offsetof(Slice,fl_res),8);
    word(&e,0x4a4a114b);                              // eor w11,w10,w10,lsr #4
    word(&e,0x12000d6b);                              // and w11,w11,#15
    word(&e,0x5292cd2a);                              // movz w10,#0x9669
    word(&e,0x1acb254a);                              // lsrv w10,w10,w11
    word(&e,0xb37e0149);                              // bfi x9,x10,#2,#1 (PF)
    word(&e,0x1200062a);                              // and w10,w17,#3
    unsigned br_shift=e.len;
    word(&e,0x37280011);                              // tbnz w17,#5,shift_path (cls==8)
    word(&e,0x7100095f);                              // cmp w10,#2 (32-bit fast path!)
    unsigned br_slow_w=e.len;
    word(&e,0x54000001);                              // b.ne slow_width
    word(&e,0x7100223f);                              // cmp w17,#8
    unsigned br_arith32=e.len;
    word(&e,0x54000002);                              // b.hs arith32
    // Logic32 (cls==1, w==4): ZF, SF directly from 32-bit fl_res.
    transfer(&e,false,10,20,offsetof(Slice,fl_res),4);
    word(&e,0x7100015f);                              // cmp w10,#0
    word(&e,0x1a9f17ea);                              // cset w10,eq (ZF)
    word(&e,0xaa0a1929);                              // orr x9,x9,x10,lsl #6
    word(&e,0x1a9f57eb);                              // cset w11,mi (SF)
    word(&e,0xaa0b1d29);                              // orr x9,x9,x11,lsl #7
    transfer(&e,true,9,19,offsetof(X86System,frame.rflags),8);
    word(&e,0xd65f03c0);                              // ret
    // Arith32 (cls==2/3/4/5, w==4): zero shifts, zero fl_a/b/res reloads!
    e.words[br_arith32]|=(e.len-br_arith32)<<5;
    word(&e,0xa9452e8a);                              // ldp x10,x11,[x20,#80]
    word(&e,0x721e023f);                              // tst w17,#4 (SUB/DEC)
    unsigned br_sub32=e.len;
    word(&e,0x54000001);                              // b.ne sub32
    word(&e,0x2b0b0151);                              // adds w17,w10,w11
    word(&e,0x4a0b014a);                              // eor w10,w10,w11
    word(&e,0x4a11014a);                              // eor w10,w10,w17
    word(&e,0x121c014a);                              // and w10,w10,#0x10
    word(&e,0xaa0a0129);                              // orr x9,x9,x10 (AF)
    word(&e,0x1a9f37ea);                              // cset w10,cs (CF)
    unsigned br_fin32=e.len;
    word(&e,0x14000000);                              // b arith_tail
    e.words[br_sub32]|=(e.len-br_sub32)<<5;
    word(&e,0x6b0b0151);                              // subs w17,w10,w11
    word(&e,0x4a0b014a);                              // eor w10,w10,w11
    word(&e,0x4a11014a);                              // eor w10,w10,w17
    word(&e,0x121c014a);                              // and w10,w10,#0x10
    word(&e,0xaa0a0129);                              // orr x9,x9,x10 (AF)
    word(&e,0x1a9f27ea);                              // cset w10,cc (CF)
    unsigned br_fin32b=e.len;
    word(&e,0x14000000);                              // b arith_tail
    // Generic widths (w==1,2,8):
    e.words[br_slow_w]|=(e.len-br_slow_w)<<5;
    word(&e,0x5280010b);                              // movz w11,#8
    word(&e,0x1aca216b);                              // lslv w11,w11,w10
    word(&e,0x5280080a);                              // movz w10,#64
    word(&e,0x4b0b014b);                              // sub w11,w10,w11 (sh = 56,48,32,0)
    word(&e,0x7100223f);                              // cmp w17,#8
    unsigned br_arith=e.len;
    word(&e,0x54000002);                              // b.hs arith
    // Logic (cls==1): ZF, SF from (fl_res << sh); CF=OF=AF=0.
    transfer(&e,false,10,20,offsetof(Slice,fl_res),8);
    word(&e,0x9acb214a);                              // lslv x10,x10,x11
    word(&e,0xf100015f);                              // cmp x10,#0
    word(&e,0x1a9f17ea);                              // cset w10,eq (ZF)
    word(&e,0xaa0a1929);                              // orr x9,x9,x10,lsl #6
    word(&e,0x1a9f57eb);                              // cset w11,mi (SF)
    word(&e,0xaa0b1d29);                              // orr x9,x9,x11,lsl #7
    transfer(&e,true,9,19,offsetof(X86System,frame.rflags),8);
    word(&e,0xd65f03c0);                              // ret
    // Arith (cls==2 ADD, cls==3 SUB, cls==4 INC, cls==5 DEC):
    e.words[br_arith]|=(e.len-br_arith)<<5;
    word(&e,0x721e023f);                              // tst w17,#4 (cls & 1: SUB/DEC)
    unsigned br_sub=e.len;
    word(&e,0x54000001);                              // b.ne sub_path
    word(&e,0xa945468a);                              // ldp x10,x17,[x20,#80]
    word(&e,0x9acb214a);                              // lslv x10,x10,x11
    word(&e,0x9acb2231);                              // lslv x17,x17,x11
    word(&e,0xab11014a);                              // adds x10,x10,x17
    word(&e,0x1a9f37ea);                              // cset w10,cs (CF)
    unsigned br_fin=e.len;
    word(&e,0x14000000);                              // b arith_finish
    e.words[br_sub]|=(e.len-br_sub)<<5;
    word(&e,0xa945468a);                              // ldp x10,x17,[x20,#80]
    word(&e,0x9acb214a);                              // lslv x10,x10,x11
    word(&e,0x9acb2231);                              // lslv x17,x17,x11
    word(&e,0xeb11014a);                              // subs x10,x10,x17
    word(&e,0x1a9f27ea);                              // cset w10,cc (CF)
    e.words[br_fin]|=(e.len-br_fin)&0x3ffffffu;
    word(&e,0xb6f80069);                              // tbz x9,#63,+12
    word(&e,0xd280000a);                              // movz x10,#0 (preserve CF)
    word(&e,0x9240f929);                              // and x9,x9,#~(1<<63)
    word(&e,0xaa0a0129);                              // orr x9,x9,x10 (CF)
    word(&e,0x1a9f17ea);                              // cset w10,eq (ZF)
    word(&e,0xaa0a1929);                              // orr x9,x9,x10,lsl #6
    word(&e,0x1a9f57eb);                              // cset w11,mi (SF)
    word(&e,0xaa0b1d29);                              // orr x9,x9,x11,lsl #7
    word(&e,0x1a9f77ea);                              // cset w10,vs (OF)
    word(&e,0xaa0a2d29);                              // orr x9,x9,x10,lsl #11
    word(&e,0xa9452e8a);                              // ldp x10,x11,[x20,#80]
    transfer(&e,false,17,20,offsetof(Slice,fl_res),8);
    word(&e,0x4a0b014a);                              // eor w10,w10,w11
    word(&e,0x4a11014a);                              // eor w10,w10,w17
    word(&e,0x121c014a);                              // and w10,w10,#0x10
    word(&e,0xaa0a0129);                              // orr x9,x9,x10 (AF)
    transfer(&e,true,9,19,offsetof(X86System,frame.rflags),8);
    word(&e,0xd65f03c0);                              // ret
    // arith_tail (32-bit fast path: AF already in x9, CF in x10, NZCV live):
    e.words[br_fin32]|=(e.len-br_fin32)&0x3ffffffu;
    e.words[br_fin32b]|=(e.len-br_fin32b)&0x3ffffffu;
    word(&e,0xb6f80069);                              // tbz x9,#63,+12
    word(&e,0xd280000a);                              // movz x10,#0 (preserve CF)
    word(&e,0x9240f929);                              // and x9,x9,#~(1<<63)
    word(&e,0xaa0a0129);                              // orr x9,x9,x10 (CF)
    word(&e,0x1a9f17ea);                              // cset w10,eq (ZF)
    word(&e,0xaa0a1929);                              // orr x9,x9,x10,lsl #6
    word(&e,0x1a9f57eb);                              // cset w11,mi (SF)
    word(&e,0xaa0b1d29);                              // orr x9,x9,x11,lsl #7
    word(&e,0x1a9f77ea);                              // cset w10,vs (OF)
    word(&e,0xaa0a2d29);                              // orr x9,x9,x10,lsl #11
    transfer(&e,true,9,19,offsetof(X86System,frame.rflags),8);
    word(&e,0xd65f03c0);                              // ret
    // Shift (cls==8: SHL/SHR/SAR; PF already in x9, x10=wc):
    e.words[br_shift]|=(e.len-br_shift)<<5;
    word(&e,0x5280010b);                              // movz w11,#8
    word(&e,0x1aca216b);                              // lslv w11,w11,w10
    word(&e,0x5280080a);                              // movz w10,#64
    word(&e,0x4b0b014b);                              // sub w11,w10,w11 (sh = 56,48,32,0)
    transfer(&e,false,10,20,offsetof(Slice,fl_res),8);
    word(&e,0x9acb214a);                              // lslv x10,x10,x11
    word(&e,0xf100015f);                              // cmp x10,#0
    word(&e,0x1a9f17ea);                              // cset w10,eq (ZF)
    word(&e,0xaa0a1929);                              // orr x9,x9,x10,lsl #6
    word(&e,0x1a9f57f1);                              // cset w17,mi (SF)
    word(&e,0xaa111d29);                              // orr x9,x9,x17,lsl #7
    word(&e,0xa945468a);                              // ldp x10,x17,[x20,#80] (fl_a, fl_b=bit)
    word(&e,0x9ad12551);                              // lsrv x17,x10,x17
    word(&e,0x92400231);                              // and x17,x17,#1
    word(&e,0xaa110129);                              // orr x9,x9,x17 (CF)
    transfer(&e,false,17,20,offsetof(Slice,fl_res),8);
    word(&e,0xca11014a);                              // eor x10,x10,x17 (fl_a ^ fl_res)
    word(&e,0x9acb214a);                              // lslv x10,x10,x11
    word(&e,0xd37ffd4a);                              // lsr x10,x10,#63
    word(&e,0xaa0a2d29);                              // orr x9,x9,x10,lsl #11 (OF)
    transfer(&e,true,9,19,offsetof(X86System,frame.rflags),8);
    word(&e,0xd65f03c0);                              // ret

    // TRAMP_SYNC: call C helper in x16, syncing RAX..RDI, XMM0..XMM15, flushing lazy flags, and preserving x12..x15.
    c->tramp[TRAMP_SYNC]=e.len;
    word(&e,0xa9005a75);
    word(&e,0xa9016277);
    word(&e,0xa9026a79);
    word(&e,0xa903727b);
    word(&e,0x91000269 | (offsetof(X86System,xmm)<<10));
    emit_xmm_sync(&e,true,9);
    word(&e,0xa902fa8c); // stp x12,lr,[x20,#40]
    transfer(&e,false,9,20,offsetof(Slice,fl_op),8);
    word(&e,0xb4000049); // cbz x9,+8
    word(&e,0x94000000u | (((int32_t)c->tramp[TRAMP_FLAGS]-(int32_t)e.len)&0x3ffffffu)); // bl TRAMP_FLAGS
    emit_c_call(&e); // blr x16
    word(&e,0xa942fa8c); // ldp x12,lr,[x20,#40]
    word(&e,0xa9403a8d); // ldp x13,x14,[x20,#0]
    word(&e,0xf9400a8f); // ldr x15,[x20,#16]
    word(&e,0xa9405a75);
    word(&e,0xa9416277);
    word(&e,0xa9426a79);
    word(&e,0xa943727b);
    word(&e,0x91000269 | (offsetof(X86System,xmm)<<10));
    emit_xmm_sync(&e,false,9);
    word(&e,0xd2e00025); // movz x5,#1,lsl #48 (invalidate persistent stack TLB cache)
    word(&e,0xd65f03c0); // ret

    // TRAMP_RAM: fast TLB-miss call to slice_ram_miss (x2=va, w3=w, w4=flags -> x0=ptr).
    c->tramp[TRAMP_RAM]=e.len;
    word(&e,0xa902fa8c); // stp x12,lr,[x20,#40]
    word(&e,0xa9091a85); // stp x5,x6,[x20,#144] (save persistent stack TLB cache)
    mov(&e,0,20);
    mov(&e,1,19);
    word(&e,0xf9400e90); // ldr x16,[x20,#24] (slice->helpers)
    word(&e,0xf9400210 | ((offsetof(Helpers,ram_miss)/8)<<10));
    emit_c_call(&e); // blr x16
    word(&e,0xa9491a85); // ldp x5,x6,[x20,#144] (restore or invalidate if write_tlb flushed)
    word(&e,0xa942fa8c); // ldp x12,lr,[x20,#40]
    word(&e,0xa9403a8d); // ldp x13,x14,[x20,#0]
    word(&e,0xf9400a8f); // ldr x15,[x20,#16]
    word(&e,0xd65f03c0); // ret

    // TRAMP_IDX_MISS: shared indexed TLB miss (x2=va, w3=w, w4=flags|(try_l1?8:0) -> x0!=0 with x10,x0,x11 ready).
    c->tramp[TRAMP_IDX_MISS]=e.len;
    unsigned idx_call_ram=e.len;
    word(&e,0x36180004); // tbz w4,#3,idx_call_ram
    word(&e,0xd34c5c49); // ubfx x9,x2,#12,#12
    word(&e,0x37000064); // tbnz w4,#0,+12 (write_tlb)
    word(&e,0x8b0911a9); // add x9,x13,x9,lsl #4 (read_tlb)
    word(&e,0x14000002); // b +8
    word(&e,0x8b0911c9); // add x9,x14,x9,lsl #4 (write_tlb)
    word(&e,0xa940012a); // ldp x10,x0,[x9]
    word(&e,0xcb0a004b); // sub x11,x2,x10
    word(&e,0x52820011); // movz w17,#4096
    word(&e,0x4b030231); // sub w17,w17,w3
    word(&e,0xeb11017f); // cmp x11,x17
    word(&e,0x54000048); // b.hi +8 (miss -> idx_call_ram)
    word(&e,0xd65f03c0); // ret (L1 hit: x10,x0,x11 ready, x0!=0!)
    e.words[idx_call_ram]|=(e.len-idx_call_ram)<<5;
    word(&e,0xa902fa8c); // stp x12,lr,[x20,#40]
    word(&e,0xa9091a85); // stp x5,x6,[x20,#144]
    mov(&e,0,20);
    mov(&e,1,19);
    word(&e,0xf9400e90); // ldr x16,[x20,#24]
    word(&e,0xf9400210 | ((offsetof(Helpers,ram_miss)/8)<<10));
    emit_c_call(&e); // blr x16
    word(&e,0xa9491a85); // ldp x5,x6,[x20,#144]
    word(&e,0xa942fa8c); // ldp x12,lr,[x20,#40]
    word(&e,0xa9403a8d); // ldp x13,x14,[x20,#0]
    word(&e,0xf9400a8f); // ldr x15,[x20,#16]
    word(&e,0xb4000080); // cbz x0,+16 (ret 0 on fail)
    word(&e,0xa948268a); // ldp x10,x9,[x20,#128]
    word(&e,0xcb09000b); // sub x11,x0,x9
    mov(&e,0,9);
    word(&e,0xd65f03c0); // ret

    // TRAMP_STACK_MISS: shared stack write_tlb miss (x2=va, w3=w, w4=flags|16|(try_wtlb?8:0) -> x16!=0 with x5,x6,x11 ready; preserves x10/x0 on L1 hit!).
    c->tramp[TRAMP_STACK_MISS]=e.len;
    unsigned stk_call_ram=e.len;
    word(&e,0x36180004); // tbz w4,#3,stk_call_ram
    word(&e,0xd34c5c49); // ubfx x9,x2,#12,#12
    word(&e,0x8b0911c9); // add x9,x14,x9,lsl #4 (write_tlb)
    word(&e,0xa9404129); // ldp x9,x16,[x9] (tag, host)
    word(&e,0xcb09004b); // sub x11,x2,x9
    word(&e,0x52820011); // movz w17,#4096
    word(&e,0x4b030231); // sub w17,w17,w3
    word(&e,0xeb11017f); // cmp x11,x17
    word(&e,0x54000088); // b.hi +16 (miss -> stk_call_ram)
    mov(&e,5,9);
    mov(&e,6,16);
    word(&e,0xd65f03c0); // ret (L1 write_tlb hit: x5,x6,x11 ready, x16!=0, x10/x0 preserved!)
    e.words[stk_call_ram]|=(e.len-stk_call_ram)<<5;
    word(&e,0xa902fa8c); // stp x12,lr,[x20,#40]
    word(&e,0xa9091a85); // stp x5,x6,[x20,#144]
    mov(&e,0,20);
    mov(&e,1,19);
    word(&e,0xf9400e90); // ldr x16,[x20,#24]
    word(&e,0xf9400210 | ((offsetof(Helpers,ram_miss)/8)<<10));
    emit_c_call(&e); // blr x16
    word(&e,0xa9491a85); // ldp x5,x6,[x20,#144]
    word(&e,0xa942fa8c); // ldp x12,lr,[x20,#40]
    word(&e,0xa9403a8d); // ldp x13,x14,[x20,#0]
    word(&e,0xf9400a8f); // ldr x15,[x20,#16]
    word(&e,0xaa0003f0); // mov x16,x0
    word(&e,0xb4000080); // cbz x0,+16 (ret with x16=0 on fail)
    word(&e,0xa9481a85); // ldp x5,x6,[x20,#128] (tlb_tag, tlb_host)
    word(&e,0xcb06000b); // sub x11,x0,x6
    word(&e,0xd2e0002a); // movz x10,#1,lsl #48 (C call clobbered x10/x0)
    word(&e,0xd65f03c0); // ret

    // TRAMP_FAIL: shared fault/retry exit (x1=j, x2=b->pc, x3=b, x4=offsets[j], w16=recovery?0:count).
    // Never dereferences b (100% immune to c->blocks metadata eviction!).
    c->tramp[TRAMP_FAIL]=e.len;
    word(&e,0x34000070); // cbz w16,+12 (skip_x12 for recovery)
    word(&e,0x4b010210); // sub w16,w16,w1 (count - j)
    word(&e,0x8b10018c); // add x12,x12,x16
    word(&e,0x8b040042); // add x2,x2,x4 (b->pc + offsets[j])
    transfer(&e,true,2,19,RIP,8);
    transfer(&e,true,3,20,offsetof(Slice,exit_block),8);
    transfer(&e,true,1,20,offsetof(Slice,exit_ins),4);
    word(&e,0xd2800040); // movz x0,#2 (exit_reason=2)
    word(&e,0x14000000u | (((int32_t)c->tramp[TRAMP_EXIT]-(int32_t)e.len)&0x3ffffffu)); // b TRAMP_EXIT

    // TRAMP_NOSIMD: ultra-lightweight C call for PT_NO_SIMD helpers (x87 stack_transfer / stack_register).
    // Preserves x19..x28 and v16..v31 via ABI + PT_NO_SIMD; preserves x5,x6 stack TLB; zero XMM/GPR spill!
    c->tramp[TRAMP_NOSIMD]=e.len;
    word(&e,0xa902fa8c); // stp x12,lr,[x20,#40]
    word(&e,0xa9091a85); // stp x5,x6,[x20,#144]
    emit_c_call(&e); // blr x16
    word(&e,0xa9491a85); // ldp x5,x6,[x20,#144]
    word(&e,0xa942fa8c); // ldp x12,lr,[x20,#40]
    word(&e,0xa9403a8d); // ldp x13,x14,[x20,#0]
    word(&e,0xf9400a8f); // ldr x15,[x20,#16]
    word(&e,0xd65f03c0); // ret

    // TRAMP_BUDGET: budget-exhausted exit with RIP in x2 (saves 2 words per block).
    c->tramp[TRAMP_BUDGET]=e.len;
    transfer(&e,true,2,19,RIP,8);
    word(&e,0xd2800020); // movz x0,#1 (exit_reason=1)
    word(&e,0x14000000u | (((int32_t)c->tramp[TRAMP_EXIT]-(int32_t)e.len)&0x3ffffffu)); // b TRAMP_EXIT

    pthread_jit_write_protect_np(0);
    memcpy(c->arena,e.words,4*e.len);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(c->arena,4*e.len);
    c->tramp_words=e.len;
    c->scratch_used=e.len;
    c->used=SCRATCH_END ? SCRATCH_END : e.len;
}

static void wire_block_data(X86DBT *c)
{
    for (unsigned i=0;i<SINGLE_SLOTS;i++) c->single[i].data=&c->single_data[i];
    for (unsigned i=0;i<4096;i++) c->recovery[i].data=&c->recovery_data[i];
    for (unsigned s=0;s<SETS;s++)
        for (unsigned w=0;w<WAYS;w++)
            c->blocks[s][w].data=&c->blocks_data[(size_t)s*WAYS+w];
}

X86DBT *x86_dbt_create(void)
{
    X86DBT *c=calloc(1,sizeof *c);
    if (!c) return NULL;
    c->single_data=calloc(SINGLE_SLOTS,sizeof(BlockData));
    c->recovery_data=calloc(4096,sizeof(BlockData));
    c->blocks_data=calloc((size_t)SETS*WAYS,sizeof(BlockData));
    if (!c->single_data || !c->recovery_data || !c->blocks_data) {
        free(c->single_data);
        free(c->recovery_data);
        free(c->blocks_data);
        free(c);
        return NULL;
    }
    c->arena=mmap(NULL,ARENA_WORDS*4,PROT_READ|PROT_WRITE|PROT_EXEC,
                  MAP_PRIVATE|MAP_ANON|MAP_JIT,-1,0);
    if (c->arena==MAP_FAILED) {
        free(c->single_data);
        free(c->recovery_data);
        free(c->blocks_data);
        free(c);
        return NULL;
    }
    wire_block_data(c);
    const char *stack_env=getenv("PT_XNU_SMP_STACK");
    c->smp_stack=stack_env ? (uint8_t)(atoi(stack_env)&3) : 2;
    const char *order_env=getenv("PT_XNU_SMP_ORDER");
    c->smp_order=order_env ? atoi(order_env)!=0 : 1;
    const char *chains=getenv("PT_XNU_SCALAR_CHAINS");
    c->scalar_chains=!chains || strcmp(chains,"0")!=0;
    const char *runs=getenv("PT_XNU_INTEGER_RUNS");
    c->integer_runs=runs && atoi(runs)==1;
    const char *lea=getenv("PT_XNU_DIRECT_LEA");
    c->direct_lea=!lea || strcmp(lea,"0")!=0;
    const char *cold=getenv("PT_XNU_COLD_UNALIGNED");
    c->cold_unaligned=!cold || strcmp(cold,"0")!=0;
    const char *group=getenv("PT_XNU_HVF_GROUP");
    c->hvf_group=group && !strcmp(group,"1");
    const char *pins=getenv("PT_XNU_PIN_GPRS");
    c->pin_gprs=pins && !strcmp(pins,"1");
    const char *step_env=getenv("PT_XNU_STEP_FLUSH");
    c->step_flush_all=step_env && atoi(step_env)>0;
    // PT_XNU_X87_NAN_TRACE=1: NaN compares become interpreted steps, so the
    // run loop's x87 diagnostic sees them and their callers.
    const char *nan_env=getenv("PT_XNU_X87_NAN_TRACE");
    x87_nan_trace=nan_env && atoi(nan_env)>0;
    const char *smp_hvf_env=getenv("PT_XNU_SMP_HVF");
    c->smp_hvf=smp_hvf_env ? atoi(smp_hvf_env)!=0 : 0;
    const char *hvf64_env=getenv("PT_XNU_HVF64");
    c->hvf64=hvf64_env ? atoi(hvf64_env)!=0 : 1;
    const char *refine_env=getenv("PT_XNU_PT_REFINE");
    c->pt_refine=refine_env ? atoi(refine_env)!=0 : 1;
    tlb_init(&c->empty_tlb);
    l1_jc_init(&c->empty_l1);
    l2_jc_init(&c->empty_l2);
    for (unsigned i=0;i<CACHE_BANKS;i++) bank_init(&c->banks[i]);
    c->cur=&c->banks[0];
    c->watch_regions=true;
    c->role_gen=1;
    atomic_store_explicit(&c->role_gen_a,1,memory_order_relaxed);
    init_trampoline(c);
    return c;
}

// Any thread: page pfn, which the given banks have code from, was written to.
// The owner acts on it in peer_code_written.
enum { EXT_WHOLE_PAGE=0xffff };
static void post_code_write(X86DBT *c, uint64_t pfn, uint64_t banks, unsigned off, uint64_t old)
{
    os_unfair_lock_lock(&c->ext_lock);
    if (c->ext_code_n<64) {
        c->ext_code_pfns[c->ext_code_n]=(uint32_t)pfn;
        c->ext_code_off[c->ext_code_n]=(uint16_t)off;
        c->ext_code_old[c->ext_code_n]=old;
    }
    if (c->ext_code_n<=64) c->ext_code_n++;
    atomic_fetch_or_explicit(&c->external_flush_banks,banks,memory_order_release);
    os_unfair_lock_unlock(&c->ext_lock);
}

#ifdef PT_X86_HVF
// On the peer's thread, before it stores to one entry of a page table: let
// this vCPU follow that entry alone. Nothing came from one that was not
// present. False when it has to drop the whole address space.
static bool hvf_peer_entry(X86DBT *c, X86HVF *h, uint64_t pa, size_t len)
{
    const uint8_t *ram=atomic_load_explicit(&c->ext_ram,memory_order_acquire);
    if (!ram || !h->rw_home || !h->page_base || len>8 || (pa&7)+len>8) return false;
    uint64_t old=__atomic_load_n((const uint64_t *)(ram+(pa&~UINT64_C(7))),__ATOMIC_SEQ_CST);
    if (!(old&UINT64_C(0x100000001))) return true; // of either width
    os_unfair_lock_lock(&h->ext_lock);
    uint32_t n=h->ext_entry_n;
    bool room=n<32;
    if (room) {
        h->ext_entries[n].old=old;
        h->ext_entries[n].pfn=(uint32_t)(pa>>12);
        h->ext_entries[n].off=(uint32_t)(pa&4088u);
        __atomic_store_n(&h->ext_entry_n,n+1u,__ATOMIC_SEQ_CST);
    }
    os_unfair_lock_unlock(&h->ext_lock);
    return room;
}
#endif

static void x86_dbt_smp_code_written(void *opaque, uint64_t pa, size_t len, bool before)
{
    X86DBT *c=(X86DBT *)opaque;
    if (!c || !len || !c->coherent) return;
#ifdef PT_X86_HVF
    {
        // A write to a page-table page this vCPU's shadow tables were built
        // through: those slots are refilled before they run again.
        X86HVF *h=__atomic_load_n(&c->hvf,__ATOMIC_ACQUIRE);
        uint32_t *marks=h ? __atomic_load_n(&h->pt_mark,__ATOMIC_ACQUIRE) : NULL;
        if (marks) {
            for (uint64_t pfn=pa>>12;pfn<=((pa+len-1)>>12) && pfn<h->pt_mark_cap;pfn++) {
                uint32_t m=__atomic_load_n(&marks[pfn],__ATOMIC_SEQ_CST);
                if (m && before && hvf_peer_entry(c,h,pa,len)) continue;
                if (m) {
                    unsigned wi=__atomic_fetch_add(&h->ext_pfn_wr,1u,__ATOMIC_RELAXED)&63u;
                    __atomic_store_n(&h->ext_pfns[wi],(uint32_t)pfn+1u,__ATOMIC_RELEASE);
                    __atomic_fetch_or(&h->ext_slots,m,__ATOMIC_SEQ_CST);
                }
            }
        }
    }
#endif
    size_t cap=atomic_load_explicit(&c->page_role_cap_a,memory_order_acquire);
    if (!cap) return;
    uint64_t first=pa>>12, last=(pa+len-1)>>12;
    if (first>=cap) return;
    if (last>=cap) last=cap-1;
    uint32_t gen=atomic_load_explicit(&c->role_gen_a,memory_order_relaxed);
    const _Atomic uint32_t *roles=(const _Atomic uint32_t *)c->page_role;
    const _Atomic uint32_t *lgen=(const _Atomic uint32_t *)c->code_lines_gen;
    const _Atomic uint64_t *clines=(const _Atomic uint64_t *)c->code_lines;
    const _Atomic uint64_t *cb=(const _Atomic uint64_t *)c->code_banks;
    const _Atomic uint64_t *cpb=(const _Atomic uint64_t *)c->code_pt_banks;
    uint64_t fmask=0;
    for (uint64_t pfn=first;pfn<=last;pfn++) {
        uint32_t v=atomic_load_explicit(&roles[pfn],memory_order_acquire);
        if ((v>>4)!=gen || !(v&(ROLE_CODE|ROLE_PT))) continue;
        if (atomic_load_explicit(&lgen[pfn],memory_order_acquire)!=gen) {
            atomic_store_explicit(&c->external_flush,1,memory_order_release);
            c->xflush[0]++;
            return;
        }
        unsigned s0=(pfn==first) ? (unsigned)(pa&4095) : 0u;
        unsigned e0=(pfn==last) ? (unsigned)((pa+len-1)&4095) : 4095u;
        unsigned l0=s0>>6, l1=e0>>6;
        uint64_t lmask=l1==63 ? (~UINT64_C(0)<<l0) : (((UINT64_C(1)<<(l1-l0+1))-1u)<<l0);
        if (!(atomic_load_explicit(&clines[pfn],memory_order_acquire)&lmask)) continue;
        uint64_t pm=atomic_load_explicit(&cb[pfn],memory_order_relaxed) |
                    atomic_load_explicit(&cpb[pfn],memory_order_relaxed);
        fmask|=pm;
        if (pm) {
            // Before the store, an entry of a page table holds what this vCPU
            // may have used.
            const uint8_t *ram=atomic_load_explicit(&c->ext_ram,memory_order_acquire);
            unsigned off=EXT_WHOLE_PAGE;
            uint64_t old=0;
            if (before && ram && first==last && len<=8 && (pa&7)+len<=8 && !(v&ROLE_CODE)) {
                off=(unsigned)(pa&4088u);
                old=__atomic_load_n((const uint64_t *)(ram+(pa&~UINT64_C(7))),__ATOMIC_RELAXED);
            }
            post_code_write(c,pfn,pm,off,old);
            unsigned slot=(unsigned)((pfn^(pfn>>6))&63u);
            if (c->xtop[slot].pfn!=(uint32_t)pfn) {
                if (c->xtop[slot].n) c->xtop[slot].n--;
                if (!c->xtop[slot].n) c->xtop[slot].pfn=(uint32_t)pfn;
            }
            if (c->xtop[slot].pfn==(uint32_t)pfn) {
                c->xtop[slot].n++;
                c->xtop[slot].role=(uint8_t)(v&15u);
                c->xtop[slot].whole=len>=4096;
            }
        }
    }
    if (fmask) c->xflush[1]++;
}

void x86_dbt_destroy(X86DBT *c)
{
    if (!c) return;
    if (c->smp_ptr && c->apic_id<c->smp_ptr->ncpu)
        __atomic_store_n(&c->smp_ptr->vcpu[c->apic_id].dbt,NULL,__ATOMIC_RELEASE);
#ifdef PT_X86_HVF
    x86_hvf_destroy(c->hvf);
#endif
    free(c->page_role);
    free(c->code_lines);
    free(c->code_banks);
    free(c->pt_banks);
    free(c->code_pt_banks);
    free(c->code_lines_gen);
    free(c->single_data);
    free(c->recovery_data);
    free(c->blocks_data);
    munmap(c->arena,ARENA_WORDS*4);
    free(c);
}

static inline void flush_slice_caches_at(X86DBT *c, unsigned line)
{
    for (unsigned i=0;i<CACHE_BANKS;i++) bank_clear(&c->banks[i]);
    clear_roles(c);
    withdraw_all_marks(c);
    c->cstat[7]++;
    for (unsigned i=0;i<16;i++) {
        if (c->flush_site[i].line && c->flush_site[i].line!=line) continue;
        c->flush_site[i].line=line;
        c->flush_site[i].n++;
        break;
    }
#ifdef PT_X86_HVF
    hvf_mark_all_dirty(c->hvf);
#endif
}


void x86_dbt_set_coherent(X86DBT *c, bool coherent)
{
    if (!c) return;
    c->coherent=coherent;
    flush_slice_caches(c);
}

void x86_dbt_set_watch_regions(X86DBT *c, bool enabled)
{
    if (!c) return;
    c->watch_regions=enabled;
}

void x86_dbt_flush(X86DBT *c)
{
    if (!c) return;
    flush_slice_caches(c);
    atomic_store_explicit(&c->external_flush,0,memory_order_relaxed);
    atomic_store_explicit(&c->external_flush_banks,0,memory_order_relaxed);
}

X86Step x86_dbt_precise_step(X86DBT *c, X86Memory *mem, X86System *s)
{
    if (!c) return x86_system_step(mem,s);
    // Only an unprivileged instruction is bounded by the pages it writes: it
    // cannot edit a page table it has no mapping for, load a control
    // register or flush a TLB entry. Nor does the fault, interrupt or system
    // call it may end in: that stores to the kernel's stack, which is noted.
    bool user=(s->segment[1]&3)==3;
    bool targeted=!c->step_flush_all && c->coherent && user && !s->real_mode && (s->cr0&0x80000000u);
    uint64_t cr0=s->cr0, cr4=s->cr4, efer=s->efer, cr3=mem->cr3, tlb=s->tlb_flushes;
    if (targeted) x86_step_writes_begin();
    X86Step r=x86_system_step(mem,s);
    const uint64_t *pfn=NULL;
    unsigned count=0;
    if (targeted) targeted=x86_step_writes_end(&pfn,&count);
    if (targeted && !r.status && !s->real_mode &&
        s->cr0==cr0 && s->cr4==cr4 && s->efer==efer && mem->cr3==cr3 && s->tlb_flushes==tlb) {
        for (unsigned i=0;i<count;i++) {
            x86_dbt_ram_written(c,pfn[i]<<12,4096);
            if (s->smp) x86_smp_notify_write(s->smp,s->apic_id,pfn[i]<<12,4096);
        }
        c->step_stat[1]++;
        c->step_stat[2]+=count;
    } else {
        x86_dbt_flush(c);
        c->step_stat[0]++;
    }
    return r;
}

void x86_dbt_step_stats(const X86DBT *c, uint64_t out[3])
{
    for (unsigned k=0;k<3;k++) out[k]=c ? c->step_stat[k] : 0;
}

void x86_dbt_ram_written(X86DBT *c, uint64_t pa, size_t len)
{
    if (!c || !len || !c->coherent) return;
    size_t cap=atomic_load_explicit(&c->page_role_cap_a,memory_order_acquire);
    if (!cap) return;
    uint64_t first=pa>>12, last=(pa+len-1)>>12;
    if (first>=cap) return;
    if (last>=cap) last=cap-1;
    uint32_t gen=atomic_load_explicit(&c->role_gen_a,memory_order_relaxed);
    const _Atomic uint32_t *roles=(const _Atomic uint32_t *)c->page_role;
    const _Atomic uint32_t *lgen=(const _Atomic uint32_t *)c->code_lines_gen;
    const _Atomic uint64_t *cb=(const _Atomic uint64_t *)c->code_banks;
    const _Atomic uint64_t *pb=(const _Atomic uint64_t *)c->pt_banks;
    const _Atomic uint64_t *cpb=(const _Atomic uint64_t *)c->code_pt_banks;
    for (uint64_t p=first;p<=last;p++) {
        uint32_t v=atomic_load_explicit(&roles[p],memory_order_acquire);
        if ((v>>4)==gen && (v&(ROLE_CODE|ROLE_PT))) {
            if (atomic_load_explicit(&lgen[p],memory_order_acquire)!=gen) {
                atomic_store_explicit(&c->external_flush,1,memory_order_release);
                return;
            }
            uint64_t m=atomic_load_explicit(&cb[p],memory_order_relaxed) |
                       atomic_load_explicit(&pb[p],memory_order_relaxed) |
                       atomic_load_explicit(&cpb[p],memory_order_relaxed);
            if (m) post_code_write(c,p,m,EXT_WHOLE_PAGE,0);
        }
    }
}

X86DBTStats x86_dbt_stats(const X86DBT *c) { return c->stats; }

// SMP view of the hypervisor path: steps, entries, filled, abort exits,
// arena flushes, TSO on, peer page-table flushes, quiesces, quiesce timeouts.
// The opcodes that most often ended a hypervisor run for want of a
// translation: out[j] = count<<16 | hvf_stop_key().
unsigned x86_dbt_hvf_stops(const X86DBT *c, uint64_t *out, unsigned max, uint64_t totals[11])
{
#ifdef PT_X86_HVF
    if (!c || !c->hvf) return 0;
    const X86HVF *h=c->hvf;
    totals[0]=h->stats_stop_untranslated; totals[1]=h->stats_stop_budget; totals[2]=h->stats_stop_state;
    for (unsigned k=0;k<4;k++) totals[3+k]=h->stats_refused[k];
    for (unsigned k=0;k<4;k++) {
        unsigned best=0;
        for (unsigned j=1;j<64;j++) if (h->refused_top[j].n>h->refused_top[best].n) best=j;
        totals[7+k]=((uint64_t)h->refused_top[best].n<<32) | h->refused_top[best].vpn;
        ((X86HVF *)h)->refused_top[best].n=0;
    }
    unsigned n=0;
    for (unsigned k=0;k<65536;k++) {
        uint64_t v=((uint64_t)h->stop_hist[k]<<16) | k;
        if (!h->stop_hist[k]) continue;
        unsigned j=n<max ? n++ : max;
        while (j && out[j-1]<v) { if (j<max) out[j]=out[j-1]; j--; }
        if (j<max) out[j]=v;
    }
    return n;
#else
    (void)c; (void)out; (void)max; (void)totals;
    return 0;
#endif
}

bool x86_dbt_hvf_smp_stats(const X86DBT *c, uint64_t out[11])
{
#ifdef PT_X86_HVF
    if (!c || !c->hvf || !c->smp) return false;
    const X86HVF *h=c->hvf;
    out[0]=h->stats_steps; out[1]=h->stats_entries; out[2]=h->stats_faults_filled;
    out[3]=h->stats_faults_exit; out[4]=h->stats_flushes; out[5]=h->tso;
    out[6]=h->stats_ext_flushes; out[7]=h->stats_quiesce; out[8]=h->stats_quiesce_timeouts;
    out[9]=c->stats_reclaims; out[10]=h->tsc_inline;
    return true;
#else
    (void)c; (void)out;
    return false;
#endif
}

// Cross-vCPU code invalidations: out[0..3] counts (whole-cache requests,
// per-bank requests, bank flushes at slice entry, mid-slice), then the four
// pages that caused the most: count<<32 | whole-page<<28 | role<<24... pfn in
// out[4+2k], count/role/whole in out[5+2k].
// out[1..3]: hypervisor-path compiles of a stale linked block, a block whose
// bytes changed, a new address. out[4..6]: shadow slot code cleared for a new
// slot, a dirty slot, everything. out[7]: whole-cache flushes. out[8..12]:
// bank flushes from peer or device writes at slice entry, mid-slice, from a
// local write to code, to a page table mapping code, to a data page table.
void x86_dbt_compile_stats(const X86DBT *c, uint64_t out[16])
{
    for (unsigned k=0;k<16;k++) out[k]=c ? c->cstat[k] : 0;
    if (c) { out[0]=c->stats.compiled; out[14]=c->ptstat[0]; out[15]=c->ptstat[1]; }
#ifdef PT_XNU_PROFILE
    if (c) out[13]=c->stats.compile_ns;
#endif
}
uint64_t x86_dbt_rebound(const X86DBT *c) { return c ? c->hvf_rebound : 0; }
void x86_dbt_page_stats(const X86DBT *c, uint64_t out[16])
{
    memset(out,0,128);
#ifdef PT_X86_HVF
    if (c && c->hvf) { memcpy(out,c->hvf->stats_page,64); out[14]=c->hvf->stats_ahead; out[15]=c->hvf->stats_marks_shared; }
    if (c) { out[8]=c->pages_overwritten; out[9]=c->stale_copies; out[10]=c->peer_marks[0]; out[11]=c->peer_marks[1]; out[12]=c->ext_entries; out[13]=c->ext_tables; }
#endif
}

// Pages whose write access was taken away alone, and those that cost every
// mapping; page-table entries of a peer that were followed alone, and those
// that cost an address space.
void x86_dbt_narrow_stats(const X86DBT *c, uint64_t out[4])
{
    memset(out,0,32);
#ifdef PT_X86_HVF
    if (c && c->hvf) memcpy(out,c->hvf->stats_narrow,32);
#endif
}

// The most branches in a row that lead from any translation for the hypervisor,
// old copies included, to code that does something. For the tests.
unsigned x86_dbt_longest_chain(const X86DBT *c)
{
    unsigned longest=0;
#ifdef PT_X86_HVF
    const X86HVF *h=c ? c->hvf : NULL;
    for (unsigned k=0;h && k<h->alloc_count;k++) {
        uint32_t at=h->alloc_order[k].start_word;
        unsigned n=0;
        for (;n<100000 && at<HVF_ARENA_WORDS && (h->code[at]>>26)==5;n++)
            at+=(uint32_t)((int32_t)(h->code[at]<<6)>>6);
        if (n>longest) longest=n;
    }
#else
    (void)c;
#endif
    return longest;
}

// Whole-cache flushes by the source line that asked: out[k] = count<<16 | line.
void x86_dbt_flush_sites(const X86DBT *c, uint64_t out[16])
{
    for (unsigned k=0;k<16;k++) out[k]=c ? (c->flush_site[k].n<<16) | (c->flush_site[k].line&0xffffu) : 0;
}

void x86_dbt_hvf_limit_hist(const X86DBT *c, uint64_t out[65])
{
    for (unsigned k=0;k<65;k++) out[k]=0;
#ifdef PT_X86_HVF
    if (!c || !c->hvf) return;
    for (unsigned k=0;k<32;k++) { out[k]=c->hvf->limit_hist[k]; out[32+k]=c->hvf->budget_hist[k]; }
    out[64]=c->hvf->budget_zero_ran;
#else
    (void)c;
#endif
}

void x86_dbt_xflush_stats(const X86DBT *c, uint64_t out[12])
{
    for (unsigned k=0;k<12;k++) out[k]=0;
    if (!c) return;
    for (unsigned k=0;k<4;k++) out[k]=c->xflush[k];
    X86DBT *m=(X86DBT *)c;
    for (unsigned k=0;k<4;k++) {
        unsigned best=0;
        for (unsigned j=1;j<64;j++) if (m->xtop[j].n>m->xtop[best].n) best=j;
        out[4+2*k]=m->xtop[best].pfn;
        out[5+2*k]=((uint64_t)m->xtop[best].n<<8) | ((uint64_t)m->xtop[best].whole<<4) | m->xtop[best].role;
        m->xtop[best].n=0;
    }
}

bool x86_dbt_hvf_stats(const X86DBT *c, uint64_t *steps, uint64_t *entries,
                       uint64_t *filled, uint64_t *exits, uint64_t *flushes)
{
#ifdef PT_X86_HVF
    if (!c || !c->hvf || !c->hvf->vm_ok) return false;
    if (steps) *steps=c->hvf->stats_steps;
    if (entries) *entries=c->hvf->stats_entries;
    if (filled) *filled=c->hvf->stats_faults_filled;
    if (exits) *exits=c->hvf->stats_faults_exit;
    if (flushes) *flushes=c->hvf->stats_flushes;
    return true;
#else
    (void)c; (void)steps; (void)entries; (void)filled; (void)exits; (void)flushes;
    return false;
#endif
}

static void publish(X86DBT *c, Block *b, Emit *e, const uint8_t *code,
                    unsigned length, unsigned count, bool is_main)
{
    // A single-op compilation can source bytes from a parent in blocks[].
    // Capture them before invalidating the old arena, then publish the
    // current entry even if it is itself a recovery instruction.
    if (code!=b->data->bytes) memcpy(b->data->bytes,code,length);
    uint32_t base;
    if (SCRATCH_END!=0 && !is_main) {
        if (c->scratch_used+e->len>SCRATCH_END) {
            Block pending=*b;
            BlockData pending_data=*b->data;
            memset(c->single,0,sizeof c->single);
            memset(c->recovery,0,sizeof c->recovery);
            for (unsigned i=0;i<SINGLE_SLOTS;i++) c->single[i].data=&c->single_data[i];
            for (unsigned i=0;i<4096;i++) c->recovery[i].data=&c->recovery_data[i];
            c->scratch_used=c->tramp_words;
            *b=pending;
            *b->data=pending_data;
        }
        base=c->scratch_used;
        c->scratch_used+=e->len;
    } else {
        if (c->used+e->len>ARENA_WORDS) {
            Block pending=*b;
            BlockData pending_data=*b->data;
            if (!SCRATCH_END) {
                memset(c->single,0,sizeof c->single);
                memset(c->recovery,0,sizeof c->recovery);
            }
            memset(c->blocks,0,sizeof c->blocks);
            wire_block_data(c);
            c->used=SCRATCH_END ? SCRATCH_END : c->tramp_words;
            c->stats.flushes++;
            *b=pending;
            *b->data=pending_data;
        }
        base=c->used;
        c->used+=e->len;
    }
    for (unsigned j=0;j<e->patch_count;j++) {
        TrampPatch p=e->patches[j];
        int32_t delta=(int32_t)c->tramp[p.target]-(int32_t)(base+p.pos);
        e->words[p.pos]=(p.link ? 0x94000000u : 0x14000000u) | ((uint32_t)delta & 0x3ffffffu);
    }
    for (unsigned j=0;j<e->edge_count;j++) {
        if (e->edges[j].resolved) {
            int32_t delta=(int32_t)e->edges[j].target_word-(int32_t)(base+e->edges[j].pos);
            e->words[e->edges[j].pos]=0x14000000u | ((uint32_t)delta & 0x3ffffffu);
        }
    }
    uint32_t *target=c->arena+base;
    pthread_jit_write_protect_np(0);
    memcpy(target,e->words,4*e->len);
    pthread_jit_write_protect_np(1);
    sys_icache_invalidate(target,4*e->len);
    for (unsigned j=0;j<e->edge_count;j++) {
        if (!e->edges[j].resolved) {
            uint64_t tpc=e->edges[j].target_pc;
            unsigned set=(unsigned)((tpc^(tpc>>LINK_SET_BITS))&LINK_MASK);
            PendingLink *row=c->links[set];
            unsigned slot=0;
            bool placed=false;
            for (unsigned k=0;k<LINK_WAYS;k++) {
                if (row[k].valid_tag==0 || row[k].valid_tag!=e->direct_vtag) { slot=k; placed=true; break; }
            }
            if (!placed) slot=(base+e->edges[j].pos)&(LINK_WAYS-1);
            row[slot]=(PendingLink){.target_pc=tpc,.patch_word=base+e->edges[j].pos,.valid_tag=e->direct_vtag};
        }
    }
    b->entry=base;
    b->len=length;
    b->count=count;
    c->stats.compiled++;
}

// ARM post-indexed loads/stores preserve x86 element ordering even when
// the regions overlap. x0=destination, x1=source, x2=count, x3=accumulator.
typedef uint64_t (*StringEntry)(uint8_t *, const uint8_t *, uint64_t, uint64_t, uint64_t *);

static unsigned run_string(X86DBT *c,const Block *b, StringEntry entry, X86Memory *m, X86System *s,
                           unsigned limit, bool paging, bool *need_flush, uint64_t *page)
{
    *page=UINT64_MAX; // the only page written, when it is known
    uint64_t *g=s->frame.gpr;
    uint32_t fl=b->flags;
    unsigned rep=blk_repeat(b);
    uint64_t mask=(fl&BF_WIDE) ? UINT64_MAX : UINT32_MAX;
    uint64_t left=(fl&BF_ONCE) ? 1 : g[1]&mask;
    *need_flush=false;
    if (!left) {
        s->frame.rip=(b->pc+b->len)&mask;
        return 1;
    }
    if (fl&(BF_RECOVERY|BF_ONCE)) {
        // A single string element may span two pages or run backwards.
        // Validate both halves before committing an element or its indices.
        unsigned w=rep;
        uint64_t value=g[0]&width_mask(w),other=0;
        X86Step access={0};
        if (fl&BF_COPY) access=x86_block_data(s,m,g[6]&mask,w,&value,false);
        if (!access.status)
            access=x86_block_data(s,m,g[7]&mask,w,(fl&BF_COMPARE) ? &other : &value,!(fl&BF_COMPARE));
        if (access.status) {
            if (access.status==STEP_PAGE_FAULT &&
                x86_block_trap(s,m,14,b->pc,&access,false)) {
                c->stats.exceptions++;
                return 1;
            }
            return 0;
        }
        bool done=false;
        if (fl&BF_COMPARE) {
            s->frame.rflags=arithmetic_flags(s->frame.rflags,value,other,value-other,w,true);
            done=(value==other)!=((fl&BF_EQUAL)!=0);
        } else if (va_range_sensitive(c,m,s,g[7]&mask,w,!(fl&BF_RECOVERY))) {
            *need_flush=true;
        }
        uint64_t delta=s->frame.rflags&DF ? -(uint64_t)w : w;
        if (fl&BF_COPY) g[6]=(g[6]+delta)&mask;
        g[7]=(g[7]+delta)&mask;
        if (!(fl&BF_ONCE)) g[1]=left-1;
        if ((fl&BF_ONCE) || done || !g[1]) s->frame.rip=(b->pc+b->len)&mask;
        return 1;
    }
    if (s->frame.rflags&DF) return 0;
    CacheBank *bk=c->cur;
    unsigned total=0;
    bool done=false;
    while (left && total<limit) {
        uint64_t dst_va=g[7]&mask;
        uint64_t src_va=(fl&BF_COPY) ? (g[6]&mask) : 0;
        unsigned n=(4096-(dst_va&4095))/rep;
        if (fl&BF_COPY) {
            unsigned in=(4096-(src_va&4095))/rep;
            if (n>in) n=in;
        }
        if (n>limit-total) n=limit-total;
        if (n>left) n=(unsigned)left;
        if (!n) break;
        uint8_t *dst=NULL;
        const uint8_t *src=NULL;
        if (fl&BF_COMPARE) {
            if (paging) {
                TLBEntry *de=&bk->read_tlb.entries[(dst_va>>12)&TLB_MASK];
                if (de->tag==(dst_va&~UINT64_C(4095))) dst=de->host+(dst_va&4095);
                if (fl&BF_COPY) {
                    TLBEntry *se=&bk->read_tlb.entries[(src_va>>12)&TLB_MASK];
                    if (se->tag==(src_va&~UINT64_C(4095))) src=se->host+(src_va&4095);
                }
            }
            if (!dst) dst=x86_block_ram(m,s,dst_va,rep,false);
            if ((fl&BF_COPY) && !src) src=x86_block_ram(m,s,src_va,rep,false);
            if (!dst || ((fl&BF_COPY) && !src)) break;
            uint64_t pair[2];
            n-=entry(dst,src,n,g[0]&width_mask(rep),pair);
            s->frame.rflags=arithmetic_flags(s->frame.rflags,pair[0],pair[1],
                                            pair[0]-pair[1],rep,true);
            done=(pair[0]==pair[1])!=((fl&BF_EQUAL)!=0);
        } else {
            bool dst_tlb=false;
            if (paging) {
                TLBEntry *de=&bk->write_tlb.entries[(dst_va>>12)&TLB_MASK];
                if (de->tag==(dst_va&~UINT64_C(4095))) {
                    dst=de->host+(dst_va&4095);
                    dst_tlb=true;
                }
                if (fl&BF_COPY) {
                    TLBEntry *se=&bk->read_tlb.entries[(src_va>>12)&TLB_MASK];
                    if (se->tag==(src_va&~UINT64_C(4095))) src=se->host+(src_va&4095);
                }
            }
            bool vram_done=false;
            if (!dst || ((fl&BF_COPY) && !src)) {
                if (!x86_string_pages(m,s,&dst,(fl&BF_COPY) ? &src : NULL)) {
#ifdef PT_XNU_PRIMARY
                    if (paging && s->bus && s->bus->video) {
                        X86Walk vw=x86_video_walk(m,dst_va,X86_WRITE,(s->segment[1]&3)==3);
                        if (vw.status==X86_MAPPED) {
                            if ((fl&BF_COPY) && !src) src=x86_block_ram(m,s,src_va,rep,false);
                            if (!(fl&BF_COPY) || src) {
                                uint8_t fill[4096];
                                if (!(fl&BF_COPY)) {
                                    uint64_t v=g[0];
                                    unsigned max_b=n*rep;
                                    if (max_b>sizeof fill) max_b=sizeof fill;
                                    for (unsigned o=0;o<max_b;o+=rep) memcpy(fill+o,&v,rep);
                                }
                                unsigned per=(unsigned)(sizeof fill)/rep, done_e=0;
                                while (done_e<n) {
                                    unsigned step=n-done_e;
                                    if (step>per) step=per;
                                    unsigned cb=step*rep;
                                    uint8_t *chunk=(fl&BF_COPY) ? (uint8_t *)(src+done_e*rep) : fill;
                                    if (!dbt_bus_video(s,vw.physical+done_e*rep,chunk,cb,true)) break;
                                    done_e+=step;
                                }
                                if (done_e) {
                                    bool partial=done_e<n;
                                    n=done_e;
                                    vram_done=true;
                                    if (partial) done=false;
                                }
                            }
                        }
                    }
#endif
                    if (!vram_done) break;
                } else {
                    dst_tlb=false;
                }
            }
            if (!vram_done) {
                unsigned bytes=n*rep;
                if (!(fl&BF_COPY)) {
                    if (rep==1 || (g[0]&width_mask(rep))==0) memset(dst,(uint8_t)g[0],bytes);
                    else entry(dst,src,n,g[0],NULL);
                } else if (dst+bytes<=src || src+bytes<=dst) {
                    memcpy(dst,src,bytes);
                } else {
                    entry(dst,src,n,g[0],NULL);
                }
                if (!dst_tlb) {
                    uint64_t dst_pfn=(uint64_t)(dst-m->ram)>>12;
                    if (!paging || dst_pfn>=c->page_role_cap || (get_role(c,dst_pfn)&(ROLE_CODE|ROLE_PT)))
                        *need_flush=true;
                    if (paging) *page=dst_pfn;
                }
            }
        }
        if (fl&BF_COPY) g[6]=(g[6]+n*rep)&mask;
        g[7]=(g[7]+n*rep)&mask;
        left-=n;
        g[1]=left;
        total+=n;
        if (done || *need_flush) break;
    }
    if (!total) return 0;
    if (done || !g[1]) s->frame.rip=(b->pc+b->len)&mask;
    return total;
}

// Consecutive MOVZX byte loads in checksum loops often alternate with
// LEA. Only share a translation if every address uses the unchanged base.
// A split page, device access or fault takes the original per-op path.
static unsigned byte_run(Emit *e,const Ins *ins,unsigned start,unsigned count)
{
    const Address *a=&ins[start].addr;
    if (a->base>=16 || a->index!=NONE || a->narrow || a->gs) return 0;
    unsigned bytes=0,end=start;
    for (unsigned j=start;j<count && bytes<16;j++) {
        const Ins *i=ins+j;
        if (i->dst==a->base) break;
        if (i->kind==LEA) continue;
        if (i->kind!=MOV || !i->load || i->store || i->width!=4 || i->read!=1 ||
            i->dst>=16 || i->addr.base!=a->base || i->addr.index!=NONE ||
            i->addr.gs || i->addr.narrow || i->addr.disp!=a->disp+bytes) break;
        bytes++;
        end=j+1;
    }
    if (bytes<3) return 0;
    effective(e,a);
    word(e,0xd34c5c49); // ubfx x9,x2,#12,#12
    word(e,0x8b0911a9); // add x9,x13,x9,lsl #4 (read_tlb in x13)
    word(e,0xa940012a); // ldp x10,x0,[x9]
    word(e,0xcb0a004b); // sub x11,x2,x10
    word(e,0xf100017f | ((4096u-bytes)<<10)); // cmp x11,#(4096-bytes)
    unsigned slow=e->len;
    word(e,0x54000008); // b.hi slow
    word(e,0x8b0b0000); // add x0,x0,x11
    unsigned off=0;
    for (unsigned j=start;j<end;j++) {
        if (ins[j].kind==LEA) {
            effective(e,&ins[j].addr); // uses x2 and x9, preserving x0
            put(e,2,ins[j].dst,ins[j].width);
        } else {
            transfer(e,false,2,0,off++,1);
            // LDRB already clears the upper bits of the destination.
            put(e,2,ins[j].dst,8);
        }
    }
    unsigned skip=e->len;
    word(e,0x14000000);
    if (!e->overflow) e->words[slow]|=(e->len-slow)<<5;
    for (unsigned j=start;j<end;j++) emit_one(e,ins+j,j);
    if (!e->overflow) e->words[skip]|=e->len-skip;
    return end-start;
}

// Fuse consecutive PUSH (+ optional terminal CALL) into one persistent stack-TLB check,
// direct [x9,#off] stores, and a single ESP/RSP update. Any page crossing or miss falls
// back to exact per-op emit_one() out-of-line.
static unsigned push_run(Emit *e, const Ins *ins, unsigned start, unsigned end_lim)
{
    if (e->run_count>=MAX_RUNS || (e->nzcv>0 && ins[start].keep_nzcv)) return 0;
    const Ins *first=&ins[start];
    unsigned w=first->width;
    if (first->kind!=PUSH || w<4 || (first->src>=8 && first->src!=NONE) || first->src==SP) return 0;
    unsigned k=1;
    while (start+k<end_lim && k<16) {
        const Ins *i=&ins[start+k];
        if (i->width!=w) break;
        if (i->kind==PUSH && ((i->src<8 && i->src!=SP) || i->src==NONE)) { k++; continue; }
        if (i->kind==CALL) { k++; break; }
        break;
    }
    if (k<2) return 0;
    unsigned total=k*w;
    word(e,(w==8 ? 0xd1000002u : 0x51000002u) | (total<<10) | (25u<<5)); // sub x/w2,x/w25,#total
    word(e,0xcb05004b); // sub x11,x2,x5
    word(e,0xf100017f | ((4096u-total)<<10)); // cmp x11,#(4096-total)
    unsigned br_idx=e->len;
    word(e,0x54000008); // b.hi fallback
    word(e,0x8b0b00c9); // add x9,x6,x11
    for (unsigned m=0;m<k;m++) {
        const Ins *i=&ins[start+m];
        unsigned off=(k-1u-m)*w;
        if (i->kind==PUSH && i->src<8) {
            transfer(e,true,21u+i->src,9,off,w);
        } else {
            uint64_t val=i->kind==CALL ? i->next : (w==4 ? (uint32_t)i->imm : i->imm);
            if (val==0) transfer(e,true,31,9,off,w);
            else { literal(e,3,val); transfer(e,true,3,9,off,w); }
        }
    }
    if (w==8) mov(e,25,2);
    else word(e,0x2a0203f9u); // mov w25,w2
    e->runs[e->run_count++]=(RunFallback){
        .start=(uint8_t)start,.end=(uint8_t)(start+k),
        .br_idx=(uint16_t)br_idx,.br_idx2=0,.resume_idx=(uint16_t)e->len
    };
    return k;
}

// Fuse consecutive POP (+ optional 32-bit terminal RET) into one stack-TLB check,
// direct [x9,#off] loads, and a single ESP/RSP update.
static unsigned pop_run(Emit *e, const Ins *ins, unsigned start, unsigned end_lim)
{
    if (e->run_count>=MAX_RUNS || (e->nzcv>0 && ins[start].keep_nzcv)) return 0;
    const Ins *first=&ins[start];
    unsigned w=first->width;
    if (first->kind!=POP || w<4 || first->dst>=8 || first->dst==SP) return 0;
    unsigned k=1;
    bool has_ret=false;
    while (start+k<end_lim && k<16) {
        const Ins *i=&ins[start+k];
        if (i->width!=w) break;
        if (i->kind==POP && i->dst<8 && i->dst!=SP) { k++; continue; }
        if (i->kind==RET && w==4) { k++; has_ret=true; break; }
        break;
    }
    if (k<2) return 0;
    unsigned total=k*w;
    uint64_t ret_imm=has_ret ? ins[start+k-1].imm : 0;
    word(e,w==8 ? 0xaa1903e2u : 0x2a1903e2u); // mov x/w2,x/w25
    word(e,0xcb05004b); // sub x11,x2,x5
    word(e,0xf100017f | ((4096u-total)<<10)); // cmp x11,#(4096-total)
    unsigned br_idx=e->len;
    word(e,0x54000008); // b.hi fallback
    word(e,0x8b0b00c9); // add x9,x6,x11
    for (unsigned m=0;m<k;m++) {
        const Ins *i=&ins[start+m];
        unsigned off=m*w;
        if (i->kind==POP) transfer(e,false,21u+i->dst,9,off,w);
        else transfer(e,false,2,9,off,4); // 32-bit RET target into w2 (zero-extended to x2)
    }
    offset(e,25,total+ret_imm,w==4);
    e->runs[e->run_count++]=(RunFallback){
        .start=(uint8_t)start,.end=(uint8_t)(start+k),
        .br_idx=(uint16_t)br_idx,.br_idx2=0,.resume_idx=(uint16_t)e->len
    };
    return k;
}

// x16/x17 are scratch across helpers and exits. Only borrow them for a
// straight-line sequence with no faults, helper calls or interior labels.
// Each permitted destination overwrites the entire 64-bit guest slot.
static unsigned pin_run(Emit *e, const Ins *ins, unsigned start, unsigned limit)
{
    unsigned seen=0, repeated=0, written=0, live_in=0, end=start;
    for (;end<limit;end++) {
        const Ins *i=&ins[end];
        if (i->load || i->store || i->locked || i->width<4 || i->dst>=16) break;
        unsigned dst=1u<<i->dst, reads=i->src<16 ? 1u<<i->src : 0;
        switch (i->kind) {
        case LEA:
            reads=(1u<<i->addr.base) | (1u<<i->addr.index);
            break;
        case MOV: case EXTEND:
            break;
        case ADD: case SUB: case AND: case OR: case XOR: case BSWAP: case INVERT:
            reads|=dst;
            break;
        default:
            goto finish;
        }
        live_in|=reads & ~written;
        written|=dst;
        repeated|=seen & (reads|dst);
        seen|=reads|dst;
    }
finish:
    if (end-start<2) return 0;
    unsigned candidates=repeated & written & 0xff00u;
    unsigned pins=0;
    while (candidates && pins<2) {
        unsigned slot=__builtin_ctz(candidates);
        candidates&=candidates-1;
        e->pinned[pins]=slot;
        if (live_in & (1u<<slot)) transfer(e,false,16+pins,19,SLOT(slot),8);
        pins++;
    }
    for (unsigned j=start;j<end;j++) emit_one(e,&ins[j],j);
    for (unsigned p=0;p<pins;p++) {
        transfer(e,true,16+p,19,SLOT(e->pinned[p]),8);
        e->pinned[p]=0;
    }
    return end-start;
}

static bool mem_run_op(const Ins *i, bool integer_runs, bool *is_store, unsigned *size)
{
    unsigned limit=integer_runs ? 16 : 8;
    if (i->addr.gs || (i->addr.index!=NONE && i->addr.index>=limit) ||
        i->addr.base>=(i->kind==VECTOR ? 16u : limit)) return false;
    if (i->kind==MOV && (i->load ^ i->store)) {
        if (i->store) {
            if (i->src>=limit && i->src!=NONE) return false;
            *is_store=true;
            *size=i->width;
            return true;
        }
        if (i->dst>=limit || i->width<4) return false;
        *is_store=false;
        *size=i->read;
        return true;
    }
    if (i->kind==EXTEND && i->load && !i->store && i->dst<limit && i->width>=4 && i->read<i->width) {
        *is_store=false;
        *size=i->read;
        return true;
    }
    if (i->kind==VECTOR && i->lanes==SIMPLE && !i->neon && (i->load ^ i->store) &&
        (i->width==4 || i->width==8 || i->width==16)) {
        *is_store=i->store;
        *size=i->width;
        return true;
    }
    return false;
}

// Fuse consecutive same-base(+index*scale), same-direction MOV/EXTEND/VECTOR-SIMPLE
// loads or stores within a <=512B span into ONE TLB check + [x9,#off] / ldp/stp accesses.
static unsigned mem_run(Emit *e, const Ins *ins, unsigned start, unsigned end_lim)
{
    if (e->run_count>=MAX_RUNS || (e->nzcv>0 && ins[start].keep_nzcv)) return 0;
    bool dir_store=false;
    unsigned sz0=0;
    if (!mem_run_op(&ins[start],e->integer_runs,&dir_store,&sz0)) return 0;
    unsigned base=ins[start].addr.base;
    unsigned index=ins[start].addr.index;
    unsigned scale=ins[start].addr.scale;
    bool narrow=ins[start].addr.narrow;
    int64_t disps[16];
    unsigned sizes[16];
    unsigned k=0;
    int64_t min_d=0, max_end=0;
    for (unsigned j=start;j<end_lim && k<16;j++) {
        const Ins *i=&ins[j];
        bool st=false;
        unsigned sz=0;
        if (!mem_run_op(i,e->integer_runs,&st,&sz) || st!=dir_store || i->addr.base!=base ||
            i->addr.index!=index || i->addr.scale!=scale || i->addr.narrow!=narrow)
            break;
        int64_t d=narrow ? (int64_t)(int32_t)i->addr.disp : (int64_t)i->addr.disp;
        int64_t nmin=k ? (d<min_d ? d : min_d) : d;
        int64_t nmax=k ? (d+(int64_t)sz>max_end ? d+(int64_t)sz : max_end) : d+(int64_t)sz;
        if (nmax-nmin>512) break;
        disps[k]=d;
        sizes[k]=sz;
        min_d=nmin;
        max_end=nmax;
        k++;
        if (!dir_store && (i->kind==MOV || i->kind==EXTEND) && (i->dst==base || i->dst==index)) break;
    }
    while (k>=2) {
        min_d=disps[0]; max_end=disps[0]+(int64_t)sizes[0];
        for (unsigned m=1;m<k;m++) {
            if (disps[m]<min_d) min_d=disps[m];
            if (disps[m]+(int64_t)sizes[m]>max_end) max_end=disps[m]+(int64_t)sizes[m];
        }
        bool ok=true;
        for (unsigned m=0;m<k;m++) {
            unsigned off=(unsigned)(disps[m]-min_d);
            if ((off&(sizes[m]-1u))!=0 || (ins[start+m].aligned && (off&15u)!=0)) {
                ok=false;
                break;
            }
        }
        if (ok) break;
        k--;
    }
    if (k<2) return 0;
    unsigned span=(unsigned)(max_end-min_d);
    bool any_aligned=false;
    for (unsigned m=0;m<k;m++) if (ins[start+m].aligned) any_aligned=true;
    bool use_stack_tlb=index==NONE && (base==SP || (base==5 && min_d>=-2048 && max_end<=2048));
    if (use_stack_tlb && k<3) return 0;
    bool ordered=e->ordered && !(use_stack_tlb && (base==SP || e->smp_stack>=2));
    // Shared integer and scalar SSE moves can share the page check, but each
    // access still needs its own acquire/release in program order. LDAPUR
    // and STLUR take signed 9-bit byte offsets and require alignment.
    unsigned alignment=any_aligned ? 16u : 1u;
    if (ordered) {
        for (unsigned m=0;m<k;m++) {
            if ((!e->integer_runs && ins[start+m].kind!=VECTOR) ||
                sizes[m]>8 || disps[m]-min_d>255) return 0;
            if (sizes[m]>alignment) alignment=sizes[m];
        }
    }
    Address base_a={.base=base,.index=index,.scale=scale,.disp=(uint64_t)min_d,.gs=false,.narrow=narrow};
    effective(e,&base_a);
    unsigned br_idx2=0;
    if (alignment>1) {
        word(e,0xf240005fu | ((__builtin_ctz(alignment)-1u)<<10)); // tst x2,#(alignment-1)
        br_idx2=e->len;
        word(e,0x54000001); // b.ne fallback
    }
    if (use_stack_tlb) {
        word(e,0xcb05004b); // sub x11,x2,x5
    } else {
        word(e,0xd34c5c49); // ubfx x9,x2,#12,#12
        word(e,dir_store ? 0x8b0911c9 : 0x8b0911a9); // add x9,x14/x13,x9,lsl #4
        word(e,0xa940012a); // ldp x10,x0,[x9]
        word(e,0xcb0a004b); // sub x11,x2,x10
    }
    word(e,0xf100017f | ((4096u-span)<<10)); // cmp x11,#(4096-span)
    unsigned br_idx=e->len;
    word(e,0x54000008); // b.hi fallback
    word(e,use_stack_tlb ? 0x8b0b00c9u : 0x8b0b0009u); // add x9,x6/x0,x11
    for (unsigned m=0;m<k;m++) {
        const Ins *i=&ins[start+m];
        unsigned off=(unsigned)(disps[m]-min_d);
        if (ordered && i->kind!=VECTOR) {
            // x9 holds the validated host address for the whole run. Keep
            // RAX..RDI in their resident registers and use x2 for R8..R15.
            unsigned slot=dir_store ? i->src : i->dst;
            unsigned reg;
            if (dir_store && slot==NONE) {
                reg=i->imm ? 2 : 31;
                if (i->imm) literal(e,reg,i->imm);
            } else reg=memory_gpr(e,slot,dir_store,sizes[m]);
            unsigned scale=__builtin_ctz(sizes[m]);
            word(e,(dir_store ? 0x19000120u : 0x19400120u) | (scale<<30) | (off<<12) | reg);
            if (i->kind==EXTEND)
                word(e,(i->width==8 ? 0x93400000u : 0x13000000u) |
                       ((i->read*8u-1u)<<10) | (reg<<5) | reg);
            if (!dir_store) finish_gpr_load(e,slot);
        } else if (ordered) {
            unsigned vr=16u+(dir_store ? i->src : i->dst);
            uint32_t sz=sizes[m]==8 ? 0xc0000000u : 0x80000000u;
            if (dir_store) word(e,(sizes[m]==8 ? 0x9e660002u : 0x1e260002u) | (vr<<5)); // fmov x2,dN or w2,sN
            word(e,sz | (dir_store ? 0x19000122u : 0x19400122u) | (off<<12)); // [x9,#off]
            if (!dir_store) word(e,(sizes[m]==8 ? 0x9e670040u : 0x1e270040u) | vr); // clear upper lanes
        } else if (i->kind==MOV) {
            if (dir_store) {
                bool imm0=i->src==NONE && (i->width==8 ? i->imm==0 : i->width==4 ? (uint32_t)i->imm==0 : false);
                if ((i->width==4 || i->width==8) && (i->src<8 || imm0) && m+1<k &&
                    ins[start+m+1].kind==MOV && ins[start+m+1].width==i->width &&
                    disps[m+1]==disps[m]+(int64_t)i->width &&
                    (off<(i->width==4 ? 256u : 512u))) {
                    const Ins *i2=&ins[start+m+1];
                    bool imm0_2=i2->src==NONE && (i2->width==8 ? i2->imm==0 : (uint32_t)i2->imm==0);
                    if (i2->src<8 || imm0_2) {
                        unsigned r1=i->src<8 ? 21u+i->src : 31u;
                        unsigned r2=i2->src<8 ? 21u+i2->src : 31u;
                        uint32_t op=i->width==8 ? 0xa9000120u : 0x29000120u;
                        unsigned sh=i->width==8 ? 3u : 2u;
                        word(e,op | ((off>>sh)<<15) | (r2<<10) | r1);
                        m++;
                        continue;
                    }
                }
                if (i->src==NONE) {
                    uint64_t imm=i->width==8 ? i->imm : i->width==4 ? (uint32_t)i->imm :
                                 i->width==2 ? (uint16_t)i->imm : (uint8_t)i->imm;
                    if (imm==0) transfer(e,true,31,9,off,i->width);
                    else { literal(e,3,imm); transfer(e,true,3,9,off,i->width); }
                } else {
                    unsigned reg=memory_gpr(e,i->src,true,i->width);
                    transfer(e,true,reg,9,off,i->width);
                }
            } else {
                if ((i->read==4 || i->read==8) && m+1<k && ins[start+m+1].kind==MOV &&
                    i->dst<8 && ins[start+m+1].dst<8 &&
                    ins[start+m+1].read==i->read && disps[m+1]==disps[m]+(int64_t)i->read &&
                    ins[start+m+1].dst!=i->dst && (off<(i->read==4 ? 256u : 512u))) {
                    uint32_t op=i->read==8 ? 0xa9400120u : 0x29400120u;
                    unsigned sh=i->read==8 ? 3u : 2u;
                    word(e,op | ((off>>sh)<<15) | ((21u+ins[start+m+1].dst)<<10) | (21u+i->dst));
                    m++;
                    continue;
                }
                unsigned reg=memory_gpr(e,i->dst,false,i->read);
                transfer(e,false,reg,9,off,i->read);
                finish_gpr_load(e,i->dst);
            }
        } else if (i->kind==EXTEND) {
            uint32_t eop=i->read==4 ? (0xb9800120u | ((off>>2)<<10)) :
                         i->read==2 ? ((i->width==8 ? 0x79800120u : 0x79c00120u) | ((off>>1)<<10)) :
                                      ((i->width==8 ? 0x39800120u : 0x39c00120u) | (off<<10));
            word(e,eop | memory_gpr(e,i->dst,false,i->read));
            finish_gpr_load(e,i->dst);
        } else {
            unsigned vr=16u+(dir_store ? i->src : i->dst);
            if (i->width==16 && m+1<k && ins[start+m+1].kind==VECTOR && ins[start+m+1].width==16 &&
                disps[m+1]==disps[m]+16) {
                unsigned vr2=16u+(dir_store ? ins[start+m+1].src : ins[start+m+1].dst);
                if (dir_store || vr!=vr2) {
                    word(e,(dir_store ? 0xad000120u : 0xad400120u) | ((off>>4)<<15) | (vr2<<10) | vr);
                    m++;
                    continue;
                }
            }
            uint32_t vop=i->width==4 ? ((dir_store ? 0xbd000120u : 0xbd400120u) | ((off>>2)<<10)) :
                         i->width==8 ? ((dir_store ? 0xfd000120u : 0xfd400120u) | ((off>>3)<<10)) :
                                       ((dir_store ? 0x3d800120u : 0x3dc00120u) | ((off>>4)<<10));
            word(e,vop | vr);
        }
    }
    e->runs[e->run_count++]=(RunFallback){
        .start=(uint8_t)start,.end=(uint8_t)(start+k),
        .br_idx=(uint16_t)br_idx,.br_idx2=(uint16_t)br_idx2,.resume_idx=(uint16_t)e->len
    };
    return k;
}

// Keep dependent scalar results in v0..v7. Every operation after the
// first consumes the previous result and propagates NaNs. Thus a single
// unordered check covers the chain. No XMM write precedes that check:
// on a NaN the regular emit_one path replays up to the exact retry PC.
static unsigned scalar_run(Emit *e, const Ins *ins, unsigned start, unsigned end_lim)
{
    if (e->run_count>=MAX_RUNS || start+1>=end_lim) return 0;
    const Ins *first=&ins[start];
    unsigned width=first->lanes==CAST_FP ? 12-first->width : first->width;
    if (width!=4 && width!=8) return 0;
    unsigned count=0;
    for (; count<8 && start+count<end_lim; count++) {
        const Ins *i=first+count;
        if (i->kind!=VECTOR || i->load || i->store || !i->neon) break;
        if (!count && i->lanes==CAST_FP) continue;
        if (i->lanes!=SIMPLE || i->width!=width || !binary_fp_op(i->fp&0x1ff)) break;
        if (count && i->dst!=i[-1].dst && i->src!=i[-1].dst) break;
    }
    if (count<2) return 0;
    unsigned reg[16];
    for (unsigned k=0;k<16;k++) reg[k]=16+k;
    for (unsigned k=0;k<count;k++) {
        const Ins *i=first+k;
        if (i->lanes==CAST_FP)
            word(e,(i->neon&~0x3e0u) | (reg[i->src]<<5));
        else
            word(e,(i->neon&~0x001f03e0u) | (reg[i->src]<<16) | (reg[i->dst]<<5) | k);
        reg[i->dst]=k;
    }
    unsigned last=count-1;
    word(e,(width==4 ? 0x1e202000u : 0x1e602000u) | (last<<16) | (last<<5));
    unsigned retry=e->len;
    word(e,0x54000006); // b.vs replay
    for (unsigned k=0;k<count;k++) {
        unsigned dst=first[k].dst;
        if (reg[dst]==k) xmm_write_scalar(e,dst,k,width);
    }
    e->runs[e->run_count++]=(RunFallback){
        .start=start,.end=start+count,.br_idx=retry,.resume_idx=e->len
    };
    return count;
}

static void emit_cmp_test_only(Emit *e, const Ins *i, unsigned jcc_cc)
{
    unsigned w=i->width;
    if (i->kind==TEST && w<4) {
        if (i->dst>=HIGH_BYTE) {
            unsigned r=21u+(i->dst-HIGH_BYTE);
            uint32_t mask=(i->src==i->dst) ? 0xff00u : (((uint32_t)(uint8_t)i->imm)<<8);
            literal(e,2,mask);
            word(e,0x6a02001fu | (r<<5)); // tst w(r),w2
        } else {
            unsigned dr=21u+i->dst;
            if (i->src==i->dst) {
                word(e,(w==1 ? 0x72001c1fu : 0x72003c1fu) | (dr<<5)); // tst w(dr),#0xff/#0xffff
            } else {
                literal(e,2,w==1 ? (uint8_t)i->imm : (uint16_t)i->imm);
                word(e,0x6a02001fu | (dr<<5)); // tst w(dr),w2
            }
        }
        e->nzcv=5;
        return;
    }
    unsigned dr=21+i->dst;
    uint32_t sf=w==8 ? 0x80000000u : 0;
    bool nz_only=(jcc_cc==4 || jcc_cc==5 || jcc_cc==8 || jcc_cc==9);
    if (i->kind==TEST) {
        if (i->src==i->dst) word(e,sf | 0x7100001fu | (dr<<5)); // cmp x/w(dr),#0 (sets N,Z,C=1,V=0)
        else if (i->src<8) {
            if (nz_only) word(e,sf | 0x6a00001fu | ((21u+i->src)<<16) | (dr<<5)); // tst x/w(dr),x/w(sr)
            else {
                word(e,sf | 0x0a000003u | ((21u+i->src)<<16) | (dr<<5)); // and x/w3,x/w(dr),x/w(sr)
                word(e,sf | 0x7100007fu); // cmp x/w3,#0 (sets N,Z,C=1,V=0)
            }
        } else {
            literal(e,2,w==4 ? (uint32_t)i->imm : i->imm);
            if (nz_only) word(e,sf | 0x6a02001fu | (dr<<5)); // tst x/w(dr),x/w2
            else {
                word(e,sf | 0x0a020003u | (dr<<5)); // and x/w3,x/w(dr),x/w2
                word(e,sf | 0x7100007fu); // cmp x/w3,#0
            }
        }
    } else {
        if (i->src<8) word(e,sf | 0x6b00001fu | ((21u+i->src)<<16) | (dr<<5)); // cmp x/w(dr),x/w(sr)
        else {
            uint64_t imm=w==4 ? (uint32_t)i->imm : i->imm;
            if (imm<4096) word(e,sf | 0x7100001fu | ((uint32_t)imm<<10) | (dr<<5)); // cmp x/w(dr),#imm
            else {
                literal(e,2,imm);
                word(e,sf | 0x6b02001fu | (dr<<5)); // cmp x/w(dr),x/w2
            }
        }
    }
    e->nzcv=1;
}

static void emit_cmp_test_lazy(Emit *e, const Ins *i)
{
    unsigned w=i->width, wc=(unsigned)__builtin_ctz(w);
    if (i->kind==TEST && w<4) {
        get(e,1,i->dst,w);
        if (i->src==i->dst) {
            emit_lazy_res_op(e,1,1u,wc);
        } else {
            unsigned rd=e->hvf ? 29u : 3u;
            literal(e,2,w==1 ? (uint8_t)i->imm : (uint16_t)i->imm);
            word(e,0x0a020020u | rd); // and w(rd),w1,w2
            emit_lazy_res_op(e,rd,1u,wc);
        }
        return;
    }
    unsigned dr=21+i->dst;
    uint32_t sf=w==8 ? 0x80000000u : 0;
    if (i->kind==TEST) {
        if (i->src==i->dst) {
            emit_lazy_res_op(e,dr,1u,wc);
        } else if (i->src<8) {
            unsigned rd=e->hvf ? 29u : 3u;
            word(e,sf | 0x0a000000u | ((21u+i->src)<<16) | (dr<<5) | rd); // and x/w(rd),x/w(dr),x/w(sr)
            emit_lazy_res_op(e,rd,1u,wc);
        } else {
            unsigned rd=e->hvf ? 29u : 3u;
            literal(e,2,w==4 ? (uint32_t)i->imm : i->imm);
            word(e,sf | 0x0a020000u | (dr<<5) | rd); // and x/w(rd),x/w(dr),x/w2
            emit_lazy_res_op(e,rd,1u,wc);
        }
    } else if (i->src<8) {
        unsigned sr=21+i->src, rd=e->hvf ? 29u : 3u;
        emit_lazy_ab(e,dr,sr);
        word(e,sf | 0x4b000000u | (sr<<16) | (dr<<5) | rd); // sub x/w(rd),x/w(dr),x/w(sr)
        emit_lazy_res_op(e,rd,3u,wc);
    } else {
        uint64_t imm=w==4 ? (uint32_t)i->imm : i->imm;
        if (imm==0) {
            emit_lazy_ab(e,dr,31);
            emit_lazy_res_op(e,dr,3u,wc);
        } else {
            unsigned imm_reg=e->hvf ? 14u : 2u, rd=e->hvf ? 29u : 3u;
            literal(e,imm_reg,imm);
            if (e->hvf) mov(e,13,dr);
            else word(e,0xa9050a80u | dr); // stp x(dr),x2,[x20,#80]
            word(e,sf | 0x4b000000u | (imm_reg<<16) | (dr<<5) | rd); // sub x/w(rd),x/w(dr),x/w(imm)
            emit_lazy_res_op(e,rd,3u,wc);
        }
    }
}

static void emit_block(X86DBT *c, Block *b, const uint8_t *code, unsigned available, const uint8_t *watch, bool allow_direct, bool is_main)
{
    unsigned room=4096-(b->pc&4095);
    unsigned max_count=MAX_INS;
    bool wide=(b->flags&BF_WIDE)!=0, recovery=(b->flags&BF_RECOVERY)!=0;
retry_emit:
    b->flags=(wide ? BF_WIDE : 0) | (recovery ? BF_RECOVERY : 0);
    b->heat&=~HEAT_STORE;
    b->device_reg=0;
    Reader r={.p=code,.end=available<MAX_BYTES ? available : MAX_BYTES};
    Ins ins[MAX_INS];
    unsigned count=0, length=0, max_fwd_pos=0;
    bool has_store_or_loop=false;
    unsigned lim_end=room<MAX_BYTES ? room : MAX_BYTES;
    uint64_t pc_base=wide ? b->pc : (uint32_t)b->pc;
    while (count<max_count && r.pos<r.end) {
        // Only the first instruction may straddle a fetch page. Fetch
        // the next page normally before running any following instruction.
        if (count && r.pos>=room) break;
        if (count && watch && watch[(uint16_t)(b->pc+r.pos)]) break;
        if (count && r.end>room) r.end=room;
        Ins *i=&ins[count];
        if (!decode(&r,b->pc,wide,i)) break;
        if (count && count+1==max_count && !recovery &&
            (i->kind==CMP || i->kind==TEST || (i->kind==VECTOR && i->lanes==FP_COMPARE))) {
            r.pos=length;
            break;
        }
        if (c->smp && i->locked && (i->kind==ADC || i->kind==SBB)) {
            r.pos=length;
            break;
        }
        if (recovery && i->fp) i->kind=FP_HELPER;
        if (!c->fast_x87 && i->kind==X87_ARITH && (((i->imm>>3)&7)>=6)) i->kind=X87_OP;
        bool x87_write=i->kind==X87_OP && i->load && ((i->imm>>8)==0xd9 || (i->imm>>8)==0xdd) && ((i->imm>>3)&7)>=6;
        bool fx_ctrl=i->kind==FX_MEMORY && i->imm!=3; // FXSAVE/FXRSTOR/LDMXCSR keep boundary; STMXCSR chains!
        bool state=i->kind==PORT_IO || i->kind==SEG_LOAD || fx_ctrl || i->kind==MSR ||
                   i->kind==TABLE_LOAD || i->kind==CPU_ID || i->kind==MONITOR_WAIT ||
                   i->kind==INVALIDATE_CACHE;
        bool single_only=i->kind==PUSH_MEMORY || i->kind==FP_HELPER || (i->kind==X87_OP && i->load && !is_x87_cw(i)) ||
                         x87_write || i->kind==FX_MEMORY;
        if (i->kind==POP_MEMORY || (count && (state || single_only || i->kind>=SOFTWARE_INT))) break;
        if (!count) {
            if (i->kind==INVERT) b->flags|=BF_INVERT;
            if (i->kind==X87_OP && i->imm==0x9b) b->flags|=BF_FWAIT;
            if ((i->kind==FX_MEMORY && i->imm!=7) || i->kind==X87_REG ||
                (i->kind==X87_OP && i->imm!=0x9b) || i->kind==X87_TRANSFER || i->kind==X87_ARITH) b->flags|=BF_LAZY;
            if (i->kind==VECTOR) b->flags|=BF_VECTOR_ACCESS;
            if (i->load && i->store) b->flags|=BF_RMW;
            if (i->load && !i->store && (i->kind==MOV || i->kind==EXTEND || i->kind<=TEST || i->kind==MUL_PAIR || i->kind==IMUL_PAIR)) b->flags|=BF_SPECIAL_READ;
            if (i->kind==MOV && i->store && !i->load) b->flags|=BF_SPECIAL_STORE;
            if (i->kind==MONITOR_WAIT || (recovery &&
                (i->kind==MOV || i->kind==LEA || i->kind==JCC || i->kind==IMUL || i->kind<=TEST))) b->flags|=BF_MONITOR;
            if ((i->kind==SEG_LOAD && i->imm!=2) || i->kind==SYSEXIT32 || i->kind==SOFTWARE_INT) b->flags|=BF_SHADOW_SAFE;
            if (i->kind==SEG_LOAD || i->kind==TABLE_LOAD || i->kind==MSR ||
                i->kind==CONTROL_READ || i->kind==CONTROL_WRITE || i->kind==FAR_RETURN ||
                i->kind==MOV || i->kind==PUSH || i->kind==CALL || i->kind==OR || i->kind==XOR) b->flags|=BF_BOOT_OK;
        }
        bool priv_boundary=i->kind==CLTS || i->kind==CONTROL_WRITE || i->kind==ENABLE_IRQ;
        if (priv_boundary) b->flags|=BF_IRQ_BOUNDARY;
        if (i->kind==DESCRIPTOR || i->kind==SYSENTER32) b->flags|=BF_USER_ONLY;
        if (i->kind==PORT_IO || i->kind==FAR_RETURN || i->kind==TABLE_LOAD || i->kind==MONITOR_WAIT ||
            i->kind==INVALIDATE_CACHE || i->kind==SYSRET64 || i->kind==SYSEXIT32 || i->kind==IRET64 ||
            i->kind==MSR || priv_boundary || i->kind==CONTROL_READ || i->kind==SWAP_GS || (i->kind==CLEAR_FLAG && i->imm==512))
            b->flags|=BF_KERNEL;
        if (state || (i->kind>=SOFTWARE_INT && i->kind<COPY)) b->flags|=BF_IRQ_BOUNDARY;
        // LTR marks the descriptor busy, in memory. No translation depends on
        // the tables: LGDT, LIDT and LLDT, which the kernel uses at thread
        // switches, change nothing here.
        if (i->kind==TABLE_LOAD && i->imm==3) b->flags|=BF_FLUSH_AFTER;
        // OUT DX may move a device's memory (see port_flushes).
        if (i->kind==PORT_IO && (i->imm&8) && !(i->imm&16)) {
            b->flags|=BF_FLUSH_AFTER;
            b->device_reg=PORT_BLOCK;
        }
        if (i->kind==POPFLAGS) b->flags|=BF_SHADOW_BLOCK;
        if (is_simd(i) || i->kind==FP_HELPER) b->flags|=BF_SIMD;
        if (is_mmx_convert(i)) b->flags|=BF_SCALAR|BF_MATH;
        if (i->kind==VECTOR && i->lanes!=PACK_RECIP && (i->width<16 || i->lanes==PACK_MATH || i->lanes==PACK_SELECT || i->lanes==PACK_CAST)) {
            b->flags|=BF_SCALAR;
            if (i->neon) b->flags|=BF_MATH;
        }
        if (i->kind==RDTSC) b->flags|=BF_TIMESTAMP;
        if (i->store || i->kind==PUSH_MEMORY || i->kind==FX_MEMORY || i->kind==X87_OP ||
            i->kind>=COPY || ((i->kind==JMP || i->kind==JCC || i->kind==CALL) && i->imm==b->pc))
            has_store_or_loop=true;
        if (!recovery && i->kind==JCC && i->imm>pc_base+r.pos && i->imm-pc_base<lim_end) {
            unsigned tpos=(unsigned)(i->imm-pc_base);
            if (tpos>max_fwd_pos) max_fwd_pos=tpos;
        }
        b->data->offsets[count++]=length;
        length=r.pos;
        if (recovery) break;
        // Normal stores use the write-TLB which excludes ROLE_CODE and ROLE_PT,
        // so stores do not need to terminate the block.
        bool fold_jmp=!recovery && i->kind==JMP && r.pos<max_fwd_pos;
        if ((b->flags&BF_IRQ_BOUNDARY) || single_only || (i->kind>=CALL && i->kind!=JCC && !fold_jmp)) break;
    }
    if (!count) {
        if (recovery && r.failed && available<15) b->len=available;
        return;
    }
    // Only the first instruction can retry a device access at the current
    // architectural tick. Cache its register, never the device address.
    if ((ins[0].kind==MOV &&
         ((ins[0].load && ins[0].width>=4 && ins[0].read==ins[0].width && ins[0].dst<16) ||
          (ins[0].store && !ins[0].load && (ins[0].src<16 || (ins[0].src==NONE && ins[0].imm==0))))) ||
        (ins[0].kind==VECTOR && ins[0].lanes==SIMPLE && !ins[0].neon &&
         (ins[0].width==4 || ins[0].width==8 || ins[0].width==16) &&
         ((ins[0].load && !ins[0].store && ins[0].dst<16) ||
          (ins[0].store && !ins[0].load && ins[0].src<16)))) {
        bool narrow_dev=ins[0].kind==MOV && ins[0].width<4;
        unsigned enc=narrow_dev ? ins[0].width : (ins[0].width==16 ? 3u : (ins[0].width>>2));
        b->flags|=(enc<<BF_DEVW_SHIFT) | (ins[0].store ? BF_DEV_STORE : 0);
        unsigned reg=(ins[0].store && ins[0].src==NONE) ? 0x10u : (ins[0].store ? ins[0].src : ins[0].dst);
        b->device_reg=(uint8_t)(reg | (narrow_dev ? 0x20u : 0u));
    }
    // Resolve intra-block forward JCC/JMP targets to avoid L1/L2 dispatch + indirect br!
    uint8_t fwd_target[MAX_INS]={0};
    bool is_label[MAX_INS]={false};
    unsigned ins_pos[MAX_INS]={0};
    if (!recovery) {
        for (unsigned j=0;j+1<count;j++) {
            if ((ins[j].kind!=JCC && ins[j].kind!=JMP) || (watch && watch[(uint16_t)ins[j].imm])) continue;
            for (unsigned t=j+1;t<count;t++) {
                uint64_t tpc=(b->flags&BF_WIDE) ? b->pc+b->data->offsets[t] :
                             (uint32_t)(b->pc+b->data->offsets[t]);
                if (ins[j].imm==tpc) {
                    fwd_target[j]=(uint8_t)t;
                    is_label[t]=true;
                    break;
                }
            }
        }
        // Trim any unreachable tail after an unconditional JMP that has no incoming label.
        for (unsigned j=0;j+1<count;j++) {
            if (ins[j].kind!=JMP) continue;
            bool reachable=false;
            for (unsigned t=j+1;t<count;t++) if (is_label[t]) { reachable=true; break; }
            if (!reachable) {
                length=b->data->offsets[j+1];
                count=j+1;
                break;
            }
        }
    }
    // Drop overwritten flag calculations only if there is no observable
    // intermediate exit (including a RAM translation miss). Also track
    // whether a later JCC/SET/CMOV in this block wants live ARM64 NZCV.
    bool live=true, live_cf=true, want_nzcv=false;
    bool live_before[MAX_INS]={false}, live_after[MAX_INS]={false};
    bool live_cf_before[MAX_INS]={false};
    for (unsigned j=count;j--;) {
        Ins *i=&ins[j];
        if (is_label[j]) { live=true; live_cf=true; want_nzcv=false; }
        live_after[j]=live;
        i->keep_nzcv=want_nzcv;
        i->keep_cf=live_cf;
        if (i->kind==JCC || i->kind==SET || i->kind==CMOV ||
            ((i->kind==ADC || i->kind==SBB) && i->width>=4 && !i->load && !i->store) ||
            ((i->kind==INC || i->kind==DEC) && live_cf && !i->load && !i->store))
            want_nzcv=true;
        else if (i->kind<=ROR || i->kind==NEG || i->kind==CMPXCHG || i->kind==XADD ||
                 i->kind==IMUL || i->kind==BIT || i->kind==BSF || i->kind==BSR ||
                 i->kind==SHRD || i->kind==SHLD || i->kind==POPFLAGS || i->kind==JMP ||
                 i->kind==CALL || i->kind==RET || (i->kind==VECTOR && i->lanes==FP_COMPARE))
            want_nzcv=false;
        if (i->kind<=ROR) {
            i->preserve=live;
            bool nz_shift=!i->variable && (i->imm&(i->width==8 ? 63u : 31u))!=0;
            if (i->kind==ADC || i->kind==SBB) {
                live=true; live_cf=true;
            } else if (i->kind==INC || i->kind==DEC) {
                if (!live_cf) live=false;
            } else if (i->kind==ROL || i->kind==ROR) {
                if (nz_shift) live_cf=false;
            } else if (i->kind>=SHL && i->kind<=SAR) {
                if (nz_shift) { live=false; live_cf=false; }
            } else {
                live=false; live_cf=false;
            }
        }
        if (i->kind==NEG) { i->preserve=live; live=false; live_cf=false; }
        if (i->kind==IMUL) { i->preserve=live; }
        if (i->kind==VECTOR && i->lanes==FP_COMPARE) { i->preserve=live; }
        if (i->kind==VECTOR && (i->width<16 || i->lanes==PACK_MATH || i->lanes==PACK_SELECT || i->lanes==PACK_CAST) && i->neon) { live=true; live_cf=true; }
        if (i->kind==DIV32 || i->kind==IDIV32 || i->kind==DIV_WIDE) { live=true; live_cf=true; }
        if (i->load || i->store || (i->kind==VECTOR && i->lanes==ROUND_FP) || i->kind==CONTROL_WRITE || i->kind==MMX || i->kind==X87_REG || i->kind==X87_OP || i->kind==X87_ARITH || i->kind==INDIRECT || i->kind==JMP || i->kind==PUSHFLAGS || i->kind==CALL || i->kind==RET) {
            live=true; live_cf=true;
        }
        if (i->kind==SET || i->kind==CMOV) {
            live=true;
            if (i->cc==2 || i->cc==3 || i->cc==6 || i->cc==7) live_cf=true;
        }
        if (i->kind==JCC) {
            live=true;
            if (!fwd_target[j] || live_cf_before[fwd_target[j]] || i->cc==2 || i->cc==3 || i->cc==6 || i->cc==7) live_cf=true;
        }
        live_before[j]=live;
        live_cf_before[j]=live_cf;
    }
    Emit e={
        .block_count=count,
        .recovery=recovery,
        .allow_direct=allow_direct && !recovery && length<=room && c->used+MAX_WORDS<=ARENA_WORDS && c->cur && c->cur->valid_tag!=0,
        .direct_vtag=(allow_direct && c->cur) ? c->cur->valid_tag : 0,
        .direct_l2=(allow_direct && c->cur) ? &c->cur->l2_jc : NULL,
        .arena_base=c->arena,
        .fast_x87=c->fast_x87 && !recovery,
        .smp=c->smp,
        .smp_stack=c->smp ? c->smp_stack : 0,
        .integer_runs=c->integer_runs,
        .ordered=c->smp && c->smp_order
    };
    if (ins[0].kind>=COPY) {
        unsigned width=ins[0].width;
        if (is_main && !recovery && !watch && !ins[0].cc &&
            (ins[0].kind==COPY || ins[0].kind==FILL)) {
            // Inline chainable ARM64 REP STOS / REP MOVS fast path (eliminates C exit + run_string!).
            bool is_copy=ins[0].kind==COPY;
            unsigned shift=(unsigned)__builtin_ctz(width);
            uint64_t next_pc=wide ? b->pc+length : (uint32_t)(b->pc+length);
            unsigned slow_br[8]={0}, nslow=0;
            transfer(&e,false,9,19,offsetof(X86System,frame.rflags),8);
            slow_br[nslow++]=e.len;
            word(&e,0x37500009); // tbnz w9,#10,slow_rep (DF=1)
            word(&e,wide ? 0xaa1603e2u : 0x2a1603e2u); // mov x/w2,x/w22 (count)
            unsigned nz_br=e.len;
            word(&e,0xb5000002); // cbnz x2,non_zero
            // count == 0: retire 1 step and chain to next_pc!
            word(&e,0xf100058c); // subs x12,x12,#1
            unsigned bud0_br=e.len;
            word(&e,0x5400000b); // b.lt exit_budget_0
            emit_const_dispatch(&e,next_pc);
            // non_zero:
            if (!e.overflow) e.words[nz_br]|=(e.len-nz_br)<<5;
            if (c->smp) word(&e,0xd5033bbfu); // dmb ish before REP loop
            word(&e,0xeb02019f); // cmp x12,x2
            slow_br[nslow++]=e.len;
            word(&e,0x5400000b); // b.lt slow_rep (count > budget)
            word(&e,0xf140045f); // cmp x2,#4096
            slow_br[nslow++]=e.len;
            word(&e,0x54000008); // b.hi slow_rep
            if (shift) word(&e,0xd3400043u | (((64u-shift)&63u)<<16) | ((63u-shift)<<10)); // lsl x3,x2,#shift
            else mov(&e,3,2);
            // Check dst (EDI/RDI = x28) in write_tlb (x14) within single 4 KiB page!
            word(&e,wide ? 0xaa1c03e0u : 0x2a1c03e0u); // mov x/w0,x/w28
            word(&e,0xd34c5c09); // ubfx x9,x0,#12,#12
            word(&e,0x8b0911c9); // add x9,x14,x9,lsl #4
            word(&e,0xa9402d2a); // ldp x10,x11,[x9] (tag, host)
            word(&e,0xcb0a000a); // sub x10,x0,x10
            word(&e,0xf140055f); // cmp x10,#4096
            slow_br[nslow++]=e.len;
            word(&e,0x54000002); // b.hs slow_rep
            word(&e,0x8b030149); // add x9,x10,x3
            word(&e,0xf140053f); // cmp x9,#4096
            slow_br[nslow++]=e.len;
            word(&e,0x54000008); // b.hi slow_rep
            word(&e,0x8b0a0160); // add x0,x11,x10 (host_dst)
            if (is_copy) {
                // Check src (ESI/RSI = x27) in read_tlb (x13) within single 4 KiB page!
                word(&e,wide ? 0xaa1b03e1u : 0x2a1b03e1u); // mov x/w1,x/w27
                word(&e,0xd34c5c29); // ubfx x9,x1,#12,#12
                word(&e,0x8b0911a9); // add x9,x13,x9,lsl #4
                word(&e,0xa9402d2a); // ldp x10,x11,[x9]
                word(&e,0xcb0a002a); // sub x10,x1,x10
                word(&e,0xf140055f); // cmp x10,#4096
                slow_br[nslow++]=e.len;
                word(&e,0x54000002); // b.hs slow_rep
                word(&e,0x8b030149); // add x9,x10,x3
                word(&e,0xf140053f); // cmp x9,#4096
                slow_br[nslow++]=e.len;
                word(&e,0x54000008); // b.hi slow_rep
                word(&e,0x8b0a0161); // add x1,x11,x10 (host_src)
            }
            mov(&e,9,2); // x9 = loop counter
            uint32_t form=(shift<<30) | (width<<12);
            if (!is_copy && width==4) {
                unsigned tail_br=0, done_br=0;
                word(&e,0xf100113f); // cmp x9,#4
                tail_br=e.len;
                word(&e,0x54000003); // b.lo tail4
                word(&e,0x2a1503ea); // mov w10,w21
                word(&e,0xaa0a814a); // orr x10,x10,x10,lsl #32
                unsigned l16=e.len;
                word(&e,0xa881280a); // stp x10,x10,[x0],#16
                word(&e,0xd1001129); // sub x9,x9,#4
                word(&e,0xf100113f); // cmp x9,#4
                word(&e,0x54000002 | (((l16-e.len)&0x7ffffu)<<5)); // b.hs l16
                done_br=e.len;
                word(&e,0xb4000009); // cbz x9,done_loop
                if (!e.overflow) e.words[tail_br]|=(e.len-tail_br)<<5;
                unsigned l4=e.len;
                word(&e,0xb8004415); // str w21,[x0],#4
                word(&e,0xf1000529); // subs x9,x9,#1
                word(&e,0x54000001 | (((l4-e.len)&0x7ffffu)<<5)); // b.ne l4
                if (!e.overflow) e.words[done_br]|=(e.len-done_br)<<5;
            } else if (!is_copy) {
                unsigned lp=e.len;
                word(&e,0x38000415u | form); // str(b/h/w/x) x21,[x0],#w
                word(&e,0xf1000529); // subs x9,x9,#1
                word(&e,0x54000001 | (((lp-e.len)&0x7ffffu)<<5)); // b.ne lp
            } else {
                unsigned lp=e.len;
                word(&e,0x3840042au | form); // ldr(b/h/w/x) x10,[x1],#w
                word(&e,0x3800040au | form); // str(b/h/w/x) x10,[x0],#w
                word(&e,0xf1000529); // subs x9,x9,#1
                word(&e,0x54000001 | (((lp-e.len)&0x7ffffu)<<5)); // b.ne lp
            }
            if (c->smp) word(&e,0xd5033bbfu); // dmb ish after REP loop
            word(&e,0xcb02018c); // sub x12,x12,x2
            if (is_copy) word(&e,wide ? 0x8b03037bu : 0x0b03037bu); // add x/w27,x/w27,x/w3
            word(&e,wide ? 0x8b03039cu : 0x0b03039cu); // add x/w28,x/w28,x/w3
            word(&e,0xd2800016); // movz x22,#0 (RCX/ECX=0)
            emit_const_dispatch(&e,next_pc);
            // exit_budget_0:
            if (!e.overflow) e.words[bud0_br]|=(e.len-bud0_br)<<5;
            word(&e,0x9100058c); // add x12,x12,#1
            literal(&e,2,b->pc);
            emit_tramp(&e,TRAMP_BUDGET,false);
            // slow_rep (exit_reason=2, x12 untouched -> run_blocks dispatches run_string!):
            for (unsigned k=0;k<nslow;k++)
                if (!e.overflow) e.words[slow_br[k]]|=(e.len-slow_br[k])<<5;
            literal(&e,1,0);
            literal(&e,4,0);
            literal(&e,2,b->pc);
            literal(&e,3,(uint64_t)(uintptr_t)b);
            literal(&e,16,0); // w16=0: x12 was NOT pre-decremented!
            emit_tramp(&e,TRAMP_FAIL,false);
            if (!e.overflow) {
                b->flags|=BF_EQUAL;
                if (e.edge_count) b->flags|=BF_DIRECT;
                b->heat|=HEAT_STORE;
                publish(c,b,&e,code,length,1,is_main);
            }
            return;
        }
        uint32_t form=((unsigned)__builtin_ctz(width)<<30) | (width<<12);
        b->flags|=((uint32_t)(__builtin_ctz(width)+1)<<BF_REP_SHIFT);
        if (ins[0].kind<=FILL && ins[0].cc) b->flags|=BF_ONCE;
        if (ins[0].kind==COPY || ins[0].kind==CMPS) b->flags|=BF_COPY;
        if (ins[0].kind==CMPS || ins[0].kind==SCAS) b->flags|=BF_COMPARE;
        if (ins[0].cc) b->flags|=BF_EQUAL;
        if (b->flags&BF_COPY) word(&e,0x38400423 | form);
        if (b->flags&BF_COMPARE) {
            // Return the unused budget and the operands of the last CMP.
            word(&e,0x38400405 | form);
            word(&e,0xeb05007f); // cmp x3,x5
            word(&e,0xd1000442); // sub x2,x2,#1
            word(&e,(b->flags&BF_EQUAL) ? 0x54000041 : 0x54000040);
            word(&e,(b->flags&BF_COPY) ? 0xb5ffff62 : 0xb5ffff82); // cbnz x2,loop
            word(&e,0xa9001483); // stp x3,x5,[x4]
            mov(&e,0,2);
        } else {
            word(&e,0x38000403 | form);
            word(&e,0xf1000442);
            word(&e,(b->flags&BF_COPY) ? 0x54ffffa1 : 0x54ffffc1);
        }
        word(&e,0xd65f03c0);
        publish(c,b,&e,code,length,count,is_main);
        return;
    }
    // Persistent JIT block entry: check remaining budget (x12) before mutating state.
    unsigned block_start=e.len;
    unsigned budget_br=0;
    e.cold_unaligned=c->cold_unaligned && !recovery;
    e.direct_lea=c->direct_lea;
    bool can_chain=!recovery && !(b->flags&(BF_IRQ_BOUNDARY|BF_MONITOR));
    bool watched_self=watch && watch[(uint16_t)b->pc];
    if (!recovery) {
        word(&e,0xf100018c | (count<<10)); // subs x12,x12,#count (eliminates sub at block exit!)
        budget_br=e.len;
        word(&e,0x5400000b); // b.lt exit_budget
    }
    // Keep the fallthrough inside this page-local block. Taken branches
    // leave through a stub or loop directly back to block_start.
    bool terminal_jcc_loop=can_chain && !watched_self && ins[count-1].kind==JCC &&
                           ins[count-1].imm==b->pc;
    // Detect CMP/TEST/FP_COMPARE + JCC pairs where flag stores can be skipped or deferred to cold taken stub!
    uint8_t defer_cmp[MAX_INS]={0}; // 1=skip CMP/TEST, 2=defer CMP/TEST, 3=defer FP_COMPARE to taken[j+1]
    if (!recovery) {
        for (unsigned j=0;j+1<count;j++) {
            Ins *ci=&ins[j];
            const Ins *ji=&ins[j+1];
            if ((ji->kind==SET || ji->kind==CMOV) && !ji->load && !ji->store && !is_label[j+1] && !live_after[j+1]) {
                if (ci->kind==VECTOR && ci->lanes==FP_COMPARE && arm_cond(ji->cc,4)>=0)
                    ci->preserve=false;
                else if ((ci->kind==CMP || ci->kind==TEST) && !ci->load && !ci->store && arm_cond(ji->cc,1)>=0 &&
                         ci->width>=4 && ci->dst<8 && (ci->src<8 || ci->src==NONE))
                    defer_cmp[j]=1;
                continue;
            }
            if (ji->kind!=JCC || is_label[j+1]) continue;
            if (ci->kind==VECTOR && ci->lanes==FP_COMPARE && arm_cond(ji->cc,4)>=0) {
                if (fwd_target[j+1]) {
                    if (!live_after[j+1] && !live_before[fwd_target[j+1]]) ci->preserve=false;
                } else if (!live_after[j+1] && !(terminal_jcc_loop && j+1==count-1)) {
                    ci->preserve=false;
                    defer_cmp[j]=3;
                }
                continue;
            }
            if ((ci->kind!=CMP && ci->kind!=TEST) || ci->store || arm_cond(ji->cc,1)<0) continue;
            if (ci->load) {
                bool ok_mem_cmp=ci->read==ci->width && (
                    (ci->dst<8 && ci->width>=4) ||
                    (ci->dst==NONE && (ci->width==4 || ci->width==8 || ci->width==1) &&
                     (ci->src<8 || ci->src==NONE)));
                if (ok_mem_cmp && fwd_target[j+1] && !live_after[j+1] && !live_before[fwd_target[j+1]])
                    ci->preserve=false;
                continue;
            }
            bool ok_narrow_test=ci->kind==TEST && ci->width<4 && (ji->cc==4 || ji->cc==5) &&
                                (ci->dst<8 || ci->dst>=HIGH_BYTE) &&
                                (ci->src==NONE || ci->src==ci->dst);
            if (!ok_narrow_test && (ci->width<4 || ci->dst>=8 || (ci->src>=8 && ci->src!=NONE))) continue;
            if (fwd_target[j+1]) {
                if (!live_after[j+1] && !live_before[fwd_target[j+1]]) defer_cmp[j]=1;
            } else if (!live_after[j+1] && !(terminal_jcc_loop && j+1==count-1)) {
                defer_cmp[j]=2;
            }
        }
    }
    for (unsigned j=0;j<count;j++) {
        ins_pos[j]=e.len;
        if (is_label[j]) { e.nzcv=0; e.flags_clean=false; e.tlb_live=0; e.xmm_z64=0; e.xmm_z32=0; e.mmx_run=0; }
        if (defer_cmp[j]==1 || defer_cmp[j]==2) {
            emit_cmp_test_only(&e,&ins[j],ins[j+1].cc);
            continue;
        }
        e.plain=false;
        e.vec_ordered=false;
        if (!recovery && (c->pin_gprs || c->scalar_chains || !e.ordered || e.smp_stack)) {
            unsigned end_lim=count;
            for (unsigned k=j+1;k<count;k++) if (is_label[k]) { end_lim=k; break; }
            if (wide && c->pin_gprs) {
                unsigned run=pin_run(&e,ins,j,end_lim);
                if (run) { j+=run-1; continue; }
            }
            unsigned group=0;
            if (c->scalar_chains && ins[j].kind==VECTOR && !ins[j].load && ins[j].neon) {
                group=scalar_run(&e,ins,j,end_lim);
            } else if (!e.ordered || e.smp_stack) {
                // Shared runs retain their individual ordered accesses.
                if (!e.ordered && wide && ins[j].kind==MOV && ins[j].load && ins[j].read==1)
                    group=byte_run(&e,ins,j,end_lim);
                if (!group) group=push_run(&e,ins,j,end_lim);
                if (!group) group=pop_run(&e,ins,j,end_lim);
                if (!group) group=mem_run(&e,ins,j,end_lim);
            }
            if (group) { e.nzcv=0; e.tlb_live=0; e.xmm_z64=0; e.xmm_z32=0; j+=group-1; continue; }
        }
        if (ins[j].kind==JMP && j+1<count) {
            if (fwd_target[j]) {
                unsigned skipped=fwd_target[j]-(j+1);
                if (skipped) word(&e,0x9100018c | (skipped<<10)); // add x12,x12,#skipped
                e.taken[j]=e.len;
                word(&e,0x14000000); // b ins_pos[t] (patched below)
            } else {
                unsigned rem=count-(j+1);
                if (rem) word(&e,0x9100018c | (rem<<10)); // add x12,x12,#(count-(j+1))
                if (can_chain && ins[j].imm==b->pc && !watched_self) {
                    word(&e,0x14000000 | ((block_start-e.len)&0x3ffffff));
                } else if (can_chain) {
                    emit_const_dispatch(&e,ins[j].imm);
                } else {
                    literal(&e,2,ins[j].imm);
                    transfer(&e,true,2,19,RIP,8);
                    literal(&e,0,(b->flags&BF_IRQ_BOUNDARY) && !recovery ? 3 : 0);
                    emit_tramp(&e,TRAMP_EXIT,false);
                }
            }
            e.nzcv=0; e.tlb_live=0;
        } else if (ins[j].kind==JCC && (j+1<count || (can_chain && !terminal_jcc_loop))) {
            int cond=arm_cond(ins[j].cc,e.nzcv);
            if (cond>=0) {
                e.taken[j]=e.len;
                word(&e,0x54000000 | (unsigned)cond); // b.cond taken
            } else {
                check(&e,ins[j].cc);
                e.nzcv=0;
                e.tlb_live=0;
                e.taken[j]=e.len;
                word(&e,0xb5000000); // cbnz x0,taken
            }
        } else if (terminal_jcc_loop && j+1==count) {
            // Fast self-loop conditional back-edge: branch directly to block_start!
            int cond=arm_cond(ins[j].cc,e.nzcv);
            if (cond>=0) {
                word(&e,0x54000000 | (((block_start-e.len)&0x7ffff)<<5) | (unsigned)cond);
            } else {
                check(&e,ins[j].cc);
                word(&e,0xb5000000 | (((block_start-e.len)&0x7ffff)<<5)); // cbnz x0,block_start
            }
            emit_const_dispatch(&e,ins[j].next);
        } else {
            emit_one(&e,&ins[j],j);
            if (e.ordered && !e.plain && !e.vec_ordered && ins[j].kind==VECTOR && ins[j].load &&
                !(ins[j].width<16 && ins[j].lanes!=ROUND_FP && ins[j].lanes!=PACK_RECIP))
                word(&e,0xd50339bfu); // dmb ishld after 16B/special vector load
        }
    }
    if (!terminal_jcc_loop) {
        if (recovery) word(&e,0xd100018c | (count<<10)); // sub x12,x12,#count
        Kind last_k=ins[count-1].kind;
        if (can_chain) {
            if (last_k==JMP && ins[count-1].imm==b->pc && !watched_self) {
                word(&e,0x14000000 | ((block_start-e.len)&0x3ffffff)); // b block_start
            } else if (last_k==RET || last_k==INDIRECT) {
                emit_jc_dispatch(&e);
            } else {
                uint64_t target_pc=(last_k==JMP || last_k==CALL) ? ins[count-1].imm : ins[count-1].next;
                emit_const_dispatch(&e,target_pc);
            }
        } else {
            if (last_k==JMP || last_k==CALL) literal(&e,2,ins[count-1].imm);
            else if (last_k<CALL) literal(&e,2,ins[count-1].next);
            if (last_k<SOFTWARE_INT) transfer(&e,true,2,19,RIP,8);
            literal(&e,0,(b->flags&BF_IRQ_BOUNDARY) && !recovery ? 3 : 0);
            emit_tramp(&e,TRAMP_EXIT,false);
        }
    }
    // Budget exhausted before entering this block.
    if (!recovery) {
        if (!e.overflow) e.words[budget_br]|=(e.len-budget_br)<<5;
        word(&e,0x9100018c | (count<<10)); // add x12,x12,#count (restore remaining)
        literal(&e,2,b->pc);
        emit_tramp(&e,TRAMP_BUDGET,false);
    }
    // Replay page crossings, TLB misses and unordered scalar results via emit_one.
    for (unsigned r=0;r<e.run_count;r++) {
        RunFallback *rf=&e.runs[r];
        if (!e.overflow) {
            e.words[rf->br_idx]|=(e.len-rf->br_idx)<<5;
            if (rf->br_idx2) e.words[rf->br_idx2]|=(e.len-rf->br_idx2)<<5;
        }
        e.nzcv=0;
        e.tlb_live=0;
        e.xmm_z64=0;
        e.xmm_z32=0;
        e.flags_clean=false;
        for (unsigned j=rf->start;j<rf->end;j++) emit_one(&e,&ins[j],j);
        word(&e,0x14000000u | ((rf->resume_idx-e.len)&0x3ffffffu)); // b resume_idx
    }
    // Include transfers emitted by run replay. Both CBNZ and TBNZ
    // have room to reach any stub in a block, with no flag changes.
    _Static_assert(MAX_WORDS<8192,"TBNZ forward range");
    for (unsigned j=0;j<e.unaligned_count && !e.overflow;j++) {
        const UnalignedAccess *u=&e.unaligned[j];
        e.words[u->branch]|=(e.len-u->branch)<<5;
        emit_unaligned(&e,u->store,u->access);
        word(&e,0x14000000u | ((u->resume-e.len)&0x3ffffffu));
    }
    // Out-of-line TLB miss stubs (compact 5-word shared trampolines!).
    for (unsigned j=0;j<count;j++) if (e.slow[j].active) {
        SlowMiss *m=&e.slow[j];
        if (!e.overflow) e.words[m->br_idx]|=(e.len-m->br_idx)<<5;
        if (m->keep_nzcv) {
            word(&e,0xd53b4209); // mrs x9,nzcv
            transfer(&e,true,9,20,offsetof(Slice,tmp),8);
        }
        uint32_t base_fl=m->flags | (m->stack_tlb ? 16u : 0u);
        uint32_t try_fl=base_fl | ((m->stack_tlb || (m->indexed && m->reuse)) ? 8u : 0u);
        if (m->align_idx) {
            literal(&e,4,try_fl);
            unsigned call_br=e.len;
            word(&e,0x14000000); // b do_call
            if (!e.overflow) e.words[m->align_idx]|=(e.len-m->align_idx)<<5;
            literal(&e,4,base_fl);
            if (!e.overflow) e.words[call_br]|=(e.len-call_br)&0x3ffffffu;
        } else {
            literal(&e,4,try_fl);
        }
        literal(&e,3,m->width);
        uint8_t tramp=m->stack_tlb ? TRAMP_STACK_MISS : m->indexed ? TRAMP_IDX_MISS : TRAMP_RAM;
        emit_tramp(&e,tramp,true);
        e.slow_fail[j]=e.len;
        word(&e,m->stack_tlb ? 0xb4000010u : 0xb4000000u); // cbz x16/x0,fail_j
        if (m->keep_nzcv) {
            transfer(&e,false,9,20,offsetof(Slice,tmp),8);
            word(&e,0xd51b4209); // msr nzcv,x9
        }
        word(&e,0x14000000 | ((m->resume_idx-e.len)&0x3ffffff));
    }
    // Fault / retry exit stubs (compact 3-word stubs + 1 shared TRAMP_FAIL tail per block!).
    unsigned fail_tail_br[MAX_INS]={0}, fail_tail_count=0;
    for (unsigned j=0;j<count;j++) if (e.fail[j] || e.slow_fail[j] || e.retry[j] || (j==count-1 && e.terminal_fail)) {
        if (!e.overflow) {
            if (e.retry[j]) e.words[e.retry[j]]|=(e.len-e.retry[j])<<5;
            if (e.fail[j]) e.words[e.fail[j]]|=(e.len-e.fail[j])<<5;
            if (e.slow_fail[j]) e.words[e.slow_fail[j]]|=(e.len-e.slow_fail[j])<<5;
            if (j==count-1 && e.terminal_fail)
                e.words[e.terminal_fail]|=(e.len-e.terminal_fail)<<5;
        }
        literal(&e,1,j);
        literal(&e,4,b->data->offsets[j]);
        fail_tail_br[fail_tail_count++]=e.len;
        word(&e,0x14000000); // b block_fail_tail
    }
    if (fail_tail_count) {
        // Drop redundant branch from the last stub (it falls straight through!).
        e.len--;
        fail_tail_count--;
        for (unsigned k=0;k<fail_tail_count;k++)
            if (!e.overflow) e.words[fail_tail_br[k]]|=(e.len-fail_tail_br[k])&0x3ffffffu;
        literal(&e,2,b->pc);
        literal(&e,3,(uint64_t)(uintptr_t)b);
        literal(&e,16,recovery ? 0 : count);
        emit_tramp(&e,TRAMP_FAIL,false);
    }
    // Mid-block POPF pending-IRQ exit stubs.
    for (unsigned j=0;j<count;j++) if (e.irq_exit[j]) {
        if (!e.overflow) e.words[e.irq_exit[j]]|=(e.len-e.irq_exit[j])<<5;
        unsigned rem=count-(j+1);
        if (rem) word(&e,0x9100018c | (rem<<10)); // add x12,x12,#(count-(j+1))
        literal(&e,2,ins[j].next);
        transfer(&e,true,2,19,RIP,8);
        literal(&e,0,3); // exit_reason=3 (irq_boundary)
        emit_tramp(&e,TRAMP_EXIT,false);
    }
    // Mid-block taken JCC/JMP stubs.
    for (unsigned j=0;j<count;j++) if (e.taken[j]) {
        if (fwd_target[j]) {
            unsigned t=fwd_target[j];
            if (ins[j].kind==JMP) {
                if (!e.overflow) e.words[e.taken[j]]|=(ins_pos[t]-e.taken[j])&0x3ffffffu;
                continue;
            }
            unsigned skipped=t-(j+1);
            if (!skipped) {
                if (!e.overflow) e.words[e.taken[j]]|=((ins_pos[t]-e.taken[j])&0x7ffffu)<<5;
            } else {
                if (!e.overflow) e.words[e.taken[j]]|=(e.len-e.taken[j])<<5;
                word(&e,0x9100018c | (skipped<<10)); // add x12,x12,#skipped
                word(&e,0x14000000 | ((ins_pos[t]-e.len)&0x3ffffff)); // b ins_pos[t]
            }
            continue;
        }
        if (!e.overflow) e.words[e.taken[j]]|=(e.len-e.taken[j])<<5;
        if (j>0 && defer_cmp[j-1]==2) emit_cmp_test_lazy(&e,&ins[j-1]);
        else if (j>0 && defer_cmp[j-1]==3) {
            e.flags_clean=false;
            emit_clear_lazy_flags(&e);
            word(&e,0x1a9f27eb); // cset w11,lo
            word(&e,0x1a9f17e7); // cset w7,eq
            transfer(&e,false,10,19,offsetof(X86System,frame.rflags),8);
            literal(&e,8,0x8d5);
            word(&e,0x8a28014a); // bic x10,x10,x8
            word(&e,0xaa0b014a); // orr x10,x10,x11 (CF)
            word(&e,0xaa07194a); // orr x10,x10,x7,lsl #6 (ZF)
            transfer(&e,true,10,19,offsetof(X86System,frame.rflags),8);
        }
        if (recovery) word(&e,0xd100018c | ((j+1)<<10));
        else {
            unsigned rem=count-(j+1);
            if (rem) word(&e,0x9100018c | (rem<<10)); // add x12,x12,#(count-(j+1))
        }
        if (can_chain && ins[j].imm==b->pc && !watched_self) {
            word(&e,0x14000000 | ((block_start-e.len)&0x3ffffff)); // b block_start
        } else if (can_chain) {
            emit_const_dispatch(&e,ins[j].imm);
        } else {
            literal(&e,2,ins[j].imm);
            transfer(&e,true,2,19,RIP,8);
            literal(&e,0,(b->flags&BF_IRQ_BOUNDARY) && !recovery ? 3 : 0);
            emit_tramp(&e,TRAMP_EXIT,false);
        }
    }
    if (e.overflow) {
        if (count>1) { max_count=count/2; goto retry_emit; }
        return;
    }
    if (has_store_or_loop) b->heat|=HEAT_STORE;
    if (e.edge_count) b->flags|=BF_DIRECT;
    publish(c,b,&e,code,length,count,is_main);
}

static inline void compile(X86DBT *c, Block *b, const uint8_t *code, unsigned available, const uint8_t *watch, bool allow_direct, bool is_main)
{
#ifdef PT_XNU_PROFILE
    uint64_t start=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#endif
    emit_block(c,b,code,available,watch,allow_direct,is_main);
#ifdef PT_XNU_PROFILE
    c->stats.compile_ns+=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-start;
#endif
}

// Most blocks fit in two words. Compare the ends with fixed-size loads,
// overlapping for odd lengths. Never read past the validated instruction span.
static inline __attribute__((always_inline)) bool matches(const Block *b, const uint8_t *code)
{
    unsigned n=b->len;
    const uint8_t *bytes=b->data->bytes;
    if (n>=8 && n<=16)
        return !memcmp(code,bytes,8) && !memcmp(code+n-8,bytes+n-8,8);
    if (n>=4 && n<8)
        return !memcmp(code,bytes,4) && !memcmp(code+n-4,bytes+n-4,4);
    if (n<4) return *code==bytes[0] && (n==1 || !memcmp(code+n-2,bytes+n-2,2));
    // Hot dispatch needs equality only. Accumulate differences and reduce
    // once, including the last 16 bytes without crossing a guest page.
    uint8x16_t diff=veorq_u8(vld1q_u8(code),vld1q_u8(bytes));
    for (unsigned off=16; off<n-16; off+=16)
        diff=vorrq_u8(diff,veorq_u8(vld1q_u8(code+off),vld1q_u8(bytes+off)));
    diff=vorrq_u8(diff,veorq_u8(vld1q_u8(code+n-16),vld1q_u8(bytes+n-16)));
    return vmaxvq_u8(diff)==0;
}

// When a fused block exceeds the event budget, compile instruction idx
// independently into c->single[] without polluting c->blocks[].
// The parent has already been revalidated, including cross-page bytes.
static Block *single_op_at(X86DBT *c, const Block *parent, unsigned idx)
{
    uint64_t pc=parent->pc+parent->data->offsets[idx];
    unsigned end=idx+1<parent->count ? parent->data->offsets[idx+1] : parent->len;
    unsigned len=end-parent->data->offsets[idx];
    const uint8_t *bytes=parent->data->bytes+parent->data->offsets[idx];
    uint32_t wide_flag=parent->flags&BF_WIDE;
    uint64_t key=pc*UINT64_C(0x9e3779b97f4a7c15);
    Block *one=&c->single[key>>(64-SINGLE_BITS)];
    if (one->count && one->pc==pc && (one->flags&BF_WIDE)==wide_flag &&
        one->len==len && matches(one,bytes)) return one;
    BlockData *d=one->data;
    *one=(Block){.pc=pc,.data=d,.flags=wide_flag};
    compile(c,one,bytes,len,NULL,false,false);
    return one->count==1 ? one : NULL;
}

static Block *single_op(X86DBT *c, const Block *parent)
{
    return single_op_at(c,parent,0);
}

static Block *find(X86DBT *c, uint64_t pc, const X86System *s, X86Memory *mem,
                   const uint8_t *code, const uint8_t *watch, bool recovery, bool mixed)
{
    bool wide=s->code64, user=(s->segment[1]&3)==3;
    uint32_t wide_flag=wide ? BF_WIDE : 0;
    unsigned room=4096-(pc&4095);
    uint8_t window[15];
    if ((s->cr0&0x80000000) && room<15 && pc<=UINT64_MAX-15 && (wide || pc<=UINT32_MAX-15)) {
        // Speculative lookahead cannot set accessed bits or raise faults.
        // Revalidate execute permission and bytes on both pages on reuse.
        X86Walk next=x86_walk_ready(mem,pc+room,X86_FETCH,user,NULL);
        if (recovery && next.status!=X86_MAPPED) {
            Reader probe={.p=code,.end=room};
            Ins i;
            if (!decode(&probe,pc,wide,&i) && probe.failed)
                next=x86_walk(mem,pc+room,X86_FETCH,user);
        }
        if (next.status==X86_MAPPED) {
            memcpy(window,code,room);
            memcpy(window+room,mem->ram+next.physical,15-room);
            code=window;
            room=15;
        }
    }
    unsigned h=(pc*UINT64_C(0x9e3779b97f4a7c15))>>48;
    if (recovery) {
        Block *one=&c->recovery[h>>4];
        if (one->count && (one->flags&BF_WIDE)==wide_flag && one->pc==pc && one->len<=room &&
            matches(one,code)) return one;
        BlockData *d=one->data;
        *one=(Block){.pc=pc,.data=d,.flags=wide_flag|BF_RECOVERY,.heat=3};
        compile(c,one,code,room,NULL,false,false);
        return one;
    }
    Block *row=c->blocks[h], *b=NULL, *empty_way=NULL, *stale_direct=NULL;
    bool paging=(s->cr0&0x80000000)!=0;
    unsigned page_room=4096-(pc&4095);
    uint32_t vtag=(c->coherent && paging && !mixed) ? c->cur->valid_tag : 0;
    bool allow_direct=vtag!=0 && !watch && user && !(s->cr0&8) && (!wide || pc<UINT64_C(0x7fff80000000));
    bool invalidated=false;
    for (unsigned j=0;j<WAYS;j++) {
        if (!(row[j].heat&HEAT_MASK)) { if (!empty_way) empty_way=row+j; continue; }
        if (row[j].pc==pc && (row[j].flags&BF_WIDE)==wide_flag) {
            Block *cand=row+j;
            if (vtag && cand->count && cand->valid_gen==vtag && cand->len<=page_room)
                return cand;
            if (cand->flags&BF_DIRECT) {
                // Keep live BF_DIRECT blocks in their own way so CR0.TS=0 and CR0.TS=1 coexist!
                bool live_other=false;
                for (unsigned bi=0;bi<CACHE_BANKS;bi++) {
                    if (c->banks[bi].valid && c->banks[bi].valid_tag==cand->valid_gen) { live_other=true; break; }
                }
                if (!live_other && !stale_direct) stale_direct=cand;
                continue;
            }
            if (cand->len>room || (!cand->count && cand->len<15 && cand->len<room) || !matches(cand,code)) {
                c->stats.invalidated++;
                b=cand;
                invalidated=true;
                break;
            }
            if ((cand->heat&HEAT_MASK)<3 && ++cand->heat==3) compile(c,cand,code,room,watch,allow_direct,true);
            if (vtag && cand->count && cand->len<=page_room) cand->valid_gen=vtag;
            return cand;
        }
    }
    // Compile on first observation except for self-modifying code.
    bool changed=invalidated;
    if (!b) b=empty_way ? empty_way : (stale_direct ? stale_direct : row+(c->victims[h]++%WAYS));
    BlockData *d=b->data;
    *b=(Block){.pc=pc,.data=d,.flags=wide_flag,.heat=1,.len=room<15 ? room : 15};
    memcpy(b->data->bytes,code,b->len);
    if (!changed) {
        b->heat=3;
        compile(c,b,code,room,watch,allow_direct,true);
        if (vtag && b->count && b->len<=page_room) b->valid_gen=vtag;
    }
    return b;
}

#ifdef PT_XNU_PROFILE
X86DBTReason x86_dbt_reason(const X86DBT *c) { return c->reason; }
#define DBT_STOP(reasonCode) { if (!ran) c->reason=(reasonCode); break; }
#else
#define DBT_STOP(reasonCode) break
#endif

// The announcement of a store comes before the store, and the store may leave
// the entry as it was: the kernel often writes back what is there. An entry
// that has not changed is looked at again each time this vCPU is about to run,
// until every peer has left the slice it was in. What the old entry gave can be
// used that long: the guest's own rule is that it may until the interrupt
// that asks for a flush, and to take that this vCPU leaves its slice.
static bool peer_store_landed(const X86DBT *c, const uint32_t seq[X86_MAX_VCPUS])
{
    const X86SMP *smp=c->smp_ptr;
    for (unsigned i=0;smp && i<smp->ncpu;i++)
        if (i!=c->apic_id && (seq[i]&1u) && __atomic_load_n(&smp->vcpu[i].slice_seq,__ATOMIC_SEQ_CST)==seq[i]) return false;
    return true;
}

static bool settle_later(const X86DBT *c, UnsettledEntry *list, unsigned *n, uint32_t pfn, uint32_t off, uint64_t old)
{
    if (!list || *n==UNSETTLED) return false;
    UnsettledEntry *u=&list[(*n)++];
    *u=(UnsettledEntry){.old=old,.pfn=pfn,.off=off};
    for (unsigned i=0;c->smp_ptr && i<c->smp_ptr->ncpu;i++)
        u->seq[i]=__atomic_load_n(&c->smp_ptr->vcpu[i].slice_seq,__ATOMIC_SEQ_CST);
    return true;
}

#ifdef PT_X86_HVF
static inline bool matches_hvf(const HVFBlock *b, const uint8_t *code)
{
    unsigned n=b->len;
    const uint8_t *bytes=b->data->bytes;
    if (n>=8 && n<=16)
        return !memcmp(code,bytes,8) && !memcmp(code+n-8,bytes+n-8,8);
    if (n>=4 && n<8)
        return !memcmp(code,bytes,4) && !memcmp(code+n-4,bytes+n-4,4);
    if (n<4) return *code==bytes[0] && (n==1 || !memcmp(code+n-2,bytes+n-2,2));
    uint8x16_t diff=veorq_u8(vld1q_u8(code),vld1q_u8(bytes));
    for (unsigned off=16; off<n-16; off+=16)
        diff=vorrq_u8(diff,veorq_u8(vld1q_u8(code+off),vld1q_u8(bytes+off)));
    diff=vorrq_u8(diff,veorq_u8(vld1q_u8(code+n-16),vld1q_u8(bytes+n-16)));
    return vmaxvq_u8(diff)==0;
}

static inline void hvf_clear_user_safe(Emit *e, const Ins *i)
{
    if (!e->hvf_wide) return;
    Kind k=i->kind;
    if (k==PUSH || k==CALL || k==CMP || k==TEST || k==JCC || k==JMP || k==NOP ||
        k==FENCE || k==PROBE_READ || k==DESCRIPTOR || k==X87_TRANSFER || k==X87_ARITH ||
        k==X87_REG || k==FX_MEMORY || k==CLEAR_FLAG || (k==MOV && i->store && !i->load))
        return;
    if (k==VECTOR) {
        if ((i->lanes==TO_GPR || i->lanes==EXTRACT || i->lanes==BYTE_MASK ||
             i->lanes==FLOAT_MASK || i->lanes==TO_INT) && i->dst<8)
            e->user_safe&=(uint8_t)~(1u<<i->dst);
        return;
    }
    if (k==X87_OP) { e->user_safe&=(uint8_t)~1u; return; }
    if (k==LEAVE) { e->user_safe&=(uint8_t)~((1u<<4)|(1u<<5)); return; }
    if (k==MUL_PAIR || k==IMUL_PAIR || k==DIV32 || k==IDIV32 || k==DIV_WIDE || k==RDTSC) {
        e->user_safe&=(uint8_t)~((1u<<0)|(1u<<2));
        return;
    }
    if (k==SIGN_PAIR) { e->user_safe&=(uint8_t)~(1u<<2); return; }
    if (k==CMPXCHG) { e->user_safe&=(uint8_t)~1u; if (i->dst<8) e->user_safe&=(uint8_t)~(1u<<i->dst); return; }
    if (k==XCHG || k==XADD) {
        if (i->dst<8) e->user_safe&=(uint8_t)~(1u<<i->dst);
        if (i->src<8) e->user_safe&=(uint8_t)~(1u<<i->src);
        return;
    }
    if (k==POP || k==POP_MEMORY || k==RET) e->user_safe&=(uint8_t)~(1u<<4);
    if (i->dst<8) e->user_safe&=(uint8_t)~(1u<<i->dst);
    else if (i->dst>=HIGH_BYTE) e->user_safe&=(uint8_t)~(1u<<(i->dst-HIGH_BYTE));
}

static void hvf_keep_edges(HVFBlockData *d, const Emit *e)
{
    d->edge_count=e->edge_count<=HVF_EDGES ? (uint8_t)e->edge_count : UINT8_MAX;
    if (d->edge_count>HVF_EDGES) return;
    for (unsigned j=0;j<e->edge_count;j++) {
        d->edges[j].target_pc=e->edges[j].target_pc;
        d->edges[j].pos=e->edges[j].pos;
        d->edges[j].bare=e->edges[j].resolved;
        d->edges[j].slow=e->words[e->edges[j].pos];
    }
}


// A write to a page of code used to send every block of the address space back
// through the lookup, and a browser compiling JavaScript writes such pages all
// the time. Blocks are only ever entered at their first word, by jump caches
// and direct jumps alike, so changing that word closes one for everybody.
static void hvf_unlink_page(X86HVF *h, uint32_t node)
{
    HVFPageLink *l=&h->page_links[node];
    if (!l->page) return;
    if (l->prev) h->page_links[l->prev-1].next=l->next;
    else h->page_head[l->page-1]=(h->page_head[l->page-1]&HVF_PAGE_COARSE)|l->next;
    if (l->next) h->page_links[l->next-1].prev=l->prev;
    *l=(HVFPageLink){0};
}

static void hvf_link_page(X86HVF *h, const HVFBlock *b, unsigned which, uint64_t pfn)
{
    if (!h->page_lists || pfn>=HVF_PAGES) return;
    uint32_t node=2u*(uint32_t)(b-&h->blocks[0][0])+which;
    HVFPageLink *l=&h->page_links[node];
    if (l->page==pfn+1) return;
    hvf_unlink_page(h,node);
    uint32_t head=h->page_head[pfn], first=head&~HVF_PAGE_COARSE;
    *l=(HVFPageLink){.page=(uint32_t)pfn+1,.next=first};
    if (first) h->page_links[first-1].prev=node+1;
    h->page_head[pfn]=(head&HVF_PAGE_COARSE)|(node+1);
}

static bool hvf_tag_live(const X86HVF *h, uint32_t tag)
{
    if (tag) for (unsigned i=0;i<HVF_SLOTS;i++)
        if (h->slots[i].valid && h->slots[i].valid_tag==tag) return true;
    return false;
}

static void hvf_page_coarse(X86HVF *h, uint64_t pfn)
{
    if (!h->page_lists || pfn>=HVF_PAGES || (h->page_head[pfn]&HVF_PAGE_COARSE)) return;
    h->page_head[pfn]|=HVF_PAGE_COARSE;
    h->stats_page[5]++;
}

static void hvf_set_code(X86HVF *h, uint32_t at, uint32_t value)
{
    h->code[at]=value;
    hvf_code_written(h,at,1);
}

// The entry b is about to describe another block. If its old code can still
// be reached, close it: whoever jumps there is sent on to the block that has
// taken its place (hvf_send_on). With several address spaces in it nobody
// could be sent anywhere, so the code stays, and a write to the pages it came
// from has to clear everything.
static void hvf_forget_block(X86HVF *h, const HVFBlock *b, bool keep)
{
    if (!h->page_lists) return;
    uint32_t node=2u*(uint32_t)(b-&h->blocks[0][0]);
    if (b->count && !b->closed && !b->shared && !keep && hvf_tag_live(h,b->valid_gen))
        hvf_set_code(h,b->data->arena_word,0x14000000u | ((b->data->tail_word-b->data->arena_word)&0x3ffffffu));
    for (unsigned k=0;k<2;k++) {
        if (b->count && !b->closed && (b->shared || keep) && h->page_links[node+k].page)
            hvf_page_coarse(h,h->page_links[node+k].page-1);
        hvf_unlink_page(h,node+k);
    }
}

// The address space whose jumps lead to b, or zero for several.
static void hvf_set_owner(X86HVF *h, const HVFBlock *b, uint32_t tag)
{
    h->code[b->data->tail_word+HVF_TAIL_OWNER]=tag;
}

// The word through which every older copy of b leads to it. If each led to the
// next, code that is made again and again at one address, as a program's own
// compiler does, would have whoever still jumps to the first go through all.
// Zero when the arena is full.
static uint32_t hvf_door(X86HVF *h, HVFBlock *b)
{
    HVFBlockData *d=b->data;
    if (!d->door) {
        if (h->tail_low<=h->code_used+1u) return 0;
        d->door=--h->tail_low;
        h->code[d->tail_word+HVF_TAIL_DOOR]=d->door;
    }
    hvf_set_code(h,d->door,0x14000000u | ((d->arena_word-d->door)&0x3ffffffu));
    return d->door;
}

// A jump met the old copy of a block, closed. b has its address now: put a
// branch in the old copy, if this address space is the only one that uses it.
static void hvf_send_on(X86HVF *h, const HVFSlot *sl, HVFBlock *b, uint64_t tail)
{
    uint32_t t=(uint32_t)tail-1u;
    if (!tail || t<h->tail_low || t>HVF_ARENA_WORDS-HVF_TAIL_WORDS || !sl->valid_tag || b->closed ||
        h->code[t+HVF_TAIL_OWNER]!=sl->valid_tag || b->valid_gen!=sl->valid_tag) return;
    uint32_t old=h->code[t+HVF_TAIL_START], own=h->code[t+HVF_TAIL_DOOR];
    if (old==b->data->arena_word) return;
    if (own && !b->data->door) { // its older copies come along
        b->data->door=own;
        h->code[b->data->tail_word+HVF_TAIL_DOOR]=own;
    }
    uint32_t door=hvf_door(h,b);
    if (!door) return;
    hvf_set_code(h,old,0x14000000u | ((door-old)&0x3ffffffu));
    if (own && own!=door) hvf_set_code(h,own,0x14000000u | ((door-own)&0x3ffffffu));
}

// One for every block: leave for the host with the block's own address. Kept
// away from the blocks, whose cache lines are worth more.
static void hvf_put_tail(X86HVF *h, HVFBlock *b, bool wide, uint32_t owner)
{
    HVFBlockData *d=b->data;
    h->tail_low-=HVF_TAIL_WORDS;
    d->tail_word=h->tail_low;
    uint32_t *w=h->code+d->tail_word;
    uint64_t pc=wide ? b->pc : (uint32_t)b->pc;
    w[0]=0xd2800002u | ((uint32_t)(pc&0xffff)<<5);        // movz x2,#pc
    w[1]=0xf2a00002u | ((uint32_t)((pc>>16)&0xffff)<<5);  // movk x2,#pc>>16,lsl #16
    w[2]=0xf2c00002u | ((uint32_t)((pc>>32)&0xffff)<<5);  // movk x2,#pc>>32,lsl #32
    w[3]=0xf2e00002u | ((uint32_t)(pc>>48)<<5);           // movk x2,#pc>>48,lsl #48
    uint32_t at=d->tail_word+1u;
    w[4]=0xd2800001u | ((at&0xffff)<<5);                  // movz x1,#tail+1
    w[5]=0xf2a00001u | ((at>>16)<<5);                     // movk x1,...,lsl #16
    w[6]=0x14000000u | ((h->tramp[TRAMP_MISS]-(d->tail_word+6u))&0x3ffffffu);
    w[HVF_TAIL_OWNER]=owner;
    w[HVF_TAIL_START]=d->arena_word;
    w[HVF_TAIL_DOOR]=d->door;
    hvf_code_written(h,d->tail_word,HVF_TAIL_WORDS);
    d->entry_word=h->code[d->arena_word];
}

static void hvf_open_block(X86HVF *h, HVFBlock *b)
{
    if (!b->closed) return;
    hvf_set_code(h,b->data->arena_word,b->data->entry_word);
    b->closed=false;
    h->stats_page[3]++;
}

static void hvf_close_block(X86HVF *h, HVFBlock *b)
{
    uint32_t node=2u*(uint32_t)(b-&h->blocks[0][0]);
    if (b->count && !b->closed) {
        HVFBlockData *d=b->data;
        hvf_set_code(h,d->arena_word,0x14000000u | ((d->tail_word-d->arena_word)&0x3ffffffu));
        b->closed=true;
        h->stats_page[2]++;
    }
    hvf_unlink_page(h,node);
    hvf_unlink_page(h,node+1);
}

// The guest page was written. Returns false when the caller has to clear the
// address spaces that used it instead; nothing can reach its code after that.
static bool hvf_close_page(X86HVF *h, uint64_t pfn)
{
    if (!h || !h->page_lists || pfn>=HVF_PAGES) return false;
    bool coarse=h->page_head[pfn]&HVF_PAGE_COARSE;
    uint32_t n;
    h->page_head[pfn]&=~HVF_PAGE_COARSE;
    while ((n=h->page_head[pfn])) hvf_close_block(h,&h->blocks[0][0]+((n-1)>>1));
    h->stats_page[0]++;
    h->stats_page[1]+=coarse;
    return !coarse;
}

// The page left the address spaces in mask (bits of banks). Others may go on
// using its code. Returns false when those spaces have to be cleared.
static bool hvf_unmap_code(X86DBT *c, uint64_t pfn, uint64_t mask)
{
    X86HVF *h=c->hvf;
    if (!h || !h->page_lists || pfn>=HVF_PAGES) return false;
    h->stats_page[0]++;
    uint32_t next=h->page_head[pfn];
    bool whole=next&HVF_PAGE_COARSE;
    for (uint32_t n=next&~HVF_PAGE_COARSE;n && !whole;n=h->page_links[n-1].next)
        whole=(&h->blocks[0][0]+((n-1)>>1))->shared;
    if (whole) { h->stats_page[1]++; return false; }
    uint32_t gone[HVF_SLOTS];
    unsigned spaces=0;
    for (unsigned i=0;i<HVF_SLOTS;i++) {
        const HVFSlot *sl=&h->slots[i];
        bool hit=false;
        for (uint64_t m=mask;sl->valid && m && !hit;m&=m-1) {
            unsigned bi=(unsigned)__builtin_ctzll(m);
            hit=bi<CACHE_BANKS && c->banks[bi].valid && c->banks[bi].cr3==sl->cr3;
        }
        if (hit) gone[spaces++]=sl->valid_tag;
    }
    while (next) {
        HVFBlock *b=&h->blocks[0][0]+((next-1)>>1);
        bool hit=false;
        for (unsigned k=0;k<spaces && !hit;k++) hit=b->valid_gen==gone[k];
        next=h->page_links[next-1].next;
        // An instruction across two pages may be in this list twice.
        if (hit) {
            if (next && ((next-1)>>1)==(uint32_t)(b-&h->blocks[0][0])) next=h->page_links[next-1].next;
            hvf_close_block(h,b);
        }
    }
    return true;
}

// Shared libraries are at the same address in every process, so a new
// address space (or one whose code pages changed) mostly runs blocks this
// engine has already. All that ties a block to the space it was compiled for
// is where its direct jumps lead: point them at this space's blocks, or back
// at the lookup. The caller made sure that the guest's bytes are the same
// and that no live space still runs the block. Returns false when a jump has no
// lookup to fall back on: the block is then compiled again, with one.
static bool hvf_rebind(X86HVF *h, HVFSlot *sl, HVFBlock *b)
{
    HVFBlockData *d=b->data;
    if (d->edge_count>HVF_EDGES) return false;
    uint32_t words[HVF_EDGES];
    bool pending[HVF_EDGES];
    for (unsigned j=0;j<d->edge_count;j++) {
        void *entry=l2_jc_lookup(sl->l2,d->edges[j].target_pc);
        pending[j]=!entry;
        if (entry) {
            uint32_t target=(uint32_t)(((uintptr_t)entry-HVF_ENG_VA-HVF_O_CODE)/4u);
            words[j]=0x14000000u | ((target-(d->arena_word+d->edges[j].pos))&0x3ffffffu);
        } else if (d->edges[j].bare) return false;
        else words[j]=d->edges[j].slow;
    }
    for (unsigned j=0;j<d->edge_count;j++) {
        uint32_t at=d->arena_word+d->edges[j].pos;
        if (h->code[at]!=words[j]) {
            h->code[at]=words[j];
            hvf_code_written(h,at,1);
        }
        if (pending[j]) hvf_record_pending(h,sl->valid_tag,d->edges[j].target_pc,at);
    }
    hvf_open_block(h,b);
    hvf_set_owner(h,b,sl->valid_tag);
    b->shared=false;
    b->valid_gen=sl->valid_tag;
    return true;
}

static void compile_hvf(X86DBT *c, X86HVF *h, HVFSlot *sl, HVFBlock *b,
                        const uint8_t *code, unsigned available)
{
#ifdef PT_XNU_PROFILE
    uint64_t t0=clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#endif
    bool wide=sl->wide;
    unsigned room=4096u-(unsigned)(b->pc&4095u);
    b->daz=hvf_daz(sl);
    b->directed=hvf_directed(sl);
    unsigned mode=c->fast_x87 | (c->smp<<1) | (h->tsc_inline<<2) | (b->daz<<3) | (b->directed<<4);
    bool no_simd=hvf_no_simd(sl);
    bool cache=!wide && hc.table && sl->valid_tag && room>=15 && !no_simd;
    uint8_t snapshot[MAX_BYTES];
    Emit e;
    unsigned count, length;
    if (cache) {
        if (hc_reuse(h,sl,b,mode,code,room,&e)) {
            code=b->data->bytes;
            count=b->count;
            length=b->len;
            goto publish_hvf;
        }
        // Key the template by the same snapshot that the decoder reads.
        memcpy(snapshot,code,available<MAX_BYTES ? available : MAX_BYTES);
        code=snapshot;
    }
    unsigned max_count=MAX_INS;
retry_hvf:
    b->flags=wide ? BF_WIDE : 0;
    b->count=0;
    Reader r={.p=code,.end=available<MAX_BYTES ? available : MAX_BYTES};
    Ins ins[MAX_INS];
    count=length=0;
    unsigned max_fwd_pos=0;
    unsigned lim_end=room<MAX_BYTES ? room : MAX_BYTES;
    uint64_t pc_base=wide ? b->pc : (uint32_t)b->pc;
    while (count<max_count && r.pos<r.end) {
        if (count && r.pos>=room) break;
        if (count && r.end>room) r.end=room;
        Ins *i=&ins[count];
        if (!decode(&r,b->pc,wide,i)) break;
        if (c->smp && i->locked && (i->kind==ADC || i->kind==SBB)) {
            r.pos=length;
            break;
        }
        if (is_simd(i) || is_mxcsr_op(i)) {
            if (!count) b->simd_first=true;
            else if (no_simd) {
                r.pos=length;
                break;
            }
        }
        if (i->kind==VECTOR && i->lanes==PACK_RECIP) b->flags|=BF_LAZY;
        if (hvf_x87_rounds(i)) {
            b->flags|=BF_LAZY;
            if (b->directed) { r.pos=length; break; }
        }
        if (!hvf_can_emit_ins(i,c->fast_x87)) {
            if (!count && ((!i->cc && (i->kind==FILL || i->kind==COPY)) || i->kind==CMPS || i->kind==SCAS)) {
                // Inline hardware-MMU REP STOS / REP MOVS / REPE|REPNE CMPS / SCAS (32-bit and 64-bit, exact mid-loop abort recovery!).
                bool is_cmps=(i->kind==CMPS);
                bool is_scas=(i->kind==SCAS);
                bool is_copy=(i->kind==COPY || is_cmps);
                unsigned width=i->width;
                unsigned shift=(unsigned)__builtin_ctz(width);
                uint64_t next_pc=wide ? (b->pc+r.pos) : (uint32_t)(b->pc+r.pos);
                Emit e={
                    .block_count=1,
                    .allow_direct=(r.pos<=room && sl->valid_tag!=0),
                    .direct_vtag=sl->valid_tag,
                    .direct_l2=sl->l2,
                    .hvf_code_va=HVF_ENG_VA+HVF_O_CODE,
                    .fast_x87=c->fast_x87,
                    .hvf=true,
                    .hvf_wide=wide,
                    .smp=c->smp,
                    .hvf_tsc=h->tsc_inline
                };
                unsigned slow_br[8]={0}, nslow=0;
                transfer(&e,false,9,19,offsetof(X86System,frame.rflags),8);
                slow_br[nslow++]=e.len;
                word(&e,0x37500009u); // tbnz w9,#10,slow_rep (DF=1)
                word(&e,wide ? 0xaa1603e2u : 0x2a1603e2u); // mov x2/w2,x22/w22 (RCX/ECX)
                unsigned nz_br=e.len;
                word(&e,0xb5000002u); // cbnz x2,non_zero
                // RCX/ECX == 0: retire 1 step and chain to next_pc!
                word(&e,0xf100058cu); // subs x12,x12,#1
                unsigned bud0_br=e.len;
                word(&e,0x5400000bu); // b.lt exit_budget_0
                emit_const_dispatch(&e,next_pc);
                // non_zero:
                if (!e.overflow) e.words[nz_br]|=(e.len-nz_br)<<5;
                word(&e,0xeb02019fu); // cmp x12,x2
                slow_br[nslow++]=e.len;
                word(&e,0x5400000bu); // b.lt slow_rep (count > budget)
                if (!wide) {
                    word(&e,0x2a1c03fcu); // mov w28,w28 (EDI 32-bit zero-extended)
                    if (is_copy) word(&e,0x2a1b03fbu); // mov w27,w27 (ESI 32-bit zero-extended)
                }
                if (shift) word(&e,0xd3400043u | (((64u-shift)&63u)<<16) | ((63u-shift)<<10)); // lsl x3,x2,#shift
                else mov(&e,3,2);
                // Guard against address wraparound (32-bit: >= 4 GiB; 64-bit: >= 2^47 or start >= 2^47 -> host).
                if (wide) {
                    word(&e,0xd36fff8au); // lsr x10,x28,#47
                    slow_br[nslow++]=e.len;
                    word(&e,0xb500000au); // cbnz x10,slow_rep
                    word(&e,0x8b030389u); // add x9,x28,x3
                    word(&e,0xd36ffd29u); // lsr x9,x9,#47
                    slow_br[nslow++]=e.len;
                    word(&e,0xb5000009u); // cbnz x9,slow_rep
                    if (is_copy) {
                        word(&e,0xd36fff6au); // lsr x10,x27,#47
                        slow_br[nslow++]=e.len;
                        word(&e,0xb500000au); // cbnz x10,slow_rep
                        word(&e,0x8b030369u); // add x9,x27,x3
                        word(&e,0xd36ffd29u); // lsr x9,x9,#47
                        slow_br[nslow++]=e.len;
                        word(&e,0xb5000009u); // cbnz x9,slow_rep
                    }
                } else {
                    word(&e,0x8b030389u); // add x9,x28,x3
                    word(&e,0xd360fd29u); // lsr x9,x9,#32
                    slow_br[nslow++]=e.len;
                    word(&e,0xb5000009u); // cbnz x9,slow_rep
                    if (is_copy) {
                        word(&e,0x8b030369u); // add x9,x27,x3
                        word(&e,0xd360fd29u); // lsr x9,x9,#32
                        slow_br[nslow++]=e.len;
                        word(&e,0xb5000009u); // cbnz x9,slow_rep
                    }
                }
                if (is_scas) {
                    if (width==8) word(&e,0xaa1503eau); // mov x10,x21
                    else if (width==4) word(&e,0x2a1503eau); // mov w10,w21
                    else word(&e,0x530002aau | ((width*8u-1u)<<10)); // uxtb/uxth w10,w21
                }
                // Element loop: memory access faults BEFORE mutating RDI/RSI/RCX/x12!
                uint32_t add_rsi=wide ? 0x9100037bu : 0x1100037bu;
                uint32_t add_rdi=wide ? 0x9100039cu : 0x1100039cu;
                unsigned lp=e.len;
                if (is_cmps || is_scas) {
                    if (is_cmps) word(&e,0x3940036au | (shift<<30)); // ldr(b/h/w/x) x10,[x27]
                    word(&e,0x3940038bu | (shift<<30)); // ldr(b/h/w/x) x11,[x28]
                    if (is_cmps) word(&e,add_rsi | (width<<10));
                    word(&e,add_rdi | (width<<10));
                    word(&e,0xd100058cu);               // sub x12,x12,#1
                    word(&e,wide ? 0xd10006d6u : 0x510006d6u); // sub x/w22,x/w22,#1
                    word(&e,width==8 ? 0xeb0b015fu : 0x6b0b015fu); // cmp x/w10,x/w11
                    unsigned stop_br=e.len;
                    word(&e,i->cc ? 0x54000001u : 0x54000000u); // REPE(cc=1): b.ne stop; REPNE(cc=0): b.eq stop
                    word(&e,(wide ? 0xb5000016u : 0x35000016u) | (((lp-e.len)&0x7ffffu)<<5)); // cbnz x/w22,lp
                    if (!e.overflow) e.words[stop_br]|=((e.len-stop_br)&0x7ffffu)<<5;
                    // Materialize lazy CMP flags in registers (x13=fl_a, x14=fl_b, x29=fl_res, x18=fl_op)!
                    mov(&e,13,10);
                    mov(&e,14,11);
                    word(&e,width==8 ? 0xcb0b015du : 0x4b0b015du); // sub x/w29,x/w10,x/w11
                    if (width<4) word(&e,0x530003bdu | ((width*8u-1u)<<10)); // uxtb/uxth w29,w29
                    word(&e,0x52800012u | (((3u<<2)|shift)<<5)); // movz w18,#((3<<2)|shift)
                } else {
                    if (is_copy) {
                        word(&e,0x3940036au | (shift<<30)); // ldr(b/h/w/x) x10,[x27]
                        word(&e,0x3900038au | (shift<<30)); // str(b/h/w/x) x10,[x28]
                        word(&e,add_rsi | (width<<10));
                    } else {
                        word(&e,0x39000395u | (shift<<30)); // str(b/h/w/x) x21,[x28]
                    }
                    word(&e,add_rdi | (width<<10));
                    word(&e,0xd100058cu);               // sub x12,x12,#1
                    word(&e,wide ? 0xf10006d6u : 0x710006d6u); // subs x/w22,x/w22,#1
                    word(&e,0x54000001u | (((lp-e.len)&0x7ffffu)<<5)); // b.ne lp
                }
                emit_const_dispatch(&e,next_pc);
                // exit_budget_0:
                if (!e.overflow) e.words[bud0_br]|=(e.len-bud0_br)<<5;
                word(&e,0x9100058cu); // add x12,x12,#1
                literal(&e,2,b->pc);
                emit_tramp(&e,TRAMP_BUDGET,false);
                // slow_rep (exit_reason=2, w16=0 -> x12 untouched -> host run_string!):
                for (unsigned sk=0;sk<nslow;sk++)
                    if (!e.overflow) e.words[slow_br[sk]]|=(e.len-slow_br[sk])<<5;
                literal(&e,1,0);
                literal(&e,4,0);
                literal(&e,2,b->pc);
                literal(&e,3,(uint64_t)(uintptr_t)b);
                literal(&e,16,0);
                emit_tramp(&e,TRAMP_FAIL,false);
                if (!e.overflow) {
                    uint32_t base=h->code_used;
                    h->code_used+=e.len;
                    for (unsigned pj=0;pj<e.patch_count;pj++) {
                        TrampPatch p=e.patches[pj];
                        int32_t delta=(int32_t)h->tramp[p.target]-(int32_t)(base+p.pos);
                        e.words[p.pos]=(p.link ? 0x94000000u : 0x14000000u) | ((uint32_t)delta & 0x3ffffffu);
                    }
                    for (unsigned ej=0;ej<e.edge_count;ej++) {
                        if (e.edges[ej].resolved) {
                            int32_t delta=(int32_t)e.edges[ej].target_word-(int32_t)(base+e.edges[ej].pos);
                            e.words[e.edges[ej].pos]=0x14000000u | ((uint32_t)delta & 0x3ffffffu);
                        }
                    }
                    hvf_keep_edges(b->data,&e);
                    memcpy(h->code+base,e.words,4u*e.len);
                    hvf_code_written(h,base,e.len);
                    for (unsigned ej=0;ej<e.edge_count;ej++) {
                        if (!e.edges[ej].resolved)
                            hvf_record_pending(h,sl->valid_tag,e.edges[ej].target_pc,base+e.edges[ej].pos);
                    }
                    if (h->alloc_count==h->alloc_cap) {
                        unsigned ncap=h->alloc_cap*2u;
                        HVFAllocEntry *na=realloc(h->alloc_order,(size_t)ncap*sizeof(HVFAllocEntry));
                        if (na) { h->alloc_order=na; h->alloc_cap=ncap; }
                    }
                    if (h->alloc_count<h->alloc_cap) {
                        HVFAllocEntry *ae=&h->alloc_order[h->alloc_count++];
                        ae->start_word=base;
                        ae->end_word=base+e.len;
                        ae->pc=wide ? b->pc : (uint32_t)b->pc;
                        ae->count=0; // string op: x12/RDI/RSI/RCX already exact on abort!
                    }
                    memcpy(b->data->bytes,code,r.pos);
                    b->data->arena_word=base;
                    hvf_put_tail(h,b,wide,sl->valid_tag);
                    b->entry_va=HVF_ENG_VA+HVF_O_CODE+4u*(uint64_t)base;
                    b->len=(uint8_t)r.pos;
                    b->count=1;
                    if (e.edge_count) b->flags|=BF_DIRECT;
                    c->stats.compiled++;
                }
                goto done_hvf;
            }
            r.pos=length;
            break;
        }
        if (count && count+1==max_count &&
            (i->kind==CMP || i->kind==TEST || (i->kind==VECTOR && i->lanes==FP_COMPARE))) {
            r.pos=length;
            break;
        }
        if (is_simd(i) || is_mxcsr_op(i)) b->flags|=BF_SIMD;
        if (is_mmx_convert(i)) b->flags|=BF_SCALAR|BF_MATH;
        if (i->kind==VECTOR && i->lanes!=PACK_RECIP && (i->width<16 || i->lanes==PACK_MATH || i->lanes==PACK_SELECT || i->lanes==PACK_CAST)) {
            b->flags|=BF_SCALAR;
            if (i->neon) b->flags|=BF_MATH;
        }
        if (i->kind==JCC && i->imm>pc_base+r.pos && i->imm-pc_base<lim_end) {
            unsigned tpos=(unsigned)(i->imm-pc_base);
            if (tpos>max_fwd_pos) max_fwd_pos=tpos;
        }
        b->data->offsets[count++]=(uint8_t)length;
        length=r.pos;
        bool fold_jmp=i->kind==JMP && r.pos<max_fwd_pos;
        if (i->kind>=CALL && i->kind!=JCC && !fold_jmp) break;
    }
    if (!count) goto done_hvf;
    uint8_t fwd_target[MAX_INS]={0};
    bool is_label[MAX_INS]={false};
    unsigned ins_pos[MAX_INS]={0};
    for (unsigned j=0;j+1<count;j++) {
        if (ins[j].kind!=JCC && ins[j].kind!=JMP) continue;
        for (unsigned t=j+1;t<count;t++) {
            uint64_t tpc=wide ? (b->pc+b->data->offsets[t]) : (uint32_t)(b->pc+b->data->offsets[t]);
            if (ins[j].imm==tpc) {
                fwd_target[j]=(uint8_t)t;
                is_label[t]=true;
                break;
            }
        }
    }
    for (unsigned j=0;j+1<count;j++) {
        if (ins[j].kind!=JMP) continue;
        bool reachable=false;
        for (unsigned t=j+1;t<count;t++) if (is_label[t]) { reachable=true; break; }
        if (!reachable) {
            length=b->data->offsets[j+1];
            count=j+1;
            break;
        }
    }
    bool live=true, live_cf=true, want_nzcv=false;
    bool live_before[MAX_INS]={false}, live_after[MAX_INS]={false};
    bool live_cf_before[MAX_INS]={false};
    for (unsigned j=count;j--;) {
        Ins *i=&ins[j];
        if (is_label[j]) { live=true; live_cf=true; want_nzcv=false; }
        live_after[j]=live;
        i->keep_nzcv=want_nzcv;
        i->keep_cf=live_cf;
        if (i->kind==JCC || i->kind==SET || i->kind==CMOV ||
            ((i->kind==ADC || i->kind==SBB) && i->width>=4 && !i->load && !i->store) ||
            ((i->kind==INC || i->kind==DEC) && live_cf && !i->load && !i->store))
            want_nzcv=true;
        else if (i->kind<=ROR || i->kind==NEG || i->kind==CMPXCHG || i->kind==XADD ||
                 i->kind==IMUL || i->kind==BIT || i->kind==BSF || i->kind==BSR ||
                 i->kind==SHRD || i->kind==SHLD || i->kind==JMP ||
                 i->kind==CALL || i->kind==RET || (i->kind==VECTOR && i->lanes==FP_COMPARE))
            want_nzcv=false;
        if (i->kind<=ROR) {
            i->preserve=live;
            bool nz_shift=!i->variable && (i->imm&(i->width==8 ? 63u : 31u))!=0;
            if (i->kind==ADC || i->kind==SBB) {
                live=true; live_cf=true;
            } else if (i->kind==INC || i->kind==DEC) {
                if (!live_cf) live=false;
            } else if (i->kind==ROL || i->kind==ROR) {
                if (nz_shift) live_cf=false;
            } else if (i->kind>=SHL && i->kind<=SAR) {
                if (nz_shift) { live=false; live_cf=false; }
            } else {
                live=false; live_cf=false;
            }
        }
        if (i->kind==NEG) { i->preserve=live; live=false; live_cf=false; }
        if (i->kind==IMUL) { i->preserve=live; }
        if (i->kind==VECTOR && i->lanes==FP_COMPARE) { i->preserve=live; }
        if (i->kind==VECTOR && (i->width<16 || i->lanes==PACK_MATH || i->lanes==PACK_SELECT || i->lanes==PACK_CAST) && i->neon) { live=true; live_cf=true; }
        if (i->kind==DIV32 || i->kind==IDIV32 || i->kind==DIV_WIDE) { live=true; live_cf=true; }
        if (i->load || i->store || i->kind==MMX || i->kind==X87_REG || i->kind==X87_OP || i->kind==X87_ARITH ||
            i->kind==INDIRECT || i->kind==JMP || i->kind==PUSHFLAGS || i->kind==CALL || i->kind==RET) {
            live=true; live_cf=true;
        }
        if (i->kind==SET || i->kind==CMOV) {
            live=true;
            if (i->cc==2 || i->cc==3 || i->cc==6 || i->cc==7) live_cf=true;
        }
        if (i->kind==JCC) {
            live=true;
            if (!fwd_target[j] || live_cf_before[fwd_target[j]] || i->cc==2 || i->cc==3 || i->cc==6 || i->cc==7) live_cf=true;
        }
        live_before[j]=live;
        live_cf_before[j]=live_cf;
    }
    e=(Emit){
        .block_count=count,
        .allow_direct=(length<=room && sl->valid_tag!=0),
        .direct_vtag=sl->valid_tag,
        .direct_l2=sl->l2,
        .hvf_code_va=HVF_ENG_VA+HVF_O_CODE,
        .fast_x87=c->fast_x87,
        .hvf=true,
        .hvf_wide=wide,
        .direct_lea=c->direct_lea,
        .smp=c->smp, // LOCK atomics; store order comes from the vCPU's TSO mode
        .hvf_tsc=h->tsc_inline,
        .daz=b->daz,
        .directed=b->directed
    };
    unsigned block_start=e.len;
    word(&e,0xf100018cu | (count<<10)); // subs x12,x12,#count
    unsigned budget_br=e.len;
    word(&e,0x5400000bu); // b.lt exit_budget
    bool terminal_jcc_loop=(ins[count-1].kind==JCC && ins[count-1].imm==b->pc);
    uint8_t defer_cmp[MAX_INS]={0};
    for (unsigned j=0;j+1<count;j++) {
        Ins *ci=&ins[j];
        const Ins *ji=&ins[j+1];
        if ((ji->kind==SET || ji->kind==CMOV) && !ji->load && !ji->store && !is_label[j+1] && !live_after[j+1]) {
            if (ci->kind==VECTOR && ci->lanes==FP_COMPARE && arm_cond(ji->cc,4)>=0)
                ci->preserve=false;
            else if ((ci->kind==CMP || ci->kind==TEST) && !ci->load && !ci->store && arm_cond(ji->cc,1)>=0 &&
                     ci->width>=4 && ci->dst<8 && (ci->src<8 || ci->src==NONE))
                defer_cmp[j]=1;
            continue;
        }
        if (ji->kind!=JCC || is_label[j+1]) continue;
        if (ci->kind==VECTOR && ci->lanes==FP_COMPARE && arm_cond(ji->cc,4)>=0) {
            if (fwd_target[j+1]) {
                if (!live_after[j+1] && !live_before[fwd_target[j+1]]) ci->preserve=false;
            } else if (!live_after[j+1] && !(terminal_jcc_loop && j+1==count-1)) {
                ci->preserve=false;
                defer_cmp[j]=3;
            }
            continue;
        }
        if ((ci->kind!=CMP && ci->kind!=TEST) || ci->store || arm_cond(ji->cc,1)<0) continue;
        if (ci->load) {
            bool ok_mem_cmp=ci->read==ci->width && (
                (ci->dst<8 && ci->width>=4) ||
                (ci->dst==NONE && (ci->width==4 || ci->width==8 || ci->width==1) &&
                 (ci->src<8 || ci->src==NONE)));
            if (ok_mem_cmp && fwd_target[j+1] && !live_after[j+1] && !live_before[fwd_target[j+1]])
                ci->preserve=false;
            continue;
        }
        bool ok_narrow_test=ci->kind==TEST && ci->width<4 && (ji->cc==4 || ji->cc==5) &&
                            (ci->dst<8 || ci->dst>=HIGH_BYTE) &&
                            (ci->src==NONE || ci->src==ci->dst);
        if (!ok_narrow_test && (ci->width<4 || ci->dst>=8 || (ci->src>=8 && ci->src!=NONE))) continue;
        if (fwd_target[j+1]) {
            if (!live_after[j+1] && !live_before[fwd_target[j+1]]) defer_cmp[j]=1;
        } else if (!live_after[j+1] && !(terminal_jcc_loop && j+1==count-1)) {
            defer_cmp[j]=2;
        }
    }
    for (unsigned j=0;j<count;j++) {
        b->data->arm_off[j]=(uint16_t)e.len;
        ins_pos[j]=e.len;
        if (is_label[j]) { e.nzcv=0; e.flags_clean=false; e.xmm_z64=0; e.xmm_z32=0; e.user_safe=0; e.mmx_run=0; }
        if (defer_cmp[j]==1 || defer_cmp[j]==2) {
            emit_cmp_test_only(&e,&ins[j],ins[j+1].cc);
            continue;
        }
        if (ins[j].kind==JMP && j+1<count) {
            if (fwd_target[j]) {
                unsigned skipped=fwd_target[j]-(j+1);
                if (skipped) word(&e,0x9100018cu | (skipped<<10));
                e.taken[j]=e.len;
                word(&e,0x14000000u);
            } else {
                unsigned rem=count-(j+1);
                if (rem) word(&e,0x9100018cu | (rem<<10));
                if (ins[j].imm==b->pc)
                    word(&e,0x14000000u | ((block_start-e.len)&0x3ffffffu));
                else
                    emit_const_dispatch(&e,ins[j].imm);
            }
            e.nzcv=0;
        } else if (ins[j].kind==JCC && (j+1<count || !terminal_jcc_loop)) {
            int cond=arm_cond(ins[j].cc,e.nzcv);
            if (cond>=0) {
                e.taken[j]=e.len;
                word(&e,0x54000000u | (unsigned)cond);
            } else {
                check(&e,ins[j].cc);
                e.nzcv=0;
                e.taken[j]=e.len;
                word(&e,0xb5000000u);
            }
        } else if (terminal_jcc_loop && j+1==count) {
            int cond=arm_cond(ins[j].cc,e.nzcv);
            if (cond>=0) {
                word(&e,0x54000000u | (((block_start-e.len)&0x7ffffu)<<5) | (unsigned)cond);
            } else {
                check(&e,ins[j].cc);
                word(&e,0xb5000000u | (((block_start-e.len)&0x7ffffu)<<5));
            }
            emit_const_dispatch(&e,ins[j].next);
        } else {
            emit_one(&e,&ins[j],j);
            hvf_clear_user_safe(&e,&ins[j]);
        }
    }
    b->data->arm_off[count]=(uint16_t)e.len;
    if (!terminal_jcc_loop) {
        Kind last_k=ins[count-1].kind;
        if (last_k==JMP && ins[count-1].imm==b->pc) {
            word(&e,0x14000000u | ((block_start-e.len)&0x3ffffffu));
        } else if (last_k==RET || last_k==INDIRECT) {
            emit_jc_dispatch(&e);
        } else {
            uint64_t target_pc=(last_k==JMP || last_k==CALL) ? ins[count-1].imm : ins[count-1].next;
            emit_const_dispatch(&e,target_pc);
        }
    }
    if (!e.overflow) e.words[budget_br]|=(e.len-budget_br)<<5;
    word(&e,0x9100018cu | (count<<10));
    literal(&e,2,b->pc);
    emit_tramp(&e,TRAMP_BUDGET,false);
    unsigned fail_tail_br[MAX_INS]={0}, fail_tail_count=0;
    for (unsigned j=0;j<count;j++) if (e.fail[j] || e.retry[j] || e.guard_fail[j] || e.guard_fail2[j] || (j==count-1 && e.terminal_fail)) {
        if (!e.overflow) {
            if (e.retry[j]) e.words[e.retry[j]]|=(e.len-e.retry[j])<<5;
            if (e.fail[j]) e.words[e.fail[j]]|=(e.len-e.fail[j])<<5;
            if (e.guard_fail[j]) e.words[e.guard_fail[j]]|=((e.len-e.guard_fail[j])&0x3fffu)<<5;
            if (e.guard_fail2[j]) e.words[e.guard_fail2[j]]|=((e.len-e.guard_fail2[j])&0x3fffu)<<5;
            if (j==count-1 && e.terminal_fail)
                e.words[e.terminal_fail]|=(e.len-e.terminal_fail)<<5;
        }
        literal(&e,1,j);
        literal(&e,4,b->data->offsets[j]);
        fail_tail_br[fail_tail_count++]=e.len;
        word(&e,0x14000000u);
    }
    bool has_block_pointer=fail_tail_count!=0;
    if (has_block_pointer) {
        e.len--;
        fail_tail_count--;
        for (unsigned k=0;k<fail_tail_count;k++)
            if (!e.overflow) e.words[fail_tail_br[k]]|=(e.len-fail_tail_br[k])&0x3ffffffu;
        literal(&e,2,b->pc);
        literal(&e,3,(uint64_t)(uintptr_t)b);
        literal(&e,16,count);
        emit_tramp(&e,TRAMP_FAIL,false);
    }
    for (unsigned j=0;j<count;j++) if (e.taken[j]) {
        if (fwd_target[j]) {
            unsigned t=fwd_target[j];
            if (ins[j].kind==JMP) {
                if (!e.overflow) e.words[e.taken[j]]|=(ins_pos[t]-e.taken[j])&0x3ffffffu;
                continue;
            }
            unsigned skipped=t-(j+1);
            if (!skipped) {
                if (!e.overflow) e.words[e.taken[j]]|=((ins_pos[t]-e.taken[j])&0x7ffffu)<<5;
            } else {
                if (!e.overflow) e.words[e.taken[j]]|=(e.len-e.taken[j])<<5;
                word(&e,0x9100018cu | (skipped<<10));
                word(&e,0x14000000u | ((ins_pos[t]-e.len)&0x3ffffffu));
            }
            continue;
        }
        if (!e.overflow) e.words[e.taken[j]]|=(e.len-e.taken[j])<<5;
        if (j>0 && defer_cmp[j-1]==2) emit_cmp_test_lazy(&e,&ins[j-1]);
        else if (j>0 && defer_cmp[j-1]==3) {
            e.flags_clean=false;
            emit_clear_lazy_flags(&e);
            word(&e,0x1a9f27ebu);
            word(&e,0x1a9f17e7u);
            transfer(&e,false,10,19,offsetof(X86System,frame.rflags),8);
            literal(&e,8,0x8d5);
            word(&e,0x8a28014au);
            word(&e,0xaa0b014au);
            word(&e,0xaa07194au);
            transfer(&e,true,10,19,offsetof(X86System,frame.rflags),8);
        }
        unsigned rem=count-(j+1);
        if (rem) word(&e,0x9100018cu | (rem<<10));
        if (ins[j].imm==b->pc)
            word(&e,0x14000000u | ((block_start-e.len)&0x3ffffffu));
        else
            emit_const_dispatch(&e,ins[j].imm);
    }
    if (e.overflow) {
        if (count>1) { max_count=count/2; goto retry_hvf; }
        goto done_hvf;
    }
    // Failure tails contain an absolute pointer to this private block.
    if (cache && !has_block_pointer)
        hc_insert(h,b,mode,code,count,length,&e);
publish_hvf:;
    uint32_t base=h->code_used;
    h->code_used+=e.len;
    for (unsigned j=0;j<e.patch_count;j++) {
        TrampPatch p=e.patches[j];
        int32_t delta=(int32_t)h->tramp[p.target]-(int32_t)(base+p.pos);
        e.words[p.pos]=(p.link ? 0x94000000u : 0x14000000u) | ((uint32_t)delta & 0x3ffffffu);
    }
    for (unsigned j=0;j<e.edge_count;j++) {
        if (e.edges[j].resolved) {
            int32_t delta=(int32_t)e.edges[j].target_word-(int32_t)(base+e.edges[j].pos);
            e.words[e.edges[j].pos]=0x14000000u | ((uint32_t)delta & 0x3ffffffu);
        }
    }
    hvf_keep_edges(b->data,&e);
    memcpy(h->code+base,e.words,4u*e.len);
    hvf_code_written(h,base,e.len);
    for (unsigned j=0;j<e.edge_count;j++) {
        if (!e.edges[j].resolved)
            hvf_record_pending(h,sl->valid_tag,e.edges[j].target_pc,base+e.edges[j].pos);
    }
    if (h->alloc_count==h->alloc_cap) {
        unsigned ncap=h->alloc_cap*2u;
        HVFAllocEntry *na=realloc(h->alloc_order,(size_t)ncap*sizeof(HVFAllocEntry));
        if (na) { h->alloc_order=na; h->alloc_cap=ncap; }
    }
    if (h->alloc_count<h->alloc_cap) {
        HVFAllocEntry *ae=&h->alloc_order[h->alloc_count++];
        ae->start_word=base;
        ae->end_word=base+e.len;
        ae->pc=wide ? b->pc : (uint32_t)b->pc;
        ae->count=(uint8_t)count;
        memcpy(ae->offsets,b->data->offsets,count);
        memcpy(ae->arm_off,b->data->arm_off,(count+1u)*sizeof(uint16_t));
    }
    if (code!=b->data->bytes) memcpy(b->data->bytes,code,length);
    b->data->arena_word=base;
    hvf_put_tail(h,b,wide,sl->valid_tag);
    b->entry_va=HVF_ENG_VA+HVF_O_CODE+4u*(uint64_t)base;
    b->len=(uint8_t)length;
    b->count=(uint8_t)count;
    if (e.edge_count) b->flags|=BF_DIRECT;
    c->stats.compiled++;
done_hvf:
#ifdef PT_XNU_PROFILE
    c->stats.compile_ns+=clock_gettime_nsec_np(CLOCK_UPTIME_RAW)-t0;
#else
    (void)0;
#endif
}

static inline bool dbt_has_code_pt_bank(const X86DBT *c, uint64_t pfn)
{
    return pfn<c->page_role_cap && c->code_lines_gen[pfn]==c->role_gen && c->code_pt_banks[pfn]!=0;
}

// With ready, only what exists: no page walk, no translation, and no block that
// another address space uses. NULL when there is none.
static HVFBlock *find_hvf(X86DBT *c, X86HVF *h, HVFSlot *sl, uint64_t pc, X86Memory *mem, bool ready)
{
    bool wide=sl->wide;
    uint32_t wide_flag=wide ? BF_WIDE : 0;
    uint64_t cur_vpn=pc>>12;
    CacheBank *bk=c->cur;
    const uint8_t *found_page=NULL;
    FetchEntry *fe=&bk->fetch_cache[(cur_vpn^(cur_vpn>>8))&FETCH_MASK];
    if (fe->gen==bk->fetch_gen && fe->vpn==cur_vpn) {
        found_page=fe->page;
    } else {
        if (ready) return NULL;
        for (unsigned tries=0;tries<8;tries++) {
            X86Path fpath;
            X86Walk fw=x86_walk_traced(mem,pc,X86_FETCH,true,&fpath);
            if (fw.status!=X86_MAPPED) return NULL;
            uint64_t code_pfn=fw.physical>>12;
            found_page=mem->ram+(code_pfn<<12);
            if (!mark_code_and_path(c,code_pfn,&fpath)) break;
        }
        fetch_insert(bk,cur_vpn,found_page);
        if (h->pt_dirty) hvf_flush_all_pt_now(h);
    }
    const uint8_t *code=found_page+(pc&4095u);
    unsigned page_room=4096u-(unsigned)(pc&4095u);
    unsigned room=page_room;
    uint8_t window[15];
    if (!ready && room<15 && pc<=UINT64_MAX-15u && (wide || pc<=UINT32_MAX-15u)) {
        X86Walk next=x86_walk_ready(mem,pc+room,X86_FETCH,true,NULL);
        if (next.status==X86_MAPPED) {
            memcpy(window,code,room);
            memcpy(window+room,mem->ram+next.physical,15u-room);
            code=window;
            room=15;
        }
    }
    if (!ready && h->code_used+MAX_WORDS+HVF_TAIL_WORDS>h->tail_low) hvf_flush_arena_now(h);
    unsigned hash=(unsigned)((pc*UINT64_C(0x9e3779b97f4a7c15))>>48);
    HVFBlock *row=h->blocks[hash], *b=NULL, *empty_way=NULL, *stale_direct=NULL;
    uint64_t found_pfn=(uint64_t)(found_page-mem->ram)>>12;
    bool saw_stale=false, forward=false;
    bool no_simd=hvf_no_simd(sl), daz=hvf_daz(sl), directed=hvf_directed(sl);
    for (unsigned j=0;j<HVF_WAYS;j++) {
        if (!row[j].heat) { if (!empty_way) empty_way=&row[j]; continue; }
        if (no_simd && (row[j].flags&BF_SIMD) && !row[j].simd_first) continue;
        if ((row[j].flags&BF_SIMD) && row[j].daz!=daz) continue;
        if ((row[j].flags&BF_LAZY) && row[j].directed!=directed) continue;
        if (row[j].pc==pc && (row[j].flags&BF_WIDE)==wide_flag) {
            HVFBlock *cand=&row[j];
            if (cand->count && !cand->closed && cand->valid_gen==sl->valid_tag && cand->len<=page_room)
                return cand;
            if (cand->count && !cand->closed && cand->valid_gen==sl->valid_tag && h->page_lists) {
                // One instruction across two pages, both of them watched.
                const HVFPageLink *l=&h->page_links[2u*(uint32_t)(cand-&h->blocks[0][0])];
                if (l[0].page==found_pfn+1 && l[1].page) return cand;
            }
            if (cand->closed && cand->valid_gen==sl->valid_tag && !cand->shared) {
                // This space's own block, and nobody else's: its jumps still
                // lead to this space's blocks. The same bytes need only its
                // first word back; for others, whoever jumps to the old code
                // is sent on to the new.
                if (cand->len<=page_room && matches_hvf(cand,code)) {
                    hvf_open_block(h,cand);
                    hvf_link_page(h,cand,0,found_pfn);
                    if (mark_code_lines(c,found_pfn,(unsigned)(pc&4095u),cand->len) &&
                        !code_settled(c,mem->ram,found_page+(pc&4095u),cand->data->bytes,cand->len)) return NULL;
                    return cand;
                }
                if (ready) return NULL;
                c->stats.invalidated++;
                forward=true;
                b=cand;
                break;
            }
            if (cand->flags&BF_DIRECT) {
                bool live_other=false;
                for (unsigned si=0;si<HVF_SLOTS;si++) {
                    if (h->slots[si].valid && h->slots[si].valid_tag==cand->valid_gen) { live_other=true; break; }
                }
                if (!live_other && cand->count && cand->len<=page_room && sl->valid_tag &&
                    matches_hvf(cand,code) && hvf_rebind(h,sl,cand)) {
                    hvf_link_page(h,cand,0,found_pfn);
                    c->hvf_rebound++;
                    if (mark_code_lines(c,found_pfn,(unsigned)(pc&4095u),cand->len) &&
                        !code_settled(c,mem->ram,found_page+(pc&4095u),cand->data->bytes,cand->len)) return NULL;
                    return cand;
                }
                if (!live_other && !stale_direct) stale_direct=cand;
                saw_stale=true;
                continue;
            }
            bool others=cand->count && (cand->shared || hvf_tag_live(h,cand->valid_gen));
            if (ready && (others || !cand->count || cand->len>page_room || !matches_hvf(cand,code))) return NULL;
            // Compile an instruction across two pages again: used as it is,
            // nobody would watch its second page for this address space.
            if ((cand->closed && others) || (cand->count && cand->len>page_room) || cand->len>room || (!cand->count && cand->len<15 && cand->len<room) || !matches_hvf(cand,code)) {
                c->stats.invalidated++;
                b=cand;
                break;
            }
            if (cand->count && cand->len<=page_room) {
                uint32_t node=2u*(uint32_t)(cand-&h->blocks[0][0]);
                if (!others) {
                    hvf_open_block(h,cand);
                    hvf_set_owner(h,cand,sl->valid_tag);
                    hvf_link_page(h,cand,0,found_pfn);
                } else {
                    hvf_set_owner(h,cand,0);
                    cand->shared=true;
                    if (h->page_lists && h->page_links[node].page!=found_pfn+1) hvf_page_coarse(h,found_pfn);
                }
                cand->valid_gen=sl->valid_tag;
                if (mark_code_lines(c,found_pfn,(unsigned)(pc&4095u),cand->len) &&
                    !code_settled(c,mem->ram,found_page+(pc&4095u),cand->data->bytes,cand->len)) return NULL;
            }
            return cand;
        }
    }
    if (ready) return NULL;
    c->cstat[b ? 2 : saw_stale ? 1 : 3]++;
    if (!b) b=empty_way ? empty_way : stale_direct;
    for (unsigned j=0;!b && j<HVF_WAYS;j++) // one that no address space can reach
        if (!row[j].count || (!row[j].shared && !hvf_tag_live(h,row[j].valid_gen))) b=&row[j];
    if (!b) b=&row[(pc>>2)&(HVF_WAYS-1)];
    HVFBlockData *d=b->data;
    uint32_t old_word=d->arena_word;
    if (forward) h->stats_page[6]++;
    else if (b->count && b->closed) h->stats_page[4]++;
    // Libraries sit at one address in many programs, more than there are
    // ways. Closing another one's copy would have them take turns translating
    // it, so that copy runs on, and its page is no longer tracked block by block.
    hvf_forget_block(h,b,b->pc==pc && b->valid_gen!=sl->valid_tag && hvf_tag_live(h,b->valid_gen));
    if (!forward) d->door=0;
    *b=(HVFBlock){.pc=pc,.flags=wide_flag,.data=d,.heat=3,.len=(uint8_t)(room<15 ? room : 15)};
    memcpy(b->data->bytes,code,b->len);
    compile_hvf(c,h,sl,b,code,room);
    if (b->count) {
        uint64_t pfn1=found_pfn;
        hvf_link_page(h,b,0,pfn1);
        if (b->len<=page_room) {
            b->valid_gen=sl->valid_tag;
            if (mark_code_lines(c,pfn1,(unsigned)(pc&4095u),b->len) &&
                !code_settled(c,mem->ram,found_page+(pc&4095u),d->bytes,b->len)) { d->door=0; return NULL; }
        } else if (wide || cur_vpn+1<(UINT64_C(1)<<20)) {
            uint64_t vpn2=cur_vpn+1;
            const uint8_t *page2=NULL;
            FetchEntry *fe2=&bk->fetch_cache[(vpn2^(vpn2>>8))&FETCH_MASK];
            if (fe2->gen==bk->fetch_gen && fe2->vpn==vpn2) {
                page2=fe2->page;
            } else {
                for (unsigned tries=0;tries<8;tries++) {
                    X86Path path2;
                    X86Walk w2=x86_walk_traced(mem,vpn2<<12,X86_FETCH,true,&path2);
                    page2=w2.status==X86_MAPPED ? mem->ram+(w2.physical&~UINT64_C(4095)) : NULL;
                    if (!page2 || !mark_code_and_path(c,w2.physical>>12,&path2)) break;
                }
                if (page2) {
                    fetch_insert(bk,vpn2,page2);
                    if (h->pt_dirty) hvf_flush_all_pt_now(h);
                }
            }
            if (!page2) { b->count=0; return b; }
            hvf_link_page(h,b,1,(uint64_t)(page2-mem->ram)>>12);
            b->valid_gen=sl->valid_tag;
            // Both are marked before either is compared. The second page may
            // have been read before it was tracked at all.
            mark_code_lines(c,pfn1,(unsigned)(pc&4095u),page_room);
            mark_code_lines(c,(uint64_t)(page2-mem->ram)>>12,0,b->len-page_room);
            if (!code_settled(c,mem->ram,found_page+(pc&4095u),d->bytes,page_room) ||
                !code_settled(c,mem->ram,page2,d->bytes+page_room,b->len-page_room)) { d->door=0; return NULL; }
        } else {
            b->count=0;
        }
        if (forward && b->count) {
            uint32_t door=hvf_door(h,b);
            if (door) hvf_set_code(h,old_word,0x14000000u | ((door-old_word)&0x3ffffffu));
        }
    }
    if (!b->count) d->door=0;
    return b;
}

// Under SMP, register the page-table pages of a walk before its result goes
// into slot si's shadow tables. From then on a peer vCPU's write to one of
// them invalidates the slot (x86_dbt_smp_code_written). True when a page was
// new for the slot: the caller walks again, because a peer may have changed
// an entry between the walk and the registration.
static bool hvf_smp_track_path(X86DBT *c, X86HVF *h, unsigned si, const X86Path *path)
{
    X86SMP *smp=c->smp_ptr;
    if (!smp || !h->pt_mark) return false;
    bool fresh=false, wait=false;
    uint32_t bit=1u<<si;
    for (unsigned j=0;j<path->count;j++) {
        uint64_t pfn=path->slots[j]>>12;
        if (pfn>=h->pt_mark_cap) continue;
        uint32_t marked=__atomic_load_n(&h->pt_mark[pfn],__ATOMIC_RELAXED);
        if (marked&bit) continue;
        uint32_t before=__atomic_fetch_or(&h->pt_mark[pfn],bit,__ATOMIC_SEQ_CST);
        x86_smp_mark_shadow_pt(smp,c->apic_id,pfn);
        fresh=true;
        // Peers announce writes to it already when another slot of this vCPU
        // depends on it, and a slot clears by the marks as they are then: a
        // second walk is enough.
        if (!before || __atomic_load_n(&h->ext_slots,__ATOMIC_SEQ_CST) ||
            __atomic_load_n(&h->ext_entry_n,__ATOMIC_SEQ_CST)) wait=true;
    }
    if (fresh && !wait) h->stats_marks_shared++;
    if (wait) {
        h->stats_quiesce++;
        if (!x86_smp_quiesce(smp,c->apic_id)) h->stats_quiesce_timeouts++;
        // Peers saw this vCPU leave its slice. Make that true for its own
        // writable translations as well.
        if (peer_marked_writable(c,smp)) flush_all_write_tlbs(c);
    }
    return fresh;
}

static X86Walk hvf_walk(X86DBT *c, X86HVF *h, unsigned si, X86Memory *mem, uint64_t va,
                        X86Access access, bool ready, X86Path *path)
{
    for (unsigned tries=0;;tries++) {
        X86Walk w=ready ? x86_walk_ready(mem,va,access,true,path) : x86_walk_traced(mem,va,access,true,path);
        if (w.status!=X86_MAPPED || tries==7 || !hvf_smp_track_path(c,h,si,path)) return w;
    }
}

// A page another vCPU executes from, walks through or monitors must not be
// writable in the shadow tables: stores to it have to be announced.
static bool hvf_smp_peer_sensitive(const X86DBT *c, uint64_t pfn)
{
    X86SMP *smp=c->smp_ptr;
    if (!smp) return false;
    uint8_t m=pfn<smp->code_pages_cap ? __atomic_load_n(&smp->code_pages[pfn],__ATOMIC_ACQUIRE) : 0;
    if (((m | (m>>4)) & 0x0fu) & ~(1u<<c->apic_id)) return true;
    for (unsigned vi=0;vi<smp->ncpu;vi++) {
        if (__atomic_load_n(&smp->vcpu[vi].monitor_armed,__ATOMIC_RELAXED) &&
            pfn==(__atomic_load_n(&smp->vcpu[vi].monitored_line,__ATOMIC_RELAXED)>>12)) return true;
    }
    return false;
}

// Whether a block may run with the FPU state as it is.
static inline bool hvf_may_run(const X86System *s, uint32_t flags, bool fpcr_ok)
{
    if ((flags&BF_SIMD) && (!(s->cr4&512) || (s->cr0&12))) return false;
    if (!(flags&BF_SCALAR)) return true;
    return (s->mxcsr&0x1f80)==0x1f80 && (!(flags&BF_MATH) || fpcr_ok);
}

// The guest is about to run b. In a new address space, or after its code was
// dropped, the blocks behind it are mostly there and only have to be linked
// again, but each would cost an exit of its own. Follow the jumps from b, and
// the way back to it from a call, and link what is ready.
static void hvf_link_ahead(X86DBT *c, X86HVF *h, HVFSlot *sl, HVFBlock *b, const X86System *s,
                           X86Memory *mem, bool fpcr_ok)
{
    enum { AHEAD=32 };
    HVFBlock *queue[AHEAD+1];
    unsigned head=0, tail=0;
    queue[tail++]=b;
    while (head<tail) {
        const HVFBlock *from=queue[head++];
        const HVFBlockData *d=from->data;
        unsigned edges=d->edge_count<=HVF_EDGES ? d->edge_count : 0;
        for (unsigned j=0;j<=edges && tail<=AHEAD;j++) {
            uint64_t pc=j<edges ? d->edges[j].target_pc : from->pc+from->len;
            if (!sl->wide) pc=(uint32_t)pc;
            else if (pc>=(UINT64_C(1)<<47)) continue;
            if (l2_jc_lookup(sl->l2,pc)) continue;
            HVFBlock *to=find_hvf(c,h,sl,pc,mem,true);
            if (!to || !hvf_may_run(s,to->flags,fpcr_ok)) continue;
            jc_insert(sl->l1,sl->l2,pc,(void *)(uintptr_t)to->entry_va);
            if (to->flags&BF_MATH) sl->jc_has_math=true;
            hvf_patch_pending(h,sl->valid_tag,pc,to->data->arena_word);
            h->stats_ahead++;
            queue[tail++]=to;
        }
    }
}

// An instruction without its operands, for the profile: the last opcode
// byte, the map (none, 0F, 0F38, 0F3A), the prefix (none, 66, F2, F3) and
// the register field of the byte that follows.
static unsigned hvf_stop_key(const uint8_t *b, size_t n, bool wide)
{
    unsigned i=0, prefix=0, map=0;
    for (;i<n;i++) {
        if (b[i]==0x66) { if (!prefix) prefix=1; }
        else if (b[i]==0xf2 || b[i]==0xf3) prefix=b[i]-0xf0u;
        else if (b[i]!=0xf0 && b[i]!=0x65 && b[i]!=0x67 && b[i]!=0x2e) break;
    }
    if (wide && i<n && (b[i]&0xf0)==0x40) i++;
    if (i<n && b[i]==0x0f) {
        map=1;
        if (++i<n && (b[i]==0x38 || b[i]==0x3a)) map=b[i++]==0x38 ? 2 : 3;
    }
    if (i>=n) return 0;
    unsigned field=i+1<n ? (b[i+1]>>3)&7u : 0;
    return b[i] | map<<8 | prefix<<10 | field<<12;
}

// Follow the entries that peers announced. The slots of one that cannot be
// followed go to ext_slots, its page to ext_pfns like any other.
static void hvf_follow_peers(X86DBT *c, X86HVF *h, bool pae)
{
    struct { uint64_t old; uint32_t pfn, off; } list[32];
    os_unfair_lock_lock(&h->ext_lock);
    uint32_t n=h->ext_entry_n;
    memcpy(list,h->ext_entries,n*sizeof *list);
    __atomic_store_n(&h->ext_entry_n,0u,__ATOMIC_SEQ_CST);
    os_unfair_lock_unlock(&h->ext_lock);
    const uint8_t *ram=atomic_load_explicit(&c->ext_ram,memory_order_relaxed);
    if (!h->unsettled) h->unsettled=calloc(UNSETTLED,sizeof *h->unsettled);
    // First those that had not changed the last time, then the new ones.
    UnsettledEntry again[UNSETTLED];
    uint32_t olds=h->unsettled_n;
    if (olds) memcpy(again,h->unsettled,olds*sizeof *again);
    h->unsettled_n=0;
    for (uint32_t j=0;j<olds+n;j++) {
        bool first=j>=olds;
        uint32_t k=j-olds;
        uint32_t pfn=first ? list[k].pfn : again[j].pfn, off=first ? list[k].off : again[j].off;
        uint32_t slots=pfn<h->pt_mark_cap ? __atomic_load_n(&h->pt_mark[pfn],__ATOMIC_SEQ_CST) : 0;
        if (!slots) continue;
        bool landed=!first && peer_store_landed(c,again[j].seq);
        uint64_t old=first ? list[k].old : again[j].old;
        uint64_t now=__atomic_load_n((const uint64_t *)(ram+((uint64_t)pfn<<12)+off),__ATOMIC_ACQUIRE);
        if (now==old) {
            if (landed) { h->stats_narrow[2]++; continue; }
            if (first ? settle_later(c,h->unsettled,&h->unsettled_n,pfn,off,old) : h->unsettled!=NULL) {
                if (!first) h->unsettled[h->unsettled_n++]=again[j];
                continue;
            }
        }
        // Software's bits, and writable, accessed or dirty being set, take
        // nothing away.
        const uint64_t soft=UINT64_C(0x7ff0000000000e00);
        if (pae && now!=old && (now&1) && !((old^now)&~(soft|0x62u)) && !(old&~now&0x62u)) { h->stats_narrow[2]++; continue; }
        uint64_t frame=(old&UINT64_C(0x000ffffffffff000))>>12;
        uint32_t base=pfn<HVF_PAGES ? h->page_base[pfn] : 0;
        if (now!=old && pae && base && !(old&0x80u) && (frame>=c->page_role_cap || !(get_role(c,frame)&ROLE_PT))) {
            uint64_t va=((uint64_t)(base-1u)<<21) | ((uint64_t)(off>>3)<<12);
            for (unsigned i=0;i<HVF_SLOTS;i++) if (slots&(1u<<i)) hvf_drop_leaf(h,i,va);
            h->stats_narrow[2]++;
            continue;
        }
        h->stats_narrow[3]++;
        __atomic_store_n(&h->ext_pfns[__atomic_fetch_add(&h->ext_pfn_wr,1u,__ATOMIC_RELAXED)&63u],pfn+1u,__ATOMIC_RELEASE);
        __atomic_fetch_or(&h->ext_slots,slots,__ATOMIC_SEQ_CST);
    }
}

static unsigned run_blocks_hvf(X86DBT *c, X86Memory *mem, X86System *s, unsigned limit)
{
    bool wide=s->code64;
    if (!wide) {
        for (unsigned gi=0;gi<8;gi++) {
            uint64_t v=s->frame.gpr[gi];
            if (v>=UINT64_C(0xfffffff100000000)) return 0;
        }
    } else if (s->frame.rip>=(UINT64_C(1)<<47)) {
        return 0;
    }
    X86HVF *h=x86_hvf_ensure(&c->hvf,mem);
    if (!h) return 0;
    if (c->smp) {
        if (!hvf_smp_setup(h,c->smp_ptr ? c->smp_ptr->cnt_freq : 0)) return 0;
        if (h->unsettled_n || __atomic_load_n(&h->ext_entry_n,__ATOMIC_SEQ_CST)) hvf_follow_peers(c,h,(s->cr4&32)!=0);
        uint32_t ext=__atomic_exchange_n(&h->ext_slots,0u,__ATOMIC_SEQ_CST);
        if (ext) {
            uint32_t pfns[64];
            unsigned npfn=0;
            for (unsigned k=0;k<64;k++) {
                uint32_t e=__atomic_exchange_n(&h->ext_pfns[k],0u,__ATOMIC_SEQ_CST);
                if (e && (e-1u)<h->pt_mark_cap) {
                    uint32_t pfn=e-1u;
                    ext|=__atomic_load_n(&h->pt_mark[pfn],__ATOMIC_SEQ_CST);
                    pfns[npfn++]=pfn;
                }
            }
            h->stats_ext_flushes++;
            for (unsigned i=0;i<HVF_SLOTS;i++) {
                if (ext&(1u<<i)) {
                    if (h->slots[i].valid) hvf_slot_clear_pt(h,&h->slots[i]);
                    else h->slots[i].pt_dirty=false;
                }
            }
            X86SMP *smp=c->smp_ptr;
            uint8_t sbit=(uint8_t)(0x10u<<c->apic_id);
            for (unsigned k=0;k<npfn;k++) {
                uint32_t pfn=pfns[k];
                uint32_t prev=__atomic_fetch_and(&h->pt_mark[pfn],~ext,__ATOMIC_SEQ_CST);
                if ((prev&~ext)==0 && smp && pfn<smp->code_pages_cap && !dbt_has_code_pt_bank(c,pfn))
                    __atomic_fetch_and(&smp->code_pages[pfn],(uint8_t)~sbit,__ATOMIC_SEQ_CST);
            }
        }
    }
    uint64_t entry_pc=wide ? s->frame.rip : (uint32_t)s->frame.rip;
    if (h->last_abort_pc==entry_pc && h->last_abort_cr3==mem->cr3) {
        h->last_abort_pc=UINT64_MAX;
        return 0;
    }
    h->last_abort_pc=UINT64_MAX;
    if (h->arena_dirty) hvf_flush_arena_now(h);
    if (h->pt_dirty) hvf_flush_all_pt_now(h);
    if (h->code_dirty) { hvf_flush_all_code_now(h); c->cstat[6]++; }
    // Constant for the slot: MXCSR's control bits are part of its key.
    uint32_t mxcsr_ctl=s->mxcsr&0xffc0u, fpcr;
    bool fpcr_ok=hvf_fpcr(mxcsr_ctl,&fpcr);
    if (!fpcr_ok) fpcr=0;
    HVFSlot *sl=NULL, *empty=NULL, *oldest=&h->slots[0];
    for (unsigned i=0;i<HVF_SLOTS;i++) {
        HVFSlot *cand=&h->slots[i];
        if (!cand->valid) { if (!empty) empty=cand; continue; }
        if (cand->lru<oldest->lru) oldest=cand;
        if (cand->cr3==mem->cr3 && cand->wide==wide && cand->cr0==s->cr0 && cand->cr4==s->cr4 &&
            cand->efer==s->efer && cand->mxcsr_ctl==mxcsr_ctl) {
            sl=cand;
            break;
        }
    }
    if (!sl) {
        sl=empty ? empty : oldest;
        sl->valid=true;
        sl->wide=wide;
        hvf_slot_clear_pt(h,sl);
        hvf_slot_clear_code(h,sl);
        c->cstat[4]++;
        sl->cr3=mem->cr3; sl->cr0=s->cr0; sl->cr4=s->cr4;
        sl->efer=s->efer; sl->mxcsr_ctl=mxcsr_ctl;
    } else {
        if (sl->pt_dirty) hvf_slot_clear_pt(h,sl);
        else if (sl->asid_dirty) { sl->asid=hvf_alloc_asid(h); sl->asid_dirty=false; }
        if (sl->code_dirty) { hvf_slot_clear_code(h,sl); c->cstat[5]++; }
    }
    sl->lru=++h->slot_clock;
    if (c->cur) c->cur->hvf_used=true;
    unsigned si=(unsigned)(sl-h->slots);
    unsigned total_ran=0;
    uint64_t old_copy=0; // the tail of a closed block that the last run ended in
    h->limit_hist[limit ? 31-__builtin_clz(limit) : 0]++;
    X86System *hsys=(X86System *)(h->eng+HVF_O_SYS);
    Slice *hs=(Slice *)(h->eng+HVF_O_SLICE);
    while (total_ran<limit) {
        if (h->arena_dirty) hvf_flush_arena_now(h);
        if (h->pt_dirty) hvf_flush_all_pt_now(h);
        if (h->code_dirty) { hvf_flush_all_code_now(h); c->cstat[6]++; }
        uint64_t pc=wide ? s->frame.rip : (uint32_t)s->frame.rip;
        if (wide && pc>=(UINT64_C(1)<<47)) break;
        HVFBlock *b=find_hvf(c,h,sl,pc,mem,false);
        if (old_copy) {
            c->stale_copies++;
            if (b && b->count) hvf_send_on(h,sl,b,old_copy);
            old_copy=0;
        }
        if (!b || !b->count) {
            h->stats_stop_untranslated++;
            if (b) h->stop_hist[hvf_stop_key(b->data->bytes,sizeof b->data->bytes,s->code64)]++;
            break;
        }
        if (b->count>limit-total_ran) {
            h->stats_stop_budget++;
            h->budget_hist[limit ? 31-__builtin_clz(limit) : 0]++;
            if (!total_ran) h->budget_zero_ran++;
            break;
        }
        uint32_t bf=b->flags;
        if ((bf&BF_SIMD) && (!(s->cr4&512) || (s->cr0&12))) { h->stats_stop_state++; break; }
        if (!hvf_may_run(s,bf,fpcr_ok)) break;
        jc_insert(sl->l1,sl->l2,pc,(void *)(uintptr_t)b->entry_va);
        if (bf&BF_MATH) sl->jc_has_math=true;
        if (sl->valid_tag) {
            hvf_patch_pending(h,sl->valid_tag,pc,b->data->arena_word);
            hvf_link_ahead(c,h,sl,b,s,mem,fpcr_ok);
            // It may have found that a peer had changed some code.
            if (h->code_dirty || sl->code_dirty || sl->pt_dirty) break;
        }
        *hsys=*s;
        memset(hs,0,sizeof *hs);
        if (c->smp_ptr) {
            // The offset only moves while every other vCPU is halted, so it
            // is stable for as long as this one runs.
#if defined(__aarch64__)
            if (h->tsc_inline) hvf_align_counter(h,false);
#endif
            uint64_t *clock=(uint64_t *)(h->eng+HVF_O_SLICE+HVF_SLICE_CLOCK);
            clock[0]=c->smp_ptr->host_t0_cnt;
            clock[1]=__atomic_load_n(&c->smp_ptr->tsc_offset,__ATOMIC_RELAXED);
        }
        uint64_t l1_va=hvf_eng_va(h,sl->l1->slots);
        hs->jump_cache=(JumpSlot *)(uintptr_t)l1_va;
        hs->l2_jc=(JumpSet *)(uintptr_t)hvf_eng_va(h,sl->l2->sets);
        hs->ticks_end=s->ticks+(uint64_t)limit;
        hs->xmm_mode=wide ? 2 : 1;
        uint64_t rem_budget=(uint64_t)(limit-total_ran);
        hs->remaining=(int64_t)rem_budget;
        hs->exit_block=(Block *)(uintptr_t)b->entry_va;
        hvf_settle(h,sl);
        uint64_t ttbr=hvf_eng_ipa(h,hvf_slot_l0(h,si)) | ((uint64_t)sl->asid<<48);
        if (ttbr!=h->last_ttbr) {
            hv_vcpu_set_sys_reg(h->vcpu,HV_SYS_REG_TTBR0_EL1,ttbr);
            h->last_ttbr=ttbr;
        }
        if (fpcr!=h->last_fpcr) {
            hv_vcpu_set_reg(h->vcpu,HV_REG_FPCR,fpcr);
            h->last_fpcr=fpcr;
        }
        if (l1_va!=h->last_x15) {
            hv_vcpu_set_reg(h->vcpu,HV_REG_X15,l1_va);
            h->last_x15=l1_va;
        }
        hv_vcpu_set_reg(h->vcpu,HV_REG_PC,HVF_ENG_VA+HVF_O_CODE+4u*h->tramp[TRAMP_ENTER]);
        hv_vcpu_set_reg(h->vcpu,HV_REG_CPSR,0x3c5);
        bool track_fpsr=((bf&BF_MATH) || sl->jc_has_math);
        h->stats_entries++;
        bool keep_looping=false;
        for (;;) {
            hvf_sync_code(h);
            if (hv_vcpu_run(h->vcpu)!=HV_SUCCESS) {
                h->disabled=true;
                goto exit_hvf;
            }
            if (h->exit->reason==HV_EXIT_REASON_CANCELED) continue;
            if (h->exit->reason!=HV_EXIT_REASON_EXCEPTION) {
                h->disabled=true;
                goto exit_hvf;
            }
            uint64_t syn=h->exit->exception.syndrome;
            uint32_t ec=(uint32_t)(syn>>26);
            uint32_t imm=(uint32_t)(syn&0xffffu);
#ifdef PT_XNU_PRIMARY
            if (ec==0x24u) {
                uint64_t ipa=h->exit->exception.physical_address;
                bool wnr=((syn>>6)&1u)!=0;
                if (hvf_vram_handle_fault(ipa,wnr)) continue;
            }
#endif
            if (ec==0x3cu && imm==0u) {
                *s=*hsys;
                if (!wide) s->frame.rip=(uint32_t)s->frame.rip;
                if (hs->fl_op) flush_lazy_flags(s,hs);
                unsigned step_ran=(unsigned)(rem_budget-(uint64_t)hs->remaining);
                if (track_fpsr && step_ran) {
                    uint64_t fpsr=0;
                    hv_vcpu_get_reg(h->vcpu,HV_REG_FPSR,&fpsr);
                    sse_raise(s,fpsr);
                }
                total_ran+=step_ran;
                c->stats.blocks++;
                if (hs->exit_reason==2) {
                    h->last_abort_pc=s->frame.rip;
                    h->last_abort_cr3=mem->cr3;
                }
                keep_looping=(hs->exit_reason==0 && total_ran<limit);
                old_copy=hs->tmp;
                break;
            }
            if (ec==0x3cu && imm==2u) {
                uint64_t op_imm=0, pc_v=0;
                hv_vcpu_get_reg(h->vcpu,HV_REG_X0,&op_imm);
                hv_vcpu_get_reg(h->vcpu,HV_REG_PC,&pc_v);
                if (hvf_exec_x87_trans(hsys,(unsigned)op_imm)) {
                    hv_vcpu_set_reg(h->vcpu,HV_REG_PC,pc_v+4u);
                    continue;
                }
                // Fall back cleanly to host at this instruction via exact block lookup!
                uint64_t code_va=HVF_ENG_VA+HVF_O_CODE;
                uint32_t woff=(pc_v>=code_va && pc_v<code_va+(uint64_t)h->code_used*4u)
                              ? (uint32_t)((pc_v-code_va)>>2) : UINT32_MAX;
                const HVFAllocEntry *ae=woff!=UINT32_MAX ? hvf_lookup_abort_block(h,woff) : NULL;
                if (!ae || !ae->count) { h->disabled=true; goto exit_hvf; }
                uint32_t rel=woff-ae->start_word;
                unsigned ins_idx=ae->count;
                for (unsigned j=0;j<ae->count;j++) {
                    if (rel>=ae->arm_off[j] && rel<ae->arm_off[j+1]) { ins_idx=j; break; }
                }
                if (ins_idx>=ae->count) { h->disabled=true; goto exit_hvf; }
                *s=*hsys;
                for (unsigned g=0;g<8;g++) {
                    uint64_t gv=0;
                    hv_vcpu_get_reg(h->vcpu,(hv_reg_t)(HV_REG_X21+g),&gv);
                    s->frame.gpr[g]=gv;
                }
                unsigned nq=wide ? 16u : 8u;
                for (unsigned q=0;q<nq;q++) {
                    hv_simd_fp_uchar16_t qv={0};
                    hv_vcpu_get_simd_fp_reg(h->vcpu,(hv_simd_fp_reg_t)(HV_SIMD_FP_REG_Q16+q),&qv);
                    memcpy(s->xmm[q],&qv,16);
                }
                uint64_t fl_op_v=0;
                hv_vcpu_get_reg(h->vcpu,HV_REG_X18,&fl_op_v);
                if (fl_op_v) {
                    hv_vcpu_get_reg(h->vcpu,HV_REG_X13,&hs->fl_a);
                    hv_vcpu_get_reg(h->vcpu,HV_REG_X14,&hs->fl_b);
                    hv_vcpu_get_reg(h->vcpu,HV_REG_X29,&hs->fl_res);
                    hs->fl_op=fl_op_v;
                    flush_lazy_flags(s,hs);
                }
                uint64_t x12=0;
                hv_vcpu_get_reg(h->vcpu,HV_REG_X12,&x12);
                int64_t rem_after=(int64_t)x12+(int64_t)(ae->count-ins_idx);
                unsigned step_ran=(unsigned)((int64_t)rem_budget-rem_after);
                if (track_fpsr && step_ran) {
                    uint64_t fpsr=0;
                    hv_vcpu_get_reg(h->vcpu,HV_REG_FPSR,&fpsr);
                    sse_raise(s,fpsr);
                }
                s->frame.rip=wide ? (ae->pc+ae->offsets[ins_idx]) : (uint32_t)(ae->pc+ae->offsets[ins_idx]);
                h->last_abort_pc=s->frame.rip;
                h->last_abort_cr3=mem->cr3;
                total_ran+=step_ran;
                c->stats.blocks++;
                keep_looping=false;
                break;
            }
            if (ec==0x3cu && imm==20u) {
                uint64_t far=0, esr=0, elr=0, spsr=0;
                hv_vcpu_get_sys_reg(h->vcpu,HV_SYS_REG_FAR_EL1,&far);
                hv_vcpu_get_sys_reg(h->vcpu,HV_SYS_REG_ESR_EL1,&esr);
                hv_vcpu_get_sys_reg(h->vcpu,HV_SYS_REG_ELR_EL1,&elr);
                hv_vcpu_get_sys_reg(h->vcpu,HV_SYS_REG_SPSR_EL1,&spsr);
                uint32_t da_ec=(uint32_t)(esr>>26);
                bool wnr=((esr>>6)&1u)!=0;
                uint64_t va_limit=wide ? (UINT64_C(1)<<47) : (UINT64_C(5)<<30);
                if (da_ec==0x25u && far<va_limit) {
                    uint64_t gva=wide ? far : (uint32_t)far;
                    X86Path dpath;
                    bool near_end=(gva&4095u)>=4080u;
                    X86Walk dw=hvf_walk(c,h,si,mem,gva,wnr ? X86_WRITE : X86_READ,near_end,&dpath);
                    if (dw.status==X86_MAPPED) {
                        uint64_t pfn=dw.physical>>12;
                        uint8_t role=get_role(c,pfn)&(ROLE_CODE|ROLE_PT);
                        bool peer=hvf_smp_peer_sensitive(c,pfn);
                        if (wnr && (role || peer)) {
                            uint8_t pm=c->smp_ptr && pfn<c->smp_ptr->code_pages_cap ? c->smp_ptr->code_pages[pfn] : 0;
                            pm&=(uint8_t)~(0x11u<<c->apic_id);
                            h->stats_refused[role ? 0 : (pm&0x0f) ? 1 : (pm&0xf0) ? 2 : 3]++;
                            // A former page table may now back writable user
                            // data. Its local role outlives individual banks.
                            // After repeated exits, request a full local flush
                            // at a dispatch boundary. Never drop just the mark
                            // or grant the faulting store direct write access.
                            if (role==ROLE_PT && ++c->pt_write_exits==1024)
                                atomic_store_explicit(&c->external_flush,1,memory_order_release);
                            uint32_t vpn=(uint32_t)(gva>>12);
                            unsigned slot=(vpn^(vpn>>6))&63u;
                            if (h->refused_top[slot].vpn!=vpn) {
                                if (h->refused_top[slot].n) h->refused_top[slot].n--;
                                if (!h->refused_top[slot].n) h->refused_top[slot].vpn=vpn;
                            }
                            if (h->refused_top[slot].vpn==vpn) h->refused_top[slot].n++;
                            // A page that keeps refusing writes only for a
                            // peer's mark is usually a recycled one. Ask the
                            // peers to drop what they hold on it.
                            uint32_t seen=h->refused_top[slot].vpn==vpn ? h->refused_top[slot].n : 0;
                            if (!role && pm && (seen==8 || (seen && !(seen&255u)))) {
                                for (unsigned vi=0;vi<c->smp_ptr->ncpu;vi++) {
                                    uint64_t none=0;
                                    if ((pm&(0x11u<<vi)) && vi!=c->apic_id)
                                        __atomic_compare_exchange_n(&c->smp_ptr->vcpu[vi].reclaim_pfn,&none,pfn+1,false,
                                                                    __ATOMIC_ACQ_REL,__ATOMIC_RELAXED);
                                }
                            }
                        }
                        if (peer) role|=ROLE_CODE;
                        bool map_rw=!role && (wnr || (dw.writable && dw.dirty)) && grant_write(c,pfn);
                        if (!wnr || map_rw) {
                            mark_pt_path(c,&dpath);
                            bool pt_conflict=hvf_note_table(h,&dpath,gva);
                            unsigned prev_asid=sl->asid;
                            if (pt_conflict || h->pt_dirty) hvf_flush_all_pt_now(h);
                            int mres=hvf_map_page(h,sl,gva,dw.physical,map_rw);
                            // Ready-page 64 KiB neighbor pre-fill (zero A/D side effects!)
                            uint64_t base_va=gva & ~UINT64_C(0xffff);
                            X86ReadyGroup group;
                            bool grouped=!wide && c->hvf_group && x86_ready_group(mem,(uint32_t)gva,&dpath,&group);
#ifdef PT_XNU_PROFILE
                            c->stats.hvf_groups+=grouped;
#endif
                            for (unsigned pg=0;pg<16;pg++) {
                                uint64_t nva=base_va+((uint64_t)pg<<12);
                                if (nva==(gva & ~UINT64_C(4095))) continue;
                                X86Path npath;
                                uint64_t pa;
                                bool can_write;
                                if (grouped) {
                                    if (!(group.ready&(1u<<pg))) continue;
                                    pa=group.physical[pg];
                                    can_write=!!(group.writable_dirty&(1u<<pg));
                                } else {
#ifdef PT_XNU_PROFILE
                                    c->stats.hvf_neighbor_walks++;
#endif
                                    X86Walk nw=hvf_walk(c,h,si,mem,nva,X86_READ,true,&npath);
                                    if (nw.status!=X86_MAPPED) continue;
                                    pa=nw.physical;
                                    can_write=nw.writable && nw.dirty;
                                }
                                uint64_t npfn=pa>>12;
                                uint8_t nrole=get_role(c,npfn)&(ROLE_CODE|ROLE_PT);
                                if (hvf_smp_peer_sensitive(c,npfn)) nrole|=ROLE_CODE;
                                if (!grouped) mark_pt_path(c,&npath);
                                if (h->pt_dirty) {
                                    hvf_flush_all_pt_now(h);
                                    hvf_map_page(h,sl,gva,dw.physical,map_rw);
                                    mres=2;
                                    break;
                                }
                                bool nrw=can_write && !nrole && grant_write(c,npfn);
#ifdef PT_XNU_PROFILE
                                c->stats.hvf_neighbors++;
#endif
                                if (hvf_map_page(h,sl,nva,pa,nrw)==2) {
                                    hvf_map_page(h,sl,gva,dw.physical,map_rw);
                                    mres=2;
                                    break;
                                }
                            }
                            hvf_settle(h,sl);
                            if (mres==2 || sl->asid!=prev_asid) {
                                ttbr=hvf_eng_ipa(h,hvf_slot_l0(h,si)) | ((uint64_t)sl->asid<<48);
                                hv_vcpu_set_sys_reg(h->vcpu,HV_SYS_REG_TTBR0_EL1,ttbr);
                                h->last_ttbr=ttbr;
                            } else if (mres==1) {
                                hvf_tlbi_va(h,sl->asid,gva,wide);
                            }
                            h->stats_faults_filled++;
                            hv_vcpu_set_reg(h->vcpu,HV_REG_PC,elr);
                            hv_vcpu_set_reg(h->vcpu,HV_REG_CPSR,spsr);
                            continue;
                        }
                    }
#ifdef PT_XNU_PRIMARY
                    else if (dw.status==X86_FALLBACK && s->bus && s->bus->video) {
                        X86Path vpath;
                        X86Walk vwd;
                        for (unsigned tries=0;;tries++) {
                            vwd=x86_video_walk_traced(mem,gva,wnr ? X86_WRITE : X86_READ,true,&vpath);
                            if (vwd.status!=X86_MAPPED || tries==7 || !hvf_smp_track_path(c,h,si,&vpath)) break;
                        }
                        if (vwd.status==X86_MAPPED && hvf_vram_contains(vwd.physical)) {
                            mark_pt_path(c,&vpath);
                            bool pt_conflict=hvf_note_table(h,&vpath,gva);
                            bool map_rw=wnr ? true : (vwd.writable && vwd.dirty);
                            unsigned prev_asid=sl->asid;
                            if (pt_conflict || h->pt_dirty) hvf_flush_all_pt_now(h);
                            int mres=hvf_map_page(h,sl,gva,vwd.physical,map_rw);
                            hvf_settle(h,sl);
                            if (mres==2 || sl->asid!=prev_asid) {
                                ttbr=hvf_eng_ipa(h,hvf_slot_l0(h,si)) | ((uint64_t)sl->asid<<48);
                                hv_vcpu_set_sys_reg(h->vcpu,HV_SYS_REG_TTBR0_EL1,ttbr);
                                h->last_ttbr=ttbr;
                            } else if (mres==1) {
                                hvf_tlbi_va(h,sl->asid,gva,wide);
                            }
                            h->stats_faults_filled++;
                            hv_vcpu_set_reg(h->vcpu,HV_REG_PC,elr);
                            hv_vcpu_set_reg(h->vcpu,HV_REG_CPSR,spsr);
                            continue;
                        }
                        uint64_t cva=HVF_ENG_VA+HVF_O_CODE;
                        if (elr>=cva && elr<cva+(uint64_t)h->code_used*4u) {
                            uint32_t insn=h->code[(elr-cva)>>2];
                            bool is_gpr=(insn&0x3f800000u)==0x39000000u || (insn&0x3fa00c00u)==0x38000000u;
                            bool is_s=(insn&0xff800000u)==0xbd000000u || (insn&0xffa00c00u)==0xbc000000u;
                            bool is_d=(insn&0xff800000u)==0xfd000000u || (insn&0xffa00c00u)==0xfc000000u;
                            bool is_q=(insn&0xff800000u)==0x3d800000u || (insn&0xffa00c00u)==0x3c800000u;
                            if (is_gpr || is_s || is_d || is_q) {
                                unsigned vsize=is_gpr ? (1u<<(insn>>30)) : is_s ? 4u : is_d ? 8u : 16u;
                                bool is_ld=((insn>>22)&1u)!=0;
                                unsigned rt=insn&31u;
                                if (is_ld==!wnr && (gva&4095u)<=4096u-vsize) {
                                    X86Walk vw=x86_video_walk(mem,gva,wnr ? X86_WRITE : X86_READ,true);
                                    if (vw.status==X86_MAPPED) {
                                        uint8_t vbuf[16]={0};
                                        if (wnr) {
                                            if (is_gpr) {
                                                uint64_t gv=0;
                                                if (rt<31u) hv_vcpu_get_reg(h->vcpu,(hv_reg_t)(HV_REG_X0+rt),&gv);
                                                memcpy(vbuf,&gv,vsize);
                                            } else {
                                                hv_simd_fp_uchar16_t qv={0};
                                                hv_vcpu_get_simd_fp_reg(h->vcpu,(hv_simd_fp_reg_t)(HV_SIMD_FP_REG_Q0+rt),&qv);
                                                memcpy(vbuf,&qv,vsize);
                                            }
                                        }
                                        if (dbt_bus_video(s,vw.physical,vbuf,vsize,wnr)) {
                                            if (!wnr) {
                                                if (is_gpr) {
                                                    uint64_t gv=0;
                                                    memcpy(&gv,vbuf,vsize);
                                                    if (rt<31u) hv_vcpu_set_reg(h->vcpu,(hv_reg_t)(HV_REG_X0+rt),gv);
                                                } else {
                                                    hv_simd_fp_uchar16_t qv={0};
                                                    memcpy(&qv,vbuf,vsize);
                                                    hv_vcpu_set_simd_fp_reg(h->vcpu,(hv_simd_fp_reg_t)(HV_SIMD_FP_REG_Q0+rt),qv);
                                                }
                                            }
                                            hv_vcpu_set_reg(h->vcpu,HV_REG_PC,elr+4u);
                                            hv_vcpu_set_reg(h->vcpu,HV_REG_CPSR,spsr);
                                            continue;
                                        }
                                    }
                                }
                            }
                        }
                    }
#endif
                }
                uint64_t code_va=HVF_ENG_VA+HVF_O_CODE;
                uint32_t woff=(elr>=code_va && elr<code_va+(uint64_t)h->code_used*4u)
                              ? (uint32_t)((elr-code_va)>>2) : UINT32_MAX;
                const HVFAllocEntry *ae=woff!=UINT32_MAX ? hvf_lookup_abort_block(h,woff) : NULL;
                if (!ae) {
                    h->disabled=true;
                    goto exit_hvf;
                }
                unsigned ins_idx=0;
                if (ae->count) {
                    uint32_t rel=woff-ae->start_word;
                    ins_idx=ae->count;
                    for (unsigned j=0;j<ae->count;j++) {
                        if (rel>=ae->arm_off[j] && rel<ae->arm_off[j+1]) {
                            ins_idx=j;
                            break;
                        }
                    }
                    if (ins_idx>=ae->count) {
                        h->disabled=true;
                        goto exit_hvf;
                    }
                }
                *s=*hsys;
                for (unsigned g=0;g<8;g++) {
                    uint64_t gv=0;
                    hv_vcpu_get_reg(h->vcpu,(hv_reg_t)(HV_REG_X21+g),&gv);
                    s->frame.gpr[g]=gv;
                }
                unsigned nq=wide ? 16u : 8u;
                for (unsigned q=0;q<nq;q++) {
                    hv_simd_fp_uchar16_t qv={0};
                    hv_vcpu_get_simd_fp_reg(h->vcpu,(hv_simd_fp_reg_t)(HV_SIMD_FP_REG_Q16+q),&qv);
                    memcpy(s->xmm[q],&qv,16);
                }
                uint64_t fl_op_v=0;
                hv_vcpu_get_reg(h->vcpu,HV_REG_X18,&fl_op_v);
                if (fl_op_v) {
                    hv_vcpu_get_reg(h->vcpu,HV_REG_X13,&hs->fl_a);
                    hv_vcpu_get_reg(h->vcpu,HV_REG_X14,&hs->fl_b);
                    hv_vcpu_get_reg(h->vcpu,HV_REG_X29,&hs->fl_res);
                    hs->fl_op=fl_op_v;
                    flush_lazy_flags(s,hs);
                }
                uint64_t x12=0;
                hv_vcpu_get_reg(h->vcpu,HV_REG_X12,&x12);
                int64_t rem_after=(int64_t)x12+(int64_t)(ae->count ? (ae->count-ins_idx) : 0);
                unsigned step_ran=(unsigned)((int64_t)rem_budget-rem_after);
                if (track_fpsr && step_ran) {
                    uint64_t fpsr=0;
                    hv_vcpu_get_reg(h->vcpu,HV_REG_FPSR,&fpsr);
                    sse_raise(s,fpsr);
                }
                s->frame.rip=wide ? (ae->pc+(ae->count ? ae->offsets[ins_idx] : 0))
                                  : (uint32_t)(ae->pc+(ae->count ? ae->offsets[ins_idx] : 0));
                h->last_abort_pc=s->frame.rip;
                h->last_abort_cr3=mem->cr3;
                total_ran+=step_ran;
                c->stats.blocks++;
                h->stats_faults_exit++;
                keep_looping=false;
                break;
            }
            h->disabled=true;
            goto exit_hvf;
        }
        if (!keep_looping) break;
    }
exit_hvf:
    if (total_ran) {
        s->ticks+=total_ran;
        c->stats.instructions+=total_ran;
        c->stats.user+=total_ran;
        if (!wide) c->stats.compat+=total_ran;
        h->stats_steps+=total_ran;
    }
    return total_ran;
}
#endif

// This processor wrote to a page that held code or a page table, somewhere
// and possibly all of it. Drop what came from the page and forget it did: the
// next use marks it again. Returns false when that is not known.
static bool page_overwritten(X86DBT *c, uint64_t pfn)
{
    if (!c->coherent || pfn>=c->page_role_cap || c->code_lines_gen[pfn]!=c->role_gen ||
        c->bank_tag_gen>=UINT32_MAX-CACHE_BANKS-1) return false;
    uint64_t code=c->code_banks[pfn], tables=c->pt_banks[pfn], code_tables=c->code_pt_banks[pfn];
#ifdef PT_X86_HVF
    bool closed=!code || hvf_close_page(c->hvf,pfn);
#endif
    for (uint64_t m=code|tables|code_tables;m;m&=m-1) {
        unsigned bi=(unsigned)__builtin_ctzll(m);
        uint64_t bit=UINT64_C(1)<<bi;
        CacheBank *cb=&c->banks[bi];
        if (!cb->valid) continue;
#ifdef PT_X86_HVF
        bool drop=(code_tables&bit) || ((code&bit) && !closed);
        if (drop || (tables&bit)) hvf_mark_cr3_dirty(c->hvf,cb->cr3,drop);
#endif
        tlb_flush(&cb->read_tlb);
        tlb_flush(&cb->write_tlb);
        if (!((code|code_tables)&bit)) continue;
        recent_flush(cb);
        fetch_flush(cb);
        l1_jc_flush(&cb->l1_jc);
        l2_jc_flush(&cb->l2_jc);
        cb->jc_has_math=cb->jc_has_simd=false;
        cb->valid_tag=++c->bank_tag_gen;
    }
#ifdef PT_X86_HVF
    if (c->hvf && c->hvf->page_base && pfn<HVF_PAGES) c->hvf->page_base[pfn]=0;
#endif
    c->code_banks[pfn]=c->pt_banks[pfn]=c->code_pt_banks[pfn]=c->code_lines[pfn]=0;
    clear_role_bit(c,pfn,ROLE_CODE|ROLE_PT);
    withdraw_marks(c,pfn);
    c->pages_overwritten++;
    return true;
}

// Entry index of some page table changed. Drop the translations of the page
// it mapped, or all when that is not known.
static void tlb_unmap(CacheBank *bk, unsigned index, const uint8_t *host_page, bool write_only)
{
    if (!host_page) {
        if (!write_only) tlb_flush(&bk->read_tlb);
        tlb_flush(&bk->write_tlb);
        return;
    }
    if (!write_only) tlb_drop_entry(&bk->read_tlb,index,host_page);
    tlb_drop_entry(&bk->write_tlb,index,host_page);
}

enum { FOLLOW_NO, FOLLOW_DONE, FOLLOW_LATER };

// A peer announced a store to one entry of a page table that this vCPU found
// code through. Only the page the entry mapped is affected, and the table stays
// marked. FOLLOW_NO when that is not certain: see page_overwritten.
static int peer_entry_changed(X86DBT *c, uint64_t pfn, unsigned off, uint64_t old)
{
#ifdef PT_X86_HVF
    const uint8_t *ram=atomic_load_explicit(&c->ext_ram,memory_order_relaxed);
    uint64_t banks=c->code_pt_banks[pfn];
    if (!ram || off>4088 || (get_role(c,pfn)&ROLE_CODE) || c->bank_tag_gen>=UINT32_MAX-CACHE_BANKS-1) return FOLLOW_NO;
    for (uint64_t m=banks;m;m&=m-1) {
        const CacheBank *cb=&c->banks[__builtin_ctzll(m)];
        if (cb->valid && !(cb->cr4&32)) return FOLLOW_NO; // four-byte entries
    }
    if (!(old&1) || !banks) return FOLLOW_DONE; // nothing was found through it
    uint64_t now=__atomic_load_n((const uint64_t *)(ram+(pfn<<12)+off),__ATOMIC_ACQUIRE);
    if (now==old) return FOLLOW_LATER;
    // Neither software's bits nor writable, accessed and dirty being set or
    // write permission going away matter to code.
    if ((now&1) && !((old^now)&~(UINT64_C(0x7ff0000000000f42)|0x20u)) && !((old&~now)&0x20u)) return FOLLOW_DONE;
    uint64_t frame=(old&UINT64_C(0x000ffffffffff000))>>12;
    if ((old&0x80u) || frame>=c->page_role_cap || (get_role(c,frame)&ROLE_PT)) return FOLLOW_NO;
    if (!(get_role(c,frame)&ROLE_CODE)) return FOLLOW_DONE;
    if (!hvf_unmap_code(c,frame,banks)) return FOLLOW_NO;
    for (uint64_t m=banks;m;m&=m-1) {
        CacheBank *cb=&c->banks[__builtin_ctzll(m)];
        if (!cb->valid) continue;
        tlb_unmap(cb,off>>3,ram+(frame<<12),false);
        recent_flush(cb);
        fetch_flush(cb);
        l1_jc_flush(&cb->l1_jc);
        l2_jc_flush(&cb->l2_jc);
        cb->jc_has_math=cb->jc_has_simd=false;
        cb->valid_tag=++c->bank_tag_gen;
    }
    return FOLLOW_DONE;
#else
    (void)c; (void)pfn; (void)off; (void)old;
    return FOLLOW_NO;
#endif
}

// Drop what came from the pages of code that a peer or a device wrote to.
// Returns the banks that used them.
static uint64_t peer_code_written(X86DBT *c, unsigned site)
{
    if (!atomic_load_explicit(&c->external_flush_banks,memory_order_acquire) && !c->unsettled_n) return 0;
    uint32_t pages[64];
    uint16_t offs[64];
    uint64_t olds[64];
    os_unfair_lock_lock(&c->ext_lock);
    uint64_t banks=atomic_exchange_explicit(&c->external_flush_banks,0,memory_order_acq_rel);
    unsigned n=c->ext_code_n;
    c->ext_code_n=0;
    memcpy(pages,c->ext_code_pfns,(n<64 ? n : 64)*sizeof *pages);
    memcpy(offs,c->ext_code_off,(n<64 ? n : 64)*sizeof *offs);
    memcpy(olds,c->ext_code_old,(n<64 ? n : 64)*sizeof *olds);
    os_unfair_lock_unlock(&c->ext_lock);
    uint64_t dropped=0;
    bool all=n ? n<=64 : !banks;
    for (unsigned k=0;all && k<n;k++) {
        if (pages[k]>=c->page_role_cap) all=false;
        // Since then, everything may have been dropped already.
        else if (c->code_lines_gen[pages[k]]==c->role_gen) {
            int how=offs[k]==EXT_WHOLE_PAGE ? FOLLOW_NO : peer_entry_changed(c,pages[k],offs[k],olds[k]);
            if (how==FOLLOW_LATER && settle_later(c,c->unsettled,&c->unsettled_n,pages[k],offs[k],olds[k])) continue;
            if (how==FOLLOW_DONE) { c->ext_entries++; continue; }
            if (c->code_pt_banks[pages[k]]) c->ext_tables++;
            dropped|=UINT64_C(1)<<k;
            all=page_overwritten(c,pages[k]);
        }
    }
    // Do not read any of these again before the stores have landed.
    if (n && !all && c->smp_ptr) {
        x86_smp_quiesce(c->smp_ptr,c->apic_id);
        if (peer_marked_writable(c,c->smp_ptr)) flush_all_write_tlbs(c);
    } else for (;dropped;dropped&=dropped-1) settle_stores(c,pages[__builtin_ctzll(dropped)]);
    unsigned left=0;
    for (unsigned k=0;all && k<c->unsettled_n;k++) {
        const UnsettledEntry u=c->unsettled[k];
        if (c->code_lines_gen[u.pfn]!=c->role_gen) continue;
        // In this order: once the store has landed, the entry shows it.
        bool landed=peer_store_landed(c,u.seq);
        int how=peer_entry_changed(c,u.pfn,u.off,u.old);
        if (how==FOLLOW_LATER && !landed) { c->unsettled[left++]=u; continue; }
        if (how==FOLLOW_LATER || how==FOLLOW_DONE) { c->ext_entries++; continue; }
        if (c->code_pt_banks[u.pfn]) c->ext_tables++;
        banks|=c->code_pt_banks[u.pfn];
        all=page_overwritten(c,u.pfn);
    }
    c->unsettled_n=all ? left : 0;
    if (all) return banks;
    for (unsigned bi=0;bi<CACHE_BANKS;bi++) if (c->banks[bi].valid) banks|=UINT64_C(1)<<bi;
    for (uint64_t m=banks;m;m&=m-1) {
        unsigned bi=(unsigned)__builtin_ctzll(m);
        c->cstat[8+site]++;
#ifdef PT_X86_HVF
        x86_dbt_dirty_sites[1+2*site]++;
        if (c->banks[bi].valid) hvf_mark_cr3_dirty(c->hvf,c->banks[bi].cr3,true);
#endif
        bank_clear(&c->banks[bi]);
    }
    return banks;
}

#ifdef PT_X86_HVF
// A program has a bank for each state of CR0.TS and MXCSR it runs in. One of
// them tracks its pages for the hypervisor path, whichever is current: were
// they to share that, losing any one would cost all of its translations.
static CacheBank *hvf_tracker(X86DBT *c, CacheBank *bk)
{
    if (bk->hvf_used) return bk;
    for (unsigned k=bk->tracker ? 0 : 1;k<=CACHE_BANKS;k++) {
        CacheBank *t=&c->banks[k ? k-1 : bk->tracker-1u];
        if (t->valid && t->hvf_used && t->cr3==bk->cr3 && t->user==bk->user && t->wide==bk->wide &&
            !((t->cr0^bk->cr0)&~UINT64_C(8)) && t->cr4==bk->cr4 && t->efer==bk->efer &&
            t->ram==bk->ram && t->ram_size==bk->ram_size && !t->has_watch && !bk->has_watch) {
            bk->tracker=(uint8_t)(t-c->banks+1);
            t->lru=bk->lru;
            return t;
        }
    }
    bk->tracker=0;
    return bk;
}

// Would the program lose its translations with this bank?
static bool hvf_bank_costs(const X86DBT *c, const CacheBank *bk)
{
    if (!bk->hvf_used || !c->hvf) return false;
    for (unsigned i=0;i<HVF_SLOTS;i++)
        if (c->hvf->slots[i].valid && c->hvf->slots[i].cr3==bk->cr3) return true;
    return false;
}
#endif

static inline bool bank_matches(const CacheBank *bk, const X86Memory *mem, const X86System *s, bool user, bool wide,
                                uint32_t mxcsr_ctl, bool has_watch, bool split_region, uint64_t region32)
{
    return bk->valid && bk->ram==mem->ram && bk->ram_size==mem->size &&
        bk->cr3==mem->cr3 && bk->user==user && bk->wide==wide &&
        bk->cr0==s->cr0 && bk->cr4==s->cr4 && bk->efer==s->efer &&
        bk->mxcsr_ctl==mxcsr_ctl &&
        bk->has_watch==has_watch && (!split_region || bk->region32==region32);
}

// A place in bank_hints. Only a guess: what it leads to is checked.
static inline unsigned bank_hint(uint64_t cr3, uint64_t cr0, uint32_t mxcsr_ctl, bool user, bool wide)
{
    uint64_t key=(cr3>>12)*4+user*2u+wide;
    key^=(cr0&8)<<37 ^ (uint64_t)mxcsr_ctl<<41; // CR0.TS: the FPU is another program's
    return (unsigned)(key*UINT64_C(0x9e3779b97f4a7c15)>>56);
}
_Static_assert(BANK_HINTS==256 && CACHE_BANKS<=256,"bank_hint gives eight bits, bank_hints holds eight");

static unsigned run_blocks(X86DBT *c, X86Memory *mem, X86System *s, unsigned budget,
                           const uint8_t watch[65536],bool recovery)
{
    bool shadow=s->shadow, compat=!s->code64, user=(s->segment[1]&3)==3;
    bool paging=(s->cr0&0x80000000)!=0;
    unsigned limit=x86_block_budget(s,budget), ran=0;
#ifdef PT_XNU_PROFILE
    x86_retry=RETRY_OTHER;
    if (!limit) c->reason=DBT_GUARD;
#endif
    if (paging && !recovery) ensure_role_cap(c,mem->size);
    bool want_smp=s->smp!=NULL;
    if (c->smp!=want_smp) {
        x86_dbt_flush(c);
#ifdef PT_X86_HVF
        hvf_mark_arena_dirty(c->hvf);
#endif
        c->smp=want_smp;
    }
    c->smp_ptr=s->smp;
    c->apic_id=s->apic_id;
    if (s->smp) {
        atomic_store_explicit(&c->ext_ram,mem->ram,memory_order_release);
        if (!__atomic_load_n(&s->smp->notify_code_write,__ATOMIC_RELAXED))
            __atomic_store_n(&s->smp->notify_code_write,x86_dbt_smp_code_written,__ATOMIC_RELEASE);
        if (__atomic_load_n(&s->smp->vcpu[s->apic_id].dbt,__ATOMIC_RELAXED)!=c)
            __atomic_store_n(&s->smp->vcpu[s->apic_id].dbt,c,__ATOMIC_RELEASE);
    }
    if (s->smp && __atomic_exchange_n(&s->smp->vcpu[s->apic_id].code_flush_req,0u,__ATOMIC_ACQ_REL)) {
        flush_slice_caches(c);
        c->last_tlb_flushes=s->tlb_flushes;
    } else if (s->smp && c->last_tlb_flushes!=s->tlb_flushes) {
        // A peer may have changed page tables this vCPU has translations from.
        // Its own changes to them, and a disk's, are followed one by one.
        if (s->smp->ncpu>1) flush_all_banks_smp(c,s->tlb_flushes);
        else c->last_tlb_flushes=s->tlb_flushes;
    }
    if (s->smp && __atomic_load_n(&s->smp->vcpu[s->apic_id].reclaim_pfn,__ATOMIC_RELAXED)) {
        // Give a page back to a peer that keeps writing it: treat it as
        // overwritten, which drops what this vCPU made from it, then clear
        // this vCPU's marks. A later use marks it again.
        uint64_t pfn=__atomic_exchange_n(&s->smp->vcpu[s->apic_id].reclaim_pfn,0u,__ATOMIC_ACQ_REL)-1u;
        if (pfn<s->smp->code_pages_cap) {
#ifdef PT_X86_HVF
            if (c->hvf && c->hvf->pt_mark && pfn<c->hvf->pt_mark_cap) {
                uint32_t m=__atomic_exchange_n(&c->hvf->pt_mark[pfn],0u,__ATOMIC_SEQ_CST);
                if (m) __atomic_fetch_or(&c->hvf->ext_slots,m,__ATOMIC_SEQ_CST);
            }
#endif
            if (pfn<c->page_role_cap && c->code_lines_gen[pfn]==c->role_gen && !page_overwritten(c,pfn)) {
                uint64_t fmask=c->code_banks[pfn] | c->code_pt_banks[pfn] | c->pt_banks[pfn];
                while (fmask) {
                    unsigned bi=(unsigned)__builtin_ctzll(fmask);
                    fmask&=fmask-1;
                    if (bi<CACHE_BANKS && c->banks[bi].valid) {
#ifdef PT_X86_HVF
                        x86_dbt_dirty_sites[0]++;
                        hvf_mark_cr3_dirty(c->hvf,c->banks[bi].cr3,true);
#endif
                        bank_clear(&c->banks[bi]);
                    }
                }
                atomic_store_explicit((_Atomic uint64_t *)&c->code_banks[pfn],0,memory_order_release);
                atomic_store_explicit((_Atomic uint64_t *)&c->code_pt_banks[pfn],0,memory_order_release);
                atomic_store_explicit((_Atomic uint64_t *)&c->pt_banks[pfn],0,memory_order_release);
                atomic_store_explicit((_Atomic uint64_t *)&c->code_lines[pfn],0,memory_order_release);
            }
            clear_role_bit(c,pfn,ROLE_CODE|ROLE_PT);
            __atomic_fetch_and(&s->smp->code_pages[pfn],(uint8_t)~(0x11u<<s->apic_id),__ATOMIC_SEQ_CST);
            c->stats_reclaims++;
        }
    }
    if (s->smp && peer_marked_writable(c,s->smp)) {
        flush_all_write_tlbs(c);
    }
    if (c->fast_x87!=s->fast_x87) {
        x86_dbt_flush(c);
#ifdef PT_X86_HVF
        hvf_mark_arena_dirty(c->hvf);
#endif
        c->fast_x87=s->fast_x87;
    }
    const uint8_t *page=NULL;
    uint64_t vpn=0, last_vpn=0, slice_region32=s->frame.rip>>32;
    bool has_path=false, fpcr_checked=false, fpcr_zero=false, fpsr_active=false;
    bool recovery_trapped=false;
    uint64_t saved_fpsr=0;
    if (c->coherent && !recovery) {
        if (atomic_load_explicit(&c->external_flush,memory_order_acquire)) {
            atomic_store_explicit(&c->external_flush,0,memory_order_relaxed);
            atomic_store_explicit(&c->external_flush_banks,0,memory_order_relaxed);
            flush_slice_caches(c);
        } else {
            if (peer_code_written(c,0)) c->xflush[2]++;
        }
        if (paging) {
            uint32_t mxcsr_ctl=s->mxcsr&0xffc0u;
            bool has_watch=watch!=NULL;
            bool split_region=has_watch && c->watch_regions;
            // Every system call and interrupt comes here twice. The banks are
            // a megabyte apart, so that looking through them all misses the
            // host's caches each time: try the one this key had last.
            uint8_t *hint=&c->bank_hints[bank_hint(mem->cr3,s->cr0,mxcsr_ctl,user,!compat)];
            CacheBank *hit=&c->banks[*hint], *empty=NULL, *oldest=&c->banks[0];
            if (!bank_matches(hit,mem,s,user,!compat,mxcsr_ctl,has_watch,split_region,slice_region32)) {
                hit=NULL;
                for (unsigned i=0;i<CACHE_BANKS;i++) {
                    CacheBank *bk=&c->banks[i];
                    if (!bk->valid) { if (!empty) empty=bk; continue; }
                    if (bk->lru<oldest->lru) oldest=bk;
                    if (bank_matches(bk,mem,s,user,!compat,mxcsr_ctl,has_watch,split_region,slice_region32)) {
                        hit=bk;
                        break;
                    }
                }
            }
            if (hit) {
                hit->lru=++c->bank_clock;
                c->cur=hit;
            } else {
                CacheBank *bk=empty ? empty : oldest;
#ifdef PT_X86_HVF
                // The oldest that costs nothing. There are fewer slots than
                // banks, so one that does not cost a program is always left.
                if (!empty && hvf_bank_costs(c,oldest)) {
                    CacheBank *free_one=NULL;
                    for (unsigned i=0;i<CACHE_BANKS;i++)
                        if ((!free_one || c->banks[i].lru<free_one->lru) && !hvf_bank_costs(c,&c->banks[i]))
                            free_one=&c->banks[i];
                    if (free_one) bk=free_one;
                }
                // Evicting a bank loses the page tracking of what was translated
                // under it. Only a bank the hypervisor path ran with holds any for
                // its slots: a kernel-mode or 64-bit bank of the same address space
                // can go without discarding that program's translations.
                if (bk->valid) x86_dbt_dirty_sites[bk->hvf_used ? 2 : 6]++;
                if (bk->valid && bk->hvf_used) hvf_mark_cr3_dirty(c->hvf,bk->cr3,true);
#endif
                bank_clear(bk);
                bk->hvf_used=false;
                bk->tracker=0;
                if (++c->bank_tag_gen==0) {
                    for (unsigned s0=0;s0<SETS;s0++)
                        for (unsigned w0=0;w0<WAYS;w0++) c->blocks[s0][w0].valid_gen=0;
                    memset(c->links,0,sizeof c->links);
                    c->bank_tag_gen=1;
                }
                bk->valid_tag=c->bank_tag_gen;
                bk->valid=true;
                bk->lru=++c->bank_clock;
                bk->ram=mem->ram; bk->ram_size=mem->size;
                bk->cr3=mem->cr3; bk->user=user; bk->wide=!compat;
                bk->cr0=s->cr0; bk->cr4=s->cr4; bk->efer=s->efer;
                bk->mxcsr_ctl=mxcsr_ctl; bk->has_watch=has_watch;
                bk->region32=slice_region32;
                c->cur=bk;
            }
            *hint=(uint8_t)(c->cur-c->banks);
        } else {
            flush_slice_caches(c);
            c->cur=&c->banks[0];
        }
    } else if (!c->coherent && !recovery) {
        c->cur=&c->banks[0];
    }
    CacheBank *bk=c->cur;
    bool hvf_fallback=false;
#ifdef PT_X86_HVF
    bool hvf_want=compat;
    if (!compat && c->hvf64) {
        if (mem->size<(64u<<20)) {
            hvf_want=true;
        } else if (!(s->cr0&8)) {
            if (bk->user_steps>=1000000u) {
                hvf_want=true;
            } else if (c->hvf) {
                for (unsigned i=0;i<HVF_SLOTS;i++) {
                    if (c->hvf->slots[i].valid && c->hvf->slots[i].wide &&
                        c->hvf->slots[i].cr3==mem->cr3) {
                        hvf_want=true;
                        break;
                    }
                }
            }
        }
    }
    if ((!c->smp || c->smp_hvf) && c->coherent && hvf_want && user && paging && !recovery && !watch &&
        !s->shadow && !s->monitor_armed && limit>0) {
        c->cur=hvf_tracker(c,bk);
        unsigned hn=run_blocks_hvf(c,mem,s,limit);
        c->cur=bk;
        if (hn) return hn;
        if (c->hvf && c->hvf->vm_ok && !c->hvf->disabled) hvf_fallback=true;
    }
#endif
    // The control bits are part of the bank's key: one FPCR for the whole run.
    const uint32_t mxcsr_run=s->mxcsr&0xffc0u;
    uint32_t fpcr=0;
    bool fpcr_ok=sse_fpcr(mxcsr_run,&fpcr);
    Slice slice={
        .fpcr=fpcr_ok && !recovery ? fpcr : 0,
        .daz=mxcsr_run&0x40,
        .read_tlb=bk->read_tlb.entries,
        .write_tlb=s->monitor_armed ? c->empty_tlb.entries : bk->write_tlb.entries,
        .jump_cache=hvf_fallback ? c->empty_l1.slots : bk->l1_jc.slots,
        .l2_jc=hvf_fallback ? c->empty_l2.sets : bk->l2_jc.sets,
        .helpers=&helpers,
        .ticks_end=s->ticks+limit,
        .dbt=c,
        .mem=mem,
        .recovery=recovery
    };
    if (recovery && budget && !limit && paging) {
        int event=x86_block_events(s,mem);
        if (event<0) return 0;
        if (event) {
            c->stats.events++;
            recovery_trapped=true;
            ran=1;
        } else {
            limit=1;
            slice.ticks_end=s->ticks+1;
        }
    }
    TrampEnter enter=(TrampEnter)(c->arena+c->tramp[TRAMP_ENTER]);
    uint64_t flushes_seen=c->stats.flushes;
    Block step_parent, *last_b=NULL;
    BlockData step_parent_data;
    unsigned step_idx=0, step_count=0;
    while (ran<limit) {
        uint64_t pc=s->frame.rip;
        if (ran && watch && watch[(uint16_t)pc]) break;
        uint64_t cur_vpn=pc>>12;
        if (ran && watch && c->watch_regions && (last_vpn>>20)!=(pc>>32)) break;
        Block *b=NULL;
        bool from_single=false, cross_ok=false;
        if (step_count && step_idx<step_count && pc==step_parent.pc+step_parent.data->offsets[step_idx]) {
            b=single_op_at(c,&step_parent,step_idx++);
            from_single=true;
            if (c->stats.flushes!=flushes_seen) {
                flush_all_code_caches(c);
                flushes_seen=c->stats.flushes;
            }
            if (!b) DBT_STOP(DBT_LIMIT);
            has_path=paging;
        } else {
            // A short slice can exhaust its budget partway through an HVF
            // block. Keep using the validated linear prefix above instead
            // of retrying HVF per instruction. Return on a branch or flush.
            if (hvf_fallback && ran) break;
            step_count=0;
            // Fast slice-local block cache across all validated code pages.
            unsigned slot=(unsigned)((pc^(pc>>11))&RECENT_MASK);
            if (!recovery && paging) {
                RecentEntry re=bk->recent[slot];
                Block *cand=re.gen==bk->recent_gen ? re.b : NULL;
                if (cand && cand->pc==pc && ((cand->flags&BF_WIDE)!=0)==!compat && cand->count &&
                    bk->valid_tag && cand->valid_gen==bk->valid_tag) {
                    b=cand;
                    has_path=true;
                    cross_ok=true;
                }
            }
            if (!b) {
                if (!page || vpn!=cur_vpn) {
                    const uint8_t *found_page=NULL;
                    if (!recovery && paging) {
                        FetchEntry *fe=&bk->fetch_cache[(cur_vpn^(cur_vpn>>8))&FETCH_MASK];
                        if (fe->gen==bk->fetch_gen && fe->vpn==cur_vpn) {
                            found_page=fe->page;
                            has_path=true;
                        }
                    }
                    if (!found_page) {
                        const X86Path *path=NULL;
                        const uint8_t *code=x86_block_code(mem,s,&path);
                        if (!code && recovery && paging) {
                            X86Walk w=x86_walk(mem,pc,X86_FETCH,user);
                            if (w.status==X86_PAGE_FAULT) {
                                X86Step pf={STEP_PAGE_FAULT,pc,w.error};
                                if (x86_block_trap(s,mem,14,pc,&pf,false)) {
                                    c->stats.exceptions++;
                                    recovery_trapped=true;
                                    ran=1;
                                    break;
                                }
                            }
                        }
                        if (!code) DBT_STOP(DBT_FETCH);
                        found_page=code-(pc&4095);
                        has_path=path!=NULL;
                        if (!recovery && paging && path) {
                            uint64_t code_pfn=(uint64_t)(found_page-mem->ram)>>12;
                            if (mark_code_and_path(c,code_pfn,path)) {
                                slice.stack_tlb_tag=UINT64_C(1)<<48;
                                X86Walk w=x86_walk_ready(mem,pc,X86_FETCH,user,NULL);
                                if (w.status!=X86_MAPPED || w.physical!=(uint64_t)(code-mem->ram)) DBT_STOP(DBT_FETCH);
                            }
                            fetch_insert(bk,cur_vpn,found_page);
                        }
                    }
                    page=found_page;
                    vpn=cur_vpn;
                }
                b=find(c,pc,s,mem,page+(pc&4095),watch,recovery,false);
                if (c->stats.flushes!=flushes_seen) {
                    flush_all_code_caches(c);
                    flushes_seen=c->stats.flushes;
                }
                if (!recovery && paging && b->count) {
                    uint64_t pfn1=(uint64_t)(page-mem->ram)>>12;
                    if (b->len<=4096-(pc&4095)) {
                        if (mark_code_lines(c,pfn1,pc&4095,b->len) &&
                            !code_settled(c,mem->ram,page+(pc&4095),b->data->bytes,b->len)) {
                            slice.stack_tlb_tag=UINT64_C(1)<<48;
                            page=NULL;
                            continue;
                        }
                        cross_ok=true;
                        recent_insert(bk,slot,b);
                    } else if (!watch && (!compat || cur_vpn+1<(UINT64_C(1)<<20))) {
                        uint64_t vpn2=cur_vpn+1;
                        const uint8_t *page2=NULL;
                        FetchEntry *fe2=&bk->fetch_cache[(vpn2^(vpn2>>8))&FETCH_MASK];
                        if (fe2->gen==bk->fetch_gen && fe2->vpn==vpn2) {
                            page2=fe2->page;
                            cross_ok=true;
                        } else {
                            uint64_t saved_rip=s->frame.rip;
                            s->frame.rip=vpn2<<12;
                            const X86Path *path2=NULL;
                            const uint8_t *code2=x86_block_code(mem,s,&path2);
                            s->frame.rip=saved_rip;
                            if (code2 && path2 && mark_code_and_path(c,(uint64_t)(code2-mem->ram)>>12,path2)) {
                                slice.stack_tlb_tag=UINT64_C(1)<<48;
                                X86Walk w=x86_walk_ready(mem,vpn2<<12,X86_FETCH,user,NULL);
                                if (w.status!=X86_MAPPED || w.physical!=(uint64_t)(code2-mem->ram)) code2=NULL;
                            }
                            if (code2 && path2) {
                                fetch_insert(bk,vpn2,code2);
                                page2=code2;
                                cross_ok=true;
                            }
                        }
                        if (cross_ok) {
                            unsigned first_len=4096-(pc&4095);
                            mark_code_lines(c,pfn1,pc&4095,first_len);
                            mark_code_lines(c,(uint64_t)(page2-mem->ram)>>12,0,b->len-first_len);
                            if (!code_settled(c,mem->ram,page+(pc&4095),b->data->bytes,first_len) ||
                                !code_settled(c,mem->ram,page2,b->data->bytes+first_len,b->len-first_len)) {
                                slice.stack_tlb_tag=UINT64_C(1)<<48;
                                page=NULL;
                                continue;
                            }
                            if (bk->valid_tag) b->valid_gen=bk->valid_tag;
                            recent_insert(bk,slot,b);
                        }
                    }
                }
            }
        }
        last_vpn=cur_vpn;
        last_b=b;
        if (!b->count && recovery && b->len && pc<=UINT64_MAX-b->len) {
            X86Walk w=x86_walk(mem,pc+b->len,X86_FETCH,user);
            X86Step pf={STEP_PAGE_FAULT,pc+b->len,w.error};
            if (w.status==X86_PAGE_FAULT && x86_block_trap(s,mem,14,pc,&pf,false)) {
                c->stats.exceptions++;
                recovery_trapped=true;
                ran=1;
                break;
            }
        }
        if (!b->count) DBT_STOP((b->heat&HEAT_MASK)<3 ? DBT_COLD : DBT_DECODE);
        if (b->count>limit-ran) {
            if (ran) break;
            if (limit==budget && b->count>1) {
                step_parent=*b;
                step_parent_data=*b->data;
                step_parent.data=&step_parent_data;
                step_count=b->count;
                step_idx=1;
            }
            b=single_op(c,b);
            last_b=b;
            from_single=true;
            if (c->stats.flushes!=flushes_seen) {
                flush_all_code_caches(c);
                flushes_seen=c->stats.flushes;
            }
            if (!b) DBT_STOP(DBT_LIMIT);
            if (limit<budget) {
                limit=1;
                slice.ticks_end=s->ticks+1;
            }
        }
        // LDMXCSR may have changed the control bits: pick the bank again.
        if (ran && (s->mxcsr&0xffc0u)!=mxcsr_run) break;
        uint32_t bf=b->flags;
        if (((bf&BF_KERNEL) && (s->segment[1]&3)) ||
            ((bf&BF_USER_ONLY) && (s->segment[1]&3)!=3) ||
            (compat && !user && !(bf&BF_BOOT_OK)) ||
            (s->monitor_armed && !(bf&BF_MONITOR)) ||
            (s->shadow && (bf&(BF_IRQ_BOUNDARY|BF_SHADOW_BLOCK)) && !(bf&BF_SHADOW_SAFE))) DBT_STOP(DBT_GUARD);
        if ((bf&BF_MONITOR) && ran) break; // idle uses the exact current tick
        if (recovery && (bf&BF_FWAIT)) {
            int vector=x86_wait_vector(s);
            if (vector>0 && x86_block_trap(s,mem,(unsigned)vector,pc,NULL,false)) {
                c->stats.exceptions++;
                recovery_trapped=true;
                ran=1;
                break;
            }
        }
        if (recovery && ((bf&BF_LAZY) || ((bf&BF_SIMD) && (s->cr4&512))) && (s->cr0&12)==8 &&
            x86_block_trap(s,mem,7,pc,NULL,false)) {
            c->stats.exceptions++;
            recovery_trapped=true;
            ran=1;
            break;
        }
        if ((bf&BF_SIMD) && (!(s->cr4&512) || (s->cr0&12))) DBT_STOP(DBT_SIMD);
        if (bf&BF_SCALAR) {
            if ((s->mxcsr&0x1f80)!=0x1f80) DBT_STOP(DBT_SIMD);
            if (bf&BF_MATH) {
                if (!fpcr_checked) {
                    uint64_t fpcr;
                    __asm__ volatile("mrs %0,fpcr" : "=r"(fpcr));
                    fpcr_zero=(fpcr==0);
                    fpcr_checked=true;
                }
                if (!fpcr_zero) DBT_STOP(DBT_SIMD);
                // One recovered instruction at a time gains nothing from it.
                if (recovery ? (s->mxcsr&0xe040)!=0 : !fpcr_ok) DBT_STOP(DBT_SIMD);
            }
        }
        if (blk_repeat(b)) {
            if (slice.fl_op) {
                flush_lazy_flags(s,&slice);
            }
            unsigned room=watch && watch[(uint16_t)pc] ? 1 : limit-ran;
            bool need_flush=false;
            uint64_t string_page;
            unsigned n=run_string(c,b,(StringEntry)(c->arena+b->entry),mem,s,room,paging,&need_flush,&string_page);
            if (!n) DBT_STOP(DBT_STRING);
            if (need_flush) {
                if (!page_overwritten(c,string_page)) flush_slice_caches(c);
                page=NULL;
                step_count=0;
            }
            ran+=n;
            c->stats.blocks++;
            if (hvf_fallback) break;
            continue;
        }
        if (recovery) {
            if (fpsr_active) {
                uint64_t cur_fpsr;
                __asm__ volatile("mrs %0,fpsr\n\tmsr fpsr,%1" : "=&r"(cur_fpsr) : "r"(saved_fpsr));
                if (ran) sse_raise(s,cur_fpsr);
                fpsr_active=false;
            }
            slice.invert=(bf&BF_INVERT)!=0;
            slice.vector_access=(bf&BF_VECTOR_ACCESS)!=0;
            slice.rmw=(bf&BF_RMW)!=0;
            slice.special_read=(bf&BF_SPECIAL_READ)!=0;
            slice.special_store=(bf&BF_SPECIAL_STORE)!=0;
        } else {
            if (paging && !from_single && !s->monitor_armed && !(bf&(BF_IRQ_BOUNDARY|BF_MONITOR)) &&
                cross_ok &&
                !(watch && watch[(uint16_t)pc]) &&
                (!(watch && c->watch_regions) || (pc>>32)==slice_region32)) {
                jc_insert(&bk->l1_jc,&bk->l2_jc,pc,c->arena+b->entry);
                if (bf&BF_MATH) bk->jc_has_math=true;
                if (bf&BF_SIMD) bk->jc_has_simd=true;
                if (!watch && !(bf&BF_SHADOW_BLOCK) && bk->valid_tag)
                    patch_pending_links(c,bk->valid_tag,pc,b->entry);
            }
            if ((bf&BF_IRQ_BOUNDARY) && fpsr_active) {
                uint64_t cur_fpsr;
                __asm__ volatile("mrs %0,fpsr\n\tmsr fpsr,%1" : "=&r"(cur_fpsr) : "r"(saved_fpsr));
                if (ran) sse_raise(s,cur_fpsr);
                fpsr_active=false;
            } else if (!(bf&BF_IRQ_BOUNDARY) && ((bf&BF_MATH) || bk->jc_has_math) && !fpsr_active) {
                __asm__ volatile("mrs %0,fpsr\n\tmsr fpsr,xzr" : "=r"(saved_fpsr));
                fpsr_active=true;
            }
        }
exec_block:
        slice.exit_block=NULL;
        slice.xmm_mode=((b->flags&BF_SIMD) || (!recovery && !slice.sens_active && bk->jc_has_simd))
                       ? (compat ? 1 : 2) : 0;
        if (slice.fpcr) __asm__ volatile("msr fpcr,%0" :: "r"((uint64_t)slice.fpcr) : "memory");
        enter(s,&slice,c->arena+b->entry,(int64_t)(limit-ran));
        if (slice.fpcr) __asm__ volatile("msr fpcr,xzr" ::: "memory");
        if (slice.sens_active) {
            slice.sens_active=false;
            slice.jump_cache=bk->l1_jc.slots;
            slice.l2_jc=bk->l2_jc.sets;
        }
        if (slice.fl_op && (recovery || slice.exit_reason!=0)) {
            flush_lazy_flags(s,&slice);
        }
        c->stats.blocks++;
        unsigned prev_ran=ran;
        ran=limit-(unsigned)slice.remaining;
        if (recovery && ran>prev_ran && slice.device_store) {
            s->frame.rip=pc;
#ifdef PT_XNU_PRIMARY
            if (slice.vector_access) {
                X86Walk video=x86_video_walk(mem,slice.missed_va,X86_WRITE,user);
                if (video.status!=X86_MAPPED ||
                    !dbt_bus_video(s,video.physical,slice.scratch,slice.device_store,true))
                    DBT_STOP(DBT_EXIT);
            } else
#endif
            {
                uint64_t v=0;
                memcpy(&v,slice.scratch,slice.device_store);
                if (x86_block_data(s,mem,slice.missed_va,slice.device_store,&v,true).status)
                    DBT_STOP(DBT_EXIT);
            }
            s->frame.rip=(b->flags&BF_WIDE) ? pc+b->len : (uint32_t)(pc+b->len);
        }
        if (slice.exit_reason==1) {
            // Budget exhausted before entering a chained block.
            if (ran) break;
        } else if (slice.exit_reason==2) {
            const Block *fb=(const Block *)slice.exit_block;
            unsigned fi=slice.exit_ins;
            bool fb_valid=fb && fb->count && fi<fb->count &&
                          ((fb->flags&BF_WIDE)!=0)==!compat &&
                          fb->pc+fb->data->offsets[fi]==s->frame.rip &&
                          (recovery || fb==b || (bk->valid_tag && fb->valid_gen==bk->valid_tag));
            if (!fb_valid) {
                slice.sensitive_retry=false;
                slice.device_fallback=false;
                if (!recovery && ran) continue;
                c->stats.exits++;
                DBT_STOP(DBT_EXIT);
            }
            if (!recovery && slice.sensitive_retry) {
                slice.sensitive_retry=false;
                Block *one=single_op_at(c,fb,fi);
                if (c->stats.flushes!=flushes_seen) {
                    flush_all_code_caches(c);
                    flushes_seen=c->stats.flushes;
                }
                if (one) {
                    pc=one->pc;
                    s->frame.rip=pc;
                    b=one;
                    last_b=one;
                    slice.sens_active=true;
                    slice.jump_cache=c->empty_l1.slots;
                    slice.l2_jc=c->empty_l2.sets;
                    goto exec_block;
                }
            }
            if (recovery && (slice.operand.status==X86_PAGE_FAULT || slice.failure.status==STEP_PAGE_FAULT)) {
                X86Step pf=slice.failure.status==STEP_PAGE_FAULT ? slice.failure :
                    (X86Step){STEP_PAGE_FAULT,slice.operand.fault_address,slice.operand.error};
                if (x86_block_trap(s,mem,14,pc,&pf,false)) {
                    c->stats.exceptions++;
                    recovery_trapped=true;
                    ran=1;
                    break;
                }
            }
            if (!recovery && slice.device_fallback) {
                slice.device_fallback=false;
                const Block *dev=(fi || ((fb->flags&BF_VECTOR_ACCESS) && fb->count>1))
                                 ? single_op_at(c,fb,fi) : fb;
                if (c->stats.flushes!=flushes_seen) {
                    flush_all_code_caches(c);
                    flushes_seen=c->stats.flushes;
                }
                unsigned dw=dev ? blk_dev_width(dev) : 0;
                if (dw) {
                    bool ds=(dev->flags&BF_DEV_STORE)!=0;
                    bool is_vec=(dev->flags&BF_VECTOR_ACCESS)!=0;
                    uint64_t next_rip=dev->pc+(dev->count==1 ? dev->len : dev->data->offsets[1]);
                    if (!(dev->flags&BF_WIDE)) next_rip=(uint32_t)next_rip;
                    bool ok=false, is_vram=false;
                    uint64_t prev_hpet=s->hpet_accesses;
                    if (is_vec) {
#ifdef PT_XNU_PRIMARY
                        if (s->bus && s->bus->video) {
                            X86Walk video=x86_video_walk(mem,slice.missed_va,ds ? X86_WRITE : X86_READ,user);
                            if (video.status==X86_MAPPED) {
                                uint8_t buf[16]={0};
                                if (ds) memcpy(buf,&s->xmm[dev->device_reg],dw);
                                if (dbt_bus_video(s,video.physical,buf,dw,ds)) {
                                    if (!ds) memcpy(&s->xmm[dev->device_reg],buf,16);
                                    ok=true;
                                    is_vram=true;
                                }
                            }
                        }
#endif
                    } else {
                        unsigned dreg=dev->device_reg&15u;
                        bool imm0=(dev->device_reg&0x10u)!=0;
                        uint64_t *reg=&s->frame.gpr[dreg];
                        uint64_t value=imm0 ? 0 : (*reg&width_mask(dw));
                        uint64_t base_ticks=s->ticks;
                        s->ticks=base_ticks+ran;
#ifdef PT_XNU_PRIMARY
                        if (s->bus && s->bus->video) {
                            X86Walk video=x86_video_walk(mem,slice.missed_va,ds ? X86_WRITE : X86_READ,user);
                            if (video.status==X86_MAPPED && dbt_bus_video(s,video.physical,&value,dw,ds)) {
                                if (!ds) *reg=value&width_mask(dw);
                                ok=true;
                                is_vram=true;
                            }
                        }
#endif
                        if (!ok && !user) {
                            ok=x86_block_device_access(mem,s,slice.missed_va,dw,&value,ds);
                            if (ok && !ds) *reg=value&width_mask(dw);
                        }
                        s->ticks=base_ticks;
                    }
                    if (ok) {
                        s->frame.rip=next_rip;
                        ran++;
                        bool cur_flushed=false;
                        if (atomic_load_explicit(&c->external_flush,memory_order_acquire)) {
                            atomic_store_explicit(&c->external_flush,0,memory_order_relaxed);
                            atomic_store_explicit(&c->external_flush_banks,0,memory_order_relaxed);
                            flush_slice_caches(c);
                            page=NULL;
                            step_count=0;
                            cur_flushed=true;
                        } else {
                            uint64_t fmask=peer_code_written(c,1);
                            slice.stack_tlb_tag=UINT64_C(1)<<48;
                            if (fmask) {
                                c->xflush[3]++;
                                if (fmask&(UINT64_C(1)<<(unsigned)(bk-c->banks))) {
                                    page=NULL;
                                    step_count=0;
                                    cur_flushed=true;
                                }
                            }
                        }
                        if (cur_flushed || hvf_fallback) break;
                        if ((c->coherent || ran>1) && (!ds || is_vram) && (prev_hpet || !s->hpet_accesses) &&
                            (!s->bus || !s->bus->levels || s->pending || s->in_service)) continue;
                        break;
                    }
                }
            }
            if (!recovery && (fb->flags&BF_EQUAL) && !blk_repeat(fb)) {
                Block *one=single_op_at(c,fb,0);
                if (c->stats.flushes!=flushes_seen) {
                    flush_all_code_caches(c);
                    flushes_seen=c->stats.flushes;
                }
                if (one && blk_repeat(one)) {
                    if (ran>=limit) break;
                    unsigned room=watch && watch[(uint16_t)fb->pc] ? 1 : limit-ran;
                    bool need_flush=false;
                    uint64_t string_page;
                    unsigned n=run_string(c,one,(StringEntry)(c->arena+one->entry),mem,s,room,paging,&need_flush,&string_page);
                    if (n) {
                        if (need_flush) {
                            if (!page_overwritten(c,string_page)) flush_slice_caches(c);
                            page=NULL;
                            step_count=0;
                        }
                        ran+=n;
                        c->stats.blocks++;
                        if (hvf_fallback) break;
                        continue;
                    }
                }
            }
            unsigned fdw=(!user && !(fb->flags&BF_VECTOR_ACCESS)) ? blk_dev_width(fb) : 0;
            if (!ran && fdw) {
                bool fds=(fb->flags&BF_DEV_STORE)!=0;
                unsigned dreg=fb->device_reg&15u;
                bool imm0=(fb->device_reg&0x10u)!=0;
                uint64_t *reg=&s->frame.gpr[dreg];
                uint64_t value=imm0 ? 0 : (*reg&width_mask(fdw));
                if (x86_block_device_access(mem,s,slice.missed_va,fdw,&value,fds)) {
                    if (!fds) *reg=value&width_mask(fdw);
                    uint64_t nrip=fb->pc+(fb->count==1 ? fb->len : fb->data->offsets[1]);
                    s->frame.rip=(fb->flags&BF_WIDE) ? nrip : (uint32_t)nrip;
                    ran=1;
                    break;
                }
            }
            c->stats.exits++;
            DBT_STOP(DBT_EXIT);
        }
        // STI or POPF may expose a pending interrupt. Re-evaluate the
        // shadow and timer budget before executing another instruction.
        if (recovery) {
            if (slice.split) {
                X86Operand *m=&slice.operand;
                memcpy(mem->ram+m->physical[0],slice.scratch,m->first_bytes);
                memcpy(mem->ram+m->physical[1],slice.scratch+m->first_bytes,slice.split-m->first_bytes);
            }
            break;
        }
        bool flush_after=ran>prev_ran && (b->flags&BF_FLUSH_AFTER) && port_flushes(b,s);
        if (slice.written_sensitive || flush_after) {
            bool need_full=false, need_code=false, need_wtlb=false;
            if (flush_after) {
                need_full=true;
            } else if (!slice.written) {
                // Already flushed inside slice_x87_op/slice_fx/slice_sw_trap.
                slice.written_sensitive=false;
                break;
            } else if (memcmp(slice.written,slice.sens_old_bytes,slice.sens_len)==0) {
            } else if ((slice.sens_role&ROLE_PT) && !(slice.sens_role&ROLE_CODE) &&
                       (s->cr4&32) && slice.sens_len<=8 && (slice.sens_off&7)+slice.sens_len<=8 &&
                       !(slice.sens_old_pte&1)) {
            } else if (!(slice.sens_role&ROLE_PT)) {
                unsigned b0=slice.sens_off>>6, b1=(slice.sens_off+slice.sens_len-1)>>6;
                uint64_t wmask=(UINT64_C(1)<<b0)|(UINT64_C(1)<<b1);
                if (!(get_code_lines(c,slice.sens_pfn)&wmask)) {
                    mark_role(c,slice.sens_pfn,ROLE_MIXED);
                } else {
                    uint64_t bmask=get_code_banks(c,slice.sens_pfn);
                    if (bmask) {
                        if (c->bank_tag_gen>=UINT32_MAX-CACHE_BANKS-1) {
                            for (unsigned s0=0;s0<SETS;s0++)
                                for (unsigned w0=0;w0<WAYS;w0++) c->blocks[s0][w0].valid_gen=0;
                            c->bank_tag_gen=1;
                        }
#ifdef PT_X86_HVF
                        bool closed=hvf_close_page(c->hvf,slice.sens_pfn);
#endif
                        for (unsigned bi=0;bi<CACHE_BANKS;bi++) {
                            if (!(bmask&(UINT64_C(1)<<bi))) continue;
                            CacheBank *cb=&c->banks[bi];
                            c->cstat[10]++;
#ifdef PT_X86_HVF
                            x86_dbt_dirty_sites[4]++;
                            // Its mappings stay: read-only until the next store.
                            if (cb->valid && !closed) hvf_mark_cr3_dirty(c->hvf,cb->cr3,true);
#endif
                            recent_flush(cb);
                            fetch_flush(cb);
                            l1_jc_flush(&cb->l1_jc);
                            l2_jc_flush(&cb->l2_jc);
                            cb->jc_has_math=cb->jc_has_simd=false;
                            if (cb->valid) cb->valid_tag=++c->bank_tag_gen;
                        }
                        if (bmask&(UINT64_C(1)<<(unsigned)(bk-c->banks))) {
                            page=NULL;
                            step_count=0;
                        }
                        c->code_banks[slice.sens_pfn]=0;
                        c->code_lines[slice.sens_pfn]=0;
                    }
                    if (page && ((uint64_t)(page-mem->ram)>>12)==slice.sens_pfn) {
                        page=NULL;
                        step_count=0;
                    }
                    if (!(get_role(c,slice.sens_pfn)&ROLE_MIXED)) {
                        clear_role_bit(c,slice.sens_pfn,ROLE_CODE);
                        withdraw_marks(c,slice.sens_pfn);
                    }
                }
            } else {
                uint64_t dmask=get_pt_banks(c,slice.sens_pfn);
                uint64_t cmask=get_code_pt_banks(c,slice.sens_pfn) | get_code_banks(c,slice.sens_pfn);
                bool wtlb_only=false, closed=false, one=false;
                uint64_t one_va=0;
                const uint8_t *unmapped=NULL; // the one page that translations are dropped for
                if ((slice.sens_role&ROLE_PT) && !(slice.sens_role&ROLE_CODE)) {
                    unsigned b0=slice.sens_off>>6, b1=(slice.sens_off+slice.sens_len-1)>>6;
                    uint64_t wmask=(UINT64_C(1)<<b0)|(UINT64_C(1)<<b1);
                    if (!(get_code_lines(c,slice.sens_pfn)&wmask)) cmask=0;
                }
                if ((slice.sens_role&ROLE_PT) && !(slice.sens_role&ROLE_CODE) &&
                    (s->cr4&32) && slice.sens_len<=8 && (slice.sens_off&7)+slice.sens_len<=8) {
                    uint64_t new_pte=0;
                    memcpy(&new_pte,slice.sens_pte_ptr,8);
                    uint64_t old_pte=slice.sens_old_pte;
                    const uint64_t NON_CODE_BITS=UINT64_C(0x7ff0000000000f42);
                    if ((old_pte&1) && (new_pte&1) && (((old_pte^new_pte)&~(NON_CODE_BITS|0x20u))==0)) {
                        bool a_cleared=(old_pte&0x20u) && !(new_pte&0x20u);
                        bool wd_cleared=((old_pte&0x42u)&~(new_pte&0x42u))!=0;
                        if (!a_cleared) {
                            cmask=0;
                            if (!wd_cleared) {
                                dmask=0;
                            } else {
                                wtlb_only=true;
                            }
                        } else {
                        }
                    } else {
                    }
                    // Translations depend on an entry only when it maps a
                    // page they were fetched from or a table on the way to
                    // one. Any other entry sharing the line can change
                    // without touching them; data translations still go.
                    if ((old_pte&0x81u)==1) {
                        uint64_t frame=(old_pte&UINT64_C(0x000ffffffffff000))>>12;
                        if (frame<c->page_role_cap && !(get_role(c,frame)&ROLE_PT)) unmapped=mem->ram+(frame<<12);
                    }
                    if (cmask && (old_pte&1)) {
                        uint64_t frame=(old_pte&UINT64_C(0x000ffffffffff000))>>12;
                        bool plain=!(old_pte&0x80u) && frame<c->page_role_cap &&
                                   !(get_role(c,frame)&(ROLE_CODE|ROLE_PT));
                        c->ptstat[0]++;
                        if (plain) c->ptstat[1]++;
                        if ((old_pte&0x20u) && !(new_pte&0x20u)) c->ptstat[2]++;
                        if (plain && c->pt_refine) cmask=0;
#ifdef PT_X86_HVF
                        // It mapped a page of code: only that page's blocks
                        // depend on it. The rest stay, and so does what is
                        // known about this table.
                        if (cmask && !(old_pte&0x80u) && frame<c->page_role_cap &&
                            !(get_role(c,frame)&ROLE_PT))
                            closed=hvf_unmap_code(c,frame,cmask);
#endif
                    }
#ifdef PT_X86_HVF
                    // An entry that maps one page changes one entry of the
                    // shadow tables; a table that goes away, everything.
                    if (c->hvf && c->hvf->page_base && (old_pte&1)) {
                        uint64_t frame=(old_pte&UINT64_C(0x000ffffffffff000))>>12;
                        uint32_t base=slice.sens_pfn<HVF_PAGES ? c->hvf->page_base[slice.sens_pfn] : 0;
                        if (!(old_pte&0x80u) && (frame>=c->page_role_cap || !(get_role(c,frame)&ROLE_PT))) {
                            one=base && (!cmask || closed);
                            one_va=((uint64_t)(base-1u)<<21) | ((uint64_t)(slice.sens_off>>3)<<12);
                        } else if (frame<c->page_role_cap && frame<HVF_PAGES &&
                                   !(get_pt_banks(c,frame)&~(dmask|cmask))) {
                            c->hvf->page_base[frame]=0;
                        }
                    }
#endif
                }
                uint64_t bmask=dmask | cmask;
                if (bmask) {
                    unsigned cur_bi=(unsigned)(bk-c->banks);
                    if (cmask && c->bank_tag_gen>=UINT32_MAX-CACHE_BANKS-1) {
                        for (unsigned s0=0;s0<SETS;s0++)
                            for (unsigned w0=0;w0<WAYS;w0++) c->blocks[s0][w0].valid_gen=0;
                        c->bank_tag_gen=1;
                    }
                    for (unsigned bi=0;bi<CACHE_BANKS;bi++) {
                        uint64_t bit=UINT64_C(1)<<bi;
                        if (!(bmask&bit)) continue;
                        CacheBank *cb=&c->banks[bi];
                        c->cstat[(cmask&bit) ? 11 : 12]++;
#ifdef PT_X86_HVF
                        if (cmask&bit) x86_dbt_dirty_sites[5]++;
                        if (cb->valid && one) hvf_drop_page(c->hvf,cb->cr3,one_va);
                        else if (cb->valid) hvf_mark_cr3_dirty(c->hvf,cb->cr3,(cmask&bit) && !closed);
#endif
                        if (cmask&bit) {
                            if (bi==cur_bi || closed) {
                                tlb_unmap(cb,(unsigned)(slice.sens_off>>3),unmapped,false);
                                l1_jc_flush(&cb->l1_jc);
                                l2_jc_flush(&cb->l2_jc);
                                fetch_flush(cb);
                                recent_flush(cb);
                                cb->jc_has_math=cb->jc_has_simd=false;
                                if (cb->valid) cb->valid_tag=++c->bank_tag_gen;
                                page=NULL;
                                step_count=0;
                            } else {
                                bank_clear(cb);
                            }
                        } else {
                            // Data-only page table: L1/L2 jump caches, recent and
                            // fetch_cache stay warm.
                            tlb_unmap(cb,(unsigned)(slice.sens_off>>3),unmapped,wtlb_only);
                        }
                    }
                    if (!wtlb_only && !one && !unmapped) c->pt_banks[slice.sens_pfn]=0;
                    if (cmask && !closed) {
                        c->code_pt_banks[slice.sens_pfn]=0;
                        c->code_banks[slice.sens_pfn]=0;
                        c->code_lines[slice.sens_pfn]=0;
                    }
                }
            }
            if (need_full) {
                flush_slice_caches(c);
                page=NULL;
                step_count=0;
            } else if (need_code) {
                flush_all_code_caches(c);
                if (c->bank_tag_gen>=UINT32_MAX-CACHE_BANKS-1) {
                    for (unsigned s0=0;s0<SETS;s0++)
                        for (unsigned w0=0;w0<WAYS;w0++) c->blocks[s0][w0].valid_gen=0;
                    c->bank_tag_gen=1;
                }
                for (unsigned bi=0;bi<CACHE_BANKS;bi++)
                    if (c->banks[bi].valid) c->banks[bi].valid_tag=++c->bank_tag_gen;
                step_count=0;
            } else if (need_wtlb) {
                flush_all_write_tlbs(c);
            }
            slice.written_sensitive=false;
            slice.written=NULL;
        }
        if (slice.exit_reason==3 || !has_path) break;
    }
    if (slice.fl_op) {
        flush_lazy_flags(s,&slice);
    }
    if (fpsr_active) {
        uint64_t cur_fpsr;
        __asm__ volatile("mrs %0,fpsr\n\tmsr fpsr,%1" : "=&r"(cur_fpsr) : "r"(saved_fpsr));
        if (ran) sse_raise(s,cur_fpsr);
    }
    if (recovery) {
        for (unsigned k=0;k<slice.stored_n;k++) {
            x86_smp_snoop(s->smp,slice.stored[k].pa,slice.stored[k].len);
            x86_smp_notify_write(s->smp,s->apic_id,slice.stored[k].pa,slice.stored[k].len);
        }
        bool trap_sens=recovery_trapped && va_range_sensitive(c,mem,s,s->frame.gpr[4],48,false);
        bool flush_after=ran && last_b && (last_b->flags&BF_FLUSH_AFTER) && port_flushes(last_b,s);
        if (c->coherent && (slice.written_sensitive || trap_sens || flush_after)) {
            bool known=paging && slice.written_sensitive && !trap_sens && !flush_after &&
                       (slice.written ? !slice.split && slice.sens_off+slice.sens_len<=4096 : slice.touched_n>0);
            if (known && slice.written) known=page_overwritten(c,slice.sens_pfn);
            for (unsigned k=0;known && k<slice.touched_n;k++) known=page_overwritten(c,slice.touched[k]);
            if (!known) flush_slice_caches(c);
        }
    } else if (!c->coherent || !paging) {
        flush_slice_caches(c);
    }
    // Preserve an incoming interrupt shadow on failed translations.
    // A successful slice in that state retires exactly one non-STI op.
    if (shadow && ran) s->shadow=false;
    if (s->smp) s->ticks=x86_smp_now_ticks(s->smp);
    else s->ticks+=ran;
    c->stats.instructions+=ran;
    if (recovery) c->stats.recovered+=ran;
    if (user) c->stats.user+=ran;
    if (compat && user) c->stats.compat+=ran;
    if (!compat && user && ran && bk && bk->valid && bk->user_steps<1000000u)
        bk->user_steps+=ran;
    return ran;
}

// Every translated slice runs between two increments of the vCPU's slice
// counter, which x86_smp_quiesce watches.
static unsigned run_slice(X86DBT *c,X86Memory *mem,X86System *s,unsigned budget,
                          const uint8_t watch[65536],bool recovery)
{
    X86SMP *smp=s->smp;
    unsigned id=s->apic_id;
    if (!smp) return run_blocks(c,mem,s,budget,watch,recovery);
    // Device work since the top of the loop may have kept this vCPU away.
    x86_smp_beat(smp,id,true);
    __atomic_add_fetch(&smp->vcpu[id].slice_seq,1u,__ATOMIC_SEQ_CST);
    unsigned n=run_blocks(c,mem,s,budget,watch,recovery);
    __atomic_add_fetch(&smp->vcpu[id].slice_seq,1u,__ATOMIC_SEQ_CST);
    return n;
}

unsigned x86_dbt_run(X86DBT *c,X86Memory *mem,X86System *s,unsigned budget,
                     const uint8_t watch[65536])
{
    return run_slice(c,mem,s,budget,watch,false);
}

unsigned x86_dbt_dispatch(X86DBT *c,X86Memory *mem,X86System *s,unsigned budget,
                          const uint8_t watch[65536])
{
    unsigned n=x86_dbt_run(c,mem,s,budget,watch);
    if (n || !budget) return n;
    return run_slice(c,mem,s,1,watch,true);
}
