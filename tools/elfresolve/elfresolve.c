/*
    Copyright (C) 2026 John KNIPPER <code@jkn.me>
    Distributed under the AROS Public License 1.1.

    elfresolve: does the part of a program's loading that does not depend on
    where the program is loaded.

    An AROS program is a relocatable ELF file, so LoadSeg() applies all of its
    relocations and reads all of its symbols at every start. In a large program
    a third of the relocations are calls from one place of .text to another:
    the distance is known here. This tool

      - applies the PC-relative relocations whose target is in the section that
        they are in, when the target is in reach, and removes them;
      - lets the other relocations against a defined symbol refer to the symbol
        of its section, which also keeps the loader's reads in the cache;
      - removes the symbols that no relocation needs any more (-s), whose names
        the loader would read and debug.library would keep in memory.

    The result is an ordinary relocatable file. Only little-endian ELF64 for
    AArch64 is accepted; everything the tool does not know stays as it is.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t ident[16]; uint16_t type, machine; uint32_t version;
    uint64_t entry, phoff, shoff; uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} Ehdr;
typedef struct {
    uint32_t name, type; uint64_t flags, addr, offset, size;
    uint32_t link, info; uint64_t align, entsize;
} Shdr;
typedef struct { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; } Sym;
typedef struct { uint64_t offset, info; int64_t addend; } Rela;

enum { SYMTAB = 2, STRTAB = 3, RELA = 4, NOBITS = 8, REL = 9, GROUP = 17, SYMTAB_SHNDX = 18 };
enum { ALLOC = 2, TLS = 0x400 };
enum { STT_FUNC = 2, STT_SECTION = 3, STT_TLS = 6, STT_IFUNC = 10 };
enum { LORESERVE = 0xff00 };

enum {
    NONE = 0, ABS64 = 257, ABS32, ABS16, PREL64, PREL32, PREL16,
    MOVW_G0 = 263, MOVW_G3 = 269,
    LD_PREL_LO19 = 273, ADR_PREL_LO21, ADR_PREL_PG_HI21, ADR_PREL_PG_HI21_NC,
    ADD_ABS_LO12_NC, LDST8_ABS_LO12_NC,
    TSTBR14 = 279, CONDBR19, JUMP26 = 282, CALL26 = 283,
    LDST16_ABS_LO12_NC, LDST32_ABS_LO12_NC, LDST64_ABS_LO12_NC,
    LDST128_ABS_LO12_NC = 299
};

static const char *input;

static void die(const char *why)
{
    fprintf(stderr, "elfresolve: %s: %s\n", input, why);
    exit(1);
}

static void *get(size_t size)
{
    void *p = calloc(1, size ? size : 1);
    if (!p) die("out of memory");
    return p;
}

static int fits(int64_t value, unsigned bits, unsigned shift)
{
    int64_t limit = (int64_t)1 << (bits + shift - 1);
    return value >= -limit && value < limit && !(value & (((int64_t)1 << shift) - 1));
}

static uint32_t field(uint32_t insn, int64_t value, unsigned bits, unsigned shift, unsigned at)
{
    uint32_t mask = ((UINT32_C(1) << bits) - 1) << at;
    return (insn & ~mask) | (((uint32_t)(value >> shift) << at) & mask);
}

/* Writes the distance into the section; 0: the loader has to do it. */
static int apply(uint8_t *section, uint64_t size, uint64_t offset, uint32_t type, int64_t distance)
{
    uint32_t insn;
    unsigned width = type == PREL64 ? 8 : 4;

    if (offset > size || size - offset < width) die("relocation outside its section");
    if (type == PREL64) { memcpy(section + offset, &distance, 8); return 1; }
    memcpy(&insn, section + offset, 4);
    switch (type) {
    case PREL32:
        if (!fits(distance, 32, 0)) return 0;
        insn = (uint32_t)distance;
        break;
    case JUMP26: case CALL26:
        if ((offset & 3) || !fits(distance, 26, 2)) return 0;
        insn = field(insn, distance, 26, 2, 0);
        break;
    case CONDBR19: case LD_PREL_LO19:
        if ((offset & 3) || !fits(distance, 19, 2)) return 0;
        insn = field(insn, distance, 19, 2, 5);
        break;
    case TSTBR14:
        if ((offset & 3) || !fits(distance, 14, 2)) return 0;
        insn = field(insn, distance, 14, 2, 5);
        break;
    case ADR_PREL_LO21:
        if ((offset & 3) || !fits(distance, 21, 0)) return 0;
        insn = field(field(insn, distance, 2, 0, 29), distance, 19, 2, 5);
        break;
    default:
        return 0;
    }
    memcpy(section + offset, &insn, 4);
    return 1;
}

/* The value depends on symbol + addend only, whatever the symbol is. */
static int sum_only(uint32_t type)
{
    return (type >= ABS64 && type <= PREL16) || (type >= MOVW_G0 && type <= MOVW_G3) ||
        (type >= LD_PREL_LO19 && type <= LDST8_ABS_LO12_NC) ||
        (type >= LDST16_ABS_LO12_NC && type <= LDST64_ABS_LO12_NC) ||
        type == LDST128_ABS_LO12_NC;
}

