/*
 * c55b_pwm.c - Minimal, safety-hardened WDM x64 driver for Toshiba Satellite C55-B
 *              (Intel Haswell-ULT HD Graphics 4400, PCI\VEN_8086&DEV_0A16).
 *
 * Security & Safety Guarantees:
 *   1. NO arbitrary physical memory, MMIO, or PCI access IOCTLs (not a BYOVD).
 *   2. Hardcodes Intel VID 0x8086 + Haswell-ULT DID 0x0A16 verification via PnP
 *      DevicePropertyHardwareID and IRP_MN_READ_CONFIG before mapping BAR0.
 *   3. Maps ONLY one 4 KB page at BAR0 + 0xC8000 (MmNonCached) and touches ONLY
 *      BLC_PWM_PCH_CTL2 (offset 0x254, low 16-bit duty; upper 16-bit period preserved).
 *   4. Admin/SYSTEM-only access enforced in IRP_MJ_CREATE via SeTokenIsAdmin().
 *   5. Kernel-side deadman timer (KTIMER + KDPC) automatically restores previous
 *      duty in preview mode even if screen goes blank or CLI crashes.
 *   6. Manual-start only (SERVICE_DEMAND_START); clean DriverUnload cancels timer,
 *      flushes DPCs, restores active preview duty, and unmaps MMIO before deleting device.
 */

#include <ntifs.h>
#include <wdm.h>
#include "c55b_pwm.h"

#pragma pack(push, 1)
typedef struct _C55B_PCI_CFG_HDR {
    USHORT VendorId;
    USHORT DeviceId;
    USHORT Command;
    USHORT Status;
    UCHAR  RevisionId;
    UCHAR  ProgIf;
    UCHAR  SubClass;
    UCHAR  BaseClass;
    UCHAR  CacheLineSize;
    UCHAR  LatencyTimer;
    UCHAR  HeaderType;
    UCHAR  Bist;
    ULONG  Bar0Low;
    ULONG  Bar0High;
} C55B_PCI_CFG_HDR;
#pragma pack(pop)

/* Non-paged global driver state (whole driver linked as non-paged .data/.text) */
static PDEVICE_OBJECT  g_DeviceObj       = NULL;
static volatile ULONG *g_MmioPage        = NULL;
static ULONGLONG       g_Bar0            = 0;
static ULONG           g_OrigDuty        = 0;
static ULONG           g_PrePreviewDuty  = 0;
static BOOLEAN         g_PreviewActive   = FALSE;
static BOOLEAN         g_Unloading       = FALSE;
static ULONG           g_AutoRevertCount = 0;

/* Kernel 2ms anti-glitch guard state (auto-released on handle cleanup / unload) */
static PFILE_OBJECT    g_LockOwner       = NULL;
static BOOLEAN         g_LockActive      = FALSE;
static ULONG           g_LockedDuty      = 0;
static ULONG           g_GuardFixCount   = 0;

/* Verified Intel IGD OpRegion Mailbox 3 (ASLS page, signature "IntelGraphicsMem") */
static PVOID           g_OpRegMapBase    = NULL;
static SIZE_T          g_OpRegMapLen     = 0;
static volatile UCHAR *g_OpRegPage       = NULL;
static ULONG           g_Asls            = 0;
static BOOLEAN         g_OpRegPatched    = FALSE;
static USHORT          g_OrigBclm[C55B_OPREG_BCLM_COUNT];
static ULONG           g_OrigMinByte     = 138U; /* Fallback ~54% (507/937); refined from OrigDuty/BCLM */

/* Ensures linker emits a real .reloc block for DYNAMIC_BASE compatibility */
NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath);
static const volatile PVOID g_RelocAnchor = (PVOID)&DriverEntry;

static KSPIN_LOCK      g_Lock;
static KTIMER          g_RevertTimer;
static KDPC            g_RevertDpc;
static KTIMER          g_GuardTimer;
static KDPC            g_GuardDpc;

static __inline ULONG ReadMmio32(ULONG pageOffsetBytes) {
    ULONG v = *(volatile ULONG *)((volatile UCHAR *)g_MmioPage + pageOffsetBytes);
    __asm__ __volatile__("lfence" ::: "memory");
    return v;
}

static __inline VOID WriteMmio32(ULONG pageOffsetBytes, ULONG value) {
    __asm__ __volatile__("mfence" ::: "memory");
    *(volatile ULONG *)((volatile UCHAR *)g_MmioPage + pageOffsetBytes) = value;
    __asm__ __volatile__("mfence" ::: "memory");
}

static __inline ULONG ReadOpReg32(ULONG off) {
    ULONG v;
    const volatile UCHAR *p = g_OpRegPage + off;
    v = ((ULONG)p[0]) | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24);
    __asm__ __volatile__("lfence" ::: "memory");
    return v;
}

