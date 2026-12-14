/* DOS image loading and VM lifetime. */
#include <svindows/Mm.h>
#include "Internal.h"
#include <svindows/Console.h>


static BOOLEAN dos_command_is_win100_bin(const char *command) {
  if (!command) return FALSE;
  const char *start = command;
  if (*start == '"') start++;
  const char *end = start;
  while (*end && *end != '"' && *end != ' ' && *end != '\t') end++;
  const char *base = start;
  for (const char *p = start; p < end; p++)
    if (*p == '\\' || *p == '/') base = p + 1;
  static const char expected[] = "WIN100.BIN";
  if ((SIZE_T)(end - base) != sizeof(expected) - 1) return FALSE;
  for (SIZE_T i = 0; i < sizeof(expected) - 1; i++) {
    char ch = base[i];
    if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
    if (ch != expected[i]) return FALSE;
  }
  return TRUE;
}

static BOOLEAN dos_command_is_raw_image(const char *command) {
  if (!command) return FALSE;
  const char *start = command;
  while (*start == ' ' || *start == '\t') start++;
  if (*start == '"') start++;
  const char *end = start;
  while (*end && *end != '"' && *end != ' ' && *end != '\t') end++;
  const char *base = start;
  for (const char *p = start; p < end; p++)
    if (*p == '\\' || *p == '/') base = p + 1;
  if ((SIZE_T)(end - base) < 4u) return FALSE;
  const char *ext = end - 4;
  return ext[0] == '.' && (ext[1] == 'I' || ext[1] == 'i') &&
         (ext[2] == 'M' || ext[2] == 'm') &&
         (ext[3] == 'G' || ext[3] == 'g');
}

static BOOLEAN dos_is_raw_boot_image(const char *command, const U8 *image,
                                     SIZE_T size) {
  return dos_command_is_raw_image(command) && image && size >= 512u &&
         image[510] == 0x55u && image[511] == 0xaau;
}

static BOOLEAN dos_image_has_root_file(const U8 *image, SIZE_T size,
                                       const char name[8], const char ext[3]) {
  if (!image || size < 512u) return FALSE;
  U32 reserved = (U32)image[14] | ((U32)image[15] << 8);
  U32 fats = image[16];
  U32 sectors_per_fat = (U32)image[22] | ((U32)image[23] << 8);
  U32 root_entries = (U32)image[17] | ((U32)image[18] << 8);
  U32 root = (reserved + fats * sectors_per_fat) * 512u;
  U32 root_bytes = root_entries * 32u;
  if (root > size || root_bytes > size - root) return FALSE;
  for (U32 offset = root; offset < root + root_bytes; offset += 32u) {
    const U8 *entry = image + offset;
    if (!entry[0]) break;
    if (entry[0] == 0xe5u || entry[11] == 0x0fu) continue;
    if (!memcmp(entry, name, 8u) && !memcmp(entry + 8u, ext, 3u))
      return TRUE;
  }
  return FALSE;
}

static BOOLEAN dos_command_is_windows31(const char *command) {
  if (!command) return FALSE;
  const char *start = command;
  while (*start == ' ' || *start == '\t') start++;
  if (*start == '"') start++;
  const char *end = start;
  while (*end && *end != '"' && *end != ' ' && *end != '\t') end++;
  const char *base = start;
  BOOLEAN windows3 = FALSE;
  for (const char *p = start; p < end; p++) {
    if (*p == '\\' || *p == '/') base = p + 1;
    static const char directory[] = "WINDOWS3";
    unsigned i;
    for (i = 0; i < sizeof(directory) - 1u && p + i < end; i++) {
      char ch = p[i];
      if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
      if (ch != directory[i]) break;
    }
    if (i == sizeof(directory) - 1u) windows3 = TRUE;
  }
  (void)base;
  return windows3;
}

U32 DosImageHash(const U8 *image, U32 size) {
  /* FNV-1a is used only as a cheap identity check for the DOS/4GW self-exec
   * bootstrap, not as a security primitive. */
  U32 hash = 2166136261u;
  for (U32 i = 0; i < size; i++) {
    hash ^= image[i];
    hash *= 16777619u;
  }
  return hash;
}

BOOLEAN DosImageIsDos4g(const U8 *image, U32 size) {
  static const U8 marker[] = {'D','O','S','/','4','G','W'};
  if (!image || size < sizeof(marker)) return FALSE;
  for (U32 i = 0; i <= size - sizeof(marker); i++)
    if (!memcmp(image + i, marker, sizeof(marker))) return TRUE;
  return FALSE;
}

