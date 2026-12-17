// Bounded x86-64 loop -> ARM64 function unsigned(State *).
// Guest register i lives in Xi+1. X0 holds the state pointer throughout.
// W11 saves the last result for parity. W12 is scratch. Apple silicon has FlagM.
#include "jit.h"
#include "pt-neon.h"

#if !defined(__APPLE__) || !defined(__aarch64__)
#error "The Intel JIT targets Apple silicon only"
#endif
_Static_assert(offsetof(State, xmm) == 128, "Q register offsets must match the state layout");

enum { NZCV = 1, CARRY = 2, PARITY = 4 };
typedef struct {
    unsigned next, target, op, dst, src, wide;
    unsigned live, needed, offset, vector;
    unsigned base, index, scale, memory_source;
    int32_t displacement;
} Insn;

static int supported(unsigned r) {
    return r == 0 || r == 1 || r == 2 || r == 3 || r == 6 || r == 7 || r == 8 || r == 9;
}

// MOV with a 64-bit effective address. Require a base, optionally a
// scaled index and signed displacement. No RIP-relative or absolute form.
static unsigned address(Insn *ins, unsigned rex, unsigned modrm,
                        const uint8_t *p, unsigned i, unsigned end) {
    unsigned mode = modrm >> 6, base = modrm & 7;
    if (base == 4) {
        if (i == end)
            return 0;
        unsigned sib = p[i++];
        base = sib & 7;
        unsigned index = ((sib >> 3) & 7) | ((rex & 2) << 2);
        if (index != 4) {
            if (!supported(index))
                return 0;
            ins->index = index + 1;
            ins->scale = sib >> 6;
        }
    }
    base |= (rex & 1) << 3;
    if (!supported(base))
        return 0;
    ins->base = base + 1;
    if (mode == 1) {
        if (i == end)
            return 0;
        ins->displacement = (int8_t)p[i++];
    } else if (mode == 2) {
        if (end - i < 4)
            return 0;
        uint32_t raw = 0;
        for (unsigned j = 0; j < 4; j++)
            raw |= (uint32_t)p[i++] << (8 * j);
        ins->displacement = (int32_t)raw;
    }
    return i;
}

// X13 = effective address minus 0x6000, modulo 2^64. An unsigned
// comparison rejects underflow and any transfer straddling the upper end.
// X15 points at the RAM array. On fault return the guest byte offset + 1.
static unsigned memory(const Insn *ins, unsigned pc, uint32_t *out, HVFFault *fault_pc) {
    unsigned n = 0;
    if (!ins->memory_source && (ins->needed & NZCV))
        out[n++] = 0xd53b420e; // MRS X14,NZCV
    out[n++] = 0xd140180d | (ins->base << 5); // SUB X13,Xbase,#6,LSL #12
    if (ins->index)
        out[n++] = 0x8b0001ad | (ins->index << 16) | (ins->scale << 10);
    int32_t d = ins->displacement;
    if (d && d > -4096 && d < 4096) {
        out[n++] = (d < 0 ? 0xd10001ad : 0x910001ad) | ((unsigned)(d < 0 ? -d : d) << 10);
    } else if (d) {
        out[n++] = 0x5280000c | (((uint32_t)d & 65535) << 5);
        out[n++] = 0x72a0000c | (((uint32_t)d >> 16) << 5);
        out[n++] = 0x8b2cc1ad; // ADD X13,X13,W12,SXTW
    }
    unsigned limit = RAM_SIZE - (ins->vector ? 16 : ins->wide ? 8 : 4);
    if (fault_pc) {
        // HVF sandbox: three pages, followed by an unmapped guard.
        // SCTLR.A traps unaligned accesses before a split store.
        out[n++] = 0xf1400dbf; // CMP X13,#3,LSL #12
        out[n++] = 0x54000063; // B.LO past fault return
    } else {
        out[n++] = 0xf10001bf | (limit << 10); // CMP X13,#limit
        out[n++] = 0x54000069; // B.LS past fault return
    }
    out[n++] = 0x52800000 | ((pc + 1) << 5);
    out[n++] = 0xd65f03c0;
    if (!ins->memory_source && (ins->needed & NZCV))
        out[n++] = 0xd51b420e; // MSR NZCV,X14
    if (fault_pc)
        fault_pc[n].offset_plus_one = pc + 1;
    if (ins->vector) {
        out[n++] = 0x3ced69e0 | ins->src; // LDR Qsrc,[X15,X13]
        return n;
    }
    unsigned op = ins->op == 0x89 ? 0xb82d69e0 : 0xb86d69e0; // LDR/STR
    out[n++] = op | (ins->wide ? 0x40000000 : 0) | ins->src;
    return n;
}

