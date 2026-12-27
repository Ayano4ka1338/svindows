#!/usr/bin/env python3
"""Boot a private copy of the Svindows image and test Explorer-facing APIs."""
from pathlib import Path
import os
import pty
import select
import shutil
import subprocess
import tempfile
import time
import tty

BUILD = Path(__file__).resolve().parents[1] / 'build'


def run_guest(iso):
    master, slave = pty.openpty()
    tty.setraw(slave)
    trace = bytearray()
    vm = subprocess.Popen([
        'qemu-system-x86_64', '-m', '1G', '-boot', 'd', '-cdrom', str(iso),
        '-display', 'none', '-serial', os.ttyname(slave), '-no-reboot',
    ], stdin=subprocess.DEVNULL)
    try:
        deadline = time.monotonic() + 90
        started = None
        while time.monotonic() < deadline and vm.poll() is None:
            if not select.select([master], [], [], 0.5)[0]:
                continue
            trace.extend(os.read(master, 65536))
            if started is None and b'C:\\>' in trace:
                started = len(trace)
                os.write(master, b'C:\\DESKTEST.EXE\n')
            if started is not None and b'C:\\>' in trace[started:]:
                result = trace[started:]
                for line in result.splitlines():
                    if b'PASS ' in line or b'FAIL ' in line:
                        print(line.decode(errors='replace'))
                if b'FAIL ' not in result and b'PASS shell desktop lifecycle' in result and \
                        b'ExitProcess(code=0x00000000)' in result:
                    return
                break
        raise RuntimeError('Guest checks failed. See build/shell-desktop-serial.log')
    finally:
        vm.terminate()
        try:
            vm.wait(timeout=5)
        except subprocess.TimeoutExpired:
            vm.kill()
            vm.wait()
        os.close(slave)
        os.close(master)
        (BUILD / 'shell-desktop-serial.log').write_bytes(trace)


def main():
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        root = Path(tmp) / 'root'
        iso = Path(tmp) / 'guest.iso'
        shutil.copytree(BUILD / 'limine-isodir', root)
        subprocess.run(['mcopy', '-o', '-i', root / 'boot/initrd.fat',
                        BUILD / 'DESKTEST.EXE', '::DESKTEST.EXE'], check=True)
        subprocess.run(['xorriso', '-as', 'mkisofs', '-b', 'boot/limine/limine-bios-cd.bin',
                        '-no-emul-boot', '-boot-load-size', '4', '-boot-info-table',
                        '-eltorito-alt-boot', '-e', 'boot/limine/limine-uefi-cd.bin',
                        '-no-emul-boot', '-efi-boot-part', '--efi-boot-image',
                        '-o', iso, root], check=True)
        subprocess.run([BUILD / 'limine-cli', 'bios-install', iso], check=True)
        run_guest(iso)


if __name__ == '__main__':
    main()
