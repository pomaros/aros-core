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
    rc = RETURN_OK;
done:
    if (msg) ReplyMsg(msg);
    if (active) EndNotify(&req);
    if (port) DeleteMsgPort(port);
    if (lock) UnLock(lock);
    if (have_file && !DeleteFile(path)) rc = RETURN_FAIL;
    if (created) {
        if (created == 2 && !DeleteFile(moved ? renamed : child)) rc = RETURN_FAIL;
        if (!DeleteFile(tree)) rc = RETURN_FAIL;
    }
    if (rc == RETURN_OK) Printf("SUBTREE PASS\n");
    return rc;
}
