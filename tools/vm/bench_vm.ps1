# bench_vm.ps1 - one measured run of the game in the qemu-system-arm guest.
#
#   powershell -File bench_vm.ps1 -Tag smp4-1 -Smp 4 -Secs 180
#
# 1. start_vm.ps1 (fresh overlay), time until SSH answers  -> vm_boot_s
# 2. in the guest: mount the card's games partition read-only (/dev/vdb) and
#    run the SAME harness as the WSL reference (tools/ref/run_ref.sh), with
#    PAD_GAME_DIR - identical rig scripts, env and software raster
# 3. while it runs, sample the QEMU process's CPU time once a second
#    (Windows side: all vCPU threads + the I/O thread)  -> <tag>.hostcpu
# 4. copy the guest's results back to $Out, stop the VM
param(
    [string]$Tag = "smp4",
    [int]$Smp = 4,
    [string]$Cpu = "cortex-a15",
    [int]$Mem = 2048,
    [int]$Secs = 180,
    [string]$Accel = "tcg,thread=multi,tb-size=512",
    [string]$Out = "C:\Users\mggk\spike2-work\results"
)
# Continue, not Stop: in Windows PowerShell 5.1 a native command's stderr
# (ssh's "connection refused" while the guest boots) would otherwise throw
$ErrorActionPreference = "Continue"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$key  = "C:\Users\mggk\spike2-work\vm\ssh\id_ed25519"
$kh   = "C:\Users\mggk\spike2-work\vm\ssh\known_hosts"
$port = 2222
New-Item -ItemType Directory -Force $Out | Out-Null
$sshBase = @("-i", $key, "-p", "$port", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=$kh",
             "-o", "ConnectTimeout=3", "-o", "BatchMode=yes", "-o", "LogLevel=ERROR", "root@127.0.0.1")
function Invoke-Guest([string]$cmd) { & ssh.exe @sshBase $cmd }

$t0 = Get-Date
$line = & powershell -NoProfile -File "$here\start_vm.ps1" -Tag $Tag -Smp $Smp -Cpu $Cpu -Mem $Mem -SshPort $port -Accel $Accel
$qpid = [int]($line -split ' ')[0]
$qp = Get-Process -Id $qpid
$ready = $false
for ($i = 0; $i -lt 600; $i++) {
    & ssh.exe @sshBase "true" 2>$null
    if ($LASTEXITCODE -eq 0) { $ready = $true; break }
    if ($qp.HasExited) { throw "QEMU exited during boot (see serial-$Tag.log)" }
    Start-Sleep -Milliseconds 500
}
if (-not $ready) { Stop-Process -Id $qpid -Force; throw "guest never answered SSH" }
$bootS = ((Get-Date) - $t0).TotalSeconds
$qp.Refresh(); $cpuAtBoot = $qp.TotalProcessorTime.TotalSeconds
"vm_boot_s {0:N1} (qemu cpu {1:N1} s)" -f $bootS, $cpuAtBoot

# the card is the virtio disk that carries a partition 3 (virt enumerates
# virtio-mmio in reverse order, so do not assume vda/vdb)
Invoke-Guest 'nproc; uname -r; for d in /dev/vd?; do [ -b ${d}3 ] && card=$d; done; echo card=$card; bash /opt/phase0/ref/mount_games.sh $card >/dev/null && ls /mnt/gzgames/godzilla_le/game'

# the run itself, in the background, so the host side can sample meanwhile
$guestCmd = "PAD_GAME_DIR=/mnt/gzgames/godzilla_le bash /opt/phase0/ref/run_ref.sh $Tag $Secs"
$so = "$Out\$Tag.ssh.out"
$sp = Start-Process -FilePath "ssh.exe" -ArgumentList ($sshBase + @("`"$guestCmd`"")) -PassThru -NoNewWindow -RedirectStandardOutput $so -RedirectStandardError "$Out\$Tag.ssh.err"
$tr = Get-Date
$samples = New-Object System.Collections.Generic.List[string]
while (-not $sp.HasExited) {
    $qp.Refresh()
    $samples.Add(("{0:N2} {1:N2}" -f ((Get-Date) - $tr).TotalSeconds, ($qp.TotalProcessorTime.TotalSeconds - $cpuAtBoot)))
    Start-Sleep -Seconds 1
}
$samples | Set-Content -Encoding ascii "$Out\$Tag.hostcpu"
Get-Content $so | Select-Object -Last 14

& scp.exe -q -i $key -P $port -o StrictHostKeyChecking=no -o UserKnownHostsFile=$kh -o LogLevel=ERROR `
    "root@127.0.0.1:/home/pad/phase0/$Tag.*" "$Out\"
"{0} vm_boot_s={1:N1} smp={2} cpu={3} secs={4}" -f $Tag, $bootS, $Smp, $Cpu, $Secs | Add-Content "$Out\vm_runs.txt"
Invoke-Guest "poweroff" 2>$null
Start-Sleep -Seconds 5
if (-not $qp.HasExited) { Stop-Process -Id $qpid -Force }