typedef struct { uint64_t value; uint32_t section, symbol; } Function;

static int by_place(const void *a, const void *b)
{
    const Function *x = a, *y = b;
    if (x->section != y->section) return x->section < y->section ? -1 : 1;
    return x->value < y->value ? -1 : x->value > y->value;
}

int main(int argc, char **argv)
{
    int strip = 0, arg = 1;
    uint8_t *file, *out, *strings = NULL;
    long length = 0;
    Ehdr *eh;
    Shdr *sh;
    uint64_t i, j, n, end, applied = 0, kept = 0, symbols_in = 0, symbols_out = 0;
    uint32_t table = 0;
    FILE *f;

    if (arg < argc && !strcmp(argv[arg], "-s")) { strip = 1; arg++; }
    if (argc - arg != 2) {
        fprintf(stderr, "usage: elfresolve [-s] INPUT OUTPUT\n"
            "  -s  also remove the symbols that no relocation needs\n");
        return 2;
    }
    input = argv[arg];
    if (!(f = fopen(input, "rb")) || fseek(f, 0, SEEK_END) || (length = ftell(f)) < 0 ||
        fseek(f, 0, SEEK_SET)) die("cannot read the file");
    file = get(length);
    if (fread(file, 1, length, f) != (size_t)length) die("cannot read the file");
    fclose(f);

    eh = (Ehdr *)file;
    if ((size_t)length < sizeof(*eh) || memcmp(file, "\177ELF\2\1", 6) || eh->type != 1 ||
        eh->machine != 183) die("not a relocatable AArch64 ELF file");
    if (!eh->shnum || eh->shentsize != sizeof(*sh) || (eh->shoff & 7) || eh->phnum ||
        eh->shoff > (uint64_t)length || (length - eh->shoff) / sizeof(*sh) < eh->shnum ||
        eh->shstrndx >= eh->shnum) die("unsupported section table");
    n = eh->shnum;
    sh = get(n * sizeof(*sh));
    memcpy(sh, file + eh->shoff, n * sizeof(*sh));
    for (i = 1; i < n; i++) {
        if (sh[i].type != NOBITS && (sh[i].offset > (uint64_t)length ||
            sh[i].size > length - sh[i].offset)) die("section outside the file");
        if (sh[i].type == SYMTAB) { if (table) die("two symbol tables"); table = i; }
        if (sh[i].type == REL || sh[i].type == SYMTAB_SHNDX) die("unsupported section type");
    }
    if (!table || sh[table].entsize != sizeof(Sym) || sh[table].link >= n ||
        sh[sh[table].link].type != STRTAB) die("no usable symbol table");

    Sym *sym = (Sym *)(file + sh[table].offset);
    uint64_t count = sh[table].size / sizeof(Sym);
    uint32_t *of_section = get(n * sizeof(*of_section));
    uint32_t *number = get(count * sizeof(*number));
    if ((sh[table].offset & 7) || !count) die("no usable symbol table");
    Function *functions = get(count * sizeof(*functions));
    size_t function_count = 0;
    for (i = 1; i < count; i++) {
        uint32_t kind = sym[i].info & 15;
        if (!sym[i].shndx || sym[i].shndx >= n) continue;
        if (kind == STT_SECTION && !sym[i].value && !of_section[sym[i].shndx])
            of_section[sym[i].shndx] = i;
        if (kind == STT_FUNC)
            functions[function_count++] = (Function){ sym[i].value, sym[i].shndx, i };
    }
    qsort(functions, function_count, sizeof(*functions), by_place);

    for (i = 1; i < n; i++) {
        Shdr *target;
        Rela *in, *to;
        if (sh[i].type == GROUP) {
            if (sh[i].info >= count) die("bad group");
            number[sh[i].info] = 1;
        }
        if (sh[i].type != RELA) continue;
        if (sh[i].entsize != sizeof(Rela) || sh[i].size % sizeof(Rela) || (sh[i].offset & 7) ||
            sh[i].link != table || sh[i].info >= n) die("unsupported relocation section");
        target = &sh[sh[i].info];
        in = to = (Rela *)(file + sh[i].offset);
        for (j = sh[i].size / sizeof(Rela); j; j--, in++) {
            uint32_t index = in->info >> 32, type = (uint32_t)in->info, section;
            Rela r = *in;
            if (index >= count) die("relocation without a symbol");
            if (type == NONE && (target->flags & ALLOC)) { applied++; continue; }
            section = sym[index].shndx;
            if ((target->flags & ALLOC) && target->type != NOBITS && section && section < LORESERVE &&
                (sym[index].info & 15) != STT_TLS && (sym[index].info & 15) != STT_IFUNC) {
                if (section >= n) die("symbol without a section");
                if (section == sh[i].info && apply(file + target->offset, target->size, r.offset, type,
                        (int64_t)(sym[index].value + r.addend - r.offset))) { applied++; continue; }
                /* Only a function may be called through a veneer. The loader
                   knows one by its symbol, or, for a branch to section plus
                   offset, by looking for a function there: say it here. */
                if ((type == CALL26 || type == JUMP26) &&
                    (sym[index].info & 15) == STT_SECTION) {
                    Function key = { sym[index].value + r.addend, section, 0 }, *found =
                        bsearch(&key, functions, function_count, sizeof(key), by_place);
                    if (found) {
                        index = found->symbol; r.addend = 0;
                        r.info = (uint64_t)index << 32 | type;
                    }
                }
                if (sum_only(type) && !(sh[section].flags & TLS) && of_section[section]) {
                    r.addend += sym[index].value;
                    index = of_section[section];
                    r.info = (uint64_t)index << 32 | type;
                }
            }
            if (index) number[index] = 1; /* no symbol stays no symbol */
            *to++ = r; kept++;
        }
        sh[i].size = (uint8_t *)to - (file + sh[i].offset);
    }

    /* Symbols: locals stay in front of globals, so the order is kept. */
    symbols_in = count;
    if (strip) {
        Shdr *st = &sh[sh[table].link];
        char *names = (char *)file + st->offset, *packed;
        uint64_t used = 1, locals = 1, at = 1, room = st->size;
        if (!st->size || names[st->size - 1]) die("bad string table");
        /* Names may share their ends in the input and do not here. A symbol
           whose name finds no room any more loses the name, not its place. */
        if (sh[table].link == eh->shstrndx)
            for (i = 1; i < n; i++) {
                if (sh[i].name >= st->size) die("bad section name");
                room += strlen(names + sh[i].name) + 1;
            }
        packed = get(room);
        if (sh[table].link == eh->shstrndx)
            for (i = 1; i < n; i++) {
                size_t len = strlen(names + sh[i].name) + 1;
                memcpy(packed + used, names + sh[i].name, len);
                sh[i].name = used; used += len;
            }
        for (i = 1; i < count; i++) {
            size_t len;
            int section = (sym[i].info & 15) == STT_SECTION;
            /* The loader makes as many TLS descriptors as there are symbols
               in TLS sections. */
            int tls = sym[i].shndx < n && (sh[sym[i].shndx].flags & TLS);
            if (!number[i] && !section && !tls) continue;
            if (sym[i].name >= st->size) die("bad symbol name");
            len = strlen(names + sym[i].name);
            if (len && used + len + 1 <= room) {
                memcpy(packed + used, names + sym[i].name, len + 1);
                sym[i].name = used; used += len + 1;
            } else sym[i].name = 0;
            number[i] = at;
            if (i < sh[table].info) locals = at + 1;
            sym[at++] = sym[i];
        }
        strings = (uint8_t *)packed;
        st->size = used;
        for (i = 1; i < n; i++) {
            if (sh[i].type == GROUP) sh[i].info = number[sh[i].info];
            if (sh[i].type != RELA) continue;
            Rela *r = (Rela *)(file + sh[i].offset);
            for (j = sh[i].size / sizeof(Rela); j; j--, r++)
                r->info = (uint64_t)number[r->info >> 32] << 32 | (uint32_t)r->info;
        }
        sh[table].size = at * sizeof(Sym);
        sh[table].info = locals;
        count = at;
    }
    symbols_out = count;

    /* Written section by section in the order of the sections. */
    end = sizeof(*eh) + n * 4096;
    for (i = 1; i < n; i++) if (sh[i].type != NOBITS) end += sh[i].size;
    out = get(end);
    end = sizeof(*eh);
    for (i = 1; i < n; i++) {
        uint64_t align = sh[i].align > 1 ? sh[i].align : 1;
        if (align & (align - 1)) die("bad alignment");
        if (align > 4096) align = 4096;
        end = (end + align - 1) & ~(align - 1);
        if (sh[i].type != NOBITS) {
            memcpy(out + end, strings && i == sh[table].link ? strings : file + sh[i].offset, sh[i].size);
            sh[i].offset = end; end += sh[i].size;
        } else sh[i].offset = end;
    }
    end = (end + 7) & ~UINT64_C(7);
    memcpy(out, eh, sizeof(*eh));
    ((Ehdr *)out)->shoff = end;
    out = realloc(out, end + n * sizeof(*sh));
    if (!out) die("out of memory");
    memcpy(out + end, sh, n * sizeof(*sh));
    end += n * sizeof(*sh);
    if (!(f = fopen(argv[arg + 1], "wb")) || fwrite(out, 1, end, f) != end || fclose(f))
        { remove(argv[arg + 1]); die("cannot write the result"); }
    printf("elfresolve: %llu relocations applied, %llu left; symbols %llu -> %llu; bytes %ld -> %llu\n",
        (unsigned long long)applied, (unsigned long long)kept, (unsigned long long)symbols_in,
        (unsigned long long)symbols_out, length, (unsigned long long)end);
    return 0;
}
