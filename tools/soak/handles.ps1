# The sandbox foobar2000's handles by kind ("Event 212", "Thread 31", ...), for the
# state audit: what a cast leaves behind shows as the kinds that grew. Read-only: the
# system's handle table is read (NtQuerySystemInformation); nothing is opened in the
# process. Kinds are named by this script's own process's handles of the same kind
# number, so a kind it has none of prints as its number.
param([string]$Like = '*fb2k-helper*')
$p = Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object { $_.Path -like $Like } | Select-Object -First 1
if (-not $p) { 'gone'; exit }
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public static class HandleKinds {
  [DllImport("ntdll.dll")] static extern int NtQuerySystemInformation(int cls, IntPtr buffer, int length, out int needed);
  [DllImport("ntdll.dll")] static extern int NtQueryObject(IntPtr handle, int cls, IntPtr buffer, int length, out int needed);

  // SYSTEM_HANDLE_TABLE_ENTRY_INFO_EX (x64): Object, UniqueProcessId, HandleValue,
  // GrantedAccess, CreatorBackTraceIndex, ObjectTypeIndex, HandleAttributes, Reserved.
  const int kEntry = 40;
  const int kExtendedHandles = 64;
  const int kTypeInformation = 2;

  static string NameOf(IntPtr handle) {
    IntPtr room = Marshal.AllocHGlobal(4096);
    try {
      int needed;
      if (NtQueryObject(handle, kTypeInformation, room, 4096, out needed) < 0) return null;
      // OBJECT_TYPE_INFORMATION begins with a UNICODE_STRING: Length, MaximumLength, (pad), Buffer.
      int length = Marshal.ReadInt16(room);
      IntPtr text = Marshal.ReadIntPtr(room, 8);
      return Marshal.PtrToStringUni(text, length / 2);
    } finally { Marshal.FreeHGlobal(room); }
  }

  public static SortedDictionary<string, int> Count(int process) {
    int size = 1 << 22;
    IntPtr table = IntPtr.Zero;
    try {
      for (;;) {
        table = Marshal.AllocHGlobal(size);
        int needed;
        int status = NtQuerySystemInformation(kExtendedHandles, table, size, out needed);
        if (status >= 0) break;
        Marshal.FreeHGlobal(table); table = IntPtr.Zero;
        if (status != unchecked((int)0xC0000004) || size > (1 << 29)) return null;  // not "too small"
        size *= 2;
      }
      long count = Marshal.ReadInt64(table);
      int mine = System.Diagnostics.Process.GetCurrentProcess().Id;
      var kinds = new Dictionary<int, int>();
      var names = new Dictionary<int, string>();
      for (long index = 0; index < count; ++index) {
        IntPtr entry = new IntPtr(table.ToInt64() + 16 + index * kEntry);
        long owner = Marshal.ReadInt64(entry, 8);
        int kind = (ushort)Marshal.ReadInt16(entry, 30);
        if (owner == process) { int n; kinds.TryGetValue(kind, out n); kinds[kind] = n + 1; }
        else if (owner == mine && !names.ContainsKey(kind)) {
          string name = NameOf(new IntPtr(Marshal.ReadInt64(entry, 16)));
          if (name != null) names[kind] = name;
        }
      }
      var result = new SortedDictionary<string, int>();
      foreach (var pair in kinds) {
        string name;
        result[names.TryGetValue(pair.Key, out name) ? name : ("kind " + pair.Key)] = pair.Value;
      }
      return result;
    } finally { if (table != IntPtr.Zero) Marshal.FreeHGlobal(table); }
  }
}
'@
# Handles of a few kinds of our own, so that those kinds have names.
$event = New-Object System.Threading.ManualResetEvent $false
$mutex = New-Object System.Threading.Mutex
$semaphore = New-Object System.Threading.Semaphore 1, 1
$timer = New-Object System.Threading.Timer ([System.Threading.TimerCallback] { })
$kinds = [HandleKinds]::Count($p.Id)
if ($null -eq $kinds) { 'unreadable'; exit }
foreach ($kind in $kinds.GetEnumerator()) { '{0} {1}' -f $kind.Key.Replace(' ', '_'), $kind.Value }
