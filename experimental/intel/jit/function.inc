// Whole-function emitter. X11 holds the last result, X17 the XOR of
// both inputs and the result for AF. X16 limits visits to backward edges.
// Stack mode runs on a private State copy and commits on balanced exit.
static unsigned function_vector(const uint8_t *p, unsigned i, unsigned len,
                                unsigned pc, uint32_t *out, unsigned *words, unsigned *end) {
    unsigned prefix = p[i++], n = *words;
    unsigned rex = i < len && (p[i] & 0xf0) == 0x40 ? p[i++] : 0;
    if (len - i < 3 || p[i++] != 0x0f)
        return 0;
    unsigned op = p[i++], m = p[i++], d = (m >> 3) & 7, s = m & 7;
    if (d >= 4 || (rex & 4))
        return 0;
    if (prefix == 0xf3) {
        if (op != 0x6f || m >= 192)
            return 0;
        Insn load = {.vector = 1, .src = d, .needed = NZCV};
        i = address(&load, rex, m, p, i, len);
        if (!i)
            return 0;
        n += memory(&load, pc, out + n, NULL);
    } else if (!rex && op == 0xc6 && (m & 0xc7) == 5) {
        // SHUFPD xmm,[rip+disp32],2 selects the high lane of a trailing
        // aligned literal. Include the literal in the cache identity.
        if (len < 16 || len % 16 || i+5 > len-16 || p[i+4] != 2)
            return 0;
        unsigned disp = 0;
        for (unsigned k = 0; k < 4; k++)
            disp |= (unsigned)p[i+k] << (8*k);
        i += 5;
        if (disp != len-16-i)
            return 0;
        *end = len-16;
        for (unsigned k = 0; k < 4; k++) {
            unsigned pos = len-8 + 2*k;
            unsigned half = p[pos] | (p[pos+1] << 8);
            out[n++] = (k ? 0xf280000c : 0xd280000c) | (k << 21) | (half << 5);
        }
        out[n++] = 0x4e181d80 | d; // MOV Vd.D[1],X12
    } else if (m < 192) {
        return 0;
    } else if (rex == 0x48 && supported(s) && (op == 0x6e || op == 0x7e)) {
        out[n++] = op == 0x6e ? 0x9e670000 | ((s+1) << 5) | d :
                                0x9e660000 | (d << 5) | (s+1);
    } else if (rex || s >= 4) {
        return 0;
    } else if (op == 0x70 && i < len) {
        unsigned mask = p[i++];
        if (mask == 0x4e)
            out[n++] = 0x6e004000 | (s << 16) | (s << 5) | d; // EXT #8
        else if (mask == 0xee)
            out[n++] = 0x4e180400 | (s << 5) | d; // DUP high doubleword
        else
            return 0;
    } else if (op == 0x76) {
        out[n++] = 0x6ea08c00 | (s << 16) | (d << 5) | d; // PCMPEQD
    } else if (op == 0x54) {
        out[n++] = 0x4e201c00 | (s << 16) | (d << 5) | d; // ANDPD
    } else if (pt_neon_opcode(op)) {
        out[n++] = pt_neon_opcode(op) | (s << 16) | (d << 5) | d;
    } else {
        return 0;
    }
    *words = n;
    return i;
}

// X5 indexes the private RAM window. X6 starts at 1 and shifts in a bit
// per slot (1 for a return PC, 0 for data). The sentinel reaches bit 15
// after filling [0x6080,0x60f8). Never use the host stack or link register.
static unsigned stack_guard(uint32_t *out, unsigned n, unsigned test, unsigned pc) {
    out[n++] = test; // skip fault return if valid
    out[n++] = 0x52800000 | ((pc+1) << 5);
    out[n++] = 0xd65f03c0;
    return n;
}

