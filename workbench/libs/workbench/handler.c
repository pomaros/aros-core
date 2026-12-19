/*
    Copyright (C) 1995-2020, The AROS Development Team. All rights reserved.

    The Workbench Handler process and associated functions.
*/

#include <aros/debug.h>

#include <exec/ports.h>
#include <utility/hooks.h>
#include <dos/dosextens.h>

#include <proto/alib.h>
#include <proto/intuition.h>
#include <proto/workbench.h>
#include <proto/utility.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include <workbench/workbench.h>
#include <workbench/startup.h>
#include <proto/task.h>
#include <resources/task_refusal.h>
#include <dos/dostags.h>
#include <intuition/intuition.h>

#include "workbench_intern.h"
#include "support.h"
#include "support_messages.h"
#include "handler.h"
#include "handler_support.h"
#include "tile.h"

struct HandlerContext
{
    /* Ports and signals ---------------------------------------------------*/
    struct MsgPort *hc_CommandPort;        /* Command messages from the library */
    ULONG           hc_CommandSignal;      /* Signal bit field for the above */
    struct MsgPort *hc_StartupReplyPort;   /* Replies to startup messages */
    ULONG           hc_StartupReplySignal; /* Signal bit field for the above */
    struct MsgPort *hc_RelayReplyPort;     /* Replies to messages sent to the workbench application */
    ULONG           hc_RelayReplySignal;   /* Signal bit field for the above */
    struct MsgPort *hc_IntuitionPort;      /* Messages from Intuition */
    ULONG           hc_IntuitionSignal;    /* Signal bit field for the above */
    
    ULONG           hc_Signals;            /* Mask from all signals above */
    struct List    hc_HeldRelayMsgs;        /* Relay messages stored here if no workbench application is available */
};


/*** Prototypes *************************************************************/
static BOOL __Initialize_WB(struct HandlerContext *hc, struct WorkbenchBase *WorkbenchBase);
static VOID __Deinitialize_WB(struct HandlerContext *hc, struct WorkbenchBase *WorkbenchBase);

static VOID __HandleLaunch_WB(struct WBCommandMessage *message, struct HandlerContext *hc, struct WorkbenchBase *WorkbenchBase);
static VOID __HandleRelay_WB(struct WBCommandMessage *message, struct HandlerContext *hc, struct WorkbenchBase *WorkbenchBase);
static VOID __HandleIntuition_WB(struct IntuiMessage *message, struct HandlerContext *hc, struct WorkbenchBase *WorkbenchBase);

/*** Macros *****************************************************************/
#define Initialize()             (__Initialize_WB(hc, WorkbenchBase))
#define Deinitialize()           (__Deinitialize_WB(hc, WorkbenchBase))

#define HandleLaunch(message)    (__HandleLaunch_WB((message), hc, WorkbenchBase))
#define HandleRelay(message)     (__HandleRelay_WB((message), hc, WorkbenchBase))
#define HandleIntuition(message) (__HandleIntuition_WB((message), hc, WorkbenchBase))

