/* Copyright (C) 2026 John KNIPPER. APL 1.1. Every relocation that elfresolve touches. */
        .text
        .globl  first
        .type   first, %function
first:  bl      last
        bl      inner
        b       weakly
        bl      missing
        bl      elsewhere
        cbz     x0, last_near
        tbz     x0, #3, last_near
        adr     x1, last_near
        ldr     x2, last_near
        adrp    x3, data
        add     x3, x3, :lo12:data
        ldr     x4, [x3, :lo12:data+8]
        movz    x5, #:abs_g0_nc:last
        movk    x5, #:abs_g1_nc:last
        movk    x5, #:abs_g2_nc:last
        movk    x5, #:abs_g3:last
        .word   last_near - .
        .xword  last - .
        .if     . - first - 76
        .error  "the relocation in last expects inner at 76"
        .endif
        .type   inner, %function
inner:  ret
        .globl  last_near
last_near: .xword 0
        .weak   missing
        .weak   weakly
        .type   weakly, %function
weakly: ret
#ifdef FAR
        .space  0x8200000
#endif
        .globl  last
        .type   last, %function
last:   bl      first
        /* A partial link says section plus offset for a local function. */
        .reloc  ., R_AARCH64_CALL26, .text + 76
        .inst   0x94000000
        ret
        .section .text.other, "ax", %progbits
        .globl  elsewhere
        .type   elsewhere, %function
elsewhere: b    last
        .reloc  ., R_AARCH64_NONE
        .reloc  ., R_AARCH64_ABS64, 0x1234
        .xword  0
        .data
        .globl  data
data:   .xword  last, inner + 4, data + 16, missing
        .word   data - .
        .section .tdata, "awT", %progbits
        .type   mine, %tls_object
mine:   .word   1
        .type   unused, %tls_object
unused: .word   2
        .text
        adrp    x0, :tlsdesc:mine
        ldr     x1, [x0, :tlsdesc_lo12:mine]
        add     x0, x0, :tlsdesc_lo12:mine
        .tlsdesccall mine
        blr     x1
        .bss
        .globl  room
room:   .space  64