U16 free_paragraphs_from(U16 start) {
  U16 end = 0xa000;
  BOOLEAN followed_by_block = FALSE;
  for (unsigned i = 0; i < DOS_MAX_BLOCKS; i++)
    if (current()->Blocks[i].Used && current()->Blocks[i].Segment >= start &&
        current()->Blocks[i].Segment < end) {
      end = current()->Blocks[i].Segment;
      followed_by_block = TRUE;
    }
  /* Each allocated DOS block has its MCB in the paragraph immediately
   * before Segment. DOSBox's MCB walker stops at that MCB, so that paragraph
   * cannot be reported as free memory to AH=48h/AH=4Ah callers. */
  if (end <= start) return 0;
  U16 free = (U16)(end - start);
  if (followed_by_block && free) free--;
  return free;
}
U16 dos_largest_free(void) {
  U32 start = PSP + current()->InitialParagraphs + 1u, best = 0;
  while (start < 0x9fffu) {
    U32 next = 0x9fffu;
    DOS_BLOCK *occupied = 0;
    for (U32 i = 0; i < DOS_MAX_BLOCKS; i++) {
      DOS_BLOCK *b = &current()->Blocks[i];
      if (b->Used && b->Segment >= start && b->Segment < next) { next = b->Segment; occupied = b; }
    }
    if (next > start) {
      U32 gap = next - start - (occupied ? 1u : 0u);
      if (gap > best) best = gap;
    }
    if (!occupied) break;
    start = next + occupied->Paragraphs + 1u;
  }
  return (U16)best;
}

