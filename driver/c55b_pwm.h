#ifndef C55B_PWM_H
#define C55B_PWM_H

/*
 * Shared contract between c55b_pwm.sys (WDM x64) and c55b-pwm.exe (C# CLI).
 * Hardware target: Toshiba Satellite C55-B (Compal ZSWAA / LA-B301P),
 * Intel Haswell-ULT HD Graphics 4400 (PCI\VEN_8086&DEV_0A16),
 * PCH Backlight PWM registers:
 *   BAR0 + 0xC8250 : BLC_PWM_PCH_CTL1 (bit 31 = PWM enable)
 *   BAR0 + 0xC8254 : BLC_PWM_PCH_CTL2 (bits 31:16 = period, bits 15:0 = duty)
 */

#define C55B_DEVICE_NAME_W      L"\\Device\\C55BPwm"
#define C55B_SYMLINK_NAME_W     L"\\DosDevices\\C55BPwm"
#define C55B_WIN32_PATH_W       L"\\\\.\\C55BPwm"

#define C55B_API_VERSION        3U
#define C55B_PCI_VID_INTEL      0x8086U
#define C55B_PCI_DID_HSW_ULT    0x0A16U

#define C55B_MMIO_PAGE_OFFSET   0xC8000ULL
#define C55B_REG_CTL1_IN_PAGE   0x250U
#define C55B_REG_CTL2_IN_PAGE   0x254U

/* Intel IGD OpRegion (PCI 00:02.0 config 0xFC=ASLS, 0xE4=ASLE) Mailbox 3 offsets */
#define C55B_PCI_OFF_ASLE       0xE4U
#define C55B_PCI_OFF_ASLS       0xFCU
#define C55B_OPREG_OFF_SIZE     0x010U
#define C55B_OPREG_OFF_OVER     0x014U
#define C55B_OPREG_OFF_MBOX     0x058U
#define C55B_OPREG_OFF_ARDY     0x300U
#define C55B_OPREG_OFF_ASLC     0x304U
#define C55B_OPREG_OFF_TCHE     0x308U
#define C55B_OPREG_OFF_BCLP     0x310U
#define C55B_OPREG_OFF_CBLV     0x318U
#define C55B_OPREG_OFF_BCLM     0x31CU /* 20 x USHORT = 40 bytes */
#define C55B_OPREG_OFF_PFMB     0x396U /* ULONG: bit 8 = min valid, bits 7:0 = min */
#define C55B_OPREG_BCLM_COUNT   20U

#define C55B_MIN_VALID_PERIOD   100U
#define C55B_MAX_VALID_PERIOD   0xFFFEU
#define C55B_MIN_SAFE_DUTY      1U
#define C55B_MIN_REVERT_MS      1000U
#define C55B_MAX_REVERT_MS      30000U
#define C55B_GUARD_PERIOD_100NS (-20000LL) /* 2 ms (< 1 PWM cycle @ 200 Hz = 5 ms) */

#define C55B_FLAG_IMMEDIATE     0x00000001U
#define C55B_FLAG_LOCK          0x00000002U

#define C55B_OPREG_FLAG_BCLM    0x00000001U
#define C55B_OPREG_FLAG_PFMB    0x00000002U
#define C55B_OPREG_FLAG_RESTORE 0x00000004U

/*
 * METHOD_BUFFERED = 0
 * FILE_READ_ACCESS = 1, FILE_WRITE_ACCESS = 2
 */
#define FILE_DEVICE_C55B_PWM    0x8000U

#define IOCTL_C55B_PWM_GET      0x80006000U /* CTL_CODE(0x8000, 0x800, 0, 1) */
#define IOCTL_C55B_PWM_SET      0x8000E004U /* CTL_CODE(0x8000, 0x801, 0, 3) */
#define IOCTL_C55B_PWM_CONFIRM  0x8000E008U /* CTL_CODE(0x8000, 0x802, 0, 3) */
#define IOCTL_C55B_PWM_RESTORE  0x8000E00CU /* CTL_CODE(0x8000, 0x803, 0, 3) */
#define IOCTL_C55B_OPREG_GET    0x80006010U /* CTL_CODE(0x8000, 0x804, 0, 1) */
#define IOCTL_C55B_OPREG_SET    0x8000E014U /* CTL_CODE(0x8000, 0x805, 0, 3) */

