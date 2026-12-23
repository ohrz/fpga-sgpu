#!/usr/bin/env python3
# -----------------------------------------------------------------------------
# File       : sgpu_list_gen.py
# Project    : Simple GPU (vhdl-sgpu)
# Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
# Company    : OHRZ
# Description: List compiler for the tests (doc/ARCHITECTURE.md section 18).
#              It makes a display list in the format of sw/libsgpu/sgpu_list.h
#              and writes it as binary (.bin, for the reference renderer and
#              the board) and as text (.hex, one 32-bit word for each line,
#              for the test bench memory).
#
#              Usage: sgpu_list_gen.py NAME WIDTH HEIGHT SEED OUT_BASE
#                NAME  s03     fixed cases: opaque, translucent, overlap,
#                              clip, partial words, same order, first and
#                              last line, empty rectangles
#                      rand:N  N random rectangles
#                      small:N N small opaque rectangles (walker limit)
#                      clear   each line starts with another object: the
#                              clear of the complete line (RECT or TRAP),
#                              nearly complete, translucent, masked, with a
#                              blend code, logic operation, stencil or
#                              scissor, late or none (G_FAST_CLEAR); clear2: other values
#                      clearab a clear for each line, then more opaque
#                              rectangles with one color than a line has
#                              time for: an aborted line has the same
#                              pixels as a complete line
#                      mask    all 16 TRAP byte masks over a fixed color
#                      logic   all 16 logic operations (G_LOGIC_OP)
#                      scissor horizontal scissor of the switch unit
#                              (G_SCISSOR, needs 64 x 24)
#                      stencil one-bit stencil tests and operations
#                              (G_STENCIL, needs 64 x 24)
#                      blend   all 72 GL factor pairs, masks, logic,
#                              invalid codes, Gouraud (G_BLEND_FULL,
#                              needs 64 x 24)
#                      stencil8, stencil8f, stencil_n
#                              n-bit stencil (G_STENCIL_BITS 8):
#                              counts, saturation, masks; the 8
#                              functions; the stencil list through
#                              the table; also OUT_BASE_stab.bin/.hex
#                      glyph4  glyph with a 4-bit texture (G_TEX_A4)
#                      pattern procedural patterns (G_PATTERN, needs
#                              64 x 24): each type, periods 1 .. 16,
#                              odd starts, negative x, slanted edges,
#                              rotation, scissor, Z, stencil, blend,
#                              mode 0 (texture or covered)
#                      glyph   one-bit texture (G_TEXTURE, 256 x 64):
#                              scale, rotation, wrap, clip, with Z,
#                              stencil, blend code, mask and logic
#                              (needs those options too);
#                              also writes OUT_BASE_tex.bin and .hex
# -----------------------------------------------------------------------------

import random
import struct
import sys

OP_END, OP_RECT, OP_TRAP = 0x00, 0x01, 0x02


def rect(x0, y0, x1, y1, order, argb):
    return (OP_RECT, x0, y0, x1, y1, order, argb)