U16 dos_alloc(U16 paragraphs) {
  if (!paragraphs)
    return 0;
  DOS_VM *vm = current();
  unsigned slot = 0;
  while (slot < DOS_MAX_BLOCKS && current()->Blocks[slot].Used)
    slot++;
  if (slot == DOS_MAX_BLOCKS)
    return 0;
  /* Every allocated DOS block has an MCB paragraph immediately before the
   * returned data segment. Keep allocations beyond the initial PSP's MCB. */
  U32 start = PSP + current()->InitialParagraphs + 1u;
  U32 selected = 0, selected_gap = 0xffffffffu;
  /* DOSBox honors the low six bits as first/best/last-fit and treats the
   * UMB bits as a preference. This VM has no linked UMB chain, so use the
   * requested conventional-memory fit while retaining the guest-visible
   * full strategy value for INT 21h/58h queries. */
  U16 strategy = vm->DosAllocationStrategy & 0x003fu;
  while (start < 0x9fffu) {
    U32 next = 0x9fffu;
    DOS_BLOCK *occupied = 0;
    for (U32 i = 0; i < DOS_MAX_BLOCKS; i++) {
      DOS_BLOCK *block = &current()->Blocks[i];
      if (block->Used && block->Segment >= start && block->Segment < next) {
        next = block->Segment;
        occupied = block;
      }
    }
    if (next == start && occupied) {
      start = next + occupied->Paragraphs + 1u;
      continue;
    }
    U32 gap = next == 0x9fffu ? next - start : next - start - 1u;
    if (gap >= paragraphs) {
      if (strategy == 0) {
        selected = start;
        break;
      }
      if (strategy == 1 && gap < selected_gap) {
        selected = start;
        selected_gap = gap;
      }
      if (strategy == 2)
        selected = start + gap - paragraphs;
    }
    if (!occupied) break;
    start = next + occupied->Paragraphs + 1u;
  }
  if (!selected) return 0;
  current()->Blocks[slot] = (DOS_BLOCK){(U16)selected, paragraphs, TRUE,
                                        current()->CurrentPsp};
  DosUpdateMemoryControlBlocks(current());
  return (U16)selected;
}
static int load(const U8 *image, U32 size, const char *tail) {
  if (size < 1)
    return 0;
  const U8 *hdr = image;
  int mz = size >= 28 && hdr[0] == 'M' && hdr[1] == 'Z';
  /* A DOS MZ executable may have a large overlay after the load image.
   * The header's page count, rather than the host file size, bounds memory. */
  if (!mz && size > 0xff00u)
    return 0;
  U32 file_len = size, header = 0, image_len = size;
  U16 load_seg = PSP + 0x10;
  if (mz) {
    U32 pages = word(hdr + 4), last = word(hdr + 2);
    if (!pages || last > 512)
      return 0;
    file_len = pages * 512u - (last ? 512u - last : 0u);
    header = (U32)word(hdr + 8) * 16u;
    if (file_len > size || header < 28 || header > file_len ||
        word(hdr + 0x1a) != 0 || word(hdr + 0xc) < word(hdr + 0xa))
      return 0;
    image_len = file_len - header;
    if (image_len + (U32)word(hdr + 0xa) * 16u > 0x8f000u)
      return 0;
    U32 base_paras = 0x10u + (image_len + 15u) / 16u;
    /* EXEC grants up to maxalloc, bounded by conventional memory. With both
     * allocation fields zero, DOS grants the whole block and loads the image
     * at its upper end (LINK /HIGH). WIN100.BIN uses that layout to build its
     * own heap below the resident image. */
    BOOLEAN load_high = !word(hdr + 0x0a) && !word(hdr + 0x0c);
    U32 total = load_high ? 0x9000u : base_paras + word(hdr + 0x0c);
    if (total > 0x9000u)
      total = 0x9000u;
    if (total < base_paras + word(hdr + 0xa))
      return 0;
    current()->InitialParagraphs = (U16)total;
    if (load_high)
      load_seg = (U16)(PSP + total - (base_paras - 0x10u));
    seg[CS] = load_seg + word(hdr + 0x16);
    ip = word(hdr + 0x14);
    seg[SS] = load_seg + word(hdr + 0xe);
    r[SP] = word(hdr + 0x10);
    /* DOS assigns a usable top-of-block stack when an MZ image leaves SS:SP
     * at zero. Windows 3.1's WSWAP.EXE uses exactly that header convention. */
    if (seg[SS] == load_seg && r[SP] == 0) {
      seg[SS] = (U16)(PSP + current()->InitialParagraphs - 2u);
      r[SP] = 0xfffeu;
    }
    seg[DS] = seg[ES] = PSP;
  } else {
    current()->InitialParagraphs = 0x9000;
    seg[CS] = seg[DS] = seg[ES] = seg[SS] = PSP;
    ip = 0x100;
    r[SP] = 0xfffe;
    ww(PSP, 0xfffe, 0);
  }
  U32 target = addr(mz ? load_seg : PSP, mz ? 0 : 0x100);
  if (target + image_len > 0xa0000u)
    return 0;
  memcpy(mem + target, image + header, image_len);
  if (mz) {
    U16 count = word(hdr + 6), roff = word(hdr + 0x18);
    if ((U32)roff + (U32)count * 4 > header)
      return 0;
    for (U16 i = 0; i < count; i++) {
      const U8 *pair = image + roff + (U32)i * 4;
      U16 s = load_seg + word(pair + 2), o = word(pair);
      U32 physical = (U32)s * 16u + o;
      if (physical < target ||
          physical + 1 >= (U32)(PSP + current()->InitialParagraphs) * 16u)
        return 0;
      ww(s, o, rw(s, o) + load_seg);
    }
  }
  wb(PSP, 0, 0xcd);
  wb(PSP, 1, 0x20);
  ww(PSP, 2, PSP + current()->InitialParagraphs);
  ww(PSP, 0x16, PSP);
  wb(PSP, 0x50, 0xcd);
  wb(PSP, 0x51, 0x21);
  wb(PSP, 0x52, 0xcb);
  for (unsigned i = 0; i < DOS_MAX_HANDLES; i++)
    wb(PSP, (U16)(0x18 + i), i < 3 ? (U8)i : 0xff);
  ww(PSP, 0x32, 20);
  ww(PSP, 0x34, 0x18);
  ww(PSP, 0x36, PSP);
  ww(PSP, 0x2c, 0);
  wb(PSP, 0x80, 0);
  unsigned n = 0;
  while (tail && tail[n] && n < 126) {
    wb(PSP, (U16)(0x81 + n), (U8)tail[n]);
    n++;
  }
  wb(PSP, 0x80, (U8)n);
  wb(PSP, (U16)(0x81 + n), '\r');
  current()->DtaSegment = PSP;
  current()->DtaOffset = 0x80;
  return 1;
}

