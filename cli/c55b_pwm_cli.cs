using System;
using System.Diagnostics;
using System.Globalization;
using System.Management;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32;

namespace C55BPwmCli {
    [StructLayout(LayoutKind.Sequential)]
    struct PwmInfo {
        public uint StructSize;
        public uint ApiVersion;
        public ulong Bar0;
        public uint Ctl1;
        public uint Ctl2;
        public uint Period;
        public uint Duty;
        public uint OrigDuty;
        public uint PrePreviewDuty;
        public uint PreviewActive;
        public uint AutoRevertCount;
        public uint LockActive;
        public uint GuardFixCount;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct PwmSetReq {
        public uint Duty;
        public uint RevertAfterMs;
        public uint Flags;
        public uint Reserved;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct OpRegInfo {
        public uint StructSize;
        public uint Available;
        public uint Asls;
        public uint OpRegSize;
        public uint Over;
        public uint Mbox;
        public uint Ardy;
        public uint Aslc;
        public uint Tche;
        public uint Bclp;
        public uint Cblv;
        public uint Pfmb;
        public uint Patched;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 20)]
        public ushort[] Bclm;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 20)]
        public ushort[] OrigBclm;
    }

    [StructLayout(LayoutKind.Sequential)]
    struct OpRegSetReq {
        public uint Flags;
        public uint MinByte;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 20)]
        public ushort[] Bclm;
    }

    class Program {
        const string DevicePath = @"\\.\C55BPwm";
        const uint GENERIC_READ = 0x80000000;
        const uint GENERIC_WRITE = 0x40000000;
        const uint FILE_SHARE_READ = 1;
        const uint FILE_SHARE_WRITE = 2;
        const uint OPEN_EXISTING = 3;

        const uint IOCTL_C55B_PWM_GET = 0x80006000;
        const uint IOCTL_C55B_PWM_SET = 0x8000E004;
        const uint IOCTL_C55B_PWM_CONFIRM = 0x8000E008;
        const uint IOCTL_C55B_PWM_RESTORE = 0x8000E00C;
        const uint IOCTL_C55B_OPREG_GET = 0x80006010;
        const uint IOCTL_C55B_OPREG_SET = 0x8000E014;
        const uint C55B_FLAG_IMMEDIATE = 1;
        const uint C55B_FLAG_LOCK = 2;
        const uint C55B_OPREG_FLAG_BCLM = 1;
        const uint C55B_OPREG_FLAG_PFMB = 2;
        const uint C55B_OPREG_FLAG_RESTORE = 4;

        [DllImport("winmm.dll")]
        static extern uint timeBeginPeriod(uint uPeriod);

        [DllImport("winmm.dll")]
        static extern uint timeEndPeriod(uint uPeriod);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern IntPtr CreateFile(string fn, uint acc, uint share, IntPtr sa, uint disp, uint flags, IntPtr tmpl);

        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool DeviceIoControl(
            IntPtr hDevice, uint ioctl,
            IntPtr inBuf, uint inSz,
            IntPtr outBuf, uint outSz,
            out uint bytesReturned, IntPtr overlapped);

        [DllImport("kernel32.dll")]
        static extern bool CloseHandle(IntPtr h);

        static IntPtr OpenDriver(bool writeAccess) {
            uint access = writeAccess ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ;
            IntPtr h = CreateFile(DevicePath, access, FILE_SHARE_READ | FILE_SHARE_WRITE, IntPtr.Zero, OPEN_EXISTING, 0, IntPtr.Zero);
            if (h == (IntPtr)(-1)) {
                int err = Marshal.GetLastWin32Error();
                Console.Error.WriteLine("Gagal buka {0} (Win32 err={1}).", DevicePath, err);
                if (err == 2) Console.Error.WriteLine("Driver C55BPwm belum jalan. Jalankan scripts\\load_driver.ps1 (Run as Admin).");
                else if (err == 5) Console.Error.WriteLine("Akses ditolak. Jalankan terminal sebagai Administrator.");
                Environment.Exit(1);
            }
            return h;
        }

        static PwmInfo CallGet(IntPtr h) {
            int sz = Marshal.SizeOf(typeof(PwmInfo));
            IntPtr outPtr = Marshal.AllocHGlobal(sz);
            try {
                uint ret;
                if (!DeviceIoControl(h, IOCTL_C55B_PWM_GET, IntPtr.Zero, 0, outPtr, (uint)sz, out ret, IntPtr.Zero)) {
                    throw new Exception("IOCTL_C55B_PWM_GET gagal, Win32 err=" + Marshal.GetLastWin32Error());
                }
                return (PwmInfo)Marshal.PtrToStructure(outPtr, typeof(PwmInfo));
            } finally {
                Marshal.FreeHGlobal(outPtr);
            }
        }

        static PwmInfo CallSet(IntPtr h, PwmSetReq req) {
            int inSz = Marshal.SizeOf(typeof(PwmSetReq));
            int outSz = Marshal.SizeOf(typeof(PwmInfo));
            IntPtr inPtr = Marshal.AllocHGlobal(inSz);
            IntPtr outPtr = Marshal.AllocHGlobal(outSz);
            try {
                Marshal.StructureToPtr(req, inPtr, false);
                uint ret;
                if (!DeviceIoControl(h, IOCTL_C55B_PWM_SET, inPtr, (uint)inSz, outPtr, (uint)outSz, out ret, IntPtr.Zero)) {
                    throw new Exception("IOCTL_C55B_PWM_SET gagal, Win32 err=" + Marshal.GetLastWin32Error());
                }
                return (PwmInfo)Marshal.PtrToStructure(outPtr, typeof(PwmInfo));
            } finally {
                Marshal.FreeHGlobal(inPtr);
                Marshal.FreeHGlobal(outPtr);
            }
        }

        static PwmInfo CallNoArg(IntPtr h, uint ioctl, string name) {
            int outSz = Marshal.SizeOf(typeof(PwmInfo));
            IntPtr outPtr = Marshal.AllocHGlobal(outSz);
            try {
                uint ret;
                if (!DeviceIoControl(h, ioctl, IntPtr.Zero, 0, outPtr, (uint)outSz, out ret, IntPtr.Zero)) {
                    throw new Exception(name + " gagal, Win32 err=" + Marshal.GetLastWin32Error());
                }
                return (PwmInfo)Marshal.PtrToStructure(outPtr, typeof(PwmInfo));
            } finally {
                Marshal.FreeHGlobal(outPtr);
            }
        }

        static OpRegInfo CallOpRegGet(IntPtr h) {
            int sz = Marshal.SizeOf(typeof(OpRegInfo));
            IntPtr outPtr = Marshal.AllocHGlobal(sz);
            try {
                uint ret;
                if (!DeviceIoControl(h, IOCTL_C55B_OPREG_GET, IntPtr.Zero, 0, outPtr, (uint)sz, out ret, IntPtr.Zero)) {
                    throw new Exception("IOCTL_C55B_OPREG_GET gagal, Win32 err=" + Marshal.GetLastWin32Error());
                }
                return (OpRegInfo)Marshal.PtrToStructure(outPtr, typeof(OpRegInfo));
            } finally {
                Marshal.FreeHGlobal(outPtr);
            }
        }

        static OpRegInfo CallOpRegSet(IntPtr h, OpRegSetReq req) {
            int inSz = Marshal.SizeOf(typeof(OpRegSetReq));
            int outSz = Marshal.SizeOf(typeof(OpRegInfo));
            IntPtr inPtr = Marshal.AllocHGlobal(inSz);
            IntPtr outPtr = Marshal.AllocHGlobal(outSz);
            try {
                Marshal.StructureToPtr(req, inPtr, false);
                uint ret;
                if (!DeviceIoControl(h, IOCTL_C55B_OPREG_SET, inPtr, (uint)inSz, outPtr, (uint)outSz, out ret, IntPtr.Zero)) {
                    throw new Exception("IOCTL_C55B_OPREG_SET gagal, Win32 err=" + Marshal.GetLastWin32Error());
                }
                return (OpRegInfo)Marshal.PtrToStructure(outPtr, typeof(OpRegInfo));
            } finally {
                Marshal.FreeHGlobal(inPtr);
                Marshal.FreeHGlobal(outPtr);
            }
        }

        static void PrintOpRegInfo(OpRegInfo op) {
            Console.WriteLine("OpRegion Available : {0} (ASLS=0x{1:X8}, Size={2}KB, Over=0x{3:X8}, MBOX=0x{4:X8})",
                op.Available != 0 ? "YA (IntelGraphicsMem)" : "TIDAK", op.Asls, op.OpRegSize, op.Over, op.Mbox);
            if (op.Available == 0) return;
            Console.WriteLine("MB3 ARDY={0}  ASLC=0x{1:X8}  TCHE=0x{2:X8} (PFMB_EN={3})  Patched={4}",
                op.Ardy, op.Aslc, op.Tche, (op.Tche & 8U) != 0 ? 1 : 0, op.Patched);
            Console.WriteLine("MB3 BCLP=0x{0:X8}  CBLV=0x{1:X8}  PFMB=0x{2:X8}", op.Bclp, op.Cblv, op.Pfmb);
            Console.Write("MB3 BCLM (live)    :");
            int shown = 0;
            for (int i = 0; i < 20; i++) {
                ushort e = op.Bclm[i];
                if (e != 0) {
                    int pct = (e >> 8) & 0x7F;
                    int duty = e & 0xFF;
                    Console.Write(" [{0}%->{1}/255]", pct, duty);
                    shown++;
                }
            }
            if (shown == 0) Console.Write(" (semua 0 / kosong)");
            Console.WriteLine();
        }

        static ushort[] BuildGammaBclm(double gamma, uint minByte) {
            ushort[] tbl = new ushort[20];
            int[] pcts = { 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100 };
            for (int i = 0; i < pcts.Length; i++) {
                int p = pcts[i];
                double t = p / 100.0;
                int d = (int)Math.Round(minByte + (255.0 - minByte) * Math.Pow(t, gamma));
                if (d < (int)minByte) d = (int)minByte;
                if (d > 255) d = 255;
                tbl[i] = (ushort)(0x8000 | (p << 8) | d);
            }
            return tbl;
        }

        static void SetWindowsBrightness(int level) {
            try {
                using (var s = new ManagementObjectSearcher(@"root\wmi", "SELECT * FROM WmiMonitorBrightnessMethods")) {
                    foreach (ManagementObject mo in s.Get()) {
                        mo.InvokeMethod("WmiSetBrightness", new object[] { (uint)0, (byte)level });
                        break;
                    }
                }
            } catch { }
        }

        static void PrintInfo(PwmInfo info) {
            double pct = info.Period > 0 ? (100.0 * info.Duty / info.Period) : 0.0;
            double origPct = info.Period > 0 ? (100.0 * info.OrigDuty / info.Period) : 0.0;
            Console.WriteLine("BAR0 (PCI 00:02.0) : 0x{0:X16}", info.Bar0);
            Console.WriteLine("CTL1 (0xC8250)     : 0x{0:X8} (PWM Enable={1})", info.Ctl1, (info.Ctl1 & 0x80000000U) != 0 ? 1 : 0);
            Console.WriteLine("CTL2 (0xC8254)     : 0x{0:X8}", info.Ctl2);
            Console.WriteLine("Period             : {0} ticks", info.Period);
            Console.WriteLine("Duty saat ini      : {0} / {1} ({2:F2}%)", info.Duty, info.Period, pct);
            Console.WriteLine("Duty awal (orig)   : {0} / {1} ({2:F2}%)", info.OrigDuty, info.Period, origPct);
            Console.WriteLine("Preview timer      : {0} (auto-revert count={1})", info.PreviewActive != 0 ? "AKTIF" : "idle", info.AutoRevertCount);
            Console.WriteLine("Kernel 2ms guard   : {0} (blocked={1} overwrites)", info.LockActive != 0 ? "AKTIF" : "idle", info.GuardFixCount);
        }

        static uint ParseTargetDuty(string arg, uint period) {
            arg = arg.Trim();
            uint ticks;
            if (arg.EndsWith("%")) {
                double p;
                if (!double.TryParse(arg.Substring(0, arg.Length - 1), NumberStyles.Float, CultureInfo.InvariantCulture, out p)) {
                    throw new ArgumentException("Persen tidak valid: " + arg);
                }
                if (p <= 0.0 || p > 100.0) throw new ArgumentException("Persen harus di antara 0.1% sampai 100%.");
                ticks = (uint)Math.Round(period * p / 100.0);
                if (ticks < 1) ticks = 1;
                if (ticks > period) ticks = period;
                return ticks;
            }
            if (!uint.TryParse(arg, out ticks) || ticks < 1 || ticks > period) {
                throw new ArgumentException(string.Format("Duty ticks harus 1..{0} (atau pakai persen mis. 4%).", period));
            }
            return ticks;
        }

        static uint MapLevelToDuty(int osLevel, uint minTicks, uint period, double gamma) {
            if (osLevel <= 0) return minTicks;
            if (osLevel >= 100) return period;
            double t = osLevel / 100.0;
            double scaled = minTicks + (period - minTicks) * Math.Pow(t, gamma);
            uint duty = (uint)Math.Round(scaled);
            if (duty < minTicks) duty = minTicks;
            if (duty > period) duty = period;
            return duty;
        }

        static int ReadWindowsBrightness() {
            try {
                using (var s = new ManagementObjectSearcher(@"root\wmi", "SELECT CurrentBrightness FROM WmiMonitorBrightness")) {
                    foreach (ManagementObject mo in s.Get()) {
                        return Convert.ToInt32(mo["CurrentBrightness"]);
                    }
                }
            } catch { }
            return -1;
        }

        static void CheckDpstWarning() {
            try {
                using (var k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0001")) {
                    if (k != null) {
                        object v = k.GetValue("PowerDpstAggressivenessLevel");
                        if (v != null && Convert.ToInt32(v) > 0) {
                            Console.WriteLine("[INFO] DPST aktif (Level={0}). Mode 'remap'/'watch' otomatis melawan overwrite DPST; matikan Display Power Saving Technology di Intel Graphics Control Panel agar lebih mulus.", v);
                        }
                    }
                }
            } catch { }
        }

        static void PrintCurveTable(uint minTicks, uint period, double gamma) {
            Console.WriteLine("Kurva remap (min={0} tick, max={1} ticks, gamma={2:F2}):", minTicks, period, gamma);
            int[] samples = { 0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100 };
            foreach (int lvl in samples) {
                uint d = MapLevelToDuty(lvl, minTicks, period, gamma);
                Console.WriteLine("  Windows {0,3}% -> {1,3} / {2} ({3,6:F2}%)", lvl, d, period, 100.0 * d / period);
            }
        }

        static int RunRemap(string[] args) {
            uint minTicks = 1;
            double gamma = 2.0;
            bool quiet = false;
            bool restoreOnExit = true;

            int pos = 0;
            for (int i = 1; i < args.Length; i++) {
                string a = args[i].Trim();
                if (a.Equals("--quiet", StringComparison.OrdinalIgnoreCase) || a.Equals("-q", StringComparison.OrdinalIgnoreCase)) {
                    quiet = true;
                } else if (a.Equals("--no-restore", StringComparison.OrdinalIgnoreCase)) {
                    restoreOnExit = false;
                } else if (pos == 0) {
                    if (!uint.TryParse(a, out minTicks) || minTicks < 1 || minTicks > 500) {
                        Console.Error.WriteLine("min_ticks harus 1..500."); return 1;
                    }
                    pos++;
                } else if (pos == 1) {
                    if (!double.TryParse(a, NumberStyles.Float, CultureInfo.InvariantCulture, out gamma) || gamma < 1.0 || gamma > 4.0) {
                        Console.Error.WriteLine("gamma harus 1.0..4.0 (default 2.0)."); return 1;
                    }
                    pos++;
                }
            }

            bool createdNew;
            using (Mutex mtx = new Mutex(true, @"Global\C55BPwmDaemon", out createdNew)) {
                if (!createdNew) {
                    if (!quiet) Console.Error.WriteLine("Instance c55b-pwm remap/watch sudah berjalan.");
                    return 1;
                }

                try { Process.GetCurrentProcess().PriorityClass = ProcessPriorityClass.AboveNormal; } catch { }

                IntPtr h = OpenDriver(true);
                object hwLock = new object();
                object timerLock = new object();
                bool hiResActive = false;
                long hiResUntil = 0;
                int stopFlag = 0;
                int curLevel = ReadWindowsBrightness();
                if (curLevel < 0) curLevel = 0;
                uint period = 937;

                Console.CancelKeyPress += (s, e) => { e.Cancel = true; Interlocked.Exchange(ref stopFlag, 1); };

                Action<int> boostTimerRes = (ms) => {
                    lock (timerLock) {
                        long targetTick = Stopwatch.GetTimestamp() + (Stopwatch.Frequency * ms) / 1000;
                        if (targetTick > hiResUntil) hiResUntil = targetTick;
                        if (!hiResActive) {
                            if (timeBeginPeriod(1) == 0) hiResActive = true;
                        }
                    }
                };

                Action releaseTimerResIfExpired = () => {
                    lock (timerLock) {
                        if (hiResActive && Stopwatch.GetTimestamp() >= hiResUntil) {
                            timeEndPeriod(1);
                            hiResActive = false;
                        }
                    }
                };

                Action<int, bool> applyLevel = (lvl, logChange) => {
                    lock (hwLock) {
                        try {
                            PwmInfo info = CallGet(h);
                            if (info.Period >= 100 && info.Period < 0xFFFF) period = info.Period;
                            uint target = MapLevelToDuty(lvl, minTicks, period, gamma);
                            PwmSetReq req = new PwmSetReq {
                                Duty = target,
                                RevertAfterMs = 0,
                                Flags = C55B_FLAG_IMMEDIATE | C55B_FLAG_LOCK,
                                Reserved = 0
                            };
                            PwmInfo after = CallSet(h, req);
                            if (logChange && !quiet) {
                                Console.WriteLine("[{0:HH:mm:ss}] Windows {1,3}% -> duty {2,3}/{3} ({4:F2}%) [guard blocked={5}]",
                                    DateTime.Now, lvl, target, period, 100.0 * target / period, after.GuardFixCount);
                            }
                        } catch { }
                    }
                };

                ManagementEventWatcher watcher = null;
                PowerModeChangedEventHandler powerHandler = null;
                try {
                    PwmInfo initInfo = CallGet(h);
                    if (initInfo.Period >= 100 && initInfo.Period < 0xFFFF) period = initInfo.Period;
                    if (!quiet) {
                        PrintCurveTable(minTicks, period, gamma);
                        CheckDpstWarning();
                        Console.WriteLine("Mode REMAP aktif (kernel 2ms anti-glitch guard + WMI event). Gunakan tombol Fn / slider Windows. Ctrl+C untuk keluar.");
                    }

                    boostTimerRes(600);
                    applyLevel(curLevel, true);

                    // Instant event listener for Windows brightness slider / Fn keys
                    try {
                        watcher = new ManagementEventWatcher(new ManagementScope(@"root\wmi"), new EventQuery("SELECT Brightness FROM WmiMonitorBrightnessEvent"));
                        watcher.EventArrived += (s, ev) => {
                            try {
                                int lvl = Convert.ToInt32(ev.NewEvent["Brightness"]);
                                Interlocked.Exchange(ref curLevel, lvl);
                                boostTimerRes(600);
                                applyLevel(lvl, true);
                            } catch { }
                        };
                        watcher.Start();
                    } catch (Exception ex) {
                        if (!quiet) Console.Error.WriteLine("[WARN] WMI event watcher gagal ({0}), fallback ke polling.", ex.Message);
                    }

                    // Re-sync after sleep/hibernate resume
                    powerHandler = (s, ev) => {
                        if (ev.Mode == PowerModes.Resume) {
                            ThreadPool.QueueUserWorkItem(_ => {
                                Thread.Sleep(400);
                                if (Volatile.Read(ref stopFlag) != 0) return;
                                int wb = ReadWindowsBrightness();
                                if (wb >= 0) Interlocked.Exchange(ref curLevel, wb);
                                boostTimerRes(800);
                                applyLevel(Volatile.Read(ref curLevel), true);
                            });
                        }
                    };
                    SystemEvents.PowerModeChanged += powerHandler;

                    int pollTick = 0;
                    while (Volatile.Read(ref stopFlag) == 0) {
                        Thread.Sleep(200);
                        if (Volatile.Read(ref stopFlag) != 0) break;
                        releaseTimerResIfExpired();
                        // Every 2s resync WMI brightness level in case an event was missed
                        pollTick++;
                        if (pollTick >= 10) {
                            pollTick = 0;
                            int wb = ReadWindowsBrightness();
                            if (wb >= 0 && wb != Volatile.Read(ref curLevel)) {
                                Interlocked.Exchange(ref curLevel, wb);
                                boostTimerRes(600);
                                applyLevel(wb, true);
                            }
                        }
                    }

                    if (restoreOnExit) {
                        if (!quiet) Console.WriteLine("Keluar remap -> melepas kernel guard & memulihkan duty awal...");
                        lock (hwLock) {
                            try { CallNoArg(h, IOCTL_C55B_PWM_RESTORE, "IOCTL_C55B_PWM_RESTORE"); } catch { }
                        }
                    }
                } finally {
                    lock (timerLock) {
                        if (hiResActive) {
                            timeEndPeriod(1);
                            hiResActive = false;
                        }
                    }
                    if (powerHandler != null) SystemEvents.PowerModeChanged -= powerHandler;
                    if (watcher != null) {
                        try { watcher.Stop(); watcher.Dispose(); } catch { }
                    }
                    CloseHandle(h);
                }
            }
            return 0;
        }

        static void Usage() {
            Console.WriteLine("c55b-pwm.exe - Kontrol aman hardware PWM 0xC8254 (Toshiba C55-B / Intel HD 4400)");
            Console.WriteLine("Pemakaian (wajib Run as Administrator):");
            Console.WriteLine("  c55b-pwm.exe status");
            Console.WriteLine("  c55b-pwm.exe opreg                              (baca Intel OpRegion MB3 BCLM/PFMB/TCHE read-only)");
            Console.WriteLine("  c55b-pwm.exe native [gamma=2.0] [min_byte=1]    (tanam kurva langsung ke Intel OpRegion -> 0 glitch!)");
            Console.WriteLine("  c55b-pwm.exe native-restore                     (kembalikan OpRegion BCLM/PFMB asli BIOS)");
            Console.WriteLine("  c55b-pwm.exe remap [min_ticks=1] [gamma=2.0] [--quiet] [--no-restore]");
            Console.WriteLine("                                                  (petakan penuh 0%..100% Windows -> min..937 ticks)");
            Console.WriteLine("  c55b-pwm.exe preview <ticks|persen%> [detik=5]  (AMAN: kernel auto-revert jika gelap)");
            Console.WriteLine("  c55b-pwm.exe set <ticks|persen%>                (langsung ubah, tetap >= 1 tick)");
            Console.WriteLine("  c55b-pwm.exe watch <ticks|persen%>              (jaga duty saat Windows brightness=0%, yield jika >0%)");
            Console.WriteLine("  c55b-pwm.exe restore                            (kembalikan ke duty awal)");
            Console.WriteLine("Contoh:");
            Console.WriteLine("  c55b-pwm.exe remap                 (0%->1 tick [0,11%] s/d 100%->937 [100%], gamma 2.0)");
            Console.WriteLine("  c55b-pwm.exe remap 1 2.2           (lebih halus di area super gelap)");
            Console.WriteLine("  c55b-pwm.exe preview 1 5");
        }

        static int Main(string[] args) {
            if (args.Length == 0) { Usage(); return 0; }
            string cmd = args[0].ToLowerInvariant();
            try {
                if (cmd == "status") {
                    IntPtr h = OpenDriver(false);
                    try {
                        PrintInfo(CallGet(h));
                        int wb = ReadWindowsBrightness();
                        if (wb >= 0) Console.WriteLine("Windows Brightness : {0}%", wb);
                        CheckDpstWarning();
                    } finally { CloseHandle(h); }
                    return 0;
                }
                if (cmd == "opreg") {
                    IntPtr h = OpenDriver(false);
                    try {
                        PrintOpRegInfo(CallOpRegGet(h));
                    } finally { CloseHandle(h); }
                    return 0;
                }
                if (cmd == "native") {
                    double gamma = 2.0;
                    uint minByte = 1;
                    if (args.Length >= 2 && (!double.TryParse(args[1], NumberStyles.Float, CultureInfo.InvariantCulture, out gamma) || gamma < 1.0 || gamma > 4.0)) {
                        Console.Error.WriteLine("gamma harus 1.0..4.0."); return 1;
                    }
                    if (args.Length >= 3 && (!uint.TryParse(args[2], out minByte) || minByte < 1 || minByte > 255)) {
                        Console.Error.WriteLine("min_byte harus 1..255."); return 1;
                    }
                    IntPtr h = OpenDriver(true);
                    try {
                        OpRegInfo before = CallOpRegGet(h);
                        if (before.Available == 0) {
                            Console.Error.WriteLine("Intel OpRegion tidak tersedia."); return 1;
                        }
                        ushort[] bclm = BuildGammaBclm(gamma, minByte);
                        uint flags = C55B_OPREG_FLAG_BCLM;
                        if (before.Ardy == 1 && (before.Tche & 8U) != 0) flags |= C55B_OPREG_FLAG_PFMB;
                        OpRegSetReq req = new OpRegSetReq { Flags = flags, MinByte = minByte, Bclm = bclm };
                        CallOpRegSet(h, req);
                        // Wait up to 400ms for igdkmd64 ASLE interrupt completion (ASLC bit 3 clears)
                        OpRegInfo after = CallOpRegGet(h);
                        for (int k = 0; k < 20 && (after.Aslc & 8U) != 0; k++) {
                            Thread.Sleep(20);
                            after = CallOpRegGet(h);
                        }
                        // Nudge Windows brightness so monitor.sys doesn't skip a no-op same-level call
                        int wb = ReadWindowsBrightness();
                        if (wb >= 0) {
                            SetWindowsBrightness(wb == 0 ? 1 : wb - 1);
                            Thread.Sleep(40);
                            SetWindowsBrightness(wb);
                            Thread.Sleep(60);
                        }
                        Console.WriteLine("Native Intel OpRegion curve diterapkan (gamma={0:F2}, min_byte={1}/255):", gamma, minByte);
                        PrintOpRegInfo(after);
                        Console.WriteLine("--- Hardware PWM setelah apply ---");
                        PrintInfo(CallGet(h));
                    } finally { CloseHandle(h); }
                    return 0;
                }
                if (cmd == "native-restore") {
                    IntPtr h = OpenDriver(true);
                    try {
                        OpRegSetReq req = new OpRegSetReq { Flags = C55B_OPREG_FLAG_RESTORE, MinByte = 1, Bclm = new ushort[20] };
                        CallOpRegSet(h, req);
                        Thread.Sleep(100);
                        int wb = ReadWindowsBrightness();
                        if (wb >= 0) {
                            SetWindowsBrightness(wb == 0 ? 1 : wb - 1);
                            Thread.Sleep(40);
                            SetWindowsBrightness(wb);
                            Thread.Sleep(60);
                        }
                        Console.WriteLine("OpRegion dikembalikan ke nilai asli BIOS:");
                        PrintOpRegInfo(CallOpRegGet(h));
                        PrintInfo(CallGet(h));
                    } finally { CloseHandle(h); }
                    return 0;
                }
                if (cmd == "remap") {
                    return RunRemap(args);
                }
                if (cmd == "restore") {
                    IntPtr h = OpenDriver(true);
                    try {
                        PwmInfo info = CallNoArg(h, IOCTL_C55B_PWM_RESTORE, "IOCTL_C55B_PWM_RESTORE");
                        Console.WriteLine("Dipulihkan ke duty awal:");
                        PrintInfo(info);
                    } finally { CloseHandle(h); }
                    return 0;
                }
                if (cmd == "preview") {
                    if (args.Length < 2) { Usage(); return 1; }
                    uint secs = 5;
                    if (args.Length >= 3 && (!uint.TryParse(args[2], out secs) || secs < 1 || secs > 30)) {
                        Console.Error.WriteLine("Detik preview harus 1..30."); return 1;
                    }
                    IntPtr h = OpenDriver(true);
                    try {
                        PwmInfo before = CallGet(h);
                        uint target = ParseTargetDuty(args[1], before.Period);
                        double pct = 100.0 * target / before.Period;
                        Console.WriteLine("Preview duty={0}/{1} ({2:F2}%) selama {3} detik...", target, before.Period, pct, secs);
                        Console.WriteLine("Ketik 'y' lalu Enter untuk SIMPAN. Jangan tekan apa-apa (atau ketik lain) agar KERNEL otomatis kembalikan ke {0}.", before.Duty);
                        PwmSetReq req = new PwmSetReq { Duty = target, RevertAfterMs = secs * 1000U, Flags = 0, Reserved = 0 };
                        CallSet(h, req);

                        string line = null;
                        Thread inputThread = new Thread(() => {
                            try { line = Console.ReadLine(); } catch { }
                        });
                        inputThread.IsBackground = true;
                        inputThread.Start();

                        if (inputThread.Join((int)(secs * 1000) - 250) && line != null && line.Trim().Equals("y", StringComparison.OrdinalIgnoreCase)) {
                            PwmInfo after = CallNoArg(h, IOCTL_C55B_PWM_CONFIRM, "IOCTL_C55B_PWM_CONFIRM");
                            Console.WriteLine("Dikonfirmasi & disimpan!");
                            PrintInfo(after);
                        } else {
                            PwmInfo now = CallGet(h);
                            if (now.PreviewActive != 0) {
                                PwmSetReq rev = new PwmSetReq { Duty = now.PrePreviewDuty >= 1 ? now.PrePreviewDuty : now.OrigDuty, RevertAfterMs = 0, Flags = C55B_FLAG_IMMEDIATE, Reserved = 0 };
                                now = CallSet(h, rev);
                                Console.WriteLine("Dibatalkan. Dikembalikan ke duty={0}.", now.Duty);
                            } else {
                                Console.WriteLine("Waktu habis — kernel otomatis mengembalikan duty ke {0} (auto-revert count={1}).", now.Duty, now.AutoRevertCount);
                            }
                        }
                    } finally { CloseHandle(h); }
                    return 0;
                }
                if (cmd == "set") {
                    if (args.Length < 2) { Usage(); return 1; }
                    IntPtr h = OpenDriver(true);
                    try {
                        PwmInfo before = CallGet(h);
                        uint target = ParseTargetDuty(args[1], before.Period);
                        PwmSetReq req = new PwmSetReq { Duty = target, RevertAfterMs = 0, Flags = C55B_FLAG_IMMEDIATE, Reserved = 0 };
                        PwmInfo after = CallSet(h, req);
                        PrintInfo(after);
                    } finally { CloseHandle(h); }
                    return 0;
                }
                if (cmd == "watch") {
                    if (args.Length < 2) { Usage(); return 1; }
                    bool createdNew;
                    using (Mutex mtx = new Mutex(true, @"Global\C55BPwmDaemon", out createdNew)) {
                        if (!createdNew) {
                            Console.Error.WriteLine("Instance c55b-pwm remap/watch sudah berjalan.");
                            return 1;
                        }
                        IntPtr h = OpenDriver(true);
                        bool stop = false;
                        Console.CancelKeyPress += (s, e) => { e.Cancel = true; stop = true; };
                        try {
                            PwmInfo init = CallGet(h);
                            uint target = ParseTargetDuty(args[1], init.Period);
                            Console.WriteLine("Mode WATCH aktif: target duty={0}/{1} ({2:F2}%) selama Windows brightness = 0%.", target, init.Period, 100.0 * target / init.Period);
                            Console.WriteLine("Naikkan brightness > 0% (Fn key / slider) untuk otomatis melepas kendali. Tekan Ctrl+C untuk keluar & restore.");
                            while (!stop) {
                                int wb = ReadWindowsBrightness();
                                if (wb == 0) {
                                    PwmInfo cur = CallGet(h);
                                    if (cur.Duty != target && target <= cur.Period) {
                                        PwmSetReq req = new PwmSetReq { Duty = target, RevertAfterMs = 0, Flags = C55B_FLAG_IMMEDIATE, Reserved = 0 };
                                        CallSet(h, req);
                                    }
                                }
                                Thread.Sleep(400);
                            }
                            Console.WriteLine("Keluar watch -> memulihkan duty awal...");
                            CallNoArg(h, IOCTL_C55B_PWM_RESTORE, "IOCTL_C55B_PWM_RESTORE");
                        } finally { CloseHandle(h); }
                    }
                    return 0;
                }
                Usage();
                return 1;
            } catch (Exception ex) {
                Console.Error.WriteLine("Error: " + ex.Message);
                return 1;
            }
        }
    }
}