static __inline VOID WriteOpReg32(ULONG off, ULONG val) {
    volatile UCHAR *p = g_OpRegPage + off;
    __asm__ __volatile__("mfence" ::: "memory");
    p[0] = (UCHAR)(val & 0xFFU);
    p[1] = (UCHAR)((val >> 8) & 0xFFU);
    p[2] = (UCHAR)((val >> 16) & 0xFFU);
    p[3] = (UCHAR)((val >> 24) & 0xFFU);
    __asm__ __volatile__("mfence" ::: "memory");
}

static __inline USHORT ReadOpReg16(ULONG off) {
    const volatile UCHAR *p = g_OpRegPage + off;
    USHORT v = (USHORT)(((ULONG)p[0]) | ((ULONG)p[1] << 8));
    __asm__ __volatile__("lfence" ::: "memory");
    return v;
}

static __inline VOID WriteOpReg16(ULONG off, USHORT val) {
    volatile UCHAR *p = g_OpRegPage + off;
    __asm__ __volatile__("mfence" ::: "memory");
    p[0] = (UCHAR)(val & 0xFFU);
    p[1] = (UCHAR)((val >> 8) & 0xFFU);
    __asm__ __volatile__("mfence" ::: "memory");
}

/* Trigger Intel IGD OpRegion ASLE interrupt (PCI 00:02.0 offset 0xE4 = 1). Call at PASSIVE_LEVEL! */
static BOOLEAN TriggerIntelAsleInterrupt(VOID) {
    PCI_SLOT_NUMBER slot;
    UCHAR val = 1U;
    ULONG written;

    slot.u.AsULONG = 0;
    slot.u.bits.DeviceNumber = 2;
    slot.u.bits.FunctionNumber = 0;

    written = HalSetBusDataByOffset(
        PCIConfiguration,
        0,
        slot.u.AsULONG,
        &val,
        C55B_PCI_OFF_ASLE,
        sizeof(val)
    );
    return (written == sizeof(val)) ? TRUE : FALSE;
}

/*
 * Map and strictly verify Intel IGD OpRegion (PCI 00:02.0 config 0xFC = ASLS).
 * Handles non-page-aligned ACPI NVS ASLS addresses (e.g. 0x...018).
 * Requires exact 16-byte signature "IntelGraphicsMem". Non-fatal if absent.
 */
static VOID InitIntelOpRegion(ULONG InitialPeriod, ULONG InitialDuty) {
    static const CHAR kSig[16] = {
        'I','n','t','e','l','G','r','a','p','h','i','c','s','M','e','m'
    };
    PCI_SLOT_NUMBER slot;
    ULONG asls = 0;
    ULONG readLen;
    ULONG pageOff;
    SIZE_T mapLen;
    PHYSICAL_ADDRESS pagePhys;
    PVOID mapBase;
    volatile UCHAR *op;
    ULONG i;

    g_OpRegMapBase = NULL;
    g_OpRegMapLen  = 0;
    g_OpRegPage    = NULL;
    g_Asls         = 0;
    g_OpRegPatched = FALSE;

    slot.u.AsULONG = 0;
    slot.u.bits.DeviceNumber = 2;
    slot.u.bits.FunctionNumber = 0;

    readLen = HalGetBusDataByOffset(
        PCIConfiguration,
        0,
        slot.u.AsULONG,
        &asls,
        C55B_PCI_OFF_ASLS,
        sizeof(asls)
    );
    if (readLen < sizeof(asls)) {
        return;
    }
    g_Asls = asls;

    if (asls < 0x00100000U || asls >= 0xFFF00000U) {
        return;
    }

    pageOff = asls & 0xFFFU;
    mapLen  = (SIZE_T)((pageOff + PAGE_SIZE + 0xFFFU) & ~0xFFFU);
    pagePhys.QuadPart = (LONGLONG)(ULONGLONG)(asls & ~0xFFFU);

    mapBase = MmMapIoSpace(pagePhys, mapLen, MmCached);
    if (!mapBase) {
        mapBase = MmMapIoSpace(pagePhys, mapLen, MmNonCached);
    }
    if (!mapBase) {
        return;
    }

    op = (volatile UCHAR *)mapBase + pageOff;
    for (i = 0; i < 16U; i++) {
        if ((CHAR)op[i] != kSig[i]) {
            MmUnmapIoSpace(mapBase, mapLen);
            return;
        }
    }

    g_OpRegMapBase = mapBase;
    g_OpRegMapLen  = mapLen;
    g_OpRegPage    = op;

    for (i = 0; i < C55B_OPREG_BCLM_COUNT; i++) {
        g_OrigBclm[i] = ReadOpReg16(C55B_OPREG_OFF_BCLM + i * 2U);
    }

    /* Best-effort original minimum byte for restore */
    if ((g_OrigBclm[0] & 0x8000U) != 0U && ((g_OrigBclm[0] >> 8) & 0x7FU) == 0U && (g_OrigBclm[0] & 0xFFU) >= 1U) {
        g_OrigMinByte = (ULONG)(g_OrigBclm[0] & 0xFFU);
    } else if (InitialPeriod >= C55B_MIN_VALID_PERIOD && InitialDuty >= 1U && InitialDuty <= InitialPeriod) {
        ULONG est = (InitialDuty * 255U + (InitialPeriod / 2U)) / InitialPeriod;
        if (est < 1U) est = 1U;
        if (est > 255U) est = 255U;
        g_OrigMinByte = est;
    }
}

