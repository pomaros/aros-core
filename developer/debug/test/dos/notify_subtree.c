/*
 * Copyright (C) 2026 John KNIPPER <code@jkn.me>
 * Licensed under the AROS Public License (APL), Version 1.1.
 * Pass a writable directory on a volume supporting NRF_SUBTREE.
 */
#include <dos/notify.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <string.h>

static struct Message *receive(struct MsgPort *port)
{
    for (unsigned i = 0; i < 100; ++i) {
        struct Message *msg = GetMsg(port);
        if (msg) return msg;
        Delay(1);
    }
    return NULL;
}

static int matches(struct Message *msg, struct NotifyRequest *req, const char *path)
{
    struct NotifySubtreeMessage *event = (struct NotifySubtreeMessage *)msg;
    if (!msg || msg->mn_Length < sizeof(*event) ||
        event->nsm_Message.nm_NReq != req) return 0;
    if (!path) return (event->nsm_Flags & NSMF_RESCAN) && !event->nsm_Length;
    return !event->nsm_Flags && event->nsm_Length == strlen(path) &&
        !memcmp(event->nsm_Name, path, strlen(path) + 1);
}

static int put(const char *path, LONG mode)
{
    BPTR file = Open(path, mode);
    if (!file) return 0;
    int written = Write(file, "x", 1) == 1;
    return Close(file) && written;
}

#define REQUIRE(x) do { if (!(x)) { Printf("SUBTREE FAIL line %ld error %ld\n", \
    (LONG)__LINE__, IoErr()); goto done; } } while (0)

/* Two disjoint parents each need a delivery. Check the classic directory
 * contract and the relative path on each side of a recursive watch. */
static int delivered(struct MsgPort *port, struct NotifyRequest *req,
    int recursive, const char *name)
{
    struct Message *msg = receive(port);
    if (!msg) return 0;
    int ok = recursive ? matches(msg, req, name) :
        msg->mn_Length >= sizeof(struct NotifyMessage) &&
        ((struct NotifyMessage *)msg)->nm_NReq == req;
    ReplyMsg(msg);
    return ok;
}

static int move_between(char *left, char *right, int recursive)
{
    char *dirs[] = { left, right };
    char path[2][256], result[256];
    const char *names[] = { "before", "after" };
    struct NotifyRequest req[2] = {0};
    struct MsgPort *ports[2] = {0};
    BPTR lock = BNULL;
    int active = 0, location = -1, rc = RETURN_FAIL;
    for (int i = 0; i < 2; ++i) {
        strcpy(path[i], dirs[i]);
        REQUIRE(AddPart(path[i], names[i], sizeof(path[i])));
    }
    REQUIRE((lock = CreateDir(path[0])));
    location = 0;
    UnLock(lock);
    lock = Lock(path[0], SHARED_LOCK);
    REQUIRE(lock);
    for (int i = 0; i < 2; ++i) {
        REQUIRE((ports[i] = CreateMsgPort()));
        req[i].nr_Name = (STRPTR)dirs[i];
        req[i].nr_Flags = NRF_SEND_MESSAGE | NRF_WAIT_REPLY |
            (recursive ? NRF_SUBTREE : 0);
        req[i].nr_stuff.nr_Msg.nr_Port = ports[i];
        REQUIRE(StartNotify(&req[i]));
        ++active;
        REQUIRE(!recursive || (req[i].nr_Flags & NRF_SUBTREE_ACTIVE));
    }
    REQUIRE(Rename(path[0], path[1]));
    location = 1;
    for (int i = 0; i < 2; ++i)
        REQUIRE(delivered(ports[i], &req[i], recursive, names[i]));
    REQUIRE(NameFromLock(lock, result, sizeof(result)));
    const char *suffix = "notify-test/new/after";
    REQUIRE(strlen(result) >= strlen(suffix) &&
        !strcmp(result + strlen(result) - strlen(suffix), suffix));
    rc = RETURN_OK;
done:
    while (active) EndNotify(&req[--active]);
    for (int i = 0; i < 2; ++i)
        if (ports[i]) DeleteMsgPort(ports[i]);
    if (lock) UnLock(lock);
    if (location >= 0 && !DeleteFile(path[location])) rc = RETURN_FAIL;
    return rc;
}