def pm(a, r, g, b):
    """Premultiplied ARGB from straight color and alpha."""
    return a << 24 | (r * a // 255) << 16 | (g * a // 255) << 8 | (b * a // 255)


def case_s03(w, h, rnd):
    sx, sy = w / 64.0, h / 24.0
    S = lambda v: int(v * sx)
    T = lambda v: int(v * sy)
    return [
        rect(S(4), T(2), S(40), T(20), 0, 0xFFFF0000),          # opaque red
        rect(S(10) + 2, T(5), S(30) + 1, T(15), 1, 0x80204080),  # alpha 128 over red
        rect(S(25) + 3, T(10), S(63), T(23) + 1, 2, 0x40400010),  # alpha 64, partial words
        rect(S(50) + 1, 0, 8191, T(3), 3, 0xFF00FF00),          # clipped at the width, line 0
        rect(S(1), h - 1, S(8), h, 4, 0xC0C0C0C0),              # last line only
        rect(S(20), T(8), S(20), T(12), 5, 0xFFFFFFFF),         # empty (x0 = x1)
        rect(S(20), T(8), S(24), T(8), 5, 0xFFFFFFFF),          # empty (y0 = y1)
        rect(S(12), T(6), S(14) + 3, T(18), 1, 0xFF0000FF),     # same order as entry 1, later
        rect(3, T(4), 6, T(4) + 2, 7, 0x80800000),              # 3 pixels, one word boundary
        rect(S(30), T(1), S(60), T(22), 0, pm(96, 0, 255, 255)),  # order 0, after the red one
    ]


def case_rand(w, h, rnd, n):
    out = []
    for i in range(n):
        x0 = rnd.randrange(0, w)
        y0 = rnd.randrange(0, h)
        x1 = min(8191, x0 + rnd.randrange(1, w // 2 + 2))
        y1 = min(8191, y0 + rnd.randrange(1, h // 2 + 2))
        a = rnd.choice([255, 255, 128, 64, 200, rnd.randrange(1, 256)])
        out.append(rect(x0, y0, x1, y1, rnd.randrange(0, 64), pm(a, rnd.randrange(256),
                                                              rnd.randrange(256), rnd.randrange(256))))
    return out


def case_small(w, h, rnd, n):
    """n small opaque rectangles (2 to 8 pixels): the line walker is the limit, not the fill."""
    out = []
    for i in range(n):
        x0, y0 = rnd.randrange(0, w - 8), rnd.randrange(0, h - 8)
        out.append(rect(x0, y0, x0 + rnd.randrange(2, 9), y0 + rnd.randrange(2, 9), i % 64,
                        0xFF000000 | rnd.randrange(1 << 24)))
    return out


def words(entries):
    # sort by y0, then order; Python's sort is stable (list position for ties)
    entries = sorted(entries, key=lambda e: (e[2], e[5]))
    ws = []
    for op, x0, y0, x1, y1, order, argb in entries:
        ws += [op << 24 | (y0 & 0x1FFF), (order & 0xFFFF) << 16 | (y1 & 0x1FFF),
               (x1 & 0x1FFF) << 16 | (x0 & 0x1FFF), argb & 0xFFFFFFFF]
    ws += [OP_END << 24, 0, 0, 0]
    return ws


def clear_words(w, h, rnd):
    """Lines whose first object is, or is nearly, an opaque clear of the complete line."""
    ents = []

    def add(y, x0, x1, argb, cont=None, keep=0, scissor=None):
        order = len(ents) + 1
        if cont is None:
            ents.append((y, order, words([rect(x0, y, x1, y + 1, order, argb)])[:4]))
        else:
            us = trap(y, y + 1, order, argb, x0, x1, cont=cont, keep=keep, flags=F_S if scissor else 0)
            if scissor:
                us.append(switch(scissor=scissor))
            ents.append((y, order, [v for u in us for v in u]))

    def opaque():
        return 0xFF000000 | rnd.getrandbits(24)

    for y in range(h):
        kind = y if y < 16 else rnd.randrange(16)
        a = rnd.randrange(1, 255)
        if kind in (0, 1, 2):           # a clear; 1: two clears; 2: nothing after it
            add(y, 0, w, opaque())
            if kind == 1:
                add(y, 0, w, opaque())
        elif kind == 3:
            add(y, 0, w - 1 - rnd.randrange(8), opaque())
        elif kind == 4:
            add(y, 1 + rnd.randrange(8), w, opaque())
        elif kind == 5:
            add(y, 0, w, pm(a, 255, 99, 200))
        elif kind == 6:                 # not the first object
            add(y, 5, 9, opaque())
            add(y, 0, w, opaque())
        elif kind == 7:                 # a TRAP is a clear too
            add(y, 0, w, opaque(), cont=0)
        elif kind == 8:                 # protected bytes: no clear
            add(y, 0, w, opaque(), cont=0, keep=1 + rnd.randrange(15))
        elif kind == 9:                 # blend code (ONE, ZERO): no clear in the fill unit
            add(y, 0, w, opaque(), cont=(1 + 8 * 1 + 0) << 5)
        elif kind == 10:                # over the edges of the line
            add(y, 0, w + 40, opaque())
        elif kind == 11:                # logic operation
            add(y, 0, w, opaque(), cont=16 | rnd.randrange(16))
        elif kind == 12:                # stencil: the test passes nowhere (stencil 0) or everywhere
            add(y, 0, w, opaque(), cont=stencil(rnd.choice((2, 3))))
        elif kind == 13:                # the scissor makes the span short, or not
            add(y, 0, w, opaque(), cont=0, scissor=rnd.choice(((0, w - 3), (2, w))))
        elif kind == 14:
            add(y, 0, w, opaque(), cont=0, scissor=(0, w))
        if kind == 2:
            continue
        for _ in range(rnd.randrange(1, 5)):
            x0 = rnd.randrange(w - 1)
            x1 = min(w, x0 + 1 + rnd.randrange(24))
            add(y, x0, x1, opaque() if rnd.randrange(3) == 0 else pm(rnd.randrange(0, 255), rnd.randrange(256), 40, 250))
    return [v for _, _, e in ents for v in e] + [OP_END << 24, 0, 0, 0]


def clearab_words(w, h, rnd):
    ws = []
    for y in range(h):
        ents = [rect(0, y, w, y + 1, 1, 0xFF000000 | rnd.getrandbits(24))]
        if y == 0:
            ents += [rect(3, 0, w - 5, h, 2 + k, 0xFF20C060) for k in range(100)]
        ws += words(ents)[:-4]
    return ws + [OP_END << 24, 0, 0, 0]


def mask_words(w, h):
    """Four channels, partial words and persistent edges on successive lines."""
    if h < 16 or w < 8:
        sys.exit("mask needs at least 8 x 16")
    layers = [words([rect(0, 0, w, h, 0, 0x80312111)])[:-4]]
    for keep in range(16):
        y0, y1 = keep * h // 16, (keep + 1) * h // 16
        layers.append([0x02000000 | ((keep & 7) << 13) | y0, 0x10000 | ((keep & 8) << 10) | y1,
                       0xFF204060, 1 << 16, 0xFF000000, 0, (w - 2) << 16, 0])
    # Z on: ALWAYS writes 300, then all comparison codes at 400 without
    # Z write. The reserved code 7 must fail like LESS. Keep red and alpha.
    for fn in range(8):
        y = fn * h // 8
        for order, code, depth, write in [(2, 6, 300, True), (3, fn, 400, False)]:
            flags = (code << 21) | (1 << 17) | (int(write) << 19)
            layers.append([0x02008000 | flags | y, (order << 16) | 0x2000 | (y + 1),
                           0xFF336699 if write else 0xFF55AA22, 2 << 16, 0xFF000000, 0, (w // 2) << 16, 0,
                           0xFF000000, depth << 16, 0, 0])
    # A Gouraud span crosses several words. Red and blue vary with X,
    # while the old green must survive even with an opaque source.
    layers.append([0x02044000, 0x40000 | h, 0xFF000000, (w // 2) << 16,
                   0xFF000000, 0, (w - 1) << 16, 0,
                   0xFF000000, 0, 1 << 16, 0,
                   0xFF000000, 0xFF0000, 0, 0,
                   0xFF000000, 0xFF0000, 0xFFFF0000, 0])
    # Sort the generated layers by start line, keeping order within ties.
    layers.sort(key=lambda layer: layer[0] & 0x1FFF)
    return [word for layer in layers for word in layer] + [0, 0, 0, 0]


def logic_words(w, h):
    """All 16 truth tables; each pixel contains all four source/destination bit pairs."""
    if w < 1 or h < 16:
        sys.exit("logic needs at least 1 x 16")
    entries = [(0, 0, [OP_RECT << 24, h, (w << 16), 0xCCCCCCCC])]
    for op in range(16):
        y0, y1 = op * h // 16, (op + 1) * h // 16
        # 0xAA and 0xCC exercise SD = 00, 01, 10 and 11 in each pixel.
        trap = [0x02000000 | y0, (1 << 16) | y1, 0xAAAAAAAA, 0,
                0xFF000000 | 0x10 | op, 0, w << 16, 0]
        entries.append((y0, 1, trap))
    entries.sort(key=lambda e: (e[0], e[1]))
    return [word for _, _, units in entries for word in units] + [0, 0, 0, 0]


CONT = 0xFF000000
F_S, F_Z, F_G, F_ZW = 1 << 16, 1 << 17, 1 << 18, 1 << 19
ZF_LESS, ZF_ALWAYS = 1, 6


def trap(y0, y1, order, argb, xl, xr, dxl=0, dxr=0, flags=0, cont=0, keep=0):
    """TRAP units 0 and 1; x in pixels (16.16 edge = pixel x0), keep = protected ARGB bytes."""
    return [[OP_TRAP << 24 | flags | ((keep & 7) << 13) | y0,
             (order << 16) | ((keep & 8) << 10) | y1, argb & 0xFFFFFFFF, (xl << 16) & 0xFFFFFFFF],
            [CONT | cont, dxl & 0xFFFFFFFF, (xr << 16) & 0xFFFFFFFF, dxr & 0xFFFFFFFF]]


def switch(ym=0x1FFF, side=0, x3=0, dx3=0, scissor=None, raw=0):
    """Switch unit; ym 0x1FFF is inert. scissor (x0, x1) sets the enable bit 22."""
    w3 = raw if scissor is None else (1 << 22) | ((scissor[1] & 0x7FF) << 11) | (scissor[0] & 0x7FF)
    return [CONT | (side << 16) | ym, (x3 << 16) & 0xFFFFFFFF, dx3 & 0xFFFFFFFF, w3]


def plane(c0, cx=0, cy=0):
    return [CONT, c0 & 0xFFFFFFFF, cx & 0xFFFFFFFF, cy & 0xFFFFFFFF]


# n-bit stencil (G_STENCIL_BITS > 1): None, or the state table of the list being built (pairs of words)
STAB = None
SOP_KEEP, SOP_ZERO, SOP_REPLACE, SOP_INCR, SOP_DECR, SOP_INVERT = range(6)
SF_NEVER, SF_LESS, SF_EQUAL, SF_LEQUAL, SF_GREATER, SF_NOTEQUAL, SF_GEQUAL, SF_ALWAYS = range(8)


def stencil_n(func, ref=0, vmask=0xFF, wmask=0xFF, sfail=0, zfail=0, zpass=0, depth_never=False):
    """n-bit stencil: enable and the index of the state in STAB."""
    v = (ref & 255) | (vmask & 255) << 8 | (wmask & 255) << 16 | func << 24 | sfail << 27 | zfail << 30 | zpass << 33
    st = [v & 0xFFFFFFFF, v >> 32]
    if st not in STAB:
        if len(STAB) == 16:
            sys.exit("more than 16 stencil states")
        STAB.append(st)
    return (1 << 9 | STAB.index(st)) << 14 | int(depth_never) << 13


def stencil(test, fail=0, zfail=0, zpass=0, ref=0, depth_never=False):
    """Continuation bits 23:13: enable, ref, test (bit 6 old 0, bit 7 old 1 passes), ops (0 KEEP, 1 ZERO,
    2 REPLACE, 3 INVERT) for stencil fail, depth fail and pass, depth-NEVER. With STAB the same one-bit
    behavior as an n-bit state (value and write mask 1)."""
    if STAB is not None:
        func = [SF_NEVER, SF_EQUAL if ref == 0 else SF_NOTEQUAL, SF_NOTEQUAL if ref == 0 else SF_EQUAL,
                SF_ALWAYS][test]
        op = [SOP_KEEP, SOP_ZERO, SOP_REPLACE, SOP_INVERT]
        return stencil_n(func, ref, 1, 1, op[fail], op[zfail], op[zpass], depth_never)
    control = 1 << 9 | ref << 8 | test << 6 | fail << 4 | zfail << 2 | zpass
    return control << 14 | int(depth_never) << 13


def layered(entries):
    """entries: (y0, order, units); sort by start line, then order."""
    entries.sort(key=lambda e: (e[0], e[1]))
    return [word for _, _, units in entries for unit in units for word in unit] + [0, 0, 0, 0]


def scissor_words(w, h):
    """Bands of 3 lines: bounds at and inside words, clamp, empty, switch, slopes, Z and Gouraud."""
    if (w, h) != (64, 24):
        sys.exit("scissor needs 64 x 24")
    E = [(0, 0, [[OP_RECT << 24, h, w << 16, 0xFF101010]])]
    def add(y0, order, units, flags=0):
        units[0][0] |= flags
        E.append((y0, order, units))
    add(0, 1, trap(0, 3, 1, 0xFFFF0000, 0, w) + [switch(scissor=(5, 37))], F_S)
    add(3, 1, trap(3, 6, 1, 0xFF00FF00, 0, w) + [switch(scissor=(0, 8))], F_S)
    add(3, 2, trap(3, 6, 2, 0xFF0000FF, 0, w) + [switch(scissor=(8, 16))], F_S)
    add(3, 3, trap(3, 6, 3, 0x80808000, 0, w) + [switch(scissor=(23, 25))], F_S)
    add(6, 1, trap(6, 9, 1, 0xFFFFFF00, -10, 20) + [switch(scissor=(0, 2000))], F_S)
    add(6, 2, trap(6, 9, 2, 0xFF00FFFF, 30, 70) + [switch(scissor=(63, 2047))], F_S)
    add(9, 1, trap(9, 12, 1, 0xFFFF00FF, 0, w) + [switch(scissor=(20, 20))], F_S)
    add(9, 2, trap(9, 12, 2, 0xFFFF00FF, 0, w) + [switch(scissor=(30, 10))], F_S)
    add(9, 3, trap(9, 12, 3, 0xFFFFFFFF, 0, w) + [switch(scissor=(70, 90))], F_S)
    add(12, 1, trap(12, 15, 1, 0xFF80FF80, 0, 50) +
        [switch(ym=13, side=1, x3=60, dx3=-(6 << 16), scissor=(3, 58))], F_S)
    add(15, 1, trap(15, 18, 1, 0xFF8080FF, 2, 60, dxl=5 << 16, dxr=-(4 << 16)) +
        [switch(scissor=(5, 58))], F_S)
    add(18, 1, trap(18, 21, 1, 0xFFC0C0C0, 4, 60) + [switch(raw=(17 << 11) | 11)], F_S)
    add(21, 1, trap(21, 24, 1, 0xFF406080, 0, w, flags=F_Z | F_ZW | ZF_ALWAYS << 21) +
        [switch(scissor=(6, 40)), plane(300 << 16)], F_S)
    add(21, 2, trap(21, 24, 2, 0xFF000000, 0, w) +
        [switch(scissor=(30, 58)), plane(32 << 16, 3 << 16), plane(200 << 16, -(2 << 16)),
         plane(64 << 16, 0, 20 << 16)], F_S | F_G)
    return layered(E)


def stencil_words(w, h):
    """Portal, parity, zero/clear, fail and depth-fail operations, same-word hazards and line isolation."""
    if (w, h) != (64, 24):
        sys.exit("stencil needs 64 x 24")
    E = [(0, 0, [[OP_RECT << 24, h, w << 16, 0xFF101010]])]
    ALWAYS, EQ1, EQ0 = 3, 2, 1
    def add(y0, y1, order, argb, x0, x1, cont, keep=0, flags=0, extra=()):
        units = trap(y0, y1, order, argb, x0, x1, flags=flags, cont=cont, keep=keep) + list(extra)
        E.append((y0, order, units))
    # 0..2 portal: mark without color, draw inside and outside
    add(0, 3, 1, 0, 8, 40, stencil(ALWAYS, zpass=2, ref=1), keep=15)
    add(0, 3, 2, 0xFFFF0000, 0, w, stencil(EQ1))
    add(0, 3, 3, 0xFF0000FF, 0, w, stencil(EQ0))
    # 3..5 parity: two overlapping inverts
    add(3, 6, 1, 0, 0, 32, stencil(ALWAYS, zpass=3), keep=15)
    add(3, 6, 2, 0, 16, 48, stencil(ALWAYS, zpass=3), keep=15)
    add(3, 6, 3, 0xFF00FF00, 0, w, stencil(EQ1))
    # 6..8 ZERO and an ordered clear to 0 (REPLACE with ref 0)
    add(6, 9, 1, 0, 0, w, stencil(ALWAYS, zpass=2, ref=1), keep=15)
    add(6, 9, 2, 0, 20, 30, stencil(ALWAYS, zpass=1), keep=15)
    add(6, 9, 3, 0, 40, 50, stencil(ALWAYS, zpass=2, ref=0), keep=15)
    add(6, 9, 4, 0xFFFFFF00, 0, w, stencil(EQ1))
    # 9..11 stencil-fail operation INVERT, pass KEEP
    add(9, 12, 1, 0, 0, 32, stencil(ALWAYS, zpass=2, ref=1), keep=15)
    add(9, 12, 2, 0xFFFF00FF, 16, 48, stencil(EQ0, fail=3))
    add(9, 12, 3, 0xFF00FFFF, 0, w, stencil(EQ1))
    # 12..14 depth-fail REPLACE with Z, and with depth-NEVER (no Z)
    z = F_Z | F_ZW | ZF_ALWAYS << 21
    add(12, 15, 1, 0xFF202020, 0, w, 0, flags=z, extra=[plane(300 << 16)])
    add(12, 15, 2, 0xFFFFFFFF, 10, 30, stencil(ALWAYS, zfail=2, ref=1),
        flags=F_Z | ZF_LESS << 21, extra=[plane(400 << 16)])
    add(12, 15, 3, 0xFFFFFFFF, 40, 50, stencil(ALWAYS, zfail=3, depth_never=True))
    add(12, 15, 4, 0xFF80FF00, 0, w, stencil(EQ1))
    # 15..17 depth pass with Z: pass REPLACE, Z write; later LESS sees the new Z
    add(15, 18, 1, 0xFF0080FF, 4, 28, stencil(ALWAYS, zpass=2, ref=1),
        flags=F_Z | F_ZW | ZF_ALWAYS << 21, extra=[plane(100 << 16)])
    add(15, 18, 2, 0xFFFF8000, 0, w, stencil(EQ0), flags=F_Z | ZF_LESS << 21, extra=[plane(50 << 16)])
    # 18..20 same-word hazards: back-to-back inverts of 1..2 pixels
    for k, (a, b) in enumerate([(1, 3), (2, 5), (3, 4), (6, 9), (8, 9), (9, 17)]):
        add(18, 21, 1 + k, 0, a, b, stencil(ALWAYS, zpass=3), keep=15)
    add(18, 21, 7, 0xFFFFFFFF, 0, w, stencil(EQ1))
    # 18..20, x >= 20: pipelined stencil spans and direct opaque spans in the same words, both orders
    add(18, 21, 8, 0xFFFF0000, 20, 36, stencil(EQ0, zpass=2, ref=1))
    add(18, 21, 9, 0xFF00FF00, 30, 44, 0)
    add(18, 21, 10, 0xFF0000FF, 40, 57, stencil(EQ0))
    add(18, 21, 11, 0xFFFFFF00, 50, 61, 0)
    add(18, 21, 12, 0xFF00FFFF, 33, 39, stencil(EQ1, zpass=3))
    add(18, 21, 13, 0xFFFF00FF, 34, 37, stencil(EQ0))
    # 21..23 line isolation: line 21 only marks; lines 21..23 probe
    add(21, 22, 1, 0, 0, 48, stencil(ALWAYS, zpass=2, ref=1), keep=15)
    add(21, 24, 2, 0xFFFF4040, 0, w, stencil(EQ1))
    add(22, 24, 3, 0, 0, w, stencil(ALWAYS, zpass=3), keep=15)
    add(22, 24, 4, 0xFF40FF40, 0, 32, stencil(EQ1))
    return layered(E)


def stencil8_words(w, h):
    """n-bit stencil: counting with INCR, saturation, masks, depth-fail INCR (16 states)."""
    if (w, h) != (64, 24):
        sys.exit("stencil8 needs 64 x 24")
    E = [(0, 0, [[OP_RECT << 24, h, w << 16, 0xFF101010]])]
    o = [1]
    def add(y0, y1, argb, x0, x1, cont, keep=0, flags=0, extra=()):
        E.append((y0, o[0], trap(y0, y1, o[0], argb, x0, x1, flags=flags, cont=cont, keep=keep) + list(extra)))
        o[0] += 1
    cols = [0xFF202020, 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFF00, 0xFF00FFFF]
    # 0..3: four INCR layers, then the count as a color
    for a, b in [(0, 40), (8, 48), (16, 56), (28, 36)]:
        add(0, 4, 0, a, b, stencil_n(SF_ALWAYS, zpass=SOP_INCR), keep=15)
    for k in range(5):
        add(0, 4, cols[k], 0, w, stencil_n(SF_EQUAL, ref=k))
    # 4..7: INCR saturates at 255 (x < 32), DECR at 0 (x >= 32)
    add(4, 8, 0, 0, 32, stencil_n(SF_ALWAYS, ref=254, zpass=SOP_REPLACE), keep=15)
    add(4, 8, 0, 32, 64, stencil_n(SF_ALWAYS, ref=1, zpass=SOP_REPLACE), keep=15)
    for k in range(3):
        add(4, 8, 0, 0, 32 - 8 * k, stencil_n(SF_ALWAYS, zpass=SOP_INCR), keep=15)
        add(4, 8, 0, 32, 64 - 8 * k, stencil_n(SF_ALWAYS, zpass=SOP_DECR), keep=15)
    add(4, 8, 0xFFFF00FF, 0, w, stencil_n(SF_EQUAL, ref=255))
    add(4, 8, cols[3], 0, w, stencil_n(SF_EQUAL, ref=0))
    # 8..11: write mask 0x0F (0xAB -> 0x0B), value masks
    add(8, 12, 0, 0, 48, stencil_n(SF_ALWAYS, ref=0xAB, wmask=0x0F, zpass=SOP_REPLACE), keep=15)
    add(8, 12, cols[1], 0, 16, stencil_n(SF_EQUAL, ref=0x0B))
    add(8, 12, cols[2], 16, 32, stencil_n(SF_EQUAL, ref=0x00, vmask=0xF0))
    add(8, 12, cols[4], 32, 64, stencil_n(SF_EQUAL, ref=0x1B, vmask=0x0F))
    # 12..23: depth-fail INCR (Z 400 behind 300), pass INCR (Z 200); then EQUAL 1
    z = F_Z | F_ZW | ZF_ALWAYS << 21
    add(12, 24, 0xFF202020, 0, w, 0, flags=z, extra=[plane(300 << 16)])
    add(12, 24, 0xFFFFFFFF, 0, 32, stencil_n(SF_ALWAYS, zfail=SOP_INCR, zpass=SOP_ZERO),
        flags=F_Z | ZF_LESS << 21, extra=[plane(400 << 16)])
    add(12, 24, 0xFF808080, 32, 64, stencil_n(SF_ALWAYS, zfail=SOP_ZERO, zpass=SOP_INCR),
        flags=F_Z | ZF_LESS << 21, extra=[plane(200 << 16)])
    add(12, 24, cols[4], 8, 56, stencil_n(SF_EQUAL, ref=1))
    return layered(E)


def stencil8f_words(w, h):
    """n-bit stencil: the 8 functions with ref 4 against 3, 4 and 5; INVERT with a write mask, stencil-fail INCR."""
    if (w, h) != (64, 24):
        sys.exit("stencil8f needs 64 x 24")
    E = [(0, 0, [[OP_RECT << 24, h, w << 16, 0xFF101010]])]
    o = [1]
    def add(y0, y1, argb, x0, x1, cont, keep=0):
        E.append((y0, o[0], trap(y0, y1, o[0], argb, x0, x1, cont=cont, keep=keep)))
        o[0] += 1
    for band, val in ((0, 3), (6, 4), (12, 5)):
        add(band, band + 6, 0, 0, w, stencil_n(SF_ALWAYS, ref=val, zpass=SOP_REPLACE), keep=15)
        for f in range(8):
            add(band, band + 6, 0xFF000000 | (0x20 * (f + 1)) << 16 | (0xFF - 0x18 * f) << 8 | val * 40,
                8 * f, 8 * f + 8, stencil_n(f, ref=4))
    # 18..23: INVERT with write mask 0x0F (x < 40: 0x0F), LESS 8 passes there; GEQUAL 8 fails there and
    # increments (0x10); EQUAL 0x10 then colors x < 40 again
    add(18, 24, 0, 0, 40, stencil_n(SF_ALWAYS, wmask=0x0F, zpass=SOP_INVERT), keep=15)
    add(18, 24, 0xFF00FFFF, 0, 64, stencil_n(SF_LESS, ref=8))
    add(18, 24, 0xFFFF0000, 0, 64, stencil_n(SF_GEQUAL, ref=8, sfail=SOP_INCR))
    add(18, 24, 0xFF00FF00, 20, 60, stencil_n(SF_EQUAL, ref=0x10))
    return layered(E)


def blend_words(w, h):
    """Four 16-pixel segments per line; eight 2-pixel destination colors per segment."""
    if (w, h) != (64, 24):
        sys.exit("blend needs 64 x 24")
    dsts = [0x00000000, 0xFF102030, 0x80FF8040, 0x7F7F7F7F, 0xFFFFFFFF, 0x01FE0180, 0xC0A05000, 0xFE00FF01]
    srcs = [0x80C04020, 0xFF3366CC, 0x00FFFFFF, 0x01808080, 0x7FFF0000, 0xFE10F0A0, 0xC0204060, 0x40FFFF00]
    E = []
    for k in range(w // 2):
        E.append((0, 0, [[OP_RECT << 24, h, ((2 * k + 2) << 16) | 2 * k, dsts[k % 8]]]))
    slots = [(code, 0, 0) for code in range(1, 73)]
    # byte masks with explicit factors, logic over a code (logic wins), invalid and zero codes
    for i, keep in enumerate([1, 2, 4, 8, 3, 5, 6, 9, 10, 12, 7, 14]):
        slots.append((1 + (i * 29) % 72, keep, 0))
    for op in (3, 6, 7, 10):
        slots.append((1 + op * 5, 0, 0x10 | op))
    slots += [(73, 0, 0), (100, 0, 0), (127, 0, 0), (0, 0, 0)]
    order = 1
    for n, (code, keep, logic) in enumerate(slots):
        y, seg = n // 4, n % 4
        x0 = 16 * seg
        flags, extra = 0, []
        if y % 2 == 1:
            # Gouraud: R, G, B vary with x; alpha stays flat
            flags = F_G
            extra = [plane((x0 * 3) << 16, 9 << 16), plane(200 << 16, -(5 << 16)), plane(17 << 16, 7 << 16)]
        units = trap(y, y + 1, order, srcs[n % 8], x0, x0 + 16, flags=flags,
                     cont=(code << 5) | logic, keep=keep) + extra
        E.append((y, order, units))
        order += 1
    return layered(E)


OP_TRI = 0x03


def tri(v, order, argb, flags=0, cont=0, scissor=None, keep=0, z=None, rgb=None):
    """TRI entry with raster fields (SGPU_CAPS3_RASTER): v three (x, y) in pixels (28.4 in the entry), cont the
    bits 23:0 of unit 1 word 0 of the TRAP, scissor (x0, x1), keep the protected bytes; z three Z values, rgb
    three 0xRRGGBB vertex colors. y0 is the first line of the setup."""
    q = [(int(round(x * 16)), int(round(y * 16))) for x, y in v]
    y0 = max(0, (min(y for _, y in q) + 7) >> 4)
    w3 = (keep & 15) << 23
    if scissor is not None:
        w3 |= (1 << 22) | ((scissor[1] & 0x7FF) << 11) | (scissor[0] & 0x7FF)
    if z is not None:
        flags |= F_Z
    if rgb is not None:
        flags |= F_G
    m = 0xFFFFFFFF
    units = [[OP_TRI << 24 | flags | y0, order << 16, argb & m, w3],
             [CONT | cont, q[0][0] & m, q[0][1] & m, q[1][0] & m],
             [CONT, q[1][1] & m, q[2][0] & m, q[2][1] & m]]
    if z is not None:
        units.append([CONT] + [x & m for x in z])
    if rgb is not None:
        for sh in (16, 8, 0):
            units.append([CONT] + [(c >> sh) & 0xFF for c in rgb])
    return y0, units


def rastri_words(w, h):
    """TRI entries with raster fields through the hardware setup: scissor on merged and flat triangles (the
    setup adds the switch unit), factor codes, protected bytes, logic, one-bit stencil, Z and Gouraud, and the
    texture bit (not a raster field: the setup drops it)."""
    if (w, h) != (64, 24):
        sys.exit("rastri needs 64 x 24")
    E = [(0, 0, [[OP_RECT << 24, h, w << 16, 0xFF204060]])]
    order = [1]
    def add(v, argb, **kw):
        y0, units = tri(v, order[0], argb, **kw)
        E.append((y0, order[0], units))
        order[0] += 1
    ALWAYS, EQ1 = 3, 2
    z = F_ZW | ZF_ALWAYS << 21
    # 0..7: merged triangles (middle vertex) with scissor, Gouraud, Z
    add([(2, 0.5), (60, 4.2), (8, 7.6)], 0xFFFF0000, scissor=(10, 50))
    add([(40, 0.3), (63, 7.5), (20, 5.1)], 0xFF00FF00, scissor=(30, 55), rgb=[0xFF0000, 0x00FF00, 0x0000FF])
    add([(0, 1.0), (30, 2.0), (12, 7.9)], 0xFF0000FF, scissor=(5, 2047), flags=z, z=[100 << 16, 200 << 16, 300 << 16])
    # 8..15: flat top and flat bottom (no switch of the TRI), scissor and the texture bit
    add([(0, 8), (64, 8), (32, 15.9)], 0xFFFFFF00, scissor=(12, 40))
    add([(32, 8.2), (0, 15.5), (64, 15.5)], 0x80808080, scissor=(20, 20), cont=1 << 12)
    add([(4, 9), (30, 9), (17, 14)], 0xFF00FFFF, cont=1 << 12)
    # 16..23: factor codes with protected bytes, logic over a code, stencil mark and test
    add([(0, 16), (20, 16), (10, 19.9)], 0x80C04020, cont=22 << 5)
    add([(18, 16), (40, 16), (29, 19.9)], 0xC0204060, cont=10 << 5, keep=5)
    add([(36, 16), (64, 16), (50, 19.9)], 0x7FFF0000, cont=(50 << 5) | 0x10 | 6, scissor=(40, 60))
    add([(0, 20), (64, 20), (32, 23.9)], 0, cont=stencil(ALWAYS, zpass=2, ref=1), keep=15)
    add([(0, 20), (64, 23.9), (0, 23.9)], 0xFFFF00FF, cont=stencil(EQ1), rgb=[0x102030, 0xF0E0D0, 0x808080])
    add([(64, 20), (64, 23.9), (20, 23.9)], 0xFF8000FF, cont=stencil(EQ1) | (12 << 5), scissor=(8, 56))
    return layered(E)


TEX_WB, TEX_HB = 8, 6


def glyph_texture(seed, a4=False):
    """256 x 64 one-bit texels: 8 x 8 cells with random glyphs, cell 0 a frame with a diagonal.
    a4: coverage 0 .. 15, 8 texels per word."""
    rnd = random.Random(seed)
    W, H = 1 << TEX_WB, 1 << TEX_HB
    bits = [[0] * W for _ in range(H)]
    for cy in range(H // 8):
        for cx in range(W // 8):
            for y in range(8):
                for x in range(8):
                    if cx == 0 and cy == 0:
                        b = (15 if a4 else 1) if x in (0, 7) or y in (0, 7) or x == y else 0
                    elif a4:
                        b = 0 if rnd.random() < 0.35 else rnd.choice([1, 2, 7, 8, 14, 15, rnd.randrange(1, 16)])
                    else:
                        b = rnd.random() < 0.45
                    bits[cy * 8 + y][cx * 8 + x] = int(b)
    words = []
    if a4:
        for y in range(H):
            for wx in range(W // 8):
                v = 0
                for b in range(8):
                    v |= bits[y][wx * 8 + b] << (4 * b)
                words.append(v)
        return words
    for y in range(H):
        for wx in range(W // 32):
            v = 0
            for b in range(32):
                v |= bits[y][wx * 32 + b] << b
            words.append(v)
    return words


def tplane(p0, px, py):
    """plane unit from values in texels (floats)"""
    f = lambda v: int(round(v * 65536)) & 0xFFFFFFFF
    return plane(f(p0), f(px), f(py))


def glyph_words(w, h, a4=False):
    """a4: textured TRAPs without a code get blend codes in turn (SRC_ALPHA/ONE_MINUS_SRC_ALPHA,
    SRC_ALPHA/ONE, ONE/ONE_MINUS_SRC_ALPHA, none)"""
    if (w, h) != (64, 24):
        sys.exit("glyph needs 64 x 24")
    E = [(0, 0, [[OP_RECT << 24, h, w << 16, 0xFF101010]])]
    TX = 1 << 12
    codes = [22, 18, 14, 0]
    def g(y0, y1, order, argb, x0, x1, u, v, flags=0, before=(), cont=TX, keep=0):
        """u, v: (p0, px, py) in texels; before: units between unit 1 and the G units (S, Z)"""
        if a4 and not (cont & (0x7F << 5)) and not (cont & 0x10):
            cont |= codes[order % 4] << 5
        units = trap(y0, y1, order, argb, x0, x1, flags=F_G | flags, cont=cont, keep=keep) + list(before) + \
            [tplane(*u), tplane(*v), plane(0)]
        E.append((y0, order, units))
    # band 0..7: 1:1 cells 1..4, 2x magnified cell 5, minified 1/2 (cells 6, 7)
    for k in range(4):
        x0 = 8 * k
        g(0, 8, 1 + k, 0xFFFFC000 + 0x101 * k, x0, x0 + 8, (8 * (1 + k) - x0 + 0.5, 1, 0), (0.5, 0, 1))
    g(0, 8, 5, 0xFF00FF80, 32, 48, (40 - 16 + 0.25, 0.5, 0), (0.25, 0, 0.5))
    g(0, 8, 6, 0xFF80C0FF, 48, 64, (48 - 96 + 0.5, 2, 0), (8.5, 0, 1))
    # band 8..15: cell 0 rotated 90 degrees, 45 degrees cell 9, wrap across u = 0, alpha over red
    g(8, 16, 1, 0xFFFFFFFF, 0, 8, (0.5 - 8, 0, 1), (7.5, -1, 0))
    g(8, 16, 2, 0xFFFF8040, 9, 27, (72 + 4 + 0.7071 * (-18) - 0.7071 * (-12), 0.7071, -0.7071),
      (4 + 0.7071 * (-18) + 0.7071 * (-12), 0.7071, 0.7071))
    g(8, 16, 3, 0xFF40FF40, 28, 44, (-36 + 0.5, 1, 0), (16.5 - 8, 0, 1))
    E.append((8, 4, [[OP_RECT << 24 | 8, (4 << 16) | 16, (60 << 16) | 44, 0xFFC00000]]))
    g(8, 16, 6, 0x80404080, 44, 60, (88 - 44 + 0.5, 1, 0), (8.5 - 8, 0, 1))
    # band 16..19: Z test, Gouraud next to a texture, clip at the right edge
    E.append((16, 1, trap(16, 20, 1, 0xFF203040, 0, 32, flags=F_Z | F_ZW | ZF_ALWAYS << 21) + [plane(300 << 16)]))
    g(16, 20, 2, 0xFFFFFF00, 0, 16, (16 * 8 + 0.5, 1, 0), (16.5 - 16, 0, 1),
      flags=F_Z | ZF_LESS << 21, before=[plane(200 << 16)])
    g(16, 20, 3, 0xFFFF00FF, 16, 32, (17 * 8 - 16 + 0.5, 1, 0), (16.5 - 16, 0, 1),
      flags=F_Z | ZF_LESS << 21, before=[plane(400 << 16)])
    E.append((16, 4, trap(16, 20, 4, 0xFF000000, 32, 48, flags=F_G) +
              [plane((10 << 16), 9 << 16), plane(200 << 16, -(5 << 16)), plane(40 << 16, 0, 20 << 16)]))
    g(16, 20, 5, 0xFF00FFFF, 50, 70, (18 * 8 - 50 + 0.5, 0.5, 0), (16.5 - 16, 0, 1))
    # band 20..23: texel 0 must not write stencil, depth or color on the other paths
    #   x 0..15: stencil REPLACE without color (mask), then white where stencil 1
    g(20, 24, 1, 0xFFFFFFFF, 0, 16, (20 * 8 + 0.5, 1, 0), (24.5 - 20, 0, 1),
      cont=TX | stencil(3, zpass=2, ref=1), keep=15)
    E.append((20, 2, trap(20, 24, 2, 0xFFFFFFFF, 0, 16, cont=stencil(2))))
    #   x 16..31: Z write (ALWAYS 100), then red with LESS 200 where the texel was 0
    g(20, 24, 3, 0xFF00C0FF, 16, 32, (21 * 8 - 16 + 0.5, 1, 0), (24.5 - 20, 0, 1),
      flags=F_Z | F_ZW | ZF_ALWAYS << 21, before=[plane(100 << 16)])
    E.append((20, 4, trap(20, 24, 4, 0xFFFF0000, 16, 32, flags=F_Z | ZF_LESS << 21) + [plane(200 << 16)]))
    #   x 32..47: blend code SRC_ALPHA, ONE_MINUS_SRC_ALPHA (1 + 8 * 2 + 5)
    g(20, 24, 5, 0x80FFFF00, 32, 48, (22 * 8 - 32 + 0.5, 1, 0), (24.5 - 20, 0, 1), cont=TX | 22 << 5)
    #   x 48..63: logic XOR with the blue byte protected
    g(20, 24, 6, 0xFFF0F0F0, 48, 64, (23 * 8 - 48 + 0.5, 1, 0), (24.5 - 20, 0, 1), cont=TX | 0x16, keep=1)
    return layered(E)


def pmode(typ, d=0, k=0, w=0, inv=0):
    """pattern mode word (sgpu_list.h SGPU_PAT_MODE)"""
    return typ | d << 3 | k << 5 | w << 8 | inv << 13


def pattern_words(w, h):
    if (w, h) != (64, 24):
        sys.exit("pattern needs 64 x 24")
    E = [(0, 0, [[OP_RECT << 24, h, w << 16, 0xFF203040]])]
    TX = 1 << 12
    SCR_U, SCR_V = (0.5, 1, 0), (0.5, 0, 1)
    def p(y0, y1, order, argb, x0, x1, mode, u=SCR_U, v=SCR_V, flags=0, before=(), cont=TX, keep=0, dxl=0, dxr=0):
        units = trap(y0, y1, order, argb, x0, x1, dxl, dxr, flags=F_G | flags, cont=cont, keep=keep) + list(before) + \
            [tplane(*u), tplane(*v), plane(mode << 16)]
        E.append((y0, order, units))
    # band 0..3: checker k = 0 .. 3, odd starts, the first from x = -5
    p(0, 4, 1, 0xFFFFFFFF, -5, 13, pmode(1, k=0))
    p(0, 4, 2, 0xFFFFC000, 13, 27, pmode(1, k=1))
    p(0, 4, 3, 0xFF00FF80, 27, 43, pmode(1, k=2, inv=1))
    p(0, 4, 4, 0xFF80C0FF, 43, 70, pmode(1, k=3))
    # band 4..7: stripes in the four directions, periods 2^2 .. 2^4
    p(4, 8, 1, 0xFFFF4040, 1, 17, pmode(2, 0, 2, 1))
    p(4, 8, 2, 0xFF40FF40, 17, 33, pmode(2, 1, 1, 1))
    p(4, 8, 3, 0xFF4040FF, 33, 49, pmode(2, 2, 3, 3))
    p(4, 8, 4, 0xFFFFFF40, 49, 64, pmode(2, 3, 4, 5))
    # band 8..11: grid, hatch (three directions), dots
    p(8, 12, 1, 0xFFE0E0E0, 0, 13, pmode(3, 0, 2, 1))
    p(8, 12, 2, 0xFFFF80FF, 13, 25, pmode(4, 0, 2, 1))
    p(8, 12, 3, 0xFF80FFFF, 25, 37, pmode(4, 1, 3, 2))
    p(8, 12, 4, 0xFFFFFF80, 37, 51, pmode(4, 2, 2, 1, inv=1))
    p(8, 12, 5, 0xFFFF8000, 51, 64, pmode(5, 0, 2, 2))
    # band 12..15: Bayer levels 0, 5, 11, 16; dithered gradient; coverage gradient blended (both directions)
    for k, lv in enumerate((0, 5, 11, 16)):
        p(12, 14, 1 + k, 0xFFFFFFFF, 4 * k + 1, 4 * k + 5, pmode(6, w=lv))
    p(14, 16, 5, 0xFFFFFFFF, 1, 17, pmode(7, 0, 0))
    p(12, 14, 6, 0xFF000000, 17, 64, pmode(7, 1, 1), u=(0.5 - 25, 1, 0), cont=TX | 22 << 5)
    p(14, 16, 7, 0xC0FFC000, 17, 64, pmode(7, 1, 2, inv=1), u=(0.5 - 17, 1, 0), cont=TX | 22 << 5)
    # band 16..19: rotated and scaled checker on a slanted TRAP, scissor, mode 0, a pattern under Z
    p(16, 20, 1, 0xFFFFFFFF, 2, 10, pmode(1, k=1), u=(0.5, 1, 1), v=(0.5, -1, 1), dxl=1 << 16, dxr=3 << 16)
    p(16, 20, 2, 0xFFFF00FF, 16, 30, pmode(1, k=0), u=(0.25, 0.5, 0), v=(0.25, 0, 0.5),
      flags=F_S, before=[switch(scissor=(19, 27))])
    p(16, 20, 3, 0xFF00FFFF, 30, 36, 0)
    E.append((16, 4, trap(16, 20, 4, 0xFF203040, 36, 64, flags=F_Z | F_ZW | ZF_ALWAYS << 21) + [plane(300 << 16)]))
    p(16, 20, 5, 0xFFFFFF00, 36, 50, pmode(2, 2, 2, 2), flags=F_Z | F_ZW | ZF_LESS << 21, before=[plane(200 << 16)])
    E.append((16, 6, trap(16, 20, 6, 0xFFFF0000, 36, 50, flags=F_Z | ZF_LESS << 21) + [plane(250 << 16)]))
    p(16, 20, 7, 0xFF8080FF, 50, 64, pmode(5, 0, 3, 3), flags=F_Z | ZF_LESS << 21, before=[plane(250 << 16)])
    # band 20..23: stencil REPLACE through a pattern (color masked), then white where stencil 1;
    #   blend code over red; logic XOR
    p(20, 24, 1, 0xFFFFFFFF, 0, 20, pmode(1, k=1), cont=TX | stencil(3, zpass=2, ref=1), keep=15)
    E.append((20, 2, trap(20, 24, 2, 0xFFFFFFFF, 0, 20, cont=stencil(2))))
    E.append((20, 3, [[OP_RECT << 24 | 20, (3 << 16) | 24, (42 << 16) | 20, 0xFFC00000]]))
    p(20, 24, 4, 0x8000FF00, 20, 42, pmode(4, 2, 2, 1), cont=TX | 22 << 5)
    p(20, 24, 5, 0xFFF0F0F0, 42, 64, pmode(3, 0, 1, 1), cont=TX | 0x16, keep=1)
    return layered(E)


def main(argv):
    if len(argv) != 5:
        sys.exit(__doc__ or "usage: sgpu_list_gen.py NAME WIDTH HEIGHT SEED OUT_BASE")
    name, w, h, seed, base = argv[0], int(argv[1]), int(argv[2]), int(argv[3]), argv[4]
    rnd = random.Random(seed)
    if name == "mask":
        entries = None
    elif name in ("clear", "clear2", "clearab"):
        entries = name
    elif name in ("logic", "scissor", "stencil", "blend", "glyph", "glyph4", "stencil8", "stencil8f", "pattern",
                  "rastri"):
        entries = name
    elif name == "stencil_n":   # the stencil list through the n-bit state table
        entries = name
    elif name == "s03":
        entries = case_s03(w, h, rnd)
    elif name.startswith("small:"):
        entries = case_small(w, h, rnd, int(name[6:]))
    elif name.startswith("rand:"):
        entries = case_rand(w, h, rnd, int(name[5:]))
    else:
        sys.exit("unknown list: " + name)
    special = {"logic": logic_words, "scissor": scissor_words, "stencil": stencil_words,
               "blend": blend_words, "glyph": glyph_words, "stencil8": stencil8_words,
               "glyph4": lambda w, h: glyph_words(w, h, True),
               "stencil8f": stencil8f_words, "stencil_n": stencil_words, "pattern": pattern_words,
               "rastri": rastri_words, "clear": lambda w, h: clear_words(w, h, rnd),
               "clear2": lambda w, h: clear_words(w, h, random.Random(rnd.random())),
               "clearab": lambda w, h: clearab_words(w, h, rnd)}
    global STAB
    if entries in ("stencil8", "stencil8f", "stencil_n"):
        STAB = []
    ws = mask_words(w, h) if entries is None else special[entries](w, h) if isinstance(entries, str) else words(entries)
    if entries in ("glyph", "glyph4"):
        tw = glyph_texture(seed, entries == "glyph4")
        with open(base + "_tex.bin", "wb") as f:
            f.write(struct.pack("<%dI" % len(tw), *tw))
        with open(base + "_tex.hex", "w") as f:
            for v in tw:
                f.write("%08X\n" % v)
    if STAB is not None:
        tab = [v for st in STAB for v in st] + [0] * (32 - 2 * len(STAB))
        with open(base + "_stab.bin", "wb") as f:
            f.write(struct.pack("<32I", *tab))
        with open(base + "_stab.hex", "w") as f:
            for v in tab:
                f.write("%08X\n" % v)
    with open(base + ".bin", "wb") as f:
        f.write(struct.pack("<%dI" % len(ws), *ws))
    with open(base + ".hex", "w") as f:
        for v in ws:
            f.write("%08X\n" % v)
    if entries is None or isinstance(entries, str):
        print("%s: %d words" % (base, len(ws)))
    else:
        print("%s: %d entries" % (base, len(entries)))


if __name__ == "__main__":
    main(sys.argv[1:])