BOOLEAN DosIsImage(const char *filename, const UINT8 *image, SIZE_T size) {
  if (!image || size < 1)
    return FALSE;
  if (size >= 2 && image[0] == 'M' && image[1] == 'Z') {
    if (size >= 0x40) {
      U32 pe = (U32)image[0x3c] | ((U32)image[0x3d] << 8) |
               ((U32)image[0x3e] << 16) | ((U32)image[0x3f] << 24);
      if (pe <= size && size - pe >= 4 && image[pe] == 'P' &&
          image[pe + 1] == 'E' && image[pe + 2] == 0 && image[pe + 3] == 0)
        return FALSE;
      /* MZ/NE images (Windows 1.x/2.x) carry a real DOS-mode stub at
       * CS:IP.  DOS must execute that stub so it can enter Windows mode;
       * rejecting NE here makes WIN.COM report "Cannot find Windows startup
       * files" before the Windows kernel gets control.  Continue rejecting
       * PE and LE/LX images, which are not ordinary DOS MZ executables. */
      if (pe <= size && size - pe >= 2 && image[pe] == 'L' &&
          (image[pe + 1] == 'E' || image[pe + 1] == 'X'))
        return FALSE;
    }
    return TRUE;
  }
  if (dos_is_raw_boot_image(filename, image, size))
    return TRUE;
  SIZE_T n = 0;
  while (filename[n])
    n++;
  if (n < 4)
    return FALSE;
  const char *ext = filename + n - 4;
  return ext[0] == '.' && (ext[1] == 'C' || ext[1] == 'c') &&
         (ext[2] == 'O' || ext[2] == 'o') && (ext[3] == 'M' || ext[3] == 'm');
}

