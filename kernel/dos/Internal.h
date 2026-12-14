#ifndef SVINDOWS_DOS_INTERNAL_H
#define SVINDOWS_DOS_INTERNAL_H

#include <svindows/Dos.h>
#include <svindows/Ex.h>
#include <svindows/Io.h>
#include <svindows/Ke.h>
#include <svindows/Rtl.h>
#include <svindows/Input.h>

typedef UINT8 U8;
typedef UINT16 U16;
typedef UINT32 U32;
typedef UINT64 U64;

#define DOS_REAL_MEMORY_SIZE 0x100000u
#define MEM_SIZE 0x08000000u /* 128 MiB */
#define DOS_CR0_ET 0x10u /* x87 extension type is fixed on 486 and later. */
#define DOS_DPMI_MAX_BLOCKS 128u
#define DOS_XMS_BASE 0x00110000u /* Above the HMA reserved by XMS. */
#define DOS_XMS_CAPACITY (MEM_SIZE - DOS_XMS_BASE)
#define DOS_XMS_MAX_HANDLES 64u
#define DOS_MAX_HANDLES 64u
#define DOS_HW_POLL_INTERVAL 128u
#define DOS_CPU_BATCH_SIZE 4096u
/* DOS 3.1-3.3 compatibility data used by INT 21h/34h, 52h and 5D06h. */
#define DOS_SYSTEM_DATA_SEGMENT 0x0600u
#define DOS_LISTS_OFFSET 0x0022u /* DOS 3.x AH=52h returns ES:BX with BX=0022h. */
#define DOS_SDA_OFFSET 0x0218u /* DOS 3.x: ListOfLists+202h minus 0Ch. */
#define DOS_SDA_SIZE 0x073cu
#define DOS_DPB_OFFSET 0x0a40u
#define DOS_SFT_OFFSET 0x0b00u
#define DOS_SFT_ENTRY_SIZE 0x35u
#define DOS_SFT_ENTRY_COUNT DOS_MAX_HANDLES
#define DOS_CDS_OFFSET 0x1200u
#define DOS_CDS_ENTRY_SIZE 0x45u
#define DOS_DEVICE_CLOCK_OFFSET 0x1600u
#define DOS_DEVICE_CON_OFFSET 0x1612u
#define DOS_DEVICE_AUX_OFFSET 0x1624u
#define DOS_DEVICE_PRN_OFFSET 0x1636u
#define DOS_MAX_BLOCKS 128u
#define PSP 0x1000u
#define DOS_BUILTIN_SEGMENT 0xf000u
#define DOS_BUILTIN_OFFSET(vector) (0x1000u + (U16)(vector) * 4u)
#define DOS_IDE_BIOS_IO_OFFSET 0x1c00u
#define DOS_IDE_BIOS_TASK_FILE 0x1c80u
#define DOS_VGA_BIOS_IO_OFFSET 0x1d00u
#define DOS_VGA_BIOS_IO_DATA 0x1e00u
#define DOS_PS2_BIOS_IRQ_OFFSET 0x1f00u
#define DOS_PS2_BIOS_ENABLE_OFFSET 0x1f80u
#define DOS_PS2_BIOS_DATA 0x4acu
#define DOS_ENV_SEGMENT 0x0f00u
#define DOS_ENV_SIZE 0x1000u
#define CF 1u
#define AF 0x10u
#define ZF 0x40u
#define SF 0x80u
#define OF 0x800u
#define DF 0x400u
#define AX 0
#define CX 1
#define DX 2
#define BX 3
#define SP 4
#define BP 5
#define SI 6
#define DI 7
#define ES 0
#define CS 1
#define SS 2
#define DS 3
#define FS 4
#define GS 5

typedef struct _DOS_FILE {
  U8 *Data;
  SIZE_T Size, Position;
  BOOLEAN Writable;
  BOOLEAN Readable;
  U16 References;
  char Path[260];
} DOS_FILE;

typedef struct _DOS_BLOCK {
  U16 Segment, Paragraphs;
  BOOLEAN Used;
  U16 OwnerPsp;
} DOS_BLOCK;

typedef struct _DOS_DESCRIPTOR {
  U32 Base;
  U32 Limit;
  U8 Access;
  U8 Flags;
  BOOLEAN Valid;
} DOS_DESCRIPTOR;

