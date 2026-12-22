#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER <code@jkn.me>
# Licensed under the AROS Public License (APL) Version 1.1.
"""A burst longer than the posted reads reaches the reader whole."""
from pathlib import Path
import re
import subprocess
import tempfile

here = Path(__file__).resolve().parents[1]
source = (here / 'bwfm_dev.c').read_text(encoding='latin-1')
header = (here / 'bwfm.h').read_text(encoding='latin-1')
part = source[source.index('static struct bwfm_reader *find_reader('):
              source.index('\n}\n', source.index('static BOOL rx_deliver(')) + 3]
give = source[source.index('static void rx_give('):source.index('static void bwfm_pump(void)')]
reader = re.search(r'#define BWFM_MAX_READERS.*?\n};\n', header, re.S).group(0)
prelude = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
typedef int BOOL, LONG; typedef unsigned long ULONG; typedef unsigned short UWORD;
typedef unsigned char UBYTE; typedef void *APTR;
#define TRUE 1
#define FALSE 0
#define ETH_ALEN 6
#define ETH_HLEN 14
#define SANA2IOF_BCAST 1
#define SANA2IOF_MCAST 2
#define SANA2IOF_RAW 4
#define S2ERR_NO_RESOURCES 1
#define S2WERR_BUFF_ERROR 1
#define TR_ADDREQUEST 9
#define BWFM_READ_WAIT 50000
#define LIBBASETYPEPTR void *
#define D(x) ((void)0)
#define AROS_BE2WORD(x) ((UWORD)((x) << 8 | (x) >> 8))
#define CopyMem(s, d, n) memcpy(d, s, n)
struct Node { struct Node *next, *prev; };
struct MinNode { struct Node *next, *prev; };
struct MinList { struct Node *head, *tail, *last; };
struct Message { struct Node mn_Node; }; struct MsgPort { struct MinList mp_MsgList; };
struct IORequest { int x; };
struct IOSana2Req { struct { struct Message io_Message; ULONG io_Flags; int io_Error; } ios2_Req;
    ULONG ios2_PacketType, ios2_DataLength, ios2_WireError; UBYTE ios2_SrcAddr[16], ios2_DstAddr[16]; void *ios2_Data; };
struct Hook { int refuse; };
struct bwfm_opener { struct MinNode node; struct MsgPort read_pending; BOOL (*rx)(APTR, APTR, ULONG); struct Hook *filter; };
struct bwfm_ethhdr { UBYTE h_dest[6], h_source[6]; UWORD h_proto; };
struct bwfm_tracker { struct { ULONG PacketsReceived, BytesReceived, PacketsDropped; } stats; };
struct Task { int x; };
struct timerequest { struct { int io_Command; } tr_node; struct { ULONG tv_secs, tv_micro; } tr_time; };
struct SignalSemaphore { int held; };
@READER@
struct bwfm_unit { struct SignalSemaphore lock; struct MinList openers; struct { ULONG PacketsReceived, UnknownTypesReceived; } stats;
    struct bwfm_reader readers[BWFM_MAX_READERS]; ULONG reader_count; struct Task *rx_waiter; ULONG rx_wait_type, rx_wait_sig; };