/*** Entry point ************************************************************/
AROS_UFH3
(
    LONG, WorkbenchHandler,
    AROS_UFHA(STRPTR,            args,       A0),
    AROS_UFHA(ULONG,             argsLength, D0),
    AROS_UFHA(struct ExecBase *, SysBase,    A6)
)
{
    AROS_USERFUNC_INIT
    
    struct WorkbenchBase  *WorkbenchBase = FindTask(NULL)->tc_UserData;
    struct HandlerContext  context       = { 0 };
    struct HandlerContext *hc            = &context;
    BOOL                   running       = TRUE;
    
    SetConsoleTask(NULL);
    /*-- Initialization ----------------------------------------------------*/
    if (!Initialize()) return 20; // FIXME: report error to user somehow. displaybeep? alert?
    
    /*-- Event loop --------------------------------------------------------*/
    D(bug("[WBLIB] WorkbenchHandler: entering event loop\n"));
    
    while (running)
    {
        ULONG signals = Wait(hc->hc_Signals);
        
        D(bug("[WBLIB] WorkbenchHandler: Got message(s)...\n"));
        
        /*== Messages from the library =====================================*/
        if (signals & hc->hc_CommandSignal)
        {
            struct WBCommandMessage *message;
            
            D(bug("[WBLIB] WorkbenchHandler: Got message(s) at command port\n"));
            
            while ((message = WBCM(GetMsg(hc->hc_CommandPort))) != NULL)
            {
                /* Handle the message */
                switch (message->wbcm_Type)
                {
                    case WBCM_TYPE_LAUNCH:
                        D(bug("[WBLIB] WorkbenchHandler: Got WBCM_Launch message\n"));
                        HandleLaunch(message);
                        break;
                        
                    case WBCM_TYPE_RELAY:
                        D(bug("[WBLIB] WorkbenchHandler: Got WBCM_Relay message\n"));
                        HandleRelay(message);
                        break;
                }
                
                /* Deallocate the message */
                DestroyWBCM(message);
            }
        }
        
        /*== Message replies from started WB programs ======================*/
        if (signals & hc->hc_StartupReplySignal)
        {
            struct WBStartup *message;
            
            D(bug("[WBLIB] WorkbenchHandler: Got message(s) at startup reply port\n"));
            
            while ((message = WBS(GetMsg(hc->hc_StartupReplyPort))) != NULL)
            {
                if (message->sm_Message.mn_Node.ln_Type == NT_REPLYMSG)
                {
                    D(bug("[WBLIB] WorkbenchHandler: Deallocating WBStartup message and arguments\n"));
                    DestroyWBS(message);
                }
                else
                {
                    /*
                        Eh, we should only get replies here. Just reply the
                        message and hope the sender will fail gracefully.
                    */
                    ReplyMsg((struct Message *) message);
                }
            }
        }
        
        /*== Message replies from the workbench application ================*/
        if (signals & hc->hc_RelayReplySignal)
        {
            struct WBHandlerMessage *message;
            
            D(bug("[WBLIB] WorkbenchHandler: Got message(s) at relay reply port\n"));
            
            while ((message = WBHM(GetMsg(hc->hc_RelayReplyPort))) != NULL)
            {
                if (message->wbhm_Message.mn_Node.ln_Type == NT_REPLYMSG)
                {
                    D(bug("[WBLIB] WorkbenchHandler: Deallocating WBHandlerMessage\n"));
                    if (message->wbhm_Type == WBHM_TYPE_HIDE)
                    {
                        struct IntWBHandlerMessage *iwbhm = (struct IntWBHandlerMessage *)message;
                            
                        D(bug("[WBLIB] WorkbenchHandler: Replying IntuiMessage because Type = "
                          "WBHM_TYPE_HIDE\n"));
                        ReplyMsg((struct Message *)iwbhm->iwbhm_Data.Hide.imsg);
                    }
                    if (message->wbhm_Type == WBHM_TYPE_TILES)
                    {
                        WBTileRefreshDone(WorkbenchBase);
                    }
                    DestroyWBHM(message);
                }
                else
                {
                    /* FIXME: comment ;-) */
                    ReplyMsg((struct Message *) message);
                }
            }
            
        }
        
        /*== Messages from Intuition =======================================*/
        if (signals & hc->hc_IntuitionSignal)
        {
            struct IntuiMessage *message;
            
            D(bug("[WBLIB] WorkbenchHandler: Got message(s) at intuition port\n"));
            
            while ((message = (struct IntuiMessage *) GetMsg(hc->hc_IntuitionPort)))
            {
                HandleIntuition(message); /* takes care of replying */
            }
        }
    }
    
    //FIXME: shutdown not properly implemented
    
    Deinitialize();
    
    return 0;

    AROS_USERFUNC_EXIT
}