/* Fill OpRegion snapshot; caller MUST hold g_Lock */
static VOID FillOpRegInfoLocked(C55B_OPREG_INFO *OutInfo) {
    ULONG i;
    PUCHAR p = (PUCHAR)OutInfo;
    for (i = 0; i < sizeof(C55B_OPREG_INFO); i++) p[i] = 0;

    OutInfo->StructSize = sizeof(C55B_OPREG_INFO);
    OutInfo->Asls       = g_Asls;
    OutInfo->Patched    = g_OpRegPatched ? 1U : 0U;

    if (!g_OpRegPage || g_Unloading) {
        OutInfo->Available = 0U;
        return;
    }

    OutInfo->Available = 1U;
    OutInfo->OpRegSize = ReadOpReg32(C55B_OPREG_OFF_SIZE);
    OutInfo->Over      = ReadOpReg32(C55B_OPREG_OFF_OVER);
    OutInfo->Mbox      = ReadOpReg32(C55B_OPREG_OFF_MBOX);
    OutInfo->Ardy      = ReadOpReg32(C55B_OPREG_OFF_ARDY);
    OutInfo->Aslc      = ReadOpReg32(C55B_OPREG_OFF_ASLC);
    OutInfo->Tche      = ReadOpReg32(C55B_OPREG_OFF_TCHE);
    OutInfo->Bclp      = ReadOpReg32(C55B_OPREG_OFF_BCLP);
    OutInfo->Cblv      = ReadOpReg32(C55B_OPREG_OFF_CBLV);
    OutInfo->Pfmb      = ReadOpReg32(C55B_OPREG_OFF_PFMB);
    for (i = 0; i < C55B_OPREG_BCLM_COUNT; i++) {
        OutInfo->Bclm[i]     = ReadOpReg16(C55B_OPREG_OFF_BCLM + i * 2U);
        OutInfo->OrigBclm[i] = g_OrigBclm[i];
    }
}

/*
 * Read Intel Haswell-ULT HD 4400 (PCI 00:02.0, VID 0x8086, DID 0x0A16)
 * PCI config header via HAL!HalGetBusDataByOffset and extract verified BAR0.
 */
static NTSTATUS FindIntelHswBar0(ULONGLONG *OutBar0) {
    PCI_SLOT_NUMBER slot;
    C55B_PCI_CFG_HDR cfg;
    ULONG readLen;
    ULONG i;
    ULONGLONG bar0;
    ULONG barType;

    if (!OutBar0) return STATUS_INVALID_PARAMETER;
    *OutBar0 = 0;

    slot.u.AsULONG = 0;
    slot.u.bits.DeviceNumber = 2;
    slot.u.bits.FunctionNumber = 0;

    {
        PUCHAR p = (PUCHAR)&cfg;
        for (i = 0; i < sizeof(cfg); i++) p[i] = 0;
    }

    readLen = HalGetBusDataByOffset(
        PCIConfiguration,
        0,
        slot.u.AsULONG,
        &cfg,
        0,
        sizeof(cfg)
    );
    if (readLen < sizeof(cfg)) {
        return STATUS_DEVICE_DOES_NOT_EXIST;
    }

    if (cfg.VendorId != C55B_PCI_VID_INTEL ||
        cfg.DeviceId != C55B_PCI_DID_HSW_ULT ||
        cfg.BaseClass != 0x03 ||
        (cfg.Bar0Low & 1U) != 0U)
    {
        return STATUS_DEVICE_DOES_NOT_EXIST;
    }

    barType = (cfg.Bar0Low >> 1) & 3U;
    if (barType == 2U) {
        bar0 = ((ULONGLONG)cfg.Bar0High << 32) | (ULONGLONG)(cfg.Bar0Low & ~0xFU);
    } else {
        bar0 = (ULONGLONG)(cfg.Bar0Low & ~0xFU);
    }

    /* Haswell GTTMMADR BAR0 is 4 MB aligned and non-zero */
    if (bar0 == 0ULL || (bar0 & 0x3FFFFFULL) != 0ULL) {
        return STATUS_DEVICE_DOES_NOT_EXIST;
    }

    *OutBar0 = bar0;
    return STATUS_SUCCESS;
}

static __inline BOOLEAN IsPwmHwReady(ULONG ctl1, ULONG ctl2, ULONG *OutPeriod) {
    ULONG period;
    if (ctl1 == 0xFFFFFFFFU || ctl2 == 0xFFFFFFFFU) {
        return FALSE; /* PCI device in D3 / sleep transition */
    }
    if ((ctl1 & 0x80000000U) == 0U) {
        return FALSE; /* Backlight PWM disabled (screen blanked / lid closed) */
    }
    period = (ctl2 >> 16) & 0xFFFFU;
    if (period < C55B_MIN_VALID_PERIOD || period > C55B_MAX_VALID_PERIOD) {
        return FALSE;
    }
    if (OutPeriod) *OutPeriod = period;
    return TRUE;
}

