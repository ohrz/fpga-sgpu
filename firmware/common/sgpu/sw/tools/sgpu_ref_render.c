/* -----------------------------------------------------------------------------
 * File       : sgpu_ref_render.c
 * Project    : Simple GPU (vhdl-sgpu)
 * Author     : Konstantin Schmidt (mr_pleasant@gmx.de)
 * Company    : OHRZ
 * Description: Command line tool for the frame tests. It reads a binary
 *              display list, renders it with the reference renderer and
 *              writes the overlay as text: one pixel for each line, 8 hex
 *              digits AARRGGBB, row by row. The test bench reads this file.
 *              An optional PPM file shows the overlay over black.
 *
 *              The list has the format v3 (sgpu_list.h: RECT, TRAP, TRI). The
 *              file size gives the unit limit. -c CAPS renders as a hardware
 *              with the options CAPS (bits 2:0 of the register CAPS,
 *              SGPU_CAPS_*; default 7: all options).
 *
 *              Usage: sgpu_ref_render [-c CAPS] LIST.bin WIDTH HEIGHT OUT.hex [OUT.ppm]
 * -------------------------------------------------------------------------- */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sgpu_ref.h"

int main(int argc, char **argv)
{
    unsigned caps = SGPU_CAPS_ALL;
    static uint32_t tex[1u << 15];
    for (;;) {
        if (argc > 2 && !strcmp(argv[1], "-c")) {
            caps = (unsigned)strtoul(argv[2], NULL, 0) & (SGPU_CAPS_ALL | SGPU_CAPS_PACK_TRI);
            argv[2] = argv[0];
            argv += 2;
            argc -= 2;
        } else if (argc > 1 && !strcmp(argv[1], "-p")) {
            /* G_PATTERN */
            sgpu_ref_set_pattern(1);
            argv[1] = argv[0];
            argv++;
            argc--;
        } else if (argc > 3 && !strcmp(argv[1], "-s")) {
            /* n-bit stencil: -s STAB.bin BITS (32 words, sgpu_list.h) */
            static uint32_t stab[32];
            FILE *t = fopen(argv[2], "rb");
            if (!t || fread(stab, 4, 32, t) != 32) {
                fprintf(stderr, "%s: stencil table read error\n", argv[2]);
                return 1;
            }
            fclose(t);
            sgpu_ref_set_stencil_table(stab, (unsigned)strtoul(argv[3], NULL, 0));
            argv[3] = argv[0];
            argv += 3;
            argc -= 3;
        } else if (argc > 4 && !strcmp(argv[1], "-t4")) {
            /* G_TEX_A4: -t4 TEX.bin WBITS HBITS (4 bits per texel) */
            unsigned wb = (unsigned)strtoul(argv[3], NULL, 0), hb = (unsigned)strtoul(argv[4], NULL, 0);
            FILE *t = fopen(argv[2], "rb");
            if (!t || wb < 3 || wb + hb > 18 || fread(tex, 4, (size_t)1 << (wb + hb - 3), t) != (size_t)1 << (wb + hb - 3)) {
                fprintf(stderr, "%s: texture read error\n", argv[2]);
                return 1;
            }
            fclose(t);
            sgpu_ref_set_texture(tex, wb, hb);
            sgpu_ref_set_texture_a4(1);
            argv[4] = argv[0];
            argv += 4;
            argc -= 4;
        } else if (argc > 4 && !strcmp(argv[1], "-t")) {
            /* G_TEXTURE: -t TEX.bin WBITS HBITS (32-bit words, sgpu_list.h) */
            unsigned wb = (unsigned)strtoul(argv[3], NULL, 0), hb = (unsigned)strtoul(argv[4], NULL, 0);
            FILE *t = fopen(argv[2], "rb");
            if (!t || wb < 5 || wb + hb > 20 || fread(tex, 4, (size_t)1 << (wb + hb - 5), t) != (size_t)1 << (wb + hb - 5)) {
                fprintf(stderr, "%s: texture read error\n", argv[2]);
                return 1;
            }
            fclose(t);
            sgpu_ref_set_texture(tex, wb, hb);
            argv[4] = argv[0];
            argv += 4;
            argc -= 4;
        } else {
            break;
        }
    }
    if (argc < 5) {
        fprintf(stderr, "usage: %s [-c CAPS] [-p] [-t|-t4 TEX.bin WBITS HBITS] [-s STAB.bin BITS] LIST.bin WIDTH HEIGHT OUT.hex [OUT.ppm]\n",
                argv[0]);
        return 2;
    }
    unsigned w = (unsigned)strtoul(argv[2], NULL, 0), h = (unsigned)strtoul(argv[3], NULL, 0);
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long bytes = ftell(f);
    fseek(f, 0, SEEK_SET);
    size_t n = (size_t)bytes / sizeof(struct sgpu_entry);   /* units */
    struct sgpu_entry *list = calloc(n + 1, sizeof(*list));
    uint32_t *ovl = malloc((size_t)w * h * sizeof(*ovl));
    if (!list || !ovl || fread(list, sizeof(*list), n, f) != n) {
        fprintf(stderr, "%s: read error\n", argv[1]);
        return 1;
    }
    fclose(f);
    int entries = sgpu_ref_render_caps(list, n, w, h, ovl, caps);
    if (entries < 0)
        return 1;
    f = fopen(argv[4], "w");
    if (!f) {
        perror(argv[4]);
        return 1;
    }
    for (size_t i = 0; i < (size_t)w * h; i++)
        fprintf(f, "%08X\n", ovl[i]);
    fclose(f);
    if (argc > 5) {
        f = fopen(argv[5], "wb");
        if (!f) {
            perror(argv[5]);
            return 1;
        }
        fprintf(f, "P6\n%u %u\n255\n", w, h);
        for (size_t i = 0; i < (size_t)w * h; i++) {
            unsigned char rgb[3] = { (unsigned char)(ovl[i] >> 16), (unsigned char)(ovl[i] >> 8),
                                     (unsigned char)ovl[i] };
            fwrite(rgb, 1, 3, f);
        }
        fclose(f);
    }
    printf("%s: %d units, %ux%u\n", argv[1], entries, w, h);
    return 0;
}
