# Who makes a process's page faults: each fault the system adds a page for, with the instruction that
# made it, the address it touched and the thread (Windows' working-set watch: InitializeProcessForWsWatch,
# GetWsChangesEx - no administrator, no ETW). Counted by thread, by code (module!function), by memory
# (image, mapped file, heap, a thread's stack, other private memory by its allocation's size), and how
# many landed on a page that had already faulted in the window (memory given back and taken again).
#
# A sample, not a count: measured against the process's own count (2026-12-03), the watch records every
# fault on mapped memory, about two in three on heap memory given back and taken again, one in three on
# heap memory touched the first time, and one in eight on fresh private memory (the system's fast way
# for those skips the watch). Within one kind of memory its shares are right; "the process's own count"
# in the first line says how much it missed. (Each fault's call stack needs ETW: an elevated trace.)
#
# NOT read-only: the watch, once on, stays on in that process until it ends. Sandbox only: refuses any
# foobar2000 outside a folder named fb2k-helper or fb2k-probe (never the user's own player).
# usage: faults.ps1 [-Like fb2k-helper] [-Delay 14] [-Seconds 16] [-Top 25] [-Symbols <path>] [-Every 5] -Out <file>
# -Every N: also the faults of the busiest threads every N seconds (what changes when).
# (or: python -I tools/soak/foc_perf.py faults)
param([string]$Like = 'fb2k-helper', [int]$Delay = 14, [int]$Seconds = 16, [int]$Top = 25, [string]$Symbols = '', [string]$Out, [int]$Every = 0)

$debuggers = 'C:\Program Files (x86)\Windows Kits\10\Debuggers\x64'
if ($Symbols -eq '') { $Symbols = 'srv*' + (Join-Path $env:LOCALAPPDATA 'foc-symbols') + '*https://msdl.microsoft.com/download/symbols' }

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;

