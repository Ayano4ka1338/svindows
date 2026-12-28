"""Write Unicode relative-path Shell Links for installed desktop applications."""
from pathlib import Path
import struct
import sys
import uuid


def write_link(output, target, levels, icon=None):
    path = "Windows7" + ("\\" + target if target else "")
    relative = ("..\\" * levels + path).encode("utf-16le")
    header = bytearray(76)
    # MS-SHLLINK RelativePath followed by the optional IconLocation.
    struct.pack_into("<I16sII", header, 0, 76,
                     uuid.UUID("00021401-0000-0000-c000-000000000046").bytes_le,
                     0x88 | (0x40 if icon else 0), 0x80 if target else 0x10)
    struct.pack_into("<I", header, 60, 1)  # SW_SHOWNORMAL
    strings = struct.pack("<H", len(relative) // 2) + relative
    if icon:
        location = icon.encode("utf-16le")
        strings += struct.pack("<H", len(location) // 2) + location
    output.write_bytes(header + strings + bytes(4))  # TerminalBlock


if __name__ == "__main__":
    directory = Path(sys.argv[1])
    programs = Path(sys.argv[2])
    programs.mkdir(parents=True, exist_ok=True)
    directory.mkdir(parents=True, exist_ok=True)
    for name, file in (("Calculator", "calc.exe"), ("Notepad", "notepad.exe"),
                       ("Paint", "mspaint.exe")):
        if Path("user/w/windows7", file).is_file():
            write_link(directory / (name + ".lnk"), file, 3)
            write_link(programs / (name + ".lnk"), file, 5)
    if Path("user/w/windows7/explorer.exe").is_file():
        icon = r"C:\Windows7\explorer.exe"
        write_link(directory / "explorer.lnk", "", 3, icon)
        write_link(programs / "explorer.lnk", "", 5, icon)