// The low bits of X6 describe the current frame up to its first return PC
// or sentinel. Require all accessed slots to be data. For space below RSP,
// check that the sentinel would still fit after reserving those slots.
static unsigned check_slots(uint32_t *out, unsigned n, unsigned pc, unsigned slots, int below) {
    if (below)
        out[n++] = 0xd340fccd | ((16-slots) << 16); // LSR X13,X6,#(16-slots)
    else
        out[n++] = 0xd34000cd | ((slots-1) << 10); // UBFX X13,X6,#0,#slots
    return stack_guard(out, n, 0xb400006d, pc); // CBZ X13
}

static unsigned adjust_stack(uint32_t *out, unsigned n, unsigned pc, unsigned bytes, int sub) {
    unsigned slots = bytes / 8;
    n = check_slots(out, n, pc, slots, sub);
    // X5 and RSP differ by 0x6000. Both stay positive and within the same
    // low byte range, so flags and deferred parity/AF agree for valid moves.
    out[n++] = 0xd280000c | (bytes << 5);
    out[n++] = 0xca0c00b1; // EOR X17,X5,X12
    out[n++] = sub ? 0xeb0c00a5 : 0xab0c00a5; // SUBS/ADDS X5,X5,X12
    out[n++] = 0xca050231;
    out[n++] = 0xaa0503eb; // MOV X11,X5
    if (sub) {
        out[n++] = 0xd34000c6 | ((64-slots) << 16) | ((63-slots) << 10); // LSL X6
    } else {
        out[n++] = 0xd500401f; // CFINV
        out[n++] = 0xd340fcc6 | (slots << 16); // LSR X6
    }
    return n;
}

// Aligned [rsp + disp8] loads and stores, including the part of the
// x86-64 red zone inside the fixture. No indexed or absolute addressing.
static unsigned local_access(const uint8_t *p, unsigned i, unsigned len, unsigned pc,
                             unsigned m, unsigned store_reg, int wide, uint32_t *out, unsigned *words) {
    if (m >= 128 || i == len || p[i++] != 0x24)
        return 0;
    int disp = 0;
    if (m >= 64) {
        if (i == len)
            return 0;
        disp = (int8_t)p[i++];
    }
    if (disp < -120 || disp > (wide ? 112 : 116) || disp % (wide ? 8 : 4))
        return 0;
    unsigned slots = disp < 0 ? (unsigned)(7-disp)/8 : (unsigned)disp/8+1;
    unsigned n = check_slots(out, *words, pc, slots, disp < 0);
    out[n++] = 0x8b0501ed; // ADD X13,X15,X5
    // Load operands into X12 for the ordinary scalar emitter.
    unsigned base = store_reg ? 0xb80001a0 | store_reg : 0xb84001ac; // STUR/LDUR
    out[n++] = base | (wide ? 0x40000000 : 0) | (((unsigned)disp & 511) << 12);
    *words = n;
    return i;
}

// X13 holds a guest address. Validate its offset and alignment before
// indexing RAM. The first set bit in X6 marks the nearest return PC.
// Permit the red zone only for direct frame-relative accesses.
static unsigned checked_slot(uint32_t *out, unsigned n, unsigned pc, int wide, int red_zone) {
    out[n++] = 0xd14019ad; // SUB X13,X13,#0x6000
    out[n++] = 0xd347fdae; // LSR X14,X13,#7
    out[n++] = 0xd10005ce; // SUB X14,X14,#1
    n = stack_guard(out, n, 0xb400006e, pc); // CBZ X14, offset in [128,255]
    out[n++] = wide ? 0xd34009ae : 0xd34005ae; // UBFX low 3 or 2 bits
    n = stack_guard(out, n, 0xb400006e, pc);
    out[n++] = 0xcb0501ae; // SUB X14,X13,X5
    if (!red_zone)
        n = stack_guard(out, n, 0xb6f8006e, pc); // TBZ X14,#63
    out[n++] = 0xdac000cc; // RBIT X12,X6
    out[n++] = 0xdac0118c; // CLZ X12,X12
    out[n++] = 0xcb0c0dce; // SUB X14,X14,X12,LSL #3
    return stack_guard(out, n, 0xb7f8006e, pc); // TBNZ X14,#63, below return PC
}

