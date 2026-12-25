#!/usr/bin/env python3
# Copyright (C) 2026 John KNIPPER. AROS Public License (APL) Version 1.1.
"""Race another fd.library owner against the production POSIX slot selector."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[5]
source = (root / "compiler/crt/posixc/__fdesc.c").read_text()
selector = source[source.index("int __getfirstfd("):source.index("int __dupfd(")]
start = source.index("if (a==F_DUPFD && hooks->fdh_dup")
legacy = source[start:source.index("break;\n    }\n    retired=",start)]
pre = r"""
#include <assert.h>
#include <limits.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
typedef int BOOL, LONG, fdesc, fd_owner_t;
#define FALSE 0
#define TRUE 1
#define FD_OWNER_NONE 0
#define FD_OWNER_POSIXC 1
#define STDERR_FILENO 2
#define __FD_FIRSTFREE (-2)
#define MEMF_PUBLIC 1
#define MEMF_CLEAR 2
static struct Library {int owner[64], refs[64];} lib;
static struct PosixCIntBase {int slots; fdesc **array; struct Library *registry;} runtime;
static unsigned depth, losers, winner, retains, closes, fail_alloc, fail_registry;
static int reserved, reserved_local, occupied;
#define FD_RESERVED (&reserved)
#define FD_RESERVED_LOCAL (&reserved_local)
static inline BOOL __fd_slot_is_reserved(const fdesc *desc)
{
    return desc == FD_RESERVED || desc == FD_RESERVED_LOCAL;
}
#define __cwd_runtime_base() (&runtime)
#define __fd_space(b) (b)
#define __fdlib_available(b) ((b)->registry!=NULL)
#define FD_LOCK(b) (++depth)
#define FD_UNLOCK(b) do {assert(depth);--depth;} while(0)
#define FD_ARRAY(b) ((b)->array)
#define FD_SLOTS(b) ((b)->slots)
#define __set_errno(b,n) (errno=(n))
#define close(i) (++closes)
#define AllocVec(n,f) (fail_alloc?NULL:calloc(1,n))
#define CopyMem(s,d,n) memcpy(d,s,n)
#define FreeVec(p) free(p)
#define FD_GetOwner(n) (FDBase->owner[n])
#define FD_Retain(n,o) (++retains,++FDBase->refs[n],0)
#define FD_Reserve(n,o,data) reserve(FDBase,n,o)
#define FD_Check(n) check(FDBase,n)
static int check(struct Library *l,int n) {
    assert(depth && n>=0 && n<64);
    if(l->owner[n])return EBUSY;
    /* Another namespace reserves this slot just after a successful check. */
    if(losers){--losers;l->owner[n]=winner;l->refs[n]=1;}
    return 0;
}
static int reserve(struct Library *l,int n,int owner) {
    assert(depth && n>=0 && n<64);
    if(fail_registry)return ENOMEM;
    if(l->owner[n])return EBUSY;
    l->owner[n]=owner;l->refs[n]=1;return 0;
}
"""
post = r"""
/* The old socket owner only accepts an exact number. */
#define F_DUPFD 1
#define FD_OWNER_BSDSOCKET 2
static int socket_dup(void *data,int fd,int target,LONG *error) {
    assert(!depth && data==&lib && fd==1);
    if(lib.owner[target]){*error=EBUSY;return -1;}
    lib.owner[target]=FD_OWNER_BSDSOCKET;
    return 0;
}
static int legacy_dup(unsigned b,int owner,LONG *error) {
    struct {void *data;int owner;} lease={&lib,owner};
    struct dispatch {int (*fdh_dup)(void *,int,int,LONG *);} h={socket_dup}, *hooks=&h;
    int a=F_DUPFD,fd=1,result=-1;
    LEGACY_DUP
    return result;
}
static void reset(void) {
    assert(!depth && !closes);
    free(runtime.array);memset(&lib,0,sizeof lib);
    runtime=(struct PosixCIntBase){4,calloc(4,sizeof(fdesc *)),&lib};
    for(int i=0;i<3;i++)runtime.array[i]=&occupied;
    winner=2;losers=retains=fail_alloc=fail_registry=0;
}
int main(void) {
    LONG error=0;
    reset();losers=2;
    assert(legacy_dup(3,FD_OWNER_BSDSOCKET,&error)==5 && !error);
    reset();losers=1;
    assert(legacy_dup(3,4,&error)==-1 && error==EBUSY);
    reset();assert(legacy_dup((unsigned)-1,FD_OWNER_BSDSOCKET,&error)==-1 && error==EINVAL);
    reset();losers=2;
    assert(__getfdslot(__FD_FIRSTFREE)==5);
    assert(!retains && lib.refs[3]==1 && lib.refs[4]==1 && lib.refs[5]==1);
    assert(!runtime.array[3] && !runtime.array[4] && runtime.array[5]==FD_RESERVED);
    reset();winner=FD_OWNER_POSIXC;losers=1;
    assert(__getfreefdslot(8)==9 && !retains && lib.refs[8]==1 && lib.refs[9]==1);
    reset();lib.owner[3]=FD_OWNER_POSIXC;lib.refs[3]=1;
    assert(__getfdslot(3)==3 && retains==1 && lib.refs[3]==2);
    reset();lib.owner[3]=2;lib.refs[3]=1;
    assert(__getfdslot(3)==3 && !retains && lib.owner[3]==2 && lib.refs[3]==1);
    assert(runtime.array[3]==FD_RESERVED_LOCAL);
    /* Another task of the program is opening the number. */
    assert(__getfdslot(3)==-1 && errno==EBUSY && !retains && lib.refs[3]==1);
    runtime.array[3]=FD_RESERVED;
    assert(__getfdslot(3)==-1 && errno==EBUSY);
    reset();runtime.array[1]=NULL;
    assert(__getfdslot(__FD_FIRSTFREE)==1 && !lib.refs[1]);
    reset();runtime.registry=NULL;
    assert(__getfreefdslot(3)==3 && !lib.refs[3]);
    reset();fail_registry=1;
    assert(__getfreefdslot(3)==-1 && errno==ENOMEM && !runtime.array[3]);
    reset();losers=1;fail_alloc=1;
    assert(__getfreefdslot(3)==-1 && errno==ENOMEM && !lib.refs[4] && !runtime.array[3]);
    reset();assert(__getfreefdslot(INT_MAX)==-1 && errno==EMFILE);
    assert(__getfreefdslot(-1)==-1 && errno==EINVAL);
    reset();free(runtime.array);
    puts("PASS first-free registry race, exact retention, local number, local stdio, rollback");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)/"selector.c"
    path.write_text(pre + selector + post.replace("LEGACY_DUP",legacy))
    exe = path.with_suffix("")
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", path, "-o", exe], check=True)
    subprocess.run([exe], cwd=tmp, check=True)
