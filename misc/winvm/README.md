# Windows VM for native tests

A Windows 11 VM on the Linux desktop, used over ssh to build luvr with MSVC
and to run native x64 Windows code. The desktop stays on Linux so that the
nightly bench and fuzz keep running.

## Creating the VM (quickemu, on the desktop)

    quickget windows 11
    quickemu --vm windows-11.conf

quickget downloads the ISO and the virtio drivers, and its config already
has the TPM and UEFI secure boot that Windows 11 requires. The install is
unattended. Do it at the desktop's own display, since it needs a window.
The VM can't activate on the dual boot licence, because its hardware ID is
different. Unactivated Windows is fine for this.

fedorapeople.org puts a bot check in front of downloads, so quickget can
save the check's HTML page as `windows-11/virtio-win.iso`. Setup then finds
no disk. `file windows-11/virtio-win.iso` should say ISO 9660. If it
doesn't, download
https://fedorapeople.org/groups/virt/virtio-win/direct-downloads/stable-virtio/virtio-win.iso
in a browser and replace it.

quickemu prints the host port that's forwarded to the VM's port 22 when
it starts (22220 unless that's taken).

## Provisioning (in the VM)

Copy `setup.ps1` in and run it from an elevated PowerShell with the
laptop's public key:

    powershell -ExecutionPolicy Bypass -File setup.ps1 -PublicKey "ssh-ed25519 AAAA..."

It installs and starts sshd with cmd as its shell, installs the key for
an admin account, installs the MSVC Build Tools, LLVM, Python, Git, and
WinDbg, turns off the error reporting dialog and writes crash dumps to
`C:\dumps` instead, excludes `C:\luvr` from Defender, and turns off
sleep. Log out and in again afterwards so ssh sessions see the new PATH.

Then, with the VM shut down, snapshot it so that a broken update can be
rolled back:

    quickemu --vm windows-11.conf --snapshot create provisioned

After that it can run without a window:

    quickemu --vm windows-11.conf --display none

## Using it from the laptop

In `~/.ssh/config`, with the Windows account's name and the port quickemu
printed:

    Host winvm
        HostName localhost
        Port 22220
        User <windows user>
        HostKeyAlias winvm
        ProxyJump scott@192.168.1.146

`HostKeyAlias` keeps the VM's host key separate from anything else that
has been forwarded to `localhost:22220`.

Then from the repo:

    misc/winvm/sync.sh            # copy the working tree to C:\luvr
    misc/winvm/sync.sh d test     # copy, then `m d test` in the VM
    misc/winvm/run.sh d x.luv     # build x.luv to an .obj, link it with
                                  # luvrt.lib, run it, print the exit status
    misc/winvm/run.sh d           # the same for all of the tests that only
                                  # check main's return value

`run.sh`'s files have to be in the working tree, since that's what's copied.
`run.cmd` does the work, and can also be used directly on Windows.

`vc.cmd` runs a command with the MSVC environment, which ssh sessions
don't get. For anything else by hand:

    ssh winvm "cd /d C:\luvr && misc\winvm\vc.cmd m.bat d test"

## Crashes in generated code

`cdb` (with WinDbg) works over ssh. This prints the registers, the code at
the crash, and the stack, then exits:

    cdb -g -G -c "r; u @rip; k; q" out\wd\luv.exe run x.luv

Dumps from crashed tests are in `C:\dumps` and open in WinDbg.

## Benchmarks

`bench/history_nightly.sh` pauses the VM while it measures, and resumes
it before fuzzing, through the QEMU monitor socket that quickemu creates in
the VM's directory. By hand:

    echo stop | socat - unix-connect:windows-11/windows-11-monitor.socket
    echo cont | socat - unix-connect:windows-11/windows-11-monitor.socket

Pinning the VM to cores the bench's `taskset` doesn't use keeps them apart
even when that's forgotten:

    taskset -apc 4-7 $(pgrep -f 'qemu-system.*windows-11')