#define DOS_JIT_CACHE_ENTRIES 256u
typedef struct _DOS_JIT_OP {
  U8 Kind, Opcode, Width, ModRm;
  U8 Reg, Reg2, Segment, Condition;
  U8 BaseReg, IndexReg, Scale, HasSib;
  U32 Displacement, Immediate, NextIp, Target;
} DOS_JIT_OP;
typedef struct _DOS_JIT_ENTRY {
  void *Storage;
  U8 *Code;
  U32 StartIp, CodeBase, CodeLimit, Signature;
  U32 SourceLength, InstructionCount;
  U16 Selector;
  BOOLEAN NoJit, BudgetLimited, Warmup;
  U8 WarmCount;
} DOS_JIT_ENTRY;
typedef struct _DOS_JIT_CACHE {
  DOS_JIT_ENTRY Entries[DOS_JIT_CACHE_ENTRIES];
} DOS_JIT_CACHE;

typedef struct _DOS_DPMI_BLOCK {
  U32 Base, Size;
  BOOLEAN Used;
} DOS_DPMI_BLOCK;

typedef struct _DOS_XMS_BLOCK {
  U32 Base, Size;
  BOOLEAN Used;
  U8 LockCount;
} DOS_XMS_BLOCK;

typedef struct _DOS_TABLE_REGISTER {
  U32 Base;
  U16 Limit;
} DOS_TABLE_REGISTER;

typedef struct _DOS_PAGE_CACHE_ENTRY {
  U32 LinearPage, PhysicalPage, Pde, Pte;
  U8 Valid, User, Writable, Dirty;
} DOS_PAGE_CACHE_ENTRY;

