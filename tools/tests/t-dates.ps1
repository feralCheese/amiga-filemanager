# Change keep-file-dates: builds the date self-test (DEFS=-DFM_SELFTEST=2)
# into its own folders, puts it on its own boot floppy and runs it. The
# program starts from the startup-sequence, prints its results and exits:
# no keys are sent. The result is a screenshot, and the archives it made
# are left on the floppy for check-pack.py and check-lha-adf.py.
#   .\t-dates.ps1                         A500 KS1.3 512K, 68000
#   .\t-dates.ps1 -Cpu 68030 -Base FM-A500-030.uae
#   .\t-dates.ps1 -Cpu 68060 -Base FM-A4000-060.uae
#   .\t-dates.ps1 -Base A1200-KS32.uae    68000 build on KS3.1
#   .\t-dates.ps1 -Cpu 68030 -Base FM-A500-K32-030HD.uae   KS3.2 and PC0:
# KS1.3 loads RAM: from L:Ram-Handler, which the boot floppy lacks: it is
# taken from the WB1.3 disk image in winuae\ (it stays on this machine).
param([string]$Cpu = '68000', [string]$Base = 'A500-512K.uae', [int]$Wait = 240)
. "$PSScriptRoot\common.ps1"
$ext  = "C:\Users\fergu\.vscode\extensions\bartmanabyss.amiga-debug-1.8.2\bin\win32"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$uae  = 'C:\RetroDev\projects\amiga\winuae'
$env:PATH = "$ext;$ext\opt\bin;$env:PATH"
$tag = "$Cpu-" + [IO.Path]::GetFileNameWithoutExtension($Base)
$adf = "$uae\fm-dates-$tag.adf"; $cfg = "FM-dates-$tag.uae"

Push-Location $root
try {
	New-Item -ItemType Directory -Force "obj\dates-$Cpu", "out\dates-$Cpu" | Out-Null
	Remove-Item "out\dates-$Cpu\*" -ErrorAction SilentlyContinue
	& gnumake "CPU=$Cpu" "OBJDIR=obj/dates-$Cpu" "program=out/dates-$Cpu/FileManager" 'DEFS=-DFM_SELFTEST=2' 2>&1 | Out-String | Write-Host
	if ($LASTEXITCODE -ne 0) { throw 'build failed' }
	$stage = "$root\obj\adf-dates"
	if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
	New-Item -ItemType Directory -Force "$stage\ZipTest", "$stage\LhaTest", "$stage\l" | Out-Null
	Copy-Item "tools\tests\adfdata\ZipTest\amiga.zip" "$stage\ZipTest"
	Copy-Item "tools\tests\adfdata\LhaTest\lh5.lha" "$stage\LhaTest"
	& python "$PSScriptRoot\adf-get.py" "$uae\test-df1-wb13.adf" 'l/Ram-Handler' "$stage\l\Ram-Handler"
	if ($LASTEXITCODE -ne 0) { throw 'no Ram-Handler' }
	$log = & "$ext\exe2adf.exe" -i "$root\out\dates-$Cpu\FileManager" -a $adf -l 'FILEMANAGER' -k -d $stage 2>&1 | Out-String
	if ($LASTEXITCODE -ne 0 -or $log -match '\[ERROR\]') { throw "exe2adf failed: $log" }
} finally { Pop-Location }
# The base config with our floppy, nothing in DF1:, and no hard disk image:
# FM-A500-K32-030HD.uae (KS3.2, PC0:) then boots the floppy and the user's
# HDF is not even opened.
(Get-Content "$uae\$Base") | Where-Object { $_ -notmatch '^(floppy1|hardfile2|uaehf0)=' } |
	ForEach-Object { $_ -replace '^floppy0=.*', "floppy0=$adf" } | Set-Content -Encoding ascii "$uae\$cfg"
Start-Uae -Config $cfg -Wait $Wait
Shot "dates_$tag"
