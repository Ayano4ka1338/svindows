#!/usr/bin/env python3
"""Stage individual Windows 7 x64 DWM images from Microsoft's symbol server."""
import argparse
import hashlib
from pathlib import Path
import tempfile
import urllib.request

ROOT = Path(__file__).resolve().parents[1] / "build" / "dwm-deps"
SERVER = "https://msdl.microsoft.com/download/symbols"
# PE timestamp + SizeOfImage, SHA-256. Only the private runtime goes into
# WINDOWS7. Reference copies must never shadow the guest's own system DLLs.
IMAGES = {
    "dwm.exe": ("4A5BC54123000", "8a7b7528db30ab123b060d8e41954d95913c07bb40cdae32e97f9edb0baf79c7"),
    "avrt.dll": ("4A5BDE969000", "35f413adb9d157f3666dd15dd58104d629cd9143198a1ab914b73a4a3c9903dd"),
    "d3d10_1.dll": ("4A5BDEB534000", "20e2cc793e55548ca8f6eb7f02d51eea7632e16302c9213705f3a9684ad9f41f"),
    "d3d10_1core.dll": ("4A5BDEB655000", "7a4e81e1f2df02409566b51b09b77e31da61e5b35a4be65267c6457546a5ac38"),
    # Windows 7 SP1 x64, KB3156016 (6.1.7601.23432), verified against the CBS manifest.
    "d3d10level9.dll": ("570FC87A95000", "0ab2f3a72635aa4d771dd328ae8b13cc3126da33196447c65fb99c26f26e6291"),
    "dwmcore.dll": ("4A5BDF28193000", "35dcb9f5dd59f97337b293ec55c5fadaa41806ba050592790338e34d843da4b1"),
    "dwmredir.dll": ("4A5BDF2927000", "813247114c5aa374585f669ada5dfd25615d1b15b14518a195995d5bf7a8fa25"),
    "dxgi.dll": ("4A5BDF2Ca7000", "2a538725f8e2e0a394ca58cd262c5159bca59b12c591ec59f2e052fdaa21f99f"),
    "udwm.dll": ("4A5BE06F57000", "14cec0bf5f625ff839a8d79b4a6b7c4ac0cbb705fd197c6b7ff8617c6c3e34fe"),
    "reference/advapi32.dll": ("4A5BDE6Bdb000", "2dc945f6f2c4a82189bc7da2fcbb7d9a0e2588a909539249e55ba82468e0c677"),
    "reference/comctl32.dll": ("4A5BDE671f4000", "644ac8ee600cd6a16bb6ee0c79ee128385e0c55fbd13ca18867d984f91b4ed99"),
    "reference/dwmapi.dll": ("4A5BDF2718000", "3e10ef6e1a5c341b478322cb78a0ab7bfc70ad8023779b8b4542a7cb4ca756ab"),
    "reference/gdi32.dll": ("4A5BDF0167000", "dbfe4268d8365d97ed948bc56ebc886b4bf2684f6a31fac7ecea3b289f13906d"),
    "reference/imm32.dll": ("4A5BDF402e000", "83dfd0c119b20aedb07114c9d1cf9ce2dfa938d0f1070256b0591a9e2c3997fa"),
    "reference/kernel32.dll": ("4A5BDFDF11f000", "48eebacbc5c8e1c12b72d0d5698bc33ae5f49d80c0e9c437ac6b0fca4fbd7231"),
    "reference/msvcrt.dll": ("4A5BDFBE9f000", "60de43ab267fd41c9804369b569139add30ed4e295c425f44fc04d3fcc95fca2"),
    "reference/ntdll.dll": ("4A5BE02B1ab000", "9b0189298d69ded3220574f6c57c0deb39ef081e0da9d7891820f2f834561955"),
    "reference/ole32.dll": ("4A5BE01A201000", "1a6694d99aed32d8f9629294e7dc6885c2b148249e0358aabcfe34590996e0bf"),
    "reference/oleacc.dll": ("4A5BE01B54000", "66c84dcf39d9f6896d55b1623184a028891a0a98abe6044de1d4bad60c3c8d72"),
    "reference/oleaut32.dll": ("4A5BE01Ed7000", "408734c69913ddc48c2413e76e602863c26a64fe315329ac6fe42b21cdbeca81"),
    "reference/shell32.dll": ("4A5BE054d86000", "21e1daec14e1ae657b7c66e29f84c67c1db56beff17ed1758c2ba22c4f637b16"),
    "reference/shlwapi.dll": ("4A5BE05971000", "3ad223cea07093e42d37fdb81d0e045ffd724d7deddcc5a70631481a49d3d7a0"),
    "reference/slc.dll": ("4A5BE063b000", "90a88986c8c5f30fb153ec803feda6572b2c2630a6c9578fcc017800692694d5"),
    "reference/user32.dll": ("4A5BE088fa000", "350ed7b07948c716d2ce51f324171942c534e875fbf5492250a5385b75176374"),
    "reference/uxtheme.dll": ("4A5BE09356000", "4f19ab5dc173e278ebe45832f6ceaa40e2df6a2eddc81b2828122442fe5d376c"),
    "reference/version.dll": ("4A5BE082c000", "b2f5d5629d12bdfa98dbed3898368f37d9009c7531b6909c7285a2c11c9a0f93"),
    "reference/windowscodecs.dll": ("4A5BE0A512a000", "ef578f52bb359da01465a754eab6289232f80661774e6c0e1e1469573006cd72"),
    "reference/winsta.dll": ("4A5BE0C33d000", "99cfb478df31214e98cab81eff7346500579ae262100bd418f3c9d47437f4413"),
}


def stage(relative, key, digest, check, root=ROOT):
    path = root / relative
    if path.exists():
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"{path} differs from the pinned image")
        return
    if check:
        raise FileNotFoundError(path)
    url = f"{SERVER}/{path.name}/{key}/{path.name}"
    print(f"Downloading {url}", flush=True)
    path.parent.mkdir(parents=True, exist_ok=True)
    with urllib.request.urlopen(url, timeout=90) as response:
        data = response.read()
    if hashlib.sha256(data).hexdigest() != digest:
        raise ValueError(f"SHA-256 mismatch for {url}")
    with tempfile.TemporaryDirectory(dir=path.parent) as tmp:
        staged = Path(tmp) / path.name
        staged.write_bytes(data)
        staged.replace(path)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", action="store_true", help="also stage Windows system DLLs separately")
    parser.add_argument("--check", action="store_true", help="verify local files without network access")
    args = parser.parse_args()
    failures = []
    count = 0
    for relative, (key, digest) in IMAGES.items():
        if relative.startswith("reference/") and not args.reference:
            continue
        try:
            stage(relative, key, digest, args.check)
            count += 1
        except (OSError, ValueError) as error:
            failures.append(f"{relative}: {error}")
    print(f"Verified {count} images")
    if failures:
        raise SystemExit("\n".join(failures))


if __name__ == "__main__":
    main()
