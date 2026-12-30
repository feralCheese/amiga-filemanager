# Dot-source: makes the boot floppies, for make-adf.ps1 and the test scripts, so
# that tests boot what is released.
$ext = "C:\Users\fergu\.vscode\extensions\bartmanabyss.amiga-debug-1.8.2\bin\win32"
function Build-OnePlane { & "$PSScriptRoot\oneplane\build.ps1" }

# One boot floppy: exe2adf's, but with our own startup-sequence. The 68000 ones
# start OnePlane first (tools\oneplane), which gives a 512K Amiga the memory of
# the CLI screen's second bitplane. Not exe2adf's -k: its add21k does that for a
# PAL screen only and crashes NTSC Amigas (change ntsc-boot-disks).
function New-BootAdf([string]$Exe, [string]$Adf, [string]$Stage, [bool]$OnePlane, [string]$Label = 'FILEMANAGER') {
    if ($OnePlane) {
        New-Item -ItemType Directory -Force "$Stage\C" | Out-Null
        Copy-Item "$PSScriptRoot\oneplane\OnePlane" "$Stage\C\OnePlane"
    }
    $log = cmd /c "`"$ext\exe2adf.exe`" -i `"$Exe`" -a `"$Adf`" -l $Label -d `"$Stage`" 2>&1" | Out-String
    Write-Verbose $log
    # exe2adf reports a full disk as "[ERROR] no free space" but exits 0.
    if ($LASTEXITCODE -ne 0 -or $log -match '\[ERROR\]') { throw "exe2adf ($Adf) failed - does everything fit?" }
    $lines = @(if ($OnePlane) { 'OnePlane' }) + (Split-Path $Exe -Leaf)
    & python -I "$PSScriptRoot\adfdisk.py" startup $Adf @lines
    if ($LASTEXITCODE -ne 0) { throw "startup-sequence ($Adf) failed" }
}
