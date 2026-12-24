/* Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Distributed under the AROS Public License 1.1.
 * compare A B: loads two relocatable AArch64 files with the same sections at
 * the same addresses, applies every relocation, and compares the memory. The
 * place and the target of a branch out of reach are compared, not a veneer. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { uint32_t name, type; uint64_t flags, addr, offset, size; uint32_t link, info; uint64_t align, entsize; } Shdr;
typedef struct { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; } Sym;
typedef struct { uint64_t offset, info; int64_t addend; } Rela;
typedef struct { uint64_t place, target; } Far;
typedef struct { uint8_t **mem; Shdr *sh; unsigned n; Far *fars; size_t far, relocs, tls; } Image;
static int bad(const char *what) { fprintf(stderr, "compare: %s\n", what); exit(1); }
static uint64_t bits(int64_t v, int64_t reach, int align, const char *what)
{ if (v < -reach || v >= reach || (v & (align - 1))) bad(what); return (uint64_t)v; }
static Image load(const char *name)
{
    Image im = {0}; FILE *f = fopen(name, "rb"); long length; uint8_t *b; uint64_t at = UINT64_C(0x812345000), *base;
    if (!f || fseek(f, 0, SEEK_END)) bad(name);
    length = ftell(f); rewind(f); b = malloc(length);
    if (fread(b, 1, length, f) != (size_t)length) bad(name);
    fclose(f); im.n = *(uint16_t *)(b + 60); im.sh = (Shdr *)(b + *(uint64_t *)(b + 40));
    im.mem = calloc(im.n, sizeof(*im.mem)); base = calloc(im.n, 8);
    for (unsigned i = 0; i < im.n; i++) {
        Shdr *s = &im.sh[i]; if (!(s->flags & 2)) continue;
        im.mem[i] = calloc(1, s->size + 8); if (s->type != 8) memcpy(im.mem[i], b + s->offset, s->size);
        base[i] = at; at += (s->size + 0x3fff) & ~UINT64_C(0x3fff);
    }
    for (unsigned i = 0; i < im.n; i++) {
        Shdr *s = &im.sh[i]; Rela *r; Sym *sym;
        if (s->type != 4 || !im.mem[s->info]) continue;
        r = (Rela *)(b + s->offset); sym = (Sym *)(b + im.sh[s->link].offset);
        im.fars = realloc(im.fars, (im.far + s->size / 24 + 1) * sizeof(Far));
        for (uint64_t n = s->size / 24; n; n--, r++) {
            Sym *y = &sym[r->info >> 32]; uint32_t type = (uint32_t)r->info, *w = (uint32_t *)(im.mem[s->info] + r->offset), v;
            uint64_t P = base[s->info] + r->offset, S = (y->shndx && y->shndx < 0xff00 ? base[y->shndx] : 0) + y->value + r->addend;
            int64_t d = S - P; im.relocs++;
            switch (type) {
            case 257: memcpy(w, &S, 8); break;
            case 258: case 261: v = type == 258 ? S : d; memcpy(w, &v, 4); break;
            case 260: memcpy(w, &d, 8); break;
            case 263: case 264: case 265: case 266: case 267: case 268: case 269:
                *w = (*w & ~(0xffffu << 5)) | ((S >> (16 * ((type - 263) / 2))) & 0xffff) << 5; break;
            case 273: case 280: *w = (*w & ~(0x7ffffu << 5)) | ((bits(d, 1 << 20, 4, "imm19") >> 2 & 0x7ffff) << 5); break;
            case 274: v = bits(d, 1 << 20, 1, "adr"); *w = (*w & 0x9f00001f) | (v & 3) << 29 | (v >> 2 & 0x7ffff) << 5; break;
            case 275: case 276: d = (int64_t)(S >> 12) - (int64_t)(P >> 12); *w = (*w & 0x9f00001f) | (d & 3) << 29 | (d >> 2 & 0x7ffff) << 5; break;
            case 277: case 278: *w = (*w & ~(0xfffu << 10)) | (S & 0xfff) << 10; break;
            case 284: *w = (*w & ~(0xfffu << 10)) | (S >> 1 & 0x7ff) << 10; break;
            case 285: *w = (*w & ~(0xfffu << 10)) | (S >> 2 & 0x3ff) << 10; break;
            case 286: *w = (*w & ~(0xfffu << 10)) | (S >> 3 & 0x1ff) << 10; break;
            case 299: *w = (*w & ~(0xfffu << 10)) | (S >> 4 & 0xff) << 10; break;
            case 279: *w = (*w & ~(0x3fffu << 5)) | ((bits(d, 1 << 15, 4, "imm14") >> 2 & 0x3fff) << 5); break;
            case 282: case 283:
                if (d < -(INT64_C(1) << 27) || d >= INT64_C(1) << 27) {
                    im.fars[im.far++] = (Far){ P, S };
                    if ((y->info & 15) == 3 && y->shndx == s->info && getenv("NAMED")) bad("far branch without its function");
                    *w &= 0xfc000000;
                } else *w = (*w & 0xfc000000) | ((d >> 2) & 0x3ffffff);
                break;
            case 0: if (getenv("NAMED")) bad("empty relocation left"); break;
            case 562: case 563: case 564: case 569: /* TLS descriptors: the same variable at the same place */
                im.fars[im.far++] = (Far){ P ^ (uint64_t)type << 48, S }; break;
            default: fprintf(stderr, "type %u\n", type); bad("relocation type");
            }
        }
    }
    /* LoadSeg() makes one TLS descriptor for each symbol in a TLS section. */
    for (unsigned i = 0; i < im.n; i++) if (im.sh[i].type == 2) {
        Sym *y = (Sym *)(b + im.sh[i].offset);
        for (uint64_t n = im.sh[i].size / 24; n; n--, y++) if (y->shndx && y->shndx < im.n && (im.sh[y->shndx].flags & 0x400)) im.tls++;
    }
    return im;
}
int main(int c, char **v)
{
    if (c != 3) return 2;
    Image a = load(v[1]); setenv("NAMED", "1", 1); Image b = load(v[2]); size_t bytes = 0;
    if (a.n != b.n) bad("sections");
    for (unsigned i = 0; i < a.n; i++) {
        if (a.sh[i].type != b.sh[i].type || a.sh[i].flags != b.sh[i].flags || !a.mem[i] != !b.mem[i]) bad("section headers");
        if (!a.mem[i]) continue;
        if (a.sh[i].size != b.sh[i].size || a.sh[i].align != b.sh[i].align || memcmp(a.mem[i], b.mem[i], a.sh[i].size)) bad("memory differs");
        bytes += a.sh[i].size;
    }
    if (a.far != b.far || (a.far && memcmp(a.fars, b.fars, a.far * sizeof(Far)))) bad("far branches differ");
    if (a.tls != b.tls) bad("TLS symbols differ");
    printf("same memory: %zu bytes, %zu far branches, relocations %zu -> %zu\n", bytes, a.far, a.relocs, b.relocs);
    return 0;
}
