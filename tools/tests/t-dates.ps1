# Self-test of what a copy keeps: dates (change keep-file-dates) and comments
# (keep-file-comments). Builds with DEFS=-DFM_SELFTEST=2 into its own folders,
# puts that on a boot floppy per machine and runs the machines side by side.
# The program starts from the startup-sequence, writes DF0:result.txt and
# exits: no keys are sent and nothing depends on which window is in front.
# The archives it makes are checked on the PC afterwards (check-pack.py).
#   .\t-dates.ps1                 all machines
#   .\t-dates.ps1 a500 k32        some of them
#   .\t-dates.ps1 a500 -Time    what dates and comments cost instead (minutes)
#   -Keep leaves the floppies and configs in winuae\ (fm-dates-*)
# KS1.3 loads RAM: from L:Ram-Handler, which the boot floppy lacks: it is
# taken from the WB1.3 disk image in winuae\ (it stays on this machine).
param([Parameter(ValueFromRemainingArguments)][string[]]$Names, [switch]$Time, [switch]$Keep, [int]$Timeout = 540)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\quiet.ps1"
$machines = [ordered]@{
	a500  = '68000', 'A500-512K.uae'          # KS1.3, 512K
	a1200 = '68000', 'A1200-KS32.uae'         # KS3.2 (in spite of the ROM file's name)
	k13   = '68030', 'FM-A500-030.uae'        # KS1.3
	k32   = '68030', 'FM-A500-K32-030HD.uae'  # KS3.2 and PC0:; its HDF is left out
	a4000 = '68060', 'FM-A4000-060.uae'       # KS3.2 (in spite of the ROM file's name)
}
if (-not $Names) { $Names = @($machines.Keys) }
$ext  = "C:\Users\fergu\.vscode\extensions\bartmanabyss.amiga-debug-1.8.2\bin\win32"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$uae  = 'C:\RetroDev\projects\amiga\winuae'
$env:PATH = "$ext;$ext\opt\bin;$env:PATH"
# The user's own WinUAE stays alone (it may use the same hard disk image).
if (Get-Process winuae64 -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowTitle -and $_.MainWindowTitle -notmatch '\[fm-(card|dates|boot)-' }) { throw 'WinUAE is running: close it first.' }

Set-Location $root
$mode = if ($Time) { 3 } else { 2 }
# Compile the CPUs side by side.
$builds = foreach ($c in ($Names | ForEach-Object { $machines[$_][0] } | Select-Object -Unique)) {
	New-Item -ItemType Directory -Force "obj\dates$mode-$c", "out\dates-$c" | Out-Null
	Remove-Item "out\dates-$c\*"
	$p = Start-Process gnumake -NoNewWindow -PassThru -WorkingDirectory $root -RedirectStandardOutput "obj\dates$mode-$c\make.log" -RedirectStandardError "obj\dates$mode-$c\make.err" `
		-ArgumentList "CPU=$c", "OBJDIR=obj/dates$mode-$c", "program=out/dates-$c/FileManager", "DEFS=-DFM_SELFTEST=$mode"
	$null = $p.Handle # keeps ExitCode readable
	@{ p = $p; c = $c }
}
foreach ($b in $builds) {
	$b.p.WaitForExit()
	Get-Content "obj\dates$mode-$($b.c)\make.err" | Where-Object { $_ -match 'warning|error' }
	if ($b.p.ExitCode) { throw "build failed ($($b.c)): obj\dates$mode-$($b.c)\make.err" }
}

. "$PSScriptRoot\..\bootadf.ps1"
if (-not (Test-Path "$PSScriptRoot\..\oneplane\OnePlane")) { Build-OnePlane }
$stage = "$root\obj\adf-dates"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force "$stage\ZipTest", "$stage\LhaTest", "$stage\Notes", "$stage\l" | Out-Null
Copy-Item "$PSScriptRoot\adfdata\ZipTest\amiga.zip" "$stage\ZipTest"
Copy-Item "$PSScriptRoot\adfdata\LhaTest\lh5.lha" "$stage\LhaTest"
Copy-Item "$PSScriptRoot\note-fixtures\*" "$stage\Notes"
& python -I "$PSScriptRoot\adf-get.py" "$uae\test-df1-wb13.adf" 'l/Ram-Handler' "$stage\l\Ram-Handler"
if ($LASTEXITCODE) { throw 'no Ram-Handler' }

$runs = foreach ($n in $Names) {
	$cpu, $base = $machines[$n]
	$adf = "$uae\fm-dates-$n.adf"; $cfg = "$uae\fm-dates-$n.uae"
	$st = "$stage-$n"; if (Test-Path $st) { Remove-Item -Recurse -Force $st }
	Copy-Item -Recurse $stage $st
	New-BootAdf "$root\out\dates-$cpu\FileManager" $adf $st ($cpu -eq '68000')
	(@((Get-Content "$uae\$base") | Where-Object { $_ -notmatch '^(floppy1|hardfile2|uaehf0)=' -and $_ -notmatch $quietDrop } |
		ForEach-Object { $_ -replace '^floppy0=.*', "floppy0=$adf" }) + $quietCfg) | Set-Content -Encoding ascii $cfg
	$p = Start-Process 'C:\Program Files\WinUAE\winuae64.exe' -PassThru -ArgumentList $cfg
	@{ n = $n; p = $p; adf = $adf; cfg = $cfg; res = "$root\obj\dates-$n.txt"; done = $false }
}
foreach ($r in $runs) { Remove-Item $r.res -ErrorAction SilentlyContinue }
$end = (Get-Date).AddSeconds($Timeout)
try {
	while (($runs | Where-Object { -not $_.done }) -and (Get-Date) -lt $end) {
		foreach ($z in 1..25) { Start-Sleep -Milliseconds 200; Restore-Focus @($runs | ForEach-Object { $_.p.Id }) }
		foreach ($r in $runs) {
			if ($r.done) { continue }
			cmd /c "python -I `"$PSScriptRoot\adf-get.py`" `"$($r.adf)`" result.txt `"$($r.res)`" >nul 2>nul"
			if ((Test-Path $r.res) -and (Get-Content -Raw $r.res) -match '(?m)^END') {
				Start-Sleep 3 # the drive's last writes
				$r.done = $true
				Stop-Process -Id $r.p.Id -Force
			}
		}
	}
	foreach ($r in $runs) { if (-not $r.done) { & "$PSScriptRoot\shot-pid.ps1" $r.p.Id "$env:TEMP\fm-shots\dates_stuck_$($r.n).png" } }
} finally { foreach ($r in $runs) { if (-not $r.p.HasExited) { Stop-Process -Id $r.p.Id -Force } } }
$bad = 0
foreach ($r in $runs) {
	"== $($r.n) ($($machines[$r.n] -join ', '))"
	if (-not $r.done) { "NO RESULT within the time limit: see dates_stuck_$($r.n).png"; $bad++; continue }
	Get-Content $r.res
	if ((Get-Content -Raw $r.res) -notmatch 'ALL PASS') { $bad++ }
	if ($Time) { continue }
	$zip = & python -I "$PSScriptRoot\check-pack.py" Test.zip --adf $r.adf
	if ($LASTEXITCODE) { $zip; $bad++ } else { "Test.zip on the PC: $($zip[-1])" }
}
if (-not $Keep) { Start-Sleep 1; foreach ($r in $runs) { Remove-Item $r.adf, $r.cfg } }
"$($runs.Count) machines, $bad with problems"
exit [int]($bad -gt 0)