NTSTATUS DosCreateVm(UINT8 *image, SIZE_T size, const char *command,
                     PVOID *out) {
  *out = NULL;
  if (size > 0xffffffffu)
    return STATUS_INVALID_IMAGE_FORMAT;
  DOS_VM *vm = ExAllocatePoolWithTag(NonPagedPool, sizeof(*vm), 'msoD');
  if (!vm)
    return STATUS_NO_MEMORY;
  memset(vm, 0, sizeof(*vm));
  vm->Cr0 = DOS_CR0_ET;
  vm->Mpl = 3u;
  vm->SourceImage = image;
  BOOLEAN windows31 = dos_command_is_windows31(command) ||
      (KeGetCurrentThread()->Process && dos_command_is_windows31(
          KeGetCurrentThread()->Process->CurrentDirectory));
  vm->DosWindows31 = windows31;
  vm->CountryCode = 1; /* DOS default country: United States */
  vm->CurrentPsp = PSP;
  vm->ImageSize = (U32)size;
  vm->ImageHash = DosImageHash(image, (U32)size);
  /* Windows 1.x needs its SETVER 3.34 value; the Windows 3.1 DOS startup
   * path follows the DOS 3.30 compatibility version used by 16helloos.
   * Other DOS programs continue to see 5.00; AX=3306h reports true 5.00. */
  vm->DosVersion = dos_command_is_win100_bin(command) ? 0x2203u :
                   windows31 ? 0x1e03u : 0x0005u;
  vm->Dos4gImage = DosImageIsDos4g(image, (U32)size);
  vm->FpuControl = 0x037f; /* reset x87 control word */
  vm->VideoMode = 3; /* 80x25 color text mode */
  vm->VideoDisplayMode = 3;
  vm->PicMasterMask = 0xfcu; /* BIOS leaves PIT and keyboard IRQs enabled */
  vm->PicSlaveMask = 0xffu;
  vm->PicMasterVectorBase = 0x08u;
  vm->PicSlaveVectorBase = 0x70u;
  vm->PitControl = 0x36u; /* channel 0, low/high byte, square-wave mode */
  vm->PitReload = 0;
  vm->Pit1Control = 0x54u; /* channel 1, low byte, rate generator */
  vm->Pit1Reload = 18u; /* legacy DRAM refresh cadence */
  vm->VgaMiscOutput = 0x63u;
  vm->VgaDacMask = 0xffu;
  vm->SbDspVersionMajor = 2u;
  vm->SbDspVersionMinor = 1u;
  /* Reserve one 64 KiB aligned bounce window for the physical 8237 channel 1.
   * SB DMA cannot cross a 64 KiB boundary and must remain below 16 MiB. */
  vm->SbDmaAllocationPhysical = MmAllocatePagesBelow16M(32);
  if (vm->SbDmaAllocationPhysical != MM_INVALID_PHYS) {
    UINT64 aligned = (vm->SbDmaAllocationPhysical + 0xffffu) & ~0xffffULL;
    vm->SbDmaBuffer = (U8 *)MmPhysToVirt(aligned);
  }
  vm->Memory = ExAllocatePoolWithTag(NonPagedPool, MEM_SIZE, 'asoD');
  if (!vm->Memory) {
    if (vm->SbDmaAllocationPhysical != MM_INVALID_PHYS)
      MmFreePages(vm->SbDmaAllocationPhysical, 32);
    ExFreePool(vm);
    return STATUS_NO_MEMORY;
  }
  memset(vm->Memory, 0, MEM_SIZE);
  vm->Memory[0x41au] = vm->Memory[0x41cu] = 0x1eu;
  vm->Memory[0x480u] = 0x1eu;
  vm->Memory[0x482u] = 0x3eu;
  vm->Memory[0x449u] = 3;
  vm->Memory[0x44au] = 80;
  /* A zero-length DPMI state buffer makes the save/restore entry a RETF. */
  vm->Memory[0xf0000u + 0x0108u] = 0xcbu;
  /* XMS clients far-call this bridge; INT 2Fh dispatches the function and
   * RETF returns to the caller with its register ABI intact. */
  /* XMS specifies a hookable five-byte entry. WSWAP patches this prologue
   * to virtualize extended memory while the parent is swapped out. */
  static const U8 xms_entry[] = {0xeb, 0x03, 0x90, 0x90, 0x90, 0xcd, 0x2f, 0xcb};
  memcpy(vm->Memory + 0xf0600u, xms_entry, sizeof(xms_entry));
  for (unsigned vector = 0; vector < 256; vector++)
    vm->Memory[0xf0000u + 0x0200u + vector * 2u] = 0xcfu;
  for (unsigned vector = 0; vector < 32; vector++)
    vm->Memory[0xf0000u + 0x0400u + vector * 2u] = 0xcfu;
  /* Unclaimed hardware IRQs have chainable BIOS IRET entries. */
  for (unsigned vector = 0x0a; vector <= 0x0f; vector++) {
    U16 offset = 0x0200u + vector * 2u;
    vm->Memory[vector * 4u] = (U8)offset;
    vm->Memory[vector * 4u + 1u] = (U8)(offset >> 8);
    vm->Memory[vector * 4u + 3u] = 0xf0u;
  }
  /* BIOS user timer hook is an IRET even before a TSR installs a handler.
   * WSWAP saves and chains this vector without checking for a null pointer. */
  vm->Memory[0x1cu * 4u] = 0x38u;
  vm->Memory[0x1cu * 4u + 1u] = 0x02u;
  vm->Memory[0x1cu * 4u + 3u] = 0xf0u;
  /* Default IRQ0 advances the BIOS tick counter and chains INT 1Ch. Keep
   * this as guest code so saved vectors and guest hooks use normal IRET
   * frames, including when Windows chains the original timer handler. */
  static const U8 bios_timer[] = {
    0x50, 0x51, 0x52, 0x53,       /* push ax, cx, dx, bx */
    0x55, 0x56, 0x57, 0x06,       /* push bp, si, di, es */
    0x1e,                         /* push ds */
    0x31, 0xc0, 0x8e, 0xd8,       /* xor ax,ax; mov ds,ax */
    0xff, 0x06, 0x6c, 0x04,       /* inc word [046Ch] */
    0x75, 0x04,                   /* jnz tick_done */
    0xff, 0x06, 0x6e, 0x04,       /* inc word [046Eh] */
    0xcd, 0x1c,                   /* tick_done: int 1Ch */
    0xfa, 0xb0, 0x20, 0xe6, 0x20, /* cli; mov al,20h; out 20h,al */
    0x1f, 0x07, 0x5f, 0x5e,       /* pop ds, es, di, si */
    0x5d, 0x5b, 0x5a, 0x59,       /* pop bp, bx, dx, cx */
    0x58, 0xcf                    /* pop ax; iret */
  };
  memcpy(vm->Memory + 0xf1800u, bios_timer, sizeof(bios_timer));
  vm->Memory[0x08u * 4u + 1u] = 0x18u;
  vm->Memory[0x08u * 4u + 3u] = 0xf0u;
  /* Each BIOS/DOS entry needs its own stable address: extenders save IVT
   * pointers and call them later with DPMI 0301/0302. */
  static const U8 builtin_vectors[] = {
    0x09, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x1a, 0x20, 0x21, 0x28, 0x29, 0x2f, 0x31, 0x33
  };
  for (unsigned i = 0; i < sizeof(builtin_vectors); i++) {
    unsigned vector = builtin_vectors[i];
    U16 offset = DOS_BUILTIN_OFFSET(vector);
    vm->Memory[vector * 4u] = (U8)offset;
    vm->Memory[vector * 4u + 1u] = (U8)(offset >> 8);
    vm->Memory[vector * 4u + 2u] = (U8)DOS_BUILTIN_SEGMENT;
    vm->Memory[vector * 4u + 3u] = (U8)(DOS_BUILTIN_SEGMENT >> 8);
    vm->Memory[((U32)DOS_BUILTIN_SEGMENT << 4) + DOS_BUILTIN_OFFSET(vector)] = 0xcfu;
  }
  /* Native command line begins with the image name, possibly quoted. */
  const char *p = command;
  while (*p == ' ' || *p == '\t')
    p++;
  if (*p == '"') {
    p++;
    while (*p && *p != '"')
      p++;
    if (*p)
      p++;
  } else
    while (*p && *p != ' ' && *p != '\t')
      p++;
  PVOID previous = KeGetCurrentThread()->DosContext;
  KeGetCurrentThread()->DosContext = vm;
  /* Install and initialize the resident DOS mouse interface before the
   * program starts. Windows 1.x checks the INT 33h vector while loading. */
  DosMouseInitialize(vm);
  int raw_boot = dos_is_raw_boot_image(command, image, size);
  int ok;
  if (raw_boot) {
    /* Each native BIOS callback precedes its IRET as in DOSBox. */
    const U8 bios_callbacks[] = {0x10u, 0x13u, 0x16u};
    for (U32 i = 0; i < sizeof(bios_callbacks); i++) {
      U32 stub = ((U32)DOS_BUILTIN_SEGMENT << 4) + DOS_BUILTIN_OFFSET(bios_callbacks[i]);
      vm->Memory[stub] = 0x90u;
      vm->Memory[stub + 1u] = 0xcfu;
    }
    /* DOSBox boots small images as floppy A: and larger images as hard disk
     * C:.  Use the BPB geometry where available so DOS 3.x floppy images
     * (including the Windows 2.x setup disk) see the same BIOS device. */
    vm->BootDisk = image;
    DosVideoInitializeFonts(vm);
    DosVideoSetMode(vm, 3u);
    vm->BootDiskSize = (U32)size;
    vm->BootDiskSectors = (U32)(size / 512u);
    BOOLEAN floppy_image = vm->BootDiskSectors <= 2880u;
    vm->DosWindows2 = floppy_image &&
        dos_image_has_root_file(image, size, "WIN200  ", "BIN");
    vm->BootDrive = floppy_image ? 0x00u : 0x80u;
    if (!floppy_image) {
      extern const U8 DosIdeBiosIoStart[], DosIdeBiosIoEnd[];
      extern const U8 DosVgaBiosIoStart[], DosVgaBiosIoEnd[];
      extern const U8 DosPs2BiosIrqStart[], DosPs2BiosIrqEnd[];
      extern const U8 DosPs2BiosEnableStart[], DosPs2BiosEnableEnd[];
      U32 rom = (U32)DOS_BUILTIN_SEGMENT << 4;
      DosIdeReset(vm);
      memcpy(vm->Memory + rom + DOS_IDE_BIOS_IO_OFFSET,
             DosIdeBiosIoStart, DosIdeBiosIoEnd - DosIdeBiosIoStart);
      memcpy(vm->Memory + rom + DOS_VGA_BIOS_IO_OFFSET,
             DosVgaBiosIoStart, DosVgaBiosIoEnd - DosVgaBiosIoStart);
      memcpy(vm->Memory + rom + DOS_PS2_BIOS_IRQ_OFFSET,
             DosPs2BiosIrqStart, DosPs2BiosIrqEnd - DosPs2BiosIrqStart);
      memcpy(vm->Memory + rom + DOS_PS2_BIOS_ENABLE_OFFSET,
             DosPs2BiosEnableStart, DosPs2BiosEnableEnd - DosPs2BiosEnableStart);
      ww(0, 0x74u * 4u, DOS_PS2_BIOS_IRQ_OFFSET);
      ww(0, 0x74u * 4u + 2u, DOS_BUILTIN_SEGMENT);
      vm->Memory[rom + DOS_BUILTIN_OFFSET(0x15)] = 0x90u;
      vm->Memory[rom + DOS_BUILTIN_OFFSET(0x15) + 1u] = 0xcfu;
    }
    if (floppy_image) {
      U16 bpb_sectors = (U16)(image[24] | ((U16)image[25] << 8));
      U16 bpb_heads = (U16)(image[26] | ((U16)image[27] << 8));
      vm->BootDiskSectorsPerTrack =
          bpb_sectors && bpb_sectors <= 63u ? bpb_sectors : 18u;
      vm->BootDiskHeads = bpb_heads && bpb_heads <= 2u ? bpb_heads : 2u;
    } else {
      vm->BootDiskSectorsPerTrack = 63u;
      vm->BootDiskHeads = 16u;
    }
    U32 cylinders = (vm->BootDiskSectors +
        vm->BootDiskHeads * vm->BootDiskSectorsPerTrack - 1u) /
        (vm->BootDiskHeads * vm->BootDiskSectorsPerTrack);
    if (!cylinders) cylinders = 1u;
    if (cylinders > 1024u) cylinders = 1024u;
    vm->BootDiskCylinders = (U16)cylinders;
    /* A floppy DOS 3.3 boot disk reports 3.30 to its boot-time utilities;
     * the Windows 95 hard disk image contains DOS 7.10. */
    vm->DosVersion = floppy_image ? 0x1e03u : 0x0a07u;
    const char *disk_path = command;
    while (*disk_path == ' ' || *disk_path == '\t') disk_path++;
    BOOLEAN quoted_path = *disk_path == '"';
    if (quoted_path) disk_path++;
    U32 path_length = 0;
    while (disk_path[path_length] && path_length < sizeof(vm->BootDiskPath) - 1u &&
           (quoted_path ? disk_path[path_length] != '"' :
                          disk_path[path_length] != ' ' && disk_path[path_length] != '\t'))
      path_length++;
    char raw_path[260];
    if (path_length && path_length < sizeof(raw_path)) {
      memcpy(raw_path, disk_path, path_length);
      raw_path[path_length] = 0;
      PKPROCESS process = KeGetCurrentThread()->Process;
      const char *cwd = process ? process->CurrentDirectory : "C:\\";
      if (!IoResolveDosPathKernel(raw_path, cwd, vm->BootDiskPath))
        vm->BootDiskPath[0] = 0;
    }
    memcpy(vm->Memory + 0x7c00u, image, 512u);
    vm->Segments[CS] = vm->Segments[DS] = vm->Segments[ES] =
        vm->Segments[SS] = 0;
    vm->Ip = 0x7c00u;
    /* DOSBox 0.74's BOOT path enters the image at 0000:7c00 with a safe
     * stack at 7000:0100 and CX=1. Keep the real and 32-bit register views
     * initialized consistently before the first guest instruction. */
    vm->Segments[SS] = 0x7000u;
    vm->Registers[SP] = 0x0100u;
    vm->Registers[DX] = vm->BootDrive;
    vm->Registers[BX] = 0x7c00u;
    vm->Registers[CX] = 1u;
    vm->Registers32[SP] = 0x00000100u;
    vm->Registers32[DX] = vm->BootDrive;
    vm->Registers32[BX] = 0x00007c00u;
    vm->Registers32[CX] = 1u;
    /* Match DOSBox 0.74 BIOS_SetupDisks: its BDA hard-disk count starts at
     * two even when only one image is attached. Windows 95 IOS consults the
     * BDA separately from INT 13h/AH=08 while enumerating storage devices. */
    vm->Memory[0x475u] = floppy_image ? 0u : 2u;
    vm->Memory[0x410u] |= 0x01u; /* BIOS equipment word: one floppy */
    if (!floppy_image) vm->Memory[0x410u] |= 0x04u; /* PS/2 pointing device */
    ok = TRUE;
    KeLog("[dos] DOSBox-compatible raw boot: %u sectors, CHS %u/%u/%u, DL=%02x SS:SP=%04x:%04x CX=%04x\n",
          vm->BootDiskSectors, vm->BootDiskCylinders,
          vm->BootDiskHeads, vm->BootDiskSectorsPerTrack, vm->BootDrive,
          vm->Segments[SS], vm->Registers[SP], vm->Registers[CX]);
  } else {
    ok = load(image, (U32)size, p);
  }
  if (ok && !raw_boot) {
    for (unsigned vector = 0x22u; vector <= 0x24u; vector++) {
      U16 field = (U16)(0x0au + (vector - 0x22u) * 4u);
      ww(PSP, field, rw(0, (U16)(vector * 4u)));
      ww(PSP, (U16)(field + 2u), rw(0, (U16)(vector * 4u + 2u)));
    }
    /* Windows 3.1 standard mode locates DOSX.EXE through PATH. The launchers
     * live in C:\\DOS; retain the root and Windows 3 system directory for
     * ordinary DOS programs and DOSX.EXE. */
    static const U8 prefix[] =
      "PATH=C:\\DOS;C:\\;C:\\WINDOWS3\\SYSTEM\0"
      "TEMP=C:\\WINDOWS3\0"
      "TMP=C:\\WINDOWS3\0\0\1";
    U32 base = (U32)DOS_ENV_SEGMENT << 4;
    memcpy(vm->Memory + base, prefix, sizeof(prefix));
    unsigned i = 0;
    const char *name = command;
    if (*name == '"') name++;
    while (name[i] && name[i] != '"' && name[i] != ' ' &&
           name[i] != '\t' && i < 259) {
      vm->Memory[base + sizeof(prefix) + i] = (U8)name[i];
      i++;
    }
    vm->Memory[base + sizeof(prefix) + i] = 0;
    ww(PSP, 0x2c, DOS_ENV_SEGMENT);
    const char *cwd = KeGetCurrentThread()->Process
                          ? KeGetCurrentThread()->Process->CurrentDirectory
                          : "C:\\";
    DosInitializeSystemData(vm, cwd);
  } else if (ok && raw_boot) {
    /* VMM Exec_Int services INT 21h through the built-in handler even for a
     * raw-booted guest DOS. The guest owns the real DOS structures, but the
     * built-in AH=52h path must still return a complete List of Lists. */
    const char *cwd = KeGetCurrentThread()->Process
                          ? KeGetCurrentThread()->Process->CurrentDirectory
                          : "C:\\";
    DosInitializeSystemData(vm, cwd);
  }
  KeGetCurrentThread()->DosContext = previous;
  if (!ok) {
    ExFreePool(vm->Memory);
    if (vm->SbDmaAllocationPhysical != MM_INVALID_PHYS)
      MmFreePages(vm->SbDmaAllocationPhysical, 32);
    ExFreePool(vm);
    return STATUS_INVALID_IMAGE_FORMAT;
  }
  vm->Running = 1;
  vm->Flags = 0x202;
  *out = vm;
  return STATUS_SUCCESS;
}

