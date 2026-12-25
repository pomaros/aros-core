/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Index of the free chunks of a system MemHeader by address.

    FreeMem() needs the free chunk that precedes the block. The free list is
    single linked, so that chunk was found by walking the list, with the
    memory lock held and interrupts masked. Two programs whose small blocks
    were interleaved left a hundred thousand pieces, and freeing the blocks
    of one of them took seconds during which the machine did not answer.

    The header's range is divided into pages of 256 allocation units. One bit
    says that a free chunk starts in the page, and one byte which unit the
    first of them starts at. Further levels of bits, one for 32 below it,
    find the closest page before an empty one. A search then looks at the
    chunks of one page only. The index takes a byte and a bit for each page.

    The index is exact: every change of the start of a chunk is reported to
    it, under the lock of the header.
*/
#ifndef _EXEC_MEMINDEX_H_
#define _EXEC_MEMINDEX_H_

#define MPI_PAGE        ((IPTR)MEMCHUNK_TOTAL * 256)
#define MPI_LEVELS      7
/* A smaller header has too few chunks to be worth it */
#define MPI_MINSIZE     ((IPTR)16 << 20)

struct MemPageIndex
{
    IPTR  mpi_Base;                     /* Address of the first page          */
    IPTR  mpi_Pages;                    /* 0 when there is no index           */
    ULONG mpi_Levels;
    ULONG *mpi_Bits[MPI_LEVELS];        /* [0] is a bit for each page         */
    UBYTE *mpi_First;                   /* Unit of the first chunk of a page  */
};

/* The highest bit set; bits is not 0 */
static inline ULONG mpi_HighBit(ULONG bits)
{
#ifdef __mc68000
    /* No instruction for it on a 68000, and exec has no compiler library */
    ULONG bit = 31;

    while (!(bits & ((ULONG)1 << bit)))
        bit--;
    return bit;
#else
    return 31 - __builtin_clz(bits);
#endif
}

/* Bytes for the levels of bits, which start cleared */
static inline IPTR mpi_BitsSize(IPTR pages)
{
    IPTR size = 0;

    do
    {
        pages = (pages + 31) >> 5;
        size += pages * sizeof(ULONG);
    } while (pages > 1);

    return size;
}

static inline IPTR mpi_PageCount(struct MemHeader *mh)
{
    return ((IPTR)mh->mh_Upper - ((IPTR)mh->mh_Lower & ~(MPI_PAGE - 1)) + MPI_PAGE - 1) / MPI_PAGE;
}

static inline IPTR mpi_Size(struct MemHeader *mh)
{
    IPTR pages = mpi_PageCount(mh);

    return mpi_BitsSize(pages) + pages;
}

static inline void mpi_Insert(struct MemPageIndex *mpi, struct MemChunk *mc)
{
    IPTR page, bit;
    UBYTE unit;
    ULONG level;

    if (!mpi->mpi_Pages)
        return;

    page = ((IPTR)mc - mpi->mpi_Base) / MPI_PAGE;
    unit = (((IPTR)mc - mpi->mpi_Base) % MPI_PAGE) / MEMCHUNK_TOTAL;

    if (mpi->mpi_Bits[0][page >> 5] & ((ULONG)1 << (page & 31)))
    {
        if (unit < mpi->mpi_First[page])
            mpi->mpi_First[page] = unit;
        return;
    }
    mpi->mpi_First[page] = unit;
    for (level = 0, bit = page; level < mpi->mpi_Levels; level++, bit >>= 5)
        mpi->mpi_Bits[level][bit >> 5] |= (ULONG)1 << (bit & 31);
}

/* next is the chunk that follows mc in the list */
static inline void mpi_Remove(struct MemPageIndex *mpi, struct MemChunk *mc, struct MemChunk *next)
{
    IPTR page, bit;
    ULONG level;

    if (!mpi->mpi_Pages)
        return;

    page = ((IPTR)mc - mpi->mpi_Base) / MPI_PAGE;
    if (mpi->mpi_First[page] != (((IPTR)mc - mpi->mpi_Base) % MPI_PAGE) / MEMCHUNK_TOTAL)
        return;
    if (next && ((IPTR)next - mpi->mpi_Base) / MPI_PAGE == page)
    {
        mpi->mpi_First[page] = (((IPTR)next - mpi->mpi_Base) % MPI_PAGE) / MEMCHUNK_TOTAL;
        return;
    }
    for (level = 0, bit = page; level < mpi->mpi_Levels; level++, bit >>= 5)
    {
        ULONG *word = &mpi->mpi_Bits[level][bit >> 5];

        *word &= ~((ULONG)1 << (bit & 31));
        if (*word)
            break;
    }
}

/* A chunk before addr, with no more than a page of chunks between the two;
 * NULL when no chunk starts before addr */
static inline struct MemChunk *mpi_Before(struct MemPageIndex *mpi, APTR addr)
{
    IPTR page = ((IPTR)addr - mpi->mpi_Base) / MPI_PAGE, bit;
    ULONG level;

    if ((mpi->mpi_Bits[0][page >> 5] & ((ULONG)1 << (page & 31))) &&
        mpi->mpi_First[page] < (((IPTR)addr - mpi->mpi_Base) % MPI_PAGE) / MEMCHUNK_TOTAL)
        return (struct MemChunk *)(mpi->mpi_Base + page * MPI_PAGE +
                                   (IPTR)mpi->mpi_First[page] * MEMCHUNK_TOTAL);

    for (level = 0, bit = page; level < mpi->mpi_Levels; level++, bit >>= 5)
    {
        ULONG before = mpi->mpi_Bits[level][bit >> 5] & (((ULONG)1 << (bit & 31)) - 1);

        if (!before)
            continue;
        for (;;)
        {
            bit = (bit & ~(IPTR)31) + mpi_HighBit(before);
            if (level == 0)
                break;
            before = mpi->mpi_Bits[--level][bit];
            bit <<= 5;
        }
        return (struct MemChunk *)(mpi->mpi_Base + bit * MPI_PAGE +
                                   (IPTR)mpi->mpi_First[bit] * MEMCHUNK_TOTAL);
    }
    return NULL;
}

/* The header's free list, as it is now */
static inline void mpi_Rebuild(struct MemPageIndex *mpi, struct MemHeader *mh)
{
    struct MemChunk *mc;

    if (!mpi->mpi_Pages)
        return;
    memset(mpi->mpi_Bits[0], 0, mpi_BitsSize(mpi->mpi_Pages));
    for (mc = mh->mh_First; mc; mc = mc->mc_Next)
        mpi_Insert(mpi, mc);
}

/* memory is mpi_Size() bytes that belong to the header already */
static inline void mpi_Setup(struct MemPageIndex *mpi, struct MemHeader *mh, APTR memory)
{
    IPTR words = mpi_PageCount(mh);
    ULONG *bits = memory;

    mpi->mpi_Base = (IPTR)mh->mh_Lower & ~(MPI_PAGE - 1);
    mpi->mpi_Pages = words;
    mpi->mpi_Levels = 0;
    do
    {
        words = (words + 31) >> 5;
        mpi->mpi_Bits[mpi->mpi_Levels++] = bits;
        bits += words;
    } while (words > 1);
    mpi->mpi_First = (UBYTE *)bits;
    mpi_Rebuild(mpi, mh);
}

#endif