// Recognize multi-byte 0F 1F /0 alignment NOPs, including Clang's 66
// and CS prefixes. Decode only the length. No memory access takes place.
static unsigned nop_length(const uint8_t *p, unsigned size) {
    unsigned n = 0;
    while (n < size && n < 12 && (p[n] == 0x66 || p[n] == 0x2e))
        n++;
    if (size - n < 3 || p[n] != 0x0f || p[n+1] != 0x1f || (p[n+2] & 0x38))
        return 0;
    unsigned mod = p[n+2] >> 6, base = p[n+2] & 7;
    n += 3;
    if (mod != 3 && base == 4) {
        if (n == size)
            return 0;
        base = p[n++] & 7;
    }
    if (mod == 1)
        n++;
    if (mod == 2 || (mod == 0 && base == 5))
        n += 4;
    return n <= size && n <= 15 ? n : 0;
}

// Index by guest byte offset. Interior bytes have next == 0.
static int decode(const uint8_t *p, unsigned *limit, Insn *block, unsigned *vectors, int prefix, int leaf, unsigned counter) {
    unsigned end = *limit;
    for (unsigned i = 0; i < end;) {
        Insn *ins = &block[i];
        unsigned padding = nop_length(p+i, end-i);
        if (padding) {
            ins->op = 0x200;
            i += padding;
            ins->next = i;
            continue;
        }
        if (prefix && (p[i] == 0xeb || (p[i] & 0xf0) == 0x70)) {
            if (end - i < 2 || p[i+1] > 127)
                return 0;
            *limit = end = i;
            break;
        }
        if ((p[i] & 0xf0) == 0x70) {
            if (end - i < 2)
                return 0;
            ins->op = p[i];
            ins->target = i + 2 + p[i+1]; // Negative rel8 also exceeds end.
            if (ins->target > end)
                return 0;
            i += 2;
        } else if (p[i] == 0x66) {
            if (end - i < 4 || p[i+1] != 0x0f)
                return 0;
            i += 2;
            ins->op = p[i++];
            if (ins->op == 0x38) {
                if (end - i < 2)
                    return 0;
                ins->op = 0x3800 | p[i++];
            }
            unsigned modrm = p[i++];
            ins->src = modrm & 7;
            ins->dst = (modrm >> 3) & 7;
            ins->vector = pt_neon_opcode(ins->op);
            if (!ins->vector || modrm < 0xc0 || ins->src > 2 || ins->dst > 2)
                return 0;
            *vectors |= (1u << ins->src) | (1u << ins->dst);
            if (ins->op == 0x3800)
                *vectors |= 1u << 4;
        } else {
            unsigned rex = 0;
            if ((p[i] & 0xf0) == 0x40)
                rex = p[i++];
            if (end - i < 2)
                return 0;
            ins->wide = rex & 8 ? 0x80000000u : 0;
            ins->op = p[i++];
            if (ins->op == 0x0f) {
                if (!ins->wide || end - i < 2)
                    return 0;
                ins->op = 0x100 | p[i++];
            }
            unsigned modrm = p[i++];
            unsigned src = ((modrm >> 3) & 7) | ((rex & 4) << 1);
            if ((modrm & 0xc0) != 0xc0) {
                if (!supported(src) || (ins->op != 0x89 && src == counter))
                    return 0;
                if (ins->op == 0x1af) {
                    // Only DEC may follow IMUL. Its undefined flags cannot
                    // escape into a branch before DEC overwrites them.
                    if (!leaf)
                        return 0;
                    ins->memory_source = 1;
                    ins->dst = src + 1;
                    ins->src = 12;
                } else if (ins->op == 0x03 || ins->op == 0x33 || ins->op == 0x2b ||
                           ins->op == 0x23 || ins->op == 0x0b) {
                    // ALU reg,[mem]. Load into X12 after address generation,
                    // then use the ordinary ALU path, including flag handling.
                    ins->op -= 2;
                    ins->memory_source = 1;
                    ins->dst = src + 1;
                    ins->src = 12;
                } else if (ins->op == 0x89 || ins->op == 0x8b) {
                    ins->src = src + 1;
                } else {
                    return 0;
                }
                i = address(ins, rex, modrm, p, i, end);
                if (!i || (ins->op == 0x1af && i != end))
                    return 0;
                ins->next = i;
                continue;
            }
            if (ins->op == 0x1af)
                return 0; // no register-only IMUL yet
            unsigned dst = (modrm & 7) | ((rex & 1) << 3);
            if (ins->op == 0x142 || ins->op == 0x147) {
                unsigned temp = src;
                src = dst;
                dst = temp;
            }
            int compare = ins->op == 0x39 || ins->op == 0x85;
            if (!supported(dst) || !supported(src) || (dst == counter && !compare))
                return 0;
            ins->dst = dst + 1;
            ins->src = src + 1;
        }
        ins->next = i;
    }
    // Prefix exits keep all supported flags live for independently
    // compiled successors. W11 and NZCV survive both direct links.
    if (prefix)
        block[end].live = NZCV | CARRY | PARITY;
    else if (leaf)
        block[end].live = NZCV | CARRY; // DEC preserves the previous CF
    // Forward edges only. Merge both successors before deciding which
    // flags must survive. MOV preserves all flags, even across a join.
    for (unsigned i = end; i-- > 0;) {
        Insn *ins = &block[i];
        if (!ins->next)
            continue;
        ins->needed = block[ins->next].live;
        if (ins->target) {
            if (ins->target != end && !block[ins->target].next)
                return 0;
            unsigned pair = ins->op & 14;
            unsigned use = pair == 10 ? PARITY : NZCV;
            if (pair == 2 || pair == 6)
                use |= CARRY;
            ins->live = use | ins->needed | block[ins->target].live;
        } else if (ins->op == 0x142 || ins->op == 0x147) {
            ins->live = ins->needed | NZCV | CARRY;
        } else if (ins->op == 0x200 || ins->op == 0x8b || ins->vector || ins->op == 0x89) {
            ins->live = ins->needed;
        }
    }
    return 1;
}