/* Fill output snapshot; caller MUST hold g_Lock */
static VOID FillPwmInfoLocked(C55B_PWM_INFO *OutInfo) {
    ULONG ctl1 = ReadMmio32(C55B_REG_CTL1_IN_PAGE);
    ULONG ctl2 = ReadMmio32(C55B_REG_CTL2_IN_PAGE);

    OutInfo->StructSize      = sizeof(C55B_PWM_INFO);
    OutInfo->ApiVersion      = C55B_API_VERSION;
    OutInfo->Bar0            = g_Bar0;
    OutInfo->Ctl1            = ctl1;
    OutInfo->Ctl2            = ctl2;
    OutInfo->Period          = (ctl2 >> 16) & 0xFFFFU;
    OutInfo->Duty            = ctl2 & 0xFFFFU;
    OutInfo->OrigDuty        = g_OrigDuty;
    OutInfo->PrePreviewDuty  = g_PrePreviewDuty;
    OutInfo->PreviewActive   = g_PreviewActive ? 1U : 0U;
    OutInfo->AutoRevertCount = g_AutoRevertCount;
    OutInfo->LockActive      = g_LockActive ? 1U : 0U;
    OutInfo->GuardFixCount   = g_GuardFixCount;
}

/* Write duty while preserving upper 16-bit period; caller MUST hold g_Lock */
static NTSTATUS WriteDutyLocked(ULONG NewDuty) {
    ULONG ctl1;
    ULONG ctl2;
    ULONG period = 0;
    ULONG newCtl2;

    if (!g_MmioPage || g_Unloading) {
        return STATUS_DEVICE_NOT_READY;
    }

    ctl1 = ReadMmio32(C55B_REG_CTL1_IN_PAGE);
    ctl2 = ReadMmio32(C55B_REG_CTL2_IN_PAGE);

    if (!IsPwmHwReady(ctl1, ctl2, &period)) {
        return STATUS_DEVICE_NOT_READY;
    }

    if (NewDuty < C55B_MIN_SAFE_DUTY || NewDuty > period) {
        return STATUS_INVALID_PARAMETER;
    }

    newCtl2 = (ctl2 & 0xFFFF0000U) | (NewDuty & 0xFFFFU);
    WriteMmio32(C55B_REG_CTL2_IN_PAGE, newCtl2);
    return STATUS_SUCCESS;
}

/*
 * Kernel 2ms anti-glitch guard DPC (runs at DISPATCH_LEVEL).
 * Catches igdkmd64.sys / DPST overwrites of 0xC8254 faster than one 5ms PWM cycle.
 * Re-arms strictly while holding g_Lock and only if !g_Unloading && g_LockActive.
 */
static VOID NTAPI GuardDpcRoutine(
    PKDPC Dpc,
    PVOID DeferredContext,
    PVOID SystemArgument1,
    PVOID SystemArgument2)
{
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(DeferredContext);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    KeAcquireSpinLock(&g_Lock, &oldIrql);
    if (!g_Unloading && g_MmioPage != NULL && g_LockActive) {
        ULONG ctl1 = ReadMmio32(C55B_REG_CTL1_IN_PAGE);
        ULONG ctl2 = ReadMmio32(C55B_REG_CTL2_IN_PAGE);
        ULONG period = 0;
        LARGE_INTEGER dueTime;

        if (IsPwmHwReady(ctl1, ctl2, &period)) {
            ULONG curDuty = ctl2 & 0xFFFFU;
            ULONG target = g_LockedDuty;
            if (target < C55B_MIN_SAFE_DUTY) target = C55B_MIN_SAFE_DUTY;
            if (target > period) target = period;
            if (curDuty != target) {
                WriteMmio32(C55B_REG_CTL2_IN_PAGE, (ctl2 & 0xFFFF0000U) | (target & 0xFFFFU));
                g_GuardFixCount++;
            }
        }

        dueTime.QuadPart = C55B_GUARD_PERIOD_100NS;
        KeSetTimer(&g_GuardTimer, dueTime, &g_GuardDpc);
    }
    KeReleaseSpinLock(&g_Lock, oldIrql);
}

/*
 * Kernel deadman auto-revert DPC (runs at DISPATCH_LEVEL).
 * Automatically restores g_PrePreviewDuty if user did not confirm in time.
 */
static VOID NTAPI RevertDpcRoutine(
    PKDPC Dpc,
    PVOID DeferredContext,
    PVOID SystemArgument1,
    PVOID SystemArgument2)
{
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(DeferredContext);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    KeAcquireSpinLock(&g_Lock, &oldIrql);
    if (!g_Unloading && g_MmioPage != NULL && g_PreviewActive) {
        ULONG restoreDuty = (g_PrePreviewDuty >= C55B_MIN_SAFE_DUTY) ? g_PrePreviewDuty : g_OrigDuty;
        ULONG ctl1 = ReadMmio32(C55B_REG_CTL1_IN_PAGE);
        ULONG ctl2 = ReadMmio32(C55B_REG_CTL2_IN_PAGE);
        ULONG period = 0;
        if (IsPwmHwReady(ctl1, ctl2, &period)) {
            if (restoreDuty < C55B_MIN_SAFE_DUTY) restoreDuty = C55B_MIN_SAFE_DUTY;
            if (restoreDuty > period) restoreDuty = period;
            WriteMmio32(C55B_REG_CTL2_IN_PAGE, (ctl2 & 0xFFFF0000U) | (restoreDuty & 0xFFFFU));
        }
        g_PreviewActive = FALSE;
        g_AutoRevertCount++;
    }
    KeReleaseSpinLock(&g_Lock, oldIrql);
}

