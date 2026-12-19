/*
    Copyright (C) 2025-2026, The AROS Development Team. All rights reserved

    Desc:  xHCI chipset driver shared scheduling helper routines
*/


#include <aros/config.h>
#include <proto/exec.h>
#include <proto/poseidon.h>

#include <devices/usb_hub.h>
#include <exec/memory.h>

#include "uhwcmd.h"
#include "xhci_schedule.h"

#ifdef base
#undef base
#endif
#define base (hc->hc_Device)
#if defined(AROS_USE_LOGRES)
#ifdef LogHandle
#undef LogHandle
#endif
#ifdef LogResBase
#undef LogResBase
#endif
#define LogHandle (hc->hc_LogRHandle)
#define LogResBase (base->hd_LogResBase)
#endif

UBYTE xhciEndpointIDFromIndex(UWORD wIndex)
{
    UBYTE epid;
    UBYTE endpoint = (wIndex & 0x0f);

    if(endpoint == 0)
        return 0;

    epid = endpoint << 1;
    if(wIndex & 0x80)
        epid |= 0x01;

    return epid;
}


/* The data in a bounce allocation starts at its first aligned address */
static BOOL xhciObtainHWEndpoint(struct PCIController *hc, struct IOUsbHWReq *ioreq,
                                 struct List *ownerList, ULONG txtype, BOOL allowEp0AutoCreate,
                                 struct timerequest *timerreq,
                                 struct pciusbXHCIDevice **devCtxOut, ULONG *txepOut)
{
    struct pciusbXHCIDevice *devCtx = NULL;
    ULONG txep;
    BOOL autoCreated = FALSE;
    const BOOL lockCreate = allowEp0AutoCreate &&
                            (ioreq->iouh_DevAddr == 0) && (ioreq->iouh_Endpoint == 0);

    (void)ownerList;

    /* The port task may be creating this context right now; don't make a second one */
    if(lockCreate)
        ObtainSemaphore(&xhciGetHCPrivate(hc)->xhc_DevLock);

    /*
     * DevAddr 0 is ambiguous when multiple devices are in the Default state.
     * Prefer the roothub-port + route-string mapping provided by Poseidon.
     */
    if((ioreq->iouh_DevAddr == 0) && ioreq->iouh_RootPort) {
        devCtx = xhciFindRouteDevice(hc,
                                     ioreq->iouh_RouteString,
                                     (UWORD)(ioreq->iouh_RootPort - 1));
    }
    if(!devCtx)
        devCtx = xhciFindDeviceCtx(hc, ioreq->iouh_DevAddr);

    pciusbXHCIDebugV("xHCI", DEBUGCOLOR_SET "Device context for addr %u = 0x%p" DEBUGCOLOR_RESET" \n", ioreq->iouh_DevAddr,
                     devCtx);
    if(devCtx) {
        pciusbXHCIDebugV("xHCI", DEBUGCOLOR_SET "    slot=%d rootport=%d" DEBUGCOLOR_RESET" \n", devCtx->dc_SlotID,
                         devCtx->dc_RootPort);
        pciusbXHCIDebugV("xHCI", DEBUGCOLOR_SET "    ioreq rootport=%d" DEBUGCOLOR_RESET" \n", ioreq->iouh_RootPort);
    }

    if((!devCtx) && allowEp0AutoCreate &&
            (ioreq->iouh_DevAddr == 0) && (ioreq->iouh_Endpoint == 0)) {
        devCtx = xhciObtainDeviceCtx(hc, ioreq, TRUE, timerreq);
        if(devCtx)
            autoCreated = TRUE;
    }

    if(lockCreate)
        ReleaseSemaphore(&xhciGetHCPrivate(hc)->xhc_DevLock);

    if(!devCtx) {
        pciusbWarn("xHCI",
                   DEBUGWARNCOLOR_SET "xHCI: No device attached for DevAddr=%u, EP=%u" DEBUGCOLOR_RESET" \n",
                   ioreq->iouh_DevAddr, ioreq->iouh_Endpoint);
        ioreq->iouh_Req.io_Error = UHIOERR_HOSTERROR;
        return FALSE;
    }

    txep = xhciEndpointID(ioreq->iouh_Endpoint, (ioreq->iouh_Dir == UHDIR_IN) ? 1 : 0);

