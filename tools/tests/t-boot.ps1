# Boots the release floppies again and again, PAL and NTSC, and checks that
# File Manager's window comes up every time (change ntsc-boot-disks). A step
# of every release. Sends no keys; machines run side by side.
#   .\t-boot.ps1                       every UAT disk, 5 boots each way
#   .\t-boot.ps1 -Boots 2 -Only a500   fewer, one machine
#   .\t-boot.ps1 -Dir D:\old           the disks of another folder
#   .\t-boot.ps1 -Check a.png,b.png    only judge saved pictures
# A boot passes when the window's tall vertical lines (divider, scrollers)
# are seen in two pictures in a row: a CLI or a Guru has none. Pictures of
# failed boots are kept as %TEMP%\fm-shots\boot_*.png.
param([int]$Boots = 5, [string[]]$Only, [string]$Dir = 'C:\RetroDev\projects\amiga\winuae',
      [int]$Parallel = 12, [int]$Timeout = 80, [string[]]$Check)
$ErrorActionPreference = 'Stop'
$uae = 'C:\RetroDev\projects\amiga\winuae'
$shots = if ($env:FM_SHOTS) { $env:FM_SHOTS } else { Join-Path $env:TEMP 'fm-shots' }
New-Item -ItemType Directory -Force $shots | Out-Null
$machines = [ordered]@{ # config, the disk offered for it
	a500  = 'A500-512K.uae', 'filemanager-uat.adf'          # KS1.3, 512K
	a500m = 'FM-A500-1M.uae', 'filemanager-uat.adf'         # KS1.3, 1M
	a1200 = 'A1200-KS32.uae', 'filemanager-uat.adf'         # KS3.2
	k13   = 'FM-A500-030.uae', 'filemanager-uat-030.adf'    # KS1.3
	k13m  = 'FM-A500-020-1M.uae', 'filemanager-uat-030.adf' # KS1.3, 1M in all
	k32   = 'FM-A500-K32-030HD.uae', 'filemanager-uat-030.adf' # KS3.2, no HDF
	a4000 = 'FM-A4000-060.uae', 'filemanager-uat-060.adf'   # KS3.2
}
. "$PSScriptRoot\quiet.ps1"
$foreign = Get-Process winuae64 -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowTitle -notmatch '\[fm-(boot|card|dates)-' }
if ($foreign) { throw 'WinUAE is running: close it first.' }
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing @"
using System; using System.Collections.Generic; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices;
public class Boot {
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  struct RECT { public int L, T, R, B; }
  public static Bitmap Shot(IntPtr h) {
    RECT r; if (h == IntPtr.Zero || !GetWindowRect(h, out r) || r.R - r.L < 300) return null;
    var b = new Bitmap(r.R - r.L, r.B - r.T, PixelFormat.Format32bppArgb);
    using (var g = Graphics.FromImage(b)) { IntPtr dc = g.GetHdc(); PrintWindow(h, dc, 2); g.ReleaseHdc(dc); }
    return b;
  }
  // Columns well inside the picture with one unbroken line of another colour
  // than the background over 35% of its height.
  public static int Lines(Bitmap b) {
    int x0 = 16, y0 = 76, w = b.Width - 32, h = b.Height - 136;
    var d = b.LockBits(new Rectangle(x0, y0, w, h), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
    var p = new int[w * h];
    for (int y = 0; y < h; y++) Marshal.Copy(new IntPtr(d.Scan0.ToInt64() + (long)y * d.Stride), p, y * w, w);
    b.UnlockBits(d);
    // The brightest of every four rows: some configs draw black lines in
    // between, unevenly spaced.
    int H = h / 4; var q = new int[w * H];
    for (int y = 0; y < H; y++) for (int x = 0; x < w; x++) {
      int top = -1;
      for (int i = 0; i < 4; i++) { int c = p[(y * 4 + i) * w + x], v = (c >> 16 & 255) + (c >> 8 & 255) + (c & 255); if (v > top) { top = v; q[y * w + x] = c; } }
    }
    var n = new Dictionary<int, int>(); int bg = 0, best = 0, found = 0;
    foreach (int c in q) { int k; n.TryGetValue(c, out k); n[c] = ++k; if (k > best) { best = k; bg = c; } }
    for (int x = w / 6; x < w * 5 / 6; x++) {
      int run = 0, max = 0, last = bg;
      for (int y = 0; y < H; y++) { int c = q[y * w + x]; if (c != bg && c == last) run++; else run = c != bg ? 1 : 0; last = c; if (run > max) max = run; }
      if (max > H * 35 / 100) found++;
    }
    return found;
  }
}
"@
[Boot]::SetProcessDPIAware() | Out-Null
if ($Check) {
	foreach ($f in ($Check -split ',')) { $s = New-Object Drawing.Bitmap $f; $l = [Boot]::Lines($s); $s.Dispose(); '{0,-12} {1} ({2} lines)' -f $(if ($l -ge 3) { 'started' } else { 'NOT started' }), (Split-Path -Leaf $f), $l }
	exit 0
}
$todo = New-Object Collections.Queue
foreach ($i in 1..$Boots) { foreach ($m in $machines.Keys) {
	if ($Only -and ($Only -split ',') -notcontains $m) { continue }
	foreach ($v in 'PAL', 'NTSC') { $todo.Enqueue(@{ m = $m; v = $v; i = $i }) }
} }
$run = @(); $ok = @{}; $bad = @{}; $total = $todo.Count
try {
	while ($todo.Count -or $run.Count) {
		while ($todo.Count -and $run.Count -lt $Parallel) {
			$j = $todo.Dequeue(); $base, $disk = $machines[$j.m]
			$j.b = "$uae\fm-boot-$($j.m)-$($j.v)-$($j.i)"; $j.key = "$disk on $($j.m) ($base) $($j.v)"
			Copy-Item -Force (Join-Path $Dir $disk) "$($j.b).adf"
			Set-ItemProperty "$($j.b).adf" IsReadOnly $false
			$c = @((Get-Content "$uae\$base") | Where-Object { $_ -notmatch '^(floppy1|hardfile2|uaehf0|filesystem2|uaehf1|ntsc)=' } |
				ForEach-Object { $_ -replace '^floppy0=.*', "floppy0=$($j.b).adf" })
			$c = @($c | Where-Object { $_ -notmatch $quietDrop }) + $quietCfg
			if ($j.v -eq 'NTSC') { $c += 'ntsc=true' }
			$c | Set-Content -Encoding ascii "$($j.b).uae"
			$j.p = Start-Process 'C:\Program Files\WinUAE\winuae64.exe' -PassThru -ArgumentList "$($j.b).uae"
			$j.t = Get-Date; $j.seen = 0; $run += $j
		}
		foreach ($z in 1..10) { Start-Sleep -Milliseconds 150; Restore-Focus @($run | ForEach-Object { $_.p.Id }) }
		$left = @()
		foreach ($j in $run) {
			$j.p.Refresh(); $age = ((Get-Date) - $j.t).TotalSeconds; $end = $false
			$s = [Boot]::Shot($j.p.MainWindowHandle)
			if ($s) {
				if ($age -gt 8 -and [Boot]::Lines($s) -ge 3) { $j.seen++ } else { $j.seen = 0 }
				if ($j.seen -ge 2) { $ok[$j.key]++; $end = $true }
				elseif ($age -gt $Timeout) { $bad[$j.key]++; $end = $true; $s.Save("$shots\boot_$($j.m)_$($j.v)_$($j.i).png") }
				$s.Dispose()
			} elseif ($age -gt $Timeout) { $bad[$j.key]++; $end = $true }
			if ($end) { Stop-Process -Id $j.p.Id -Force; $j.p.WaitForExit(); Remove-Item "$($j.b).adf", "$($j.b).uae" } else { $left += $j }
		}
		$run = $left
	}
} finally { foreach ($j in $run) { if (-not $j.p.HasExited) { Stop-Process -Id $j.p.Id -Force } } }
foreach ($k in (@($ok.Keys) + @($bad.Keys) | Sort-Object -Unique)) { '{0,-4} {1}: started {2} of {3}' -f $(if ($bad[$k]) { 'FAIL' } else { 'ok' }), $k, [int]$ok[$k], ([int]$ok[$k] + [int]$bad[$k]) }
$b = ($bad.Values | Measure-Object -Sum).Sum
"$total boots, $([int]$b) failed"
exit [int]($b -gt 0)
