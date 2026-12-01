# boottest.ps1 - start the guest, report how long until SSH answers, leave it running.
param([string]$Tag = "boottest", [int]$Smp = 4, [int]$TimeoutS = 280)
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$key = "C:\Users\mggk\spike2-work\vm\ssh\id_ed25519"
$kh  = "C:\Users\mggk\spike2-work\vm\ssh\known_hosts"
$t0 = Get-Date
$line = & powershell -NoProfile -File "$here\start_vm.ps1" -Tag $Tag -Smp $Smp
$qpid = [int]($line -split ' ')[0]
"qemu pid $qpid"
$ok = $false
while (((Get-Date) - $t0).TotalSeconds -lt $TimeoutS) {
    & ssh.exe -i $key -p 2222 -o StrictHostKeyChecking=no -o UserKnownHostsFile=$kh -o ConnectTimeout=3 -o BatchMode=yes -o LogLevel=ERROR root@127.0.0.1 "true" 2>$null
    if ($LASTEXITCODE -eq 0) { $ok = $true; break }
    if (-not (Get-Process -Id $qpid -ErrorAction SilentlyContinue)) { "qemu exited"; break }
    Start-Sleep -Milliseconds 500
}
"ssh ok=$ok after {0:N1}s" -f ((Get-Date) - $t0).TotalSeconds
Get-Content "C:\Users\mggk\spike2-work\vm\serial-$Tag.log" -Tail 8
