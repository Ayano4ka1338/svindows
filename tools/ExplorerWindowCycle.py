"""QMP regression for the SMP compositor freeze, on the 1280x800 test desktop."""
import time


def check_window_cycle(vm, monitor, click_shell, build, cmd_window=False):
    def move(x, y):
        monitor(vm, "input-send-event", events=[
            {"type": "rel", "data": {"axis": "x", "value": x}},
            {"type": "rel", "data": {"axis": "y", "value": y}}])
        time.sleep(0.035)

    def click(delay=0.065):
        for pressed in (True, False):
            monitor(vm, "input-send-event", events=[
                {"type": "btn", "data": {"button": "left", "down": pressed}}])
            time.sleep(delay)

    def position(x, y):
        for _ in range(15):
            move(-100, -100)
        while x or y:
            move(min(x, 100), min(y, 100))
            x, y = max(x - 100, 0), max(y - 100, 0)

    def screenshot():
        path = build / "explorer-cycle.ppm"
        monitor(vm, "screendump", filename=str(path))
        magic, size, maximum, data = path.read_bytes().split(b"\n", 3)
        if (magic, size, maximum) != (b"P6", b"1280 800", b"255"):
            raise RuntimeError("Expected the standard 1280x800 desktop")
        return data

    def region(data, left, top, right, bottom):
        return b"".join(data[(1280*y+left)*3:(1280*y+right)*3]
                        for y in range(top, bottom))

    def calculator():
        # Client only, excluding the moving cursor, clock and window border.
        return region(screenshot(), 110, 120, 235, 350)

    desktop = screenshot()
    position(44, 260)
    click()
    click()
    time.sleep(5)
    folder = screenshot()
    if region(desktop, 300, 180, 950, 650) == region(folder, 300, 180, 950, 650):
        raise RuntimeError("Explorer folder did not open")
    if cmd_window:
        # Windows7 folder in the standard desktop test image.
        position(933, 378)
        click()
        click()
        time.sleep(5)

        def enter(command):
            for ch in command + "\n":
                keys = ["shift", "semicolon"] if ch == ":" else [
                    {" ": "spc", ".": "dot", "/": "slash", "\\": "backslash",
                     "\n": "ret"}.get(ch, ch)]
                monitor(vm, "send-key", keys=[{"type": "qcode", "data": k}
                        for k in keys], **{"hold-time": 60})
                time.sleep(0.16)

        def has_echo(image, command):
            # Compare the argument as typed with the glyphs on the next
            # line. Avoid dependence on the number of localized banner lines.
            x = 121 + (4 + len(command) - 3) * 8
            for y in range(130, 450, 16):
                typed = region(image, x, y, x+24, y+16)
                reply = region(image, 121, y+16, 145, y+32)
                if any(typed) and typed == reply and not any(region(image, 146, y+16, 270, y+32)):
                    return True
            return False

        for command in ("echo 789", r"c:\windows7\cmd.exe /d /c echo 123"):
            enter(command)
            time.sleep(3)
            if not has_echo(screenshot(), command):
                raise RuntimeError(f"No visible matching output for {command!r}")
        monitor(vm, "screendump", filename=str(build / "cmd-window.ppm"))
        enter("exit")
        time.sleep(3)
        if region(screenshot(), 320, 300, 540, 440) != region(folder, 320, 300, 540, 440):
            raise RuntimeError("The folder was not restored after exit")
        return
    click_shell(vm)
    time.sleep(5)
    shown = calculator()
    hidden = region(folder, 110, 120, 235, 350)
    if shown == hidden:
        raise RuntimeError("Calculator did not appear over the desktop")

    for i in range(24):
        if not i:
            position(177, 94)
        else:
            for _ in range(7):
                move(5, -98)
        click()
        time.sleep(0.5)
        if calculator() != hidden:
            raise RuntimeError(f"Calculator failed to minimize on cycle {i+1}")
        if not i:
            position(145, 780)
        else:
            for _ in range(7):
                move(-5, 98)
        click()
        time.sleep(0.5)
        if calculator() != shown:
            raise RuntimeError(f"Calculator failed to restore on cycle {i+1}")
    print("PASS 24 minimize/restore cycles with an Explorer folder open", flush=True)

    for _ in range(160):
        click(0.045)
    time.sleep(2)
    before = screenshot()
    click_shell(vm, start=True)
    time.sleep(2)
    after = screenshot()
    # The lower-left region is outside both test windows and the taskbar.
    if region(before, 12, 420, 230, 735) == region(after, 12, 420, 230, 735):
        raise RuntimeError("Start menu did not respond after rapid taskbar clicks")
    print("PASS Start menu after 160 rapid taskbar clicks", flush=True)
