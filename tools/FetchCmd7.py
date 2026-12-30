"""Fetch the two individual Windows 7 SP1 AMD64 command processor binaries."""
import argparse
from pathlib import Path
from FetchDwm import stage

ROOT = Path(__file__).resolve().parents[1] / "build" / "cmd7-deps"
IMAGES = {
    "cmd.exe": ("4CE798E559000", "db06c3534964e3fc79d2763144ba53742d7fa250ca336f4a0fe724b75aaff386"),
    "winbrand.dll": ("4CE7CA1B8000", "02d43d9c314138cc922e3e34e2b1a39044863e02d8a491b08914201b74c39ef4"),
}

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="only verify the local binaries")
    args = parser.parse_args()
    for name, (key, digest) in IMAGES.items():
        stage(name, key, digest, args.check, ROOT)
        print(f"Verified {name}")
