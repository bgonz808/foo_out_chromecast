# Read-only thread readout of one process: per thread, context switches and cycles per second over
# a sampling window, base priority, start address, thread description, and where it waits now (the
# top frames of its stack, as module+offset) and its root: the frame nearest its start that is a
# component's, not the system's (whose thread it is). Does not suspend, signal or message anything.
# The figures are of a window in which the process is not touched; the looks that place pool
# threads (each makes the thread looked at run once) come after it, for -PlaceSeconds.
# usage: threads.ps1 -ProcessId <pid> [-Seconds 10] [-Top 25] [-PlaceSeconds 2]
param([int]$ProcessId, [int]$Seconds = 10, [int]$Top = 25, [int]$Detail = 0, [string]$Symbols = '', [int]$PlaceSeconds = 2)

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

public static class ThreadReadout {
  [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenThread(uint access, bool inherit, uint id);
  [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, uint id);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  [DllImport("kernel32.dll")] static extern bool QueryThreadCycleTime(IntPtr thread, out ulong cycles);
  [DllImport("kernel32.dll")] static extern bool GetThreadTimes(IntPtr thread, out long created, out long exited, out long kernel, out long user);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern int GetThreadDescription(IntPtr thread, out IntPtr text);
  [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr p);
  [DllImport("ntdll.dll")] static extern int NtQueryInformationThread(IntPtr thread, int cls, out IntPtr info, int len, IntPtr ret);
  [DllImport("ntdll.dll")] static extern int NtQuerySystemInformation(int cls, IntPtr buffer, int len, out int ret);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetThreadContext(IntPtr thread, IntPtr context);
  [DllImport("psapi.dll", CharSet = CharSet.Unicode)] static extern bool EnumProcessModulesEx(IntPtr p, IntPtr[] mods, int cb, out int needed, uint filter);
  [DllImport("psapi.dll", CharSet = CharSet.Unicode)] static extern uint GetModuleBaseNameW(IntPtr p, IntPtr mod, StringBuilder name, int size);
  [DllImport("psapi.dll")] static extern bool GetModuleInformation(IntPtr p, IntPtr mod, out MODULEINFO info, int cb);
  [DllImport("dbghelp.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool SymInitializeW(IntPtr p, string path, bool invade);
  [DllImport("dbghelp.dll", CharSet = CharSet.Unicode)] static extern bool SymFromAddrW(IntPtr p, ulong addr, out ulong disp, IntPtr info);
  [DllImport("dbghelp.dll")] static extern uint SymSetOptions(uint options);
  [DllImport("dbghelp.dll", CharSet = CharSet.Unicode)] static extern ulong SymLoadModuleExW(IntPtr p, IntPtr file, string image, string module, ulong baseOfDll, uint size, IntPtr data, uint flags);
  [DllImport("dbghelp.dll")] static extern bool SymCleanup(IntPtr p);
  [DllImport("dbghelp.dll", SetLastError = true)] static extern bool StackWalk64(uint machine, IntPtr process, IntPtr thread, ref STACKFRAME64 frame, IntPtr context, IntPtr read, IntPtr table, IntPtr modbase, IntPtr translate);
  [DllImport("dbghelp.dll")] static extern IntPtr SymFunctionTableAccess64(IntPtr p, ulong addr);
  [DllImport("dbghelp.dll")] static extern ulong SymGetModuleBase64(IntPtr p, ulong addr);

  [StructLayout(LayoutKind.Sequential)] struct MODULEINFO { public IntPtr Base; public uint Size; public IntPtr Entry; }
  [StructLayout(LayoutKind.Sequential)] struct ADDRESS64 { public ulong Offset; public ushort Segment; public uint Mode; }
  [StructLayout(LayoutKind.Sequential)] struct KDHELP64 {
    public ulong Thread, ThCallbackStack, ThCallbackBStore, NextCallback, FramePointer, KiCallUserMode, KeUserCallbackDispatcher, SystemRangeStart, KiUserExceptionDispatcher, StackBase, StackLimit;
    public uint BuildVersion, RetpolineStubFunctionTableSize; public ulong RetpolineStubFunctionTable; public uint RetpolineStubOffset, RetpolineStubSize;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 2)] public ulong[] Reserved0;
  }
  [StructLayout(LayoutKind.Sequential)] struct STACKFRAME64 {
    public ADDRESS64 AddrPC, AddrReturn, AddrFrame, AddrStack; public ulong FuncTableEntry;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 4)] public ulong[] Params; public bool Far, Virtual;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)] public ulong[] Reserved; public KDHELP64 KdHelp;
  }

  const uint THREAD_QUERY_INFORMATION = 0x40, THREAD_QUERY_LIMITED = 0x800, THREAD_GET_CONTEXT = 0x8;
  const uint PROCESS_QUERY_INFORMATION = 0x400, PROCESS_VM_READ = 0x10;

  class Module { public string Name; public ulong Base; public ulong Size; }
  static List<Module> modules = new List<Module>();

  static string Named(ulong address) {
    IntPtr info = Marshal.AllocHGlobal(88 + 2 * 512);
    for (int z = 0; z < 88 + 2 * 512; z += 4) Marshal.WriteInt32(info, z, 0);
    Marshal.WriteInt32(info, 0, 88); Marshal.WriteInt32(info, 80, 512);
    ulong disp; string result = Where(address);
    if (SymFromAddrW(proc, address, out disp, info)) result = result.Split('+')[0] + "!" + Marshal.PtrToStringUni(new IntPtr(info.ToInt64() + 84)) + "+0x" + disp.ToString("x");
    Marshal.FreeHGlobal(info); return result;
  }

  static string Where(ulong address) {
    foreach (var m in modules) if (address >= m.Base && address < m.Base + m.Size) return m.Name + "+0x" + (address - m.Base).ToString("x");
    return "0x" + address.ToString("x");
  }

  // Per thread: context switches, from the system's process list.
  static Dictionary<uint, Tuple<uint, int, int>> Switches(uint pid) {
    var result = new Dictionary<uint, Tuple<uint, int, int>>();
    int size = 4 << 20; IntPtr buffer = Marshal.AllocHGlobal(size);
    try {
      int ret; if (NtQuerySystemInformation(5, buffer, size, out ret) != 0) return result;
      long offset = 0;
      while (true) {
        IntPtr p = new IntPtr(buffer.ToInt64() + offset);
        uint next = (uint)Marshal.ReadInt32(p, 0); uint threads = (uint)Marshal.ReadInt32(p, 4);
        uint id = (uint)Marshal.ReadIntPtr(p, 0x50).ToInt64();
        if (id == pid) {
          for (int i = 0; i < threads; i++) {
            IntPtr t = new IntPtr(p.ToInt64() + 0x100 + i * 0x50);
            uint tid = (uint)Marshal.ReadIntPtr(t, 0x28 + 8).ToInt64();
            int basePri = Marshal.ReadInt32(t, 0x3C); uint cs = (uint)Marshal.ReadInt32(t, 0x40); int reason = Marshal.ReadInt32(t, 0x48);
            result[tid] = Tuple.Create(cs, basePri, reason);
          }
        }
        if (next == 0) break; offset += next;
      }
    } finally { Marshal.FreeHGlobal(buffer); }
    return result;
  }

  // A thread's stack, read as it is (the thread is not stopped for it): the first few
  // frames that are not the system's (where it waits), and its root - the frame nearest
  // its start that is a component's, not the system's or a runtime's (whose it is).
  static void Walk(IntPtr process, IntPtr h, out string stack, out string root) {
    stack = ""; root = "";
    IntPtr ctx = Marshal.AllocHGlobal(1232 + 16);
    IntPtr aligned = new IntPtr((ctx.ToInt64() + 15) & ~15L);
    for (int z = 0; z < 1232; z += 4) Marshal.WriteInt32(aligned, z, 0);
    Marshal.WriteInt32(aligned, 0x30, 0x10001F); // CONTEXT_FULL (AMD64)
    if (GetThreadContext(h, aligned)) {
      var frame = new STACKFRAME64 { Params = new ulong[4], Reserved = new ulong[3] };
      frame.KdHelp.Reserved0 = new ulong[2];
      frame.AddrPC.Offset = (ulong)Marshal.ReadInt64(aligned, 0xF8); frame.AddrPC.Mode = 3;
      frame.AddrStack.Offset = (ulong)Marshal.ReadInt64(aligned, 0x98); frame.AddrStack.Mode = 3;
      frame.AddrFrame.Offset = (ulong)Marshal.ReadInt64(aligned, 0xA0); frame.AddrFrame.Mode = 3;
      var seen = new List<string>();
      for (int n = 0; n < 96 && StackWalk64(0x8664, process, h, ref frame, aligned, IntPtr.Zero, Marshal.GetFunctionPointerForDelegate(table), Marshal.GetFunctionPointerForDelegate(modbase), IntPtr.Zero); n++) {
        if (frame.AddrPC.Offset == 0) break;
        string w = Where(frame.AddrPC.Offset);
        string mod = w.Split('+')[0].ToLowerInvariant();
        bool system = mod == "ntdll.dll" || mod == "kernelbase.dll" || mod == "kernel32.dll" || mod == "win32u.dll" || mod == "user32.dll";
        if (!system && !mod.StartsWith("0x") && Array.IndexOf(runtimes, mod) < 0) root = w;
        if (seen.Count >= 4) continue;
        if (system) { if (seen.Count == 0) seen.Add(w); continue; }
        seen.Add(w);
      }
      stack = string.Join(" < ", seen);
    }
    Marshal.FreeHGlobal(ctx);
  }

  static IntPtr proc; static string symbols;
  // Modules a thread passes through on its way to someone's code: never its owner.
  static string[] runtimes = { "ucrtbase.dll", "msvcrt.dll", "msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll", "combase.dll", "rpcrt4.dll", "ole32.dll", "mswsock.dll", "ws2_32.dll", "sechost.dll", "gdi32.dll", "gdi32full.dll", "shcore.dll", "rtworkq.dll" };
  public static string Run(uint pid, int seconds, int top, uint detail, string symbolPath, int placeSeconds) {
    symbols = string.IsNullOrEmpty(symbolPath) ? null : symbolPath;
    IntPtr process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, false, pid); proc = process;
    if (process == IntPtr.Zero) return "cannot open process " + pid;
    var mods = new IntPtr[2048]; int needed;
    EnumProcessModulesEx(process, mods, mods.Length * IntPtr.Size, out needed, 3);
    for (int i = 0; i < needed / IntPtr.Size; i++) {
      var name = new StringBuilder(260); GetModuleBaseNameW(process, mods[i], name, 260);
      MODULEINFO info; GetModuleInformation(process, mods[i], out info, Marshal.SizeOf(typeof(MODULEINFO)));
      modules.Add(new Module { Name = name.ToString(), Base = (ulong)info.Base.ToInt64(), Size = info.Size });
    }
    var first = Switches(pid); var cycles0 = new Dictionary<uint, ulong>(); var kernel0 = new Dictionary<uint, long>(); var user0 = new Dictionary<uint, long>();
    foreach (var tid in first.Keys) { IntPtr h = OpenThread(THREAD_QUERY_LIMITED, false, tid); ulong c = 0; if (h != IntPtr.Zero) { QueryThreadCycleTime(h, out c); long cr, ex, k, u; if (GetThreadTimes(h, out cr, out ex, out k, out u)) { kernel0[tid] = k; user0[tid] = u; } CloseHandle(h); } cycles0[tid] = c; }
    SymSetOptions(0x2 | 0x4 | 0x10); SymInitializeW(process, symbols, false); foreach (var m in modules) SymLoadModuleExW(process, IntPtr.Zero, m.Name, null, m.Base, (uint)m.Size, IntPtr.Zero, 0);
    // The window: nothing of the process is touched while it is counted. (Reading a
    // thread's context makes that thread run - the kernel has it hand over its own -
    // so a look would be counted as one of its switches.)
    var watch = Stopwatch.StartNew();
    System.Threading.Thread.Sleep(seconds * 1000);
    var second = Switches(pid); double elapsed = watch.Elapsed.TotalSeconds;
    var cycles1 = new Dictionary<uint, ulong>(); var kernel1 = new Dictionary<uint, long>(); var user1 = new Dictionary<uint, long>();
    foreach (var tid in second.Keys) { IntPtr h = OpenThread(THREAD_QUERY_LIMITED, false, tid); ulong c = 0; if (h != IntPtr.Zero) { QueryThreadCycleTime(h, out c); long cr, ex, k, u; if (GetThreadTimes(h, out cr, out ex, out k, out u)) { kernel1[tid] = k; user1[tid] = u; } CloseHandle(h); } cycles1[tid] = c; }
    // After it, for placeSeconds: every thread not yet placed is looked at again and
    // again - a pool thread is whose work it is seen doing (between two pieces of work
    // its stack says nothing).
    var roots = new Dictionary<uint, string>();
    const int looks = 150;
    for (int look = 0; look < looks && placeSeconds > 0; look++) {
      foreach (var tid in second.Keys) {
        if (roots.ContainsKey(tid)) continue;
        IntPtr h = OpenThread(THREAD_QUERY_INFORMATION | THREAD_GET_CONTEXT, false, tid);
        if (h == IntPtr.Zero) continue;
        string stack, root; Walk(process, h, out stack, out root);
        if (root != "") roots[tid] = root;
        CloseHandle(h);
      }
      System.Threading.Thread.Sleep(placeSeconds * 1000 / looks);
    }
    var rows = new List<Tuple<double, string, uint>>();
    foreach (var pair in second) {
      uint tid = pair.Key; Tuple<uint, int, int> before; if (!first.TryGetValue(tid, out before)) continue;
      double wakes = (pair.Value.Item1 - before.Item1) / elapsed;
      IntPtr h = OpenThread(THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED | THREAD_GET_CONTEXT, false, tid);
      ulong c1 = 0; string description = ""; string start = "?"; string stack = ""; string root = ""; long k1 = 0, u1 = 0;
      cycles1.TryGetValue(tid, out c1); kernel1.TryGetValue(tid, out k1); user1.TryGetValue(tid, out u1);
      if (h != IntPtr.Zero) {
        IntPtr text; if (GetThreadDescription(h, out text) >= 0 && text != IntPtr.Zero) { description = Marshal.PtrToStringUni(text); LocalFree(text); }
        IntPtr address; if (NtQueryInformationThread(h, 9, out address, IntPtr.Size, IntPtr.Zero) == 0) start = Where((ulong)address.ToInt64());
        // Where it waits now; and whose it is - as seen now, else as seen during the window.
        Walk(process, h, out stack, out root);
        if (root == "") roots.TryGetValue(tid, out root);
        if (root == null) root = "";
        CloseHandle(h);
      }
      ulong c0 = 0; cycles0.TryGetValue(tid, out c0);
      double mcycles = (c1 - c0) / elapsed / 1e6;
      long kb = 0, ub = 0; kernel0.TryGetValue(tid, out kb); user0.TryGetValue(tid, out ub);
      double kernelMs = (k1 - kb) / 10000.0 / elapsed, userMs = (u1 - ub) / 10000.0 / elapsed;
      rows.Add(Tuple.Create(wakes + mcycles / 1000.0, string.Format("{0,6} {1,7:F1}/s {2,7:F2} Mcyc/s user {7,5:F0} kernel {8,5:F0} ms/s pri {3,2} [{4}] start {5} | waits in {6} | root {9}", tid, wakes, mcycles, pair.Value.Item2, description, start, stack, userMs, kernelMs, root), tid));
    }
    var detailText = new StringBuilder();
    if (detail == 1 && rows.Count > 0) { rows.Sort((a, b) => b.Item1.CompareTo(a.Item1)); detail = rows[0].Item3; }
    if (detail == 2 && rows.Count > 0) { rows.Sort((a, b) => b.Item1.CompareTo(a.Item1)); foreach (var r in rows) if (r.Item2.Contains("start foc-vis-copy")) { detail = r.Item3; break; } }
    if (detail != 0) detailText.AppendLine("stacks of thread " + detail + ":");
    if (detail != 0) {
      IntPtr dh = OpenThread(THREAD_QUERY_INFORMATION | THREAD_GET_CONTEXT, false, detail);
      for (int sample = 0; sample < 10 && dh != IntPtr.Zero; sample++) {
        IntPtr ctx = Marshal.AllocHGlobal(1232 + 16); IntPtr aligned = new IntPtr((ctx.ToInt64() + 15) & ~15L);
        for (int z = 0; z < 1232; z += 4) Marshal.WriteInt32(aligned, z, 0);
        Marshal.WriteInt32(aligned, 0x30, 0x10001F);
        if (GetThreadContext(dh, aligned)) {
          var frame = new STACKFRAME64 { Params = new ulong[4], Reserved = new ulong[3] }; frame.KdHelp.Reserved0 = new ulong[2];
          frame.AddrPC.Offset = (ulong)Marshal.ReadInt64(aligned, 0xF8); frame.AddrPC.Mode = 3;
          frame.AddrStack.Offset = (ulong)Marshal.ReadInt64(aligned, 0x98); frame.AddrStack.Mode = 3;
          frame.AddrFrame.Offset = (ulong)Marshal.ReadInt64(aligned, 0xA0); frame.AddrFrame.Mode = 3;
          var names = new List<string>();
          for (int n = 0; n < 16 && StackWalk64(0x8664, process, dh, ref frame, aligned, IntPtr.Zero, Marshal.GetFunctionPointerForDelegate(table), Marshal.GetFunctionPointerForDelegate(modbase), IntPtr.Zero); n++) { if (frame.AddrPC.Offset == 0) break; names.Add(Named(frame.AddrPC.Offset)); }
          detailText.AppendLine("  sample " + sample + ": " + string.Join(" < ", names));
        }
        Marshal.FreeHGlobal(ctx); System.Threading.Thread.Sleep(37);
      }
      if (dh != IntPtr.Zero) CloseHandle(dh);
    }
    SymCleanup(process); CloseHandle(process);
    rows.Sort((a, b) => b.Item1.CompareTo(a.Item1));
    var sb = new StringBuilder();
    sb.AppendLine(string.Format("{0} threads, sampled {1:F1} s", rows.Count, elapsed));
    for (int i = 0; i < Math.Min(top, rows.Count); i++) sb.AppendLine(rows[i].Item2);
    sb.Append(detailText.ToString());
    return sb.ToString();
  }

  delegate IntPtr TableAccess(IntPtr p, ulong addr);
  delegate ulong ModBase(IntPtr p, ulong addr);
  static TableAccess table = (p, a) => SymFunctionTableAccess64(p, a);
  static ModBase modbase = (p, a) => SymGetModuleBase64(p, a);
}
'@
[ThreadReadout]::Run([uint32]$ProcessId, $Seconds, $Top, [uint32]$Detail, $Symbols, $PlaceSeconds)