// Emit a conditional branch with its relative displacement left blank.
static unsigned condition(uint32_t *out, unsigned n, unsigned op) {
    if ((op & 14) == 10) {
        // XOR fold the low byte into bit 0 without disturbing NZCV.
        out[n++] = 0x4a4b116c; // EOR W12,W11,W11,LSR #4
        out[n++] = 0x4a4c098c; // EOR W12,W12,W12,LSR #2
        out[n++] = 0x4a4c058c; // EOR W12,W12,W12,LSR #1
        out[n++] = (op & 1) ? 0x3700000c : 0x3600000c; // TBNZ/TBZ
    } else {
        // ARM C is always !CF, so LS/HI implement JBE/JA.
        static const unsigned cc[16] = {6,7,3,2,0,1,9,8,4,5,0,0,11,10,13,12};
        out[n++] = 0x54000000 | cc[op & 15];
    }
    return n;
}

// Caller bounds the counter. The only back edge is the decrement followed by JNZ to 0.
// All body instructions consume >=2 bytes and emit at most 14 words.
// A nonzero prefix limit stops at the next known guest block boundary.
// The decoder can end earlier at a forward branch.
static Layout translate_block_impl(const uint8_t *p, unsigned len, unsigned pc, unsigned prefix,
                                   uint32_t *out, HVFFault *fault_pc) {
    Layout bad = {0};
    if (len < 8 || len > MAX_CODE || pc > MAX_CODE - len || prefix > len - 8)
        return bad;
    unsigned end = prefix ? prefix : len - 6;
    Insn block[MAX_CODE] = {0};
    unsigned vectors = 0;
    int leaf = !prefix && leaf_exit(p, len);
    if (!decode(p, &end, block, &vectors, prefix != 0, leaf, counter_reg(p, len)))
        return bad;
    // HVF pairs enter the loop with resident registers. Restrict the
    // predecessor to straight register operations with an unambiguous
    // last arithmetic producer. Reject paths that would need a merge.
    if (fault_pc && prefix) {
        if (end != prefix || vectors)
            return bad;
        unsigned producer = 0;
        for (unsigned i = 0; i < end; i = block[i].next) {
            const Insn *ins = &block[i];
            if (ins->base || (ins->op != 0x01 && ins->op != 0x29 && ins->op != 0x89))
                return bad;
            producer |= ins->op != 0x89;
        }
        if (!producer)
            return bad;
    }
    Layout layout = {.length = len};
    if (prefix) {
        layout.length = end;
        layout.advance = end;
        if (end < prefix) {
            layout.length += 2;
            layout.advance = layout.length + p[end+1];
            layout.conditional = p[end] != 0xeb;
        }
        layout.defines_flags = !block[0].live;
        layout.needs_flags = layout.conditional && !layout.defines_flags;
    } else if (leaf) {
        // Require the body to produce its own flags on every iteration.
        if (p[end+4] != 257 - len || block[0].live)
            return bad;
    } else {
        if (p[end] != 0x48 || p[end+1] != 0x83 || p[end+2] != 0xe9 ||
            p[end+3] != 1 || p[end+4] != 0x75 || p[end+5] != 256 - len)
            return bad;
        layout.needs_flags = block[0].live != 0;
    }
    if (!pc && layout.needs_flags)
        return bad;
    unsigned n = 0;
    // Transfer the four GPR pairs without touching unused state.
    out[n++] = 0xa9400801; // LDP X1,X2,[X0]
    out[n++] = 0xa9411003; // LDP X3,X4,[X0,#16]
    out[n++] = 0xa9432007; // LDP X7,X8,[X0,#48]
    out[n++] = 0xa9442809; // LDP X9,X10,[X0,#64]
    for (unsigned v = 0; v < 3; v++)
        if (vectors & (1u << v))
            out[n++] = 0x3dc02000 | (v << 10) | v; // LDR Qv,[X0,#128+16*v]
    if (vectors & (1u << 4))
        out[n++] = pt_neon_mask(4);
    out[n++] = fault_pc ? 0xd140100f : // SUB X15,X0,#4,LSL #12 (HVF sandbox only)
               0x9100000f | (offsetof(State, ram) << 10); // ADD X15,X0,#ram
    unsigned loop = n;
    // Only a straight MOV/NOP prefix preserves the incoming guest flags.
    // On later iterations the preceding SUB RCX,1 supplies those flags.
    int restartable = !leaf && !prefix;
    for (unsigned i = 0; i < end; i = block[i].next) {
        Insn *ins = &block[i];
        ins->offset = n;
        if (ins->op == 0x200)
            continue;
        if (ins->op != 0x89 && ins->op != 0x8b)
            restartable = 0;
        if (ins->target) {
            n = condition(out, n, ins->op);
            continue;
        }
        if (ins->base) {
            n += memory(ins, pc + i, out + n, fault_pc ? fault_pc + n : NULL);
            // The last word is the actual LDR/STR. Skip it on successful
            // emulation for the interpreter's simple [base] form. Linked
            // entries also preserve live NZCV and parity across the MOV.
            if (fault_pc && restartable && (!ins->needed || pc) && !ins->vector &&
                (p[ins->next - 1] & 0xc0) == 0 &&
                ins->next - i == 2u + ((p[i] & 0xf0) == 0x40)) {
                fault_pc[n-1].mov_length = ins->next - i;
                fault_pc[n-1].linked_flags = pc != 0;
            }
            if (!ins->memory_source)
                continue;
        }
        if (ins->vector) {
            n += pt_neon_emit(out + n, ins->op, ins->dst, ins->dst, ins->src, 3, 4);
            continue;
        }
        unsigned lhs = ins->dst, dst = lhs, base;
        if (ins->op == 0x142 || ins->op == 0x147) {
            // CMOVB/CMOVA select the source on CC/HI, preserving NZCV.
            unsigned cc = ins->op == 0x142 ? 3 : 8;
            out[n++] = 0x9a800000 | (dst << 16) | (cc << 12) | (ins->src << 5) | dst;
            continue;
        }
        if (ins->op == 0x1af) {
            // Signed overflow iff the high product differs from the low
            // product's sign extension. Normalize CF to inverted ARM C.
            out[n++] = 0x9b4c7c0e | (dst << 5); // SMULH X14,Xdst,X12
            out[n++] = 0x9b0c7c00 | (dst << 5) | dst; // MUL Xdst,Xdst,X12
            out[n++] = 0xeb80fddf | (dst << 16); // CMP X14,Xdst,ASR #63
            out[n++] = 0x1a9f07ed; // CSET W13,NE
            out[n++] = 0x6b0d03ff; // CMP WZR,W13
            continue;
        }
        int flags = ins->needed & NZCV;
        int parity = ins->needed & PARITY;
        int subtract = ins->op == 0x29 || ins->op == 0x39;
        switch (ins->op) {
        case 0x01: base = flags ? 0x2b000000 : 0x0b000000; break;
        case 0x39: // CMP
        case 0x29: base = flags ? 0x6b000000 : 0x4b000000; break;
        case 0x85: // TEST
        case 0x21: base = flags ? 0x6a000000 : 0x0a000000; break;
        case 0x31: base = 0x4a000000; break;
        case 0x09: base = 0x2a000000; break;
        case 0x89: base = 0x2a000000; lhs = 31; break;
        default: return bad;
        }
        if (ins->op == 0x39 || ins->op == 0x85)
            dst = parity ? 11 : 31;
        // AF is bit 4 of lhs XOR rhs XOR result. Capture the inputs
        // before either register can be overwritten. W11 holds the result.
        if (fault_pc && prefix && parity && ins->op != 0x89)
            out[n++] = 0x4a000010 | (ins->src << 16) | (lhs << 5); // EOR W16,Wlhs,Wsrc
        out[n++] = base | ins->wide | (ins->src << 16) | (lhs << 5) | dst;
        if (ins->op == 0x89)
            continue;
        if (flags && (ins->op == 0x09 || ins->op == 0x31))
            out[n++] = 0x6a00001f | ins->wide | (dst << 16) | (dst << 5); // TST
        if ((ins->needed & CARRY) && !subtract)
            out[n++] = 0xd500401f; // CFINV. SUBS already produces !borrow.
        if (parity && dst != 11)
            out[n++] = 0x2a0003eb | (dst << 16); // MOV W11,Wdst
    }
    block[end].offset = n;
    for (unsigned i = 0; i < end; i = block[i].next) {
        if (block[i].target) {
            unsigned branch = block[block[i].next].offset - 1;
            out[branch] |= (block[block[i].target].offset - branch) << 5;
        }
    }
    if (!prefix) {
        if (leaf)
            out[n++] = 0x1a9f27ed; // CSET W13,CC (x86 carry)
        unsigned reg = counter_reg(p, len) + 1;
        out[n++] = 0xf1000400 | (reg << 5) | reg; // SUBS Xcounter,Xcounter,#1
        if (block[0].live & PARITY)
            out[n++] = 0x2a0203eb; // MOV W11,W2 for the next iteration
        unsigned delta = (loop - n) & 0x7ffff;
        out[n++] = 0x54000001 | (delta << 5); // B.NE
        out[n++] = 0xf9000000 | ((offsetof(State, carry) / 8) << 10) | (leaf ? 13 : 31);
        out[n++] = 0xa9000801; // STP X1,X2,[X0]
        out[n++] = 0xa9011003; // STP X3,X4,[X0,#16]
        out[n++] = 0xa9032007; // STP X7,X8,[X0,#48]
        out[n++] = 0xa9042809; // STP X9,X10,[X0,#64]
    }
    for (unsigned v = 0; v < 3; v++)
        if (vectors & (1u << v))
            out[n++] = 0x3d802000 | (v << 10) | v; // STR Qv
    if (prefix) {
        if (fault_pc)
            out[n++] = 0xd53b4211; // MRS X17,NZCV before any bounds checks
        // A local conditional hop selects one of two full-range B slots.
        // This also works when a TBZ cannot reach the destination directly.
        if (layout.conditional) {
            n = condition(out, n, p[end]);
            out[n-1] |= 2u << 5;
            out[n++] = 0xd4200000; // fallthrough
        }
        out[n++] = 0xd4200000; // taken or unconditional
    } else {
        out[n++] = 0x52800000; // success
        out[n++] = 0xd65f03c0; // RET
    }
    layout.words = n;
    return layout;
}