static unsigned frame_access(uint32_t *out, unsigned n, unsigned pc, int disp,
                             unsigned op, unsigned reg, int wide) {
    out[n++] = 0xf940140d; // LDR X13,[X0,#40] (private guest RBP)
    out[n++] = (disp < 0 ? 0xd10001ad : 0x910001ad) | ((unsigned)(disp < 0 ? -disp : disp) << 10);
    if (op == 0x8d) {
        out[n++] = 0xaa0d03e0 | reg; // LEA produces a guest address
        return n;
    }
    n = checked_slot(out, n, pc, wide, 1);
    unsigned access = op == 0x89 ? 0xb82d69e0 | reg : 0xb86d69ec;
    out[n++] = access | (wide ? 0x40000000 : 0);
    return n;
}

// Validate the restored RSP before discarding local data. checked_slot
// excludes both return PCs and addresses below the current stack pointer.
static unsigned restore_frame(uint32_t *out, unsigned n, unsigned pc) {
    out[n++] = 0xf940140d; // LDR X13,[X0,#40]
    n = checked_slot(out, n, pc, 1, 0);
    out[n++] = 0xcb0501ae; // SUB X14,X13,X5
    out[n++] = 0xd343fdce; // LSR X14,X14,#3
    out[n++] = 0x9ace24c6; // LSR X6,X6,X14
    out[n++] = 0xaa0d03e5; // MOV X5,X13
    return n;
}

