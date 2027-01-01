# The user interface driven by a script inside the Amiga (FM_SELFTEST=4 in
# fm_selftest.c): no keys are sent from the PC, so it needs neither the
# keyboard nor the front window, and machines run side by side.
#   .\t-card.ps1 -Keys FILE [-Machine a500,a4000] [-Tag name] [-Ntsc]
#                [-Protect] [-Src DIR] [-NoBuild]
# FILE: the script (see fm_selftest.c). DF1: is the disk CARD: from
# card-disk.py; afterwards winuae\fm-card-<tag>-<machine>-data.adf (and
# fm-card-<tag>-orig.adf) are left for "card-disk.py check".
# Different frames of the window are kept as %TEMP%\fm-shots\<tag>_<machine>_NN.png.
# -Disks A,B,-: other data disks (twin-disk.py) in DF1:, DF2:, ... ("-": empty).
# J is the disk of arc-data.py, with archives to be changed; L that of
# deep-data.py, with deeply nested drawers.
# In the script "x 1 B" puts disk B into DF1: and "x 1 -" takes the disk out.
# Afterwards they are winuae\fm-card-<tag>-<machine>-d<letter>.adf.
# -Turbo (with -Disks): the floppies read and write as fast as they can.
# -Two: a second File Manager is started too, and clipboard.device is there.
# -Long: CARD: gets archives with long names (long-data.py), LONG: is a drive
# (a folder of the PC) with some; disk H is an empty FFS floppy, I one with
# long names, K is CARD: (for -Disks and "x 1 H"). Afterwards the drive is obj\adf-card-<tag>\long-<machine>.
# -Report: the program prints its memory audit at the end (FM_REPORT).
# -Protect write-protects DF1:; -Font9: the program sees topaz 9. -Src builds another source tree.
param([Parameter(Mandatory)][string]$Keys, [string[]]$Machine = @('a500'), [string]$Tag = 'card',
      [switch]$Ntsc, [switch]$Protect, [switch]$Font9, [switch]$Report, [switch]$NoBuild, [switch]$Two, [switch]$Long, [switch]$Turbo, [string]$Disks, [string]$Src, [int]$Timeout = 420)