static BOOL __Initialize_WB
(
    struct HandlerContext *hc, struct WorkbenchBase *WorkbenchBase
)
{
    /* Create message ports ------------------------------------------------*/
    if
    (
           (hc->hc_StartupReplyPort   = CreateMsgPort()) != NULL
        && (hc->hc_RelayReplyPort = CreateMsgPort()) != NULL
        && (hc->hc_IntuitionPort      = CreateMsgPort()) != NULL
    )
    {
        NewList(&hc->hc_HeldRelayMsgs);

        /* Store command port ----------------------------------------------*/
        hc->hc_CommandPort   = &(WorkbenchBase->wb_HandlerPort);
        
        /* Calculate and store signal flags --------------------------------*/
        hc->hc_CommandSignal      = 1UL << hc->hc_CommandPort->mp_SigBit;
        hc->hc_StartupReplySignal = 1UL << hc->hc_StartupReplyPort->mp_SigBit;
        hc->hc_RelayReplySignal   = 1UL << hc->hc_RelayReplyPort->mp_SigBit;
        hc->hc_IntuitionSignal    = 1UL << hc->hc_IntuitionPort->mp_SigBit;
        
        hc->hc_Signals = hc->hc_CommandSignal
                       | hc->hc_StartupReplySignal
                       | hc->hc_RelayReplySignal
                       | hc->hc_IntuitionSignal;
                       
        /* We're now ready to accept messages ------------------------------*/
        WorkbenchBase->wb_HandlerPort.mp_SigTask = FindTask(NULL);
        WorkbenchBase->wb_HandlerPort.mp_Flags   = PA_SIGNAL;
        
        /* Make sure to process messages that arrived before we were ready -*/
        Signal(FindTask(NULL), SIGBREAKF_CTRL_F);
        
        /* Register ourselves with Intuition -------------------------------*/
        AlohaWorkbench(hc->hc_IntuitionPort);
        
        return TRUE;
    }
    else
    {
        Deinitialize();
        
        return FALSE;
    }
}

static VOID __Deinitialize_WB
(
    struct HandlerContext *hc, struct WorkbenchBase *WorkbenchBase
)
{
    /* Unregister ourselves with Intuition ---------------------------------*/
    AlohaWorkbench(NULL);
    
    /* We no longer accept messages ----------------------------------------*/
    WorkbenchBase->wb_HandlerPort.mp_Flags   = PA_IGNORE;
    WorkbenchBase->wb_HandlerPort.mp_SigTask = NULL;
    
    /* Deallocate message ports --------------------------------------------*/
    // FIXME: should we get & deallocate all queued messages?
    if (hc->hc_IntuitionPort != NULL)    DeleteMsgPort(hc->hc_IntuitionPort);
    if (hc->hc_RelayReplyPort != NULL)   DeleteMsgPort(hc->hc_RelayReplyPort);
    if (hc->hc_StartupReplyPort != NULL) DeleteMsgPort(hc->hc_StartupReplyPort);
}

/*
 * Telling the user why a program did not start.
 *
 * A program started from an icon has no console. When its file cannot be
 * loaded, or when it ends in failure right after its start, nothing would
 * show: the icon is clicked and nothing happens. Both cases put up a
 * requester with the reason, taken from the DOS error and from what the
 * system refused to the program (resources/task_refusal.h).
 */

/* A program that fails within this time did not start, for its user. */
#define LAUNCH_FAILED_TICKS (15 * TICKS_PER_SECOND)

struct LaunchReport                 /* owned by the process that shows it */
{
    struct WorkbenchBase   *lr_Base;
    ULONG                   lr_Used;
    TEXT                    lr_Text[700];
};

struct LaunchWatch                  /* NP_ExitData of a started program */
{
    struct WorkbenchBase   *lw_Base;
    struct DateStamp        lw_Started;
    TEXT                    lw_Name[108];
};

static void launch_put(struct LaunchReport *report, CONST_STRPTR text)
{
    for (; *text && report->lr_Used + 1 < sizeof(report->lr_Text); text++)
        report->lr_Text[report->lr_Used++] = *text;
    report->lr_Text[report->lr_Used] = 0;
}

/* A requester does not wrap its text: break the lines of the report from
 * start onwards at a width that fits a small screen. */
#define LAUNCH_REPORT_WIDTH 64

static void launch_wrap(struct LaunchReport *report, ULONG start)
{
    ULONG i, line = start, space = 0;

    for (i = start; i < report->lr_Used; i++)
    {
        if (report->lr_Text[i] == '\n')
        {
            line = i + 1;
            space = 0;
        }
        else if (report->lr_Text[i] == ' ')
            space = i;
        if (i - line >= LAUNCH_REPORT_WIDTH && space > line)
        {
            report->lr_Text[space] = '\n';
            line = space + 1;
            space = 0;
        }
    }
}

static void launch_put_number(struct LaunchReport *report, LONG value)
{
    TEXT digits[12];
    ULONG i = sizeof(digits), magnitude = value < 0 ? -(ULONG)value : (ULONG)value;

    digits[--i] = 0;
    do
    {
        digits[--i] = '0' + magnitude % 10;
        magnitude /= 10;
    } while (magnitude);
    if (value < 0)
        digits[--i] = '-';
    launch_put(report, &digits[i]);
}

