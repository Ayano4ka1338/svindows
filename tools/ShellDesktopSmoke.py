#!/usr/bin/env python3
"""Boot a private copy of the Svindows image and test Explorer-facing APIs."""
from pathlib import Path
import argparse
import os
import pty
import select
import shutil
import subprocess
import tempfile
import time
import tty

BUILD = Path(__file__).resolve().parents[1] / 'build'


def run_guest(iso, program, success, log):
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
                os.write(master, ("C:\\" + program.replace("/", "\\") + "\n").encode("ascii"))
            if started is not None and b'C:\\>' in trace[started:]:
                result = trace[started:]
                for line in result.splitlines():
                    if any(tag in line for tag in (b'PASS ', b'FAIL ', b'CreateDXGIFactory ',
                                                   b'EnumAdapters ', b'Feature level ', b'D3D10CreateDevice1 ')):
                        print(line.decode(errors='replace'))
                if b'FAIL ' not in result and success in result and \
                        b'ExitProcess(code=0x00000000)' in result:
                    return
                break
        raise RuntimeError(f'Guest checks failed. See {log}')
    finally:
        vm.terminate()
        try:
            vm.wait(timeout=5)
        except subprocess.TimeoutExpired:
            vm.kill()
            vm.wait()
        os.close(slave)
        os.close(master)
        log.write_bytes(trace)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--d3d', action='store_true', help='check Windows 7 DXGI and D3D10 device creation')
    if parser.parse_args().d3d:
        program, success, log = 'WINDOWS7/DXTEST.EXE', b'PASS D3D10 device', BUILD / 'd3d-serial.log'
    else:
        program, success, log = 'DESKTEST.EXE', b'PASS shell desktop lifecycle', BUILD / 'shell-desktop-serial.log'
    with tempfile.TemporaryDirectory(dir=BUILD) as tmp:
        root = Path(tmp) / 'root'
        iso = Path(tmp) / 'guest.iso'
        shutil.copytree(BUILD / 'limine-isodir', root)
        subprocess.run(['mcopy', '-o', '-i', root / 'boot/initrd.fat',
                        BUILD / Path(program).name, '::' + program], check=True)
        subprocess.run(['xorriso', '-as', 'mkisofs', '-b', 'boot/limine/limine-bios-cd.bin',
                        '-no-emul-boot', '-boot-load-size', '4', '-boot-info-table',
                        '-eltorito-alt-boot', '-e', 'boot/limine/limine-uefi-cd.bin',
                        '-no-emul-boot', '-efi-boot-part', '--efi-boot-image',
                        '-o', iso, root], check=True)
        subprocess.run([BUILD / 'limine-cli', 'bios-install', iso], check=True)
        run_guest(iso, program, success, log)


if __name__ == '__main__':
    main()