int main(int argc, char **argv)
{
    struct NotifyRequest req = {0};
    struct MsgPort *port = NULL;
    struct Message *msg = NULL;
    BPTR root = BNULL, lock = BNULL;
    char tree[256], child[256], renamed[256], path[256], result[256];
    int active = 0, moved = 0, created = 0, have_file = 0, rc = RETURN_FAIL;

    REQUIRE(argc == 2 && strlen(argv[1]) < 200);
    strcpy(tree, argv[1]);
    REQUIRE(AddPart(tree, "notify-test", sizeof(tree)));
    REQUIRE((root = CreateDir(tree)));
    UnLock(root);
    created = 1;
    strcpy(child, tree);
    strcpy(renamed, tree);
    REQUIRE(AddPart(child, "old", sizeof(child)) &&
        AddPart(renamed, "new", sizeof(renamed)));
    REQUIRE((lock = CreateDir(child)));
    created = 2;
    UnLock(lock);
    lock = Lock(child, SHARED_LOCK);
    REQUIRE(lock);
    strcpy(path, child);
    REQUIRE(AddPart(path, "leaf", sizeof(path)));
    REQUIRE(put(path, MODE_NEWFILE));
    have_file = 1;
    REQUIRE((port = CreateMsgPort()));
    req.nr_Name = (STRPTR)tree;
    req.nr_Flags = NRF_SEND_MESSAGE | NRF_WAIT_REPLY | NRF_SUBTREE;
    req.nr_stuff.nr_Msg.nr_Port = port;
    REQUIRE((active = StartNotify(&req)));
    REQUIRE(req.nr_Flags & NRF_SUBTREE_ACTIVE);
    REQUIRE(put(path, MODE_OLDFILE));
    msg = receive(port);
    REQUIRE(matches(msg, &req, "old/leaf"));
    for (int i = 0; i < 32; ++i) REQUIRE(put(path, MODE_OLDFILE));
    struct Message *extra = GetMsg(port);
    if (extra) ReplyMsg(extra);
    REQUIRE(!extra);
    ReplyMsg(msg);
    msg = receive(port);
    REQUIRE(matches(msg, &req, NULL));
    ReplyMsg(msg);
    msg = NULL;
    REQUIRE(Rename(child, renamed));
    moved = 1;
    strcpy(path, renamed);
    REQUIRE(AddPart(path, "leaf", sizeof(path)));
    msg = receive(port);
    REQUIRE(matches(msg, &req, NULL));
    ReplyMsg(msg);
    msg = NULL;
    REQUIRE(NameFromLock(lock, result, sizeof(result)));
    REQUIRE(strlen(result) >= 15 && !strcmp(result + strlen(result) - 15, "notify-test/new"));
    REQUIRE(put(path, MODE_OLDFILE));
    msg = receive(port);
    REQUIRE(matches(msg, &req, "new/leaf"));
    ReplyMsg(msg);
    msg = NULL;
    EndNotify(&req);
    active = 0;
    REQUIRE((root = CreateDir(child)));
    UnLock(root);
    created = 3;
    REQUIRE(move_between(child, renamed, 0) == RETURN_OK);
    REQUIRE(move_between(child, renamed, 1) == RETURN_OK);
    Printf("MOVE PASS\n");
    rc = RETURN_OK;
done:
    if (msg) ReplyMsg(msg);
    if (active) EndNotify(&req);
    if (port) DeleteMsgPort(port);
    if (lock) UnLock(lock);
    if (have_file && !DeleteFile(path)) rc = RETURN_FAIL;
    if (created) {
        if (created == 3 && !DeleteFile(child)) rc = RETURN_FAIL;
        if (created >= 2 && !DeleteFile(moved ? renamed : child)) rc = RETURN_FAIL;
        if (!DeleteFile(tree)) rc = RETURN_FAIL;
    }
    if (rc == RETURN_OK) Printf("SUBTREE PASS\n");
    return rc;
}