static APTR launch_refusals(void)
{
    APTR TaskResBase = OpenResource("task.resource");

    return (TaskResBase && ((struct Library *)TaskResBase)->lib_Version >= 3) ? TaskResBase : NULL;
}

/* Adds the last thing the system refused to the calling process, as a
 * sentence of its own. FALSE when it was refused nothing. */
static BOOL launch_put_refusal(struct LaunchReport *report)
{
    APTR TaskResBase = launch_refusals();
    struct TaskRefusal refusals[TASK_REFUSAL_COUNT];
    ULONG count, start;

    if (!TaskResBase)
        return FALSE;
    count = ReadTaskRefusals(refusals, TASK_REFUSAL_COUNT, TRRF_CLEAR);
    if (count > TASK_REFUSAL_COUNT)
        count = TASK_REFUSAL_COUNT;
    if (!count)
        return FALSE;

    launch_put(report, "\n");
    start = report->lr_Used;
    report->lr_Used += DescribeTaskRefusal(&refusals[count - 1], &report->lr_Text[start],
                                           sizeof(report->lr_Text) - start - 2);
    if (report->lr_Used > sizeof(report->lr_Text) - 3)
        report->lr_Used = sizeof(report->lr_Text) - 3;
    if (report->lr_Text[start] >= 'a' && report->lr_Text[start] <= 'z')
        report->lr_Text[start] -= 'a' - 'A';
    launch_put(report, ".");

    return TRUE;
}

static struct LaunchReport *launch_report(CONST_STRPTR name, struct WorkbenchBase *WorkbenchBase)
{
    struct LaunchReport *report = AllocVec(sizeof(struct LaunchReport), MEMF_ANY);

    if (report)
    {
        report->lr_Base = WorkbenchBase;
        report->lr_Used = 0;
        report->lr_Text[0] = 0;
        launch_put(report, "\"");
        launch_put(report, name);
        launch_put(report, "\" ");
    }

    return report;
}

static void launch_show_entry(void)
{
    struct LaunchReport *report = FindTask(NULL)->tc_UserData;
    struct WorkbenchBase *WorkbenchBase = report->lr_Base;
    struct EasyStruct es =
    {
        sizeof(struct EasyStruct), 0, "Program not started", "%s", "OK"
    };

    EasyRequest(NULL, &es, NULL, (IPTR)report->lr_Text);
    FreeVec(report);
}

/* The requester waits for the user in a process of its own: neither the
 * handler nor an exiting program may block on it. Takes the report over. */
static void launch_show(struct LaunchReport *report, struct WorkbenchBase *WorkbenchBase)
{
    const struct TagItem tags[] =
    {
        {NP_Entry,      (IPTR)launch_show_entry         },
        {NP_Name,       (IPTR)"Workbench launch report" },
        {NP_UserData,   (IPTR)report                    },
        {NP_StackSize,  32768                           },
        {NP_Input,      (IPTR)BNULL                     },
        {NP_Output,     (IPTR)BNULL                     },
        {NP_CurrentDir, (IPTR)BNULL                     },
        {NP_HomeDir,    (IPTR)BNULL                     },
        {TAG_DONE,      0                               }
    };

    launch_wrap(report, 0);
    if (!CreateNewProc(tags))
        FreeVec(report);
}

/* The program could not be loaded or started: error is the DOS error. */
static void launch_failed(CONST_STRPTR name, LONG error, struct WorkbenchBase *WorkbenchBase)
{
    struct LaunchReport *report = launch_report(name, WorkbenchBase);
    TEXT fault[96];

    if (!report)
        return;
    launch_put(report, "could not be started");
    if (error && Fault(error, NULL, fault, sizeof(fault)) > 0)
    {
        launch_put(report, ": ");
        launch_put(report, fault);
    }
    launch_put(report, ".");
    launch_put_refusal(report);
    launch_show(report, WorkbenchBase);
}

