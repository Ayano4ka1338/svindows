"""Write Unicode relative-path Shell Links for installed desktop applications."""
from pathlib import Path
import struct
import sys
import uuid


def write_link(output, target, levels):
    relative = ("..\\" * levels + "Windows7\\" + target).encode("utf-16le")
    header = bytearray(76)
    # ShellLinkHeader, HasRelativePath | IsUnicode, FILE_ATTRIBUTE_NORMAL.
    struct.pack_into("<I16sII", header, 0, 76,
                     uuid.UUID("00021401-0000-0000-c000-000000000046").bytes_le,
                     0x88, 0x80)
    struct.pack_into("<I", header, 60, 1)  # SW_SHOWNORMAL
    output.write_bytes(header + struct.pack("<H", len(relative) // 2) +
                       relative + bytes(4))  # TerminalBlock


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
