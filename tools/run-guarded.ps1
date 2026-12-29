# Run a long command so that nothing it starts can outlive it (owner 2026-12-06: no endless processes eating the PC).
# The command and every process it starts live in one Windows job object with KILL_ON_JOB_CLOSE. The whole tree is
# killed when (a) any of its ancestor shells dies (e.g. Claude Code reaps a background shell), or (b) -MaxMinutes passes.
# -MaxMemoryGB caps the committed memory of the whole tree: an allocation over it fails inside that process (MemoryError,
# bad_alloc), so a heavy test fails on its own instead of starving the PC. The peak is printed at the end.
# Use:  powershell -NoProfile -ExecutionPolicy Bypass -File tools/run-guarded.ps1 -MaxMinutes 240 -MaxMemoryGB 9 -Command "bash build/t17b/x.sh"
param([Parameter(Mandatory)][string]$Command, [int]$MaxMinutes = 240, [double]$MaxMemoryGB = 0)
$ErrorActionPreference = 'Stop'
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class Job {
  [StructLayout(LayoutKind.Sequential)] struct BASIC { public long a, b; public uint LimitFlags; public UIntPtr c, d; public uint e; public UIntPtr f; public uint g, h; }
  [StructLayout(LayoutKind.Sequential)] struct IO { public ulong a, b, c, d, e, f; }
  [StructLayout(LayoutKind.Sequential)] struct EXT { public BASIC Basic; public IO Io; public UIntPtr p, j, pp, jp; }
  [DllImport("kernel32.dll", SetLastError=true)] static extern IntPtr CreateJobObject(IntPtr a, string n);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool SetInformationJobObject(IntPtr j, int c, ref EXT i, int l);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool AssignProcessToJobObject(IntPtr j, IntPtr p);
  [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
  [DllImport("kernel32.dll")] public static extern bool TerminateJobObject(IntPtr j, uint code);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool QueryInformationJobObject(IntPtr j, int c, out EXT i, int l, IntPtr r);
  public static ulong PeakBytes(IntPtr j) { EXT e; return QueryInformationJobObject(j, 9, out e, Marshal.SizeOf(typeof(EXT)), IntPtr.Zero) ? (ulong)e.jp : 0; }
  public static IntPtr Create(ulong memLimit) {
    IntPtr j = CreateJobObject(IntPtr.Zero, null);
    EXT e = new EXT(); e.Basic.LimitFlags = 0x2000; // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    if (memLimit > 0) { e.Basic.LimitFlags |= 0x200; e.j = (UIntPtr)memLimit; }   // JOB_OBJECT_LIMIT_JOB_MEMORY
    if (!SetInformationJobObject(j, 9, ref e, Marshal.SizeOf(typeof(EXT)))) throw new Exception("SetInformationJobObject " + Marshal.GetLastWin32Error());
    if (!AssignProcessToJobObject(j, GetCurrentProcess())) throw new Exception("AssignProcessToJobObject " + Marshal.GetLastWin32Error());
    return j;
  }
}
"@
# Every ancestor (up to 8): a reaped background shell may be any of them, not just the direct parent.
$ancestors = @(); $all = Get-CimInstance Win32_Process; $id = $PID
for ($i = 0; $i -lt 8; $i++) {
    $p = $all | Where-Object { $_.ProcessId -eq $id }; if (-not $p) { break }
    $id = $p.ParentProcessId; $q = $all | Where-Object { $_.ProcessId -eq $id }
    if (-not $q -or $q.CreationDate -gt $p.CreationDate) { break }   # parent gone or PID reused
    $ancestors += $id
}
# The job counts this script's own commit too, so the cap is MaxMemoryGB on top of it.
$self = [uint64](Get-Process -Id $PID).PrivateMemorySize64
$job = [Job]::Create($(if ($MaxMemoryGB -gt 0) { [uint64]($MaxMemoryGB * 1GB) + $self } else { [uint64]0 }))   # children started from here on are in the job
$psi = New-Object System.Diagnostics.ProcessStartInfo 'C:\Program Files\Git\bin\bash.exe'
$psi.Arguments = '-lc "' + ($Command -replace '\\', '\\' -replace '"', '\"') + '"'
$psi.UseShellExecute = $false   # inherits this script's stdout/stderr
$child = [System.Diagnostics.Process]::Start($psi)
$deadline = (Get-Date).AddMinutes($MaxMinutes)
while (-not $child.HasExited) {
    Start-Sleep -Seconds 5
    $why = $null
    $gone = $ancestors | Where-Object { -not (Get-Process -Id $_ -ErrorAction SilentlyContinue) } | Select-Object -First 1
    if ($gone) { $why = "ancestor shell $gone is gone" }
    elseif ((Get-Date) -gt $deadline) { $why = "over $MaxMinutes minutes" }
    if ($why) {
        Write-Host "run-guarded: $why - killing the whole tree"
        [Job]::TerminateJobObject($job, 1) | Out-Null   # kills the command, everything it started, and this script
    }
}
Write-Host ("run-guarded: peak committed memory of the command tree {0:N0} MiB" -f (([double][Job]::PeakBytes($job) - $self) / 1MB))
exit $child.ExitCode
