# Builds tools\oneplane\OnePlane (see oneplane.s), which make-adf.ps1 puts on
# the 68000 boot floppies.
$ErrorActionPreference = 'Stop'
$ext = "C:\Users\fergu\.vscode\extensions\bartmanabyss.amiga-debug-1.8.2\bin\win32"
$env:PATH = "$ext;$ext\opt\bin;$env:PATH"
Push-Location $PSScriptRoot
try {
    & m68k-amiga-elf-as -m68000 -o oneplane.o oneplane.s; if ($LASTEXITCODE) { throw 'as failed' }
    & m68k-amiga-elf-ld -Ttext=0 --emit-relocs -o oneplane.elf oneplane.o; if ($LASTEXITCODE) { throw 'ld failed' }
    cmd /c "elf2hunk oneplane.elf OnePlane -s >nul 2>&1"; if ($LASTEXITCODE) { throw 'elf2hunk failed' }
    "OK: OnePlane $((Get-Item OnePlane).Length) bytes"
} finally { Pop-Location }