typedef struct _DOS_VM {
  U8 *Memory;
  U8 *SourceImage; /* owned file buffer retained for a raw boot disk */
  U8 *BootDisk;
  U8 BootDiskLastStatus;
  U8 IdeTaskFile[8], IdeControl, IdeCommand, IdeStatus;
  U16 IdeOffset, IdeRemaining;
  U8 IdeMultipleCount, IdeBlockSectors;
  U32 IdeLba;
  U8 IdeSector[16u * 512u];
  U32 BootDiskSize, BootDiskSectors;
  U16 BootDiskHeads, BootDiskSectorsPerTrack, BootDiskCylinders;
  U8 BootDrive;
  BOOLEAN BootDiskDirty;
  char BootDiskPath[260];
  U16 Registers[8], Segments[6], Ip, Flags;
  U32 Registers32[8];
  U64 MmxRegisters[8];
  U32 XmmRegisters[8][4];
  U32 Eip, Eflags, Cr0, Cr2, Cr3, Cr4;
  U32 DebugRegisters[8];
  U32 TestRegisters[2]; /* 386 TR6/TR7, used by the VMM compatibility probe. */
  DOS_PAGE_CACHE_ENTRY PageCache[1024];
  U16 FpuControl, FpuStatus;
  BOOLEAN FpuInitialized; /* host x87 state has been initialized for this DOS thread */
  BOOLEAN FpuTraceLogged; /* one-time guest SS:SP diagnostic for first x87 instruction */
  DOS_TABLE_REGISTER Gdtr, Idtr;
  U16 Ldtr, Tr;
  U16 DpmiHostSelector;
  U16 DpmiPmVectorSelector[256];
  U32 DpmiPmVectorOffset[256];
  U16 DpmiPmExceptionSelector[32];
  U32 DpmiPmExceptionOffset[32];
  DOS_DESCRIPTOR LdtCache, SegmentCache[6];
  DOS_DESCRIPTOR DpmiDescriptors[128];
  BOOLEAN DpmiDescriptorUsed[128];
  BOOLEAN DpmiDosDescriptor[128];
  DOS_DPMI_BLOCK DpmiBlocks[DOS_DPMI_MAX_BLOCKS];
  DOS_XMS_BLOCK XmsBlocks[DOS_XMS_MAX_HANDLES];
  U32 XmsUsed;
  U16 XmsA20Global, XmsA20Local;
  BOOLEAN XmsHmaOwned;
  struct {
    U16 Selector;
    U32 Offset, RegistersOffset;
    U16 RegistersSelector;
    BOOLEAN Used;
  } DpmiCallbacks[16];
  U32 DpmiNextLinear;
  BOOLEAN DpmiClient32;
  BOOLEAN ProtectedMode;
  U8 PendingException;
  U16 PendingExceptionError;
  U8 Cpl; /* Real-to-protected entry starts at ring zero regardless of CS bits. */
  U8 Mpl; /* DOSBox memory privilege level used while recursively handling #PF. */
  U8 PageFaultDepth;
  struct {
    U8 PreviousMpl;
    U16 Cs;
    U32 Eip, Linear, PageEntryAddress;
  } PageFaultStack[80];
  DOS_FILE *Files[DOS_MAX_HANDLES];
  DOS_BLOCK Blocks[DOS_MAX_BLOCKS];
  U16 InitialParagraphs;
  U16 DosAllocationStrategy;
  U16 CurrentPsp; /* DOS current process, switchable by INT 21h/50h. */
  U16 DosExecVm, DosExecDataSegment, DosExecDataOffset;
  U16 CountryCode;
  U32 ImageSize, ImageHash;
  U16 DosVersion; /* INT 21h/AH=30 compatibility version (AL major, AH minor). */
  BOOLEAN DosWindows31; /* Windows 3.1 draws its cursor through GDI/MOUSE.DRV. */
  BOOLEAN DosWindows2; /* Windows 2 draws its cursor into guest video memory. */
  U8 InDosCount; /* DOS-visible SDA byte returned by INT 21h/AH=34h. */
  BOOLEAN Dos4gImage;
  U8 CtrlBreak;
  U8 VideoMode;
  U8 VideoDisplayMode; /* Mode currently scanned out; may differ on preserve-mode BIOS calls. */
  U8 VgaDac[768];
  U8 VgaPlanes[4][65536];
  U8 VgaLatches[4];
  U8 VgaDacWriteIndex, VgaDacReadIndex, VgaDacComponent;
  U8 VgaAttributeIndex, VgaSequencerIndex, VgaGraphicsIndex, VgaCrtcIndex;
  BOOLEAN VgaAttributeDisplayEnabled, VgaDacReadMode;
  U8 VgaDacMask, VgaSpeakerControl, VgaMiscOutput;
  U8 VgaAttribute[0x15], VgaSequencer[5], VgaGraphics[9], VgaCrtc[0x19];
  U8 VgaAttributeDataPhase;
  U8 KeyboardData, KeyboardDataReady;
  U16 MouseX, MouseY, MouseMinX, MouseMaxX, MouseMinY, MouseMaxY;
  U16 MouseLastX, MouseLastY;
  U16 MouseHostX, MouseHostY;
  U16 MouseMotionX, MouseMotionY;
  U16 MouseCallbackOffset, MouseCallbackSegment, MouseCallbackMask;
  struct { U16 Mask, Offset, Segment; } MouseAltCallbacks[3];
  U8 MouseAltPendingEvents[3];
  U16 MouseConditionalLeft, MouseConditionalTop;
  U16 MouseConditionalRight, MouseConditionalBottom;
  INT16 MouseHotX, MouseHotY;
  U16 MouseAndMask[64][8], MouseXorMask[64][8];
  U8 MouseCursorWidthWords, MouseCursorHeight;
  U16 MouseSensitivityX, MouseSensitivityY, MouseDoubleSpeedThreshold;
  U16 MouseRatioX, MouseRatioY;
  U16 MouseTextScreenMask, MouseTextCursorMask;
  U16 MouseSavePage;
  U16 MousePressX[3], MousePressY[3], MouseReleaseX[3], MouseReleaseY[3];
  U16 MousePressCount[3], MouseReleaseCount[3];
  U8 MouseButtons, MouseLastButtons, MouseHideCount, MousePendingEvents;
  U8 MousePage;
  U8 MouseTextCursorType, MouseTextCursorStart, MouseTextCursorEnd;
  BOOLEAN MouseConditionalOff, MouseDisabled;
  BOOLEAN MouseCallbackActive;
  U16 MouseCallbackReturnIp, MouseCallbackReturnCs, MouseCallbackSavedFlags;
  U16 MouseCallbackSavedRegisters[8], MouseCallbackSavedSegments[6];
  U32 MouseHostSeq;
  U16 MouseVideoWidth, MouseVideoHeight;
  BOOLEAN MouseInitialized;
  BOOLEAN MouseWindowsVersionProbe;
  U8 Ps2CommandByte, Ps2WriteCommand, Ps2MouseParameter;
  U8 Ps2Queue[32], Ps2QueueAux[32], Ps2Head, Ps2Count;
  U8 Ps2MouseEnabled, Ps2MouseButtons, Ps2MouseRate, Ps2MouseResolution;
  U8 Ps2MouseRemote, Ps2MouseScaling, Ps2MouseLastByte;
  U32 Ps2MouseSeq;
  INT32 Ps2MouseX, Ps2MouseY;
  U8 PicMasterMask, PicSlaveMask;
  U8 PicMasterVectorBase, PicSlaveVectorBase;
  U8 PicMasterInitStep, PicSlaveInitStep;
  U8 PicIrr[2], PicIsr[2], PicCommandReadIsr[2];
  BOOLEAN PicAutoEoi[2];
  U8 PicSpecialMask[2];
  U8 PicEdgeLevelControl[2];
  U8 PitControl, PitReadPhase, PitWritePhase, PitLowByte;
  U16 PitReload, PitLatch;
  U8 PitLatched, PitStatusLatch, PitStatusLatched;
  U8 Pit1Control, Pit1ReadPhase, Pit1WritePhase, Pit1LowByte;
  U16 Pit1Reload, Pit1Latch;
  U32 Pit1EpochTick;
  U8 Pit1Latched, Pit1StatusLatch, Pit1StatusLatched;
  U16 DmaRegisters[8];
  U8 DmaPageRegisters[16], DmaFlipFlop, DmaStatus;
  U8 DmaCommand, DmaMask, DmaMode;
  U8 SbDspCommand, SbDspArgsNeeded, SbDspArgCount;
  U8 SbDspResponse[8], SbDspResponseHead, SbDspResponseCount;
  U8 SbDspVersionMajor, SbDspVersionMinor;
  U8 SbDspArgs[4];
  UINT64 SbDmaAllocationPhysical;
  U8 *SbDmaBuffer;
  BOOLEAN SbDspReset, SbHardwarePresent;
  U32 LastVideoTick, LastTimerTick, DosTimerPhase, VideoPresentPhase;
  U64 TscBase, TscLast;
  U32 VideoFpsLastTick, VideoFpsFrames;
  U32 PortTraceCount;
  U8 UartRegisters[2][8];
  U8 UartRx[2][64], UartRxHead[2], UartRxTail[2];
  U32 SerialMouseHostSeq;
  INT32 SerialMouseHostX, SerialMouseHostY;
  U8 SerialMouseButtons;
  U8 SerialMouseUart;
  BOOLEAN SerialMouseActive;
  BOOLEAN BiosFontsReady;
  void *XDisplay;
  BOOLEAN XSession;
  BOOLEAN VideoActive;
  BOOLEAN VideoDirty;
  BOOLEAN KeyboardMirrorActive;
  U16 DtaSegment, DtaOffset;
  char SearchDirectory[260], SearchPattern[11];
  U32 SearchIndex;
  U16 SearchAttributes, SearchDtaSegment, SearchDtaOffset;
  BOOLEAN SearchActive;
  U8 ExecDepth, LastChildExitCode, LastChildTerminationType;
  BOOLEAN ChildStatusAvailable;
  U16 LastDosError;
  int Running, ExitCode, Fault;
  U32 Steps;
  U32 CurrentInstructionIp;
  U8 CurrentOpcode;
  U8 CurrentRepeatPrefix;
  U8 InterruptShadow;
  BOOLEAN Halted;
  /* Windows 95's VMM protection-error stub prints its message and then
   * returns to COMMAND.COM, which clears text memory.  Keep the VM parked
   * on the error frame instead of letting the shell erase it. */
  BOOLEAN PanicScreen;
  U32 HardwarePollDeadline;
  U32 HardwarePollCountdown; /* compatibility mirror for native JIT probes */
  DOS_JIT_CACHE *JitCache;
  U32 JitLastExecuted;
} DOS_VM;

