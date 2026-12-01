# run_matrix.ps1 - the phase 0 task 1 measurement series, one run at a time.
#   WSL reference (qemu-user, spike2-ref): 3 x 180 s + 1 x 600 s
#   QEMU guest -smp 4: 3 x 180 s + 1 x 600 s ; -smp 2: 3 x 180 s ; -cpu max -smp 4: 1 x 180 s
# Results land in C:\Users\mggk\spike2-work\results (WSL ones copied there).
$ErrorActionPreference = "Continue"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$res = "C:\Users\mggk\spike2-work\results"
New-Item -ItemType Directory -Force $res | Out-Null
$env:WSL_UTF8 = "1"
function Run-Wsl([string]$tag, [int]$secs) {
    "== wsl $tag $(Get-Date -Format T)"
    wsl.exe -d spike2-ref -u root -e bash -c "PAD_GAME_DIR=/mnt/gzgames/godzilla_le bash /mnt/c/Users/mggk/dev/spike2-native/tools/ref/run_ref.sh $tag $secs >/dev/null 2>&1; cp /home/pad/phase0/$tag.* /mnt/c/Users/mggk/spike2-work/results/"
}
function Run-Vm([string]$tag, [int]$smp, [int]$secs, [string]$cpu = "cortex-a15") {
    "== vm $tag $(Get-Date -Format T)"
    Get-Process qemu-system-arm -ErrorAction SilentlyContinue | Stop-Process -Force
    powershell -NoProfile -File "$here\vm\bench_vm.ps1" -Tag $tag -Smp $smp -Cpu $cpu -Secs $secs 2>&1 |
        Where-Object { $_ -match '^(vm_boot_s|game_pid|booted|attract)' }
}
wsl.exe -d spike2-ref -u root -e bash /mnt/c/Users/mggk/dev/spike2-native/tools/ref/mount_games.sh /home/pad/cards/godzilla_le-1_16_0_spike2.Release.8G.sdcard.raw
foreach ($i in 1..3) { Run-Wsl "wsl-$i" 180 }
Run-Wsl "wsl-long" 600
foreach ($i in 1..3) { Run-Vm "vm4-$i" 4 180 }
Run-Vm "vm4-long" 4 600
foreach ($i in 1..3) { Run-Vm "vm2-$i" 2 180 }
Run-Vm "vm4max-1" 4 180 "max"
"== done $(Get-Date -Format T)"
python -I "$here\metrics.py" $res