// Decode one scalar instruction. Writes are confined to checked stack slots.
static unsigned function_scalar(const uint8_t *p, unsigned i, unsigned len,
                                unsigned pc, uint32_t *out, unsigned *words, int stack) {
    unsigned rex = (p[i] & 0xf0) == 0x40 ? p[i++] : 0;
    if (len - i < 2)
        return 0;
    unsigned op = p[i++];
    if (op == 0x0f) {
        if (len - i < 2)
            return 0;
        op = 0x100 | p[i++];
        // BSWAP encodes the register in the opcode and has no ModRM.
        // REV Wd also clears the high half. Neither form changes flags.
        if (op >= 0x1c8 && op <= 0x1cf) {
            unsigned reg = (op & 7) | ((rex & 1) << 3);
            if (!supported(reg))
                return 0;
            unsigned r = reg + 1;
            out[(*words)++] = ((rex & 8) ? 0xdac00c00 : 0x5ac00800) | (r << 5) | r;
            return i;
        }
    }
    unsigned m = p[i++], group = (m >> 3) & 7;
    unsigned reg = group | ((rex & 4) << 1), rm = (m & 7) | ((rex & 1) << 3);
    unsigned n = *words, lhs = rm+1, rhs = reg+1, dst = lhs;
    unsigned wide = (rex & 8) ? 0x80000000u : 0;
    if (stack && rex == 0x48 && ((op == 0x89 && m == 0xec) || (op == 0x8b && m == 0xe5))) {
        *words = restore_frame(out, n, pc);
        return i;
    }
    if (stack && rex == 0x48 && ((op == 0x89 && m == 0xe5) || (op == 0x8b && m == 0xec))) {
        out[n++] = 0x914018ac; // MOV RBP,RSP (guest address)
        out[n++] = 0xf900140c; // STR X12,[X0,#40]
        *words = n;
        return i;
    }
    // MOV r64,RSP exposes the guest address, never a pointer into State.
    if (stack && wide && op == 0x89 && m >= 192 && reg == 4 && supported(rm)) {
        out[n++] = 0x914018a0 | dst; // ADD Xdst,X5,#6,LSL #12
        *words = n;
        return i;
    }
    if (stack && rex == 0x48 && op == 0x83 && (m == 0xec || m == 0xc4)) {
        if (i == len || !p[i] || p[i] > 120 || p[i] % 8)
            return 0;
        *words = adjust_stack(out, n, pc, p[i], m == 0xec);
        return i+1;
    }
    // Immediate shifts and rotates are safe here only when the next
    // register instruction replaces every arithmetic flag. No branch,
    // fault or return can observe the temporary flags.
    if ((op == 0xc1 || op == 0xd1) && m >= 192 && supported(rm) && i < len) {
        unsigned bits = wide ? 64 : 32;
        unsigned amount = op == 0xd1 ? 1 : p[i++] & (bits - 1);
        unsigned next = i;
        if (next < len && (p[next] & 0xf0) == 0x40)
            next++;
        if (!amount || len - next < 2 || p[next+1] < 192)
            return 0;
        unsigned follow = p[next], ext = (p[next+1] >> 3) & 7;
        if (follow != 1 && follow != 0x31 && follow != 0x39 &&
            !(follow == 0x83 && (ext == 0 || ext == 4 || ext == 7)))
            return 0;
        if (group == 0 || group == 1) {
            // ROR is EXTR with both source operands equal.
            unsigned rotate = group ? amount : bits - amount;
            out[n++] = (wide ? 0x93c00000 : 0x13800000) | (dst << 16) |
                       (rotate << 10) | (dst << 5) | dst;
        } else if (group == 4 || group == 5) {
            unsigned immr = group == 4 ? bits - amount : amount;
            unsigned imms = group == 4 ? bits - amount - 1 : bits - 1;
            out[n++] = (wide ? 0xd3400000 : 0x53000000) | (immr << 16) |
                       (imms << 10) | (dst << 5) | dst;
        } else {
            return 0;
        }
        *words = n;
        return i;
    }
    int dec = op == 0xff;
    if ((!supported(reg) && op != 0x83) || (m >= 192 && !supported(rm)))
        return 0;
    if (m < 192) {
        Insn load = {.wide = 1, .needed = NZCV, .src = 12};
        int local = stack && rm == 4 && !(rex & 2) && i < len && p[i] == 0x24;
        int frame = stack && rm == 5 && (m >> 6) == 1;
        if (frame) {
            if (i == len || (!wide && (op == 0x8d || op == 0x1af)))
                return 0;
            n = frame_access(out, n, pc, (int8_t)p[i++], op, reg+1, wide != 0);
            if (op == 0x89 || op == 0x8d) {
                *words = n;
                return i;
            }
        } else if (local) {
            if (op == 0x89)
                return local_access(p, i, len, pc, m, reg+1, wide != 0, out, words);
            if (op == 0x8d || (op == 0x1af && !wide))
                return 0;
            i = local_access(p, i, len, pc, m, 0, wide != 0, out, &n);
        } else {
            if (!wide)
                return 0;
            i = address(&load, rex, m, p, i, len);
        }
        if (!i)
            return 0;
        if (stack && op == 0x89 && !local && m < 64 && (m & 7) != 4) {
            // A copied pointer may address any live data slot in this frame.
            out[n++] = 0xaa0003ed | (load.base << 16); // MOV X13,Xbase
            n = checked_slot(out, n, pc, 1, 0);
            out[n++] = 0xf82d69e0 | (reg+1);
            *words = n;
            return i;
        }
        lhs = dst = reg+1;
        rhs = 12;
        if (op == 0x8d) {
            int32_t disp = load.displacement;
            if (disp < -4095 || disp > 4095)
                return 0;
            out[n++] = 0x8b000000 | ((load.index ? load.index : 31) << 16) |
                       (load.scale << 10) | (load.base << 5) | dst;
            out[n++] = (disp < 0 ? 0xd1000000 : 0x91000000) |
                       ((unsigned)(disp < 0 ? -disp : disp) << 10) | (dst << 5) | dst;
            *words = n;
            return i;
        }
        if (op != 0x8b && op != 0x1af && op != 3 && op != 0x2b &&
            op != 0x33 && op != 0x23 && op != 0x0b)
            return 0;
        if (!local && !frame)
            n += memory(&load, pc, out+n, NULL);
        if (op == 0x1af) {
            // Only accept IMUL in a chain ending in a flag producer.
            // No branches can observe undefined flags after the multiply.
            if (len-i < 3 || p[i] != 0x48 ||
                !((p[i+1] == 0x0f && p[i+2] == 0xaf) ||
                  (p[i+1] == 0xff && p[i+2] == 0xce) ||
                  (p[i+1] == 0x83 && p[i+2] == 0xc6)))
                return 0;
            out[n++] = 0x9b4c7c0e | (dst << 5);
            out[n++] = 0x9b0c7c00 | (dst << 5) | dst;
            out[n++] = 0xeb80fddf | (dst << 16);
            out[n++] = 0x1a9f07ed;
            out[n++] = 0x6b0d03ff;
            *words = n;
            return i;
        }
        op -= 2;
    } else if (op == 0x83 || dec) {
        if (dec ? group != 1 : (i == len || (group != 0 && group != 4 && group != 7)))
            return 0;
        int imm = dec ? 1 : (int8_t)p[i++];
        out[n++] = (imm < 0 ? 0x9280000c : 0xd280000c) |
                   ((unsigned)(imm < 0 ? ~imm : imm) << 5);
        rhs = 12;
        op = dec ? 0x29 : group == 0 ? 1 : group == 4 ? 0x21 : 0x39;
    } else if (op == 0xf7 && group == 3) {
        rhs = lhs;
        lhs = 31;
        op = 0x29;
    } else if (op == 0x142 || op == 0x143 || op == 0x146) {
        unsigned cc = op == 0x142 ? 3 : op == 0x143 ? 2 : 9;
        if (!wide)
            return 0;
        out[n++] = 0x9a800000 | (rhs << 16) | (cc << 12) | (lhs << 5) | rhs;
        *words = n;
        return i;
    } else if (op != 0x89 && op != 0x31 && op != 0x39 && op != 1 && op != 0x21) {
        return 0;
    }
    unsigned args = wide | (rhs << 16) | (lhs << 5) | 11;
    if (op == 0x89) {
        out[n++] = wide | 0x2a0003e0 | (rhs << 16) | dst;
    } else {
        if (op == 0x31 || op == 0x21 || op == 9) {
            out[n++] = (op == 0x31 ? 0x4a000000 : op == 9 ? 0x2a000000 : 0x0a000000) | args;
            out[n++] = wide | 0x6a0b017f; // TST result
            out[n++] = 0xd500401f; // CFINV
            out[n++] = 0xd2800011; // AF undefined, clear like TCG
        } else {
            if (dec)
                out[n++] = 0xd53b420e;
            out[n++] = 0xca000011 | (rhs << 16) | (lhs << 5);
            out[n++] = (op == 1 ? 0x2b000000 : 0x6b000000) | args;
            out[n++] = 0xca0b0231;
            if (op == 1)
                out[n++] = 0xd500401f;
            if (dec)
                out[n++] = 0xba0e05c2; // RMIF X14,#28,#2 restores C
        }
        if (op != 0x39)
            out[n++] = 0xaa0b03e0 | dst;
    }
    *words = n;
    return i;
}