static inline DOS_VM *current(void) {
  PKTHREAD thread = KeGetCurrentThreadFast();
  return thread ? (DOS_VM *)thread->DosContext : NULL;
}
#define mem (current()->Memory)
#define r (current()->Registers)
#define r32 (current()->Registers32)
#define seg (current()->Segments)
#define ip (current()->Ip)
#define flags (current()->Flags)
#define files (current()->Files)
#define running (current()->Running)
#define exit_code (current()->ExitCode)
#define fault (current()->Fault)
#define steps (current()->Steps)

static inline U32 addr(U16 s, U32 o) {
  U32 linear = ((U32)s << 4) + o;
  return (current()->XmsA20Global || current()->XmsA20Local)
             ? linear : (linear & 0xfffffu);
}
U8 DosVideoReadMemory(DOS_VM *vm, U32 linear);
void DosVideoWriteMemory(DOS_VM *vm, U32 linear, U8 value);
static inline U8 rb(U16 s, U32 o) {
  U32 linear = addr(s, o);
  if (linear >= MEM_SIZE) {
    static U32 out_of_range_reads;
    if (current()->BootDisk && out_of_range_reads++ < 16u) {
      U32 pc = ((U32)seg[CS] << 4) + ip;
      KeLog("[dos-memory-oob-read] at=%04x:%08x linear=%08x cs:ip=%04x:%08x op=%02x%02x%02x%02x pm=%u DS:ES=%04x:%04x EAX=%08x EBX=%08x ECX=%08x EDX=%08x ESI=%08x EDI=%08x\n",
            s, o, linear, seg[CS], ip,
            pc < MEM_SIZE ? mem[pc] : 0, pc + 1u < MEM_SIZE ? mem[pc + 1u] : 0,
            pc + 2u < MEM_SIZE ? mem[pc + 2u] : 0, pc + 3u < MEM_SIZE ? mem[pc + 3u] : 0,
            current()->ProtectedMode, seg[DS], seg[ES], r32[AX], r32[BX],
            r32[CX], r32[DX], r32[SI], r32[DI]);
    }
    return 0;
  }
  return linear >= 0xa0000u && linear < 0xb0000u ? DosVideoReadMemory(current(), linear) : mem[linear];
}
static inline U16 rw(U16 s, U32 o) {
  return rb(s, o) | ((U16)rb(s, o + 1u) << 8);
}
static inline void wb(U16 s, U32 o, U8 v) {
  U32 linear = addr(s, o);
  DOS_VM *vm = current();
  if (linear >= MEM_SIZE) {
    static U32 out_of_range_writes;
    if (vm->BootDisk && out_of_range_writes++ < 16u) {
      U32 pc = ((U32)seg[CS] << 4) + ip;
      KeLog("[dos-memory-oob-write] at=%04x:%08x linear=%08x value=%02x cs:ip=%04x:%08x op=%02x%02x%02x%02x pm=%u DS:ES=%04x:%04x EAX=%08x EBX=%08x ECX=%08x EDX=%08x ESI=%08x EDI=%08x\n",
            s, o, linear, v, seg[CS], ip,
            pc < MEM_SIZE ? mem[pc] : 0, pc + 1u < MEM_SIZE ? mem[pc + 1u] : 0,
            pc + 2u < MEM_SIZE ? mem[pc + 2u] : 0, pc + 3u < MEM_SIZE ? mem[pc + 3u] : 0,
            vm->ProtectedMode, seg[DS], seg[ES], r32[AX], r32[BX], r32[CX],
            r32[DX], r32[SI], r32[DI]);
    }
    return;
  }
  if (vm->BootDisk && (linear == 0x3375u || linear == 0x474bu)) {
    static U32 probe3375_writes, probe474b_writes;
    U32 *counter = linear == 0x3375u ? &probe3375_writes : &probe474b_writes;
    if ((*counter)++ < 128u) {
      U32 pc = ((U32)seg[CS] << 4) + ip;
      KeLog("[dos-w95-v86-state-byte-write] step=%08x from=%04x:%08x dest=%04x:%08x linear=%08x value=%02x before=%02x%02x%02x%02x%02x%02x%02x%02x op=%02x%02x%02x%02x AX=%04x BX=%04x CX=%04x DX=%04x SI=%04x DI=%04x DS:ES=%04x:%04x SS:SP=%04x:%04x\n",
            vm->Steps, seg[CS], ip, s, o, linear, v,
            pc >= 8u ? mem[pc - 8u] : 0, pc >= 7u ? mem[pc - 7u] : 0,
            pc >= 6u ? mem[pc - 6u] : 0, pc >= 5u ? mem[pc - 5u] : 0,
            pc >= 4u ? mem[pc - 4u] : 0, pc >= 3u ? mem[pc - 3u] : 0,
            pc >= 2u ? mem[pc - 2u] : 0, pc >= 1u ? mem[pc - 1u] : 0,
            pc < MEM_SIZE ? mem[pc] : 0, pc + 1u < MEM_SIZE ? mem[pc + 1u] : 0,
            pc + 2u < MEM_SIZE ? mem[pc + 2u] : 0, pc + 3u < MEM_SIZE ? mem[pc + 3u] : 0,
            r[AX], r[BX], r[CX], r[DX], r[SI], r[DI], seg[DS], seg[ES], seg[SS], r[SP]);
    }
  }
  if (vm->BootDisk && linear >= 0xd3000u && linear < 0xd6000u) {
    static U32 vmm32_region_writes;
    if (vmm32_region_writes++ < 24u)
      KeLog("[dos-w95-vmm32-region-write] step=%08x from=%04x:%08x linear=%08x value=%02x\n",
            vm->Steps, seg[CS], ip, linear, v);
  }
  if (vm->BootDisk && linear >= 0xff00u && linear < 0x10000u) {
    static U32 low_boot_data_writes;
    if (low_boot_data_writes++ < 32u)
      KeLog("[dos-w95-low-data-write] step=%08x from=%04x:%08x linear=%08x value=%02x DS:ES=%04x:%04x SS:SP=%04x:%04x\n",
            vm->Steps, seg[CS], ip, linear, v, seg[DS], seg[ES], seg[SS], r[SP]);
  }
  if (vm->BootDisk && linear >= 0x0760u && linear < 0x0780u) {
    static U32 low_callback_writes;
    if (low_callback_writes++ < 32u || (v && low_callback_writes < 128u))
      KeLog("[dos-w95-low-callback-write] step=%08x from=%04x:%08x linear=%08x value=%02x DS:ES=%04x:%04x SS:SP=%04x:%04x\n",
            vm->Steps, seg[CS], ip, linear, v, seg[DS], seg[ES], seg[SS], r[SP]);
  }
  if (vm->BootDisk &&
      ((linear >= 0x3375u && linear <= 0x3375u) ||
       (linear >= 0x474bu && linear <= 0x474bu) ||
       (linear >= 0x5a10u && linear < 0x5a40u) ||
       (linear >= 0x5c80u && linear < 0x5cc8u))) {
    static U32 v86_state_writes;
    if (v86_state_writes++ < 128u)
      KeLog("[dos-w95-v86-state-write] step=%08x from=%04x:%08x linear=%08x value=%02x DS:ES=%04x:%04x SS:SP=%04x:%04x\n",
            vm->Steps, seg[CS], ip, linear, v, seg[DS], seg[ES], seg[SS], r[SP]);
  }
  if (linear >= 0xa0000u && linear < 0xb0000u)
    DosVideoWriteMemory(vm, linear, v);
  else {
    mem[linear] = v;
    if (vm->BootDisk && linear >= 0x0810u && linear <= 0x0813u) {
      static U32 dosmgr_pointer_write_logs;
      if (dosmgr_pointer_write_logs++ < 32u)
        KeLog("[dos-w95-dosmgr-ptr-write] step=%08x at=%04x:%08x linear=%08x value=%02x\n",
              vm->Steps, vm->Segments[CS], vm->Ip, linear, v);
    }
    if (vm->BootDisk && linear >= 0x68be0u && linear < 0x72be0u) {
      static U32 vmm32_memory_write_logs;
      if (vmm32_memory_write_logs++ < 32u)
        KeLog("[dos-w95-vmm32-write] step=%08x at=%04x:%08x linear=%08x value=%02x\n",
              vm->Steps, vm->Segments[CS], vm->Ip, linear, v);
    }
    if (vm->BootDisk && linear >= 0x20u && linear <= 0x23u) {
      static U32 timer_vector_write_logs;
      if (timer_vector_write_logs++ < 64u)
        KeLog("[dos-ivt08-write] step=%08x at=%04x:%04x linear=%04x byte=%02x vector=%04x:%04x ss:sp=%04x:%04x\n",
              vm->Steps, vm->Segments[CS], vm->Ip, linear, v,
              (U16)(vm->Memory[0x22u] | ((U16)vm->Memory[0x23u] << 8)),
              (U16)(vm->Memory[0x20u] | ((U16)vm->Memory[0x21u] << 8)),
              vm->Segments[SS], vm->Registers[SP]);
      if (linear == 0x23u && v == 0x22u && vm->Memory[0x22u] == 0x22u &&
          vm->Memory[0x20u] == 0xdeu && vm->Memory[0x21u] == 0x02u)
        KeLog("[dos-ivt08-install] step=%08x ds:dx=%04x:%04x es:di=%04x:%04x si=%04x cx=%04x ax=%04x code=%02x %02x %02x %02x %02x %02x handler=%02x %02x %02x %02x %02x %02x %02x %02x\n",
              vm->Steps, vm->Segments[DS], vm->Registers[DX],
              vm->Segments[ES], vm->Registers[DI], vm->Registers[SI],
              vm->Registers[CX], vm->Registers[AX],
              vm->Memory[0x9d090u + 0x02dcu], vm->Memory[0x9d090u + 0x02ddu],
              vm->Memory[0x9d090u + 0x02deu], vm->Memory[0x9d090u + 0x02dfu],
              vm->Memory[0x9d090u + 0x02e0u], vm->Memory[0x9d090u + 0x02e1u],
              vm->Memory[0x224feu], vm->Memory[0x224ffu],
              vm->Memory[0x22500u], vm->Memory[0x22501u],
              vm->Memory[0x22502u], vm->Memory[0x22503u],
              vm->Memory[0x22504u], vm->Memory[0x22505u]);
    }
    if (vm->BootDisk && linear >= 0x224feu && linear <= 0x22505u) {
      static U32 timer_handler_write_logs;
      if (timer_handler_write_logs++ < 96u)
        KeLog("[dos-ivt08-handler-write] step=%08x at=%04x:%04x linear=%05x byte=%02x\n",
              vm->Steps, vm->Segments[CS], vm->Ip, linear, v);
    }
    if (vm->VideoDisplayMode <= 6u && linear >= 0xb8000u && linear < 0xc0000u)
      vm->VideoDirty = TRUE;
  }
}
static inline void ww(U16 s, U32 o, U16 v) {
  wb(s, o, (U8)v);
  wb(s, (U16)(o + 1), (U8)(v >> 8));
}
static inline U8 get8(unsigned n) {
  return n < 4 ? (U8)r[n] : (U8)(r[n - 4] >> 8);
}
static inline void set8(unsigned n, U8 v) {
  unsigned i = n & 3;
  r[i] = n < 4 ? (r[i] & 0xff00u) | v : (r[i] & 0xffu) | ((U16)v << 8);
}
static inline U16 word(const U8 *p) {
  return (U16)p[0] | ((U16)p[1] << 8);
}

