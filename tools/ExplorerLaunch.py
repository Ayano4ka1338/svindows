#!/usr/bin/env python3
"""Boot the normal ISO and report whether the Windows 7 Explorer or DWM loader ran."""
from pathlib import Path
import argparse
import json
import os
import pty
import re
import select
import subprocess
import time
import tty

BUILD = Path(__file__).resolve().parents[1] / "build"
PROGRAM = rb"C:\WINDOWS7\EXPLORER.EXE"
PROMPT = b"C:\\>"
DWM = rb"C:\WINDOWS7\DWM.EXE"


def monitor(vm, command, **arguments):
    vm.stdin.write(json.dumps({"execute": command, "arguments": arguments}) + "\n")
    vm.stdin.flush()
    for line in vm.stdout:
        reply = json.loads(line)
        if "error" in reply:
            raise RuntimeError(reply["error"])
        if "return" in reply:
            return reply["return"]
    raise RuntimeError("QMP disconnected")


def click_shell(vm, start=False):
    def move(x, y):
        monitor(vm, "input-send-event", events=[
            {"type": "rel", "data": {"axis": "x", "value": x}},
            {"type": "rel", "data": {"axis": "y", "value": y}}])
        time.sleep(0.06)

    for _ in range(15):
        move(-100, 100 if start else -100)
    move(25, -20) if start else move(44, 30)
    for pressed in (True, False) * (1 if start else 2):
        monitor(vm, "input-send-event", events=[
            {"type": "btn", "data": {"button": "left", "down": pressed}}])
        time.sleep(0.06)


def launch(observe_seconds=10, desktop=False, start_menu=False, program=PROGRAM):
    name = "DWM" if program == DWM else "Explorer"
    log = BUILD / f"{name.lower()}-serial.log"
    master, slave = pty.openpty()
    trace = bytearray()
    vm = None
    try:
        tty.setraw(slave)
        vm = subprocess.Popen([
            "qemu-system-x86_64", "-m", "1G", "-boot", "d",
            "-cdrom", str(BUILD / "svindows.iso"), "-display", "none",
            "-serial", os.ttyname(slave), "-no-reboot",
            "-qmp", "stdio",
        ], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        monitor(vm, "qmp_capabilities")
        clicked = None
        menu_open = False
        typed = False
        started = None
        thread = None
        deadline = time.monotonic() + 90
        while time.monotonic() < deadline:
            if vm.poll() is not None:
                raise SystemExit("QEMU stopped before the launch check completed")
            if desktop and thread and clicked is None and b"loaded module WINSTA.dll" in trace:
                time.sleep(2)
                monitor(vm, "screendump", filename=str(BUILD / "explorer-desktop.ppm"))
                clicked = len(trace)
                click_shell(vm)
                deadline = time.monotonic() + 21
            if start_menu and clicked is not None and not typed and time.monotonic() >= deadline - 8:
                monitor(vm, "screendump", filename=str(BUILD / "explorer-zero.ppm"))
                for key in ("1", "2", "3"):
                    monitor(vm, "send-key", keys=[{"type": "qcode", "data": key}], **{"hold-time": 80})
                    time.sleep(0.18)
                typed = True
            if start_menu and clicked is not None and not menu_open and time.monotonic() >= deadline - 4:
                monitor(vm, "screendump", filename=str(BUILD / "explorer-click.ppm"))
                click_shell(vm, start=True)
                menu_open = True
                deadline = time.monotonic() + 4
            if not select.select([master], [], [], 0.25)[0]:
                continue
            trace.extend(os.read(master, 65536))
            if started is None:
                if PROMPT in trace:
                    started = len(trace)
                    os.write(master, program + b"\n")
                continue
            result = trace[started:]
            if thread is None:
                match = re.search(rb"created user thread '" + re.escape(program)
                                  + rb"' \(id (\d+)\)", result, re.I)
                if match:
                    thread = match[1]
                    deadline = time.monotonic() + observe_seconds
                    print(f"{name} thread {thread.decode()} created", flush=True)
            if PROMPT in result or b"The application could not be started." in result:
                break
            if b"exception unhandled; terminate" in result or re.search(
                    rb"NtTerminateThread\([^\n]*status=0x[cC][0-9a-fA-F]{7}", result):
                break
            if thread and b"(id " + thread + b") terminated" in result:
                break
        else:
            if thread and vm.poll() is None:
                if desktop:
                    name = "explorer-start.ppm" if menu_open else "explorer-click.ppm"
                    monitor(vm, "screendump", filename=str(BUILD / name))
                    if clicked is None or not re.search(
                            rb"created user thread '[^']*calc\.exe'", trace[clicked:], re.I):
                        raise SystemExit("No Calculator thread after desktop double-click")
                    print("Explorer desktop launched Calculator")
                    return
                print(f"No exit observed for {observe_seconds}s. Desktop rendering is unverified.")
                return
        if started is None:
            raise SystemExit("Guest did not reach the command prompt")
        for line in trace[started:].splitlines():
            if b"[ldr]" in line and (b"missing import" in line or b"could not" in line):
                print(line.decode(errors="replace"))
        if thread:
            for line in result.splitlines():
                if any(token in line for token in (b"ExitProcess(", b"first chance location=",
                                                 b"NtTerminateThread(", b"exception unhandled",
                                                 b"dependency '", b"[missing export]")):
                    print(line.decode(errors="replace"))
            raise SystemExit(f"{name} or a worker failed during startup")
        raise SystemExit(f"{name} user thread was not observed")
    finally:
        if vm is not None and vm.poll() is None:
            vm.terminate()
            try:
                vm.wait(timeout=5)
            except subprocess.TimeoutExpired:
                vm.kill()
                vm.wait()
        os.close(master)
        os.close(slave)
        log.write_bytes(trace)
        print(f"Serial log saved to {log}", flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--observe-seconds", type=int, default=10,
                        help="watch for early exit after thread creation (0 for loader only)")
    parser.add_argument("--desktop", action="store_true",
                        help="capture the desktop and double-click the Calculator shortcut")
    parser.add_argument("--start-menu", action="store_true",
                        help="also click Start and capture the resulting menu")
    parser.add_argument("--dwm", action="store_true", help="test Windows 7 dwm.exe instead of Explorer")
    args = parser.parse_args()
    if args.dwm and (args.desktop or args.start_menu):
        parser.error("--desktop and --start-menu require Explorer")
    if args.observe_seconds < 0:
        parser.error("--observe-seconds must be nonnegative")
    launch(args.observe_seconds, args.desktop or args.start_menu, args.start_menu,
           DWM if args.dwm else PROGRAM)
