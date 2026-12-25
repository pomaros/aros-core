/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host test of a system header's page index (rom/exec/memindex.h): random
    allocations and frees through every entry point, the index compared with
    the free list, and the cost of freeing interleaved blocks.
*/
#include <time.h>

#define AREA    ((IPTR)48 << 20)
#define BLOCKS  20000

static struct { UBYTE *address; IPTR size; UBYTE fill; } block[BLOCKS];
static uint32_t seed = 1;

static uint32_t rnd(uint32_t n)
{
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    return seed % n;
}

static void check(struct MemHeader *mh)
{
    struct MemHeaderAllocatorCtx *ctx = mhac_FindSysCtx(mh, &host_sys);
    struct MemPageIndex *mpi, fresh;
    struct MemChunk *mc, *prev = NULL;
    IPTR bytes = 0, page, size;
    void *memory;

    assert(ctx);
    mpi = &ctx->mhac_Pages;
    assert(mpi->mpi_Pages);
    size = mpi_Size(mh);
    memory = malloc(size);
    mpi_Setup(&fresh, mh, memory);
    assert(!memcmp(fresh.mpi_Bits[0], mpi->mpi_Bits[0], mpi_BitsSize(mpi->mpi_Pages)));
    for (page = 0; page < mpi->mpi_Pages; page++)
        if (fresh.mpi_Bits[0][page >> 5] & ((ULONG)1 << (page & 31)))
            assert(fresh.mpi_First[page] == mpi->mpi_First[page]);
    free(memory);
    for (mc = mh->mh_First; mc; prev = mc, mc = mc->mc_Next)
    {
        struct MemChunk *found = mpi_Before(mpi, mc);

        assert(!prev ? !found : found && found <= prev && (IPTR)prev - (IPTR)found < MPI_PAGE);
        bytes += mc->mc_Bytes;
    }
    assert(bytes == mh->mh_Free);
    for (int i = 0; i < ALLOCATORCTXINDEXSIZE; i++)
        if (ctx->mhac_PrevChunks[i])
        {
            for (mc = (struct MemChunk *)&mh->mh_First; mc && mc != ctx->mhac_PrevChunks[i]; mc = mc->mc_Next);
            assert(mc);
        }
}

static void drop(struct MemHeader *mh, int i)
{
    for (IPTR k = 0; k < block[i].size; k += 61)
        assert(block[i].address[k] == block[i].fill);
    if (rnd(8) == 0)
        Deallocate(mh, block[i].address, block[i].size);
    else if (block[i].size > 4096 && rnd(2))
    {
        /* In two parts, which is legal */
        nommu_FreeMem(block[i].address + 2048, block[i].size - 2048, NULL, &host_sys);
        nommu_FreeMem(block[i].address, 2048, NULL, &host_sys);
    }
    else
        nommu_FreeMem(block[i].address, block[i].size, NULL, &host_sys);
    block[i].address = NULL;
}

static double seconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(void)
{
    UBYTE *raw = malloc(AREA + 65536);
    UBYTE *area = (UBYTE *)(((IPTR)raw + 65535) & ~(IPTR)65535);
    static struct MemHeader mh;
    static void *mixed[3][60000];
    IPTR before;
    double t;

    mh.mh_Node.ln_Type = NT_MEMORY;
    mh.mh_Lower = area + 3 * MEMCHUNK_TOTAL;
    mh.mh_Upper = area + AREA;
    mh.mh_First = mh.mh_Lower;
    mh.mh_First->mc_Next = NULL;
    mh.mh_First->mc_Bytes = mh.mh_Free = (IPTR)mh.mh_Upper - (IPTR)mh.mh_Lower;
    host_memlist(&host_sys, &mh);
    /* Before exec has a list of contexts */
    Deallocate(&mh, Allocate(&mh, 100), 100);
    host_sys.AllocatorCtxList.lh_Head = (void *)&host_sys.AllocatorCtxList.lh_Tail;
    host_sys.AllocatorCtxList.lh_TailPred = (void *)&host_sys.AllocatorCtxList.lh_Head;
    nommu_FreeMem(nommu_AllocMem(16, 0, NULL, &host_sys), 16, NULL, &host_sys);
    check(&mh);
    before = mh.mh_Free;

    for (int step = 0; step < 400000; step++)
    {
        int i = rnd(BLOCKS);

        if (block[i].address)
            drop(&mh, i);
        else
        {
            IPTR size = 1 + rnd(rnd(20) == 0 ? 60000 : 900);

            if (rnd(500) == 0)
            {
                struct MemChunk *mc = mh.mh_First;
                for (int n = rnd(300); n && mc->mc_Next; n--) mc = mc->mc_Next;
                size = mc->mc_Bytes / 2 + 1 < 60000 ? mc->mc_Bytes / 2 + 1 : 60000;
                block[i].address = nommu_AllocAbs((UBYTE *)mc + (rnd(2) ? 0 : mc->mc_Bytes - size) /
                    MEMCHUNK_TOTAL * MEMCHUNK_TOTAL, size, &host_sys);
                assert(block[i].address);
            }
            else if (rnd(8) == 0)
                block[i].address = Allocate(&mh, size);
            else
                block[i].address = nommu_AllocMem(size, rnd(6) ? 0 : MEMF_REVERSE, NULL, &host_sys);
            if (!block[i].address)
                continue;
            block[i].size = size;
            block[i].fill = step;
            memset(block[i].address, step, size);
        }
        if (step % 500 == 0)
            check(&mh);
    }
    for (int i = 0; i < BLOCKS; i++)
        if (block[i].address)
            drop(&mh, i);
    check(&mh);
    assert(mh.mh_Free == before);
    assert(!allocator_alerts);

    /* A block that is free already */
    {
        UBYTE *a = nommu_AllocMem(64, 0, NULL, &host_sys), *b = nommu_AllocMem(64, 0, NULL, &host_sys);
        nommu_FreeMem(a, 64, NULL, &host_sys);
        nommu_FreeMem(a, 64, NULL, &host_sys);
        assert(allocator_alerts == 1 && last_alert == AN_FreeTwice);
        nommu_FreeMem(b, 64, NULL, &host_sys);
        check(&mh);
    }

    for (int i = 0; i < 60000; i++)
        for (int k = 0; k < 3; k++)
            assert((mixed[k][i] = nommu_AllocMem(64, 0, NULL, &host_sys)));
    t = seconds();
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < 60000; i++)
            nommu_FreeMem(mixed[k][i], 64, NULL, &host_sys);
    t = seconds() - t;
    check(&mh);
    assert(mh.mh_Free == before);
    printf("freeing 3 x 60000 interleaved blocks: %.3f s\n", t);
    /* The list walk took over ten seconds here */
    assert(t < 2);
    free(raw);
    return 0;
}
