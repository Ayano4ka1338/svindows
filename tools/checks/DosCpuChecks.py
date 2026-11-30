#!/usr/bin/env python3
"""Execute edge-case checks against the production DOS protected-mode shifter."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'kernel/dos/Cpu.c').read_text()
start = source.index('static U32 pm_shift(')
end = source.index('\nstatic U32 pm_stack_pointer(', start)
prelude = r'''
#include <stdint.h>
#include <assert.h>
typedef uint8_t U8;
typedef uint16_t U16;
typedef uint32_t U32;
#define CF 1u
#define ZF 0x40u
#define SF 0x80u
#define OF 0x800u
typedef struct { U32 Eflags; U16 Flags; } DOS_VM;
static DOS_VM cpu;
static int parity(unsigned char v) { return !__builtin_parity((unsigned)v); }
'''
checks = r'''
int main(void) {
  /* Watcom's DOS-call wrapper encodes Carry as the sign of the return value:
   * RCL EAX,1; ROR EAX,1 must turn DOS error 2 into 80000002, not fd 2. */
  cpu.Eflags = CF | 2;
  U32 encoded = pm_shift(&cpu, 2, 2, 1, 32);
  assert(encoded == 5 && !(cpu.Eflags & CF));
  encoded = pm_shift(&cpu, 1, encoded, 1, 32);
  assert(encoded == 0x80000002u && (cpu.Eflags & CF));
  cpu.Eflags = ZF | 2;
  assert(pm_shift(&cpu, 1, 1, 1, 16) == 0x8000u);
  assert((cpu.Eflags & (ZF | CF)) == (ZF | CF));
  assert(pm_shift(&cpu, 1, 1, 1, 8) == 0x80u);
  cpu.Eflags = 2;
  assert(pm_shift(&cpu, 1, 0x12345678u, 4, 32) == 0x81234567u);
  cpu.Eflags = CF | ZF | 2;
  assert(pm_shift(&cpu, 1, 0x12345678u, 32, 32) == 0x12345678u);
  assert(cpu.Eflags == (CF | ZF | 2));
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='sv-dos-cpu-') as directory:
    cfile = Path(directory) / 'check.c'
    exe = Path(directory) / 'check'
    cfile.write_text(prelude + source[start:end] + checks)
    subprocess.run([os.environ.get('HOSTCC', 'cc'), '-std=c11', '-Wall', '-Wextra',
                    '-Werror', str(cfile), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS DOS CPU rotate and DOS error-return regressions')


# The production interpreter batches PIC/PIT/keyboard polling but preserves
# exact interrupt-shadow expiry. Compile the actual helper as a tiny host test.
poll_start = source.index('static __attribute__((always_inline)) inline int dos_hardware_poll_due(')
poll_end = source.index('\nstatic void dos_timer_update(', poll_start)
poll_source = source[poll_start:poll_end]
poll_prelude = r'''
#include <stdint.h>
#include <assert.h>
typedef uint8_t U8;
typedef uint32_t U32;
typedef int32_t INT32;
#define DOS_HW_POLL_INTERVAL 128u
typedef struct {
  U32 Steps;
  U8 InterruptShadow;
  U32 HardwarePollDeadline;
} DOS_VM;
'''
poll_test = r'''
int main(void) {
  DOS_VM vm = {0};
  vm.Steps++;
  assert(dos_hardware_poll_due(&vm) == 1);
  assert(vm.HardwarePollDeadline == 129);
  for (unsigned i = 0; i < 127; ++i) {
    vm.Steps++;
    assert(dos_hardware_poll_due(&vm) == 0);
  }
  vm.Steps++;
  assert(dos_hardware_poll_due(&vm) == 1);

  /* A two-instruction shadow suppresses polling and forces the next boundary
   * to poll immediately after the protected instruction window expires. */
  vm.InterruptShadow = 2;
  vm.Steps++;
  assert(dos_hardware_poll_due(&vm) == 0);
  assert(vm.InterruptShadow == 1);
  vm.Steps++;
  assert(dos_hardware_poll_due(&vm) == 0);
  assert(vm.InterruptShadow == 0);
  vm.Steps++;
  assert(dos_hardware_poll_due(&vm) == 1);
  return 0;
}
'''

with tempfile.TemporaryDirectory(prefix='sv-dos-poll-') as directory:
    cfile = Path(directory) / 'poll.c'
    exe = Path(directory) / 'poll'
    cfile.write_text(poll_prelude + poll_source + '\n' + poll_test)
    subprocess.run([os.environ.get('HOSTCC', 'cc'), '-std=c11', '-Wall', '-Wextra',
                    '-Werror', str(cfile), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS DOS hardware polling batch and interrupt-shadow regressions')

# Exercise the production flat-segment translation, batched protected fetch,
# and 8/16/32-bit guest-memory paths with a tiny host-side DOS VM fixture.
source = (root / 'kernel/dos/Cpu.c').read_text()
linear_start = source.rindex('static __attribute__((always_inline)) inline int protected_linear(')
linear_end = source.index('\nstatic int load_ldt(', linear_start)
linear_source = source[linear_start:linear_end]
reg_start = source.rindex('static __attribute__((always_inline)) inline U32 pm_register(DOS_VM *vm,')
reg_end = source.index('static U32 pm_read(', reg_start)
reg_source = source[reg_start:reg_end]
mem_start = source.rindex('static U32 pm_read(DOS_VM *vm,')
mem_end = source.index('\nstatic U16 dpmi_copy_descriptor(', mem_start)
mem_source = source[mem_start:mem_end]
rm_start = source.index('/* Short inline path for the overwhelmingly common DOS/4GW operand:')
rm_end = source.index('static int pm_load_segment(', rm_start)
rm_source = source[rm_start:rm_end]
irq_source = source[source.index('static int pm_irq_installed('):source.index('static int dos_dispatch_hardware(')]
fast_prelude = r'''
#include <stdint.h>
#include <assert.h>
#include <string.h>
#include <stdarg.h>
typedef uint8_t U8;
typedef uint16_t U16;
typedef uint32_t U32;
typedef uint64_t U64;
#define MEM_SIZE 0x200000u
#define CS 1
#define ES 0
#define SS 2
#define DS 3
#define AX 0
#define CX 1
#define BX 3
#define DX 2
#define SI 6
#define DI 7
#define TRUE 1
#define FALSE 0
typedef struct {
  U32 Base, Limit;
  U8 Access, Flags;
  int Valid;
} DOS_DESCRIPTOR;
typedef struct { U8 mod, reg, rm, is_reg, segment; U32 offset; } PM_MOD;
typedef struct {
  DOS_DESCRIPTOR SegmentCache[6];
  U16 Segments[6], Registers[8];
  U32 Registers32[8], Eip, Eflags, Cr0, Cr3, Cr4, CurrentInstructionIp, Steps;
  void *BootDisk;
  U8 CurrentOpcode, Running, VideoMode, VgaSequencer[5], PendingException, Cpl;
  U16 PendingExceptionError, DpmiHostSelector, DpmiPmVectorSelector[256];
  U8 DpmiClient32, PicIrr[2], PicIsr[2];
  struct { U32 Base, Limit; } Idtr;
  int VideoDirty;
  U8 *Memory;
} DOS_VM;
static DOS_VM cpu;
static U8 arena[MEM_SIZE];
static unsigned video_reads, video_writes;
#define current() (&cpu)
#define mem (current()->Memory)
#define running (current()->Running)
#define seg (current()->Segments)
#define r32 (current()->Registers32)
static void fail(const char *message) { (void)message; cpu.Running = 0; }
static void KeLog(const char *format, ...) { (void)format; }
static U8 DosVideoReadMemory(DOS_VM *vm, U32 linear) {
  video_reads++;
  return vm->Memory[linear];
}
static void DosVideoWriteMemory(DOS_VM *vm, U32 linear, U8 value) {
  video_writes++;
  vm->VideoDirty = 1;
  vm->Memory[linear] = value;
}
static int dos_page_translate_range(DOS_VM *vm, U32 linear, U32 size,
                                    int write_access, int execute_access,
                                    U32 *physical) {
  (void)vm;
  (void)write_access; (void)execute_access;
  if (linear >= MEM_SIZE || size > MEM_SIZE - linear) return 0;
  *physical = linear; return 1;
}
'''
fast_checks = r'''
int main(void) {
  U32 linear = 0;
  (void)&queue_invalid_opcode;
  (void)&dos_pic_acknowledge_irq;
  cpu.Memory = arena;
  cpu.Running = 1;

  /* Register helpers use the VM pointer directly and preserve x86 byte/word
   * register semantics without re-querying the current kernel thread. */
  pm_set_register(&cpu, 0, 32, 0x12345678u);
  assert(pm_register(&cpu, 0, 32) == 0x12345678u);
  pm_set_register(&cpu, 4, 8, 0xabu);
  assert(pm_register(&cpu, 4, 8) == 0xabu);
  assert(pm_register(&cpu, 0, 8) == 0x78u);
  pm_set_register(&cpu, 0, 16, 0xbeefu);
  assert(pm_register(&cpu, 0, 32) == 0x1234beefu);
  assert(cpu.Registers[0] == 0xbeefu);

  /* Flat 4-GiB descriptors use the direct VM-arena bounds path. */
  cpu.SegmentCache[DS] = (DOS_DESCRIPTOR){0, 0xffffffffu, 0x92, 4, 1};
  assert(protected_linear(&cpu, DS, 0x1234, 4, 1, 0, &linear));
  assert(linear == 0x1234);
  assert(!protected_linear(&cpu, DS, MEM_SIZE - 2, 4, 0, 0, &linear));
  assert(!protected_linear(&cpu, DS, 0, 1, 0, 1, &linear));
  U32 span = 0;
  assert(dos_string_span(&cpu, DS, 0x100, 4, 4, 1, 0, 0, &linear, &span));
  assert(linear == 0x100 && span == 16);
  assert(dos_string_span(&cpu, DS, 0x10c, 4, 4, 1, 1, 0, &linear, &span));
  assert(linear == 0x100 && span == 16);
  assert(!dos_string_span(&cpu, DS, 0xfff8, 4, 4, 0, 0, 0, &linear, &span));
  assert(!dos_string_span(&cpu, DS, 0x9fff8, 4, 4, 1, 0, 0, &linear, &span));

  /* Non-flat DPMI segments retain base/limit validation. */
  cpu.SegmentCache[DS] = (DOS_DESCRIPTOR){0x1000, 0x0fff, 0x92, 4, 1};
  assert(protected_linear(&cpu, DS, 0x20, 2, 1, 0, &linear));
  assert(linear == 0x1020);
  arena[0x1020] = 0x5a;
  assert(pm_read_rm(&cpu, (PM_MOD){0,0,0,0,DS,0x20}, 8) == 0x5a);
  assert(pm_write_rm(&cpu, (PM_MOD){0,0,0,0,DS,0x21}, 8, 0xa5));
  assert(arena[0x1021] == 0xa5);
  assert(!protected_linear(&cpu, DS, 0x0fff, 2, 0, 0, &linear));

  /* A 32-bit code fetch loads an unaligned immediate in one operation. */
  cpu.SegmentCache[CS] = (DOS_DESCRIPTOR){0, 0xffffffffu, 0x9a, 4, 1};
  arena[1] = 0x34; arena[2] = 0x12; arena[3] = 0x78; arena[4] = 0x56;
  cpu.Eip = 1;
  assert(protected_fetch(&cpu, 4) == 0x56781234u);
  assert(cpu.Eip == 5);

  /* A 16-bit CS still wraps EIP between bytes at the 64-KiB boundary. */
  cpu.SegmentCache[CS].Flags = 0;
  arena[0xffff] = 0x78; arena[0] = 0x56;
  cpu.Eip = 0xffff;
  assert(protected_fetch(&cpu, 2) == 0x5678u);
  assert(cpu.Eip == 1);

  /* Normal flat memory uses single-width loads/stores, including unaligned. */
  cpu.SegmentCache[DS] = (DOS_DESCRIPTOR){0, 0xffffffffu, 0x92, 4, 1};
  arena[0x2001] = 0x78; arena[0x2002] = 0x56;
  arena[0x2003] = 0x34; arena[0x2004] = 0x12;
  assert(pm_read(&cpu, DS, 0x2001, 32) == 0x12345678u);
  assert(pm_write(&cpu, DS, 0x2011, 32, 0xa1b2c3d4u));
  assert(arena[0x2011] == 0xd4 && arena[0x2012] == 0xc3 &&
         arena[0x2013] == 0xb2 && arena[0x2014] == 0xa1);
  PM_MOD operand = {0, 0, 0, 0, DS, 0x2001};
  assert(pm_read_rm(&cpu, operand, 32) == 0x12345678u);
  assert(pm_write_rm(&cpu, (PM_MOD){0,0,0,0,DS,0x2021}, 32, 0xdecafbad));
  assert(arena[0x2021] == 0xad && arena[0x2024] == 0xde);

  /* Chain-4 VGA accesses bypass per-byte plane helpers and dirty the frame. */
  cpu.VideoMode = 0x13; cpu.VgaSequencer[4] = 8; cpu.VideoDirty = 0;
  video_writes = 0;
  assert(pm_write(&cpu, DS, 0xa0001, 32, 0x78563412u));
  assert(cpu.VideoDirty && video_writes == 0);
  assert(arena[0xa0001] == 0x12 && arena[0xa0004] == 0x78);
  assert(pm_write_rm(&cpu, (PM_MOD){0,0,0,0,DS,0xa0010}, 16, 0x2211));
  assert(arena[0xa0010] == 0x11 && arena[0xa0011] == 0x22);

  /* Planar and boundary-crossing VGA accesses retain the byte-wise device
   * path rather than silently treating those bytes as linear RAM. */
  cpu.VgaSequencer[4] = 0; cpu.VideoDirty = 0; video_writes = 0;
  assert(pm_write_rm(&cpu, (PM_MOD){0,0,0,0,DS,0xa0008}, 16, 0xbeefu));
  assert(video_writes == 2 && cpu.VideoDirty);
  video_writes = 0;
  assert(pm_write(&cpu, DS, 0x9ffff, 16, 0x1234u));
  assert(arena[0x9ffff] == 0x34 && arena[0xa0000] == 0x12);
  assert(video_writes == 1);

  video_reads = 0;
  arena[0xa0010] = 0xaa; arena[0xa0011] = 0xbb;
  assert(pm_read_rm(&cpu, (PM_MOD){0,0,0,0,DS,0xa0010}, 16) == 0xbbaau);
  assert(video_reads == 2);
  cpu.Registers[BX] = 0xff80; cpu.Registers[AX] = 0x12f0;
  cpu.Registers32[AX] = 0x12f0; cpu.Eflags = 0x246;
  arena[0x70] = 0xab;
  pm_xlat(&cpu, DS, 0);
  assert(cpu.Registers[AX] == 0x12ab && cpu.Eflags == 0x246);
  cpu.Registers32[BX] = 0x10000; cpu.Registers[AX] = 0x34ff; cpu.Registers32[AX] = 0x34ff;
  arena[0x100ff] = 0xcd; pm_xlat(&cpu, DS, 1);
  assert(cpu.Registers[AX] == 0x34cd && cpu.Eflags == 0x246);
  /* A real guest IDT receives a queued #GP; the faulting instruction must
   * stop touching memory before the main loop builds the exception frame. */
  cpu.Idtr.Base = 0x1000; cpu.Idtr.Limit = 0x7ff;
  arena[0x1000 + 13 * 8 + 5] = 0xe6;
  cpu.SegmentCache[DS].Valid = 0; cpu.Running = 1;
  assert(pm_read(&cpu, DS, 0, 16) == 0);
  assert(cpu.PendingException == 14 && cpu.Running);
  assert(!pm_write_rm(&cpu, (PM_MOD){0,0,0,0,DS,0}, 16, 0x1234));
  U32 old_ip = cpu.Eip;
  assert(protected_fetch(&cpu, 1) == 0 && cpu.Eip == old_ip);
  assert(!pm_irq_installed(&cpu, 8, 0));
  arena[0x1000 + 8 * 8 + 5] = 0xe6;
  assert(pm_irq_installed(&cpu, 8, 0));
  cpu.DpmiHostSelector = 0x20;
  assert(pm_irq_installed(&cpu, 8, 0));
  cpu.DpmiPmVectorSelector[8] = 0x28;
  assert(pm_irq_installed(&cpu, 8, 0));
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='sv-dos-fastpath-') as directory:
    cfile = Path(directory) / 'fastpath.c'
    exe = Path(directory) / 'fastpath'
    cfile.write_text(fast_prelude + linear_source + '\n' + reg_source + '\n' + mem_source + '\n' + rm_source + '\n' + irq_source + '\n' + fast_checks)
    subprocess.run([os.environ.get('HOSTCC', 'cc'), '-std=gnu11', '-Wall', '-Wextra',
                    '-Werror', str(cfile), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS DOS flat-segment, bulk-fetch, VM-context register, and fast-memory regressions')




# The main DOS runner carries its DOS_VM pointer through the instruction loop.
# In protected mode this avoids a current-thread/context lookup per instruction.
dos_source = (root / 'kernel/dos/Dos.c').read_text()
runner_start = dos_source.index('U8 run_vm(DOS_VM *vm) {')
runner_end = dos_source.index('\nvoid DosRun(', runner_start)
runner = dos_source[runner_start:runner_end]
assert 'while (vm->Running)' in runner
assert 'DosCpuRunBatch(vm, DOS_CPU_BATCH_SIZE)' in runner
assert 'KeGetCurrentThread' not in runner
assert 'step_vm(vm);' not in runner
step_start = source.index('static __attribute__((always_inline)) inline void step_vm_body(DOS_VM *vm) {')
step_end = source.index('\n/* Public one-step entry', step_start)
step_body = source[step_start:step_end]
assert 'DOS_VM *vm = current()' not in step_body
assert 'step_protected(vm);' in step_body
assert 'dos_dispatch_hardware(vm)' in step_body
batch_start = source.index('U32 DosCpuRunBatch(DOS_VM *vm, U32 max_steps) {')
batch_end = source.index('\n/* Compatibility entry point', batch_start)
batch_body = source[batch_start:batch_end]
assert 'vm->Steps++;' in batch_body
assert 'step_vm_body(vm);' in batch_body
assert 'executed < max_steps && vm->Running' in batch_body
print('PASS batched DOS VM-context hot instruction loop')

# Flat DOS/4GW instruction fetch takes the short linear-RAM path; unusual
# descriptors and address boundaries still use the checked translation path.
assert 'cs->Base == 0 && cs->Limit == 0xffffffffu' in source
assert 'vm->Eip < MEM_SIZE && width <= MEM_SIZE - vm->Eip' in source
# DOS/4GW's identical-image EXEC is a bootstrap transition, so the top-level
# stub returns the child's exit code instead of re-entering the launcher.
dos_source = (root / 'kernel/dos/Dos.c').read_text()
interrupt_source = (root / 'kernel/dos/Interrupt.c').read_text()
assert 'vm->Dos4gImage = DosImageIsDos4g(image, (U32)size);' in dos_source
assert 'parent->ExecDepth == 0' in interrupt_source
assert 'DosImageHash((const U8 *)image, (U32)size) == parent->ImageHash' in interrupt_source
assert 'parent->Running = FALSE;' in interrupt_source
print('PASS DOS/4GW self-exec termination and flat instruction-fetch fast path')

# Run the interpreter's relative JMP cases with the production fetch helpers.
# The displacement is relative to IP after fetching the entire instruction.
jump_start = source.index('  case 0xe9:', source.index('inline void step_vm_body'))
jump_end = source.index('  case 0xd0:', jump_start)
fetch_start = source.index('static U8 fetch8(void)')
fetch_end = source.index('static U32 read32(', fetch_start)
jump_prelude = r'''
#include <stdint.h>
#include <assert.h>
typedef uint8_t U8;
typedef uint16_t U16;
typedef uint32_t U32;
typedef int32_t INT32;
typedef int64_t INT64;
#define CS 1
static U8 memory[65536];
static U16 ip, seg[6];
static U8 rb(U16 s, U16 o) { (void)s; return memory[o]; }
static void fail(const char *s) { (void)s; assert(0); }
'''
jump_test = r'''
int main(void) {
  ip = 0x100; memory[0x100] = 0xe9; memory[0x101] = 5;
  jump(); assert(ip == 0x108);
  ip = 0x100; memory[0x101] = 0xfd; memory[0x102] = 0xff;
  jump(); assert(ip == 0x100);
  ip = 0x100; memory[0x100] = 0xeb; memory[0x101] = 5;
  jump(); assert(ip == 0x107);
  ip = 0x100; memory[0x101] = 0xfe;
  jump(); assert(ip == 0x100);
  ip = 0xfffe; memory[0xfffe] = 0xeb; memory[0xffff] = 2;
  jump(); assert(ip == 2);
  ip = 0xfffe; memory[0xfffe] = 0xe9; memory[0xffff] = 0xfd;
  memory[0] = 0xff;
  jump(); assert(ip == 0xfffe);
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='sv-dos-jmp-') as directory:
    cfile = Path(directory) / 'jump.c'
    exe = Path(directory) / 'jump'
    cfile.write_text(jump_prelude + source[fetch_start:fetch_end] +
                    'static void jump(void) { int operand32 = 0; '
                    'switch (fetch8()) {\n' + source[jump_start:jump_end] +
                    'default: assert(0); }}\n' + jump_test)
    for optimization in ('-Og', '-O2'):
        subprocess.run([os.environ.get('HOSTCC', 'cc'), '-std=c11', optimization,
                        '-Wall', '-Wextra', '-Werror', str(cfile), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
print('PASS DOS relative JMP forward, backward and IP wraparound')

# Windows 95 VMM32 uses operand-size-prefixed PUSHAD/POPAD on a 16-bit stack.
# Execute the production cases and verify the following RET sees its caller.
stack_start = source.index('  case 0x60: {', source.index('inline void step_vm_body'))
stack_end = source.index('  case 0x69:', stack_start)
stack_prelude = r'''
#include <stdint.h>
#include <assert.h>
typedef uint16_t U16;
typedef uint32_t U32;
#define AX 0
#define CX 1
#define DX 2
#define BX 3
#define SP 4
#define BP 5
#define SI 6
#define DI 7
static U16 r[8];
static U32 r32[8];
static unsigned char memory[65536];
static void push(U16 value) {
  r[SP] -= 2;
  memory[r[SP]] = value; memory[(U16)(r[SP]+1)] = value >> 8;
}
static U16 pop(void) {
  U16 value = memory[r[SP]] | (U16)memory[(U16)(r[SP]+1)] << 8;
  r[SP] += 2; return value;
}
static void push32(U32 value) { push(value >> 16); push(value); }
static U32 pop32(void) { U32 lo = pop(); return lo | (U32)pop() << 16; }
'''
stack_checks = r'''
int main(void) {
  for (unsigned wrap = 0; wrap < 2; wrap++) {
    for (unsigned i = 0; i < 8; i++) {
      r32[i] = 0x12340000u + i; r[i] = r32[i];
    }
    r[SP] = wrap ? 0x10 : 0x6720;
    r32[SP] = 0xabcd0000u | r[SP];
    push(0x19d1);
    U16 before = r[SP];
    execute(0x60, 1);
    assert(r[SP] == (U16)(before - 32));
    for (unsigned i = 0; i < 8; i++) r32[i] = (r32[i] & 0xffff0000u) | r[i];
    execute(0x61, 1);
    assert(r[SP] == before);
    assert(r32[SP] == (0xabcd0000u | before));
    for (unsigned i = 0; i < 8; i++)
      if (i != SP) assert(r32[i] == 0x12340000u + i);
    assert(pop() == 0x19d1);
  }
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='sv-dos-popad-') as directory:
    cfile = Path(directory) / 'stack.c'
    exe = Path(directory) / 'stack'
    cfile.write_text(stack_prelude +
                    'static void execute(unsigned op, int operand32) { switch(op) {\n' +
                    source[stack_start:stack_end] + 'default: assert(0); }}\n' + stack_checks)
    subprocess.run([os.environ.get('HOSTCC', 'cc'), '-std=c11', '-O2', '-Wall',
                    '-Wextra', '-Werror', str(cfile), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS DOS POPAD stack advancement, upper ESP preservation and stack wraparound')

lea_start = source.index('  case 0x8d: {', source.index('inline void step_vm_body'))
lea_end = source.index('  case 0xc4:', lea_start)
decode_start = source.rindex('typedef struct {', 0, source.index('static MOD decode('))
decode_end = source.index('static U16 read_rm(', decode_start)
lea_prelude = r'''
#define AX 0
#define CX 1
#define DX 2
#define BX 3
#define SP 4
#define BP 5
#define SI 6
#define DI 7
#define DS 3
#define SS 2
static U16 r[8]; static U32 r32[8];
'''
lea_checks = r'''
int main(void) {
  /* VMM32: 67 66 8D 0C 08, LEA ECX,[EAX+ECX]. */
  memory[0]=0x0c; memory[1]=0x08; ip=0;
  r32[AX]=0x8000; r32[CX]=0x98000;
  execute_lea(1,1);
  assert(r32[CX]==0xa0000 && r[CX]==0 && ip==2);
  /* Address size and destination size are independent. */
  memory[0]=0x08; ip=0; r[BX]=0xff00; r[SI]=0x200;
  execute_lea(1,0);
  assert(r32[CX]==0x100 && r[CX]==0x100);
  memory[0]=0x0c; memory[1]=0x08; ip=0;
  r32[AX]=0x12345000; r32[CX]=0x98763000;
  execute_lea(0,1);
  assert(r[CX]==0x8000 && r32[CX]==0x98763000);
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='sv-dos-lea-') as directory:
    cfile = Path(directory) / 'lea.c'
    exe = Path(directory) / 'lea'
    cfile.write_text(jump_prelude + lea_prelude + source[fetch_start:fetch_end] +
                    source[decode_start:decode_end] +
                    'static void execute_lea(int operand32, int address32) { int override=-1; switch(0x8d) {\n' +
                    source[lea_start:lea_end] + 'default: assert(0); }}\n' + lea_checks)
    subprocess.run([os.environ.get('HOSTCC', 'cc'), '-std=c11', '-O2', '-Wall',
                    '-Wextra', '-Werror', str(cfile), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS DOS LEA full 32-bit result, SIB decoding and independent address/operand sizes')

shld_start = source.index('    if (extension == 0xa4u || extension == 0xa5u ||', source.index('inline void step_vm_body'))
shld_end = source.index('    if (extension == 0xbcu', shld_start)
shld_prelude = r'''
typedef int BOOLEAN;
#define CF 1u
#define ZF 0x40u
#define SF 0x80u
#define OF 0x800u
static U16 flags;
static int parity(U8 value) { return !__builtin_parity((unsigned)value); }
static U16 read_rm(MOD m, int wide) { assert(m.mod==3 && wide); return r[m.rm]; }
static U32 read32(U16 s,U32 o) { (void)s;(void)o;assert(0);return 0; }
static void write32(U16 s,U32 o,U32 v) { (void)s;(void)o;(void)v;assert(0); }
static void write_rm(MOD m,int wide,U16 v) { assert(m.mod==3 && wide);r[m.rm]=v; }
'''
shld_checks = r'''
int main(void) {
  /* VMM32 forms CX:DX for seeking with SHLD ECX,EDX,16. */
  memory[0]=0xd1;memory[1]=16;ip=0;
  r32[CX]=0xdead0002;r[CX]=2;r32[DX]=0x143d0;r[DX]=0x43d0;
  execute_shift(0xa4,1);
  assert(r32[CX]==0x20001 && r[CX]==1);
  r32[CX]=(r32[CX]&0xffff0000u)|r[CX];
  assert(r32[CX]==0x20001);
  memory[0]=0xd1;memory[1]=16;ip=0;
  r32[CX]=0x12345678;r[CX]=0x5678;r32[DX]=0xabcdef01;r[DX]=0xef01;
  execute_shift(0xac,1);
  assert(r32[CX]==0xef011234 && r[CX]==0x1234);
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='sv-dos-shld-') as directory:
    cfile = Path(directory) / 'shift.c'
    exe = Path(directory) / 'shift'
    cfile.write_text(jump_prelude + lea_prelude + source[fetch_start:fetch_end] +
                    source[decode_start:decode_end] + shld_prelude +
                    'static void execute_shift(U8 extension,int operand32) { int override=-1,address32=0; (void)fail;\n' +
                    source[shld_start:shld_end] + '}\n' + shld_checks)
    subprocess.run([os.environ.get('HOSTCC', 'cc'), '-std=c11', '-O2', '-Wall',
                    '-Wextra', '-Werror', str(cfile), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS DOS SHLD/SHRD 32-bit register mirrors and VMM32 seek high word')

f7_start = source.index('    if (wide && operand32) {', source.index('  case 0xf7:', source.index('inline void step_vm_body')))
f7_end = source.index('    U16 v = read_rm(m, wide);', f7_start)
alu_start = source.index('static U32 alu32(')
alu_end = source.index('\n\ntypedef struct {', alu_start)
f7_prelude = r'''
typedef uint64_t U64;
#define AF 0x10u
static int exceptions;
static int dos_has_guest_interrupt_handler(unsigned vector) { assert(vector==0);return 1; }
static void dos_int(unsigned vector) { assert(vector==0);exceptions++; }
'''
f7_checks = r'''
static void setup(U8 modrm) {
  memory[0]=modrm;ip=0;flags=2;exceptions=0;
}
int main(void) {
  (void)read_rm;(void)write_rm;
  setup(0xe2);r32[AX]=0x10000;r32[DX]=0x1000;execute_f7();
  assert(r32[AX]==0x10000000 && r32[DX]==0 && !(flags&(CF|OF)));
  assert(r[AX]==0 && r[DX]==0);
  setup(0xe3);r32[AX]=0xffffffff;r32[BX]=2;execute_f7();
  assert(r32[AX]==0xfffffffe && r32[DX]==1 && (flags&(CF|OF))==(CF|OF));
  setup(0xeb);r32[AX]=(U32)-2;r32[BX]=3;execute_f7();
  assert(r32[AX]==(U32)-6 && r32[DX]==0xffffffff && !(flags&(CF|OF)));
  setup(0xf3);r32[DX]=1;r32[AX]=0;r32[BX]=2;execute_f7();
  assert(r32[AX]==0x80000000 && r32[DX]==0 && !exceptions);
  setup(0xfb);r32[DX]=0xffffffff;r32[AX]=(U32)-7;r32[BX]=3;execute_f7();
  assert(r32[AX]==(U32)-2 && r32[DX]==0xffffffff && !exceptions);
  setup(0xf3);r32[DX]=2;r32[AX]=0;r32[BX]=2;execute_f7();
  assert(exceptions==1 && ip==0 && r32[DX]==2 && r32[AX]==0);
  setup(0xf3);r32[BX]=0;execute_f7();assert(exceptions==1);
  setup(0xfb);r32[DX]=0x80000000;r32[AX]=0;r32[BX]=0xffffffff;execute_f7();
  assert(exceptions==1 && r32[DX]==0x80000000);
  setup(0xd3);r32[BX]=0x12345678;execute_f7();assert(r32[BX]==0xedcba987 && r[BX]==0xa987);
  setup(0xdb);r32[BX]=1;execute_f7();assert(r32[BX]==0xffffffff && (flags&CF));
  setup(0xc3);memory[1]=0;memory[2]=0;memory[3]=1;memory[4]=0;
  r32[BX]=0x10000;execute_f7();assert(ip==5 && !(flags&ZF));
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='sv-dos-f7-') as directory:
    cfile = Path(directory) / 'f7.c'
    exe = Path(directory) / 'f7'
    cfile.write_text(jump_prelude + lea_prelude + source[fetch_start:fetch_end] +
                    source[decode_start:decode_end] + shld_prelude + f7_prelude +
                    source[alu_start:alu_end] +
                    'static void execute_f7(void) { int wide=1,operand32=1; U16 instruction_ip=ip; MOD m=decode(-1,0);\n' +
                    source[f7_start:f7_end] + '}\n' + f7_checks)
    subprocess.run([os.environ.get('HOSTCC', 'cc'), '-std=c11', '-O2', '-Wall',
                    '-Wextra', '-Werror', '-fsanitize=undefined', str(cfile), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('PASS DOS 32-bit F7 arithmetic, full products, signed division and divide errors')

control_start = source.index('static int dos_read_control(')
control_end = source.index('/* 32-bit non-PAE x86 page walk.', control_start)
control_fixture = r'''
#include <stdint.h>
#include <assert.h>
#include <string.h>
typedef uint32_t U32;
typedef struct { U32 Cr0,Cr2,Cr3,Cr4; U32 PageCache[512]; } DOS_VM;
static DOS_VM cpu;
static int enter_protected_mode(U32 value) {cpu.Cr0=value;return 1;}
'''
control_checks = r'''
int main(void) {
  U32 value=0;
  unsigned registers[]={0,2,3,4};
  for(unsigned i=0;i<4;i++) {
    U32 written=0x12345000u+i;
    assert(dos_write_control(&cpu,registers[i],written));
    assert(dos_read_control(&cpu,registers[i],&value) && value==written);
  }
  assert(!dos_read_control(&cpu,1,&value));
  assert(!dos_write_control(&cpu,1,0));
  assert(!dos_read_control(&cpu,7,&value));
  return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='sv-dos-control-') as directory:
    cfile=Path(directory)/'control.c';exe=Path(directory)/'control'
    cfile.write_text(control_fixture+source[control_start:control_end]+control_checks)
    subprocess.run([os.environ.get('HOSTCC','cc'),'-std=c11','-O2','-Wall','-Wextra','-Werror',str(cfile),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
print('PASS DOS CR0/CR2/CR3/CR4 full-width round trips and invalid registers')