/* Runs on the program's process when its entry has returned. */
#if defined(__mc68000__) || defined(__m68k__)
static void launch_exited(IPTR data, IPTR result)
#else
static void launch_exited(IPTR result, IPTR data)
#endif
{
    struct LaunchWatch *watch = (struct LaunchWatch *)data;
    struct WorkbenchBase *WorkbenchBase = watch->lw_Base;
    struct LaunchReport *report;
    struct DateStamp now;
    LONG code = (LONG)result, ticks;

    DateStamp(&now);
    ticks = (now.ds_Days - watch->lw_Started.ds_Days) * (24 * 60 * 60 * TICKS_PER_SECOND)
          + (now.ds_Minute - watch->lw_Started.ds_Minute) * (60 * TICKS_PER_SECOND)
          + (now.ds_Tick - watch->lw_Started.ds_Tick);

    if (code >= RETURN_ERROR && ticks >= 0 && ticks < LAUNCH_FAILED_TICKS
        && (report = launch_report(watch->lw_Name, WorkbenchBase)) != NULL)
    {
        launch_put(report, "stopped right after it started, with return code ");
        launch_put_number(report, code);
        launch_put(report, ".");
        if (!launch_put_refusal(report))
            launch_put(report, "\nIt gave no reason. Started from a Shell, it may print one.");
        launch_show(report, WorkbenchBase);
    }

    FreeVec(watch);
}

static VOID __HandleLaunch_WB
(
    struct WBCommandMessage *message,
    struct HandlerContext *hc, struct WorkbenchBase *WorkbenchBase
)
{
    struct WBStartup *startup = message->wbcm_Data.Launch.Startup;
    struct TagItem *msgTags = (struct TagItem *)message->wbcm_Tags;
    struct TagItem *foundTag = NULL;

    STRPTR            name    = startup->sm_ArgList[0].wa_Name;
    BPTR              lock    = startup->sm_ArgList[0].wa_Lock;
    BPTR              home;
    BPTR              cd;
    IPTR              stacksize = WorkbenchBase->wb_DefaultStackSize;
    LONG              priority = 0;
    LONG              error = 0;
    struct Process   *process;
    struct LaunchWatch *watch = NULL;

    D(bug("[WBLIB] __HandleLaunch_WB('%s')\n", name));

    if (msgTags)
    {
        foundTag = FindTagItem(NP_StackSize, msgTags);
        if (foundTag != NULL)
        {
            stacksize = foundTag->ti_Data;
        }

        foundTag = FindTagItem(NP_Priority, msgTags);
        if (foundTag != NULL)
        {
            priority = foundTag->ti_Data;
        }

        FreeTagItems(msgTags);
    }

    /* Change directory to where the program resides */
    cd = CurrentDir(startup->sm_ArgList[0].wa_Lock);
    
    /* Load the program from disk */
    if (startup->sm_Segment == BNULL)
    {
        /* What the loader refuses from here on is about this file. */
        APTR TaskResBase = launch_refusals();

        if (TaskResBase)
            ReadTaskRefusals(NULL, 0, TRRF_CLEAR);
        startup->sm_Segment = LoadSeg(name);
    }
    if (startup->sm_Segment == BNULL)
    {
        error = IoErr();
        goto error;
    }
    
    /* Duplicate lock for NP_HomeDir */
    home = DupLock(lock);
    if (home == BNULL)
    {
        error = IoErr();
        goto error;
    }

    /* Lets the program's own process report a failed start. Without it the
       program still runs. */
    watch = AllocVec(sizeof(struct LaunchWatch), MEMF_ANY);
    if (watch)
    {
        ULONG i;

        watch->lw_Base = WorkbenchBase;
        DateStamp(&watch->lw_Started);
        for (i = 0; i < sizeof(watch->lw_Name) - 1 && name[i]; i++)
            watch->lw_Name[i] = name[i];
        watch->lw_Name[i] = 0;
    }

    const struct TagItem tags[]=
    {
        {NP_Seglist,    (IPTR)startup->sm_Segment       },
        {NP_Name,       (IPTR)name                      },
        {NP_HomeDir,    (IPTR)home                      },
        {NP_StackSize,  stacksize                       },
        {NP_Priority,   priority                        },
        {NP_Input,      (IPTR)BNULL                     },
        {NP_Output,     (IPTR)BNULL                     },
        {NP_CurrentDir, (IPTR)BNULL                     },
        {watch ? NP_ExitCode : TAG_IGNORE, (IPTR)launch_exited },
        {watch ? NP_ExitData : TAG_IGNORE, (IPTR)watch  },
        {TAG_DONE,      0                               }
    };

    D(bug("[WBLIB] __HandleLaunch_WB: Starting '%s' with %d stack\n", tags[1].ti_Data, tags[3].ti_Data));
    
    /* Launch the program */
    process = CreateNewProc(tags);
    
    if (process != NULL)
    {
        D(bug("[WBLIB] __HandleLaunch_WB: Process created successfully @ %p\n", process));
        
        /* Setup startup message */
        startup->sm_Process              = &process->pr_MsgPort;
        startup->sm_Message.mn_ReplyPort = hc->hc_StartupReplyPort;
        
        /* Send startup message to program */
        PutMsg(startup->sm_Process, (struct Message *) startup);
    }
    else
    {
        launch_failed(name, IoErr(), WorkbenchBase);
        FreeVec(watch);
    }
    
    goto done;
    
error:
    launch_failed(name, error, WorkbenchBase);
    D(bug("[WBLIB] __HandleLaunch_WB: Failed to launch program. Deallocating resources.\n"));
    if (startup->sm_Segment != BNULL) UnLoadSeg(startup->sm_Segment);
    DestroyWBS(startup);
    
done:
    /* Restore current directory */
    CurrentDir(cd);
}

