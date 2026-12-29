# Memory audit on the stock A500 (KS1.3, 512K), the same steps every time,
# so builds can be compared (chip low-water, largest block, stack peak).
# Needs the -Report floppy: .\tools\make-adf.ps1 -Report
# Uses only features every build since options-card has (no F10, no
# tooltips), so older commits can be measured too.
#   .\t-audit-a500.ps1 -Tag new      -> shots %TEMP%\fm-shots\au_new_*.png
# The last shot (au_<tag>_9_audit) shows the audit lines in the CLI.
param([string]$Tag = 'run')
. "$PSScriptRoot\common.ps1"
. "$PSScriptRoot\aim.ps1"
Set-AimProfile k13
$p = "au_$Tag"

Start-Uae -Config 'A500-512K.uae' -Wait 60; Ensure-Capture; Corner
# The floppy volume, its listing.
Aim 160 226 | Out-Null; Click-Amiga; Start-Sleep 8
Shot "${p}_1_vol" | Out-Null
# LhaTest (14 files) by typing its path (1.3: the cursor is at the end).
Aim 450 172 | Out-Null; Click-Amiga; Start-Sleep 1
Send-Text 'LhaTest'; Send-Keys RETURN; Start-Sleep 15
Shot "${p}_2_lha" | Out-Null
# The context menu on the first entry, let go outside it.
Aim 345 212 | Out-Null
Key-Down 'LAMIGA'; Key-Down 'RALT'
try { Start-Sleep 1; Shot "${p}_3_ctx" | Out-Null }
finally { Key-Up 'RALT'; Key-Up 'LAMIGA'; Release-Modifiers }
Start-Sleep 1; Send-Keys ESC; Start-Sleep 1
# Up a level, then Select All and Copy there.
Send-Keys BACKSPACE; Start-Sleep 8
Key-Down 'APPS'; Send-Keys 'A'; Key-Up 'APPS'; Release-Modifiers; Start-Sleep 1
Key-Down 'APPS'; Send-Keys 'C'; Key-Up 'APPS'; Release-Modifiers; Start-Sleep 2
Shot "${p}_4_copied" | Out-Null
# Help > About with the menu button (Help is the 4th title, About 2nd).
Aim 275 113 | Out-Null
Key-Down 'LAMIGA'; Key-Down 'RALT'
try {
	Start-Sleep 1
	Aim 290 160 -Held | Out-Null
	Shot "${p}_5_menu" | Out-Null
} finally { Key-Up 'RALT'; Key-Up 'LAMIGA'; Release-Modifiers }
Start-Sleep 2; Shot "${p}_6_about" | Out-Null
Send-Keys RETURN; Start-Sleep 1
# Quit: the report build prints the audit in the CLI.
FocusFM
Key-Down 'APPS'; Send-Keys 'Q'; Key-Up 'APPS'; Release-Modifiers; Start-Sleep 5
Shot "${p}_9_audit" | Out-Null
Get-Process winuae64 -ErrorAction SilentlyContinue |
	Where-Object { $_.MainWindowTitle.Contains('[A500-512K.uae]') } |
	ForEach-Object { Stop-Process -Id $_.Id -Force }