U16 free_paragraphs_from(U16 start);
U16 dos_alloc(U16 paragraphs);
U16 dos_largest_free(void);
void dos_file_release(DOS_FILE *file);
BOOLEAN guest_path(U16 s, U16 o, char out[260]);
HANDLE standard_handle(U16 slot);
BOOLEAN transfer(U16 slot, void *buffer, U32 length, U32 *done, BOOLEAN write);
void output(U16 slot, const void *p, U32 n);
void say(const char *s);
void dos_name_mask(const char *source, char mask[11]);
BOOLEAN dos_find_next(void);
BOOLEAN dos_find_fcb(U16 source_segment, U16 source_offset, BOOLEAN first);
void fail(const char *s);
void dos_int(U8 n);
void dos_bios_disk(void);
BOOLEAN dos_bios_keyboard_service(void);
BOOLEAN dos_bios_video_service(void);
U32 dos_bios_buffer_address(DOS_VM *vm, U16 segment, U16 offset, BOOLEAN write);
void DosMousePoll(DOS_VM *vm);
void DosPs2Write(DOS_VM *vm, U16 port, U8 value);
void DosPs2Bios(DOS_VM *vm);
U8 DosPs2Read(DOS_VM *vm);
U8 DosPs2Status(DOS_VM *vm);
U8 DosPs2PendingIrq(DOS_VM *vm);