static unsigned stack_push(uint32_t *out, unsigned n, unsigned pc, unsigned reg, int call) {
    n = stack_guard(out, n, 0x36780066, pc); // TBZ X6,#15
    out[n++] = 0xd10020a5; // SUB X5,X5,#8
    out[n++] = 0xf82569e0 | reg; // STR Xreg,[X15,X5]
    out[n++] = 0x8b0600c6; // ADD X6,X6,X6
    if (call)
        out[n++] = 0x910004c6;
    return n;
}

static unsigned stack_pop(uint32_t *out, unsigned n, unsigned reg) {
    out[n++] = 0xf86569e0 | reg; // LDR Xreg,[X15,X5]
    out[n++] = 0x910020a5;
    out[n++] = 0xd341fcc6; // LSR X6,X6,#1
    return n;
}

static unsigned budget(uint32_t *out, unsigned n) {
    out[n++] = 0xd1000610; // SUB X16,X16,#1 without changing flags
    out[n++] = 0xb5000070; // CBNZ X16,+3
    out[n++] = 0x12800000; // unsupported, retry in QEMU
    out[n++] = 0xd65f03c0;
    return n;
}

// FF /2 and /4 use a 64-bit register or a checked memory operand. Read it
// before CALL pushes the continuation, including for [rsp] addressing.
static unsigned indirect_group(const uint8_t *p, unsigned i, unsigned end) {
    if (i < end && (p[i] & 0xf0) == 0x40)
        i++;
    if (end-i < 2 || p[i] != 0xff)
        return 0;
    unsigned group = (p[i+1] >> 3) & 7;
    return group == 2 || group == 4 ? group : 0;
}