typedef struct _C55B_PWM_INFO {
    ULONG     StructSize;      /* sizeof(C55B_PWM_INFO) = 56 */
    ULONG     ApiVersion;      /* C55B_API_VERSION = 3 */
    ULONGLONG Bar0;            /* Verified PCI 00:02.0 GTTMMADR */
    ULONG     Ctl1;            /* 0xC8250 */
    ULONG     Ctl2;            /* 0xC8254 */
    ULONG     Period;          /* bits 31:16 of Ctl2 */
    ULONG     Duty;            /* bits 15:0 of Ctl2 */
    ULONG     OrigDuty;        /* Duty captured at DriverEntry */
    ULONG     PrePreviewDuty;  /* Duty captured before preview */
    ULONG     PreviewActive;   /* 1 if kernel deadman timer armed */
    ULONG     AutoRevertCount; /* Count of kernel deadman auto-reverts */
    ULONG     LockActive;      /* 1 if kernel 2ms anti-glitch guard active */
    ULONG     GuardFixCount;   /* Count of Intel/DPST overwrites blocked */
} C55B_PWM_INFO;

typedef struct _C55B_PWM_SET_REQ {
    ULONG Duty;          /* Raw PWM ticks: 1 .. Period */
    ULONG RevertAfterMs; /* 1000..30000 for preview; 0 only with C55B_FLAG_IMMEDIATE */
    ULONG Flags;         /* Bit 0: IMMEDIATE, Bit 1: LOCK (kernel 2ms guard) */
    ULONG Reserved;      /* Must be 0 */
} C55B_PWM_SET_REQ;

typedef struct _C55B_OPREG_INFO {
    ULONG  StructSize;                       /* sizeof(C55B_OPREG_INFO) = 132 */
    ULONG  Available;                        /* 1 if IntelGraphicsMem OpRegion mapped */
    ULONG  Asls;                             /* PCI 00:02.0 offset 0xFC physical addr */
    ULONG  OpRegSize;                        /* OpRegion header SIZE (KB) */
    ULONG  Over;                             /* OpRegion version */
    ULONG  Mbox;                             /* Supported mailboxes bitmask */
    ULONG  Ardy;                             /* MB3 ARDY (driver ready) */
    ULONG  Aslc;                             /* MB3 ASLC (ASLE cmd/status) */
    ULONG  Tche;                             /* MB3 TCHE (tech enabled; bit 3 = PFMB) */
    ULONG  Bclp;                             /* MB3 BCLP */
    ULONG  Cblv;                             /* MB3 CBLV */
    ULONG  Pfmb;                             /* MB3 PFMB */
    ULONG  Patched;                          /* 1 if BCLM/PFMB modified by driver */
    USHORT Bclm[C55B_OPREG_BCLM_COUNT];      /* Live MB3 BCLM[0..19] */
    USHORT OrigBclm[C55B_OPREG_BCLM_COUNT];  /* Original BIOS MB3 BCLM[0..19] */
} C55B_OPREG_INFO;

typedef struct _C55B_OPREG_SET_REQ {
    ULONG  Flags;                            /* C55B_OPREG_FLAG_BCLM | PFMB | RESTORE */
    ULONG  MinByte;                          /* 1..255 for PFMB (never 0!) */
    USHORT Bclm[C55B_OPREG_BCLM_COUNT];      /* 20 entries: 0x8000|(pct<<8)|duty(1..255), or 0 */
} C55B_OPREG_SET_REQ;

#endif /* C55B_PWM_H */
