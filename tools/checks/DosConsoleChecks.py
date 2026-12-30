#!/usr/bin/env python3
"""Check DOS INT 21h/AH=0Ch and the console input-queue flush primitive."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
console = (ROOT / "kernel/io/Console.c").read_text(encoding="utf-8")
interrupt = (ROOT / "kernel/dos/Interrupt.c").read_text(encoding="utf-8")
header = (ROOT / "kernel/include/svindows/Console.h").read_text(encoding="utf-8")
start = console.index("static void con_flush_input(")
end = console.index("static SIZE_T con_write", start)
implementation = console[start:end]

prelude = r'''
#include <stdint.h>
#include <assert.h>
typedef uint64_t UINT64;
typedef uint32_t UINT32;
typedef struct { UINT32 InputHead, InputTail, InputLock, InputReady; } CONSOLE_STATE;
static CONSOLE_STATE g_console;
static UINT64 KiAcquireRawSpinLock(UINT32 *lock) { assert(!*lock); *lock = 1; return 0; }
static void KiReleaseRawSpinLock(UINT32 *lock, UINT64 flags) { assert(*lock && !flags); *lock = 0; }
static void KeResetEvent(UINT32 *event) { assert(g_console.InputLock); *event = 0; }
'''
checks = r'''
int main(void) {
  g_console.InputHead = 7;
  g_console.InputTail = 2;
  g_console.InputReady = 1;
  con_flush_input(&g_console);
  assert(!g_console.InputReady && !g_console.InputLock);
  assert(g_console.InputHead == 7);
  assert(g_console.InputTail == 7);
  g_console.InputHead = 19;
  g_console.InputTail = 19;
  g_console.InputReady = 1;
  con_flush_input(&g_console);
  assert(!g_console.InputReady && !g_console.InputLock);
  assert(g_console.InputHead == 19 && g_console.InputTail == 19);
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="sv-dos-console-") as directory:
    cfile = Path(directory) / "console.c"
    exe = Path(directory) / "console"
    cfile.write_text(prelude + implementation + checks)
    subprocess.run([
        os.environ.get("HOSTCC", "clang"), "-std=c11", "-Wall", "-Wextra",
        "-Werror", str(cfile), "-o", str(exe)
    ], check=True)
    subprocess.run([str(exe)], check=True)

assert "void ConFlushInput(void);" in header
case_start = interrupt.index("  case 0x0c: {")
case_end = interrupt.index("\n  case 0x01:", case_start)
flush_case = interrupt[case_start:case_end]
assert flush_case.index("IoFlushInputHandleKernel(standard_handle(0))") < flush_case.index("switch (input_function)")
for subfunction in ("0x01", "0x06", "0x07", "0x08", "0x0a"):
    assert "case " + subfunction + ":" in flush_case, subfunction
assert flush_case.index("set8(4, input_function)") < flush_case.index("dos_int_dispatch(0x21)") < flush_case.index("default:")
# AL=00 and other unsupported selectors intentionally flush and return;
# they must not fall through to DOS AH=00 process termination.
assert "running = 0" not in flush_case
assert "exit_code = 0" not in flush_case
print("PASS DOS INT 21h/AH=0Ch flush semantics and supported input selectors")