void DosMouseSetDefaultCursor(DOS_VM *vm);
void DosMouseInitialize(DOS_VM *vm);
void DosSerialMousePoll(DOS_VM *vm);
BOOLEAN DosSerialMouseIrqPending(DOS_VM *vm, unsigned uart);
BOOLEAN DosMouseDispatchCallback(DOS_VM *vm);
BOOLEAN DosMouseCallbackReturn(DOS_VM *vm);
void DosInitializeSystemData(DOS_VM *vm, const char *current_directory);
void DosSyncSystemData(DOS_VM *vm, const char *current_directory);
void DosUpdateMemoryControlBlocks(DOS_VM *vm);
void DosUpdateSftEntry(DOS_VM *vm, U16 handle);
U32 DosPortIn(DOS_VM *vm, U16 port, unsigned width);
void DosPortOut(DOS_VM *vm, U16 port, U32 value, unsigned width);
BOOLEAN DosIdePort(DOS_VM *vm, U16 port);
U32 DosIdeRead(DOS_VM *vm, U16 port, unsigned width);
void DosIdeWrite(DOS_VM *vm, U16 port, U32 value, unsigned width);
void DosIdeReset(DOS_VM *vm);
void DosIdeBiosRead(DOS_VM *vm, U32 lba, BOOLEAN extended);
void DosVideoSetMode(DOS_VM *vm, U8 mode);
BOOLEAN DosVideoQueueBiosModeIo(DOS_VM *vm);
void DosVideoTeletype(DOS_VM *vm, U8 ch);
void DosVideoWriteGraphicsCharacter(DOS_VM *vm, U8 ch, U8 color, U16 column, U16 row);
void DosVideoInherit(DOS_VM *destination, const DOS_VM *source);
void DosVideoSetPaletteRegister(DOS_VM *vm, U8 index, U8 value);
U8 DosVideoGetPaletteRegister(DOS_VM *vm, U8 index);
void DosVideoWritePixel(DOS_VM *vm, U16 x, U16 y, U8 color);
void DosVideoInitializeFonts(DOS_VM *vm);
U8 DosVideoReadPixel(DOS_VM *vm, U16 x, U16 y);
void DosVideoPresent(DOS_VM *vm);
void DosVideoStop(DOS_VM *vm);
BOOLEAN KbdInputEventAvailable(void);
BOOLEAN KbdMirroredInputEventAvailable(void);
void step(void);
void step_vm(DOS_VM *vm);
U32 DosCpuRunBatch(DOS_VM *vm, U32 max_steps);
void DosCpuReleasePageBacking(DOS_VM *vm);
void DosSyncLowDosDataAlias(DOS_VM *vm);
U32 DosJitRun(DOS_VM *vm, U32 instruction_budget);
U32 DosJitRunHot(DOS_VM *vm, U32 instruction_budget);
void DosJitDestroy(DOS_VM *vm);
void DosSimdCopy(void *destination, const void *source, SIZE_T byte_count);
void DosSimdFill32(void *destination, U32 value, SIZE_T dword_count);
U32 DosImageHash(const U8 *image, U32 size);
BOOLEAN DosImageIsDos4g(const U8 *image, U32 size);
U8 run_vm(DOS_VM *vm);

void DosXOpen(DOS_VM *vm);
void DosXClose(DOS_VM *vm);
void DosXInherit(DOS_VM *destination, const DOS_VM *source);
void DosXPoll(DOS_VM *vm);
void DosXUpdateInput(DOS_VM *vm);
BOOLEAN DosXPresent(DOS_VM *vm);
BOOLEAN DosReadKey(DOS_VM *vm, UINT32 *event);
BOOLEAN DosKeyAvailable(DOS_VM *vm);
const MOUSE_STATE *DosHostMouse(DOS_VM *vm);

void DosXAgent(DOS_VM *vm, void *packet);
void DosXmsCall(DOS_VM *vm);
void DosVideoDimensions(DOS_VM *vm, U16 *width, U16 *height);
U32 DosVideoRgbPixel(DOS_VM *vm, INT32 x, INT32 y);
#define DOS_X_PACKET_SIZE 76u
#endif