$ErrorActionPreference = 'Stop'
$rep = if ($Report) { '-report' } else { '' }; $def = if ($Report) { ' -DFM_REPORT' } else { '' }
$Machine = $Machine -split ','
$machines = @{
	a500  = '68000', 'A500-512K.uae'          # KS1.3, 512K
	a500m = '68000', 'FM-A500-1M.uae'         # the same with 512K more
	a1200 = '68000', 'A1200-KS32.uae'         # KS3.2
	k13   = '68030', 'FM-A500-030.uae'        # KS1.3
	k13m  = '68030', 'FM-A500-020-1M.uae'     # KS1.3, 1M in all
	k32   = '68030', 'FM-A500-K32-030HD.uae'  # KS3.2; its HDF is left out
	a4000 = '68060', 'FM-A4000-060.uae'       # KS3.2 (in spite of the ROM file's name)
}
$ext  = "C:\Users\fergu\.vscode\extensions\bartmanabyss.amiga-debug-1.8.2\bin\win32"
$root = if ($Src) { (Resolve-Path $Src).Path } else { (Resolve-Path "$PSScriptRoot\..\..").Path }
$uae  = 'C:\RetroDev\projects\amiga\winuae'
$shots = if ($env:FM_SHOTS) { $env:FM_SHOTS } else { Join-Path $env:TEMP 'fm-shots' }
New-Item -ItemType Directory -Force $shots | Out-Null
$env:PATH = "$ext;$ext\opt\bin;$env:PATH"
. "$PSScriptRoot\quiet.ps1"
# (one that is just starting has no title yet: look twice)
foreach ($try in 1..6) {
	$foreign = Get-Process winuae64 -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowTitle -notmatch '\[fm-(card|dates|boot)-' }
	if (-not $foreign -or @($foreign | Where-Object { $_.MainWindowTitle }).Count) { break }
	Start-Sleep 2
}
if ($foreign) { throw 'WinUAE is running: close it first.' }
Add-Type -AssemblyName System.Drawing
Add-Type @"
using System; using System.Runtime.InteropServices;
public class Win {
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint f);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  public struct RECT { public int L, T, R, B; }
}
"@
[Win]::SetProcessDPIAware() | Out-Null
function Exe2Adf([string]$exe, [string]$adf, [string]$label, [string]$dir) {
	$log = cmd /c "`"$ext\exe2adf.exe`" -i `"$exe`" -a `"$adf`" -l $label -d `"$dir`" 2>&1" | Out-String
	if ($LASTEXITCODE -or $log -match '\[ERROR\]') { throw "exe2adf failed: $log" }
}
# One frame of a machine's window, kept if it differs from the last one.
function Frame($r) {
	$r.p.Refresh(); $h = $r.p.MainWindowHandle
	if ($h -eq [IntPtr]::Zero) { return }
	$q = New-Object Win+RECT; [Win]::GetWindowRect($h, [ref]$q) | Out-Null
	$w = $q.R - $q.L; $ht = $q.B - $q.T
	if ($w -lt 300) { return }
	$b = New-Object Drawing.Bitmap $w, $ht
	$g = [Drawing.Graphics]::FromImage($b); $dc = $g.GetHdc()
	[Win]::PrintWindow($h, $dc, 2) | Out-Null
	$g.ReleaseHdc($dc); $g.Dispose()
	$c = $b.Clone((New-Object Drawing.Rectangle 16, 72, ($w - 32), ($ht - 128)), $b.PixelFormat); $b.Dispose()
	$ms = New-Object IO.MemoryStream; $c.Save($ms, [Drawing.Imaging.ImageFormat]::Png); $c.Dispose()
	$sum = [BitConverter]::ToString([Security.Cryptography.MD5]::Create().ComputeHash($ms.ToArray()))
	# a frame seen twice in a row is a held one ("s")
	if ($sum -eq $r.last -and $sum -ne $r.kept) {
		$r.kept = $sum; $r.n++
		[IO.File]::WriteAllBytes((Join-Path $shots ('{0}_{1}_{2:00}.png' -f $Tag, $r.m, $r.n)), $ms.ToArray())
	}
	$r.last = $sum
}

. "$PSScriptRoot\..\bootadf.ps1"
if (-not (Test-Path "$PSScriptRoot\..\oneplane\OnePlane")) { Build-OnePlane }
foreach ($c in ($Machine | ForEach-Object { $machines[$_][0] } | Select-Object -Unique)) {
	if ($NoBuild) { break }
	New-Item -ItemType Directory -Force "$root\obj\card$rep-$c", "$root\out\card$rep-$c" | Out-Null
	Push-Location $root
	try { $log = cmd /c "gnumake -j 8 CPU=$c OBJDIR=obj/card$rep-$c program=out/card$rep-$c/FileManager ""DEFS=-DFM_SELFTEST=4$def"" 2>&1" } finally { Pop-Location }
	$log | Where-Object { $_ -match 'warning|error' }
	if ($LASTEXITCODE) { throw "build failed ($c)" }
}
$work = "$root\obj\adf-card-$Tag"
if (Test-Path $work) { Remove-Item -Recurse -Force $work }
New-Item -ItemType Directory -Force "$work\boot\l", "$work\data" | Out-Null
Copy-Item $Keys "$work\boot\keys.txt"
[IO.File]::WriteAllText("$work\boot\keys.txt", ((Get-Content -Raw $Keys) -replace "`r`n", "`n"))
if ($Font9) { [IO.File]::WriteAllText("$work\boot\keys.txt", "F`n" + [IO.File]::ReadAllText("$work\boot\keys.txt")) }
& python -I "$PSScriptRoot\adf-get.py" "$uae\test-df1-wb13.adf" 'l/Ram-Handler' "$work\boot\l\Ram-Handler"
if ($Two) {
	New-Item -ItemType Directory -Force "$work\boot\c", "$work\boot\devs\clipboards" | Out-Null
	foreach ($f in 'c/Run', 'devs/clipboard.device') { & python -I "$PSScriptRoot\adf-get.py" "$uae\workbench-boot.adf" $f "$work\boot\$f"; if ($LASTEXITCODE) { throw "$f not found" } }
}
& python "$PSScriptRoot\card-disk.py" stage "$work\data"
if ($Long) { & python "$PSScriptRoot\long-data.py" make $work; if ($LASTEXITCODE) { throw 'long-data.py failed' } }
if ($Disks) { & python "$PSScriptRoot\twin-disk.py" make $work; if ($LASTEXITCODE) { throw 'twin-disk.py failed' } }
if ($Disks -match 'J') { & python "$PSScriptRoot\arc-data.py" make $work; if ($LASTEXITCODE) { throw 'arc-data.py failed' } }
if ($Disks -match 'L') { & python "$PSScriptRoot\deep-data.py" make $work; if ($LASTEXITCODE) { throw 'deep-data.py failed' } }
$orig = "$uae\fm-card-$Tag-orig.adf"
Exe2Adf "$work\data\b\plain" "$work\orig.adf" 'CARD' "$work\data"
& python "$PSScriptRoot\card-disk.py" mark "$work\orig.adf"
Copy-Item -Force "$work\orig.adf" $orig
$runs = foreach ($m in $Machine) {
	$cpu, $base = $machines[$m]
	$b = "$uae\fm-card-$Tag-$m"
	if (Test-Path "$b-data.adf") { Set-ItemProperty "$b-data.adf" IsReadOnly $false }
	Copy-Item -Force $orig "$b-data.adf"
	if ($Protect) { Set-ItemProperty "$b-data.adf" IsReadOnly $true }
	$stage = "$work\boot-$m"; Copy-Item -Recurse "$work\boot" $stage
	if ($Disks -or $Long) { # "x 1 B" -> the machine's own copy of disk B
		$t = [IO.File]::ReadAllText("$stage\keys.txt") -replace '(?m)^x (\d) -$', 'x floppy$1 ""'
		$t = [regex]::Replace($t, '(?m)^x (\d) ([A-L])$', { param($q) ("x floppy{0} `"{1}-d{2}.adf`"" -f $q.Groups[1].Value, ($b -replace '\\', '/'), $q.Groups[2].Value) })
		[IO.File]::WriteAllText("$stage\keys.txt", $t)
	}
	New-BootAdf "$root\out\card$rep-$cpu\FileManager" "$b.adf" $stage ($cpu -eq '68000')
	if ($Two) {
		& python -I "$PSScriptRoot\..\adfdisk.py" startup "$b.adf" 'Run FileManager' 'FileManager'
		if ($LASTEXITCODE) { throw 'startup-sequence failed' }
	}
	$cfg = (Get-Content "$uae\$base") | Where-Object { $_ -notmatch '^(floppy1|hardfile2|uaehf0|filesystem2|uaehf1|ntsc)=' } |
		ForEach-Object { $_ -replace '^floppy0=.*', "floppy0=$b.adf" }
	if ($Disks) {
		Copy-Item -Force $orig "$b-dK.adf"
		$cfg = @($cfg | Where-Object { $_ -notmatch '^(floppy[123]type|nr_floppies|boot_rom_uae|uaeboard)=' }) + 'boot_rom_uae=full', "floppy_speed=$(if ($Turbo) { 0 } else { 100 })"
		foreach ($l in 'ABCDEF'.ToCharArray()) { Copy-Item -Force "$work\d$l.adf" "$b-d$l.adf" }
		if ($Disks -match 'J') { foreach ($l in 'G', 'J') { Copy-Item -Force "$work\d$l.adf" "$b-d$l.adf" } }
		if ($Disks -match 'L') { Copy-Item -Force "$work\dL.adf" "$b-dL.adf" }
		$i = 0
		foreach ($d in ($Disks -split ',')) { $i++; $cfg += "floppy${i}type=0", "floppy$i=$(if ($d -ne '-') { "$b-d$d.adf" })" }
		$cfg += "nr_floppies=$($i + 1)"
	} else { $cfg += "floppy1=$b-data.adf" }
	$cfg = @($cfg | Where-Object { $_ -notmatch $quietDrop }) + $quietCfg
	if ($Long) {
		$ld = "$work\long-$m"; & robocopy "$work\longdisk" $ld /E /NFL /NDL /NJH /NJS | Out-Null
		foreach ($l in 'H', 'I') { Copy-Item -Force "$work\d$l.adf" "$b-d$l.adf" }
		$cfg = @($cfg | Where-Object { $_ -notmatch '^(boot_rom_uae|uaeboard)=' }) + 'boot_rom_uae=full', "filesystem2=rw,LH0:LONG:$ld,-128", "uaehf0=dir,rw,LH0:LONG:$ld,-128"
	}
	if ($Ntsc) { $cfg += 'ntsc=true' }
	$cfg | Set-Content -Encoding ascii "$b.uae"
	Get-ChildItem $shots -Filter "${Tag}_${m}_*.png" | Remove-Item
	@{ m = $m; p = (Start-Process 'C:\Program Files\WinUAE\winuae64.exe' -PassThru -ArgumentList "$b.uae"); b = $b; n = 0; last = ''; kept = ''; done = $false }
}
$end = (Get-Date).AddSeconds($Timeout); $k = 0
try {
	while (($runs | Where-Object { -not $_.done }) -and (Get-Date) -lt $end) {
		foreach ($z in 1..7) { Start-Sleep -Milliseconds 100; Restore-Focus @($runs | ForEach-Object { $_.p.Id }) }
		$k++
		foreach ($r in $runs) {
			if ($r.done) { continue }
			Frame $r
			if ($k % 5) { continue }
			cmd /c "python -I `"$PSScriptRoot\adf-get.py`" `"$($r.b).adf`" result.txt `"$work\$($r.m).txt`" >nul 2>nul"
			if ((Test-Path "$work\$($r.m).txt") -and (Get-Item "$work\$($r.m).txt").Length) { Start-Sleep 2; $r.done = $true; Stop-Process -Id $r.p.Id -Force }
		}
	}
} finally { foreach ($r in $runs) { if (-not $r.p.HasExited) { Stop-Process -Id $r.p.Id -Force } } }
foreach ($r in $runs) {
	Set-ItemProperty "$($r.b)-data.adf" IsReadOnly $false
	"$($r.m): $(if ($r.done) { 'script finished' } else { 'NOT FINISHED' }), $($r.n) frames"
}
