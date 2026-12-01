# start_vm.ps1 - start the phase 0 ARM guest under the INDEPENDENT Windows QEMU
# (no WSL, no WHPX/Hyper-V, no admin): TCG multi-threaded, machine `virt`.
#
#   powershell -File start_vm.ps1 -Tag smp4 -Smp 4 [-Cpu cortex-a15] [-Mem 2048]
#
# - the guest root is a per-run qcow2 overlay on vmroot.qcow2, so every run
#   starts from the same disk and the base image is never written
# - the card is attached as a second virtio disk, raw, READ-ONLY
# - SSH is forwarded to 127.0.0.1:<SshPort>, the serial console goes to a file
# Prints the QEMU process id; stop it with Stop-Process.
param(
    [string]$Tag = "vm",
    [int]$Smp = 4,
    [string]$Cpu = "cortex-a15",
    [int]$Mem = 2048,
    [int]$SshPort = 2222,
    [string]$Accel = "tcg,thread=multi,tb-size=512",
    [string]$Card = "C:\Users\mggk\dev\spike2-native\roms\godzilla_le-1_16_0_spike2.Release.8G.sdcard.raw"
)
$ErrorActionPreference = "Stop"
$Q  = "C:\Users\mggk\spike2-work\tools\qemu"
$VM = "C:\Users\mggk\spike2-work\vm"
$overlay = "$VM\run-$Tag.qcow2"
if (Test-Path $overlay) { Remove-Item $overlay -Force }
& "$Q\qemu-img.exe" create -q -f qcow2 -F qcow2 -b "$VM\vmroot.qcow2" $overlay
if ($LASTEXITCODE -ne 0) { throw "qemu-img create failed" }
$serial = "$VM\serial-$Tag.log"
if (Test-Path $serial) { Remove-Item $serial -Force }
$qargs = @(
    "-M", "virt,highmem=off",
    "-cpu", $Cpu, "-smp", "$Smp", "-m", "$Mem",
    "-accel", $Accel,
    "-kernel", "$VM\vmlinuz", "-initrd", "$VM\initrd.img",
    "-append", "`"root=LABEL=vmroot rootfstype=ext4 rootwait rw console=ttyAMA0 quiet`"",
    "-drive", "if=none,id=d0,file=$overlay,format=qcow2,cache=writeback",
    "-device", "virtio-blk-device,drive=d0",
    "-drive", "if=none,id=d1,file=$Card,format=raw,readonly=on",
    "-device", "virtio-blk-device,drive=d1",
    "-netdev", "user,id=n0,hostfwd=tcp:127.0.0.1:$SshPort-:22",
    "-device", "virtio-net-device,netdev=n0",
    "-display", "none", "-monitor", "none",
    "-serial", "file:$serial"
)
$p = Start-Process -FilePath "$Q\qemu-system-arm.exe" -ArgumentList $qargs -PassThru -WindowStyle Hidden
"{0} {1}" -f $p.Id, (Get-Date -Format o)