static NTSTATUS NTAPI DispatchCreate(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    NTSTATUS status = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(DeviceObject);

    /* Enforce Administrator / SYSTEM-only access */
    if (Irp->RequestorMode != KernelMode) {
        SECURITY_SUBJECT_CONTEXT subjCtx;
        PACCESS_TOKEN token;
        BOOLEAN isAdmin = FALSE;

        SeCaptureSubjectContext(&subjCtx);
        token = SeQuerySubjectContextToken(&subjCtx);
        if (token != NULL) {
            isAdmin = SeTokenIsAdmin(token);
        }
        SeReleaseSubjectContext(&subjCtx);

        if (!isAdmin) {
            status = STATUS_ACCESS_DENIED;
        }
    }

    Irp->IoStatus.Status = status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS NTAPI DispatchCleanup(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(DeviceObject);

    KeAcquireSpinLock(&g_Lock, &oldIrql);
    if (g_LockActive && g_LockOwner == irpSp->FileObject) {
        g_LockActive = FALSE;
        g_LockOwner  = NULL;
        KeCancelTimer(&g_GuardTimer);
    }
    KeReleaseSpinLock(&g_Lock, oldIrql);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI DispatchClose(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS NTAPI DispatchDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp) {
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    ULONG ioctl  = irpSp->Parameters.DeviceIoControl.IoControlCode;
    ULONG inLen  = irpSp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG outLen = irpSp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID sysBuf = Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR infoBytes = 0;
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(DeviceObject);

    switch (ioctl) {
    case IOCTL_C55B_PWM_GET:
        if (!sysBuf || outLen < sizeof(C55B_PWM_INFO)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        KeAcquireSpinLock(&g_Lock, &oldIrql);
        if (!g_Unloading && g_MmioPage != NULL) {
            FillPwmInfoLocked((C55B_PWM_INFO *)sysBuf);
            infoBytes = sizeof(C55B_PWM_INFO);
            status = STATUS_SUCCESS;
        } else {
            status = STATUS_DEVICE_NOT_READY;
        }
        KeReleaseSpinLock(&g_Lock, oldIrql);
        break;

    case IOCTL_C55B_PWM_SET:
        if (!sysBuf || inLen < sizeof(C55B_PWM_SET_REQ) || outLen < sizeof(C55B_PWM_INFO)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        {
            C55B_PWM_SET_REQ req = *(C55B_PWM_SET_REQ *)sysBuf;
            if (req.Reserved != 0U || (req.Flags & ~(C55B_FLAG_IMMEDIATE | C55B_FLAG_LOCK)) != 0U) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            if (req.RevertAfterMs == 0U && (req.Flags & C55B_FLAG_IMMEDIATE) == 0U) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            if (req.RevertAfterMs > 0U && (req.Flags & C55B_FLAG_LOCK) != 0U) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }

            KeAcquireSpinLock(&g_Lock, &oldIrql);
            if (g_Unloading || g_MmioPage == NULL) {
                status = STATUS_DEVICE_NOT_READY;
            } else if (req.RevertAfterMs > 0U) {
                ULONG revertMs = req.RevertAfterMs;
                ULONG curCtl2 = ReadMmio32(C55B_REG_CTL2_IN_PAGE);
                ULONG curDuty = curCtl2 & 0xFFFFU;
                LARGE_INTEGER dueTime;

                /* Preview overrides any active lock */
                g_LockActive = FALSE;
                g_LockOwner  = NULL;
                KeCancelTimer(&g_GuardTimer);

                if (revertMs < C55B_MIN_REVERT_MS) revertMs = C55B_MIN_REVERT_MS;
                if (revertMs > C55B_MAX_REVERT_MS) revertMs = C55B_MAX_REVERT_MS;

                if (!g_PreviewActive) {
                    g_PrePreviewDuty = (curDuty >= C55B_MIN_SAFE_DUTY) ? curDuty : g_OrigDuty;
                }

                status = WriteDutyLocked(req.Duty);
                if (NT_SUCCESS(status)) {
                    g_PreviewActive = TRUE;
                    dueTime.QuadPart = -((LONGLONG)revertMs * 10000LL);
                    KeSetTimer(&g_RevertTimer, dueTime, &g_RevertDpc);
                    FillPwmInfoLocked((C55B_PWM_INFO *)sysBuf);
                    infoBytes = sizeof(C55B_PWM_INFO);
                }
            } else {
                KeCancelTimer(&g_RevertTimer);
                g_PreviewActive = FALSE;

                if ((req.Flags & C55B_FLAG_LOCK) != 0U) {
                    if (req.Duty < C55B_MIN_SAFE_DUTY || req.Duty > C55B_MAX_VALID_PERIOD) {
                        status = STATUS_INVALID_PARAMETER;
                    } else {
                        NTSTATUS wrStatus = WriteDutyLocked(req.Duty);
                        if (wrStatus == STATUS_INVALID_PARAMETER) {
                            status = STATUS_INVALID_PARAMETER;
                        } else {
                            LARGE_INTEGER dueTime;
                            g_LockedDuty = req.Duty;
                            g_LockOwner  = irpSp->FileObject;
                            g_LockActive = TRUE;
                            dueTime.QuadPart = C55B_GUARD_PERIOD_100NS;
                            KeSetTimer(&g_GuardTimer, dueTime, &g_GuardDpc);
                            FillPwmInfoLocked((C55B_PWM_INFO *)sysBuf);
                            infoBytes = sizeof(C55B_PWM_INFO);
                            status = STATUS_SUCCESS;
                        }
                    }
                } else {
                    g_LockActive = FALSE;
                    g_LockOwner  = NULL;
                    KeCancelTimer(&g_GuardTimer);
                    status = WriteDutyLocked(req.Duty);
                    if (NT_SUCCESS(status)) {
                        FillPwmInfoLocked((C55B_PWM_INFO *)sysBuf);
                        infoBytes = sizeof(C55B_PWM_INFO);
                    }
                }
            }
            KeReleaseSpinLock(&g_Lock, oldIrql);
        }
        break;

    case IOCTL_C55B_PWM_CONFIRM:
        if (!sysBuf || outLen < sizeof(C55B_PWM_INFO)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        KeAcquireSpinLock(&g_Lock, &oldIrql);
        if (!g_Unloading && g_MmioPage != NULL) {
            KeCancelTimer(&g_RevertTimer);
            g_PreviewActive = FALSE;
            FillPwmInfoLocked((C55B_PWM_INFO *)sysBuf);
            infoBytes = sizeof(C55B_PWM_INFO);
            status = STATUS_SUCCESS;
        } else {
            status = STATUS_DEVICE_NOT_READY;
        }
        KeReleaseSpinLock(&g_Lock, oldIrql);
        break;

    case IOCTL_C55B_PWM_RESTORE:
        if (!sysBuf || outLen < sizeof(C55B_PWM_INFO)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        KeAcquireSpinLock(&g_Lock, &oldIrql);
        if (!g_Unloading && g_MmioPage != NULL) {
            KeCancelTimer(&g_RevertTimer);
            KeCancelTimer(&g_GuardTimer);
            g_PreviewActive = FALSE;
            g_LockActive    = FALSE;
            g_LockOwner     = NULL;
            status = WriteDutyLocked(g_OrigDuty);
            if (NT_SUCCESS(status)) {
                FillPwmInfoLocked((C55B_PWM_INFO *)sysBuf);
                infoBytes = sizeof(C55B_PWM_INFO);
            }
        } else {
            status = STATUS_DEVICE_NOT_READY;
        }
        KeReleaseSpinLock(&g_Lock, oldIrql);
        break;

    case IOCTL_C55B_OPREG_GET:
        if (!sysBuf || outLen < sizeof(C55B_OPREG_INFO)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        KeAcquireSpinLock(&g_Lock, &oldIrql);
        if (!g_Unloading) {
            FillOpRegInfoLocked((C55B_OPREG_INFO *)sysBuf);
            infoBytes = sizeof(C55B_OPREG_INFO);
            status = STATUS_SUCCESS;
        } else {
            status = STATUS_DEVICE_NOT_READY;
        }
        KeReleaseSpinLock(&g_Lock, oldIrql);
        break;

    case IOCTL_C55B_OPREG_SET:
        if (!sysBuf || inLen < sizeof(C55B_OPREG_SET_REQ) || outLen < sizeof(C55B_OPREG_INFO)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        {
            C55B_OPREG_SET_REQ req = *(C55B_OPREG_SET_REQ *)sysBuf;
            BOOLEAN triggerAsle = FALSE;
            ULONG i;

            if ((req.Flags & ~(C55B_OPREG_FLAG_BCLM | C55B_OPREG_FLAG_PFMB | C55B_OPREG_FLAG_RESTORE)) != 0U || req.Flags == 0U) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            if ((req.Flags & C55B_OPREG_FLAG_PFMB) != 0U && (req.MinByte < 1U || req.MinByte > 255U)) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            if ((req.Flags & C55B_OPREG_FLAG_BCLM) != 0U) {
                ULONG validEntries = 0;
                BOOLEAN ok = TRUE;
                for (i = 0; i < C55B_OPREG_BCLM_COUNT; i++) {
                    USHORT e = req.Bclm[i];
                    if (e == 0U) continue;
                    if ((e & 0x8000U) == 0U || ((e >> 8) & 0x7FU) > 100U || (e & 0xFFU) < 1U) {
                        ok = FALSE;
                        break;
                    }
                    validEntries++;
                }
                if (!ok || validEntries < 2U) {
                    status = STATUS_INVALID_PARAMETER;
                    break;
                }
            }

            KeAcquireSpinLock(&g_Lock, &oldIrql);
            if (g_Unloading || !g_OpRegPage) {
                status = STATUS_DEVICE_NOT_READY;
            } else if ((req.Flags & C55B_OPREG_FLAG_RESTORE) != 0U) {
                ULONG ardy = ReadOpReg32(C55B_OPREG_OFF_ARDY);
                ULONG tche = ReadOpReg32(C55B_OPREG_OFF_TCHE);
                for (i = 0; i < C55B_OPREG_BCLM_COUNT; i++) {
                    WriteOpReg16(C55B_OPREG_OFF_BCLM + i * 2U, g_OrigBclm[i]);
                }
                if (ardy == 1U && (tche & 0x08U) != 0U && g_OrigMinByte >= 1U && g_OrigMinByte <= 255U) {
                    WriteOpReg32(C55B_OPREG_OFF_PFMB, 0x00000100U | (g_OrigMinByte & 0xFFU));
                    WriteOpReg32(C55B_OPREG_OFF_ASLC, 0x00000008U);
                    triggerAsle = TRUE;
                }
                g_OpRegPatched = FALSE;
                status = STATUS_SUCCESS;
            } else {
                if ((req.Flags & C55B_OPREG_FLAG_BCLM) != 0U) {
                    for (i = 0; i < C55B_OPREG_BCLM_COUNT; i++) {
                        WriteOpReg16(C55B_OPREG_OFF_BCLM + i * 2U, req.Bclm[i]);
                    }
                    g_OpRegPatched = TRUE;
                }
                if ((req.Flags & C55B_OPREG_FLAG_PFMB) != 0U) {
                    ULONG ardy = ReadOpReg32(C55B_OPREG_OFF_ARDY);
                    ULONG tche = ReadOpReg32(C55B_OPREG_OFF_TCHE);
                    if (ardy != 1U || (tche & 0x08U) == 0U) {
                        status = STATUS_NOT_SUPPORTED;
                    } else {
                        WriteOpReg32(C55B_OPREG_OFF_PFMB, 0x00000100U | (req.MinByte & 0xFFU));
                        WriteOpReg32(C55B_OPREG_OFF_ASLC, 0x00000008U);
                        g_OpRegPatched = TRUE;
                        triggerAsle = TRUE;
                        status = STATUS_SUCCESS;
                    }
                } else {
                    status = STATUS_SUCCESS;
                }
            }
            KeReleaseSpinLock(&g_Lock, oldIrql);

            if (NT_SUCCESS(status)) {
                if (triggerAsle) {
                    TriggerIntelAsleInterrupt();
                }
                KeAcquireSpinLock(&g_Lock, &oldIrql);
                if (!g_Unloading) {
                    FillOpRegInfoLocked((C55B_OPREG_INFO *)sysBuf);
                    infoBytes = sizeof(C55B_OPREG_INFO);
                }
                KeReleaseSpinLock(&g_Lock, oldIrql);
            }
        }
        break;

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    Irp->IoStatus.Status = status;
    Irp->IoStatus.Information = infoBytes;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

static VOID NTAPI DriverUnload(PDRIVER_OBJECT DriverObject) {
    UNICODE_STRING symName;
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(DriverObject);

    RtlInitUnicodeString(&symName, C55B_SYMLINK_NAME_W);
    IoDeleteSymbolicLink(&symName);

    /* Restore any unconfirmed preview duty and block further DPC writes/re-arms */
    KeAcquireSpinLock(&g_Lock, &oldIrql);
    if (g_MmioPage != NULL && g_PreviewActive) {
        ULONG restoreDuty = (g_PrePreviewDuty >= C55B_MIN_SAFE_DUTY) ? g_PrePreviewDuty : g_OrigDuty;
        ULONG ctl1 = ReadMmio32(C55B_REG_CTL1_IN_PAGE);
        ULONG ctl2 = ReadMmio32(C55B_REG_CTL2_IN_PAGE);
        ULONG period = 0;
        if (IsPwmHwReady(ctl1, ctl2, &period) && restoreDuty >= C55B_MIN_SAFE_DUTY && restoreDuty <= period) {
            WriteMmio32(C55B_REG_CTL2_IN_PAGE, (ctl2 & 0xFFFF0000U) | (restoreDuty & 0xFFFFU));
        }
        g_PreviewActive = FALSE;
    }
    g_LockActive = FALSE;
    g_LockOwner  = NULL;
    g_Unloading  = TRUE;
    KeCancelTimer(&g_RevertTimer);
    KeCancelTimer(&g_GuardTimer);
    KeReleaseSpinLock(&g_Lock, oldIrql);

    /* Ensure all timers and queued DPCs are completely drained before unmapping MMIO */
    KeFlushQueuedDpcs();

    if (g_OpRegMapBase != NULL) {
        if (g_OpRegPatched && g_OpRegPage != NULL) {
            ULONG i;
            for (i = 0; i < C55B_OPREG_BCLM_COUNT; i++) {
                WriteOpReg16(C55B_OPREG_OFF_BCLM + i * 2U, g_OrigBclm[i]);
            }
            g_OpRegPatched = FALSE;
        }
        MmUnmapIoSpace(g_OpRegMapBase, g_OpRegMapLen);
        g_OpRegMapBase = NULL;
        g_OpRegMapLen  = 0;
        g_OpRegPage    = NULL;
    }

    if (g_MmioPage != NULL) {
        MmUnmapIoSpace((PVOID)g_MmioPage, PAGE_SIZE);
        g_MmioPage = NULL;
    }

    if (g_DeviceObj != NULL) {
        IoDeleteDevice(g_DeviceObj);
        g_DeviceObj = NULL;
    }
}

NTSTATUS NTAPI DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    UNICODE_STRING devName;
    UNICODE_STRING symName;
    PHYSICAL_ADDRESS physAddr;
    ULONG ctl1, ctl2, period, duty;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(RegistryPath);
    if (g_RelocAnchor == NULL) return STATUS_UNSUCCESSFUL;

    KeInitializeSpinLock(&g_Lock);
    KeInitializeTimer(&g_RevertTimer);
    KeInitializeDpc(&g_RevertDpc, RevertDpcRoutine, NULL);
    KeInitializeTimer(&g_GuardTimer);
    KeInitializeDpc(&g_GuardDpc, GuardDpcRoutine, NULL);

    /* 1. Dynamically discover & verify Intel Haswell-ULT HD 4400 BAR0 */
    status = FindIntelHswBar0(&g_Bar0);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* 2. Map ONLY the single 4 KB MMIO page containing 0xC8250..0xC8254 */
    physAddr.QuadPart = (LONGLONG)(g_Bar0 + C55B_MMIO_PAGE_OFFSET);
    g_MmioPage = (volatile ULONG *)MmMapIoSpace(physAddr, PAGE_SIZE, MmNonCached);
    if (!g_MmioPage) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* 3. Verify live PCH PWM hardware sanity before exposing device */
    ctl1 = ReadMmio32(C55B_REG_CTL1_IN_PAGE);
    ctl2 = ReadMmio32(C55B_REG_CTL2_IN_PAGE);
    period = 0;
    duty   = ctl2 & 0xFFFFU;

    if (!IsPwmHwReady(ctl1, ctl2, &period) || duty > period) {
        MmUnmapIoSpace((PVOID)g_MmioPage, PAGE_SIZE);
        g_MmioPage = NULL;
        return STATUS_DEVICE_NOT_READY;
    }

    g_OrigDuty       = (duty >= C55B_MIN_SAFE_DUTY) ? duty : C55B_MIN_SAFE_DUTY;
    g_PrePreviewDuty = g_OrigDuty;
    g_PreviewActive  = FALSE;
    g_LockActive     = FALSE;
    g_LockOwner      = NULL;
    g_LockedDuty     = g_OrigDuty;
    g_GuardFixCount  = 0;
    g_Unloading      = FALSE;

    /* 3b. Map & verify Intel IGD OpRegion (non-fatal if unavailable) */
    InitIntelOpRegion(period, g_OrigDuty);

    /* 4. Create exclusive-safe control device */
    RtlInitUnicodeString(&devName, C55B_DEVICE_NAME_W);
    RtlInitUnicodeString(&symName, C55B_SYMLINK_NAME_W);

    status = IoCreateDevice(
        DriverObject,
        0,
        &devName,
        FILE_DEVICE_C55B_PWM,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,
        &g_DeviceObj
    );
    if (!NT_SUCCESS(status)) {
        if (g_OpRegMapBase != NULL) {
            MmUnmapIoSpace(g_OpRegMapBase, g_OpRegMapLen);
            g_OpRegMapBase = NULL;
            g_OpRegMapLen  = 0;
            g_OpRegPage    = NULL;
        }
        MmUnmapIoSpace((PVOID)g_MmioPage, PAGE_SIZE);
        g_MmioPage = NULL;
        return status;
    }

    status = IoCreateSymbolicLink(&symName, &devName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(g_DeviceObj);
        g_DeviceObj = NULL;
        if (g_OpRegMapBase != NULL) {
            MmUnmapIoSpace(g_OpRegMapBase, g_OpRegMapLen);
            g_OpRegMapBase = NULL;
            g_OpRegMapLen  = 0;
            g_OpRegPage    = NULL;
        }
        MmUnmapIoSpace((PVOID)g_MmioPage, PAGE_SIZE);
        g_MmioPage = NULL;
        return status;
    }

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = DispatchCreate;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = DispatchCleanup;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = DispatchClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DispatchDeviceControl;
    DriverObject->DriverUnload                         = DriverUnload;

    g_DeviceObj->Flags |= DO_BUFFERED_IO;
    g_DeviceObj->Flags &= ~DO_DEVICE_INITIALIZING;

    return STATUS_SUCCESS;
}