    if((txep == xhciEndpointID(0, 0)) && allowEp0AutoCreate) {
        if(!devCtx->dc_EPAllocs[txep].dmaa_Ptr) {
            if(ioreq->iouh_MaxPktSize == 0) {
                ioreq->iouh_Req.io_Error = UHIOERR_BADPARAMS;
                pciusbWarn("xHCI",
                           DEBUGWARNCOLOR_SET "xHCI: missing EP0 MaxPktSize from stack" DEBUGCOLOR_RESET" \n");
                return FALSE;
            }
            ULONG initep = xhciInitEP(hc, devCtx,
                                      ioreq,
                                      0, 0,
                                      txtype,
                                      ioreq->iouh_MaxPktSize,
                                      ioreq->iouh_Interval,
                                      ioreq->iouh_Flags);

            if((initep == 0) || !devCtx->dc_EPAllocs[txep].dmaa_Ptr) {
                ioreq->iouh_Req.io_Error = UHIOERR_HOSTERROR;

                pciusbXHCIDebugV("xHCI",
                                 "Leaving %s early: failed to initialise EP0\n",
                                 __func__);
                return FALSE;
            }

            LONG cc = xhciCmdEndpointConfigure(hc, devCtx->dc_SlotID, devCtx->dc_IN.dmaa_Ptr,
                                               timerreq);
            if(cc != TRB_CC_SUCCESS) {
                ioreq->iouh_Req.io_Error = UHIOERR_HOSTERROR;

                pciusbXHCIDebugV("xHCI",
                                 "Leaving %s early: EP0 configure failed (cc=%ld)\n",
                                 __func__, (LONG)cc);
                return FALSE;
            }
        } else if(!xhciUpdateEP0MaxPacket(hc, devCtx, ioreq, timerreq)) {
            /*
             * Enumeration learns the real bMaxPacketSize0 between two control
             * transfers, and this is the only path every transfer takes -
             * xhciPrepareEndpoint is called once per endpoint by the stack, and
             * never for EP0 while a device is still being enumerated.
             */
            ioreq->iouh_Req.io_Error = UHIOERR_HOSTERROR;

            pciusbXHCIDebugV("xHCI",
                             "Leaving %s early: EP0 max packet size update failed\n",
                             __func__);
            return FALSE;
        }
    } else if((txep >= MAX_DEVENDPOINTS) || !devCtx->dc_EPAllocs[txep].dmaa_Ptr) {
        ioreq->iouh_Req.io_Error = UHIOERR_HOSTERROR;

        pciusbXHCIDebugV("xHCI",
                         "Leaving %s early: endpoint not prepared (txep=%u)\n",
                         __func__, (unsigned)txep);
        return FALSE;
    }

    if(autoCreated) {
        pciusbXHCIDebugV("xHCI",
                         DEBUGCOLOR_SET "xHCI: Auto-created DevAddr0/EP0 context for pending transfer" DEBUGCOLOR_RESET" \n");
    }

    *devCtxOut = devCtx;
    *txepOut   = txep;
    return TRUE;
}

BOOL xhciInitIOTRBTransfer(struct PCIController *hc, struct IOUsbHWReq *ioreq,
                           struct List *ownerList, ULONG txtype, BOOL allowEp0AutoCreate,
                           struct timerequest *timerreq,
                           struct pciusbXHCIIODevPrivate **outPrivate)
{
    struct pciusbXHCIDevice *devCtx = NULL;
    ULONG txep = 0;
    struct pciusbXHCIIODevPrivate *driprivate = (struct pciusbXHCIIODevPrivate *)ioreq->iouh_DriverPrivate1;

    if(!driprivate) {
        if(!xhciObtainHWEndpoint(hc, ioreq, ownerList, txtype, allowEp0AutoCreate, timerreq,
                                 &devCtx, &txep))
            return FALSE;

        driprivate = AllocMem(sizeof(struct pciusbXHCIIODevPrivate), MEMF_ANY | MEMF_CLEAR);
        if(!driprivate) {
            pciusbError("xHCI",
                        DEBUGWARNCOLOR_SET "%s: Failed to allocate IO Driver Data!" DEBUGCOLOR_RESET" \n",
                        __func__);
            ioreq->iouh_Req.io_Error = UHIOERR_HOSTERROR;
            return FALSE;
        }

        driprivate->dpDevice = devCtx;
        driprivate->dpEPID   = txep;
    } else {
        if(!xhciObtainHWEndpoint(hc, ioreq, ownerList, txtype, allowEp0AutoCreate, timerreq,
                                 &devCtx, &txep))
            return FALSE;

        driprivate->dpDevice = devCtx;
        driprivate->dpEPID   = txep;
        driprivate->dpBounceBuf = NULL;
        driprivate->dpBounceData = NULL;
        driprivate->dpBounceLen = 0;
        driprivate->dpBounceDir = 0;
        pciusbXHCIDebugV("xHCI",
                         "Reusing existing driver private=%p, devCtx=%p, refreshed EPID=%u\n",
                         driprivate, devCtx, driprivate->dpEPID);
    }

#if defined(DEBUG) && (DEBUG > 1)
    if(driprivate && driprivate->dpDevice)
        xhciDumpEndpointCtx(hc, driprivate->dpDevice, driprivate->dpEPID, "shared schedule");
#endif

    /* Mark IO as prepared for scheduling; activation/busy tracking is done later
     * in xhciActivateEndpointTransfer().
     */
    ioreq->iouh_DriverPrivate1 = driprivate;
    *outPrivate = driprivate;
    return TRUE;
}

ULONG xhciBuildDataTRBFlags(const struct IOUsbHWReq *ioreq, ULONG txtype)
{
    ULONG trbflags = 0;

    if(txtype == UHCMD_CONTROLXFER) {
        UWORD wLength = AROS_LE2WORD(ioreq->iouh_SetupData.wLength);
        BOOL  setup_in = (ioreq->iouh_SetupData.bmRequestType & 0x80) != 0;

        if(wLength != 0) {
            if(setup_in)
                trbflags |= TRBF_FLAG_DS_DIR;

            trbflags |= TRBF_FLAG_TRTYPE_DATA;
        } else {
            trbflags |= TRBF_FLAG_TRTYPE_NORMAL;
        }
    } else {
        trbflags |= TRBF_FLAG_TRTYPE_NORMAL;
    }

    return trbflags;
}