static void ObtainSemaphore(struct SignalSemaphore *s) { assert(!s->held); s->held = 1; }
static void ReleaseSemaphore(struct SignalSemaphore *s) { assert(s->held); s->held = 0; }
static void NEWLIST(struct MinList *l) { l->head = (void *)&l->tail; l->tail = NULL; l->last = (void *)&l->head; }
static void AddTail(struct MinList *l, struct Node *n) { n->next = (void *)&l->tail; n->prev = l->last; l->last->next = n; l->last = n; }
static void Remove(struct Node *n) { n->prev->next = n->next; n->next->prev = n->prev; }
#define ForeachNodeSafe(l, n, t) for (n = (void *)(l)->head; ((struct Node *)n)->next && ((t = (void *)((struct Node *)n)->next), 1); n = t)
#define CallHookPkt(h, r, p) (!(h)->refuse)
static struct bwfm_tracker *find_tracker(struct bwfm_unit *u, ULONG t) { (void)u; (void)t; return NULL; }
static struct Task pump; static struct Task *FindTask(void *n) { (void)n; return &pump; }
static ULONG signals; static int timers, waits, replied;
static void Signal(struct Task *t, ULONG s) { assert(t == &pump); signals |= s; }
static ULONG SetSignal(ULONG n, ULONG m) { ULONG o = signals; signals = (signals & ~m) | (n & m); return o; }
static void SendIO(struct IORequest *r) { (void)r; assert(!timers); timers = 1; }
static struct IORequest *CheckIO(struct IORequest *r) { return timers == 2 ? r : NULL; }
static void AbortIO(struct IORequest *r) { (void)r; timers = 2; }
static void WaitIO(struct IORequest *r) { (void)r; assert(timers == 2); timers = 0; }
static ULONG Wait(ULONG m);
static void ReplyMsg(struct Message *m);
'''.replace('@READER@', reader)
checks = r'''
static struct bwfm_unit u; static struct bwfm_opener o; static struct IOSana2Req req[4];
static int gone; static unsigned next;
static BOOL rx(APTR to, APTR from, ULONG n) { (void)to; assert(n == 4); unsigned v; memcpy(&v, from, 4); assert(v == next); next++; return TRUE; }
static void post(struct IOSana2Req *r, ULONG type) {
    r->ios2_PacketType = type; ObtainSemaphore(&u.lock);
    AddTail(&o.read_pending.mp_MsgList, &r->ios2_Req.io_Message.mn_Node); reader_posted(&u, type); ReleaseSemaphore(&u.lock); }
static struct IOSana2Req *done[8]; static int ndone;
static void ReplyMsg(struct Message *m) { replied++; done[ndone++] = (void *)m; }
/* The reader runs while the pump waits; one that is gone lets the time pass. */
static ULONG Wait(ULONG m) {
    ULONG got; waits++; assert(!u.lock.held);
    if (gone) { timers = 2; signals |= 1; } else while (ndone) post(done[--ndone], 0x800);
    got = signals & m; signals &= ~got; assert(got); return got; }
static void frame(UBYTE *b, UWORD type, unsigned v) { memset(b, 0, 18); b[12] = type >> 8; b[13] = type & 255; memcpy(b + 14, &v, 4); }
int main(void) {
    struct timerequest tr; struct Hook h = {1}; UBYTE b[18] __attribute__((aligned(8)));
    NEWLIST(&u.openers); NEWLIST(&o.read_pending.mp_MsgList); o.rx = rx; AddTail(&u.openers, (struct Node *)&o.node);
    /* nobody reads the type: no wait at all */
    frame(b, 0x86dd, 0); rx_give(NULL, &u, b, 18, &tr, 1, 2); assert(!waits && u.stats.UnknownTypesReceived == 1);
    for (int i = 0; i < 4; i++) post(&req[i], 0x800);
    /* 100 frames for 4 requests: all of them, in order */
    for (unsigned i = 0; i < 100; i++) { frame(b, 0x800, i); rx_give(NULL, &u, b, 18, &tr, 1, 2); }
    assert(next == 100 && replied == 100 && u.stats.PacketsReceived == 100 && waits == 24 && !timers);
    /* a refused frame does not wait */
    while (ndone) post(done[--ndone], 0x800);
    o.filter = &h; waits = 0; rx_give(NULL, &u, b, 18, &tr, 1, 2); assert(!waits); o.filter = NULL;
    /* a reader that went away costs one wait, then none, until it reads again */
    for (unsigned i = 100; i < 104; i++) { frame(b, 0x800, i); rx_give(NULL, &u, b, 18, &tr, 1, 2); }
    gone = 1; signals = 0; frame(b, 0x800, 104);
    for (int i = 0; i < 5; i++) rx_give(NULL, &u, b, 18, &tr, 1, 2);
    assert(waits == 1 && next == 104 && !timers && !u.rx_waiter);
    gone = 0; while (ndone) post(done[--ndone], 0x800);
    rx_give(NULL, &u, b, 18, &tr, 1, 2); assert(next == 105 && waits == 1);
    /* without a timer or a signal nothing is held */
    for (unsigned i = 105; i < 108; i++) { frame(b, 0x800, i); rx_give(NULL, &u, b, 18, &tr, 1, 2); }
    rx_give(NULL, &u, b, 18, &tr, 1, 0); assert(waits == 1);
    puts("PASS: a burst waits for its reader, in order; no reader, a refused frame or a reader gone hold nothing up");
    return 0; }
'''
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / 'hold.c'
    exe = Path(d) / 'hold'
    c.write_text(prelude + part + give + checks)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Wno-sign-compare',
                    '-fsanitize=address,undefined', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