static VOID __HandleRelay_WB
(
    struct WBCommandMessage *message,
    struct HandlerContext *hc, struct WorkbenchBase *WorkbenchBase
)
{
    struct WBHandlerMessage *relaymsg = message->wbcm_Data.Relay.Message;
    
    D(bug("[WBLIB] __HandleRelay_WB: Relaying message to workbench application\n"));
    relaymsg->wbhm_Message.mn_ReplyPort = hc->hc_RelayReplyPort;

    if (WorkbenchBase->wb_WorkbenchPort)
    {
        D(bug("[WBLIB] __HandleRelay_WB: destination port %p\n", WorkbenchBase->wb_WorkbenchPort));
        PutMsg(WorkbenchBase->wb_WorkbenchPort, (struct Message *) relaymsg);

        /* Send held messages */
        if (!IsListEmpty(&hc->hc_HeldRelayMsgs))
            while((relaymsg = (struct WBHandlerMessage *)RemHead(&hc->hc_HeldRelayMsgs)) != NULL)
                PutMsg(WorkbenchBase->wb_WorkbenchPort, (struct Message *) relaymsg);
    }
    else
    {
        D(bug("[WBLIB] __HandleRelay_WB: destination port not available, keeping the message\n"));
        AddTail(&hc->hc_HeldRelayMsgs, (struct Node *)relaymsg);
    }
}

static void __HandleIntuition_WB
(
    struct IntuiMessage *message,
    struct HandlerContext *hc, struct WorkbenchBase *WorkbenchBase
)
{
    struct IntWBHandlerMessage *iwbhm;
    
    if (message->Class == IDCMP_WBENCHMESSAGE)
    {
        switch (message->Code)
        {
            case WBENCHOPEN:
D(bug("[WBLIB] __HandleIntuition_WB: WBENCHOPEN\n"));
                iwbhm = CreateIWBHM(WBHM_TYPE_SHOW, hc->hc_RelayReplyPort);
                break;
            case WBENCHCLOSE:
D(bug("[WBLIB] __HandleIntuition_WB: WBENCHCLOSE\n"));
                iwbhm = CreateIWBHM(WBHM_TYPE_HIDE, hc->hc_RelayReplyPort);
                iwbhm->iwbhm_Data.Hide.imsg = message;
                break;
            default:
                iwbhm = NULL;
                break;
        }
        
        if ((iwbhm != NULL) && (WorkbenchBase->wb_WorkbenchPort != NULL))
        {
D(bug("[WBLIB] __HandleIntuition_WB: Forwarding message to Workbench port @ %p\n", WorkbenchBase->wb_WorkbenchPort));
            PutMsg(WorkbenchBase->wb_WorkbenchPort, (struct Message *)iwbhm);
        
            /* Don't reply immediately if we're asked to close the WB,
               we'll do it when handling replied message, so that the WB
               will have a chance to close its windows.  */
            if (message->Code == WBENCHCLOSE)
                return;
        }
    }
    
    ReplyMsg((struct Message *) message);
}