Layout translate_block(const uint8_t *p, unsigned len, unsigned pc, unsigned prefix,
                       uint32_t *out) {
    return translate_block_impl(p, len, pc, prefix, out, NULL);
}

#ifdef PT_HVF_TEST
size_t translate_hvf(const uint8_t *p, size_t len, uint32_t *out, HVFFault *fault_pc) {
    if (len > MAX_CODE || !fault_pc)
        return 0;
    for (unsigned i = 0; i < MAX_WORDS; ++i)
        fault_pc[i] = (HVFFault){0};
    return translate_block_impl(p, (unsigned)len, 0, 0, out, fault_pc).words;
}

size_t translate_hvf_pair(const uint8_t *p, size_t len, unsigned split,
                          uint32_t *out, HVFFault *fault_pc) {
    if (!p || !out || !fault_pc || len > MAX_CODE || !split || split >= len ||
        len - split < 8 || leaf_exit(p + split, len - split))
        return 0;
    // Compile independently. Publish the branch only after validating
    // both blocks and the terminal loop's back edge.
    uint32_t head[MAX_WORDS], tail[MAX_WORDS];
    HVFFault sites[MAX_WORDS] = {0};
    Layout a = translate_block_impl(p, (unsigned)len, 0, split, head, sites);
    if (!a.words || a.advance != split || a.conditional || !a.defines_flags)
        return 0;
    Layout b = translate_block_impl(p + split, (unsigned)len - split, split, 0, tail, sites);
    if (b.words <= ENTRY_LOADS || a.words + b.words > MAX_WORDS)
        return 0;
    for (unsigned i = 0; i < MAX_WORDS; ++i)
        fault_pc[i] = (HVFFault){0};
    head[a.words-1] = 0x14000000 | (ENTRY_LOADS + 1); // B past four LDPs
    for (unsigned i = 0; i < a.words; ++i)
        out[i] = head[i];
    for (unsigned i = 0; i < b.words; ++i) {
        out[a.words+i] = tail[i];
        fault_pc[a.words+i] = sites[i];
    }
    return a.words + b.words;
}
#endif

size_t translate(const uint8_t *p, size_t len, uint32_t *out, size_t capacity) {
    if (len > MAX_CODE || capacity < 7 * len + 24)
        return 0;
    Layout layout = translate_block(p, (unsigned)len, 0, 0, out);
    return layout.advance ? 0 : layout.words;
}

#include "function.inc"