public static class FaultWatch {
  [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint access, bool inherit, uint id);
  [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenThread(uint access, bool inherit, uint id);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr LoadLibraryW([MarshalAs(UnmanagedType.LPWStr)] string path);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool K32InitializeProcessForWsWatch(IntPtr process);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool K32GetWsChangesEx(IntPtr process, IntPtr buffer, ref uint cb);
  [DllImport("kernel32.dll")] static extern bool K32GetProcessMemoryInfo(IntPtr process, out PMC counters, uint cb);
  [DllImport("kernel32.dll")] static extern UIntPtr VirtualQueryEx(IntPtr process, IntPtr address, out MBI info, UIntPtr length);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern uint K32GetMappedFileNameW(IntPtr process, IntPtr address, StringBuilder name, uint size);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool ReadProcessMemory(IntPtr process, IntPtr address, byte[] buffer, IntPtr size, out IntPtr read);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern int GetThreadDescription(IntPtr thread, out IntPtr text);
  [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr p);
  [DllImport("ntdll.dll")] static extern int NtQueryInformationThread(IntPtr thread, int cls, byte[] info, int len, IntPtr ret);
  [DllImport("ntdll.dll")] static extern int NtQueryInformationProcess(IntPtr process, int cls, byte[] info, int len, IntPtr ret);
  [DllImport("psapi.dll", CharSet = CharSet.Unicode)] static extern bool EnumProcessModulesEx(IntPtr p, IntPtr[] mods, int cb, out int needed, uint filter);
  [DllImport("psapi.dll", CharSet = CharSet.Unicode)] static extern uint GetModuleBaseNameW(IntPtr p, IntPtr mod, StringBuilder name, int size);
  [DllImport("psapi.dll", CharSet = CharSet.Unicode)] static extern uint GetModuleFileNameExW(IntPtr p, IntPtr mod, StringBuilder name, int size);
  [DllImport("psapi.dll")] static extern bool GetModuleInformation(IntPtr p, IntPtr mod, out MODULEINFO info, int cb);
  [DllImport("dbghelp.dll", CharSet = CharSet.Unicode)] static extern bool SymInitializeW(IntPtr p, string path, bool invade);
  [DllImport("dbghelp.dll", CharSet = CharSet.Unicode)] static extern bool SymFromAddrW(IntPtr p, ulong addr, out ulong disp, IntPtr info);
  [DllImport("dbghelp.dll")] static extern uint SymSetOptions(uint options);
  [DllImport("dbghelp.dll", CharSet = CharSet.Unicode)] static extern ulong SymLoadModuleExW(IntPtr p, IntPtr file, string image, string module, ulong baseOfDll, uint size, IntPtr data, uint flags);
  [DllImport("dbghelp.dll")] static extern bool SymCleanup(IntPtr p);

  [StructLayout(LayoutKind.Sequential)] struct MODULEINFO { public IntPtr Base; public uint Size; public IntPtr Entry; }
  [StructLayout(LayoutKind.Sequential)] struct MBI { public ulong BaseAddress, AllocationBase; public uint AllocationProtect; public ushort PartitionId, Pad; public ulong RegionSize; public uint State, Protect, Type, Pad2; }
  [StructLayout(LayoutKind.Sequential)] struct PMC { public uint cb, PageFaultCount; public UIntPtr PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage, QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage; }

  class Module { public string Name, Path; public ulong Base, Size; }
  class Thread { public string Name; public ulong StackAllocation; }
  static List<Module> modules = new List<Module>();
  static Dictionary<ulong, Thread> threads = new Dictionary<ulong, Thread>();
  static Dictionary<ulong, ulong> allocationSizes = new Dictionary<ulong, ulong>();
  static HashSet<ulong> heaps = new HashSet<ulong>();
  static IntPtr process;

  static void Modules() {
    modules.Clear();
    var mods = new IntPtr[4096]; int needed;
    if (!EnumProcessModulesEx(process, mods, mods.Length * IntPtr.Size, out needed, 3)) return;
    for (int i = 0; i < needed / IntPtr.Size; i++) {
      var name = new StringBuilder(260); GetModuleBaseNameW(process, mods[i], name, 260);
      var path = new StringBuilder(1024); GetModuleFileNameExW(process, mods[i], path, 1024);
      MODULEINFO info; GetModuleInformation(process, mods[i], out info, Marshal.SizeOf(typeof(MODULEINFO)));
      modules.Add(new Module { Name = name.ToString(), Path = path.ToString(), Base = (ulong)info.Base.ToInt64(), Size = info.Size });
    }
  }

  static Module ModuleOf(ulong address) {
    foreach (var m in modules) if (address >= m.Base && address < m.Base + m.Size) return m;
    return null;
  }

  static string Where(ulong address) {
    if (address >= 0xFFFF800000000000UL) return "(kernel)";
    var m = ModuleOf(address);
    return m == null ? "0x" + address.ToString("x") : m.Name + "+0x" + (address - m.Base).ToString("x");
  }

  static ulong ReadPointer(ulong address) {
    var bytes = new byte[8]; IntPtr read;
    return ReadProcessMemory(process, new IntPtr((long)address), bytes, new IntPtr(8), out read) ? BitConverter.ToUInt64(bytes, 0) : 0;
  }

  // The process's heaps, from its PEB (x64: NumberOfHeaps at 0xE8, ProcessHeaps at 0xF0).
  static void Heaps() {
    var info = new byte[48];
    if (NtQueryInformationProcess(process, 0, info, info.Length, IntPtr.Zero) != 0) return;
    ulong peb = BitConverter.ToUInt64(info, 8);
    var count = new byte[4]; IntPtr read;
    if (!ReadProcessMemory(process, new IntPtr((long)peb + 0xE8), count, new IntPtr(4), out read)) return;
    ulong list = ReadPointer(peb + 0xF0);
    for (uint i = 0; i < BitConverter.ToUInt32(count, 0) && i < 256; i++) heaps.Add(ReadPointer(list + 8 * i));
  }

  static Thread ThreadOf(ulong tid) {
    Thread t;
    if (threads.TryGetValue(tid, out t)) return t;
    t = new Thread { Name = "(gone)" };
    IntPtr h = OpenThread(0x40 | 0x800, false, (uint)tid);  // query information, query limited
    if (h != IntPtr.Zero) {
      string description = "";
      IntPtr text; if (GetThreadDescription(h, out text) >= 0 && text != IntPtr.Zero) { description = Marshal.PtrToStringUni(text); LocalFree(text); }
      var start = new byte[8];
      string from = NtQueryInformationThread(h, 9, start, 8, IntPtr.Zero) == 0 ? Where(BitConverter.ToUInt64(start, 0)) : "?";
      var basic = new byte[48];
      if (NtQueryInformationThread(h, 0, basic, basic.Length, IntPtr.Zero) == 0) t.StackAllocation = ReadPointer(BitConverter.ToUInt64(basic, 8) + 0x1478);  // TEB DeallocationStack
      t.Name = (description == "" ? "" : "[" + description + "] ") + "start " + from.Split('+')[0];
      CloseHandle(h);
    }
    threads[tid] = t;
    return t;
  }

  // An allocation's whole reserved size: its regions walked from its base.
  static ulong AllocationSize(ulong allocationBase) {
    ulong size;
    if (allocationSizes.TryGetValue(allocationBase, out size)) return size;
    ulong at = allocationBase; size = 0;
    for (int n = 0; n < 4096; n++) {
      MBI m; if (VirtualQueryEx(process, new IntPtr((long)at), out m, new UIntPtr((uint)Marshal.SizeOf(typeof(MBI)))) == UIntPtr.Zero) break;
      if (m.AllocationBase != allocationBase) break;
      size += m.RegionSize; at = m.BaseAddress + m.RegionSize;
    }
    allocationSizes[allocationBase] = size;
    return size;
  }

  static string Kb(ulong bytes) { return bytes >= (1UL << 20) ? (bytes / 1048576.0).ToString("F1") + " MB" : (bytes / 1024) + " KB"; }

  static string MemoryOf(ulong va) {
    if (va >= 0xFFFF800000000000UL) return "(kernel)";
    MBI m;
    if (VirtualQueryEx(process, new IntPtr((long)va), out m, new UIntPtr((uint)Marshal.SizeOf(typeof(MBI)))) == UIntPtr.Zero) return "(not queried)";
    if (m.State != 0x1000) return "(freed since)";
    if (m.Type == 0x1000000) { var mod = ModuleOf(va); return "image " + (mod == null ? "?" : mod.Name); }
    if (m.Type == 0x40000) {
      var name = new StringBuilder(1024);
      return K32GetMappedFileNameW(process, new IntPtr((long)va), name, 1024) > 0 ? "mapped " + System.IO.Path.GetFileName(name.ToString()) : "mapped section (no file) " + Kb(AllocationSize(m.AllocationBase));
    }
    if (heaps.Contains(m.AllocationBase)) return "heap (its first segment)";
    foreach (var t in threads) if (t.Value.StackAllocation == m.AllocationBase) return "stack";
    return "private " + Kb(AllocationSize(m.AllocationBase)) + ((m.Protect & 0xF0) != 0 ? " exec" : "");
  }

  class Fault { public ulong Pc, Va, Tid; public double At; }

  public static string Run(string like, int delay, int seconds, int top, string debuggers, string symbolPath, int every) {
    var watch = Stopwatch.StartNew();
    Process target = null;
    while (watch.Elapsed.TotalSeconds < 120 && target == null) {
      foreach (var p in Process.GetProcessesByName("foobar2000")) {
        string path = ""; try { path = p.MainModule.FileName; } catch { }
        if (path.IndexOf("fb2k-helper", StringComparison.OrdinalIgnoreCase) < 0 && path.IndexOf("fb2k-probe", StringComparison.OrdinalIgnoreCase) < 0) continue;
        if (path.IndexOf(like, StringComparison.OrdinalIgnoreCase) < 0) continue;
        target = p;
      }
      if (target == null) System.Threading.Thread.Sleep(200);
    }
    if (target == null) return "no sandbox foobar2000 seen";
    System.Threading.Thread.Sleep(delay * 1000);
    process = OpenProcess(0x400 | 0x200 | 0x10, false, (uint)target.Id);  // query, set information, read memory
    if (process == IntPtr.Zero) return "cannot open " + target.Id;
    Modules(); Heaps();
    if (!K32InitializeProcessForWsWatch(process)) return "watch refused: " + Marshal.GetLastWin32Error();
    var faults = new List<Fault>(1 << 16);
    var regionOf = new List<string>(1 << 16);
    const int entry = 32;
    uint capacity = 1u << 20;
    IntPtr buffer = Marshal.AllocHGlobal((int)capacity);
    long lost = 0;
    PMC counters; K32GetProcessMemoryInfo(process, out counters, (uint)Marshal.SizeOf(typeof(PMC)));
    uint pf0 = counters.PageFaultCount;
    var window = Stopwatch.StartNew();
    while (window.Elapsed.TotalSeconds < seconds) {
      uint cb = capacity;
      if (K32GetWsChangesEx(process, buffer, ref cb)) {
        for (int i = 0; ; i++) {
          ulong pc = (ulong)Marshal.ReadInt64(buffer, i * entry);
          ulong va = (ulong)Marshal.ReadInt64(buffer, i * entry + 8);
          if (pc == 0) { lost += (long)va; break; }
          var f = new Fault { Pc = pc, Va = va, Tid = (ulong)Marshal.ReadInt64(buffer, i * entry + 16), At = window.Elapsed.TotalSeconds };
          faults.Add(f);
          ThreadOf(f.Tid);
          regionOf.Add(MemoryOf(va));
        }
      } else {
        int error = Marshal.GetLastWin32Error();
        if (error == 122) { Marshal.FreeHGlobal(buffer); capacity = Math.Max(capacity * 2, cb); buffer = Marshal.AllocHGlobal((int)capacity); continue; }
        if (error != 259) return "GetWsChangesEx failed: " + error;
      }
      System.Threading.Thread.Sleep(5);
    }
    double elapsed = window.Elapsed.TotalSeconds;
    K32GetProcessMemoryInfo(process, out counters, (uint)Marshal.SizeOf(typeof(PMC)));
    uint pf1 = counters.PageFaultCount;
    Marshal.FreeHGlobal(buffer);
    Modules();

    // Names for the code that faulted.
    LoadLibraryW(System.IO.Path.Combine(debuggers, "dbghelp.dll"));
    SymSetOptions(0x2 | 0x4 | 0x10 | 0x200);  // undecorate, deferred loads, line numbers off-ish, fail critical errors
    SymInitializeW(process, symbolPath, false);
    foreach (var m in modules) SymLoadModuleExW(process, IntPtr.Zero, m.Path, m.Name, m.Base, (uint)m.Size, IntPtr.Zero, 0);
    var names = new Dictionary<ulong, string>();
    IntPtr info = Marshal.AllocHGlobal(88 + 2 * 1024);
    Func<ulong, string> name = pc => {
      string n; if (names.TryGetValue(pc, out n)) return n;
      for (int z = 0; z < 88 + 2 * 1024; z += 4) Marshal.WriteInt32(info, z, 0);
      Marshal.WriteInt32(info, 0, 88); Marshal.WriteInt32(info, 80, 1024);
      ulong disp; n = Where(pc);
      if (pc < 0xFFFF800000000000UL && SymFromAddrW(process, pc, out disp, info)) n = n.Split('+')[0] + "!" + Marshal.PtrToStringUni(new IntPtr(info.ToInt64() + 84));
      names[pc] = n; return n;
    };

    var sb = new StringBuilder();
    sb.AppendLine(string.Format("watched {0:F1} s: {1} faults recorded ({2:F0}/s), the process's own count {3:F0}/s, lost {4}", elapsed, faults.Count, faults.Count / elapsed, (pf1 - pf0) / elapsed, lost));
    Action<string, Func<int, string>> table = (title, key) => {
      var counts = new Dictionary<string, int>();
      for (int i = 0; i < faults.Count; i++) { string k = key(i); int c; counts.TryGetValue(k, out c); counts[k] = c + 1; }
      sb.AppendLine(title);
      foreach (var kv in counts.OrderByDescending(kv => kv.Value).Take(top)) sb.AppendLine(string.Format("  {0,7:F1}/s  {1}", kv.Value / elapsed, kv.Key));
    };
    table("by thread:", i => faults[i].Tid + " " + threads[faults[i].Tid].Name);
    table("by code:", i => name(faults[i].Pc));
    table("by memory:", i => regionOf[i]);
    table("by thread | code | memory:", i => threads[faults[i].Tid].Name + " | " + name(faults[i].Pc) + " | " + regionOf[i]);
    // Pages faulted more than once in the window: given back (decommitted, trimmed, unmapped) and touched again.
    var pages = new Dictionary<ulong, int>();
    foreach (var f in faults) { ulong page = f.Va >> 12; int c; pages.TryGetValue(page, out c); pages[page] = c + 1; }
    int again = faults.Count - pages.Count;
    sb.AppendLine(string.Format("pages: {0} distinct; {1} faults ({2:F1}/s) on a page already faulted in the window", pages.Count, again, again / elapsed));
    var againBy = new Dictionary<string, int>(); var seen = new HashSet<ulong>();
    for (int i = 0; i < faults.Count; i++) { if (!seen.Add(faults[i].Va >> 12)) { string k = regionOf[i]; int c; againBy.TryGetValue(k, out c); againBy[k] = c + 1; } }
    sb.AppendLine("faulted again, by memory:");
    foreach (var kv in againBy.OrderByDescending(kv => kv.Value).Take(top)) sb.AppendLine(string.Format("  {0,7:F1}/s  {1}", kv.Value / elapsed, kv.Key));
    if (every > 0) {
      // The busiest threads, a column each, a row every `every` seconds (faults a second).
      var busiest = faults.GroupBy(f => f.Tid).OrderByDescending(g => g.Count()).Take(6).Select(g => g.Key).ToList();
      sb.AppendLine("faults a second, every " + every + " s, by thread:");
      for (int c = 0; c < busiest.Count; c++) sb.AppendLine(string.Format("  [{0}] {1} {2}", c, busiest[c], threads[busiest[c]].Name));
      for (double from = 0; from < elapsed; from += every) {
        var line = new StringBuilder(string.Format("  {0,5:F0} s", from));
        double to = from + every;
        foreach (var tid in busiest) line.Append(string.Format(" {0,7:F0}", faults.Count(f => f.Tid == tid && f.At >= from && f.At < to) / (double)every));
        line.Append(string.Format("   all {0,7:F0}", faults.Count(f => f.At >= from && f.At < to) / (double)every));
        sb.AppendLine(line.ToString());
      }
    }
    Marshal.FreeHGlobal(info);
    SymCleanup(process); CloseHandle(process);
    return sb.ToString();
  }
}
'@

$result = [FaultWatch]::Run($Like, $Delay, $Seconds, $Top, $debuggers, $Symbols, $Every)
if ($Out) { Set-Content -Path $Out -Value $result } else { $result }