static unsigned indirect_operand(const uint8_t *p, unsigned pc, unsigned end,
                                 uint32_t *out, unsigned *words) {
    unsigned i = pc, n = *words;
    unsigned rex = p[i] == 0xff ? 0 : p[i++];
    i++; // FF
    unsigned m = p[i++], rm = (m & 7) | ((rex & 1) << 3);
    if (m >= 192) {
        if (!supported(rm))
            return 0;
        out[n++] = 0xaa0003ec | ((rm+1) << 16); // MOV X12,Xreg
    } else if (rm == 4 && !(rex & 2) && i < end && p[i] == 0x24) {
        i = local_access(p, i, end, pc, m, 0, 1, out, &n);
    } else if (rm == 5 && (m >> 6) == 1 && i < end) {
        n = frame_access(out, n, pc, (int8_t)p[i++], 0x8b, 0, 1);
    } else {
        Insn load = {.wide = 1, .needed = NZCV, .src = 12};
        i = address(&load, rex, m, p, i, end);
        if (!i)
            return 0;
        n += memory(&load, pc, out+n, NULL);
    }
    *words = n;
    return i;
}

#define FIELD(member) ((offsetof(State, member) / 8) << 10)
static unsigned emit_function(const uint8_t *p, unsigned len, uint32_t *out, int stack, LinkLayout *link) {
    if (!len || len > MAX_FUNCTION)
        return 0;
    unsigned continuations[MAX_FUNCTION/2], calls = 0, indirect = 0, external = 0;
    unsigned offsets[MAX_FUNCTION+3] = {0};
    struct Fixup { unsigned site, target, conditional; } branches[MAX_FUNCTION];
    unsigned count = 0, n = 0, returns = 0, end = len;
    out[n++] = 0xa9400801;
    out[n++] = 0xa9411003;
    out[n++] = 0xa9432007;
    out[n++] = 0xa9442809;
    for (unsigned v = 0; v < 4; v++)
        out[n++] = 0x3dc02000 | (v << 10) | v;
    out[n++] = 0x9100000f | (offsetof(State, ram) << 10);
    out[n++] = 0xf940000e | FIELD(nzcv);
    out[n++] = 0xd51b420e;
    out[n++] = 0xf940000b | FIELD(result);
    out[n++] = 0xf9400011 | FIELD(auxiliary);
    out[n++] = 0xd2820010; // MOV X16,#4096
    if (stack) {
        out[n++] = 0xd2801f05; // X5 = 248, outer return at 0x60f8
        out[n++] = 0xd2800026; // X6 = 1
    }
    if (link)
        link->body = n;
    for (unsigned i = 0; i < end;) {
        // Reserve space for the largest expansion and the shared return.
        if (n > FUNCTION_WORDS - 40)
            return 0;
        unsigned pc = i, op = p[i];
        unsigned group = stack ? indirect_group(p, i, end) : 0;
        offsets[i] = n;
        unsigned nop = nop_length(p+i, len-i);
        if (op == 0x66 && len-i >= 2 && p[i+1] == 0x90)
            nop = 2;
        if (nop || op == 0x90) {
            i += nop ? nop : 1;
        } else if (stack && op == 0xc9) {
            n = restore_frame(out, n, pc);
            n = stack_pop(out, n, 12);
            out[n++] = 0xf900140c; // LEAVE restores RBP after resetting RSP
            i++;
        } else if (stack && (op == 0xe8 || group)) {
            unsigned target;
            if (group) {
                i = indirect_operand(p, pc, end, out, &n);
                if (!i || (group == 2 && i == end))
                    return 0;
                out[n++] = 0xf940000e | FIELD(code_pc);
                out[n++] = 0xcb0e018e; // SUB X14,X12,X14 (full guest offset)
                target = len+1; // shared indirect dispatcher
                indirect = 1;
            } else {
                if (end-i <= 5)
                    return 0;
                uint32_t disp = 0;
                for (unsigned k = 0; k < 4; k++)
                    disp |= (uint32_t)p[i+1+k] << (8*k);
                i += 5;
                target = i + disp;
                if (target >= end) {
                    if (!link)
                        return 0;
                    // Sign extend rel32 before adding the continuation offset.
                    out[n++] = 0x5280000e | ((disp & 0xffff) << 5);
                    out[n++] = 0x72a0000e | ((disp >> 16) << 5);
                    out[n++] = 0x93407dce; // SXTW X14,W14
                    out[n++] = 0x910001ce | (i << 10);
                    // The destination is outside this image. Skip the
                    // local instruction scan, even in a mixed caller.
                    target = len+2;
                    external = 1;
                }
            }
            n = budget(out, n);
            if (group != 4) {
                out[n++] = 0xf940000c | FIELD(code_pc);
                out[n++] = 0x9100018c | (i << 10);
                n = stack_push(out, n, pc, 12, 1);
                continuations[calls++] = i;
            }
            branches[count++] = (struct Fixup){n, target, 0};
            out[n++] = 0x14000000;
        } else if (stack && ((op & 0xf0) == 0x50 ||
                   (op == 0x41 && end-i >= 2 && (p[i+1] & 0xf0) == 0x50))) {
            unsigned extended = op == 0x41 ? 8 : 0;
            i += !!extended;
            unsigned instr = p[i++], reg = (instr & 7) + extended;
            if (!supported(reg) && reg != 5)
                return 0;
            unsigned host = reg == 5 ? 12 : reg+1;
            if (instr & 8) {
                // A data pop cannot consume a return address or the sentinel.
                n = stack_guard(out, n, 0x36000066, pc); // TBZ X6,#0
                n = stack_pop(out, n, host);
                if (reg == 5)
                    out[n++] = 0xf900140c; // POP RBP
            } else {
                if (reg == 5)
                    out[n++] = 0xf940140c; // PUSH RBP
                n = stack_push(out, n, pc, host, 0);
            }
        } else if (op == 0xc3) {
            if (stack)
                n = stack_guard(out, n, 0x37000066, pc); // TBNZ X6,#0
            returns++;
            branches[count++] = (struct Fixup){n, len, 0};
            out[n++] = 0x14000000;
            i++;
            if (end < len && end-i < 16) {
                unsigned pad = i;
                while (pad < end && !p[pad])
                    pad++;
                if (pad == end)
                    i = end;
            }
        } else if (op == 0xeb || (op >= 0x72 && op <= 0x77)) {
            if (len-i < 2)
                return 0;
            unsigned target = i+2 + (int8_t)p[i+1];
            if (target >= len)
                return 0;
            if (target <= i)
                n = budget(out, n);
            branches[count++] = (struct Fixup){n, target, op != 0xeb};
            if (op == 0xeb)
                out[n++] = 0x14000000;
            else
                n = condition(out, n, op);
            i += 2;
        } else {
            i = (op == 0x66 || op == 0xf3) ? function_vector(p,i,len,pc,out,&n,&end) :
                                             function_scalar(p,i,len,pc,out,&n,stack);
            if (!i)
                return 0;
        }
        if (i > end || (i == end && op != 0xc3 && op != 0xeb && group != 4))
            return 0;
    }
    if ((!returns && !link) || n + 2*calls + 32 + (indirect ? 2*end : 0) + 3 > FUNCTION_WORDS)
        return 0;
    if (indirect) {
        // Only decoded instruction starts have native labels. The register
        // selects a direct branch and can never supply a host code pointer.
        offsets[len+1] = n;
        for (unsigned j = 0; j < end; j++) {
            if (!offsets[j])
                continue;
            out[n++] = 0xd10001cd | (j << 10); // SUB X13,X14,#j
            unsigned delta = offsets[j] - n;
            out[n++] = 0xb400000d | ((delta & 0x7ffff) << 5); // CBZ X13
        }
        if (!link) {
            out[n++] = 0x12800000;
            out[n++] = 0xd65f03c0;
        }
    }
    if (link && (indirect || external)) {
        offsets[len+2] = n;
        out[n++] = 0xf940000c | FIELD(code_pc);
        out[n++] = 0x8b0e018c; // ADD X12,X12,X14 (absolute guest PC)
        link->call_exit = n;
        out[n++] = 0x14000000; // patched before publication
    }
    offsets[len] = n;
    for (unsigned j = 0; j < count; j++) {
        struct Fixup b = branches[j];
        if (!offsets[b.target])
            return 0; // jump into an instruction
        unsigned delta = offsets[b.target] - b.site;
        out[b.site] |= b.conditional ? (delta & 0x7ffff) << 5 : delta & 0x3ffffff;
    }
    if (link) {
        // The shared return path accepts only registered CALL continuations.
        link->calls = calls;
        for (unsigned j = 0; j < calls; j++) {
            unsigned next = continuations[j];
            if (!offsets[next])
                return 0;
            link->resume[j].offset = next;
            link->resume[j].word = offsets[next];
        }
        out[n++] = 0xd10004cd; // SUB X13,X6,#1
        unsigned done = n++;
        n = stack_pop(out, n, 12);
        link->return_exit = n;
        out[n++] = 0x14000000;
        out[done] = 0xb400000d | ((n-done) << 5);
    } else if (stack && calls) {
        // A sentinel alone exits to the caller. Inner returns may only use
        // decoded CALL continuations. Guest data never becomes a host pointer.
        out[n++] = 0xd10004cd; // SUB X13,X6,#1
        unsigned done = n++;
        n = stack_pop(out, n, 12);
        out[n++] = 0xf940000e | FIELD(code_pc);
        out[n++] = 0xcb0e018c; // SUB X12,X12,X14
        for (unsigned j = 0; j < calls; j++) {
            unsigned next = continuations[j];
            if (!offsets[next])
                return 0;
            out[n++] = 0xd100018d | (next << 10); // SUB X13,X12,#next
            unsigned delta = offsets[next] - n;
            out[n++] = 0xb400000d | ((delta & 0x7ffff) << 5); // CBZ X13
        }
        out[n++] = 0x12800000;
        out[n++] = 0xd65f03c0;
        out[done] = 0xb400000d | ((n-done) << 5);
    }
    out[n++] = 0xd53b420e;
    out[n++] = 0xf900000e | FIELD(nzcv);
    out[n++] = 0xf900000b | FIELD(result);
    out[n++] = 0xf9000011 | FIELD(auxiliary);
    out[n++] = 0xa9000801;
    out[n++] = 0xa9011003;
    out[n++] = 0xa9032007;
    out[n++] = 0xa9042809;
    for (unsigned v = 0; v < 4; v++)
        out[n++] = 0x3d802000 | (v << 10) | v;
    out[n++] = 0x52800000;
    out[n++] = 0xd65f03c0;
    return n;
}
#undef FIELD

unsigned translate_function(const uint8_t *p, unsigned len, uint32_t *out) {
    return emit_function(p, len, out, 0, NULL);
}

unsigned translate_stack(const uint8_t *p, unsigned len, uint32_t *out) {
    return emit_function(p, len, out, 1, NULL);
}

unsigned translate_linked(const uint8_t *p, unsigned len, uint32_t *out, LinkLayout *link) {
    *link = (LinkLayout){0};
    return emit_function(p, len, out, 1, link);
}