void DosDestroyVm(PVOID context) {
  DOS_VM *vm = (DOS_VM *)context;
  if (!vm)
    return;
  for (unsigned i = 5; i < DOS_MAX_HANDLES; i++)
    dos_file_release(vm->Files[i]);
  DosJitDestroy(vm);
  DosVideoStop(vm);
  DosXClose(vm);
  if (vm->BootDiskDirty && vm->BootDiskPath[0] && vm->SourceImage) {
    NTSTATUS status = FatStoreFile(vm->BootDiskPath, vm->SourceImage,
                                   vm->BootDiskSize, FALSE);
    if (!NT_SUCCESS(status))
      KeLog("[dos] boot image writeback failed: %08x\n", status);
  }
  if (vm->SourceImage) ExFreePool(vm->SourceImage);
  if (!vm->XSession) ConRedraw();
  DosCpuReleasePageBacking(vm);
  if (vm->SbDmaAllocationPhysical != MM_INVALID_PHYS)
    MmFreePages(vm->SbDmaAllocationPhysical, 32);
  ExFreePool(vm->Memory);
  ExFreePool(vm);
}

U8 run_vm(DOS_VM *vm) {
  if (!vm) return 0;
  DosXOpen(vm);
  if (!vm->XSession && !vm->KeyboardMirrorActive) {
    KbdInputMirrorAcquire();
    vm->KeyboardMirrorActive = TRUE;
  }
  /* Keep the DOS context in a local pointer throughout the hot instruction
   * loop instead of looking it up again for every guest instruction. */
  while (vm->Running) {
    if (vm->PanicScreen) {
      /* Keep the Windows 95 protection-error text frame on screen instead of
       * returning to COMMAND.COM, which immediately clears mode 3 memory. */
      vm->VideoDirty = TRUE;
      DosVideoPresent(vm);
      KeYield();
      continue;
    }
    /* Execute a short batch inside Cpu.c. This removes the cross-module
     * run-loop call from every guest instruction without changing instruction
     * boundaries, virtual IRQ polling, or the kernel timer's preemption. */
    if (!DosCpuRunBatch(vm, DOS_CPU_BATCH_SIZE)) break;
    /* DOS applications hosted by Xorg often poll video/input without blocking.
     * Yield periodically so the X server and its clients get prompt CPU time. */
    if (!vm->PageFaultDepth && vm->XSession && !(vm->Steps & 0xffffu))
      KeYield();
    /* The timer IRQ enforces the normal kernel-thread quantum.  A periodic
     * cooperative yield is only a long-run safety valve for unusual systems
     * where the timer is masked. The batch size divides this interval. */
    if (!vm->PageFaultDepth && !(vm->Steps & 0xfffffu)) {
      KeYield();
    }
  }
  return (U8)vm->ExitCode;
}

void DosRun(PVOID context) {
  DOS_VM *vm = (DOS_VM *)context;
  KeGetCurrentThread()->ExitStatus = (NTSTATUS)run_vm(vm);
  DosDestroyVm(vm);
  KeGetCurrentThread()->DosContext = NULL;
}

