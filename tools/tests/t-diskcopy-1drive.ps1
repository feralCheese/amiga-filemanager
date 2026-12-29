# One-drive Disk Copy on KS1.3 (change disk-copy): DF1: to DF1:, every
# swap done by the script. At each prompt (a requester at the top left)
# the other disk goes in and Left-Amiga+V answers Continue. Ends when no
# prompt comes for a while; then the target image is compared with the
# source on the PC.
#   .\t-diskcopy-1drive.ps1 -Config A500-512K.uae -Src <adf> -Dst <adf>
param([string]$Config = 'A500-512K.uae', [Parameter(Mandatory)][string]$Src,
      [Parameter(Mandatory)][string]$Dst, [string]$Tag = 'dc1')
. (Join-Path $PSScriptRoot 'common.ps1')
. (Join-Path $PSScriptRoot 'aim.ps1')
Set-AimProfile k13
Add-Type -AssemblyName System.Drawing

# A requester (white body) at the top left of the screen?
function Test-Prompt([string]$Name) {
  $b = [Drawing.Bitmap]::FromFile((Join-Path $dir "$Name.png"))
  try { $c = $b.GetPixel(300, 190); return ($c.R -gt 200 -and $c.G -gt 200 -and $c.B -gt 200) }
  finally { $b.Dispose() }
}
function Wait-Prompt([int]$Max) {
  for ($w = 0; $w -lt $Max; $w += 5) {
    Start-Sleep 5; Shot 'poll' | Out-Null
    if (Test-Prompt 'poll') { return $true }
  }
  return $false
}

[IO.File]::WriteAllBytes($Dst, (New-Object byte[] 901120))
Start-Uae -Config $Config -Wait 60; Ensure-Capture
Eject-Floppy 1; Start-Sleep 4; Insert-Floppy 1 $Src; Start-Sleep 10
Ensure-Capture; Corner; Aim 170 250 | Out-Null; Click-Amiga -Right; Start-Sleep 3
Send-Keys DOWN 5; Send-Keys RETURN; Start-Sleep 3          # Disk Copy...
Send-Keys 't'; Send-Keys RETURN                             # To: the same drive
if (-not (Wait-Prompt 30)) { throw 'no plan question' }
Shot "${Tag}_plan" | Out-Null
Send-Keys 'LAMIGA+v'                                        # Start
$swaps = 0; $inTarget = $false
while (Wait-Prompt 120) {
  $swaps++
  Shot ("{0}_prompt{1:d2}" -f $Tag, $swaps) | Out-Null
  Eject-Floppy 1; Start-Sleep 3
  if ($inTarget) { Insert-Floppy 1 $Src } else { Insert-Floppy 1 $Dst }
  $inTarget = -not $inTarget
  Start-Sleep 3; Ensure-Capture; Send-Keys 'LAMIGA+v'      # Continue
}
Shot "${Tag}_done" | Out-Null
Eject-Floppy 1; Start-Sleep 3
Get-Process winuae64 -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowTitle.Contains("[$Config]") } | ForEach-Object { Stop-Process -Id $_.Id -Force }
Start-Sleep 2
$a = (Get-FileHash $Src).Hash; $b = (Get-FileHash $Dst).Hash
"prompts answered: $swaps"; "equal: $($a -eq $b)"
