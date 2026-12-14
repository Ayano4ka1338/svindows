#include "Internal.h"

static U8 parity(U8 v);
static U16 decimal_adjust(U8 opcode, U16 value, U16 *flags_ptr);
static U8 dos_trace_vmm_ud;
static U8 dos_trace_vmm_exit;

/* Small rolling trace used to recover the instructions leading into VMM's
 * fatal-error stub.  The normal final trace stops after a fixed number of
 * instructions, which is usually exhausted long before the error path. */
typedef struct {
  U32 Cs, Ip, Op, Eflags;
  U32 Ax, Bx, Cx, Dx, Si, Di, Bp, Sp;
} W95_RING_ENTRY;
#define W95_RING_SIZE 4096u
#define W95_PRE_RING_SIZE 256u
static W95_RING_ENTRY w95_ring[W95_RING_SIZE];
static U32 w95_ring_count;
/* The fatal shutdown path can run for tens of thousands of instructions
 * before it reaches c0004444. Keep a small always-armed history from the
 * first page fault so the caller of c0223b62 and its immediate context are
 * still available when the large final ring has wrapped. */
static W95_RING_ENTRY w95_pre_ring[W95_PRE_RING_SIZE];
static U32 w95_pre_ring_count;
static U8 w95_ring_armed;
static U8 w95_shutdown_entry_logged[3];
/* Keep the last physical frame behind the VMM code PTE so page-fault logs can
 * distinguish an evicted page from a stale function pointer. */
static U32 w95_vmm_code_page_entry;
static U32 w95_vmm_code_page_frame;
static U32 w95_vmm_code_page_pte;
static U8 w95_vmm_code_page_snapshot[0x1000];
static U8 w95_vmm_code_page_snapshot_valid;
/* Preserve the VMM page that faults during Win95's late memory startup.  The
 * guest drops this pageable page before its paging file is usable, just as it
 * does for the VMM32 code page above. */
static U32 w95_vmm_startup_page_entry;
static U32 w95_vmm_startup_page_frame;
static U32 w95_vmm_startup_page_pte;
static U8 w95_vmm_startup_page_snapshot[0x1000];
static U8 w95_vmm_startup_page_snapshot_valid;
/* Preserve pageable VMM/VxD frames that Win95 evicts before its swap file is
 * usable. DOSBox-X's recursive PageFaultCore then lets the guest retry using
 * this backing when it services a fault for the evicted page. */
typedef struct {
  DOS_VM *Vm;
  U32 Entry, Pte, Age;
  U8 *Data;
} W95_PAGE_BACKING;
#define W95_PAGE_BACKING_COUNT 2048u
static W95_PAGE_BACKING w95_page_backing[W95_PAGE_BACKING_COUNT];
static U32 w95_page_backing_age;
static void dos_page_backing_save(DOS_VM *vm, U32 entry, U32 old_pte) {
  if (!vm || !vm->BootDisk || !(old_pte & 1u)) return;
  W95_PAGE_BACKING *slot = NULL, *free_slot = NULL, *oldest = NULL;
  for (U32 i = 0; i < W95_PAGE_BACKING_COUNT; ++i) {
    W95_PAGE_BACKING *backing = &w95_page_backing[i];
    if (backing->Vm == vm && backing->Entry == entry) {
      slot = backing;
      break;
    }
    if (!backing->Data && !free_slot) free_slot = backing;
    if (!oldest || backing->Age < oldest->Age) oldest = backing;
  }
  if (!slot) slot = free_slot ? free_slot : oldest;
  if (!slot) return;
  if (!slot->Data)
    slot->Data = ExAllocatePoolWithTag(NonPagedPool, 0x1000u, 'p95D');
  U32 frame = old_pte & 0xfffff000u;
  if (!slot->Data || frame > MEM_SIZE - 0x1000u) return;
  memcpy(slot->Data, vm->Memory + frame, 0x1000u);
  slot->Vm = vm;
  slot->Entry = entry;
  slot->Pte = old_pte;
  slot->Age = ++w95_page_backing_age;
}

static int dos_is_active_page_table(DOS_VM *vm, U32 physical) {
  if (!vm || !vm->Cr3 || vm->Cr3 > MEM_SIZE - 0x1000u) return 0;
  U32 directory = vm->Cr3 & 0xfffff000u;
  if (physical >= directory && physical < directory + 0x1000u) return 1;
  for (U32 i = 0; i < 1024u; ++i) {
    U32 pde;
    memcpy(&pde, vm->Memory + directory + i * 4u, sizeof(pde));
    if (!(pde & 1u) || ((vm->Cr4 & 0x10u) && (pde & 0x80u))) continue;
    U32 table = pde & 0xfffff000u;
    if (physical >= table && physical < table + 0x1000u) return 1;
  }
  return 0;
}

void DosCpuReleasePageBacking(DOS_VM *vm) {
  if (!vm) return;
  for (U32 i = 0; i < W95_PAGE_BACKING_COUNT; ++i) {
    W95_PAGE_BACKING *backing = &w95_page_backing[i];
    if (backing->Vm != vm) continue;
    if (backing->Data) ExFreePool(backing->Data);
    memset(backing, 0, sizeof(*backing));
  }
}
static U8 dos_watch_getddb_return;
static U8 dos_trace_page_fault;
static U32 dos_page_fault_trace_steps;
static U32 dos_page_fault_trace_count;
static int condition(unsigned cc);
static int condition_flags(U32 tested_flags, unsigned cc);
static U32 pm_register(DOS_VM *vm, unsigned index, unsigned width);
static void pm_set_register(DOS_VM *vm, unsigned index, unsigned width, U32 value);
static U16 dpmi_make_descriptor(U32 base, U32 limit, U8 access, U8 desc_flags);
static U16 dpmi_copy_descriptor(U16 function);
static void x87_apply_control(DOS_VM *vm);
static void x87_initialize(DOS_VM *vm);
static void x87_capture_status(DOS_VM *vm);
static void x87_state16_to_host108(const U8 *guest, U8 *host);
static void x87_state108_to_guest94(const U8 *host, U8 *guest);
static void x87_integer_arithmetic(U8 opcode, U8 operation, U32 raw,
                                  unsigned width);
static int dpmi_simulate_real_interrupt(U8 vector, U32 structure,
                                        int force_builtin_dos);
void step_vm(DOS_VM *vm);
static int dos_has_guest_interrupt_handler(U8 vector) {
  U16 offset = rw(0, (U16)(vector * 4u));
  U16 segment = rw(0, (U16)(vector * 4u + 2u));
  return (offset || segment) && !(offset == 0xffffu && segment == 0xffffu) &&
         !(offset == DOS_BUILTIN_OFFSET(vector) &&
           segment == DOS_BUILTIN_SEGMENT);
}
static __attribute__((always_inline)) inline int protected_linear(
                            DOS_VM *vm, unsigned index, U32 offset, U32 size,
                            int write, int execute, U32 *linear);
static int pm_write(DOS_VM *vm, unsigned s, U32 offset, unsigned width, U32 value);
static U32 pm_read(DOS_VM *vm, unsigned s, U32 offset, unsigned width);
static U32 pm_stack_pointer(DOS_VM *vm);
static void pm_set_stack_pointer(DOS_VM *vm, U32 value);
static int pm_push(DOS_VM *vm, U32 value, unsigned width);
static int queue_protected_fault(DOS_VM *vm, U8 vector, U16 error);
static inline U32 dos_guest_load(const U8 *address, unsigned size);
static inline void dos_guest_store(U8 *address, unsigned size, U32 value);
static int dos_page_translate_range(DOS_VM *vm, U32 linear, U32 size,
                                    int write_access, int execute_access,
                                    U32 *physical);

/* CPU-internal descriptor and TSS accesses use supervisor paging. */
static int dos_system_translate(DOS_VM *vm, U32 linear, U32 size, U32 *physical) {
  U8 mpl = vm->Mpl;
  vm->Mpl = 0;
  int mapped = dos_page_translate_range(vm, linear, size, 0, 0, physical);
  vm->Mpl = mpl;
  return mapped;
}

static int dos_debug_translate(DOS_VM *vm, U32 linear, U32 size, U32 *physical);

static U8 fetch8(void) {
  U8 v = rb(seg[CS], ip);
  ip++;
  return v;
}
static U16 fetch16(void) {
  U16 v = fetch8();
  return v | ((U16)fetch8() << 8);
}
static U32 fetch32(void) {
  U32 v = fetch16();
  return v | ((U32)fetch16() << 16);
}
static U32 read32(U16 s, U32 o) {
  return (U32)rw(s, o) | ((U32)rw(s, o + 2u) << 16);
}
static void write32(U16 s, U32 o, U32 v) {
  ww(s, o, (U16)v);
  ww(s, o + 2u, (U16)(v >> 16));
}
static int read_descriptor_impl(U16 selector, DOS_DESCRIPTOR *out, int require_present) {
  U32 index = selector & 0xfff8u;
  if (selector & 4u) {
    U32 slot = index >> 3;
    if (slot < 128 && current()->DpmiDescriptorUsed[slot]) {
      *out = current()->DpmiDescriptors[slot];
      return !require_present || out->Valid;
    }
    if (!current()->Ldtr || !current()->LdtCache.Valid)
      return 0;
    if (index > current()->LdtCache.Limit ||
        current()->LdtCache.Limit - index < 7)
      return 0;
    if (current()->LdtCache.Base > 0xffffffffu - index)
      return 0;
    U32 at = current()->LdtCache.Base + index, physical;
    if (!dos_system_translate(current(), at, 8, &physical) ||
        physical > MEM_SIZE - 8)
      return 0;
    const U8 *p = current()->Memory + physical;
    U32 limit = (U32)p[0] | ((U32)p[1] << 8) | ((U32)p[6] & 0x0fu) << 16;
    out->Base = (U32)p[2] | ((U32)p[3] << 8) | ((U32)p[4] << 16) |
                ((U32)p[7] << 24);
    out->Flags = p[6] >> 4;
    out->Access = p[5];
    if (out->Flags & 8u)
      limit = (limit << 12) | 0xfffu;
    out->Limit = limit;
    out->Valid = !!(out->Access & 0x80u);
    return !require_present || out->Valid;
  }
  DOS_TABLE_REGISTER *table = &current()->Gdtr;
  /* DOS/4GW 1.x retains the conventional real-mode BIOS data selector when
   * restoring protected-mode segment registers.  Expose selector 0040h as
   * the 64 KiB view of the BIOS data area used by that compatibility path. */
  if (index == 0x40u && (!table || table->Limit < 0x47u)) {
    *out = (DOS_DESCRIPTOR){0x400u, 0xffffu, 0xf2u, 0u, TRUE};
    return 1;
  }
  if (!table || index > table->Limit || table->Limit - index < 7)
    return 0;
  if (table->Base > 0xffffffffu - index)
    return 0;
  U32 at = table->Base + index, physical;
  if (!dos_system_translate(current(), at, 8, &physical) ||
      physical > MEM_SIZE - 8)
    return 0;
  const U8 *p = current()->Memory + physical;
  if (current()->BootDisk && selector == 8u)
    KeLog("[dos-w95-gdt-selector8] base=%08x linear=%08x physical=%08x bytes=%02x %02x %02x %02x %02x %02x %02x %02x cr3=%08x\n",
          table->Base, at, physical, p[0], p[1], p[2], p[3], p[4], p[5],
          p[6], p[7], current()->Cr3);
  U32 limit = (U32)p[0] | ((U32)p[1] << 8) | ((U32)p[6] & 0x0fu) << 16;
  out->Base = (U32)p[2] | ((U32)p[3] << 8) | ((U32)p[4] << 16) |
              ((U32)p[7] << 24);
  out->Flags = p[6] >> 4;
  out->Access = p[5];
  if (out->Flags & 8u)
    limit = (limit << 12) | 0xfffu;
  out->Limit = limit;
  out->Valid = !!(out->Access & 0x80u);
  return !require_present || out->Valid;
}
static int read_descriptor(U16 selector, DOS_DESCRIPTOR *out) {
  return read_descriptor_impl(selector, out, 1);
}
static int read_descriptor_raw(U16 selector, DOS_DESCRIPTOR *out) {
  return read_descriptor_impl(selector, out, 0);
}

static int verify_selector(U16 selector, int write) {
  DOS_DESCRIPTOR d;
  if (!(selector & 0xfffcu) || !read_descriptor_raw(selector, &d) || !(d.Access & 0x10u)) return 0;
  int code = !!(d.Access & 8u);
  if (write ? (code || !(d.Access & 2u)) : (code && !(d.Access & 2u))) return 0;
  U8 cpl = current()->ProtectedMode ? current()->Cpl : 0;
  U8 dpl = (d.Access >> 5) & 3u;
  if (!(code && (d.Access & 4u)) && (dpl < cpl || dpl < (selector & 3u))) return 0;
  return 1;
}

static void dpmi_result(U16 error) {
  DOS_VM *vm = current();
  if (error)
    KeLog("[dos] INT 31h AX=%04x failed error=%04x BX=%08x CX=%08x DX=%08x SI=%08x DI=%08x\n",
          (U16)r32[AX], error, r32[BX], r32[CX], r32[DX], r32[SI], r32[DI]);
  vm->Eflags = (vm->Eflags & ~CF) | (error ? CF : 0);
  vm->Flags = (U16)vm->Eflags;
  if (error)
    pm_set_register(vm, AX, 16, error);
}
static int dpmi_descriptor(U16 selector, DOS_DESCRIPTOR **out, U32 *slot_out) {
  U32 slot = (selector & 0xfff8u) >> 3;
  if (!(selector & 4u) || slot >= 128 ||
      !current()->DpmiDescriptorUsed[slot])
    return 0;
  *out = &current()->DpmiDescriptors[slot];
  if (slot_out) *slot_out = slot;
  return 1;
}
static void dpmi_interrupt(void) {
  DOS_VM *vm = current();
  U16 function = (U16)r32[AX], error = 0;
  U32 value;
  if (function == 0x0000) {
    U16 count = (U16)r32[CX];
    U32 first;
    if (!count || count > 128) { dpmi_result(0x8021); return; }
    for (first = 0; first + count <= 128; first++) {
      U32 i;
      for (i = 0; i < count && !vm->DpmiDescriptorUsed[first + i]; i++);
      if (i == count) break;
      first += i;
    }
    if (first + count > 128) { dpmi_result(0x8011); return; }
    for (U32 i = 0; i < count; i++) {
      vm->DpmiDescriptorUsed[first + i] = TRUE;
      vm->DpmiDescriptors[first + i] =
          (DOS_DESCRIPTOR){0, 0, 0xf2u, 0, TRUE};
    }
    pm_set_register(vm, AX, 16, (U16)((first << 3) | 7u));
  } else if (function == 0x0001) {
    U16 selector = (U16)r32[BX];
    DOS_DESCRIPTOR *d;
    U32 slot;
    if (!dpmi_descriptor(selector, &d, &slot)) error = 0x8022;
    else if (vm->DpmiDosDescriptor[slot]) error = 0x8022;
    else { vm->DpmiDescriptorUsed[slot] = FALSE; memset(d, 0, sizeof(*d)); }
  } else if (function == 0x0003) {
    pm_set_register(vm, AX, 16, 8);
  } else if (function >= 0x0006 && function <= 0x0009) {
    DOS_DESCRIPTOR *d = NULL;
    if (!dpmi_descriptor((U16)r32[BX], &d, NULL)) error = 0x8022;
    else if (function == 0x0006) {
      pm_set_register(vm, DX, 16, (U16)d->Base);
      pm_set_register(vm, CX, 16, (U16)(d->Base >> 16));
    } else if (function == 0x0007) {
      value = ((U32)(U16)r32[CX] << 16) | (U16)r32[DX];
      d->Base = value;
    } else if (function == 0x0008) {
      value = ((U32)(U16)r32[CX] << 16) | (U16)r32[DX];
      if (value <= 0xfffffu) { d->Limit = value; d->Flags &= ~8u; }
      else { d->Limit = value | 0xfffu; d->Flags |= 8u; }
    } else {
      value = (U16)r32[CX];
      d->Access = (U8)value;
      d->Flags = (U8)((d->Flags & 0xf0u) | ((value >> 12) & 0x0fu));
      d->Valid = !!(d->Access & 0x80u);
    }
    /* DPMI 1.0 reloads cached descriptors after base/limit/rights updates.
     * CX[15:12] contains G/D/B/AVL; CX[11:8] is reserved. */
    if (!error && d)
      for (U32 i = 0; i < 6; i++)
        if ((seg[i] & 0xfffcu) == ((U16)r32[BX] & 0xfffcu))
          vm->SegmentCache[i] = *d;
  } else if (function == 0x000a) {
    DOS_DESCRIPTOR *source;
    U32 slot;
    if (!dpmi_descriptor((U16)r32[BX], &source, NULL)) error = 0x8022;
    else {
      for (slot = 0; slot < 128 && vm->DpmiDescriptorUsed[slot]; slot++);
      if (slot == 128) error = 0x8011;
      else { vm->DpmiDescriptorUsed[slot] = TRUE; vm->DpmiDescriptors[slot] = *source;
        /* INT 31h/000Ah returns a writable data alias, including when
         * the source is executable (DOS/4G patches relocated code). */
        vm->DpmiDescriptors[slot].Access = (source->Access & 0xf0u) | 2u;
        pm_set_register(vm, AX, 16, (U16)((slot << 3) | 7u)); }
    }
  } else if (function == 0x000b || function == 0x000c) {
    error = dpmi_copy_descriptor(function);
  } else if (function == 0x0200 || function == 0x0201) {
    U8 vector = (U8)r32[BX];
    if (function == 0x0200) {
      pm_set_register(vm, CX, 16, rw(0, (U16)(vector * 4u + 2u)));
      pm_set_register(vm, DX, 16, rw(0, (U16)(vector * 4u)));
    } else {
      ww(0, (U16)(vector * 4u), (U16)r32[DX]);
      ww(0, (U16)(vector * 4u + 2u), (U16)r32[CX]);
    }
  } else if (function == 0x0204 || function == 0x0205) {
    U8 vector = (U8)r32[BX];
    if (function == 0x0204) {
      U16 selector = vm->DpmiPmVectorSelector[vector];
      pm_set_register(vm, CX, 16, selector ? selector : vm->DpmiHostSelector);
      pm_set_register(vm, DX, vm->DpmiClient32 ? 32 : 16,
                      selector ? vm->DpmiPmVectorOffset[vector]
                               : 0x0200u + (U32)vector * 2u);
    } else {
      U16 selector = (U16)r32[CX];
      DOS_DESCRIPTOR descriptor;
      /* DPMI permits clearing a protected-mode vector by setting CX:EDX
       * to zero. Extenders use this when restoring the host's vector. */
      if (!selector && !r32[DX]) {
        vm->DpmiPmVectorSelector[vector] = 0;
        vm->DpmiPmVectorOffset[vector] = 0;
      } else if (!read_descriptor(selector, &descriptor) ||
                 !(descriptor.Access & 8u)) error = 0x8022;
      else {
        vm->DpmiPmVectorSelector[vector] = selector;
        vm->DpmiPmVectorOffset[vector] = vm->DpmiClient32 ? r32[DX] : (U16)r32[DX];
      }
    }
  } else if (function == 0x0202 || function == 0x0203) {
    U8 vector = (U8)r32[BX];
    if (vector >= 32) error = 0x8021;
    else if (function == 0x0202) {
      U16 selector = vm->DpmiPmExceptionSelector[vector];
      pm_set_register(vm, CX, 16, selector ? selector : vm->DpmiHostSelector);
      pm_set_register(vm, DX, vm->DpmiClient32 ? 32 : 16,
                      selector ? vm->DpmiPmExceptionOffset[vector]
                               : 0x0400u + (U32)vector * 2u);
    } else {
      U16 selector = (U16)r32[CX];
      DOS_DESCRIPTOR descriptor;
      if (!read_descriptor(selector, &descriptor) ||
          !(descriptor.Access & 8u)) error = 0x8022;
      else {
        vm->DpmiPmExceptionSelector[vector] = selector;
        vm->DpmiPmExceptionOffset[vector] = vm->DpmiClient32 ? r32[DX] : (U16)r32[DX];
      }
    }
  } else if (function == 0x0400) {
    pm_set_register(vm, AX, 16, 0x0100); pm_set_register(vm, BX, 16, 0x0003);
    pm_set_register(vm, CX, 8, 3);
    pm_set_register(vm, DX, 16, 0x0870);
  } else if (function == 0x0500) {
    U32 structure = vm->DpmiClient32 ? r32[DI] : (U16)r32[DI];
    U32 available = MEM_SIZE - 0x00100000u;
    if (vm->XmsUsed >= available) available = 0;
    else available -= vm->XmsUsed;
    for (U32 i = 0; i < DOS_DPMI_MAX_BLOCKS; i++) if (vm->DpmiBlocks[i].Used) {
      if (vm->DpmiBlocks[i].Size >= available) available = 0;
      else available -= vm->DpmiBlocks[i].Size;
    }
    U32 pages = available / 4096u;
    U32 fields[9] = {available, pages, pages, MEM_SIZE / 4096u,
                     MEM_SIZE / 4096u, pages, MEM_SIZE / 4096u,
                     pages, 0xffffffffu};
    U32 linear;
    if (!protected_linear(vm, ES, structure, 48, 1, 0, &linear)) error = 0x8022;
    else {
      for (U32 i = 0; i < 9; i++)
        if (!pm_write(vm, ES, structure + i * 4, 32, fields[i])) { error = 0x8022; break; }
      for (U32 i = 0; !error && i < 3; i++)
        if (!pm_write(vm, ES, structure + 36 + i * 4, 32, 0xffffffffu)) error = 0x8022;
    }
  } else if (function == 0x0501) {
    U32 requested = ((U32)(U16)r32[BX] << 16) | (U16)r32[CX];
    U32 size, base = 0x00100000u;
    U32 slot;
    if (!requested || requested > 0xffffffffu - (4096u - 1u)) {
      dpmi_result(0x8021); return;
    }
    /* DPMI linear blocks are page-granular. Reserving complete pages prevents
     * two adjacent allocations from aliasing the same emulated page. */
    size = (requested + 4096u - 1u) & ~(4096u - 1u);
    for (slot = 0; slot < DOS_DPMI_MAX_BLOCKS && vm->DpmiBlocks[slot].Used; slot++);
    if (slot == DOS_DPMI_MAX_BLOCKS) { dpmi_result(0x8016); return; }
    /* First-fit in the flat client address space, with page-aligned bases. */
    for (;;) {
      U32 i, next = base;
      BOOLEAN collision = FALSE;
      if (base >= MEM_SIZE || size > MEM_SIZE - base) break;
      for (i = 0; i < DOS_DPMI_MAX_BLOCKS; i++) if (vm->DpmiBlocks[i].Used) {
        U32 b = vm->DpmiBlocks[i].Base, z = vm->DpmiBlocks[i].Size;
        if (base < b + z && b < base + size) {
          if (b > 0xffffffffu - z - (4096u - 1u)) {
            base = MEM_SIZE;
            collision = TRUE;
            break;
          }
          next = (b + z + 4096u - 1u) & ~(4096u - 1u);
          collision = TRUE;
          break;
        }
      }
      for (i = 0; !collision && i < DOS_XMS_MAX_HANDLES; i++)
        if (vm->XmsBlocks[i].Used) {
          U32 b = vm->XmsBlocks[i].Base, z = vm->XmsBlocks[i].Size;
          if (base < b + z && b < base + size) {
            next = b + z;
            collision = TRUE;
            break;
          }
        }
      if (!collision) break;
      if (next <= base) break;
      base = next;
    }
    if (base >= MEM_SIZE || size > MEM_SIZE - base) { dpmi_result(0x8012); return; }
    vm->DpmiBlocks[slot].Base = base;
    vm->DpmiBlocks[slot].Size = size;
    vm->DpmiBlocks[slot].Used = TRUE;
    pm_set_register(vm, BX, 16, (U16)(base >> 16));
    pm_set_register(vm, CX, 16, (U16)base);
    pm_set_register(vm, SI, 16, 0);
    pm_set_register(vm, DI, 16, (U16)(slot + 1));
  } else if (function == 0x0502) {
    U32 handle = ((U32)(U16)r32[SI] << 16) | (U16)r32[DI];
    if (!handle || handle > DOS_DPMI_MAX_BLOCKS || !vm->DpmiBlocks[handle - 1].Used)
      error = 0x8023;
    else memset(&vm->DpmiBlocks[handle - 1], 0, sizeof(DOS_DPMI_BLOCK));
  } else if (function == 0x0506) {
    /* DPMI 1.0 Get Page Attributes. This VM keeps its DOS/DPMI pages
     * resident and writable, so every page in an allocated linear block is
     * committed (page type 1, read/write). We do not track accessed/dirty
     * bits, so bit 4 remains clear. */
    U32 handle = r32[SI];
    U32 offset = r32[BX];
    U32 count = r32[CX];
    U32 block_slot = handle && handle <= DOS_DPMI_MAX_BLOCKS ? handle - 1u : DOS_DPMI_MAX_BLOCKS;
    U32 bytes = count * 2u, buffer_linear = 0;
    if (!count || count > 0x7fffffffu ||
        block_slot >= DOS_DPMI_MAX_BLOCKS || !vm->DpmiBlocks[block_slot].Used)
      error = 0x8023;
    else if (offset > vm->DpmiBlocks[block_slot].Size ||
             count > (vm->DpmiBlocks[block_slot].Size - offset + 4095u) / 4096u ||
             offset > 0xffffffffu - vm->DpmiBlocks[block_slot].Base ||
             !protected_linear(vm, ES, r32[DX], bytes, 1, 0, &buffer_linear))
      error = 0x8025;
    else {
      U32 first_page = offset / 4096u;
      for (U32 i = 0; i < count; i++) {
        U32 page_offset = (first_page + i) * 4096u;
        if (page_offset >= vm->DpmiBlocks[block_slot].Size) {
          error = 0x8025;
          break;
        }
        vm->Memory[buffer_linear + i * 2u] = 0x09u;
        vm->Memory[buffer_linear + i * 2u + 1u] = 0;
      }
    }
  } else if (function == 0x0100) {
    U16 paragraphs = (U16)r32[BX];
    U16 segment = dos_alloc(paragraphs), selector = 0;
    if (!paragraphs || !segment) { dpmi_result(0x0008); return; }
    U32 block_slot;
    for (block_slot = 0; block_slot < DOS_MAX_BLOCKS &&
         (!vm->Blocks[block_slot].Used || vm->Blocks[block_slot].Segment != segment);
         block_slot++);
    if (block_slot == DOS_MAX_BLOCKS) { dpmi_result(0x0008); return; }
    selector = dpmi_make_descriptor((U32)segment << 4,
                                    (U32)paragraphs * 16u - 1u, 0xf2u, 0);
    if (!selector) {
      vm->Blocks[block_slot].Used = FALSE;
      dpmi_result(0x8011);
      return;
    }
    U32 desc_slot = (selector & 0xfff8u) >> 3;
    vm->DpmiDosDescriptor[desc_slot] = TRUE;
    pm_set_register(vm, AX, 16, segment);
    pm_set_register(vm, DX, 16, selector);
  } else if (function == 0x0101) {
    U16 selector = (U16)r32[DX];
    U32 slot = (selector & 0xfff8u) >> 3;
    if (!(selector & 4u) || slot >= 128 || !vm->DpmiDescriptorUsed[slot] ||
        !vm->DpmiDosDescriptor[slot]) error = 0x8022;
    else {
      U16 segment = (U16)(vm->DpmiDescriptors[slot].Base >> 4);
      for (U32 i = 0; i < DOS_MAX_BLOCKS; i++)
        if (vm->Blocks[i].Used && vm->Blocks[i].Segment == segment)
          vm->Blocks[i].Used = FALSE;
      vm->DpmiDosDescriptor[slot] = FALSE;
      vm->DpmiDescriptorUsed[slot] = FALSE;
      memset(&vm->DpmiDescriptors[slot], 0, sizeof(DOS_DESCRIPTOR));
      for (U32 i = 0; i < 6; i++) if (vm->Segments[i] == selector) {
        vm->Segments[i] = 0;
        memset(&vm->SegmentCache[i], 0, sizeof(DOS_DESCRIPTOR));
      }
    }
  } else if (function == 0x0300) {
    U8 vector = (U8)r32[BX];
    U32 structure = vm->DpmiClient32 ? r32[DI] : (U16)r32[DI];
    if ((U8)(r32[BX] >> 8) || (U16)r32[CX] ||
        (vector != 0x10 && vector != 0x16 && vector != 0x20 &&
         vector != 0x21 && vector != 0x29)) error = 0x8021;
    else if (!dpmi_simulate_real_interrupt(vector, structure, 0)) error = 0x8022;
  } else if (function == 0x0303) {
    U32 slot;
    DOS_DESCRIPTOR code, data;
    U16 callback_selector = seg[DS], registers_selector = seg[ES];
    U32 callback_offset = vm->DpmiClient32 ? r32[SI] : (U16)r32[SI];
    U32 registers_offset = vm->DpmiClient32 ? r32[DI] : (U16)r32[DI];
    for (slot = 0; slot < 16 && vm->DpmiCallbacks[slot].Used; slot++);
    if (slot == 16) error = 0x8015;
    else if (!read_descriptor(callback_selector, &code) ||
             !(code.Access & 8u) ||
             !read_descriptor(registers_selector, &data) ||
             (data.Access & 8u) ||
             !protected_linear(vm, ES, registers_offset, 0x32u, 1, 0, &value))
      error = 0x8022;
    else {
      vm->DpmiCallbacks[slot].Used = TRUE;
      vm->DpmiCallbacks[slot].Selector = callback_selector;
      vm->DpmiCallbacks[slot].Offset = callback_offset;
      vm->DpmiCallbacks[slot].RegistersSelector = registers_selector;
      vm->DpmiCallbacks[slot].RegistersOffset = registers_offset;
      pm_set_register(vm, CX, 16, 0xf000u);
      pm_set_register(vm, DX, 16, (U16)(0x0600u + slot * 4u));
    }
  } else if (function == 0x0304) {
    U16 callback_segment = (U16)r32[CX], callback_offset = (U16)r32[DX];
    U32 slot = callback_offset >= 0x0600u ?
               (callback_offset - 0x0600u) / 4u : 16u;
    if (callback_segment != 0xf000u || slot >= 16 ||
        callback_offset != 0x0600u + slot * 4u ||
        !vm->DpmiCallbacks[slot].Used) error = 0x8024;
    else vm->DpmiCallbacks[slot].Used = FALSE;
  } else if (function == 0x0301 || function == 0x0302) {
    U32 structure = vm->DpmiClient32 ? r32[DI] : (U16)r32[DI];
    U32 linear;
    if (!protected_linear(vm, ES, structure, 0x32u, 0, 0, &linear)) error = 0x8022;
    else {
      U16 target_cs = (U16)pm_read(vm, ES, structure + 0x2cu, 16);
      U16 target_ip = (U16)pm_read(vm, ES, structure + 0x2au, 16);
      if (target_cs == DOS_BUILTIN_SEGMENT && target_ip >= DOS_BUILTIN_OFFSET(0) &&
          target_ip <= DOS_BUILTIN_OFFSET(255) && !(target_ip & 3u)) {
        U8 vector = (U8)((target_ip - DOS_BUILTIN_OFFSET(0)) / 4u);
        if (!dpmi_simulate_real_interrupt(vector, structure, 1)) error = 0x8022;
      } else error = 0x8001;
    }
  } else if (function == 0x0305 || function == 0x0306) {
    pm_set_register(vm, BX, 16, 0xf000u);
    pm_set_register(vm, CX, 16, function == 0x0305 ? 0x0108u : 0x010au);
    pm_set_register(vm, SI, 16, vm->DpmiHostSelector);
    pm_set_register(vm, DI, vm->DpmiClient32 ? 32 : 16,
                    function == 0x0305 ? 0x0108u : 0x010cu);
    if (function == 0x0305) pm_set_register(vm, AX, 16, 0);
  } else if (function == 0x0604) {
    pm_set_register(vm, AX, 16, 4096);
  } else if (function == 0x0600 || function == 0x0601 ||
             function == 0x0702) {
    /* DOSVM keeps every emulated page resident. Lock/unlock and the paging
     * candidate hint therefore succeed without changing memory state. */
  } else {
    error = 0x8001;
  }
  dpmi_result(error);
}
static U16 dpmi_make_descriptor(U32 base, U32 limit, U8 access, U8 desc_flags) {
  DOS_VM *vm = current();
  U32 i;
  for (i = 0; i < 128 && vm->DpmiDescriptorUsed[i]; i++);
  if (i == 128) return 0;
  vm->DpmiDescriptorUsed[i] = TRUE;
  vm->DpmiDescriptors[i] = (DOS_DESCRIPTOR){base, limit, access, desc_flags, TRUE};
  return (U16)((i << 3) | 7u);
}
static void dpmi_initial_switch(void) {
  DOS_VM *vm = current();
  U16 sp = r[SP], return_ip, return_cs;
  U16 selectors[6] = {0, 0, 0, 0, 0, 0};
  U16 environment = rw(PSP, 0x2cu);
  int client32 = !!(r[AX] & 1u);
  KeLog("[dos] DPMI switch request AX=%04x BX=%04x CX=%04x SS:SP=%04x:%04x\n",
        r[AX], r[BX], r[CX], seg[SS], sp);
  /* BX is reserved by the initial switch call.  The host's 32-bit capability
   * is reported in BX by INT 2Fh/1687, but clients (including DOS/16M) pass
   * BX=0 here when requesting a 32-bit entry through AX=1. */
  if ((r[AX] & ~1u) ||
      (U32)seg[SS] * 16u + sp + 4u > DOS_REAL_MEMORY_SIZE) {
    return_ip = rw(seg[SS], sp);
    return_cs = rw(seg[SS], (U16)(sp + 2));
    r[SP] = (U16)(sp + 4);
    seg[CS] = return_cs;
    ip = return_ip;
    flags |= CF;
    r[AX] = client32 ? 0x8021 : 0x8021;
    return;
  }
  return_ip = rw(seg[SS], sp);
  return_cs = rw(seg[SS], (U16)(sp + 2));
  /* DPMI clients enter through a 16-bit extender stub even when AX=1.
   * Client bitness controls the data/stack B bit and INT 31h pointer ABI,
   * not the initial code segment's default instruction size. */
  selectors[0] = dpmi_make_descriptor((U32)return_cs << 4,
                                      0xffffu, 0xfau, 0u);
  selectors[1] = dpmi_make_descriptor((U32)seg[DS] << 4,
                                      0xffffu, 0xf2u, client32 ? 4u : 0u);
  selectors[2] = dpmi_make_descriptor((U32)seg[SS] << 4,
                                      0xffffu, 0xf2u, client32 ? 4u : 0u);
  selectors[3] = dpmi_make_descriptor((U32)PSP << 4,
                                      0xffu, 0xf2u, client32 ? 4u : 0u);
  selectors[4] = dpmi_make_descriptor(0xf0000u, 0xffffu, 0xfau,
                                      client32 ? 4u : 0u);
  if (environment)
    selectors[5] = dpmi_make_descriptor((U32)environment << 4,
                                        0xffffu, 0xf2u, client32 ? 4u : 0u);
  KeLog("[dos] DPMI initial %u-bit selectors CS=%04x DS=%04x SS=%04x ES=%04x host=%04x return=%04x:%04x\n",
        client32 ? 32u : 16u, selectors[0], selectors[1], selectors[2],
        selectors[3], selectors[4], return_cs, return_ip);
  if (!selectors[0] || !selectors[1] || !selectors[2] || !selectors[3] ||
      !selectors[4] || (environment && !selectors[5])) {
    for (unsigned i = 0; i < 6; i++) if (selectors[i]) {
      U32 slot = (selectors[i] & 0xfff8u) >> 3;
      vm->DpmiDescriptorUsed[slot] = FALSE;
      memset(&vm->DpmiDescriptors[slot], 0, sizeof(DOS_DESCRIPTOR));
    }
    r[SP] = (U16)(sp + 4);
    seg[CS] = return_cs;
    ip = return_ip;
    flags |= CF;
    r[AX] = 0x8011;
    return;
  }
  if (environment) ww(PSP, 0x2cu, selectors[5]);
  ww(seg[SS], (U16)(sp + 2), selectors[0]);
  /* Preserve general registers, including their high words. Only ESP is
   * zero-extended by the DPMI initial-switch contract (set below). */
  if (client32) {
    KeLog("[dos] DPMI 32-bit entry registers EAX=%08x ECX=%08x EDX=%08x EBX=%08x ESP=%08x EBP=%08x ESI=%08x EDI=%08x\n",
          vm->Registers32[AX], vm->Registers32[CX], vm->Registers32[DX],
          vm->Registers32[BX], vm->Registers32[SP], vm->Registers32[BP],
          vm->Registers32[SI], vm->Registers32[DI]);
  }
  vm->Segments[CS] = selectors[0];
  vm->Segments[DS] = selectors[1];
  vm->Segments[SS] = selectors[2];
  vm->Segments[ES] = selectors[3];
  vm->Segments[FS] = vm->Segments[GS] = 0;
  vm->SegmentCache[CS] = vm->DpmiDescriptors[(selectors[0] & 0xfff8u) >> 3];
  vm->SegmentCache[DS] = vm->DpmiDescriptors[(selectors[1] & 0xfff8u) >> 3];
  vm->SegmentCache[SS] = vm->DpmiDescriptors[(selectors[2] & 0xfff8u) >> 3];
  vm->SegmentCache[ES] = vm->DpmiDescriptors[(selectors[3] & 0xfff8u) >> 3];
  memset(&vm->SegmentCache[FS], 0, sizeof(DOS_DESCRIPTOR));
  memset(&vm->SegmentCache[GS], 0, sizeof(DOS_DESCRIPTOR));
  vm->Cpl = selectors[0] & 3u;
  vm->ProtectedMode = TRUE;
  vm->DpmiClient32 = (BOOLEAN)client32;
  vm->DpmiHostSelector = selectors[4];
  vm->Cr0 |= 1u;
  vm->Eip = return_ip;
  vm->Eflags = (vm->Eflags & 0xffff0000u) | (flags & ~CF) | 2u;
  vm->Flags = (U16)vm->Eflags;
  r32[SP] = (U16)(sp + 4u);
  r[SP] = (U16)(sp + 4u);
}
static void dpmi_raw_to_real(void) {
  DOS_VM *vm = current();
  U16 new_cs = (U16)r32[SI], new_ds = (U16)r32[AX];
  U16 new_es = (U16)r32[CX], new_ss = (U16)r32[DX];
  U16 new_ip = (U16)r32[DI], new_sp = (U16)r32[BX];
  KeLog("[dos] DPMI raw switch to real mode %04x:%04x\n", new_cs, new_ip);
  vm->ProtectedMode = FALSE;
  vm->Cr0 &= ~1u;
  vm->Segments[CS] = new_cs; vm->Segments[DS] = new_ds;
  vm->Segments[ES] = new_es; vm->Segments[SS] = new_ss;
  vm->Segments[FS] = vm->Segments[GS] = 0;
  memset(vm->SegmentCache, 0, sizeof(vm->SegmentCache));
  vm->Ip = new_ip;
  vm->Registers[SP] = new_sp;
  vm->Registers32[SP] = new_sp;
  vm->Flags = (U16)vm->Eflags;
}
static void dpmi_raw_to_protected(void) {
  DOS_VM *vm = current();
  U16 selectors[4] = {r[SI], r[AX], r[CX], r[DX]};
  DOS_DESCRIPTOR descriptors[4];
  for (unsigned i = 0; i < 4; i++)
    if (!read_descriptor(selectors[i], &descriptors[i])) {
      fail("DOSVM: invalid DPMI raw mode selector\r\n");
      return;
    }
  if (!(descriptors[0].Access & 8u) ||
      (descriptors[3].Access & 8u) || !(descriptors[3].Access & 2u)) {
    fail("DOSVM: invalid DPMI raw mode segment type\r\n");
    return;
  }
  KeLog("[dos] DPMI raw switch to protected mode %04x:%08x\n",
        selectors[0], r32[DI]);
  vm->Segments[CS] = selectors[0]; vm->Segments[DS] = selectors[1];
  vm->Segments[ES] = selectors[2]; vm->Segments[SS] = selectors[3];
  vm->Segments[FS] = vm->Segments[GS] = 0;
  vm->SegmentCache[CS] = descriptors[0];
  vm->SegmentCache[DS] = descriptors[1];
  vm->SegmentCache[ES] = descriptors[2];
  vm->SegmentCache[SS] = descriptors[3];
  memset(&vm->SegmentCache[FS], 0, sizeof(DOS_DESCRIPTOR));
  memset(&vm->SegmentCache[GS], 0, sizeof(DOS_DESCRIPTOR));
  vm->Eip = r32[DI];
  vm->Eflags = (vm->Eflags & 0xffff0000u) | vm->Flags;
  vm->Registers32[SP] = r32[BX];
  vm->Registers[SP] = (U16)r32[BX];
  vm->Cpl = selectors[0] & 3u;
  vm->ProtectedMode = TRUE;
  vm->Cr0 |= 1u;
}
static int load_segment(unsigned index, U16 selector) {
  if (index >= 6)
    return 0;
  DOS_DESCRIPTOR *cache = &current()->SegmentCache[index];
  if (!(current()->Cr0 & 1u)) {
    *cache = (DOS_DESCRIPTOR){.Base = (U32)selector << 4, .Limit = 0xffffu,
      .Access = index == CS ? 0x9bu : 0x93u, .Valid = TRUE};
    seg[index] = selector;
    if (index == CS) { current()->ProtectedMode = FALSE; current()->Cpl = 0; }
    return 1;
  }
  if (!(selector & 0xfff8u) && !(selector & 4u)) {
    if (index == CS || index == SS)
      return 0;
    memset(cache, 0, sizeof(*cache));
    seg[index] = selector;
    return 1;
  }
  DOS_DESCRIPTOR descriptor;
  memset(&descriptor, 0, sizeof(descriptor));
  if (!read_descriptor_raw(selector, &descriptor))
    return 0;
  if (!descriptor.Valid) {
    if (!queue_protected_fault(current(), index == SS ? 12u : 11u,
                               selector & 0xfffcu))
      fail("DOSVM: not-present protected segment fault\r\n");
    return 0;
  }
  if (!(descriptor.Access & 0x10u)) return 0;
  U8 type = descriptor.Access & 0x0fu;
  int executable = !!(type & 8u), readable = !!(type & 2u), writable = !!(type & 2u);
  U8 dpl = (descriptor.Access >> 5) & 3u;
  U8 cpl = current()->Cpl, rpl = selector & 3u;
  if (index == CS) {
    int conforming = executable && !!(type & 4u);
    if (!executable || (conforming ? dpl > cpl : (dpl != cpl || rpl > cpl)))
      return 0;
  } else if (index == SS) {
    if (executable || !writable || dpl != cpl || rpl != cpl)
      return 0;
  } else {
    if (executable && !readable)
      return 0;
    if (executable && (type & 4u) ? dpl > cpl : ((dpl < cpl) || (dpl < rpl)))
      return 0;
  }
  *cache = descriptor;
  seg[index] = selector;
  return 1;
}
static int enter_protected_mode(U32 cr0) {
  DOS_VM *vm = current();
  cr0 |= DOS_CR0_ET;
  if ((cr0 & 0x80000000u) && !(cr0 & 1u)) return 0;
  if (!(vm->Cr0 & 1u) && (cr0 & 1u)) {
    if (vm->BootDisk) {
      U32 linear = ((U32)vm->Segments[CS] << 4) + vm->Ip;
      U32 pde_at = (vm->Cr3 & 0xfffff000u) + (linear >> 22) * 4u;
      U32 pde = pde_at <= MEM_SIZE - 4u
                    ? dos_guest_load(vm->Memory + pde_at, 4u) : 0;
      U32 pte_at = (pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u);
      U32 pte = (pde & 1u) && pte_at <= MEM_SIZE - 4u
                    ? dos_guest_load(vm->Memory + pte_at, 4u) : 0;
      KeLog("[dos-w95-enter-pm] step=%08x at=%04x:%08x cr0=%08x->%08x cr3=%08x gdtr=%08x:%04x flags=%04x linear=%08x pde0=%08x pte=%08x phys-bytes=%02x %02x %02x %02x\n",
            vm->Steps, vm->Segments[CS], vm->Ip, vm->Cr0, cr0,
            vm->Cr3, vm->Gdtr.Base, vm->Gdtr.Limit, vm->Flags,
            linear, pde, pte, vm->Memory[linear], vm->Memory[linear + 1u],
            vm->Memory[linear + 2u], vm->Memory[linear + 3u]);
      KeLog("[dos-w95-gdt-snapshot] base=%08x limit=%04x bytes=",
            vm->Gdtr.Base, vm->Gdtr.Limit);
      for (U32 i = 0; i < 24u; ++i)
        KeLog("%02x%s", vm->Memory[(vm->Gdtr.Base + i) % MEM_SIZE],
              i == 23u ? "\n" : " ");
    }
    for (unsigned i = 0; i < 6; i++) {
      vm->SegmentCache[i].Base = (U32)vm->Segments[i] << 4;
      vm->SegmentCache[i].Limit = 0xffffu;
      vm->SegmentCache[i].Access = i == CS ? 0x9bu : 0x93u;
      vm->SegmentCache[i].Flags = 0;
      vm->SegmentCache[i].Valid = TRUE;
    }
    vm->Cpl = 0;
    vm->Eip = vm->Ip;
    vm->Eflags = (vm->Eflags & 0xffff0000u) | vm->Flags;
    vm->ProtectedMode = TRUE;
  } else if ((vm->Cr0 & 1u) && !(cr0 & 1u)) {
    /* Keep decoding through the cached CS until the real-mode far jump.
     * DOSX clears PE before that jump; CS is still a protected selector. */
  }
  /* DOSBox's CPU_SET_CRX reconfigures paging whenever CR0 changes. In
   * particular, do not keep translations made under the old protection or
   * paging mode after PE/WP/AM bits change. */
  if (vm->Cr0 != cr0)
    memset(vm->PageCache, 0, sizeof(vm->PageCache));
  vm->Cr0 = cr0;
  return 1;
}
static int dos_read_control(DOS_VM *vm, unsigned cr, U32 *value) {
  switch (cr) {
  case 0: *value = vm->Cr0; return 1;
  case 2: *value = vm->Cr2; return 1;
  case 3: *value = vm->Cr3; return 1;
  case 4: *value = vm->Cr4; return 1;
  default: return 0;
  }
}
static int dos_write_control(DOS_VM *vm, unsigned cr, U32 value) {
  switch (cr) {
  case 0: return enter_protected_mode(value);
  case 2: vm->Cr2 = value; return 1;
  case 3:
    if (vm->BootDisk) {
      static U32 cr3_write_count;
      U32 count = ++cr3_write_count;
      /* Win95 deliberately reloads CR3 with the same directory to flush the
       * hardware TLB. Keep the software-TLB invalidation below, but avoid a
       * synchronous serial log for every flush: that can dominate boot time
       * and drown out the fault/loop diagnostics we're trying to collect. */
      if (count <= 8u || value != vm->Cr3 || (count & 0x3ffu) == 0u)
        KeLog("[dos-w95-cr3-write] count=%u at=%04x:%08x old=%08x new=%08x\n",
              count, vm->Segments[CS], vm->Ip, vm->Cr3, value);
    }
    vm->Cr3 = value;
    memset(vm->PageCache, 0, sizeof(vm->PageCache));
    return 1;
  case 4: vm->Cr4 = value; memset(vm->PageCache, 0, sizeof(vm->PageCache)); return 1;
  default: return 0;
  }
}
/* DOSBox keeps the architectural DR6/DR7 fixed bits on writes and aliases
 * DR4/DR5 to them on CPUs without CR4.DE. Keep this shared by the real-mode
 * and protected-mode decoders so a mode transition cannot change DR state. */
static int dos_debug_register(DOS_VM *vm, unsigned dr, int write, U32 *value) {
  if (dr == 4u || dr == 5u) {
    if (vm->Cr4 & 8u) return 0;
    dr += 2u;
  }
  if (dr > 7u || (dr == 4u || dr == 5u)) return 0;
  if (!write) {
    *value = vm->DebugRegisters[dr];
    return 1;
  }
  if (dr == 6u)
    vm->DebugRegisters[6] = (*value | 0xffff0ff0u) & 0xffffefffu;
  else if (dr == 7u)
    vm->DebugRegisters[7] = (*value | 0x00000400u) & 0xffff2fffu;
  else
    vm->DebugRegisters[dr] = *value;
  return 1;
}
/* 32-bit non-PAE x86 page walk with a software TLB. Page-table writes do not
 * invalidate cached translations; only INVLPG or a CR3 change does that. */
static int dos_page_translate(DOS_VM *vm, U32 linear, int write_access,
                              int execute_access, U32 *physical) {
  if (!(vm->Cr0 & 0x80000000u)) {
    *physical = linear;
    return linear < MEM_SIZE;
  }
  if (vm->Cr4 & 0x20u) return 0; /* PAE is not used by Win95's 32-bit VMM. */
  U32 page = linear >> 12;
  DOS_PAGE_CACHE_ENTRY *cache = &vm->PageCache[(page ^ (vm->Cr3 >> 12)) & 1023u];
  U32 pde = 0, pte = 0, frame;
  /* DOSBox computes the effective paging level as CPL & MPL. MPL=3
   * preserves the guest CPL; MPL=0 temporarily forces supervisor access. */
  U8 access_level = vm->Cpl & vm->Mpl;
  int user, writable;
  if (cache->Valid && cache->LinearPage == page &&
      cache->Pde == (vm->Cr3 & 0xfffff000u)) {
    /* A cached translation is a TLB entry, not a hint. Guest writes to the
     * PDE/PTE remain invisible until INVLPG or CR3 reload, matching hardware
     * and DOSBox-X's paging cache. */
    user = cache->User;
    writable = cache->Writable;
    frame = cache->PhysicalPage;
  } else {
    U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((linear >> 22) * 4u);
    if (pde_at > MEM_SIZE - 4u) goto page_fault;
    pde = dos_guest_load(vm->Memory + pde_at, 4);
    if (!(pde & 1u)) goto page_fault;
    user = !!(pde & 4u);
    writable = !!(pde & 2u);
    /* DOSBox-X sets the PDE accessed bit as soon as the directory entry is
     * accepted, before checking whether its page-table entry is present. */
    U32 accessed_pde = pde | 0x20u;
    if (accessed_pde != pde)
      dos_guest_store(vm->Memory + pde_at, 4, accessed_pde);
    pde = accessed_pde;
    if ((vm->Cr4 & 0x10u) && (pde & 0x80u)) {
      /* A present 4-MiB PDE with reserved address bits set raises a
       * protection-style page fault with P=1 and RSVD=1.  Treating it as a
       * not-present fault makes VMM page-fault recovery take the wrong path. */
      if (pde & 0x003fe000u) goto reserved_page_fault;
      frame = (pde & 0xffc00000u) | (linear & 0x003ff000u);
      U32 updated = pde | 0x20u;
      if (updated != pde) dos_guest_store(vm->Memory + pde_at, 4, updated);
      cache->Pte = pde_at;
      cache->Dirty = !!(updated & 0x40u);
    } else {
      U32 pte_at = (pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u);
      if (pte_at > MEM_SIZE - 4u) goto page_fault;
      pte = dos_guest_load(vm->Memory + pte_at, 4);
      if (!(pte & 1u)) {
        /* Service generic guest page evictions before the two historical
         * VMM-specific cases below. PageEntryAddress is physical and remains
         * stable while the recursive guest pager changes CR3. */
        for (U32 i = 0; i < W95_PAGE_BACKING_COUNT; ++i) {
          W95_PAGE_BACKING *backing = &w95_page_backing[i];
          if (backing->Vm != vm || backing->Entry != pte_at ||
              !backing->Data) continue;
          memcpy(vm->Memory + (backing->Pte & 0xfffff000u), backing->Data,
                 0x1000u);
          dos_guest_store(vm->Memory + pte_at, 4u, backing->Pte);
          backing->Age = ++w95_page_backing_age;
          memset(vm->PageCache, 0, sizeof(vm->PageCache));
          KeLog("[dos-w95-vmm-backed-page-restore] linear=%08x entry=%08x frame=%08x pte=%08x\n",
                linear, pte_at, backing->Pte & 0xfffff000u, backing->Pte);
          return dos_page_translate(vm, linear, write_access,
                                    execute_access, physical);
        }
        if (vm->BootDisk && page == 0xc0148u &&
            pte_at == w95_vmm_startup_page_entry &&
            w95_vmm_startup_page_snapshot_valid &&
            w95_vmm_startup_page_frame <= MEM_SIZE - 0x1000u) {
          U32 old_pte = w95_vmm_startup_page_pte;
          memcpy(vm->Memory + w95_vmm_startup_page_frame,
                 w95_vmm_startup_page_snapshot,
                 sizeof(w95_vmm_startup_page_snapshot));
          dos_guest_store(vm->Memory + pte_at, 4u, old_pte);
          memset(vm->PageCache, 0, sizeof(vm->PageCache));
          KeLog("[dos-w95-vmm-startup-page-restore] linear=%08x frame=%08x pte=%08x\n",
                linear, w95_vmm_startup_page_frame, old_pte);
          return dos_page_translate(vm, linear, write_access,
                                    execute_access, physical);
        }
        /* VMM32 can discard its own pageable code page before the host
         * environment has a usable WIN386.SWP. Keep a private backing copy
         * for this observed page so the guest can continue through the
         * normal translated access path if its own pager cannot restore it. */
        if (vm->BootDisk && page == 0xc0373u &&
            pte_at == w95_vmm_code_page_entry &&
            w95_vmm_code_page_snapshot_valid &&
            w95_vmm_code_page_frame <= MEM_SIZE - 0x1000u) {
          U32 old_pte = w95_vmm_code_page_pte;
          memcpy(vm->Memory + w95_vmm_code_page_frame,
                 w95_vmm_code_page_snapshot,
                 sizeof(w95_vmm_code_page_snapshot));
          dos_guest_store(vm->Memory + pte_at, 4u, old_pte);
          memset(vm->PageCache, 0, sizeof(vm->PageCache));
          KeLog("[dos-w95-vmm-page-restore] linear=%08x frame=%08x pte=%08x\n",
                linear, w95_vmm_code_page_frame, old_pte);
          return dos_page_translate(vm, linear, write_access,
                                    execute_access, physical);
        }
        if (vm->BootDisk && linear >= 0xc0373000u &&
            linear < 0xc0374000u && pte_at == w95_vmm_code_page_entry) {
          U32 shadow = w95_vmm_code_page_frame;
          KeLog("[dos-w95-vmm-code-page-shadow] linear=%08x exec=%u pte-at=%08x saved-frame=%08x pte=%08x bytes=",
                linear, (unsigned)execute_access, pte_at, shadow, pte);
          for (U32 i = 0; i < 6u; ++i)
            KeLog("%02x%s", shadow && shadow + 0xd62u + i < MEM_SIZE
                               ? vm->Memory[shadow + 0xd62u + i] : 0u,
                  i == 5u ? "\n" : " ");
        }
        goto page_fault;
      }
      user &= !!(pte & 4u); writable &= !!(pte & 2u);
      U32 updated_pte = pte | 0x20u;
      if (updated_pte != pte) dos_guest_store(vm->Memory + pte_at, 4, updated_pte);
      cache->Pte = pte_at;
      cache->Dirty = !!(updated_pte & 0x40u);
      frame = pte & 0xfffff000u;
    }
    cache->Pde = vm->Cr3 & 0xfffff000u;
    cache->LinearPage = page; cache->PhysicalPage = frame;
    cache->User = (U8)user; cache->Writable = (U8)writable; cache->Valid = 1;
  }
  if ((access_level == 3u && !user) || (write_access && !writable &&
      (access_level == 3u || (vm->Cr0 & 0x10000u)))) goto protection_fault;
  *physical = frame | (linear & 0xfffu);
  if (*physical >= MEM_SIZE) goto page_fault;
  /* Like DOSBox-X's PageFoilHandler, mark the entry on the first write,
   * including when a previous read already populated the TLB. */
  if (write_access && !cache->Dirty) {
    U8 *entry = vm->Memory + cache->Pte;
    U32 value = dos_guest_load(entry, 4);
    if ((value & 0x41u) == 1u)
      dos_guest_store(entry, 4, value | 0x40u);
    cache->Dirty = 1;
  }
  (void)execute_access;
  return 1;
reserved_page_fault:
  vm->Cr2 = linear;
  vm->PendingException = 15u;
  vm->PendingExceptionError = (U16)(1u | 8u |
                                   (write_access ? 2u : 0u) |
                                   (access_level == 3u ? 4u : 0u));
  return 0;
protection_fault:
  vm->Cr2 = linear;
  vm->PendingException = 15u;
  vm->PendingExceptionError = (U16)(1u | (write_access ? 2u : 0u) |
                                   (access_level == 3u ? 4u : 0u));
  return 0;
page_fault:
  vm->Cr2 = linear;
  vm->PendingException = 15u;
  vm->PendingExceptionError = (U16)((write_access ? 2u : 0u) |
                                   (access_level == 3u ? 4u : 0u));
  if (vm->BootDisk && (linear & 0xfffff000u) == 0xc0373000u) {
    U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((linear >> 22) * 4u);
    U32 pde = pde_at <= MEM_SIZE - 4u
        ? dos_guest_load(vm->Memory + pde_at, 4u) : 0u;
    U32 pte_at = (pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u);
    U32 pte = (pde & 1u) && pte_at <= MEM_SIZE - 4u
        ? dos_guest_load(vm->Memory + pte_at, 4u) : 0u;
    U32 alias = linear & 0x03ffffffu;
    KeLog("[dos-w95-vmm-code-pf] linear=%08x cr3=%08x cr0=%08x cpl=%u write=%u pde@%08x=%08x pte@%08x=%08x alias=%08x bytes-alias=",
          linear, vm->Cr3, vm->Cr0, vm->Cpl, (unsigned)write_access,
          pde_at, pde, pte_at, pte, alias);
    for (U32 i = 0; i < 16u; ++i)
      KeLog("%02x%s", alias + i < MEM_SIZE ? vm->Memory[alias + i] : 0u,
            i == 15u ? " " : " ");
    KeLog("bytes-pte-frame=");
    U32 pte_frame = pte & 0xfffff000u;
    for (U32 i = 0; i < 16u; ++i)
      KeLog("%02x%s", pte_frame + i < MEM_SIZE ? vm->Memory[pte_frame + i] : 0u,
            i == 15u ? "\n" : " ");
  }
  if (vm->BootDisk) {
    static U32 page_fault_logs;
    if (page_fault_logs++ < 24u) {
      U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((linear >> 22) * 4u);
      U32 observed_pde = pde_at <= MEM_SIZE - 4u
                             ? dos_guest_load(vm->Memory + pde_at, 4) : 0;
      U32 pte_at = (observed_pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u);
      U32 observed_pte = (observed_pde & 1u) && pte_at <= MEM_SIZE - 4u
                             ? dos_guest_load(vm->Memory + pte_at, 4) : 0;
      KeLog("[dos-page-fault] linear=%08x cr3=%08x pde@%08x=%08x pte@%08x=%08x cpl=%u write=%u cr0=%08x\n",
            linear, vm->Cr3, pde_at, observed_pde, pte_at, observed_pte,
            vm->Cpl, (unsigned)write_access, vm->Cr0);
      if ((observed_pde & 1u) && (observed_pde & 0xfffff000u) <= MEM_SIZE - 0x1000u) {
        U32 pt_base = observed_pde & 0xfffff000u;
        U32 index = (linear >> 12) & 0x3ffu;
        KeLog("[dos-page-fault-ptes] base=%08x index=%03x", pt_base, index);
        for (int delta = -8; delta <= 8; delta++) {
          U32 entry = (index + (U32)delta) & 0x3ffu;
          U32 at = pt_base + entry * 4u;
          KeLog(" %03x:%08x", entry,
                at <= MEM_SIZE - 4u ? dos_guest_load(vm->Memory + at, 4u) : 0);
        }
        KeLog("\n");
      }
      {
        U32 stack_linear = vm->SegmentCache[SS].Base + pm_stack_pointer(vm);
        U32 stack_physical = 0;
        if (dos_debug_translate(vm, stack_linear, 64u, &stack_physical) &&
            stack_physical <= MEM_SIZE - 64u) {
          KeLog("[dos-page-fault-stack] %04x:%08x", vm->Segments[SS],
                pm_stack_pointer(vm));
          for (unsigned i = 0; i < 16u; i++)
            KeLog(" %08x", dos_guest_load(vm->Memory + stack_physical + i * 4u, 4u));
          KeLog("\n");
        }
      }
      U8 instruction[16] = {0};
      U32 saved_cr2 = vm->Cr2;
      U8 saved_exception = vm->PendingException;
      U16 saved_error = vm->PendingExceptionError;
      U32 code_linear = vm->SegmentCache[CS].Base +
                        vm->CurrentInstructionIp;
      U32 code_physical = 0;
      int code_mapped = dos_debug_translate(vm, code_linear,
                                                 sizeof(instruction), &code_physical);
      if (code_mapped && code_physical <= MEM_SIZE - sizeof(instruction))
        memcpy(instruction, vm->Memory + code_physical, sizeof(instruction));
      vm->Cr2 = saved_cr2;
      vm->PendingException = saved_exception;
      vm->PendingExceptionError = saved_error;
      KeLog("[dos-page-fault-instruction] cs:ip=%04x:%08x linear=%08x mapped=%u ax=%08x bx=%08x cx=%08x dx=%08x si=%08x di=%08x bp=%08x sp=%08x flags=%08x bytes=",
            vm->Segments[CS], vm->CurrentInstructionIp, code_linear,
            (unsigned)code_mapped, vm->Registers32[AX], vm->Registers32[BX],
            vm->Registers32[CX], vm->Registers32[DX], vm->Registers32[SI],
            vm->Registers32[DI], vm->Registers32[BP], vm->Registers32[SP],
            vm->Eflags);
      for (unsigned i = 0; i < sizeof(instruction); i++)
        KeLog("%02x%s", instruction[i], i + 1u == sizeof(instruction) ? "\n" : " ");
    }
  }
  return 0;
}
static int dos_page_translate_range(DOS_VM *vm, U32 linear, U32 size,
                                    int write_access, int execute_access,
                                    U32 *physical) {
  if (!size || linear > 0xffffffffu - (size - 1u)) return 0;
  U32 first;
  if (!dos_page_translate(vm, linear, write_access, execute_access, &first)) return 0;
  for (U32 offset = 1; offset < size;) {
    U32 next = (linear + offset) & 0xfffff000u;
    if (next == ((linear + offset - 1u) & 0xfffff000u)) { offset++; continue; }
    U32 mapped;
    if (!dos_page_translate(vm, linear + offset, write_access, execute_access, &mapped) ||
        mapped != first + offset) return 0;
    offset = (offset + 0x1000u) & ~0xfffu;
  }
  *physical = first;
  return 1;
}

/* DOSBox-X raises the memory privilege level while it recursively runs the
 * guest page-fault handler, then restores it only after the original page is
 * present and the faulting CS:EIP is about to be retried. */
static void dos_page_fault_resume_mpl(DOS_VM *vm) {
  if (!vm->PageFaultDepth) return;
  U32 slot = vm->PageFaultDepth - 1u;
  if (vm->Segments[CS] != vm->PageFaultStack[slot].Cs ||
      vm->Eip != vm->PageFaultStack[slot].Eip) return;
  /* DOSBox-X's PF queue stores the physical address of the exact paging
   * entry that faulted (PDE or PTE), then PageFaultCore tests that entry's
   * present bit. Keep that address across CR3 changes made by the guest's
   * handler instead of walking whichever directory happens to be active
   * when the original CS:EIP is reached again. */
  U32 page_entry = vm->PageFaultStack[slot].PageEntryAddress;
  if (!page_entry || page_entry > MEM_SIZE - 4u ||
      !(dos_guest_load(vm->Memory + page_entry, 4u) & 1u)) return;
  vm->Mpl = vm->PageFaultStack[slot].PreviousMpl;
  memset(&vm->PageFaultStack[slot], 0, sizeof(vm->PageFaultStack[slot]));
  vm->PageFaultDepth--;
}

/* DOSBox stores its List of Lists in the same guest memory that real-mode
 * clients read. Our DOS API keeps a conventional-memory image at 0600:0000,
 * while Win9x remaps that linear page to a private physical page when it enters
 * V86/protected mode. Publish the page through the active guest mapping before
 * returning AH=52h, so the VMM sees the same DOS data as the DOS API. */
void DosSyncLowDosDataAlias(DOS_VM *vm) {
  if (!vm || !vm->Memory || !(vm->Cr0 & 0x80000000u)) return;
  U32 physical;
  if (!dos_page_translate_range(vm, (U32)DOS_SYSTEM_DATA_SEGMENT << 4,
                                0x1000u, 1, 0, &physical) ||
      physical > MEM_SIZE - 0x1000u)
    return;
  memcpy(vm->Memory + physical,
         vm->Memory + ((U32)DOS_SYSTEM_DATA_SEGMENT << 4), 0x1000u);
}

/* VMM32 can leave the first kernel interrupt-stack PTE in transition form
 * while it starts its V86 monitor. */
static int dos_prepare_tss_stack_page(DOS_VM *vm, U32 linear) {
  if (!(vm->Cr0 & 0x80000000u) || (vm->Cr4 & 0x20u)) return 0;
  U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((linear >> 22) * 4u);
  if (pde_at > MEM_SIZE - 4u) return 0;
  U32 pde = dos_guest_load(vm->Memory + pde_at, 4);
  if (!(pde & 1u)) return 0;
  if ((vm->Cr4 & 0x10u) && (pde & 0x80u)) return 1;
  U32 pte_at = (pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u);
  if (pte_at > MEM_SIZE - 4u) return 0;
  U32 pte = dos_guest_load(vm->Memory + pte_at, 4);
  if (pte & 1u) return 1;
  if (!(pte & 0xfffff000u) || (pte & 0xfffff000u) >= MEM_SIZE) return 0;
  dos_guest_store(vm->Memory + pte_at, 4, pte | 3u | 0x20u | 0x40u);
  dos_guest_store(vm->Memory + pde_at, 4, pde | 0x20u | 0x40u);
  memset(vm->PageCache, 0, sizeof(vm->PageCache));
  KeLog("[dos-v86-stack-page] linear=%08x pde=%08x pte=%08x -> %08x\n",
        linear, pde, pte, pte | 0x63u);
  return 1;
}
static __attribute__((always_inline)) inline int protected_linear(
                            DOS_VM *vm, unsigned index, U32 offset, U32 size,
                            int write_access, int execute_access,
                            U32 *linear) {
  DOS_DESCRIPTOR *d;
  U32 last;
  if (index >= 6 || !size)
    return 0;
  d = &vm->SegmentCache[index];
  if (!d->Valid || offset > 0xffffffffu - (size - 1))
    return 0;
  /* VM86 segment selectors are real-mode segment values, not protected-mode
   * descriptors. In particular CS is writable through a CS override (DOS
   * code commonly keeps writable state beside its instructions), and every
   * segment retains the 64-KiB real-mode limit. Page permissions still apply
   * after translating the resulting linear address. */
  /* During V86->ring-0 interrupt entry, VM remains set until the outer
   * frame has been pushed. CPL has already changed to 0, so those accesses
   * must use the new protected-mode stack descriptor and paging rules. */
  if ((vm->Eflags & 0x00020000u) && vm->Cpl == 3u) {
    if (offset > 0xffffu || size > 0x10000u - offset ||
        (execute_access && index != CS))
      return 0;
    U64 address = (U64)d->Base + offset;
    return dos_page_translate_range(vm, (U32)address, size, write_access,
                                    execute_access, linear);
  }
  if (!(d->Access & 0x80u))
    return 0;
  last = offset + size - 1;
  U8 type = d->Access & 0x0fu;
  int executable = !!(type & 8u);
  if (execute_access ? !executable
                     : (write_access ? (executable || !(type & 2u))
                                     : (executable && !(type & 2u))))
    return 0;
  /* DOS/4GW uses flat 4-GiB code/data descriptors for almost all game
   * memory traffic.  Once access rights have been checked above, this common
   * case needs only the VM arena bounds check: avoid repeating limit,
   * expand-down and base-overflow arithmetic on every load/store. */
  if (d->Base == 0 && d->Limit == 0xffffffffu &&
      (executable || !(type & 4u))) {
    if (!(vm->Cr0 & 0x80000000u) &&
        (offset >= MEM_SIZE || size > MEM_SIZE - offset))
      return 0;
    return dos_page_translate_range(vm, offset, size, write_access,
                                    execute_access, linear);
  }
  if (!executable && (type & 4u)) {
    U32 lower = d->Limit + 1u;
    U32 upper = (d->Flags & 4u) ? 0xffffffffu : 0xffffu;
    if (offset < lower || last > upper)
      return 0;
  } else if (last > d->Limit) {
    /* DOS/4GW 1.x's LE loader probes its short object-table descriptors past
     * the declared limit while walking the table. Preserve a small read-only
     * compatibility tail; writes and instruction fetches still obey the
     * descriptor exactly, and every translated address remains VM-bounded. */
    if (!vm->DpmiHostSelector || write_access || execute_access ||
        offset > d->Limit + 0x100u || last - d->Limit > 0x100u)
      return 0;
  }
  if (d->Base > 0xffffffffu - offset)
    return 0;
  *linear = d->Base + offset;
  if (!(vm->Cr0 & 0x80000000u) &&
      (*linear >= MEM_SIZE || size > MEM_SIZE - *linear))
    return 0;
  return dos_page_translate_range(vm, *linear, size, write_access,
                                  execute_access, linear);
}
static inline U32 dos_guest_load(const U8 *address, unsigned size) {
  U32 value = 0;
  switch (size) {
  case 1:
    value = address[0];
    break;
  case 2: {
    U16 word_value;
    __builtin_memcpy(&word_value, address, sizeof(word_value));
    value = word_value;
    break;
  }
  case 4:
    __builtin_memcpy(&value, address, sizeof(value));
    break;
  default:
    break;
  }
  return value;
}

static inline void dos_guest_store(U8 *address, unsigned size, U32 value) {
  DOS_VM *vm = current();
  if (vm && vm->BootDisk && address >= vm->Memory &&
      address <= vm->Memory + MEM_SIZE - size) {
    U32 watch_physical = (U32)(address - vm->Memory);
    if (size == 4u && (vm->Cr0 & 0x80000000u)) {
      U32 old_pte = dos_guest_load(address, 4u);
      if (value == 0x4000u) dos_page_backing_save(vm, watch_physical, old_pte);
    }
    if (size == 4u && vm->Cr3 && vm->Cr3 <= MEM_SIZE - 0x1000u) {
      U32 linear = 0xc0148000u;
      U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((linear >> 22) * 4u);
      U32 pde = pde_at <= MEM_SIZE - 4u
          ? dos_guest_load(vm->Memory + pde_at, 4u) : 0u;
      U32 pte_at = (pde & 1u)
          ? (pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u)
          : 0xffffffffu;
      if (watch_physical == pte_at) {
        U32 old_pte = dos_guest_load(address, 4u);
        w95_vmm_startup_page_entry = watch_physical;
        if ((old_pte & 1u) && !(value & 1u)) {
          U32 frame = old_pte & 0xfffff000u;
          if (frame <= MEM_SIZE - sizeof(w95_vmm_startup_page_snapshot)) {
            memcpy(w95_vmm_startup_page_snapshot, vm->Memory + frame,
                   sizeof(w95_vmm_startup_page_snapshot));
            w95_vmm_startup_page_frame = frame;
            w95_vmm_startup_page_pte = old_pte;
            w95_vmm_startup_page_snapshot_valid = 1u;
            KeLog("[dos-w95-vmm-startup-page-saved] entry=%08x frame=%08x old=%08x new=%08x\n",
                  watch_physical, frame, old_pte, value);
          }
        }
      }
    }
    if (size == 4u && watch_physical == 0x29bdccu) {
      U32 old_pte = dos_guest_load(address, 4u);
      if ((old_pte & 1u) && !(value & 1u)) {
        w95_vmm_code_page_entry = watch_physical;
        w95_vmm_code_page_frame = old_pte & 0xfffff000u;
        if (w95_vmm_code_page_frame <= MEM_SIZE -
                                          sizeof(w95_vmm_code_page_snapshot)) {
          memcpy(w95_vmm_code_page_snapshot,
                 vm->Memory + w95_vmm_code_page_frame,
                 sizeof(w95_vmm_code_page_snapshot));
          w95_vmm_code_page_pte = old_pte;
          w95_vmm_code_page_snapshot_valid = 1u;
        }
      }
      KeLog("[dos-w95-watch-c0373d62-pte] at=%04x:%08x old=%08x new=%08x cr3=%08x cpl=%u depth=%u\n",
            vm->Segments[CS], vm->CurrentInstructionIp,
            old_pte, value, vm->Cr3, vm->Cpl,
            vm->PageFaultDepth);
      if ((old_pte & 1u) && !(value & 1u)) {
        U32 frame = old_pte & 0xfffff000u;
        U32 code_physical = 0;
        int code_mapped = dos_debug_translate(vm, 0xc0004b7du, 16u, &code_physical);
        KeLog("[dos-w95-watch-c0373d62-unmap] eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x esp=%08x frame=%08x target-bytes=",
              vm->Registers32[AX], vm->Registers32[BX],
              vm->Registers32[CX], vm->Registers32[DX],
              vm->Registers32[SI], vm->Registers32[DI],
              vm->Registers32[BP], pm_stack_pointer(vm), frame);
        for (U32 i = 0; i < 16u; ++i)
          KeLog("%02x%s", frame + 0xd62u + i < MEM_SIZE
                               ? vm->Memory[frame + 0xd62u + i] : 0u,
                i == 15u ? "\n" : " ");
        KeLog("[dos-w95-watch-c0373d62-unmap-code] mapped=%u physical=%08x bytes=",
              (unsigned)code_mapped, code_physical);
        for (U32 i = 0; i < 16u; ++i)
          KeLog("%02x%s", code_mapped && code_physical + i < MEM_SIZE
                               ? vm->Memory[code_physical + i] : 0u,
                i == 15u ? "\n" : " ");
      }
    }
    if (size == 4u && watch_physical >= 0x298000u &&
        watch_physical < 0x2a0000u) {
      static U32 pte_write_logs;
      if (pte_write_logs++ < 8192u)
        KeLog("[dos-w95-ptwrite] at=%04x:%08x phys=%08x old=%08x new=%08x cr3=%08x cpl=%u depth=%u\n",
              vm->Segments[CS], vm->CurrentInstructionIp, watch_physical,
              dos_guest_load(address, 4u), value, vm->Cr3, vm->Cpl,
              vm->PageFaultDepth);
    }
    if (value == 0x4000u) {
      static U32 value4000_logs;
      if (value4000_logs++ < 1024u)
        KeLog("[dos-w95-w4000] at=%04x:%08x phys=%08x size=%u old=%08x cr3=%08x cpl=%u depth=%u\n",
              vm->Segments[CS], vm->CurrentInstructionIp, watch_physical,
              size, dos_guest_load(address, size), vm->Cr3, vm->Cpl,
              vm->PageFaultDepth);
    }
  }
  if (vm && vm->BootDisk && vm->PageFaultDepth && size == 4u &&
      address >= vm->Memory && address <= vm->Memory + MEM_SIZE - 4u) {
    U32 physical = (U32)(address - vm->Memory);
    for (U32 slot = 0; slot < vm->PageFaultDepth; ++slot) {
      if (physical != vm->PageFaultStack[slot].PageEntryAddress) continue;
      U32 fault_page = vm->PageFaultStack[slot].Linear & 0xfffff000u;
      if (fault_page != 0xc0148000u && fault_page != 0xc0373000u) continue;
      static U32 page_entry_writes;
      if (page_entry_writes++ < 256u)
        KeLog("[dos-w95-pf-entry-write] slot=%u at=%04x:%08x physical=%08x old=%08x new=%08x cr3=%08x\n",
              slot, vm->Segments[CS], vm->Eip, physical,
              dos_guest_load(address, 4u), value, vm->Cr3);
    }
  }
  switch (size) {
  case 1:
    address[0] = (U8)value;
    break;
  case 2: {
    U16 word_value = (U16)value;
    __builtin_memcpy(address, &word_value, sizeof(word_value));
    break;
  }
  case 4:
    __builtin_memcpy(address, &value, sizeof(value));
    break;
  default:
    break;
  }
}

/* Validate a whole contiguous span for a protected-mode REP string fast path.
 * The per-element interpreter path remains the fallback for wrapped offsets,
 * VGA/device windows, overlapping MOVS ranges, and non-flat side effects. */
static int dos_string_span(DOS_VM *vm, unsigned segment, U32 cursor,
                           U32 count, unsigned element, int address32,
                           int backwards, int write_access, U32 *linear,
                           U32 *byte_count) {
  if (!count || count > 4096u ||
      (element != 1u && element != 2u && element != 4u))
    return 0;
  U64 bytes64 = (U64)count * element;
  U64 back = backwards ? (U64)(count - 1u) * element : 0;
  U64 low = (U64)cursor;
  U64 address_limit = address32 ? 0x100000000ULL : 0x10000ULL;
  if (backwards) {
    if (low < back) return 0;
    low -= back;
  }
  if (low + bytes64 > address_limit) return 0;
  U32 bytes = (U32)bytes64;
  if (!protected_linear(vm, segment, (U32)low, bytes, write_access, 0, linear))
    return 0;
  /* VGA/CGA memory has observable palette, plane, or scanout semantics and
   * must use the device-aware per-element path. */
  if (*linear < 0xb0000u && *linear + bytes > 0xa0000u)
    return 0;
  if (write_access && vm->VideoDisplayMode <= 6u &&
      *linear < 0xc0000u && *linear + bytes > 0xb8000u)
    return 0;
  *byte_count = bytes;
  return 1;
}

static int queue_protected_fault(DOS_VM *vm, U8 vector, U16 error) {
  if (vm->PendingException) return 1;
  U32 slot = (U32)vector * 8u;
  U32 physical;
  if (vm->DpmiHostSelector || slot + 7u > vm->Idtr.Limit ||
      vm->Idtr.Base > 0xffffffffu - slot ||
      !dos_system_translate(vm, vm->Idtr.Base + slot, 8, &physical) ||
      physical > MEM_SIZE - 8u) return 0;
  U8 access = vm->Memory[physical + 5u];
  if (!(access & 0x80u) || ((access & 15u) != 6u && (access & 15u) != 7u &&
                           (access & 15u) != 14u && (access & 15u) != 15u)) return 0;
  vm->PendingException = vector + 1u;
  vm->PendingExceptionError = error;
  return 1;
}

/* #UD is a fault: the saved EIP must point back to the offending opcode.
 * protected_fetch() has already advanced EIP while decoding its ModRM and
 * immediates, so restore the instruction boundary before entering VMM. */
static int queue_invalid_opcode(DOS_VM *vm) {
  vm->Eip = vm->CurrentInstructionIp;
  return queue_protected_fault(vm, 6, 0);
}

static U8 protected_read8(DOS_VM *vm, unsigned s, U32 o, int execute_access) {
  U32 a;
  if (!protected_linear(vm, s, o, 1, 0, execute_access, &a)) {
    /* Paging faults are already queued by protected_linear(). Segment and
     * access-right faults must also enter the guest exception path instead
     * of terminating the emulator. */
    if (!vm->PendingException &&
        !queue_protected_fault(vm, s == SS ? 12u : 13u, 0u))
      fail(execute_access ? "DOSVM: protected instruction fetch fault\r\n"
                          : "DOSVM: protected memory read fault\r\n");
    return 0;
  }
  return vm->Memory[a];
}
static __attribute__((always_inline)) inline U32 protected_fetch(DOS_VM *vm, unsigned width) {
  if (vm->PendingException) return 0;
  U32 linear;
  int code32 = !!(vm->SegmentCache[CS].Flags & 4u);

  /* Most protected-mode instructions fetch immediates from a flat 32-bit
   * code segment.  Validate the complete immediate once and use one
   * unaligned-safe load instead of recursively doing a descriptor check for
   * every byte.  Retain the byte path for 16-bit IP wrap and fault boundaries. */
  if (width == 1 || width == 2 || width == 4) {
    const DOS_DESCRIPTOR *cs = &vm->SegmentCache[CS];
    /* DOS/4GW keeps a flat, present 4-GiB executable CS for practically all
     * game code. Fetch directly from the VM arena after checking the cached
     * descriptor once; retain the full descriptor path for unusual CS values
     * and any boundary/fault case. */
    if (cs->Valid && (cs->Access & 0x88u) == 0x88u &&
        !(vm->Cr0 & 0x80000000u) && cs->Base == 0 && cs->Limit == 0xffffffffu &&
        (code32 || vm->Eip + width <= 0x10000u) &&
        vm->Eip < MEM_SIZE && width <= MEM_SIZE - vm->Eip) {
      U32 value = dos_guest_load(vm->Memory + vm->Eip, width);
      vm->Eip += width;
      if (!code32) vm->Eip &= 0xffffu;
      return value;
    }
    if ((code32 || vm->Eip + width <= 0x10000u) &&
        protected_linear(vm, CS, vm->Eip, width, 0, 1, &linear)) {
      U32 value = dos_guest_load(vm->Memory + linear, width);
      vm->Eip += width;
      if (!code32) vm->Eip &= 0xffffu;
      return value;
    }
  }
  if (vm->PendingException) return 0;

  U32 value = protected_read8(vm, CS, vm->Eip, 1);
  if (!vm->Running || vm->PendingException) return 0;
  vm->Eip++;
  if (!code32) vm->Eip &= 0xffffu;
  for (unsigned i = 1; i < width; i++) {
    U32 byte = protected_read8(vm, CS, vm->Eip, 1);
    if (!vm->Running || vm->PendingException) return 0;
    value |= byte << (i * 8);
    vm->Eip++;
    if (!code32) vm->Eip &= 0xffffu;
  }
  return value;
}
static int load_ldt(U16 selector) {
  if (!(selector & 0xfff8u)) {
    current()->Ldtr = 0;
    memset(&current()->LdtCache, 0, sizeof(current()->LdtCache));
    return 1;
  }
  DOS_DESCRIPTOR d;
  if ((selector & 4u) || (selector & 3u) ||
      !read_descriptor(selector, &d) || (d.Access & 0x1fu) != 0x02u)
    return 0;
  current()->Ldtr = selector;
  current()->LdtCache = d;
  return 1;
}
/* DOSBox-X checks the TSS I/O-permission bitmap before protected-mode I/O.
 * In V86 mode that check is required even at IOPL 3; the VMM relies on the
 * bitmap to decide which ports a virtual machine may touch directly. */
static int protected_io_fault(DOS_VM *vm, U16 port, unsigned io_bytes) {
  int v86 = !!(vm->Eflags & 0x00020000u);
  U8 iopl = (U8)((vm->Eflags >> 12) & 3u);
  if (!v86 && iopl >= vm->Cpl) return 0;

  int denied = 0;
  DOS_DESCRIPTOR tss;
  if (!vm->Tr || !read_descriptor(vm->Tr, &tss) ||
      ((tss.Access & 0x0fu) != 0x09u && (tss.Access & 0x0fu) != 0x0bu) ||
      tss.Limit < 0x67u || tss.Base > 0xffffffffu - 0x67u) {
    denied = 1;
  } else {
    U32 physical;
    if (!dos_system_translate(vm, tss.Base + 0x66u, 2u, &physical) || physical > MEM_SIZE - 2u) {
      denied = 1;
    } else {
      U32 bitmap = dos_guest_load(vm->Memory + physical, 2u);
      for (unsigned byte = 0; byte < io_bytes; byte++) {
        U32 current_port = ((U32)port + byte) & 0xffffu;
        U32 address = bitmap + current_port / 8u;
        U32 byte_physical;
        if (address > tss.Limit || tss.Base > 0xffffffffu - address ||
            !dos_system_translate(vm, tss.Base + address, 1u, &byte_physical) ||
            byte_physical >= MEM_SIZE ||
            (vm->Memory[byte_physical] & (1u << (current_port & 7u)))) {
          denied = 1;
          break;
        }
      }
    }
  }
  if (!denied) return 0;
  vm->Eip = vm->CurrentInstructionIp;
  if (!queue_protected_fault(vm, 13u, 0u))
    fail("DOSVM: protected I/O privilege fault\r\n");
  return 1;
}
typedef struct {
  U8 mod, reg, rm, is_reg, segment, uses_sp;
  U32 offset;
} PM_MOD;
static __attribute__((always_inline)) inline U32 pm_register(DOS_VM *vm, unsigned index, unsigned width) {
  if (width == 8)
    return index < 4 ? (U8)vm->Registers32[index] : (U8)(vm->Registers32[index - 4] >> 8);
  return width == 16 ? (U16)vm->Registers32[index] : vm->Registers32[index];
}
static __attribute__((always_inline)) inline void pm_set_register(DOS_VM *vm, unsigned index, unsigned width, U32 value) {
  if (width == 8) {
    unsigned reg = index & 3;
    if (index < 4)
      vm->Registers32[reg] = (vm->Registers32[reg] & 0xffffff00u) | (value & 0xffu);
    else
      vm->Registers32[reg] = (vm->Registers32[reg] & 0xffff00ffu) | ((value & 0xffu) << 8);
  } else if (width == 16)
    vm->Registers32[index] = (vm->Registers32[index] & 0xffff0000u) | (value & 0xffffu);
  else
    vm->Registers32[index] = value;
  unsigned low_index = width == 8 && index >= 4 ? index - 4 : index;
  vm->Registers[low_index] = (U16)vm->Registers32[low_index];
}
static U32 pm_read(DOS_VM *vm, unsigned s, U32 offset, unsigned width) {
  if (vm->PendingException) return 0;
  U32 linear;
  U32 guest_linear = vm->SegmentCache[s].Base + offset;
  unsigned size = width / 8;
  if (!protected_linear(vm, s, offset, size, 0, 0, &linear)) {
    /* A scalar x86 access may straddle two virtual pages whose physical
     * frames are not adjacent.  protected_linear() has a fast contiguous
     * result for the common case; retry each byte separately before treating
     * a non-contiguous translation as a segment fault.  Translation itself
     * queues #PF/# protection faults, which must take precedence over #GP. */
    if (!vm->PendingException && size > 1u && size <= 4u) {
      U32 physical[4], value = 0;
      unsigned i;
      for (i = 0; i < size; i++)
        if (!protected_linear(vm, s, offset + i, 1u, 0, 0, &physical[i]))
          break;
      if (i == size) {
        for (i = 0; i < size; i++) {
          U32 at = physical[i];
          U8 byte = at >= 0xa0000u && at < 0xb0000u
                        ? DosVideoReadMemory(vm, at) : vm->Memory[at];
          value |= (U32)byte << (i * 8u);
        }
        return value;
      }
    }
    if (vm->PendingException) return 0;
    DOS_DESCRIPTOR *d = &vm->SegmentCache[s];
    KeLog("[dos] protected read fault CS=%04x EIP=%08x op=%02x at %08x seg=%04x off=%08x width=%u base=%08x limit=%08x access=%02x flags=%02x AX=%08x CX=%08x SI=%08x DI=%08x EFLAGS=%08x\n",
          vm->Segments[CS], vm->Eip, vm->CurrentOpcode,
          vm->CurrentInstructionIp, vm->Segments[s], offset, width,
          d->Base, d->Limit, d->Access, d->Flags,
          vm->Registers32[AX], vm->Registers32[CX], vm->Registers32[SI], vm->Registers32[DI], vm->Eflags);
    U32 code = vm->SegmentCache[CS].Base +
               vm->CurrentInstructionIp - 4u;
    if (code <= MEM_SIZE - 12u)
      KeLog("[dos] fault bytes %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
            vm->Memory[code], vm->Memory[code + 1], vm->Memory[code + 2], vm->Memory[code + 3],
            vm->Memory[code + 4], vm->Memory[code + 5], vm->Memory[code + 6], vm->Memory[code + 7],
            vm->Memory[code + 8], vm->Memory[code + 9], vm->Memory[code + 10], vm->Memory[code + 11]);
    if (!queue_protected_fault(vm, s == SS ? 12 : 13, 0))
      fail("DOSVM: protected memory read fault\r\n");
    return 0;
  }
  if (vm->BootDisk && guest_linear == 0xc000d5fcu && size == 4u) {
    static U32 target_reads;
    if (target_reads++ < 32u)
      KeLog("[dos-w95-loadhi-probe-read] step=%08x at=%04x:%08x seg=%04x off=%08x linear=%08x physical=%08x value=%08x cr3=%08x cr0=%08x\n",
            vm->Steps, vm->Segments[CS], vm->CurrentInstructionIp,
            vm->Segments[s], offset, guest_linear, linear,
            dos_guest_load(vm->Memory + linear, 4u), vm->Cr3, vm->Cr0);
  }
  if (vm->BootDisk && guest_linear >= 0xc0017b5cu &&
      guest_linear < 0xc0017b60u) {
    static U32 vdd_flag_reads;
    if (vdd_flag_reads++ < 128u)
      KeLog("[dos-w95-vdd-flag-read] at=%04x:%08x linear=%08x width=%u value=%08x cr3=%08x depth=%u\n",
            vm->Segments[CS], vm->CurrentInstructionIp, guest_linear, width,
            dos_guest_load(vm->Memory + linear, size), vm->Cr3,
            vm->PageFaultDepth);
  }
  if (vm->BootDisk && s == DS && (offset == 0x3375u || offset == 0x474bu)) {
    static U32 v86_probe_reads;
    if (v86_probe_reads++ < 32u) {
      U32 code_linear = vm->SegmentCache[CS].Base + vm->CurrentInstructionIp;
      U32 code_physical = code_linear;
      (void)dos_debug_translate(vm, code_linear, 12u, &code_physical);
      KeLog("[dos-w95-v86-state-read] at=%04x:%08x ds=%04x off=%08x linear=%08x phys=%08x width=%u value=%08x ax=%08x bx=%08x cx=%08x dx=%08x si=%08x di=%08x flags=%08x code=",
            vm->Segments[CS], vm->CurrentInstructionIp, vm->Segments[DS],
            offset, linear, linear, width, dos_guest_load(vm->Memory + linear, size),
            vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX],
            vm->Registers32[DX], vm->Registers32[SI], vm->Registers32[DI],
            vm->Eflags);
      for (unsigned i = 0; i < 12u; i++)
        KeLog("%02x%s", code_physical + i < MEM_SIZE ?
              vm->Memory[code_physical + i] : 0,
              i == 11u ? "\\n" : " ");
    }
  }
  /* VGA planar reads need the virtual latches/plane selection.  In the
   * normal chain-4 mode used by Doom, the guest byte array is the framebuffer
   * and ordinary unaligned loads are both correct and much cheaper. */
  if (linear + size <= 0xa0000u || linear >= 0xb0000u ||
      (linear >= 0xa0000u && linear + size <= 0xb0000u &&
       vm->VideoDisplayMode == 0x13u && (vm->VgaSequencer[4] & 8u))) {
    U32 value = 0;
    value = dos_guest_load(vm->Memory + linear, size);
    return value;
  }
  U32 value = 0;
  for (unsigned i = 0; i < size; i++) {
    U32 at = linear + i;
    U8 byte = at >= 0xa0000u && at < 0xb0000u
                  ? DosVideoReadMemory(vm, at) : vm->Memory[at];
    value |= (U32)byte << (i * 8);
  }
  return value;
}
static void dos_log_vmm_state_write(DOS_VM *vm, U32 linear, unsigned width, U32 value) {
  if (!vm->BootDisk ||
      ((linear > 0xc000d5ffu || linear + width / 8u <= 0xc000d5fcu) &&
       (linear > 0x001df5ffu || linear + width / 8u <= 0x001df5fcu)))
    return;
  static U32 state_write_logs;
  if (state_write_logs++ < 64u) {
    U32 code_linear = vm->SegmentCache[CS].Base + vm->CurrentInstructionIp;
    U32 code_physical = code_linear;
    U8 b[64] = {0};
    if (dos_debug_translate(vm, code_linear, sizeof(b), &code_physical) && code_physical <= MEM_SIZE - sizeof(b))
      memcpy(b, vm->Memory + code_physical, sizeof(b));
    KeLog("[dos-w95-vmm-state-write] at=%04x:%08x address=%08x width=%u value=%08x cr3=%08x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x bytes=",
          vm->Segments[CS], vm->CurrentInstructionIp, linear, width, value,
          vm->Cr3,
          vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX],
          vm->Registers32[DX], vm->Registers32[SI], vm->Registers32[DI]);
    for (unsigned i = 0; i < sizeof(b); i++) KeLog("%02x%s", b[i], i + 1u == sizeof(b) ? "\n" : " ");
  }
}
static int pm_write(DOS_VM *vm, unsigned s, U32 offset, unsigned width, U32 value) {
  if (vm->PendingException) return 0;
  U32 linear;
  U32 guest_linear = vm->SegmentCache[s].Base + offset;
  unsigned size = width / 8;
  if (!protected_linear(vm, s, offset, size, 1, 0, &linear)) {
    /* Resolve split-page scalar writes byte by byte.  This matches x86
     * paging: physical frames need not be contiguous, and a missing second
     * page raises #PF rather than being misreported as a segment #GP. */
    if (!vm->PendingException && size > 1u && size <= 4u) {
      U32 physical[4];
      unsigned i;
      for (i = 0; i < size; i++)
        if (!protected_linear(vm, s, offset + i, 1u, 1, 0, &physical[i]))
          break;
      if (i == size) {
        for (i = 0; i < size; i++) {
          U32 at = physical[i];
          U8 byte = (U8)(value >> (i * 8u));
          if (at >= 0xa0000u && at < 0xb0000u)
            DosVideoWriteMemory(vm, at, byte);
          else
            vm->Memory[at] = byte;
        }
        return 1;
      }
    }
    if (vm->PendingException) return 0;
    DOS_DESCRIPTOR *d = &vm->SegmentCache[s];
    KeLog("[dos] protected write fault CS=%04x EIP=%08x op=%02x at %08x seg=%04x off=%08x width=%u base=%08x limit=%08x access=%02x flags=%02x value=%08x\n",
          vm->Segments[CS], vm->Eip, vm->CurrentOpcode,
          vm->CurrentInstructionIp, vm->Segments[s], offset, width,
          d->Base, d->Limit, d->Access, d->Flags, value);
    if (!queue_protected_fault(vm, s == SS ? 12 : 13, 0))
      fail("DOSVM: protected memory write fault\r\n");
    return 0;
  }
  if (vm->BootDisk && guest_linear == 0xc000d5fcu && size == 4u) {
    static U32 target_writes;
    if (target_writes++ < 32u)
      KeLog("[dos-w95-loadhi-probe-write] step=%08x at=%04x:%08x seg=%04x off=%08x linear=%08x physical=%08x old=%08x value=%08x cr3=%08x cr0=%08x\n",
            vm->Steps, vm->Segments[CS], vm->CurrentInstructionIp,
            vm->Segments[s], offset, guest_linear, linear,
            dos_guest_load(vm->Memory + linear, 4u), value, vm->Cr3, vm->Cr0);
  }
  if (vm->BootDisk && guest_linear >= 0xc0017b5cu &&
      guest_linear < 0xc0017b60u) {
    static U32 vdd_flag_writes;
    if (vdd_flag_writes++ < 128u)
      KeLog("[dos-w95-vdd-flag-write] at=%04x:%08x linear=%08x width=%u old=%08x value=%08x cr3=%08x depth=%u\n",
            vm->Segments[CS], vm->CurrentInstructionIp, guest_linear, width,
            dos_guest_load(vm->Memory + linear, size), value,
            vm->Cr3, vm->PageFaultDepth);
  }
  dos_log_vmm_state_write(vm, linear, width, value);
  if (vm->BootDisk &&
      (((linear <= 0x3375u && linear + size > 0x3375u) ||
        (linear <= 0x474bu && linear + size > 0x474bu)) ||
       (linear >= 0x5a10u && linear < 0x5a40u) ||
       (linear >= 0x5c80u && linear < 0x5cc8u))) {
    static U32 v86_pm_state_writes;
    if (v86_pm_state_writes++ < 128u)
      KeLog("[dos-w95-v86-pm-write] step=%08x at=%04x:%08x linear=%08x width=%u value=%08x\n",
            vm->Steps, vm->Segments[CS], vm->CurrentInstructionIp,
            linear, width, value);
  }
  if (vm->BootDisk &&
      ((linear <= 0x3375u && linear + size > 0x3375u) ||
       (linear <= 0x474bu && linear + size > 0x474bu))) {
    static U32 v86_probe_writes;
    if (v86_probe_writes++ < 64u)
      KeLog("[dos-v86-probe-write] at=%04x:%08x linear=%08x width=%u value=%08x ds=%04x es=%04x\n",
            vm->Segments[CS], vm->CurrentInstructionIp, linear, width,
            value, vm->Segments[DS], vm->Segments[ES]);
  }
  if (vm->BootDisk && linear >= 0x68be0u && linear < 0x72be0u) {
    static U32 vmm32_pm_write_logs;
    if (vmm32_pm_write_logs++ < 32u)
      KeLog("[dos-w95-vmm32-pm-write] step=%08x at=%04x:%08x linear=%08x width=%u value=%08x\n",
            vm->Steps, vm->Segments[CS], vm->CurrentInstructionIp,
            linear, width, value);
  }
  if (linear + size <= 0xa0000u || linear >= 0xb0000u) {
    if (vm->VideoDisplayMode <= 6u &&
        linear < 0xc0000u && linear + size > 0xb8000u)
      vm->VideoDirty = TRUE;
    dos_guest_store(vm->Memory + linear, size, value);
  } else if (linear >= 0xa0000u && linear + size <= 0xb0000u &&
             vm->VideoDisplayMode == 0x13u && (vm->VgaSequencer[4] & 8u)) {
    /* Chain-4 mode maps the DOS framebuffer directly into VM memory.  Mark
     * the frame dirty once and store 8/16/32-bit values in one operation;
     * keep the plane-aware slow path for planar VGA modes. */
    vm->VideoDirty = TRUE;
    dos_guest_store(vm->Memory + linear, size, value);
  } else {
    for (unsigned i = 0; i < size; i++) {
      U32 at = linear + i;
      U8 byte = (U8)(value >> (i * 8));
      if (at >= 0xa0000u && at < 0xb0000u)
        DosVideoWriteMemory(vm, at, byte);
      else
        vm->Memory[at] = byte;
    }
  }
  return 1;
}
static void pm_xlat(DOS_VM *vm, unsigned segment, int address32) {
  U32 offset = (address32 ? vm->Registers32[BX] : vm->Registers[BX]) +
               (U8)vm->Registers[AX];
  if (!address32) offset = (U16)offset;
  U32 value = pm_read(vm, segment, offset, 8);
  if (vm->Running && !vm->PendingException) pm_set_register(vm, AX, 8, value);
}

static U16 dpmi_copy_descriptor(U16 function) {
  DOS_VM *vm = current();
  U16 selector = (U16)r32[BX];
  U32 structure = vm->DpmiClient32 ? r32[DI] : (U16)r32[DI];
  DOS_DESCRIPTOR *d;
  if (!dpmi_descriptor(selector, &d, NULL)) return 0x8022;
  U32 linear;
  if (!protected_linear(vm, ES, structure, 8, function == 0x000b, 0, &linear))
    return 0x8022;
  if (function == 0x000b) {
    U32 limit = (d->Flags & 8u) ? (d->Limit >> 12) : d->Limit;
    U8 bytes[8] = {
      (U8)limit, (U8)(limit >> 8), (U8)d->Base, (U8)(d->Base >> 8),
      (U8)(d->Base >> 16), d->Access,
      (U8)((d->Flags << 4) | ((limit >> 16) & 0x0fu)),
      (U8)(d->Base >> 24)
    };
    for (U32 i = 0; i < 8; i++)
      if (!pm_write(vm, ES, structure + i, 8, bytes[i])) return 0x8022;
    return 0;
  }
  U8 bytes[8];
  for (U32 i = 0; i < 8; i++) bytes[i] = (U8)pm_read(vm, ES, structure + i, 8);
  U8 access = bytes[5], desc_flags = bytes[6] >> 4;
  U32 base = (U32)bytes[2] | ((U32)bytes[3] << 8) |
             ((U32)bytes[4] << 16) | ((U32)bytes[7] << 24);
  U32 limit = (U32)bytes[0] | ((U32)bytes[1] << 8) |
              ((U32)(bytes[6] & 0x0fu) << 16);
  if (!(access & 0x10u) || ((access >> 5) & 3u) != 3u) {
    KeLog("[dos] descriptor %04x rejected access=%02x flags=%02x base=%08x limit=%08x\n",
          selector, access, desc_flags, base, limit);
    return 0x8021;
  }
  if (desc_flags & 8u) limit = (limit << 12) | 0xfffu;
  /* A descriptor may span more than the emulated physical memory. Validate
   * each actual access in protected_linear instead of rejecting the LDT entry. */
  if (vm->DpmiDosDescriptor[(selector & 0xfff8u) >> 3]) return 0x8022;
  d->Base = base; d->Limit = limit; d->Access = access;
  d->Flags = desc_flags; d->Valid = !!(access & 0x80u);
  for (U32 i = 0; i < 6; i++)
    if (vm->Segments[i] == selector) vm->SegmentCache[i] = *d;
  return 0;
}
static int dpmi_simulate_real_interrupt(U8 vector, U32 structure,
                                        int force_builtin_dos) {
  DOS_VM *vm = current();
  U32 linear;
  if (!protected_linear(vm, ES, structure, 0x32u, 0, 0, &linear)) return 0;
  U16 debug_input_ax = (U16)pm_read(vm, ES, structure + 0x1cu, 32);
  U16 debug_input_bx = (U16)pm_read(vm, ES, structure + 0x10u, 32);
  U16 debug_input_cx = (U16)pm_read(vm, ES, structure + 0x18u, 32);
  U16 debug_input_dx = (U16)pm_read(vm, ES, structure + 0x14u, 32);
  U16 debug_input_ds = (U16)pm_read(vm, ES, structure + 0x24u, 16);
  U16 debug_input_ss = (U16)pm_read(vm, ES, structure + 0x30u, 16);
  U16 debug_input_sp = (U16)pm_read(vm, ES, structure + 0x2eu, 32);
  U16 debug_input_flags = (U16)pm_read(vm, ES, structure + 0x20u, 16);
  if (vm->BootDisk && vector == 0x21u && debug_input_ax == 0x3da0u)
    KeLog("[dos-w95-dpmi-int21-open-in] structure=%08x linear=%08x vector=%04x:%04x force=%u ax=%04x ds:dx=%04x:%04x flags=%04x psp=%04x\n",
          structure, linear, rw(0, 0x84u), rw(0, 0x86u), force_builtin_dos,
          debug_input_ax, debug_input_ds, debug_input_dx,
          (U16)pm_read(vm, ES, structure + 0x20u, 16), vm->CurrentPsp);
  U32 values[8];
  /* Iteration order follows the interpreter register arrays: AX,CX,DX,BX,
   * while the DPMI structure's named fields are EAX,ECX,EDX,EBX. */
  static const U8 offsets[8] = {0x1c, 0x18, 0x14, 0x10, 0x2e, 0x08, 0x04, 0x00};
  static const U8 register_indices[8] = {AX, CX, DX, BX, SP, BP, SI, DI};
  for (U32 i = 0; i < 8; i++) values[i] = pm_read(vm, ES, structure + offsets[i], 32);
  U16 new_flags = (U16)pm_read(vm, ES, structure + 0x20, 16);
  U16 new_es = (U16)pm_read(vm, ES, structure + 0x22, 16);
  U16 new_ds = (U16)pm_read(vm, ES, structure + 0x24, 16);
  U16 new_fs = (U16)pm_read(vm, ES, structure + 0x26, 16);
  U16 new_gs = (U16)pm_read(vm, ES, structure + 0x28, 16);
  U16 new_sp = (U16)values[SP], new_ss = (U16)pm_read(vm, ES, structure + 0x30, 16);
  static U32 real_int_frame_logs;
  int trace_real_int_frame = vm->BootDisk && vector == 0x21u &&
                             real_int_frame_logs++ < 24u;
  /* A zero 16-bit SP is valid: 16-bit pushes wrap to FFFEh, as DOSBox's
   * real-mode interrupt path does. Substitute a stack only when VMM supplied
   * neither half of the client stack. */
  if (!new_ss && !new_sp) { new_ss = 0x8f00; new_sp = 0x1000; }
  if ((U32)new_ss * 16u + new_sp >= DOS_REAL_MEMORY_SIZE) return 0;
  U16 saved_regs[8], saved_segments[6], saved_flags = vm->Flags, saved_ip = vm->Ip;
  U32 saved_regs32[8], saved_eflags = vm->Eflags, saved_eip = vm->Eip;
  U32 saved_cr0 = vm->Cr0;
  BOOLEAN saved_protected = vm->ProtectedMode;
  DOS_DESCRIPTOR saved_segment_cache[6];
  U8 saved_cpl = vm->Cpl;
  U8 saved_interrupt_shadow = vm->InterruptShadow;
  U32 saved_cr2 = vm->Cr2;
  memcpy(saved_regs, vm->Registers, sizeof(saved_regs));
  memcpy(saved_regs32, vm->Registers32, sizeof(saved_regs32));
  memcpy(saved_segments, vm->Segments, sizeof(saved_segments));
  memcpy(saved_segment_cache, vm->SegmentCache, sizeof(saved_segment_cache));
  for (U32 i = 0; i < 8; i++) {
    unsigned reg = register_indices[i];
    vm->Registers32[reg] = values[i];
    vm->Registers[reg] = (U16)values[i];
  }
  vm->Registers[SP] = new_sp;
  vm->Registers32[SP] = new_sp;
  vm->Segments[ES] = new_es; vm->Segments[DS] = new_ds;
  vm->Segments[FS] = new_fs; vm->Segments[GS] = new_gs;
  vm->Segments[SS] = new_ss;
  vm->Flags = new_flags & 0x0fd5u;
  vm->Eflags = vm->Flags | 2u;
  vm->ProtectedMode = FALSE;
  vm->Cr0 &= ~1u;
  U16 saved_vector_off = 0, saved_vector_seg = 0;
  const U16 nested_return_cs = DOS_BUILTIN_SEGMENT;
  const U16 nested_return_ip = 0x0ff0u; /* outside the built-in INT stub table */
  const U32 nested_return_linear = ((U32)nested_return_cs << 4) + nested_return_ip;
  U8 saved_return_byte = vm->Memory[nested_return_linear];
  vm->Memory[nested_return_linear] = 0x90u;
  vm->Segments[CS] = nested_return_cs;
  vm->Ip = nested_return_ip;
  U16 vector_off = rw(0, (U16)(vector * 4u));
  U16 vector_seg = rw(0, (U16)(vector * 4u + 2u));
  if (trace_real_int_frame)
    KeLog("[dos-w95-real-int-frame] n=%u vec=%02x ax=%04x struct=%08x in_ss:sp=%04x:%04x use_ss:sp=%04x:%04x flags=%04x target=%04x:%04x\n",
          real_int_frame_logs, vector, debug_input_ax, structure,
          (U16)pm_read(vm, ES, structure + 0x30u, 16u),
          (U16)values[SP], new_ss, new_sp, new_flags,
          vector_seg, vector_off);
  if (force_builtin_dos || (!vector_off && !vector_seg)) {
    /* The built-in DOS bridge is the fallback when DOS has not installed a
     * guest handler.  Otherwise Exec_Int must run the IVT target, including
     * its IRET, just like DOSBox's real-mode interrupt callback. */
    saved_vector_off = rw(0, (U16)(vector * 4u));
    saved_vector_seg = rw(0, (U16)(vector * 4u + 2u));
    ww(0, (U16)(vector * 4u), 0);
    ww(0, (U16)(vector * 4u + 2u), 0);
    dos_int(vector);
  } else {
    /* Software INT frame layout at the new stack top: IP, CS, FLAGS. */
    vm->Registers[SP] = (U16)(vm->Registers[SP] - 2u);
    ww(vm->Segments[SS], vm->Registers[SP], vm->Flags);
    vm->Registers[SP] = (U16)(vm->Registers[SP] - 2u);
    ww(vm->Segments[SS], vm->Registers[SP], vm->Segments[CS]);
    vm->Registers[SP] = (U16)(vm->Registers[SP] - 2u);
    ww(vm->Segments[SS], vm->Registers[SP], vm->Ip);
    if (trace_real_int_frame)
      KeLog("[dos-w95-real-int-pushed] ss:sp=%04x:%04x frame=%04x:%04x:%04x mem=%02x%02x%02x%02x%02x%02x\n",
            vm->Segments[SS], vm->Registers[SP], vm->Ip,
            vm->Segments[CS], vm->Flags,
            rb(vm->Segments[SS], vm->Registers[SP]),
            rb(vm->Segments[SS], (U16)(vm->Registers[SP] + 1u)),
            rb(vm->Segments[SS], (U16)(vm->Registers[SP] + 2u)),
            rb(vm->Segments[SS], (U16)(vm->Registers[SP] + 3u)),
            rb(vm->Segments[SS], (U16)(vm->Registers[SP] + 4u)),
            rb(vm->Segments[SS], (U16)(vm->Registers[SP] + 5u)));
    vm->Flags &= (U16)~0x0300u; /* clear TF and IF */
    vm->Eflags = (vm->Eflags & 0xffff0000u) | vm->Flags;
    vm->Segments[CS] = vector_seg;
    vm->Ip = vector_off;
  }
  U32 nested_steps = 0;
  while (vm->Running && nested_steps < 100000u &&
         !(vm->Segments[CS] == nested_return_cs && vm->Ip == nested_return_ip)) {
    step_vm(vm);
    nested_steps++;
  }
  int nested_returned = vm->Segments[CS] == nested_return_cs &&
                        vm->Ip == nested_return_ip;
  vm->Memory[nested_return_linear] = saved_return_byte;
  if (!nested_returned) {
    if (vm->BootDisk)
      KeLog("[dos-w95-exec-int-timeout] vector=%02x input=%04x bx=%04x cx=%04x dx=%04x ds=%04x in_ss:sp=%04x:%04x in_flags=%04x cur_ss:sp=%04x:%04x cur_flags=%04x cs:ip=%04x:%04x steps=%u running=%u\n",
            vector, debug_input_ax, debug_input_bx, debug_input_cx,
            debug_input_dx, debug_input_ds, debug_input_ss, debug_input_sp,
            debug_input_flags,
            vm->Segments[SS], vm->Registers[SP], vm->Flags,
            vm->Segments[CS], vm->Ip, nested_steps, vm->Running);
    memcpy(vm->Registers, saved_regs, sizeof(saved_regs));
    memcpy(vm->Registers32, saved_regs32, sizeof(saved_regs32));
    memcpy(vm->Segments, saved_segments, sizeof(saved_segments));
    memcpy(vm->SegmentCache, saved_segment_cache, sizeof(saved_segment_cache));
    vm->Flags = saved_flags; vm->Ip = saved_ip;
    vm->Eflags = saved_eflags; vm->Eip = saved_eip; vm->Cr0 = saved_cr0;
    vm->ProtectedMode = saved_protected;
    vm->Cpl = saved_cpl;
    vm->InterruptShadow = saved_interrupt_shadow;
    vm->Cr2 = saved_cr2;
    if (force_builtin_dos) {
      ww(0, (U16)(vector * 4u), saved_vector_off);
      ww(0, (U16)(vector * 4u + 2u), saved_vector_seg);
    }
    return 0;
  }
  if (vm->BootDisk && vector == 0x21u && debug_input_ax == 0x3da0u)
    KeLog("[dos-w95-dpmi-int21-open-out] ax=%04x flags=%04x ds=%04x es=%04x ss:sp=%04x:%04x cs:ip=%04x:%04x\n",
          vm->Registers[AX], vm->Flags, vm->Segments[DS], vm->Segments[ES],
          vm->Segments[SS], vm->Registers[SP], vm->Segments[CS], vm->Ip);
  if (force_builtin_dos) {
    ww(0, (U16)(vector * 4u), saved_vector_off);
    ww(0, (U16)(vector * 4u + 2u), saved_vector_seg);
  }
  for (U32 i = 0; i < 8; i++)
    vm->Registers32[i] = (vm->Registers32[i] & 0xffff0000u) | vm->Registers[i];
  U32 result[8];
  U16 result_flags = vm->Flags, result_es = vm->Segments[ES];
  U16 result_ds = vm->Segments[DS], result_fs = vm->Segments[FS];
  U16 result_gs = vm->Segments[GS];
  for (U32 i = 0; i < 8; i++) result[i] = vm->Registers32[register_indices[i]];
  memcpy(vm->Registers, saved_regs, sizeof(saved_regs));
  memcpy(vm->Registers32, saved_regs32, sizeof(saved_regs32));
  memcpy(vm->Segments, saved_segments, sizeof(saved_segments));
  memcpy(vm->SegmentCache, saved_segment_cache, sizeof(saved_segment_cache));
  vm->Flags = saved_flags; vm->Ip = saved_ip;
  vm->Eflags = saved_eflags; vm->Eip = saved_eip; vm->Cr0 = saved_cr0;
  vm->ProtectedMode = saved_protected;
  vm->Cpl = saved_cpl;
  vm->InterruptShadow = saved_interrupt_shadow;
  vm->Cr2 = saved_cr2;
  /* DPMI 0300h returns the general registers and flags, but SS:SP, CS:IP
   * remain the caller's real-mode context. In particular, writing the
   * 32-bit SP slot at +2Eh would also overwrite the adjacent SS word. */
  for (U32 i = 0; i < 8; i++) {
    if (register_indices[i] == SP) continue;
    if (!pm_write(vm, ES, structure + offsets[i], 32, result[i])) return 0;
  }
  return pm_write(vm, ES, structure + 0x20, 16, result_flags) &&
         pm_write(vm, ES, structure + 0x22, 16, result_es) &&
         pm_write(vm, ES, structure + 0x24, 16, result_ds) &&
         pm_write(vm, ES, structure + 0x26, 16, result_fs) &&
         pm_write(vm, ES, structure + 0x28, 16, result_gs);
}

/* VMM service 0001:0084 (Exec_Int) executes an interrupt against the current
 * VM's Client_Reg_Struc. The VMM call site passes its pointer in ECX; EDX is
 * an ordinary client register and is not an API argument. */
static int vmm_exec_v86_interrupt(U8 vector, U32 client_regs) {
  DOS_VM *vm = current();
  /* A null Client_Reg_Struc asks VMM to use the current client state. Leave
   * that form to the guest VMM until its implicit-state ABI is implemented. */
  if (!client_regs) return 0;
  U32 temp = pm_stack_pointer(vm);
  if (temp < 0x100u) return 0;
  temp = (temp - 0x80u) & ~3u;
  U32 client_linear = 0;
  if (!protected_linear(vm, ES, client_regs, 0x48u, 0, 0,
                        &client_linear)) return 0;

  /* VMM.INC Client_Reg_Struc has a reserved Client_Error at +20, EFLAGS at
   * +2c, ESP at +30, SS at +34, then ES/DS/FS/GS at +38/+3c/+40/+44. */
  static const U8 client_offsets[8] = {
      0x1c, 0x18, 0x14, 0x10, 0x30, 0x08, 0x04, 0x00};
  static const U8 dpmi_offsets[8] = {
      0x1c, 0x18, 0x14, 0x10, 0x2e, 0x08, 0x04, 0x00};
  U16 client_ax = (U16)pm_read(vm, ES, client_regs + 0x1cu, 16u);
  U16 client_bx = (U16)pm_read(vm, ES, client_regs + 0x10u, 16u);
  U16 client_cx = (U16)pm_read(vm, ES, client_regs + 0x18u, 16u);
  U16 client_dx = (U16)pm_read(vm, ES, client_regs + 0x14u, 16u);
  BOOLEAN trace_dos_file = vector == 0x21u &&
      ((client_ax >> 8) == 0x3du || (client_ax >> 8) == 0x3eu ||
       (client_ax >> 8) == 0x3fu);
  static U32 exec_int_file_logs;
  BOOLEAN log_dos_file = vm->BootDisk && trace_dos_file &&
                         exec_int_file_logs++ < 128u;
  if (log_dos_file)
    KeLog("[dos-w95-exec-int-client-in] #%u ax=%04x bx=%04x cx=%04x dx=%04x ds=%04x client=%08x\n",
          exec_int_file_logs, client_ax, client_bx, client_cx, client_dx,
          (U16)pm_read(vm, ES, client_regs + 0x3cu, 16u), client_regs);
  for (U32 i = 0; i < 8u; i++)
    if (!pm_write(vm, ES, temp + dpmi_offsets[i], 32,
                  pm_read(vm, ES, client_regs + client_offsets[i], 32)))
      return 0;
  if (!pm_write(vm, ES, temp + 0x20u, 16,
                pm_read(vm, ES, client_regs + 0x2cu, 16)) ||
      !pm_write(vm, ES, temp + 0x22u, 16,
                pm_read(vm, ES, client_regs + 0x38u, 16)) ||
      !pm_write(vm, ES, temp + 0x24u, 16,
                pm_read(vm, ES, client_regs + 0x3cu, 16)) ||
      !pm_write(vm, ES, temp + 0x26u, 16,
                pm_read(vm, ES, client_regs + 0x40u, 16)) ||
      !pm_write(vm, ES, temp + 0x28u, 16,
                pm_read(vm, ES, client_regs + 0x44u, 16)) ||
      !pm_write(vm, ES, temp + 0x30u, 16,
                pm_read(vm, ES, client_regs + 0x34u, 16)))
    return 0;

  /* The synthetic DOS List of Lists must be used for AH=52h so its low-memory
   * data can be published through the Win9x page alias. Keep all other calls
   * on the guest IVT: DOSBox's callback stub executes the installed real-mode
   * vector, and replacing every INT 21h here incorrectly turns VMM service
   * calls such as AX=0000h into termination of the whole DOS VM. */
  U16 exec_ax = (U16)pm_read(vm, ES, temp + 0x1cu, 32);
  U8 exec_ah = (U8)(exec_ax >> 8);
  int builtin_dos = vector == 0x21u &&
      (exec_ah == 0x52u || exec_ah == 0x3du || exec_ah == 0x3eu ||
       exec_ah == 0x3fu || exec_ah == 0x40u || exec_ah == 0x42u);
  if (!dpmi_simulate_real_interrupt(
          vector, temp, builtin_dos))
    return 0;

  if (log_dos_file)
    KeLog("[dos-w95-exec-int-client-out] #%u ax=%04x bx=%04x cx=%04x dx=%04x ds=%04x flags=%04x\n",
          exec_int_file_logs,
          (U16)pm_read(vm, ES, temp + 0x1cu, 16u),
          (U16)pm_read(vm, ES, temp + 0x10u, 16u),
          (U16)pm_read(vm, ES, temp + 0x18u, 16u),
          (U16)pm_read(vm, ES, temp + 0x14u, 16u),
          (U16)pm_read(vm, ES, temp + 0x24u, 16u),
          (U16)pm_read(vm, ES, temp + 0x20u, 16u));

  for (U32 i = 0; i < 8u; i++)
    if (i != 4u &&
        !pm_write(vm, ES, client_regs + client_offsets[i], 32,
                  pm_read(vm, ES, temp + dpmi_offsets[i], 32)))
      return 0;
  return pm_write(vm, ES, client_regs + 0x2cu, 16,
                   pm_read(vm, ES, temp + 0x20u, 16)) &&
         pm_write(vm, ES, client_regs + 0x30u, 32,
                   pm_read(vm, ES, temp + 0x2eu, 16)) &&
         pm_write(vm, ES, client_regs + 0x34u, 16,
                   pm_read(vm, ES, temp + 0x30u, 16)) &&
         pm_write(vm, ES, client_regs + 0x38u, 16,
                   pm_read(vm, ES, temp + 0x22u, 16)) &&
         pm_write(vm, ES, client_regs + 0x3cu, 16,
                   pm_read(vm, ES, temp + 0x24u, 16)) &&
         pm_write(vm, ES, client_regs + 0x40u, 16,
                   pm_read(vm, ES, temp + 0x26u, 16)) &&
         pm_write(vm, ES, client_regs + 0x44u, 16,
                   pm_read(vm, ES, temp + 0x28u, 16));
}

static void vmm_release_dos_block(U16 segment) {
  DOS_VM *vm = current();
  for (U32 i = 0; i < DOS_MAX_BLOCKS; i++) {
    if (vm->Blocks[i].Used && vm->Blocks[i].Segment == segment) {
      vm->Blocks[i].Used = FALSE;
      DosUpdateMemoryControlBlocks(vm);
      return;
    }
  }
}

static int vmm_copy_protected(U32 selector_index, U32 offset, U8 *buffer,
                              U32 length, int to_protected) {
  DOS_VM *vm = current();
  for (U32 i = 0; i < length; i++) {
    U32 linear;
    if (!protected_linear(vm, selector_index, offset + i, 1u,
                          to_protected, 0, &linear)) return 0;
    if (to_protected) {
      if (!pm_write(vm, selector_index, offset + i, 8u, buffer[i])) return 0;
    } else {
      buffer[i] = (U8)pm_read(vm, selector_index, offset + i, 8u);
    }
  }
  return 1;
}

/* VMM service 0001:008f executes a software interrupt for a protected-mode
 * caller. Its pointers are protected-mode linear addresses, not real-mode
 * segment offsets. Marshal DOS file names and transfer buffers through DOS
 * memory, invoke the normal INT 21h path, then copy read data back. */
static int vmm_exec_vxd_interrupt(void) {
  DOS_VM *vm = current();
  U32 caller_sp = pm_stack_pointer(vm);
  U32 caller_eflags = vm->Eflags;
  if (caller_sp < 0x80u ||
      ((vm->SegmentCache[SS].Flags & 4u) && caller_sp > 0xfffffffbu))
    return 0;
  U16 vector = (U16)pm_read(vm, SS, caller_sp, 16u);
  if (vector > 0xffu) return 0;
  U32 frame = (caller_sp - 0x80u) & ~3u;
  U16 old_es = vm->Segments[ES];
  DOS_DESCRIPTOR old_es_cache = vm->SegmentCache[ES];
  U32 ah = (vm->Registers32[AX] >> 8) & 0xffu;
  U32 pm_dx = vm->Registers32[DX], pm_di = vm->Registers32[DI];
  U32 io_count = (U16)vm->Registers32[CX];
  static U32 exec_vxd_int_trace;
  int trace_call = vm->BootDisk &&
      (exec_vxd_int_trace++ < 96u ||
       (vector == 0x21u && (ah == 0x3du || ah == 0x3eu ||
                            ah == 0x3fu || ah == 0x42u)));
  if (trace_call)
    KeLog("[dos-w95-exec-vxd-int-in] vector=%02x ax=%04x bx=%04x cx=%04x dx=%04x ds=%04x es=%04x flags=%08x sp=%08x\n",
          vector, (U16)vm->Registers32[AX], (U16)vm->Registers32[BX],
          (U16)vm->Registers32[CX], (U16)vm->Registers32[DX],
          vm->Segments[DS], vm->Segments[ES], caller_eflags, caller_sp);
  U16 real_ds = 0, real_dx = (U16)pm_dx;
  U16 real_es = 0, real_di = (U16)pm_di;
  U16 ds_stage = 0, es_stage = 0;
  U32 ds_stage_size = 0, es_stage_size = 0;
  U8 *scratch = NULL;
  int ds_path = ah == 0x3du || ah == 0x3cu || ah == 0x39u ||
                ah == 0x3au || ah == 0x41u || ah == 0x43u ||
                ah == 0x4bu || ah == 0x5bu;
  int ds_buffer = ah == 0x3fu || ah == 0x40u;
  int es_path = ah == 0x56u;
  if (vector == 0x21u && (ds_path || ds_buffer || es_path)) {
    U32 length = io_count;
    if (ds_path || es_path) {
      length = 0;
      U32 selector_index = ds_path ? DS : ES;
      U32 pointer = ds_path ? pm_dx : pm_di;
      while (length < 260u) {
        U32 linear;
        if (!protected_linear(vm, selector_index, pointer + length, 1u,
                              0, 0, &linear)) return 0;
        if (!(U8)pm_read(vm, selector_index, pointer + length, 8u)) break;
        length++;
      }
      if (length == 260u) return 0;
      length++;
    }
    U32 paragraphs = (length + 15u) >> 4;
    if (!paragraphs) paragraphs = 1u;
    if (paragraphs > 0x0fffu) return 0;
    U16 *stage_segment = ds_path || ds_buffer ? &ds_stage : &es_stage;
    U32 *stage_size = ds_path || ds_buffer ? &ds_stage_size : &es_stage_size;
    *stage_segment = dos_alloc((U16)paragraphs);
    if (!*stage_segment) return 0;
    *stage_size = paragraphs << 4;
    if (ds_buffer && ah == 0x40u) {
      scratch = (U8 *)(UINT_PTR)vm->Memory + ((U32)*stage_segment << 4);
      if (!vmm_copy_protected(DS, pm_dx, scratch, length, 0)) goto stage_fail;
    } else if (ds_path || es_path) {
      U32 pointer = ds_path ? pm_dx : pm_di;
      U32 selector_index = ds_path ? DS : ES;
      scratch = (U8 *)(UINT_PTR)vm->Memory + ((U32)*stage_segment << 4);
      for (U32 i = 0; i < length; i++)
        scratch[i] = (U8)pm_read(vm, selector_index, pointer + i, 8u);
    }
    if (ds_path || ds_buffer) {
      real_ds = *stage_segment;
      real_dx = 0;
    } else {
      real_es = *stage_segment;
      real_di = 0;
    }
  }

  vm->Segments[ES] = vm->Segments[SS];
  vm->SegmentCache[ES] = vm->SegmentCache[SS];

  static const U8 frame_offsets[8] =
      {0x1c, 0x18, 0x14, 0x10, 0x2e, 0x08, 0x04, 0x00};
  static const U8 register_indices[8] = {AX, CX, DX, BX, SP, BP, SI, DI};
  for (U32 i = 0; i < 8u; i++) {
    U32 value = vm->Registers32[register_indices[i]];
    if (i == 2u) value = (value & 0xffff0000u) | real_dx;
    if (i == 4u) value = 0xfffeu;
    if (i == 7u) value = (value & 0xffff0000u) | real_di;
    if (!pm_write(vm, ES, frame + frame_offsets[i], 32u, value)) goto fail;
  }
  if (!pm_write(vm, ES, frame + 0x20u, 16u, (U16)vm->Eflags) ||
      !pm_write(vm, ES, frame + 0x22u, 16u, real_es) ||
      !pm_write(vm, ES, frame + 0x24u, 16u, real_ds) ||
      !pm_write(vm, ES, frame + 0x26u, 16u, 0u) ||
      !pm_write(vm, ES, frame + 0x28u, 16u, 0u) ||
      !pm_write(vm, ES, frame + 0x30u, 16u, 0x0e00u)) goto fail;
  /* Preserve the boot disk's guest DOS for non-host-backed paths and handles.
   * dos_int_dispatch already intercepts files present on host C:; forcing the
   * built-in handler here loses DOS 7 handles returned for WINDOWS\*.VXD. */
  if (!dpmi_simulate_real_interrupt((U8)vector, frame, 0)) goto fail;

  if (ds_buffer && ah == 0x3fu && ds_stage) {
    U32 done = (U16)pm_read(vm, SS, frame + 0x1cu, 32u);
    if (done > io_count) done = io_count;
    scratch = (U8 *)(UINT_PTR)vm->Memory + ((U32)ds_stage << 4);
    if (!vmm_copy_protected(DS, pm_dx, scratch, done, 1)) goto fail;
  }

  for (U32 i = 0; i < 8u; i++)
    if (i != 4u)
      vm->Registers32[register_indices[i]] =
          (vm->Registers32[register_indices[i]] & 0xffff0000u) |
          (U16)pm_read(vm, SS, frame + frame_offsets[i], 32u);
  vm->Eflags = (vm->Eflags & 0xffff0000u) |
                ((U16)pm_read(vm, SS, frame + 0x20u, 16u) & 0x08d5u) |
                ((U16)caller_eflags & (U16)~0x08d5u) | 2u;
  /* VMM.INC specifies that Exec_VxD_Int consumes its DWORD interrupt number
   * from the protected caller's stack.  The INT 20h service word is skipped
   * by the caller, but this separate argument belongs to this API. */
  pm_set_stack_pointer(vm, caller_sp + 4u);
  vm->Segments[ES] = old_es;
  vm->SegmentCache[ES] = old_es_cache;
  if (ds_stage) vmm_release_dos_block(ds_stage);
  if (es_stage) vmm_release_dos_block(es_stage);
  if (trace_call)
    KeLog("[dos-w95-exec-vxd-int-out] vector=%02x ax=%04x bx=%04x cx=%04x dx=%04x flags=%08x sp=%08x\n",
          vector, (U16)vm->Registers32[AX], (U16)vm->Registers32[BX],
          (U16)vm->Registers32[CX], (U16)vm->Registers32[DX],
          vm->Eflags, pm_stack_pointer(vm));
  return 1;
fail:
  vm->Segments[ES] = old_es;
  vm->SegmentCache[ES] = old_es_cache;
stage_fail:
  if (ds_stage) vmm_release_dos_block(ds_stage);
  if (es_stage) vmm_release_dos_block(es_stage);
  return 0;
}

static PM_MOD pm_decode(DOS_VM *vm, int segment_override, int address32) {
  PM_MOD m = {0};
  U8 x = (U8)protected_fetch(vm, 1);
  m.mod = x >> 6;
  m.reg = (x >> 3) & 7;
  m.rm = x & 7;
  m.is_reg = m.mod == 3;
  m.segment = DS;
  if (m.is_reg)
    return m;
  if (address32) {
    U32 base = 0, index = 0;
    int has_base = 1, uses_stack = 0;
    if (m.rm == 4) {
      U8 sib = (U8)protected_fetch(vm, 1);
      unsigned scale = sib >> 6, idx = (sib >> 3) & 7, b = sib & 7;
      if (idx != 4)
        index = vm->Registers32[idx] << scale;
      if (m.mod == 0 && b == 5)
        has_base = 0;
      else {
        base = vm->Registers32[b];
        uses_stack = b == SP || b == BP;
        m.uses_sp = b == SP;
      }
    } else if (m.mod == 0 && m.rm == 5)
      has_base = 0;
    else {
      base = vm->Registers32[m.rm];
      uses_stack = m.rm == BP || m.rm == SP;
    }
    if (!has_base)
      base = protected_fetch(vm, 4);
    if (m.mod == 1)
      base += (U32)(INT32)(signed char)protected_fetch(vm, 1);
    else if (m.mod == 2)
      base += protected_fetch(vm, 4);
    m.offset = base + index;
    if (uses_stack)
      m.segment = SS;
  } else {
    U16 base = 0;
    int uses_bp = 0;
    switch (m.rm) {
    case 0: base = vm->Registers[BX] + vm->Registers[SI]; break;
    case 1: base = vm->Registers[BX] + vm->Registers[DI]; break;
    case 2: base = vm->Registers[BP] + vm->Registers[SI]; uses_bp = 1; break;
    case 3: base = vm->Registers[BP] + vm->Registers[DI]; uses_bp = 1; break;
    case 4: base = vm->Registers[SI]; break;
    case 5: base = vm->Registers[DI]; break;
    case 6:
      if (m.mod == 0) base = (U16)protected_fetch(vm, 2);
      else { base = vm->Registers[BP]; uses_bp = 1; }
      break;
    default: base = vm->Registers[BX]; break;
    }
    if (m.mod == 1)
      base += (U16)(INT16)(signed char)protected_fetch(vm, 1);
    else if (m.mod == 2)
      base += (U16)protected_fetch(vm, 2);
    m.offset = base;
    if (uses_bp)
      m.segment = SS;
  }
  if (segment_override >= 0)
    m.segment = (U8)segment_override;
  return m;
}
/* Short inline path for the overwhelmingly common DOS/4GW operand: a
 * present flat 4-GiB segment addressing ordinary VM RAM. Keep descriptor
 * rights and arena bounds checks here; unusual segments and VGA still fall
 * through to the full checked accessors below. */
static __attribute__((always_inline)) inline int pm_flat_operand_linear(
    DOS_VM *vm, unsigned segment, U32 offset, unsigned width, int write_access,
    U32 *linear) {
  if (segment >= 6 || (width != 8 && width != 16 && width != 32)) return 0;
  DOS_DESCRIPTOR *d = &vm->SegmentCache[segment];
  if (!d->Valid || !(d->Access & 0x80u) || d->Base != 0 ||
      d->Limit != 0xffffffffu)
    return 0;
  U8 type = d->Access & 0x0fu;
  int executable = !!(type & 8u);
  if ((type & 4u) ||
      (write_access ? (executable || !(type & 2u))
                    : (executable && !(type & 2u))))
    return 0;
  U32 size = width / 8u;
  if ((vm->Cr0 & 0x80000000u) || offset >= MEM_SIZE || size > MEM_SIZE - offset) return 0;
  *linear = offset;
  return 1;
}
static inline U32 pm_read_rm(DOS_VM *vm, PM_MOD m, unsigned width) {
  if (m.is_reg) return pm_register(vm, m.rm, width);
  U32 linear, size = width / 8u;
  U32 guest_linear = vm->SegmentCache[m.segment].Base + m.offset;
  if (__builtin_expect(
          pm_flat_operand_linear(vm, m.segment, m.offset, width, 0, &linear), 1) &&
      __builtin_expect(
          (linear + size <= 0xa0000u || linear >= 0xb0000u ||
           (linear >= 0xa0000u && linear + size <= 0xb0000u &&
            vm->VideoDisplayMode == 0x13u && (vm->VgaSequencer[4] & 8u))), 1)) {
    U32 value = dos_guest_load(vm->Memory + linear, size);
    if (vm->BootDisk && guest_linear == 0xc000d5fcu && size == 4u) {
      static U32 target_reads;
      if (target_reads++ < 64u)
        KeLog("[dos-w95-loadhi-fast-read] step=%08x at=%04x:%08x seg=%04x off=%08x linear=%08x physical=%08x value=%08x cr3=%08x cr0=%08x\n",
              vm->Steps, vm->Segments[CS], vm->CurrentInstructionIp,
              vm->Segments[m.segment], m.offset, guest_linear, linear,
              value, vm->Cr3, vm->Cr0);
    }
    return value;
  }
  return pm_read(vm, m.segment, m.offset, width);
}
static inline int pm_write_rm(DOS_VM *vm, PM_MOD m, unsigned width, U32 value) {
  if (m.is_reg) {
    pm_set_register(vm, m.rm, width, value);
    return 1;
  }
  U32 linear, size = width / 8u;
  if (__builtin_expect(
          pm_flat_operand_linear(vm, m.segment, m.offset, width, 1, &linear), 1) &&
      __builtin_expect(
          (linear + size <= 0xa0000u || linear >= 0xb0000u ||
           (linear >= 0xa0000u && linear + size <= 0xb0000u &&
            vm->VideoDisplayMode == 0x13u && (vm->VgaSequencer[4] & 8u))), 1)) {
    dos_log_vmm_state_write(vm, linear, width, value);
    if ((linear >= 0xa0000u && linear + size <= 0xb0000u) ||
        (vm->VideoDisplayMode <= 6u &&
         linear < 0xc0000u && linear + size > 0xb8000u))
      vm->VideoDirty = TRUE;
    dos_guest_store(vm->Memory + linear, size, value);
    return 1;
  }
  return pm_write(vm, m.segment, m.offset, width, value);
}
static int pm_load_segment(DOS_VM *vm, unsigned index, U16 selector) {
  if (vm->PendingException) return 0;
  if (!load_segment(index, selector)) {
    if (vm->PendingException) return 0;
    U32 debug_base = selector & 4u ? vm->LdtCache.Base : vm->Gdtr.Base;
    U32 at = debug_base + (selector & 0xfff8u);
    KeLog("[gdt] base=%08x limit=%04x desc=%08x %08x\n", debug_base, selector & 4u ? vm->LdtCache.Limit : vm->Gdtr.Limit,
      at < MEM_SIZE-8 ? *(U32 *)(vm->Memory+at) : 0,
      at < MEM_SIZE-8 ? *(U32 *)(vm->Memory+at+4) : 0);
    KeLog("[dos] protected segment load failed CS=%04x EIP=%08x op=%02x at %08x register=%u selector=%04x SP=%08x\n",
          vm->Segments[CS], vm->Eip, vm->CurrentOpcode,
          vm->CurrentInstructionIp, index, selector,
          pm_stack_pointer(vm));
    U8 vector = 13;
    U32 table_base = selector & 4u ? vm->LdtCache.Base : vm->Gdtr.Base;
    U32 table_limit = selector & 4u ? vm->LdtCache.Limit : vm->Gdtr.Limit;
    U32 slot = selector & 0xfff8u;
    if (slot && slot + 7u <= table_limit && table_base <= MEM_SIZE - slot - 8u) {
      U8 access = vm->Memory[table_base + slot + 5u];
      if ((access & 0x90u) == 0x10u) vector = index == SS ? 12 : 11;
    }
    DOS_DESCRIPTOR raw_descriptor = {0};
    int raw_valid = read_descriptor_raw(selector, &raw_descriptor);
    if (vm->BootDisk && vm->Segments[CS] == 0x0117u &&
        vm->CurrentInstructionIp >= 0x00006800u &&
        vm->CurrentInstructionIp <= 0x00006840u)
      KeLog("[dos-w95-segment-debug] selector=%04x raw-valid=%u base=%08x limit=%08x access=%02x cpl=%u dpl=%u rpl=%u ldt=%08x:%04x\n",
          selector, raw_valid, raw_descriptor.Base, raw_descriptor.Limit,
          raw_descriptor.Access, vm->Cpl,
          (raw_descriptor.Access >> 5) & 3u, selector & 3u,
          vm->LdtCache.Base, vm->LdtCache.Limit);
    if (!queue_protected_fault(vm, vector, selector & 0xfffcu))
      fail("DOSVM: protected segment selector fault\r\n");
    return 0;
  }
  if (index == SS) {
    /* MOV SS/POP SS/LSS block maskable interrupts through the next
     * instruction while the caller installs the matching stack pointer. */
    vm->InterruptShadow = 1;
  }
  return 1;
}
static U32 pm_alu(DOS_VM *vm, unsigned operation, U32 a, U32 b, unsigned width) {
  U32 mask = width == 8 ? 0xffu : width == 16 ? 0xffffu : 0xffffffffu;
  U32 sign = width == 8 ? 0x80u : width == 16 ? 0x8000u : 0x80000000u;
  U64 wide_result;
  U32 result, old_cf = vm->Eflags & CF;
  U32 f = vm->Eflags & ~(CF | ZF | SF | OF | AF | 4u);
  if (operation == 0 || operation == 2) {
    wide_result = (U64)(a & mask) + (b & mask) +
                  (operation == 2 ? !!old_cf : 0);
    result = (U32)wide_result & mask;
    if (wide_result > mask) f |= CF;
    if ((~(a ^ b) & (a ^ result) & sign)) f |= OF;
    if ((a ^ b ^ result) & 0x10u) f |= AF;
  } else if (operation == 5 || operation == 7 || operation == 3) {
    U32 borrow = operation == 3 ? !!old_cf : 0;
    result = (a - b - borrow) & mask;
    if ((U64)(a & mask) < (U64)(b & mask) + borrow) f |= CF;
    if (((a ^ b) & (a ^ result) & sign)) f |= OF;
    if ((a ^ b ^ result) & 0x10u) f |= AF;
  } else if (operation == 4)
    result = (a & b) & mask;
  else if (operation == 1)
    result = (a | b) & mask;
  else
    result = (a ^ b) & mask;
  if (!result) f |= ZF;
  if (result & sign) f |= SF;
  if (parity((U8)result)) f |= 4u;
  vm->Eflags = f | 2u;
  vm->Flags = (U16)vm->Eflags;
  return result;
}
static U32 pm_shift(DOS_VM *vm, unsigned kind, U32 value, U32 count, unsigned width) {
  U32 mask = width == 8 ? 0xffu : width == 16 ? 0xffffu : 0xffffffffu;
  U32 sign = width == 8 ? 0x80u : width == 16 ? 0x8000u : 0x80000000u;
  U32 original = value & mask, carry = 0;
  count &= 31u;
  if (!count) return original;
  for (U32 i = 0; i < count; i++) {
    if (kind == 0 || kind == 2) {
      carry = !!(value & sign);
      value = ((value << 1) | (kind == 2 ? !!(vm->Eflags & CF) : carry)) & mask;
    } else if (kind == 1 || kind == 3) {
      carry = value & 1u;
      U32 incoming = kind == 1 ? carry : !!(vm->Eflags & CF);
      value = (value >> 1) | (incoming ? sign : 0);
    } else if (kind == 4 || kind == 6) {
      carry = !!(value & sign);
      value = (value << 1) & mask;
    } else if (kind == 5) {
      carry = value & 1u;
      value >>= 1;
    } else {
      carry = value & 1u;
      value = (value >> 1) | (value & sign);
    }
    vm->Eflags = (vm->Eflags & ~CF) | (carry ? CF : 0);
  }
  if (kind >= 4) {
    vm->Eflags &= ~(ZF | SF | 4u);
    if (!(value & mask)) vm->Eflags |= ZF;
    if (value & sign) vm->Eflags |= SF;
    if (parity((U8)value)) vm->Eflags |= 4u;
  }
  if (count == 1) {
    vm->Eflags &= ~OF;
    if (kind == 0 || kind == 2 || kind == 4 || kind == 6)
      vm->Eflags |= (!!(value & sign) != !!carry) ? OF : 0;
    else if (kind == 5 && (original & sign))
      vm->Eflags |= OF;
    else if ((kind == 1 || kind == 3) &&
             (!!(value & sign) != !!(value & (sign >> 1))))
      vm->Eflags |= OF;
  }
  vm->Flags = (U16)vm->Eflags;
  return value & mask;
}
static U32 pm_stack_pointer(DOS_VM *vm) {
  return (vm->SegmentCache[SS].Flags & 4u)
             ? vm->Registers32[SP] : vm->Registers[SP];
}
static void pm_set_stack_pointer(DOS_VM *vm, U32 value) {
  if (vm->SegmentCache[SS].Flags & 4u)
    vm->Registers32[SP] = value;
  else
    vm->Registers32[SP] = (vm->Registers32[SP] & 0xffff0000u) | (U16)value;
  vm->Registers[SP] = (U16)value;
}
static int pm_push(DOS_VM *vm, U32 value, unsigned width) {
  U32 sp = pm_stack_pointer(vm) - width / 8;
  if (!(vm->SegmentCache[SS].Flags & 4u)) sp = (U16)sp;
  pm_set_stack_pointer(vm, sp);
  return pm_write(vm, SS, sp, width, value);
}
static U32 pm_pop(DOS_VM *vm, unsigned width) {
  if (vm->PendingException) return 0;
  U32 sp = pm_stack_pointer(vm);
  U32 value = pm_read(vm, SS, sp, width);
  if (!vm->Running || vm->PendingException) return 0;
  pm_set_stack_pointer(vm, sp + width / 8);
  return value;
}
static void pm_set_near_ip(DOS_VM *vm, U32 target, unsigned width) {
  vm->Eip = width == 16 ? (U16)target : target;
}
static void pm_set_v86_segment(DOS_VM *vm, unsigned index, U16 selector) {
  vm->Segments[index] = selector;
  vm->SegmentCache[index] = (DOS_DESCRIPTOR){
      (U32)selector << 4, 0xffffu,
      (U8)(index == CS ? 0xfbu : 0xf3u), 0, TRUE};
}

static U64 dos_read_tsc(DOS_VM *vm) {
  U32 low, high;
  __asm__ volatile ("rdtsc" : "=a"(low), "=d"(high));
  U64 now = ((U64)high << 32) | low;
  if (!vm->TscBase) vm->TscBase = now;
  /* Like DOSBox's clock-based counter, this advances across mode changes
   * and while the guest is idle. Preserve monotonicity on migration. */
  if (now >= vm->TscBase && now - vm->TscBase > vm->TscLast)
    vm->TscLast = now - vm->TscBase;
  return vm->TscLast;
}
static int pm_far_call(DOS_VM *vm, U16 selector, U32 target, unsigned width) {
  if (vm->Eflags & 0x00020000u) {
    if (target > 0xffffu) {
      if (!queue_protected_fault(vm, 13, 0))
        fail("DOSVM: virtual-8086 far-call target limit\r\n");
      return 0;
    }
    if (!pm_push(vm, vm->Segments[CS], width) || !pm_push(vm, vm->Eip, width))
      return 0;
    pm_set_v86_segment(vm, CS, selector);
    vm->Eip = target;
    return 1;
  }
  DOS_DESCRIPTOR gate;
  if (read_descriptor(selector, &gate) && !(gate.Access & 0x10u) &&
      ((gate.Access & 15u) == 4u || (gate.Access & 15u) == 12u)) {
    U8 gate_dpl = (gate.Access >> 5) & 3u;
    U32 table = selector & 4u ? vm->LdtCache.Base : vm->Gdtr.Base;
    U32 at = table + (selector & 0xfff8u);
    if (at > MEM_SIZE - 8 || gate_dpl < vm->Cpl || gate_dpl < (selector & 3u)) {
      fail("DOSVM: call gate access fault\r\n"); return 0;
    }
    const U8 *g = vm->Memory + at;
    unsigned gw = (gate.Access & 15u) == 4u ? 16u : 32u;
    U16 code_sel = word(g + 2);
    U32 code_ip = word(g) | (gw == 32u ? (U32)word(g + 6) << 16 : 0);
    DOS_DESCRIPTOR code;
    if (!read_descriptor(code_sel, &code) || (code.Access & 0x18u) != 0x18u ||
        code_ip > code.Limit) { fail("DOSVM: invalid call gate target\r\n"); return 0; }
    U8 level = (code.Access >> 5) & 3u;
    if (level > vm->Cpl) { fail("DOSVM: call gate privilege fault\r\n"); return 0; }
    U16 old_cs = vm->Segments[CS]; U32 old_ip = vm->Eip;
    if (!(code.Access & 4u) && level < vm->Cpl) {
      DOS_DESCRIPTOR tss, stack;
      U32 args[31], count = g[4] & 31u;
      /* A privilege-changing call gate saves the complete ESP register,
       * independently of the old SS stack-address size. */
      U16 old_ss = vm->Segments[SS]; U32 old_sp = vm->Registers32[SP];
      if (!read_descriptor(vm->Tr, &tss)) { fail("DOSVM: call gate needs TSS\r\n"); return 0; }
      int t32 = (tss.Access & 8u) != 0;
      U32 slot = t32 ? 4u + level * 8u : 2u + level * 4u;
      U32 tss_physical;
      if (slot + (t32 ? 6u : 4u) > tss.Limit + 1u ||
          tss.Base > 0xffffffffu - slot ||
          !dos_system_translate(vm, tss.Base + slot, t32 ? 6u : 4u, &tss_physical) ||
          tss_physical > MEM_SIZE - (t32 ? 6u : 4u)) {
        fail("DOSVM: call gate TSS limit\r\n"); return 0;
      }
      const U8 *t = vm->Memory + tss_physical;
      U32 new_sp = word(t) | (t32 ? (U32)word(t + 2) << 16 : 0);
      U16 new_ss = word(t + (t32 ? 4u : 2u));
      if (!read_descriptor(new_ss, &stack) || (stack.Access & 0x1au) != 0x12u ||
          ((stack.Access >> 5) & 3u) != level || (new_ss & 3u) != level) {
        fail("DOSVM: invalid call gate stack\r\n"); return 0;
      }
      for (U32 i = 0; i < count; i++) args[i] = pm_read(vm, SS, old_sp + i * (gw / 8u), gw);
      vm->Cpl = level; vm->Segments[SS] = new_ss; vm->SegmentCache[SS] = stack;
      pm_set_stack_pointer(vm, new_sp);
      if (!pm_push(vm, old_ss, gw) || !pm_push(vm, old_sp, gw)) return 0;
      for (U32 i = count; i; i--) if (!pm_push(vm, args[i - 1], gw)) return 0;
    }
    if (!pm_push(vm, old_cs, gw) || !pm_push(vm, old_ip, gw)) return 0;
    vm->Segments[CS] = (code_sel & ~3u) | vm->Cpl;
    vm->SegmentCache[CS] = code; vm->Eip = code_ip;
    return 1;
  }
  if (!pm_push(vm, vm->Segments[CS], width) || !pm_push(vm, vm->Eip, width)) return 0;
  if (!pm_load_segment(vm, CS, selector)) return 0;
  vm->Eip = target; return 1;
}

static int protected_interrupt(U8 vector, int software, unsigned width) {
  DOS_VM *vm = current();
  int from_v86 = !!(vm->Eflags & 0x00020000u);
  /* A software INT executed in VM86 with IOPL<3 raises #GP before the IDT
   * lookup. Windows' VMM uses that fault to virtualize DOS interrupts. */
  if (software && from_v86 && ((vm->Eflags >> 12) & 3u) < 3u) {
    if (!queue_protected_fault(vm, 13u, 0u))
      fail("DOSVM: virtual-8086 software interrupt privilege fault\r\n");
    return 1;
  }
  if (vm->BootDisk && vector == 6u) dos_trace_vmm_ud = 1;
  if (vm->BootDisk && software && vector == 0x20u) {
    U32 service = 0, physical;
    if (dos_debug_translate(vm, vm->SegmentCache[CS].Base + vm->Eip,
                                 4u, &physical) &&
        physical <= MEM_SIZE - 4u)
      service = dos_guest_load(vm->Memory + physical, 4u);
    dos_trace_vmm_ud = 1;
    if (vm->CurrentInstructionIp == 0xc0360b56u)
      dos_watch_getddb_return = 1;
    KeLog("[dos-w95-vxdcall] at=%04x:%08x return=%08x service=%08x cr3=%08x cpl=%u flags=%08x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x\n",
          vm->Segments[CS], vm->CurrentInstructionIp, vm->Eip, service,
          vm->Cr3, vm->Cpl, vm->Eflags, vm->Registers32[AX],
          vm->Registers32[BX], vm->Registers32[CX], vm->Registers32[DX],
          vm->Registers32[SI], vm->Registers32[DI]);
  }
  /* A booted Windows VMM handles INT 20h through its own IDT, including
   * Exec_Int and the transition to its current V86 client. */
  if (!vm->BootDisk && software && vector == 0x20u && vm->Cpl == 0u) {
    U32 service_physical = 0;
    U32 service = 0xffffffffu;
    if (dos_page_translate_range(vm, vm->SegmentCache[CS].Base + vm->Eip,
                                 4u, 0, 1, &service_physical) &&
        service_physical <= MEM_SIZE - 4u)
      service = dos_guest_load(vm->Memory + service_physical, 4u);
    if (service == 0x0001008fu) {
      U16 interrupt = (U16)pm_read(vm, SS, pm_stack_pointer(vm), 16u);
      if (interrupt <= 0xffu && vmm_exec_vxd_interrupt()) {
        vm->Eip += 4u;
        if (vm->BootDisk) {
          static U32 exec_vxd_int_logs;
          if (exec_vxd_int_logs++ < 64u)
            KeLog("[dos-w95-exec-vxd-int] vector=%02x ax=%04x bx=%04x cx=%04x dx=%04x flags=%04x\n",
                  interrupt, (U16)vm->Registers32[AX],
                  (U16)vm->Registers32[BX], (U16)vm->Registers32[CX],
                  (U16)vm->Registers32[DX], (U16)vm->Eflags);
        }
        return 1;
      }
    }
    if (service == 0x00010084u) {
      U8 int_vector = (U8)vm->Registers32[AX];
      /* VMM's Exec_Int call sites use ECX for the Client_Reg_Struc in the
       * VMM-internal path. The DOS startup path still has EBP as its pointer
       * and uses ECX for a small scalar; reject those non-linear values. */
      U32 client = vm->Registers32[CX];
      if (client < 0x10000u) client = vm->Registers32[BP];
      U16 client_ax = (U16)pm_read(vm, ES, client + 0x1cu, 32u);
      U16 client_dx = (U16)pm_read(vm, ES, client + 0x14u, 32u);
      U16 client_flags = (U16)pm_read(vm, ES, client + 0x2cu, 16u);
      if (vmm_exec_v86_interrupt(int_vector, client)) {
        vm->Eip += 4u;
        if (vm->BootDisk) {
          static U32 exec_int_logs;
          if (exec_int_logs++ < 32u)
            KeLog("[dos-w95-exec-int] vector=%02x crs=%08x before=%04x/%04x/%04x after=%04x/%04x/%04x\n",
                  int_vector, client, client_ax, client_dx, client_flags,
                  (U16)pm_read(vm, ES, client + 0x1cu, 32u),
                  (U16)pm_read(vm, ES, client + 0x10u, 32u),
                  (U16)pm_read(vm, ES, client + 0x2cu, 16u));
        }
        return 1;
      }
    }
  }
  if (vector == 0x31 && software && vm->DpmiHostSelector) {
    dpmi_interrupt();
    return 1;
  }
  /* Route the INT 33h reset/install check to the emulated DOS mouse driver
   * when the protected-mode client has no replacement vector. */
  if (software && vector == 0x33 && vm->DpmiHostSelector && !vm->DpmiPmVectorSelector[vector]) {
    U16 function = (U16)r32[AX];
    if (function == 0 || function == 0x21) {
      DosMouseInitialize(vm);
      pm_set_register(vm, AX, 16, 0xffff);
      pm_set_register(vm, BX, 16, 3);
    }
    return 1;
  }
  if (vm->DpmiPmVectorSelector[vector]) {
    U16 selector = vm->DpmiPmVectorSelector[vector];
    U32 target = vm->DpmiPmVectorOffset[vector];
    U32 old_flags = vm->Eflags;
    U16 old_cs = seg[CS];
    U32 old_ip = vm->Eip;
    unsigned frame_width = vm->DpmiClient32 ? 32 : 16;
    if (!pm_push(vm, old_flags, frame_width) || !pm_push(vm, old_cs, frame_width) ||
        !pm_push(vm, old_ip, frame_width) || !pm_load_segment(vm, CS, selector))
      return 0;
    vm->Eip = target;
    vm->Eflags &= ~(0x100u | 0x200u | 0x4000u);
    vm->Flags = (U16)vm->Eflags;
    return 1;
  }
  U32 displacement = (U32)vector * 8u;
  if (vm->Idtr.Base > 0xffffffffu - displacement) {
    fail("DOSVM: protected interrupt vector address overflow\r\n");
    return 0;
  }
  U32 entry = vm->Idtr.Base + displacement;
  U32 physical;
  if (displacement + 7u > vm->Idtr.Limit ||
      !dos_system_translate(vm, entry, 8, &physical) ||
      physical > MEM_SIZE - 8) {
    fail("DOSVM: protected interrupt vector is outside IDT\r\n");
    return 0;
  }
  const U8 *gate = vm->Memory + physical;
  U8 access = gate[5];
  U8 type = access & 0x1fu;
  U8 dpl = (access >> 5) & 3u;
  if (!(access & 0x80u) || (type != 0x0eu && type != 0x0fu &&
                             type != 0x06u && type != 0x07u)) {
    fail("DOSVM: invalid protected interrupt gate\r\n");
    return 0;
  }
  if (software && (current()->Cpl) > dpl) {
    if (!queue_protected_fault(vm, 13u, (U16)(vector * 8u + 2u)))
      fail("DOSVM: protected interrupt privilege fault\r\n");
    return 0;
  }
  U16 selector = (U16)gate[2] | ((U16)gate[3] << 8);
  U32 target = (U32)gate[0] | ((U32)gate[1] << 8);
  if (type == 0x0eu || type == 0x0fu)
    target |= (U32)gate[6] << 16 | (U32)gate[7] << 24;
  width = (type == 0x06u || type == 0x07u) ? 16u : 32u;
  DOS_DESCRIPTOR code;
  if (!read_descriptor(selector, &code) || (code.Access & 0x18u) != 0x18u) {
    fail("DOSVM: invalid interrupt code selector\r\n"); return 0;
  }
  U8 level = (code.Access >> 5) & 3u;
  if (vm->BootDisk && (vector == 6u || vector == 7u || vector == 11u ||
                       vector == 13u || vector == 14u)) {
    static U32 exception_gate_logs;
    if (exception_gate_logs++ < 48u)
      KeLog("[dos-exception-gate] vector=%u from=%04x:%08x cpl=%u v86=%u to=%04x:%08x dpl=%u sp=%08x cr2=%08x error=%04x idtr=%08x/%04x gate=%02x%02x%02x%02x%02x%02x%02x%02x\n",
            vector, vm->Segments[CS], vm->Eip, vm->Cpl, (unsigned)from_v86,
            selector, target, level, pm_stack_pointer(vm), vm->Cr2,
            vm->PendingExceptionError, vm->Idtr.Base, vm->Idtr.Limit,
            gate[0], gate[1], gate[2], gate[3], gate[4], gate[5], gate[6], gate[7]);
  }
  if (vm->BootDisk && vector == 7u)
    KeLog("[dos-w95-nm-gate] from=%04x:%08x cpl=%u gate=%02x%02x%02x%02x%02x%02x%02x%02x target=%04x:%08x cr0=%08x ldtr=%04x ldt=%08x:%04x code-access=%02x code-limit=%08x\n",
          vm->Segments[CS], vm->CurrentInstructionIp, vm->Cpl,
          gate[0], gate[1], gate[2], gate[3], gate[4], gate[5], gate[6], gate[7],
          selector, target, vm->Cr0, vm->Ldtr, vm->LdtCache.Base,
          vm->LdtCache.Limit, code.Access, code.Limit);
  if (!(code.Access & 4u) && level < vm->Cpl) {
    DOS_DESCRIPTOR tss, stack;
    if (!read_descriptor(vm->Tr, &tss)) { fail("DOSVM: interrupt needs TSS\r\n"); return 0; }
    int t32 = (tss.Access & 8u) != 0;
    U32 slot = t32 ? 4u + level * 8u : 2u + level * 4u;
    U32 tss_physical;
    if (slot + (t32 ? 6u : 4u) > tss.Limit + 1u ||
        tss.Base > 0xffffffffu - slot ||
        !dos_system_translate(vm, tss.Base + slot, t32 ? 6u : 4u, &tss_physical) ||
        tss_physical > MEM_SIZE - (t32 ? 6u : 4u)) {
      fail("DOSVM: interrupt TSS limit\r\n"); return 0;
    }
    const U8 *t = vm->Memory + tss_physical;
    U32 new_sp = word(t) | (t32 ? (U32)word(t + 2) << 16 : 0);
    U16 new_ss = word(t + (t32 ? 4u : 2u));
    if (!read_descriptor(new_ss, &stack) || (stack.Access & 0x1au) != 0x12u ||
        ((stack.Access >> 5) & 3u) != level || (new_ss & 3u) != level) {
      fail("DOSVM: invalid interrupt stack\r\n"); return 0;
    }
    /* The privilege-transition frame stores the interrupted ESP register,
     * even when the old SS uses a 16-bit stack. DOSBox keeps this full value
     * before switching to the TSS stack; pm_stack_pointer() intentionally
     * masks it for ordinary accesses through a 16-bit SS. */
    U16 old_ss = seg[SS]; U32 old_sp = vm->Registers32[SP];
    if (from_v86 && new_sp >= 4u)
      (void)dos_prepare_tss_stack_page(vm, new_sp - 4u);
    vm->Cpl = level; seg[SS] = new_ss; vm->SegmentCache[SS] = stack;
    pm_set_stack_pointer(vm, new_sp);
    if (from_v86 &&
        (!pm_push(vm, vm->Segments[GS], width) ||
         !pm_push(vm, vm->Segments[FS], width) ||
         !pm_push(vm, vm->Segments[DS], width) ||
         !pm_push(vm, vm->Segments[ES], width))) return 0;
    /* A V86-to-ring-0 interrupt saves ES/DS/FS/GS in the outer frame, then
     * makes those segment registers unusable before entering the handler.
     * DOSBox follows this hardware behavior explicitly. Leaving the V86
     * caches live lets VMM code accidentally address the interrupted VM. */
    if (from_v86) {
      const unsigned data_segments[] = {ES, DS, FS, GS};
      for (unsigned i = 0; i < sizeof(data_segments) / sizeof(data_segments[0]); i++) {
        unsigned index = data_segments[i];
        vm->Segments[index] = 0;
        memset(&vm->SegmentCache[index], 0, sizeof(vm->SegmentCache[index]));
      }
    }
    /* DOSBox's CPU_Interrupt builds the V86 return frame in this order; IRET
     * consumes the old ESP/SS pair before ES/DS/FS/GS. */
    if (!pm_push(vm, old_ss, width) || !pm_push(vm, old_sp, width)) return 0;
  } else if (!(code.Access & 4u) && level != vm->Cpl) {
    fail("DOSVM: invalid interrupt privilege level\r\n"); return 0;
  }
  selector = (selector & ~3u) | vm->Cpl;
  U32 old_flags = vm->Eflags;
  U16 old_cs = seg[CS];
  U32 old_ip = vm->Eip;
  if (!pm_push(vm, old_flags, width) || !pm_push(vm, old_cs, width) ||
      !pm_push(vm, old_ip, width) || !pm_load_segment(vm, CS, selector))
    return 0;
  vm->Eip = target;
  if (from_v86) vm->Eflags &= ~0x00020000u;
  vm->Eflags &= ~(0x100u | 0x4000u | 0x10000u);
  if (type == 0x06u || type == 0x0eu)
    vm->Eflags &= ~0x200u;
  vm->Flags = (U16)vm->Eflags;
  return 1;
}
/*
 * Hardware state is polled at a guest-instruction deadline. Keeping the
 * deadline avoids a read/decrement/write of a countdown in the CPU hot loop.
 *
 * Interrupt shadows still expire instruction-by-instruction. When the shadow
 * ends, force a poll on the very next instruction boundary.
 */
static __attribute__((always_inline)) inline int dos_hardware_poll_due(DOS_VM *vm) {
  if (vm->InterruptShadow) {
    vm->InterruptShadow--;
    if (!vm->InterruptShadow)
      vm->HardwarePollDeadline = vm->Steps + 1u;
    return 0;
  }
  if ((INT32)(vm->Steps - vm->HardwarePollDeadline) < 0)
    return 0;
  vm->HardwarePollDeadline = vm->Steps + DOS_HW_POLL_INTERVAL;
  return 1;
}

static void dos_timer_update(DOS_VM *vm) {
  UINT32 tick = (UINT32)KeGetTickCount();
  if (!vm->LastTimerTick) {
    vm->LastTimerTick = tick ? tick : 1u;
    return;
  }
  UINT32 elapsed = tick - vm->LastTimerTick;
  if (!elapsed) return;
  vm->LastTimerTick = tick;
  /* PPI port B bit 4 reflects the changing DRAM refresh state. Advance the
   * emulated input asynchronously with the host clock; IN 61h itself remains
   * a read of the latched port value. */
  if (elapsed & 1u) vm->VgaSpeakerControl ^= 0x10u;
  U32 divisor = vm->PitReload ? vm->PitReload : 65536u;
  U32 period = divisor * 100u; /* host clock is 100 Hz */
  UINT64 phase = (UINT64)vm->DosTimerPhase + (UINT64)elapsed * 1193182u;
  /* The PIT keeps its phase while the PIC holds one pending IRQ edge. */
  vm->DosTimerPhase = (U32)(phase % period);
  if (phase >= period) vm->PicIrr[0] |= 1u;
}

static int dos_timer_irq_due(DOS_VM *vm) {
  return !!(vm->PicIrr[0] & 1u);
}

static int pm_irq_installed(DOS_VM *vm, U8 vector, unsigned *width) {
  if (vm->DpmiPmVectorSelector[vector]) {
    if (width) *width = vm->DpmiClient32 ? 32u : 16u;
    return 1;
  }
  U32 slot = (U32)vector * 8u;
  if (slot + 7u > vm->Idtr.Limit || vm->Idtr.Base > 0xffffffffu - slot - 5u) return 0;
  U32 linear = vm->Idtr.Base + slot + 5u;
  U32 physical = linear;
  if (vm->Cr0 & 0x80000000u) {
    U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((linear >> 22) * 4u);
    if (pde_at > MEM_SIZE - 4u) return 0;
    U32 pde = dos_guest_load(vm->Memory + pde_at, 4u);
    if ((pde & 0x81u) == 0x81u && (vm->Cr4 & 0x10u)) {
      physical = (pde & 0xffc00000u) | (linear & 0x003fffffu);
    } else {
      if (!(pde & 1u)) return 0;
      U32 pte_at = (pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u);
      if (pte_at > MEM_SIZE - 4u) return 0;
      U32 pte = dos_guest_load(vm->Memory + pte_at, 4u);
      if (!(pte & 1u)) return 0;
      physical = (pte & 0xfffff000u) | (linear & 0xfffu);
    }
  }
  if (physical >= MEM_SIZE) return 0;
  U8 access = vm->Memory[physical];
  U8 type = access & 15u;
  if (!(access & 0x80u) || (type != 6 && type != 7 && type != 14 && type != 15))
    return 0;
  if (width) *width = (type == 14 || type == 15) ? 32u : 16u;
  return 1;
}

static void dos_pic_acknowledge_irq(DOS_VM *vm, U8 irq) {
  if (irq < 8u) {
    U8 bit = (U8)(1u << irq);
    vm->PicIrr[0] &= (U8)~bit;
    if (!vm->PicAutoEoi[0]) vm->PicIsr[0] |= bit;
  } else if (irq < 16u) {
    U8 bit = (U8)(1u << (irq - 8u));
    vm->PicIrr[1] &= (U8)~bit;
    if (!vm->PicAutoEoi[1]) vm->PicIsr[1] |= bit;
    if (!vm->PicIrr[1]) vm->PicIrr[0] &= (U8)~(1u << 2);
    if (!vm->PicAutoEoi[0]) vm->PicIsr[0] |= (U8)(1u << 2);
  }
}

/* A hardware IRQ in real mode enters the guest's IVT handler.  Keep the
 * built-in BIOS stubs on their C implementation, but preserve guest-installed
 * DOS/Windows ISR vectors exactly as the INT instruction path does. */
static void dos_deliver_real_irq(U8 vector) {
  if (!dos_has_guest_interrupt_handler(vector)) {
    dos_int(vector);
    return;
  }

  U16 handler_ip = rw(0, (U16)(vector * 4u));
  U16 handler_cs = rw(0, (U16)(vector * 4u + 2u));
  if (current()->BootDisk) {
    static U32 irq_dispatch_logs;
    if (irq_dispatch_logs++ < 16u)
      KeLog("[dos-w95-irq-vector] #%u vector=%02x target=%04x:%04x return=%04x:%04x flags=%04x ss:sp=%04x:%04x\n",
            irq_dispatch_logs, vector, handler_cs, handler_ip, seg[CS], ip,
            flags, seg[SS], r[SP]);
  }
  r[SP] -= 2u;
  ww(seg[SS], r[SP], flags | 2u);
  r[SP] -= 2u;
  ww(seg[SS], r[SP], seg[CS]);
  r[SP] -= 2u;
  ww(seg[SS], r[SP], (U16)ip);
  flags &= (U16)~0x0300u;
  current()->Eflags = (current()->Eflags & 0xffff0000u) | flags;
  seg[CS] = handler_cs;
  ip = handler_ip;
}

static int dos_dispatch_hardware(DOS_VM *vm) {
  if (!vm) return 0;
  DosXUpdateInput(vm);
  dos_timer_update(vm);
  DosMousePoll(vm);
  DosSerialMousePoll(vm);
  if (DosMouseDispatchCallback(vm)) return 1;
  if (!(vm->Eflags & 0x200u) && vm->ProtectedMode)
    return 0;

  U8 timer_vector = (U8)(vm->PicMasterVectorBase + 0u);
  U8 keyboard_vector = (U8)(vm->PicMasterVectorBase + 1u);
  if (DosPs2PendingIrq(vm) == 12u) {
    U8 vector = (U8)(vm->PicSlaveVectorBase + 4u);
    unsigned irq_width = 16u;
    U8 master_isr = vm->PicIsr[0], slave_isr = vm->PicIsr[1];
    if (vm->PicSpecialMask[0]) master_isr &= (U8)~vm->PicMasterMask;
    if (vm->PicSpecialMask[1]) slave_isr &= (U8)~vm->PicSlaveMask;
    BOOLEAN unmasked = !(vm->PicMasterMask & 4u) &&
        !(vm->PicSlaveMask & 0x10u) && !(master_isr & 7u) && !(slave_isr & 0x1fu);
    if ((vm->PicIrr[0] & 1u) && !(vm->PicMasterMask & 1u)) unmasked = FALSE;
    if (unmasked && vm->ProtectedMode && pm_irq_installed(vm, vector, &irq_width)) {
      dos_pic_acknowledge_irq(vm, 12u);
      return protected_interrupt(vector, 0, irq_width);
    }
    if (unmasked && !vm->ProtectedMode && (vm->Flags & 0x200u) &&
        (rw(0, vector * 4u) || rw(0, vector * 4u + 2u))) {
      dos_pic_acknowledge_irq(vm, 12u);
      dos_deliver_real_irq(vector);
      return 1;
    }
  }
  U8 serial2_vector = (U8)(vm->PicMasterVectorBase + 3u);
  U8 serial_vector = (U8)(vm->PicMasterVectorBase + 4u);
  if (vm->ProtectedMode) {
    unsigned irq_width = 16u;
    U8 in_service = vm->PicIsr[0];
    if (vm->PicSpecialMask[0]) in_service &= (U8)~vm->PicMasterMask;
    if (pm_irq_installed(vm, timer_vector, &irq_width) &&
        !(vm->PicMasterMask & 0x01u) && !(in_service & 0x01u) && dos_timer_irq_due(vm)) {
      if (vm->BootDisk && vm->Eip >= 0xc037bd00u && vm->Eip < 0xc037bf00u) {
        static U32 spin_timer_logs;
        if (spin_timer_logs++ < 16u)
          KeLog("[dos-w95-spin-timer] eip=%08x flags=%08x vector=%02x mask=%02x pit=%u idt=%08x:%04x\n",
                vm->Eip, vm->Eflags, timer_vector, vm->PicMasterMask,
                vm->PitReload, vm->Idtr.Base, vm->Idtr.Limit);
      }
      dos_pic_acknowledge_irq(vm, 0u);
      return protected_interrupt(timer_vector, 0, irq_width);
    }
    if (pm_irq_installed(vm, keyboard_vector, &irq_width) &&
        !(vm->PicMasterMask & 0x02u) && !(in_service & 0x03u) && !vm->KeyboardDataReady && !vm->Ps2Count) {
      UINT32 event;
      while (DosReadKey(vm, &event)) {
        if (event & KBD_INPUT_CHARACTER) continue;
        vm->KeyboardData = (U8)(event & 0x7fu);
        if (event & 0x0100u) vm->KeyboardData |= 0x80u;
        vm->KeyboardDataReady = TRUE;
        dos_pic_acknowledge_irq(vm, 1u);
        return protected_interrupt(keyboard_vector, 0, irq_width);
      }
    }
    U8 disk_vector = (U8)(vm->PicSlaveVectorBase + 6u);
    U8 slave_in_service = vm->PicIsr[1];
    if (vm->PicSpecialMask[1]) slave_in_service &= (U8)~vm->PicSlaveMask;
    if ((vm->PicIrr[1] & 0x40u) && !(vm->PicSlaveMask & 0x40u) &&
        !(vm->PicMasterMask & 0x04u) && !(in_service & 0x07u) &&
        !(slave_in_service & 0x7fu) && pm_irq_installed(vm, disk_vector, &irq_width)) {
      dos_pic_acknowledge_irq(vm, 14u);
      return protected_interrupt(disk_vector, 0, irq_width);
    }
    if (pm_irq_installed(vm, serial2_vector, &irq_width) &&
        !(vm->PicMasterMask & 0x08u) && !(in_service & 0x0fu) &&
        DosSerialMouseIrqPending(vm, 0)) {
      dos_pic_acknowledge_irq(vm, 3u);
      return protected_interrupt(serial2_vector, 0, irq_width);
    }
    if (pm_irq_installed(vm, serial_vector, &irq_width) &&
        !(vm->PicMasterMask & 0x10u) && !(in_service & 0x1fu) &&
        DosSerialMouseIrqPending(vm, 1)) {
      dos_pic_acknowledge_irq(vm, 4u);
      return protected_interrupt(serial_vector, 0, irq_width);
    }
  } else if (vm->Flags & 0x200u) {
    if (!(vm->PicMasterMask & 0x01u) &&
        (rw(0, timer_vector * 4u) || rw(0, timer_vector * 4u + 2u)) &&
        dos_timer_irq_due(vm)) {
      dos_pic_acknowledge_irq(vm, 0u);
      dos_deliver_real_irq(timer_vector);
      return 1;
    }
    if (!(vm->PicMasterMask & 0x02u) && !vm->Ps2Count &&
        (rw(0, keyboard_vector * 4u) || rw(0, keyboard_vector * 4u + 2u))) {
      UINT32 event;
      while (DosReadKey(vm, &event)) {
        if (event & KBD_INPUT_CHARACTER) continue;
        vm->KeyboardData = (U8)(event & 0x7fu);
        if (event & 0x0100u) vm->KeyboardData |= 0x80u;
        vm->KeyboardDataReady = TRUE;
        dos_pic_acknowledge_irq(vm, 1u);
        dos_deliver_real_irq(keyboard_vector);
        return 1;
      }
    }
    if (!(vm->PicMasterMask & 0x08u) && DosSerialMouseIrqPending(vm, 0) &&
        (rw(0, serial2_vector * 4u) || rw(0, serial2_vector * 4u + 2u))) {
      dos_pic_acknowledge_irq(vm, 3u);
      dos_deliver_real_irq(serial2_vector);
      return 1;
    }
    if (!(vm->PicMasterMask & 0x10u) && DosSerialMouseIrqPending(vm, 1) &&
        (rw(0, serial_vector * 4u) || rw(0, serial_vector * 4u + 2u))) {
      dos_pic_acknowledge_irq(vm, 4u);
      dos_deliver_real_irq(serial_vector);
      return 1;
    }
  }
  return 0;
}

U32 dos_bios_buffer_address(DOS_VM *vm, U16 segment, U16 offset, BOOLEAN write) {
  U32 physical;
  return dos_page_translate_range(vm, addr(segment, offset), 1u, write, 0,
                                  &physical) ? physical : MEM_SIZE;
}

/* Observe guest memory without changing page-table bits, warming the TLB,
 * or delivering a guest exception. */
static int dos_debug_page(DOS_VM *vm, U32 linear, U32 *physical) {
  U32 frame = linear & 0xfffff000u;
  if (vm->Cr0 & 0x80000000u) {
    if (vm->Cr4 & 0x20u) return 0;
    U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((linear >> 22) * 4u);
    if (pde_at > MEM_SIZE - 4u) return 0;
    U32 pde = dos_guest_load(vm->Memory + pde_at, 4u);
    if (!(pde & 1u)) return 0;
    if ((vm->Cr4 & 0x10u) && (pde & 0x80u)) {
      frame = (pde & 0xffc00000u) | (linear & 0x003ff000u);
    } else {
      U32 pte_at = (pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u);
      if (pte_at > MEM_SIZE - 4u) return 0;
      U32 pte = dos_guest_load(vm->Memory + pte_at, 4u);
      if (!(pte & 1u)) return 0;
      frame = pte & 0xfffff000u;
    }
  }
  *physical = frame | (linear & 0xfffu);
  return *physical < MEM_SIZE;
}

static int dos_debug_translate(DOS_VM *vm, U32 linear, U32 size, U32 *physical) {
  if (!size || linear > 0xffffffffu - (size - 1u) ||
      !dos_debug_page(vm, linear, physical) || size > MEM_SIZE - *physical)
    return 0;
  for (U32 offset = 0x1000u - (linear & 0xfffu); offset < size; offset += 0x1000u) {
    U32 mapped;
    if (!dos_debug_page(vm, linear + offset, &mapped) || mapped != *physical + offset)
      return 0;
  }
  return 1;
}

static int dos_w95_peek(DOS_VM *vm, U32 linear, void *out, U32 size) {
  if (size && linear > 0xffffffffu - (size - 1u)) return 0;
  for (U32 done = 0; done < size;) {
    U32 address = linear + done, physical;
    if (!dos_debug_page(vm, address, &physical)) return 0;
    U32 chunk = 0x1000u - (address & 0xfffu);
    if (chunk > size - done) chunk = size - done;
    memcpy((U8 *)out + done, vm->Memory + physical, chunk);
    done += chunk;
  }
  return 1;
}

static U32 dos_debug_read(DOS_VM *vm, unsigned segment, U32 offset, unsigned width) {
  U32 value = 0;
  dos_w95_peek(vm, vm->SegmentCache[segment].Base + offset, &value, width / 8u);
  return value;
}

static U32 dos_w95_peek32(DOS_VM *vm, U32 linear) {
  U32 value = 0xdeadbeefu;
  return dos_w95_peek(vm, linear, &value, 4u) ? value : 0xdeadbeefu;
}

static __attribute__((always_inline)) inline void step_protected(DOS_VM *vm) {
  vm->CurrentOpcode = 0;
  vm->CurrentRepeatPrefix = 0;
  if (vm->Segments[CS] == vm->DpmiHostSelector && vm->Eip == 0x010cu) {
    dpmi_raw_to_real();
    return;
  }
  U8 cs_flags = vm->SegmentCache[CS].Flags;
  vm->CurrentInstructionIp = vm->Eip;
  /* Focused trace for the Win95 VMM page-fault hook chain.  The generic
   * instruction traces are exhausted during boot, so capture the hook entry,
   * the handler result, and VWIN32's range checks for the fault that leads to
   * the protection error. */
  if (vm->BootDisk && vm->Segments[CS] == 0x28u) {
    U32 tip = vm->CurrentInstructionIp;
    if ((tip == 0xc00081f1u || tip == 0xc00081f6u ||
         tip == 0xc027ae3cu || tip == 0xc027b033u ||
         tip == 0xc027b040u || tip == 0xc027b042u) &&
        (vm->Cr2 == 0xc0148cc4u || vm->Cr2 == 0xc0373d62u)) {
      static U32 w95_hook_trace;
      if (w95_hook_trace++ < 512u) {
        U32 eax = vm->Registers32[AX], ebx = vm->Registers32[BX];
        U32 ecx = vm->Registers32[CX], edx = vm->Registers32[DX];
        U32 esi = vm->Registers32[SI], edi = vm->Registers32[DI];
        U32 ebp = vm->Registers32[BP];
        KeLog("[dos-w95-hook] n=%u at=%08x cr2=%08x depth=%u mpl=%u flags=%08x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x ss:sp=%04x:%08x",
              w95_hook_trace, tip, vm->Cr2, vm->PageFaultDepth, vm->Mpl,
              vm->Eflags, eax, ebx, ecx, edx, esi, edi, ebp,
              vm->Segments[SS], pm_stack_pointer(vm));
        if (tip == 0xc00081f1u) {
          U32 vtable = 0, handler = 0, next = 0;
          int have_node = dos_w95_peek(vm, esi, &vtable, 4u);
          if (have_node) {
            dos_w95_peek(vm, vtable, &handler, 4u);
            dos_w95_peek(vm, esi - 4u, &next, 4u);
          }
          KeLog(" node=%08x node_ok=%u vtable=%08x handler=%08x next=%08x",
                esi, (unsigned)have_node, vtable, handler, next);
        } else if (tip == 0xc00081f6u) {
          U32 handler = 0, next = 0;
          dos_w95_peek(vm, eax, &handler, 4u);
          dos_w95_peek(vm, eax - 4u, &next, 4u);
          KeLog(" vtable=%08x handler=%08x next=%08x cf=%u",
                eax, handler, next, vm->Eflags & 1u);
        } else {
          U32 cur = dos_w95_peek32(vm, 0xc00106a8u);
          U32 cur2c = dos_w95_peek32(vm, cur + 0x2cu);
          U32 arg0 = dos_w95_peek32(vm, ebp + 8u);
          U32 arg1 = dos_w95_peek32(vm, ebp + 0x0cu);
          U32 fi0 = dos_w95_peek32(vm, arg1);
          U32 fi8 = dos_w95_peek32(vm, arg1 + 8u);
          U32 fi10 = dos_w95_peek32(vm, arg1 + 0x10u);
          U32 p = dos_w95_peek32(vm, 0xc002315cu);
          U32 p14 = dos_w95_peek32(vm, p + 0x14u);
          U32 p18 = dos_w95_peek32(vm, p + 0x18u);
          U32 p28 = dos_w95_peek32(vm, p + 0x28u);
          U32 p44 = dos_w95_peek32(vm, p + 0x44u);
          U32 p64 = dos_w95_peek32(vm, p + 0x64u);
          U32 f408 = dos_w95_peek32(vm, 0xc000f408u);
          KeLog(" cur=%08x cur2c=%08x arg0=%08x arg1=%08x fi=%08x/%08x/%08x p=%08x p14=%08x p18=%08x p28=%08x p44=%08x p64=%08x f408=%08x",
                cur, cur2c, arg0, arg1, fi0, fi8, fi10, p, p14, p18,
                p28, p44, p64, f408);
        }
        KeLog("\n");
      }
    }
  }
  /* Focused trace for the VDD late-init chain: the two service calls whose
   * carry result gates the VDD initialized flag at c0017b5c. */
  if (vm->BootDisk && vm->Segments[CS] == 0x28u) {
    U32 tip = vm->CurrentInstructionIp;
    if (tip == 0xc0373c59u || tip == 0xc03350ccu ||
        tip == 0xc037d0ccu || tip == 0xc0373cdeu ||
        tip == 0xc0373ce3u ||
        tip == 0xc0374359u || tip == 0xc0373d58u || tip == 0xc0373d5au) {
      static U32 w95_vdd_call_trace;
      if (w95_vdd_call_trace++ < 64u) {
        U32 ssp = vm->SegmentCache[SS].Base + pm_stack_pointer(vm);
        U32 s0 = 0, s1 = 0, s2 = 0, s3 = 0;
        U8 code[16];
        int have_code = dos_w95_peek(vm, 0xc03350ccu, code, sizeof(code));
        dos_w95_peek(vm, ssp, &s0, 4u);
        dos_w95_peek(vm, ssp + 4u, &s1, 4u);
        dos_w95_peek(vm, ssp + 8u, &s2, 4u);
        dos_w95_peek(vm, ssp + 12u, &s3, 4u);
        KeLog("[dos-w95-vdd-call] n=%u at=%08x step=%08x cr2=%08x depth=%u mpl=%u cf=%u zf=%u eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x ss:sp=%04x:%08x stack=%08x %08x %08x %08x code33=%d ",
              w95_vdd_call_trace, tip, vm->Steps, vm->Cr2,
              vm->PageFaultDepth, vm->Mpl, vm->Eflags & 1u,
              (vm->Eflags >> 6) & 1u, vm->Registers32[AX],
              vm->Registers32[BX], vm->Registers32[CX], vm->Registers32[DX],
              vm->Registers32[SI], vm->Registers32[DI], vm->Registers32[BP],
              vm->Segments[SS], pm_stack_pointer(vm), s0, s1, s2, s3,
              have_code);
        if (have_code) {
          for (unsigned i = 0; i < sizeof(code); i++)
            KeLog("%02x%s", code[i], i + 1u == sizeof(code) ? "\n" : " ");
        } else {
          KeLog("\n");
        }
        if (tip == 0xc03350ccu || tip == 0xc037d0ccu ||
            tip == 0xc0373c59u || tip == 0xc0373ce3u ||
            tip == 0xc0373d58u) {
          U8 f13 = 0, f15 = 0, f1e = 0, f1f = 0, f23 = 0, f60 = 0;
          U8 f67 = 0, f6a = 0, f7c = 0, f5b3 = 0;
          U32 edi = vm->Registers32[DI];
          dos_w95_peek(vm, edi + 0x13u, &f13, 1u);
          dos_w95_peek(vm, edi + 0x15u, &f15, 1u);
          dos_w95_peek(vm, edi + 0x1eu, &f1e, 1u);
          dos_w95_peek(vm, edi + 0x1fu, &f1f, 1u);
          dos_w95_peek(vm, edi + 0x23u, &f23, 1u);
          dos_w95_peek(vm, edi + 0x60u, &f60, 1u);
          dos_w95_peek(vm, edi + 0x67u, &f67, 1u);
          dos_w95_peek(vm, edi + 0x6au, &f6a, 1u);
          dos_w95_peek(vm, edi + 0x7cu, &f7c, 1u);
          dos_w95_peek(vm, edi + 0x5b3u, &f5b3, 1u);
          KeLog("[dos-w95-vdd-mode] edi=%08x f13=%02x f15=%02x f1e=%02x f1f=%02x f23=%02x f60=%02x f67=%02x f6a=%02x f7c=%02x f5b3=%02x\n",
                edi, f13, f15, f1e, f1f, f23, f60, f67, f6a,
                f7c, f5b3);
        }
        if (tip == 0xc0373cdeu) {
          U8 callb[8];
          if (dos_w95_peek(vm, 0xc0373cdeu, callb, sizeof(callb))) {
            U32 disp = (U32)callb[1] | ((U32)callb[2] << 8) |
                       ((U32)callb[3] << 16) | ((U32)callb[4] << 24);
            KeLog("[dos-w95-vdd-call-target] bytes=");
            for (unsigned i = 0; i < sizeof(callb); i++)
              KeLog("%02x%s", callb[i], i + 1u == sizeof(callb) ? "\n" : " ");
            KeLog("[dos-w95-vdd-call-target] disp=%08x target=%08x\n",
                  disp, 0xc0373ce3u + disp);
          }
        }
      }
    }
  }
  /* VDD's VM/mode validator (VDD object 1 at +0x25c).  Its carry result
   * gates bit 0 of the VDD initialized flag, so trace every branch that
   * can produce it. */
  if (vm->BootDisk && vm->Segments[CS] == 0x28u) {
    U32 tip = vm->CurrentInstructionIp;
    if (tip == 0xc00177bcu || tip == 0xc00177ccu || tip == 0xc00177d2u ||
        tip == 0xc00177dcu || tip == 0xc00177e2u || tip == 0xc00177e7u ||
        tip == 0xc00177f1u || tip == 0xc0017811u || tip == 0xc0017814u) {
      static U32 w95_vdd_helper_trace;
      if (w95_vdd_helper_trace++ < 96u) {
        U32 ebx = vm->Registers32[BX], edi = vm->Registers32[DI];
        U32 high = 0, hook = 0, curvm = 0, delta = 0, ret = 0;
        U8 mode = 0, e1 = 0, e7c = 0, mem449 = vm->Memory[0x449u];
        dos_w95_peek(vm, ebx + 4u, &high, 4u);
        dos_w95_peek(vm, high + 0x449u, &mode, 1u);
        dos_w95_peek(vm, edi + 1u, &e1, 1u);
        dos_w95_peek(vm, edi + 0x7cu, &e7c, 1u);
        dos_w95_peek(vm, 0xc0017bf4u, &hook, 4u);
        dos_w95_peek(vm, 0xc0017c50u, &curvm, 4u);
        dos_w95_peek(vm, 0xc0017b64u, &delta, 4u);
        ret = dos_debug_read(vm, SS, pm_stack_pointer(vm), 32u);
        KeLog("[dos-w95-vdd-helper] at=%08x cf=%u al=%02x eax=%08x ebx=%08x edi=%08x high=%08x mode=%02x mem449=%02x e1=%02x e7c=%02x hook=%08x curvm=%08x delta=%08x ret=%08x\n",
              tip, vm->Eflags & 1u, (U8)vm->Registers32[AX],
              vm->Registers32[AX], ebx, edi, high, mode, mem449, e1,
              e7c, hook, curvm, delta, ret);
      }
    }
  }
  static U32 w95_exec_int_stub_logs;
  if (vm->BootDisk && vm->Segments[CS] == 0x28u &&
      (vm->CurrentInstructionIp == 0xc0003528u ||
       vm->CurrentInstructionIp == 0xc000352eu ||
       vm->CurrentInstructionIp == 0xc000e460u) &&
      w95_exec_int_stub_logs++ < 128u) {
    U32 p = 0, q = 0, code_physical = 0;
    U32 a = 0xffffffffu, b = 0xffffffffu;
    int code_mapped = dos_debug_translate(vm, vm->CurrentInstructionIp,
                                               1u, &code_physical);
    if (dos_debug_translate(vm, 0xc000e460u, 4u, &p) && p <= MEM_SIZE - 4u)
      a = dos_guest_load(vm->Memory + p, 4u);
    if (a != 0xffffffffu && dos_debug_translate(vm, a, 16u, &q) && q <= MEM_SIZE - 4u)
      b = dos_guest_load(vm->Memory + q, 4u);
    KeLog("[dos-w95-exec-int-stub] at=%08x op=%02x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x esp=%08x ptr=%08x first=%08x stack=%08x %08x %08x %08x\n",
          vm->CurrentInstructionIp, code_mapped && code_physical < MEM_SIZE ? vm->Memory[code_physical] : 0,
          vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX], vm->Registers32[DX],
          vm->Registers32[SI], vm->Registers32[DI], vm->Registers32[SP], a, b,
          dos_debug_read(vm, SS, pm_stack_pointer(vm), 32u),
          dos_debug_read(vm, SS, pm_stack_pointer(vm) + 4u, 32u),
          dos_debug_read(vm, SS, pm_stack_pointer(vm) + 8u, 32u),
          dos_debug_read(vm, SS, pm_stack_pointer(vm) + 12u, 32u));
  }
  if (vm->BootDisk && dos_watch_getddb_return &&
      vm->Segments[CS] == 0x28u && vm->CurrentInstructionIp == 0xc0360b5cu) {
    U32 physical = 0, name_physical = 0, branch_physical = 0;
    U8 bytes[6] = {0}, name[16] = {0}, branch[24] = {0};
    if (dos_debug_translate(vm, vm->CurrentInstructionIp, sizeof(bytes), &physical) &&
        physical <= MEM_SIZE - sizeof(bytes))
      memcpy(bytes, vm->Memory + physical, sizeof(bytes));
    if (dos_debug_translate(vm, vm->Registers32[DI], sizeof(name), &name_physical) &&
        name_physical <= MEM_SIZE - sizeof(name))
      memcpy(name, vm->Memory + name_physical, sizeof(name));
    if (dos_debug_translate(vm, 0xc0360b8bu, sizeof(branch), &branch_physical) &&
        branch_physical <= MEM_SIZE - sizeof(branch))
      memcpy(branch, vm->Memory + branch_physical, sizeof(branch));
    KeLog("[dos-w95-getddb-return] eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x bytes=%02x %02x %02x %02x %02x %02x name=",
          vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX],
          vm->Registers32[DX], vm->Registers32[SI], vm->Registers32[DI],
          bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5]);
    for (unsigned i = 0; i < sizeof(name); i++) KeLog("%02x%s", name[i], i + 1u == sizeof(name) ? " branch=" : " ");
    for (unsigned i = 0; i < sizeof(branch); i++) KeLog("%02x%s", branch[i], i + 1u == sizeof(branch) ? "\n" : " ");
    dos_watch_getddb_return = 0;
  }
  int default32 = !!(cs_flags & 4u);
  int operand32 = default32, address32 = default32;
  int segment_override = -1, rep = 0;
  U8 op = (U8)protected_fetch(vm, 1);
  if (vm->BootDisk && vm->CurrentInstructionIp == 0xc0003246u) {
    U32 event = vm->Registers32[AX];
    U32 restrictions = dos_debug_read(vm, DS, event + 8u, 32u);
    if ((restrictions & 0x131u) == 0x131u) {
      static U32 ios_event_logs;
      if (ios_event_logs++ < 12u) {
        U32 control = vm->Registers32[BX];
        U32 thread = vm->Registers32[DI];
        U32 client = dos_debug_read(vm, DS, control + 8u, 32u);
        KeLog("[dos-ios-event] callback=%08x restrictions=%08x declined=%08x vm=%08x vm1e=%02x vm98=%02x th73=%02x client=%08x clientflags=%08x\n",
              dos_debug_read(vm, DS, event, 32u), restrictions,
              restrictions & vm->Registers32[CX], control,
              dos_debug_read(vm, DS, control + 0x1eu, 8u),
              dos_debug_read(vm, DS, control - 0x68u, 8u),
              dos_debug_read(vm, DS, thread + 0x73u, 8u), client,
              dos_debug_read(vm, DS, client + 0x2cu, 32u));
      }
    }
  }
  if (vm->BootDisk && (vm->Eflags & 0x00020000u) &&
      vm->Segments[CS] == DOS_BUILTIN_SEGMENT &&
      vm->CurrentInstructionIp >= DOS_BUILTIN_OFFSET(0) &&
      vm->CurrentInstructionIp <= DOS_BUILTIN_OFFSET(255) &&
      !(vm->CurrentInstructionIp & 3u)) {
    U8 vector = (U8)((vm->CurrentInstructionIp - DOS_BUILTIN_OFFSET(0)) / 4u);
    static U8 bios_trace_count[256];
    if (bios_trace_count[vector] < 8u) {
      bios_trace_count[vector]++;
      KeLog("[dos-v86-bios] int=%02x opcode=%02x ax=%04x bx=%04x ds:dx=%04x:%04x\n",
            vector, op, vm->Registers[AX], vm->Registers[BX],
            vm->Segments[DS], vm->Registers[DX]);
    }
  }
  if (vm->BootDisk && (vm->Eflags & 0x00020000u) && op == 0x90u &&
      vm->Segments[CS] == DOS_BUILTIN_SEGMENT &&
      (vm->CurrentInstructionIp == DOS_BUILTIN_OFFSET(0x10) ||
       vm->CurrentInstructionIp == DOS_BUILTIN_OFFSET(0x13) ||
       (vm->CurrentInstructionIp == DOS_BUILTIN_OFFSET(0x15) &&
        (vm->Registers[AX] >> 8) == 0xc2u) ||
       vm->CurrentInstructionIp == DOS_BUILTIN_OFFSET(0x16))) {
    U32 frame_flags = (U16)(pm_stack_pointer(vm) + 4u);
    U16 saved_flags = (U16)pm_read(vm, SS, frame_flags, 16u);
    if (vm->PendingException) return;
    vm->Flags = (U16)vm->Eflags;
    U16 result_mask = 0;
    U32 bios_io_offset = 0;
    if (vm->CurrentInstructionIp == DOS_BUILTIN_OFFSET(0x13)) {
      U8 function = (U8)(vm->Registers[AX] >> 8);
      dos_bios_disk();
      result_mask = CF | 0x0200u;
      if ((function == 0x02u || function == 0x42u) &&
          !(vm->Flags & CF) && DosIdePort(vm, 0x1f0u)) {
        U32 rom = (U32)DOS_BUILTIN_SEGMENT << 4;
        memcpy(vm->Memory + rom + DOS_IDE_BIOS_TASK_FILE,
               vm->IdeTaskFile + 2, 5u);
        bios_io_offset = DOS_IDE_BIOS_IO_OFFSET;
      }
    } else if (vm->CurrentInstructionIp == DOS_BUILTIN_OFFSET(0x15)) {
      BOOLEAN enabling = vm->Registers[AX] == 0xc200u &&
                         (vm->Registers[BX] >> 8) == 1u;
      DosPs2Bios(vm);
      result_mask = CF;
      if (enabling && !(vm->Flags & CF))
        bios_io_offset = DOS_PS2_BIOS_ENABLE_OFFSET;
    } else if (vm->CurrentInstructionIp == DOS_BUILTIN_OFFSET(0x16)) {
      U8 function = (U8)(vm->Registers[AX] >> 8);
      dos_bios_keyboard_service();
      if (function == 0x01u || function == 0x11u) result_mask = CF | ZF;
    } else {
      U16 previous_es = vm->Segments[ES];
      U8 function = (U8)(vm->Registers[AX] >> 8);
      dos_bios_video_service();
      if (vm->Segments[ES] != previous_es)
        pm_set_v86_segment(vm, ES, vm->Segments[ES]);
      if (function == 0 && vm->BootDrive == 0x80u && DosVideoQueueBiosModeIo(vm))
        bios_io_offset = DOS_VGA_BIOS_IO_OFFSET;
    }
    for (U32 i = 0; i < 8u; i++)
      vm->Registers32[i] = (vm->Registers32[i] & 0xffff0000u) | vm->Registers[i];
    if (result_mask)
      pm_write(vm, SS, frame_flags, 16u,
               (saved_flags & ~result_mask) | (vm->Flags & result_mask));
    if (bios_io_offset && !vm->PendingException) {
      vm->Eflags &= ~0x0200u;
      vm->Flags = (U16)vm->Eflags;
      vm->Eip = bios_io_offset;
    }
    return;
  }
  if (vm->BootDisk && (vm->Eflags & 0x00020000u) &&
      vm->Segments[CS] == 0x0299u &&
      vm->CurrentInstructionIp >= 0x2ff0u &&
      vm->CurrentInstructionIp <= 0x3031u) {
    static U32 v86_remap_trace;
    if (v86_remap_trace++ < 24u) {
      U32 linear = vm->SegmentCache[CS].Base + vm->CurrentInstructionIp;
      U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((linear >> 22) * 4u);
      U32 pde = pde_at <= MEM_SIZE - 4u ? dos_guest_load(vm->Memory + pde_at, 4u) : 0u;
      U32 pte_at = (pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u);
      U32 pte = pte_at <= MEM_SIZE - 4u ? dos_guest_load(vm->Memory + pte_at, 4u) : 0u;
      U32 physical = 0;
      int mapped = dos_debug_translate(vm, linear, 1u, &physical);
      U32 expected = (pte & 0xfffff000u) | (linear & 0xfffu);
      KeLog("[dos-v86-remap] ip=%04x linear=%08x cr3=%08x pde=%08x pte=%08x cache_phys=%08x expected_phys=%08x mapped=%u actual=%02x %02x %02x %02x expected=%02x %02x %02x %02x\n",
            (U16)vm->CurrentInstructionIp, linear, vm->Cr3, pde, pte,
            physical, expected, mapped,
            physical < MEM_SIZE ? vm->Memory[physical] : 0,
            physical + 1u < MEM_SIZE ? vm->Memory[physical + 1u] : 0,
            physical + 2u < MEM_SIZE ? vm->Memory[physical + 2u] : 0,
            physical + 3u < MEM_SIZE ? vm->Memory[physical + 3u] : 0,
            expected < MEM_SIZE ? vm->Memory[expected] : 0,
            expected + 1u < MEM_SIZE ? vm->Memory[expected + 1u] : 0,
            expected + 2u < MEM_SIZE ? vm->Memory[expected + 2u] : 0,
            expected + 3u < MEM_SIZE ? vm->Memory[expected + 3u] : 0);
    }
  }
  if (vm->BootDisk && vm->Segments[CS] == 0x0299u &&
      vm->CurrentInstructionIp >= 0x3031u &&
      vm->CurrentInstructionIp <= 0x3334u) {
    static U32 v86_299_trace;
    if (v86_299_trace++ < 700u) {
      U32 linear = vm->SegmentCache[CS].Base + vm->CurrentInstructionIp;
      U32 physical = 0;
      int translated = dos_debug_translate(vm, linear, 8, &physical);
      KeLog("[dos-v86-299-trace] #%u ip=%04x linear=%08x phys=%08x mapped=%u op=%02x ax=%04x bx=%04x cx=%04x dx=%04x si=%04x di=%04x bp=%04x sp=%04x flags=%08x bytes=",
            v86_299_trace, vm->CurrentInstructionIp, linear, physical,
            translated, op,
            (U16)vm->Registers32[AX], (U16)vm->Registers32[BX],
            (U16)vm->Registers32[CX], (U16)vm->Registers32[DX],
            (U16)vm->Registers32[SI], (U16)vm->Registers32[DI],
            (U16)vm->Registers32[BP], (U16)vm->Registers32[SP], vm->Eflags);
      for (unsigned i = 0; i < 8u; i++)
        KeLog("%02x%s", translated && physical + i < MEM_SIZE ? vm->Memory[physical + i] : 0,
              i == 7u ? "\n" : " ");
    }
  }
  if (vm->BootDisk && vm->Segments[CS] == 0x28u &&
      vm->CurrentInstructionIp >= 0xc024a600u &&
      vm->CurrentInstructionIp < 0xc024a800u) {
    static U32 w95_localize_trace;
    if (w95_localize_trace++ < 1200u) {
      U32 physical = 0;
      U32 linear = vm->SegmentCache[CS].Base + vm->CurrentInstructionIp;
      int mapped = dos_debug_translate(vm, linear, 8u, &physical);
      U32 sp = pm_stack_pointer(vm);
      KeLog("[dos-w95-localize-trace] #%u at=%08x op=%02x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x ss:sp=%04x:%08x stack=%08x %08x %08x %08x bytes=",
            w95_localize_trace, vm->CurrentInstructionIp, op,
            vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX],
            vm->Registers32[DX], vm->Registers32[SI], vm->Registers32[DI],
            vm->Registers32[BP], vm->Segments[SS], sp,
            dos_debug_read(vm, SS, sp, 32u), dos_debug_read(vm, SS, sp + 4u, 32u),
            dos_debug_read(vm, SS, sp + 8u, 32u), dos_debug_read(vm, SS, sp + 12u, 32u));
      for (unsigned i = 0; i < 8u; i++)
        KeLog("%02x%s", mapped && physical + i < MEM_SIZE ? vm->Memory[physical + i] : 0,
              i == 7u ? "\n" : " ");
    }
  }
  if (vm->BootDisk && vm->Segments[CS] == 0x28u &&
      ((vm->CurrentInstructionIp >= 0xc023d300u &&
        vm->CurrentInstructionIp < 0xc023d420u) ||
       (vm->CurrentInstructionIp >= 0xc0361380u &&
        vm->CurrentInstructionIp < 0xc03613e0u) ||
       (vm->CurrentInstructionIp >= 0xc0378230u &&
        vm->CurrentInstructionIp < 0xc03782a0u) ||
       (vm->CurrentInstructionIp >= 0xc024a150u &&
        vm->CurrentInstructionIp < 0xc024a190u))) {
    static U32 w95_error_path_trace;
    if (w95_error_path_trace++ < 2400u) {
      U32 physical = 0;
      U32 linear = vm->SegmentCache[CS].Base + vm->CurrentInstructionIp;
      int mapped = dos_debug_translate(vm, linear, 8u, &physical);
      U32 sp = pm_stack_pointer(vm);
      KeLog("[dos-w95-error-path-trace] #%u at=%08x op=%02x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x ss:sp=%04x:%08x flags=%08x stack=%08x %08x bytes=",
            w95_error_path_trace, vm->CurrentInstructionIp, op,
            vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX],
            vm->Registers32[DX], vm->Registers32[SI], vm->Registers32[DI],
            vm->Registers32[BP], vm->Segments[SS], sp, vm->Eflags,
            dos_debug_read(vm, SS, sp, 32u), dos_debug_read(vm, SS, sp + 4u, 32u));
      for (unsigned i = 0; i < 8u; i++)
        KeLog("%02x%s", mapped && physical + i < MEM_SIZE ? vm->Memory[physical + i] : 0,
              i == 7u ? "\n" : " ");
      if (vm->CurrentInstructionIp == 0xc023d36fu ||
          vm->CurrentInstructionIp == 0xc023d375u ||
          vm->CurrentInstructionIp == 0xc023d379u) {
        U32 frame_physical = 0;
        U32 frame = vm->Registers32[CX];
        int frame_mapped = dos_debug_translate(vm, frame, 80u, &frame_physical);
        KeLog("[dos-w95-exec-int-frame] at=%08x ecx=%08x mapped=%u bytes=",
              vm->CurrentInstructionIp, frame, frame_mapped);
        for (unsigned i = 0; i < 80u; i++)
          KeLog("%02x%s", frame_mapped && frame_physical + i < MEM_SIZE
                              ? vm->Memory[frame_physical + i] : 0,
                i == 79u ? "\n" : " ");
        if (vm->CurrentInstructionIp == 0xc023d36fu) {
          U32 import_physical = 0, target_physical = 0;
          int import_mapped = dos_debug_translate(
              vm, 0xc000e558u, 4u, &import_physical);
          U32 target = import_mapped && import_physical <= MEM_SIZE - 4u
                           ? dos_guest_load(vm->Memory + import_physical, 4u)
                           : 0xffffffffu;
          int target_mapped = target != 0xffffffffu &&
              dos_debug_translate(vm, target, 16u, &target_physical);
          KeLog("[dos-w95-exec-int-target] import=c000e558 mapped=%u value=%08x target_mapped=%u code=",
                import_mapped, target, target_mapped);
          for (U32 i = 0; i < 16u; i++)
            KeLog("%02x%s", target_mapped && target_physical + i < MEM_SIZE
                                  ? vm->Memory[target_physical + i] : 0,
                  i == 15u ? "\n" : " ");
        }
      }
    }
  }
  if (vm->BootDisk && w95_ring_armed) {
    W95_RING_ENTRY *e = &w95_pre_ring[w95_pre_ring_count % W95_PRE_RING_SIZE];
    e->Cs = vm->Segments[CS];
    e->Ip = vm->CurrentInstructionIp;
    e->Op = op;
    e->Eflags = vm->Eflags;
    e->Ax = vm->Registers32[AX];
    e->Bx = vm->Registers32[BX];
    e->Cx = vm->Registers32[CX];
    e->Dx = vm->Registers32[DX];
    e->Si = vm->Registers32[SI];
    e->Di = vm->Registers32[DI];
    e->Bp = vm->Registers32[BP];
    e->Sp = pm_stack_pointer(vm);
    w95_pre_ring_count++;
  }
  if (vm->BootDisk && vm->Segments[CS] == 0x28u) {
    unsigned entry = 3u;
    if (vm->CurrentInstructionIp == 0xc0223b62u) entry = 0u;
    else if (vm->CurrentInstructionIp == 0xc0223bb0u) entry = 1u;
    else if (vm->CurrentInstructionIp == 0xc0223bc0u) entry = 2u;
    if (entry < 3u && !w95_shutdown_entry_logged[entry]) {
      w95_shutdown_entry_logged[entry] = 1u;
      U32 sp = pm_stack_pointer(vm);
      KeLog("[dos-w95-shutdown-entry] which=%u ip=%08x flags=%08x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x ss:sp=%04x:%08x stack=",
            entry, vm->CurrentInstructionIp, vm->Eflags,
            vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX],
            vm->Registers32[DX], vm->Registers32[SI], vm->Registers32[DI],
            vm->Registers32[BP], vm->Segments[SS], sp);
      for (unsigned i = 0; i < 16u; i++)
        KeLog("%08x%s", dos_debug_read(vm, SS, sp + i * 4u, 32u),
              i == 15u ? "\n" : " ");
      U32 n = w95_pre_ring_count < 192u ? w95_pre_ring_count : 192u;
      U32 start = w95_pre_ring_count - n;
      KeLog("[dos-w95-pre-ring] count=%u n=%u\n", w95_pre_ring_count, n);
      for (U32 i = start; i < w95_pre_ring_count; i++) {
        W95_RING_ENTRY *e = &w95_pre_ring[i % W95_PRE_RING_SIZE];
        KeLog("[dos-w95-pre-ring] #%u cs=%04x at=%08x op=%02x flags=%08x ax=%08x bx=%08x cx=%08x dx=%08x si=%08x di=%08x bp=%08x sp=%08x\n",
              i, e->Cs, e->Ip, e->Op, e->Eflags, e->Ax, e->Bx, e->Cx,
              e->Dx, e->Si, e->Di, e->Bp, e->Sp);
      }
    }
  }
  if (vm->BootDisk && dos_trace_vmm_exit) {
    static U32 vmm_final_trace;
    {
      W95_RING_ENTRY *e = &w95_ring[w95_ring_count % W95_RING_SIZE];
      e->Cs = vm->Segments[CS];
      e->Ip = vm->CurrentInstructionIp;
      e->Op = op;
      e->Eflags = vm->Eflags;
      e->Ax = vm->Registers32[AX];
      e->Bx = vm->Registers32[BX];
      e->Cx = vm->Registers32[CX];
      e->Dx = vm->Registers32[DX];
      e->Si = vm->Registers32[SI];
      e->Di = vm->Registers32[DI];
      e->Bp = vm->Registers32[BP];
      e->Sp = pm_stack_pointer(vm);
      w95_ring_count++;
    }
    if (vm->CurrentInstructionIp == 0xc0223b62u ||
        vm->CurrentInstructionIp == 0xc0223b87u ||
        vm->CurrentInstructionIp == 0xc0223b8eu ||
        vm->CurrentInstructionIp == 0xc0004444u) {
      static U32 w95_fatal_entry_logs;
      if (w95_fatal_entry_logs++ < 24u) {
        U32 sp = pm_stack_pointer(vm);
        KeLog("[dos-w95-fatal-entry] cs=%04x ip=%08x ss:sp=%04x:%08x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x stack=",
              vm->Segments[CS], vm->CurrentInstructionIp, vm->Segments[SS], sp,
              vm->Registers32[AX], vm->Registers32[BX],
              vm->Registers32[CX], vm->Registers32[DX],
              vm->Registers32[SI], vm->Registers32[DI],
              vm->Registers32[BP]);
        for (unsigned i = 0; i < 16u; i++)
          KeLog("%08x%s", dos_debug_read(vm, SS, sp + i * 4u, 32u),
                i == 15u ? "\n" : " ");
      }
    }
    if (vmm_final_trace++ < 4000u) {
      U32 physical;
      KeLog("[dos-vmm-final] #%u cs=%04x at=%08x op=%02x flags=%08x ax=%08x bx=%08x cx=%08x dx=%08x si=%08x di=%08x ss:sp=%04x:%08x",
            vmm_final_trace, vm->Segments[CS], vm->CurrentInstructionIp, op, vm->Eflags,
            vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX],
            vm->Registers32[DX], vm->Registers32[SI], vm->Registers32[DI],
            vm->Segments[SS], pm_stack_pointer(vm));
      U32 code_linear = vm->SegmentCache[CS].Base + vm->CurrentInstructionIp;
      if (dos_debug_translate(vm, code_linear, 8, &physical) && physical <= MEM_SIZE - 8u)
        KeLog(" bytes=%02x %02x %02x %02x %02x %02x %02x %02x",
              vm->Memory[physical], vm->Memory[physical + 1],
              vm->Memory[physical + 2], vm->Memory[physical + 3],
              vm->Memory[physical + 4], vm->Memory[physical + 5],
              vm->Memory[physical + 6], vm->Memory[physical + 7]);
      KeLog("\n");
    }
  }
  if (vm->BootDisk && dos_trace_vmm_exit && vm->Segments[CS] == 0x28u &&
      vm->CurrentInstructionIp == 0xc0223c3eu) {
    U32 sp = pm_stack_pointer(vm);
      U32 pf0_entry = vm->PageFaultStack[0].PageEntryAddress;
      U32 pf1_entry = vm->PageFaultStack[1].PageEntryAddress;
      U32 pf0_value = pf0_entry <= MEM_SIZE - 4u
          ? dos_guest_load(vm->Memory + pf0_entry, 4u) : 0u;
      U32 pf1_value = pf1_entry <= MEM_SIZE - 4u
          ? dos_guest_load(vm->Memory + pf1_entry, 4u) : 0u;
      KeLog("[dos-w95-vmm-error-context] flags=%08x mpl=%u pf-depth=%u pf0=%u/%04x:%08x/%08x entry=%08x:%08x pf1=%u/%04x:%08x/%08x entry=%08x:%08x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x ss:sp=%04x:%08x ds=%04x es=%04x fs=%04x gs=%04x stack=",
          vm->Eflags, vm->Mpl, vm->PageFaultDepth,
          vm->PageFaultStack[0].PreviousMpl, vm->PageFaultStack[0].Cs,
          vm->PageFaultStack[0].Eip, vm->PageFaultStack[0].Linear,
          pf0_entry, pf0_value,
          vm->PageFaultStack[1].PreviousMpl, vm->PageFaultStack[1].Cs,
          vm->PageFaultStack[1].Eip, vm->PageFaultStack[1].Linear,
          pf1_entry, pf1_value,
          vm->Registers32[AX], vm->Registers32[BX],
          vm->Registers32[CX], vm->Registers32[DX], vm->Registers32[SI],
          vm->Registers32[DI], vm->Registers32[BP], vm->Segments[SS], sp,
          vm->Segments[DS], vm->Segments[ES], vm->Segments[FS], vm->Segments[GS]);
    for (unsigned i = 0; i < 12u; i++)
      KeLog("%08x%s", dos_debug_read(vm, SS, sp + i * 4u, 32u),
            i == 11u ? "\n" : " ");
    {
      U32 n = w95_ring_count < 2048u ? w95_ring_count : 2048u;
      U32 start = w95_ring_count - n;
      KeLog("[dos-w95-ring] count=%u n=%u\n", w95_ring_count, n);
      for (U32 i = start; i < w95_ring_count; i++) {
        W95_RING_ENTRY *e = &w95_ring[i % W95_RING_SIZE];
        KeLog("[dos-w95-ring] #%u cs=%04x at=%08x op=%02x flags=%08x ax=%08x bx=%08x cx=%08x dx=%08x si=%08x di=%08x bp=%08x sp=%08x\n",
              i, e->Cs, e->Ip, e->Op, e->Eflags, e->Ax, e->Bx, e->Cx,
              e->Dx, e->Si, e->Di, e->Bp, e->Sp);
      }
    }
    if (vm->PageFaultDepth) {
      U32 fault_linear = vm->PageFaultStack[vm->PageFaultDepth - 1u].Linear;
      U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((fault_linear >> 22) * 4u);
      U32 pde = pde_at <= MEM_SIZE - 4u
          ? dos_guest_load(vm->Memory + pde_at, 4u) : 0u;
      U32 pte_at = (pde & 1u)
          ? (pde & 0xfffff000u) + (((fault_linear >> 12) & 0x3ffu) * 4u)
          : 0xffffffffu;
      U32 pte = pte_at <= MEM_SIZE - 4u
          ? dos_guest_load(vm->Memory + pte_at, 4u) : 0u;
      KeLog("[dos-w95-vmm-error-pf-state] current=%04x:%08x fault=%08x cr2=%08x pde@%08x=%08x pte@%08x=%08x\n",
            vm->Segments[CS], vm->Eip, fault_linear, vm->Cr2,
            pde_at, pde, pte_at, pte);
      {
        U32 flag_lin = 0xc0017b5cu;
        U32 flag_pde_at = (vm->Cr3 & 0xfffff000u) + ((flag_lin >> 22) * 4u);
        U32 flag_pde = flag_pde_at <= MEM_SIZE - 4u
            ? dos_guest_load(vm->Memory + flag_pde_at, 4u) : 0u;
        U32 flag_pte_at = (flag_pde & 1u)
            ? (flag_pde & 0xfffff000u) + (((flag_lin >> 12) & 0x3ffu) * 4u)
            : 0xffffffffu;
        U32 flag_pte = flag_pte_at <= MEM_SIZE - 4u
            ? dos_guest_load(vm->Memory + flag_pte_at, 4u) : 0u;
        U32 flag_phys = (flag_pte & 1u)
            ? (flag_pte & 0xfffff000u) + (flag_lin & 0xfffu) : 0xffffffffu;
        KeLog("[dos-w95-vdd-flag-state] linear=%08x pde@%08x=%08x pte@%08x=%08x phys=%08x value=%08x\n",
              flag_lin, flag_pde_at, flag_pde, flag_pte_at, flag_pte,
              flag_phys, flag_phys <= MEM_SIZE - 4u
                  ? dos_guest_load(vm->Memory + flag_phys, 4u) : 0u);
      }
      /* Classify the VMM32 page table.  A large population of 0x4000 entries
       * means the value is a free/not-present marker rather than a swap-file
       * offset, which changes how the page-fault path should be diagnosed. */
      U32 vmm_pde_at = (vm->Cr3 & 0xfffff000u) + ((0xc0000000u >> 22) * 4u);
      U32 vmm_pde = vmm_pde_at <= MEM_SIZE - 4u
          ? dos_guest_load(vm->Memory + vmm_pde_at, 4u) : 0u;
      U32 vmm_pt = vmm_pde & 0xfffff000u;
      if ((vmm_pde & 1u) && vmm_pt <= MEM_SIZE - 4096u) {
        U32 n4000 = 0, npresent = 0, nother = 0;
        for (unsigned i = 0; i < 1024u; i++) {
          U32 e = dos_guest_load(vm->Memory + vmm_pt + i * 4u, 4u);
          if (e == 0x4000u) n4000++;
          else if (e & 1u) npresent++;
          else nother++;
        }
        U32 p8100 = 0, p229a = 0, p373d = 0, p148c = 0;
        U32 at;
        at = vmm_pt + (((0xc0008100u >> 12) & 0x3ffu) * 4u);
        if (at <= MEM_SIZE - 4u) p8100 = dos_guest_load(vm->Memory + at, 4u);
        at = vmm_pt + (((0xc0229a70u >> 12) & 0x3ffu) * 4u);
        if (at <= MEM_SIZE - 4u) p229a = dos_guest_load(vm->Memory + at, 4u);
        at = vmm_pt + (((0xc0373d62u >> 12) & 0x3ffu) * 4u);
        if (at <= MEM_SIZE - 4u) p373d = dos_guest_load(vm->Memory + at, 4u);
        at = vmm_pt + (((0xc0148cc4u >> 12) & 0x3ffu) * 4u);
        if (at <= MEM_SIZE - 4u) p148c = dos_guest_load(vm->Memory + at, 4u);
        KeLog("[dos-w95-pt-summary] pde=%08x pt=%08x n4000=%u npresent=%u nother=%u pte(c0008100)=%08x pte(c0229a70)=%08x pte(c0373d62)=%08x pte(c0148cc4)=%08x\n",
              vmm_pde, vmm_pt, n4000, npresent, nother,
              p8100, p229a, p373d, p148c);
      }
    }
    for (unsigned i = 0; i < 12u; i++) {
      U32 pointer = dos_debug_read(vm, SS, sp + i * 4u, 32u);
      U32 text_physical = 0;
      if (pointer < 0xc0000000u ||
          !dos_debug_translate(vm, pointer, 48u, &text_physical) ||
          text_physical > MEM_SIZE - 48u)
        continue;
      int printable = 0;
      for (unsigned j = 0; j < 48u; j++) {
        U8 ch = vm->Memory[text_physical + j];
        if (!ch) break;
        if (ch < 32u || ch >= 127u) { printable = 0; break; }
        printable++;
      }
      if (printable >= 4) {
        KeLog("[dos-w95-vmm-error-string] slot=%u ptr=%08x text=", i, pointer);
        for (unsigned j = 0; j < (unsigned)printable; j++)
          KeLog("%c", vm->Memory[text_physical + j]);
        KeLog("\n");
      }
    }
    U32 physical = 0;
    if (dos_debug_translate(vm, 0xc0009c2du, 32u, &physical) &&
        physical <= MEM_SIZE - 32u) {
      KeLog("[dos-w95-vmm-error-code] ");
      for (unsigned i = 0; i < 32u; i++)
        KeLog("%02x%s", vm->Memory[physical + i], i == 31u ? "\n" : " ");
    }
    if (dos_debug_translate(vm, vm->Registers32[DI], 64u, &physical) && physical <= MEM_SIZE - 64u) {
      KeLog("[dos-w95-vmm-error-data] ");
      for (unsigned i = 0; i < 64u; i++)
        KeLog("%02x%s", vm->Memory[physical + i], i == 63u ? "\n" : " ");
    }
    /* One-shot dump of the page-fault path so it can be disassembled from the
     * loaded (compressed VxD) image rather than the on-disk file. */
    static BOOLEAN vmm_code_dumped;
    if (!vmm_code_dumped) {
      vmm_code_dumped = TRUE;
      static const U32 dump_linear[] = {
          0xc0001100u, 0xc00012b8u, 0xc00039b0u, 0xc0008100u,
          0xc0008180u, 0xc0008200u, 0xc0008280u, 0xc0005660u,
          0xc0007fb0u, 0xc0003a80u, 0xc0003ad0u, 0xc0004440u,
          0xc0001400u, 0xc0009c00u, 0xc0229a70u, 0xc0223c20u};
      for (unsigned d = 0; d < sizeof(dump_linear) / sizeof(dump_linear[0]);
           d++) {
        U32 dump_phys = 0;
        if (dos_debug_translate(vm, dump_linear[d], 160u, &dump_phys) &&
            dump_phys <= MEM_SIZE - 160u) {
          KeLog("[dos-w95-vmm-code-dump] linear=%08x phys=%08x\n",
                dump_linear[d], dump_phys);
          for (unsigned i = 0; i < 160u; i++)
            KeLog("%02x%s", vm->Memory[dump_phys + i],
                  (i % 32u == 31u) ? "\n" : " ");
        } else {
          KeLog("[dos-w95-vmm-code-dump] linear=%08x unmapped\n",
                dump_linear[d]);
        }
      }
      static const U32 dump_data[] = {0xc000ea10u, 0xc000ea20u, 0xc000e640u};
      for (unsigned d = 0; d < sizeof(dump_data) / sizeof(dump_data[0]);
           d++) {
        U32 dump_phys = 0;
        if (dos_debug_translate(vm, dump_data[d], 64u, &dump_phys) &&
            dump_phys <= MEM_SIZE - 64u) {
          KeLog("[dos-w95-vmm-data-dump] linear=%08x phys=%08x",
                dump_data[d], dump_phys);
          for (unsigned i = 0; i < 64u; i++)
            KeLog(" %02x", vm->Memory[dump_phys + i]);
          KeLog("\n");
        } else {
          KeLog("[dos-w95-vmm-data-dump] linear=%08x unmapped\n",
                dump_data[d]);
        }
      }
    }
  }
  if (vm->BootDisk && dos_trace_vmm_ud && vm->Segments[CS] == 0x28u &&
      vm->Eip >= 0xc0001200u && vm->Eip < 0xc0001800u) {
    static U32 vmm_exception_trace;
    if (vmm_exception_trace++ < 12000u) {
      KeLog("[dos-vmm-handler] #%u at=%08x op=%02x cpl=%u flags=%08x ss:sp=%04x:%08x ax=%08x cx=%08x\n",
            vmm_exception_trace, vm->CurrentInstructionIp, op, vm->Cpl,
            vm->Eflags, vm->Segments[SS], pm_stack_pointer(vm),
            vm->Registers32[AX], vm->Registers32[CX]);
      if (vmm_exception_trace <= 8u) {
        U32 physical;
        if (dos_debug_translate(vm, vm->CurrentInstructionIp, 8, &physical) && physical <= MEM_SIZE - 8u)
          KeLog("[dos-vmm-handler-bytes] at=%08x bytes=%02x %02x %02x %02x %02x %02x %02x %02x\n",
                vm->CurrentInstructionIp, vm->Memory[physical],
                vm->Memory[physical + 1], vm->Memory[physical + 2],
                vm->Memory[physical + 3], vm->Memory[physical + 4],
                vm->Memory[physical + 5], vm->Memory[physical + 6],
                vm->Memory[physical + 7]);
      }
    }
  }
  /* Keep a separate bounded trace for the first guest instructions after a
   * real #PF. The broad VMM trace can exhaust its quota during normal boot,
   * which otherwise hides the page-fault handler that decides whether to
   * resolve the transition PTE or abort VMM initialization. */
  U32 page_fault_trace_limit = vm->Cr2 == 0xc0373d62u ? 6000u : 64u;
  if (vm->BootDisk && dos_trace_page_fault &&
      dos_page_fault_trace_steps < page_fault_trace_limit) {
    U32 trace_no = ++dos_page_fault_trace_steps;
    U32 fault_address = vm->Cr2;
    U8 saved_exception = vm->PendingException;
    U16 saved_error = vm->PendingExceptionError;
    U32 linear = vm->SegmentCache[CS].Base + vm->CurrentInstructionIp;
    U32 physical = 0;
    U8 bytes[8] = {0};
    if (dos_debug_translate(vm, linear, sizeof(bytes), &physical) &&
        physical <= MEM_SIZE - sizeof(bytes))
      memcpy(bytes, vm->Memory + physical, sizeof(bytes));
    U32 pte_value = 0;
    U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((fault_address >> 22) * 4u);
    if (pde_at <= MEM_SIZE - 4u) {
      U32 pde_value = dos_guest_load(vm->Memory + pde_at, 4u);
      U32 pte_at = (pde_value & 0xfffff000u) + (((fault_address >> 12) & 0x3ffu) * 4u);
      if ((pde_value & 1u) && pte_at <= MEM_SIZE - 4u)
        pte_value = dos_guest_load(vm->Memory + pte_at, 4u);
    }
    vm->Cr2 = fault_address;
    vm->PendingException = saved_exception;
    vm->PendingExceptionError = saved_error;
    KeLog("[dos-page-fault-trace] n=%u at=%04x:%08x op=%02x cpl=%u flags=%08x cr2=%08x pte=%08x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x ss:sp=%04x:%08x bytes=%02x %02x %02x %02x %02x %02x %02x %02x\n",
          trace_no, vm->Segments[CS], vm->CurrentInstructionIp, op,
          vm->Cpl, vm->Eflags, fault_address, pte_value,
          vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX],
          vm->Registers32[DX], vm->Registers32[SI], vm->Registers32[DI],
          vm->Registers32[BP],
          vm->Segments[SS], pm_stack_pointer(vm), bytes[0], bytes[1],
          bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7]);
    if (trace_no == 1015u) {
      U32 descriptor = 0, lists = 0;
      U32 saved_cr2 = vm->Cr2;
      U8 saved_exception = vm->PendingException;
      U16 saved_error = vm->PendingExceptionError;
      int descriptor_mapped = dos_debug_translate(
          vm, vm->Registers32[SI], 32u, &descriptor);
      int lists_mapped = dos_debug_translate(vm, 0xc000ea00u, 64u, &lists);
      vm->Cr2 = saved_cr2;
      vm->PendingException = saved_exception;
      vm->PendingExceptionError = saved_error;
      KeLog("[dos-page-fault-descriptor] esi=%08x mapped=%u physical=%08x bytes=",
            vm->Registers32[SI], (unsigned)descriptor_mapped, descriptor);
      for (U32 i = 0; i < 32u; ++i)
        KeLog("%02x%s", descriptor_mapped && descriptor + i < MEM_SIZE
                                ? vm->Memory[descriptor + i] : 0u,
              i == 31u ? "\n" : " ");
      KeLog("[dos-page-fault-lists] mapped=%u physical=%08x bytes=",
            (unsigned)lists_mapped, lists);
      for (U32 i = 0; i < 64u; ++i)
        KeLog("%02x%s", lists_mapped && lists + i < MEM_SIZE
                                ? vm->Memory[lists + i] : 0u,
              i == 63u ? "\n" : " ");
    }
  }
  if (vm->BootDisk && vm->Segments[CS] == 0x28u &&
      (vm->CurrentInstructionIp == 0xc0223bb0u ||
       vm->CurrentInstructionIp == 0xc0223bb2u ||
       vm->CurrentInstructionIp == 0xc0223bfbu)) {
    U32 physical = 0;
    KeLog("[dos-w95-ios-getddb-return] at=%08x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x flags=%08x ss:sp=%04x:%08x bytes=",
          vm->CurrentInstructionIp, vm->Registers32[AX],
          vm->Registers32[BX], vm->Registers32[CX], vm->Registers32[DX],
          vm->Registers32[SI], vm->Registers32[DI], vm->Eflags,
          vm->Segments[SS], pm_stack_pointer(vm));
    if (dos_debug_translate(vm, vm->CurrentInstructionIp, 24u, &physical) && physical <= MEM_SIZE - 24u) {
      for (unsigned i = 0; i < 24u; i++)
        KeLog("%02x%s", vm->Memory[physical + i], i == 23u ? "\n" : " ");
    } else {
      KeLog("<unmapped>\n");
    }
  }
  /* WAIT is a standalone x87 synchronization instruction. The DOS VM
   * executes x87 operations synchronously, so there is no pending hardware
   * queue to drain here. */
  if (op == 0x9bu) return;
  for (unsigned count = 0; count < 15 && vm->Running; count++) {
    if (op == 0x26) segment_override = ES;
    else if (op == 0x2e) segment_override = CS;
    else if (op == 0x36) segment_override = SS;
    else if (op == 0x3e) segment_override = DS;
    else if (op == 0x64) segment_override = FS;
    else if (op == 0x65) segment_override = GS;
    /* Repeated size-override prefixes are idempotent. Toggle relative to
     * the code segment's default size, not relative to the prior prefix. */
    else if (op == 0x66) operand32 = !default32;
    else if (op == 0x67) address32 = !default32;
    else if (op == 0xf2 || op == 0xf3) rep = op;
    else if (op == 0xf0) { }
    else break;
    op = (U8)protected_fetch(vm, 1);
  }
  if (!vm->Running) return;
  vm->CurrentOpcode = op;
  vm->CurrentRepeatPrefix = (U8)rep;
  unsigned width = operand32 ? 32 : 16;
  if (vm->BootDisk && vm->Segments[CS] == 0x0117u &&
      vm->CurrentInstructionIp >= 0x00006500u &&
      vm->CurrentInstructionIp <= 0x00006530u) {
    static U32 farret_window_trace;
    if (farret_window_trace++ < 128u) {
      U32 sp = pm_stack_pointer(vm);
      U32 linear = vm->SegmentCache[CS].Base + vm->CurrentInstructionIp;
      U32 physical = 0;
      int mapped = dos_debug_translate(vm, linear, 12u, &physical);
      KeLog("[dos-w95-farret-window] n=%u step=%08x at=%04x:%08x op=%02x width=%u cpl=%u ss:sp=%04x:%08x ax=%08x bx=%08x cx=%08x dx=%08x si=%08x di=%08x bp=%08x flags=%08x stack=%08x %08x %08x %08x code=",
          farret_window_trace, vm->Steps, vm->Segments[CS],
          vm->CurrentInstructionIp, op, width, vm->Cpl, vm->Segments[SS],
          sp, vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX],
          vm->Registers32[DX], vm->Registers32[SI], vm->Registers32[DI],
          vm->Registers32[BP], vm->Eflags, dos_debug_read(vm, SS, sp, 32u),
          dos_debug_read(vm, SS, sp + 4u, 32u), dos_debug_read(vm, SS, sp + 8u, 32u),
          dos_debug_read(vm, SS, sp + 12u, 32u));
      for (U32 i = 0; i < 12u; ++i)
        KeLog("%02x%s", mapped && physical + i < MEM_SIZE
                  ? vm->Memory[physical + i] : 0u,
              i == 11u ? "\n" : " ");
    }
  }
  if (vm->BootDisk && (vm->Eflags & 0x00020000u) &&
      vm->Segments[CS] == 0x0410u && vm->Eip >= 0x01cau &&
      vm->Eip <= 0x01e5u) {
    static U32 w95_v86_scan_trace;
    if (w95_v86_scan_trace++ < 96u) {
      U32 linear = vm->SegmentCache[CS].Base + 0x000cu;
      U32 physical = 0;
      int mapped = dos_debug_translate(vm, linear, 2u, &physical);
      U16 compare = mapped && physical <= MEM_SIZE - 2u
          ? (U16)(vm->Memory[physical] |
                  ((U16)vm->Memory[physical + 1u] << 8)) : 0xffffu;
      KeLog("[dos-w95-v86-scan] step=%08x eip=%08x op=%02x bp=%04x csbase=%08x cs0c=%04x linear=%08x mapped=%u physical=%08x flags=%08x bytes=%02x %02x %02x %02x\n",
            vm->Steps, vm->Eip - 1u, op, vm->Registers[BP],
            vm->SegmentCache[CS].Base, compare, linear, mapped, physical,
            vm->Eflags, vm->Memory[linear], vm->Memory[linear + 1u],
            vm->Memory[linear + 2u], vm->Memory[linear + 3u]);
    }
  }
  if (vm->BootDisk && vm->Segments[CS] == 0x28u &&
      vm->CurrentInstructionIp >= 0xc037cd70u &&
      vm->CurrentInstructionIp <= 0xc037cdf0u) {
    static U32 w95_ios_init_trace;
    if (w95_ios_init_trace++ < 128u) {
      U32 trace_physical = 0;
      int trace_mapped = dos_debug_translate(
          vm, vm->CurrentInstructionIp, 16u, &trace_physical);
      U32 sp = pm_stack_pointer(vm);
      KeLog("[dos-w95-ios-init-trace] #%u at=%08x op=%02x width=%u eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x ss:sp=%04x:%08x bytes=",
            w95_ios_init_trace, vm->CurrentInstructionIp, op, width,
            vm->Registers32[AX], vm->Registers32[BX],
            vm->Registers32[CX], vm->Registers32[DX],
            vm->Registers32[SI], vm->Registers32[DI],
            vm->Registers32[BP], vm->Segments[SS], sp);
      for (unsigned i = 0; i < 16u; i++)
        KeLog("%02x%s",
              trace_mapped && trace_physical + i < MEM_SIZE
                  ? vm->Memory[trace_physical + i] : 0,
              i == 15u ? "\n" : " ");
      if (vm->CurrentInstructionIp == 0xc037cdddu) {
        static U32 w95_lol_dumps;
        U32 lol_phys = 0xffffffffu, cnt_phys = 0xffffffffu;
        int lol_mapped = dos_debug_translate(vm, 0x6022u, 1u, &lol_phys);
        int cnt_mapped = dos_debug_translate(vm, 0x6043u, 1u, &cnt_phys);
        if (w95_lol_dumps++ < 2u) {
          KeLog("[dos-w95-lol] cr3=%08x cr0=%08x pm=%u cpl=%u ds=%04x dsbase=%08x lolmap=%d lolphys=%08x cntmap=%d cntphys=%08x identity=%02x phys6043=%02x\n",
                vm->Cr3, vm->Cr0, (unsigned)vm->ProtectedMode, vm->Cpl,
                vm->Segments[DS], vm->SegmentCache[DS].Base, lol_mapped,
                lol_phys, cnt_mapped, cnt_phys, vm->Memory[0x6043],
                cnt_mapped && cnt_phys < MEM_SIZE
                    ? vm->Memory[cnt_phys] : 0xffu);
          KeLog("[dos-w95-lol-bytes] phys6022=");
          for (unsigned i = 0; i < 0x30u; i++)
            KeLog("%02x%s", vm->Memory[0x6022u + i],
                  i == 0x2fu ? "\n" : " ");
          KeLog("[dos-w95-lol-mapped] ");
          for (unsigned i = 0; i < 0x30u; i++) {
            U32 p = 0;
            int ok = dos_debug_translate(vm, 0x6022u + i, 1u, &p);
            KeLog("%02x%s", ok && p < MEM_SIZE ? vm->Memory[p] : 0xffu,
                  i == 0x2fu ? "\n" : " ");
          }
          KeLog("[dos-w95-lol-seg] ds:6022=");
          for (unsigned i = 0; i < 0x30u; i++)
            KeLog("%02x%s", (unsigned)dos_debug_read(vm, DS, 0x6022u + i, 8u),
                  i == 0x2fu ? "\n" : " ");
          static const U32 low_probe[] = {
              0x0000u, 0x0400u, 0x0500u, 0x1000u, 0x6000u, 0x6022u,
              0x7000u, 0x7200u, 0x7600u, 0x7c00u, 0xa0000u, 0xb8000u,
              0xc0000u, 0x100000u};
          for (unsigned i = 0; i < sizeof(low_probe) / sizeof(low_probe[0]); i++) {
            U32 p = 0;
            int ok = dos_debug_translate(vm, low_probe[i], 8u, &p);
            KeLog("[dos-w95-lowmap] linear=%08x mapped=%d phys=%08x bytes=%02x %02x %02x %02x %02x %02x %02x %02x\n",
                  low_probe[i], ok, p,
                  ok && p < MEM_SIZE ? vm->Memory[p] : 0,
                  ok && p + 1u < MEM_SIZE ? vm->Memory[p + 1u] : 0,
                  ok && p + 2u < MEM_SIZE ? vm->Memory[p + 2u] : 0,
                  ok && p + 3u < MEM_SIZE ? vm->Memory[p + 3u] : 0,
                  ok && p + 4u < MEM_SIZE ? vm->Memory[p + 4u] : 0,
                  ok && p + 5u < MEM_SIZE ? vm->Memory[p + 5u] : 0,
                  ok && p + 6u < MEM_SIZE ? vm->Memory[p + 6u] : 0,
                  ok && p + 7u < MEM_SIZE ? vm->Memory[p + 7u] : 0);
          }
          if (cnt_mapped && cnt_phys < MEM_SIZE) {
            U32 page = cnt_phys & 0xfffff000u;
            KeLog("[dos-w95-lowmap-page] phys=%08x nonzero=", page);
            unsigned nonzero = 0;
            for (unsigned i = 0; i < 0x1000u; i++)
              if (vm->Memory[page + i]) nonzero++;
            KeLog("%u first=", nonzero);
            for (unsigned i = 0; i < 0x40u; i++)
              KeLog("%02x%s", vm->Memory[page + i],
                    i == 0x3fu ? "\n" : " ");
          }
        }
      }
    }
  }

  /* DOS/4G clients use IN/OUT for VGA, PIT, PIC and the 8042. Never execute
   * host port instructions: route every guest access through the virtual PC. */
  if (op == 0xe4 || op == 0xe5 || op == 0xec || op == 0xed) {
    U16 port = (op == 0xe4 || op == 0xe5)
                   ? (U16)protected_fetch(vm, 1) : (U16)pm_register(vm, DX, 16);
    unsigned io_width = (op == 0xe4 || op == 0xec) ? 8u : width;
    if (protected_io_fault(vm, port, io_width / 8u)) return;
    pm_set_register(vm, AX, io_width, DosPortIn(vm, port, io_width));
    return;
  }
  if (op == 0xe6 || op == 0xe7 || op == 0xee || op == 0xef) {
    U16 port = (op == 0xe6 || op == 0xe7)
                   ? (U16)protected_fetch(vm, 1) : (U16)pm_register(vm, DX, 16);
    unsigned io_width = (op == 0xe6 || op == 0xee) ? 8u : width;
    if (protected_io_fault(vm, port, io_width / 8u)) return;
    DosPortOut(vm, port, pm_register(vm, AX, io_width), io_width);
    return;
  }
  if (op >= 0x6c && op <= 0x6f) {
    unsigned io_width = (op & 1u) ? width : 8u;
    unsigned bytes = io_width / 8u;
    unsigned address_width = address32 ? 32u : 16u;
    U32 count = rep ? pm_register(vm, CX, address_width) : 1u;
    U32 si = pm_register(vm, SI, address_width);
    U32 di = pm_register(vm, DI, address_width);
    U16 port = (U16)pm_register(vm, DX, 16);
    unsigned source_segment = segment_override >= 0 ?
                              (unsigned)segment_override : DS;
    if (count && protected_io_fault(vm, port, bytes)) return;
    if (count > 0x100000u) {
      fail("DOSVM: excessive protected string I/O count\r\n");
      return;
    }
    for (U32 i = 0; i < count && vm->Running; i++) {
      if (op == 0x6c || op == 0x6d) {
        U32 value = DosPortIn(vm, port, io_width);
        if (!pm_write(vm, ES, di, io_width, value)) return;
      } else {
        U32 value = pm_read(vm, source_segment, si, io_width);
        if (!vm->Running) return;
        DosPortOut(vm, port, value, io_width);
      }
      INT32 delta = (vm->Eflags & DF) ? -(INT32)bytes : (INT32)bytes;
      if (op == 0x6c || op == 0x6d)
        di = address_width == 32 ? di + (U32)delta : (U16)(di + delta);
      else
        si = address_width == 32 ? si + (U32)delta : (U16)(si + delta);
    }
    if (op == 0x6c || op == 0x6d)
      pm_set_register(vm, DI, address_width, di);
    else
      pm_set_register(vm, SI, address_width, si);
    if (rep) pm_set_register(vm, CX, address_width, 0);
    return;
  }

  if (op == 0x06 || op == 0x0e || op == 0x16 || op == 0x1e) {
    unsigned index = op == 0x06 ? ES : op == 0x0e ? CS : op == 0x16 ? SS : DS;
    pm_push(vm, vm->Segments[index], width);
    return;
  }
  if (op == 0x07 || op == 0x17 || op == 0x1f) {
    unsigned index = op == 0x07 ? ES : op == 0x17 ? SS : DS;
    U16 selector = (U16)pm_pop(vm, width);
    if (vm->Eflags & 0x00020000u) pm_set_v86_segment(vm, index, selector);
    else pm_load_segment(vm, index, selector);
    return;
  }
  if (op >= 0xb0 && op <= 0xb7) {
    pm_set_register(vm, op & 7, 8, protected_fetch(vm, 1));
    return;
  }
  if (op >= 0xb8 && op <= 0xbf) {
    U32 immediate = protected_fetch(vm, width / 8);
    pm_set_register(vm, op & 7, width, immediate);
    return;
  }
  if (op <= 0x3d && ((op & 7u) == 4u || (op & 7u) == 5u)) {
    unsigned alu_width = (op & 1u) ? width : 8u;
    unsigned operation = (op >> 3) & 7u;
    U32 immediate = protected_fetch(vm, alu_width / 8u);
    U32 result = pm_alu(vm, operation, pm_register(vm, AX, alu_width),
                        immediate, alu_width);
    if (operation != 7u) pm_set_register(vm, AX, alu_width, result);
    return;
  }
  if (op >= 0x50 && op <= 0x57) {
    pm_push(vm, pm_register(vm, op & 7, width), width);
    return;
  }
  if (op >= 0x58 && op <= 0x5f) {
    pm_set_register(vm, op & 7, width, pm_pop(vm, width));
    return;
  }
  if (op >= 0x40 && op <= 0x4f) {
    unsigned reg = op & 7;
    U32 old_cf = vm->Eflags & CF;
    U32 result = pm_alu(vm, op < 0x48 ? 0 : 5, pm_register(vm, reg, width), 1, width);
    vm->Eflags = (vm->Eflags & ~CF) | old_cf;
    pm_set_register(vm, reg, width, result);
    return;
  }
  if (op == 0x69 || op == 0x6b) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    U32 source = pm_read_rm(vm, m, width);
    INT64 immediate = op == 0x6b ? (INT8)protected_fetch(vm, 1)
                      : width == 32 ? (INT32)protected_fetch(vm, 4)
                                    : (INT16)protected_fetch(vm, 2);
    INT64 product = (width == 32 ? (INT64)(INT32)source
                                 : (INT64)(INT16)source) * immediate;
    pm_set_register(vm, m.reg, width, (U32)product);
    int overflow = width == 32 ? product != (INT64)(INT32)product
                               : product != (INT64)(INT16)product;
    vm->Eflags = (vm->Eflags & ~(CF | OF)) | (overflow ? CF | OF : 0);
    vm->Flags = (U16)vm->Eflags;
    return;
  }
  if (op == 0xfe) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    if (m.reg > 1u) {
      /* FE /2-/7 are undefined encodings. Let the guest's #UD handler
       * inspect the instruction, as a real 386 does, instead of killing the
       * whole DOS VM. This also keeps stale or aliased code fetches diagnosable
       * through the guest exception path. */
      if (!queue_invalid_opcode(vm))
        fail("DOSVM: unhandled protected invalid opcode\r\n");
      return;
    }
    U32 old_cf = vm->Eflags & CF;
    U32 value = pm_alu(vm, m.reg ? 5u : 0u, pm_read_rm(vm, m, 8), 1, 8);
    vm->Eflags = (vm->Eflags & ~CF) | old_cf;
    pm_write_rm(vm, m, 8, value);
    return;
  }
  if (op == 0xf6 || op == 0xf7) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    unsigned operand_width = op == 0xf6 ? 8u : width;
    U32 value = pm_read_rm(vm, m, operand_width);
    if (m.reg <= 1u) {
      pm_alu(vm, 4, value, protected_fetch(vm, operand_width / 8u), operand_width);
    } else if (m.reg == 2u) {
      pm_write_rm(vm, m, operand_width, ~value);
    } else if (m.reg == 3u) {
      pm_write_rm(vm, m, operand_width, pm_alu(vm, 5, 0, value, operand_width));
    } else if (m.reg == 4u || m.reg == 5u) {
      U64 product;
      int overflow;
      if (m.reg == 4u) {
        product = (U64)pm_register(vm, AX, operand_width) * value;
        overflow = !!(product >> operand_width);
      } else {
        INT64 left = operand_width == 8 ? (INT8)vm->Registers[AX]
                   : operand_width == 16 ? (INT16)vm->Registers[AX] : (INT32)vm->Registers32[AX];
        INT64 right = operand_width == 8 ? (INT8)value
                    : operand_width == 16 ? (INT16)value : (INT32)value;
        INT64 signed_product = left * right;
        product = (U64)signed_product;
        overflow = operand_width == 8 ? signed_product < -128 || signed_product > 127
                 : operand_width == 16 ? signed_product < -32768 || signed_product > 32767
                 : signed_product < -2147483648LL || signed_product > 2147483647LL;
      }
      if (operand_width == 8)
        pm_set_register(vm, AX, 16, (U16)product);
      else {
        pm_set_register(vm, AX, operand_width, (U32)product);
        pm_set_register(vm, DX, operand_width, (U32)(product >> operand_width));
      }
      vm->Eflags = (vm->Eflags & ~(CF | OF)) | (overflow ? CF | OF : 0);
      vm->Flags = (U16)vm->Eflags;
    } else {
      if (!value) { fail("DOSVM: protected divide by zero\r\n"); return; }
      U64 dividend = operand_width == 8 ? vm->Registers[AX]
                   : operand_width == 16 ? ((U32)vm->Registers[DX] << 16) | vm->Registers[AX]
                   : ((U64)vm->Registers32[DX] << 32) | vm->Registers32[AX];
      U64 quotient, remainder;
      if (m.reg == 6u) {
        quotient = dividend / value;
        remainder = dividend % value;
        if (quotient > (operand_width == 8 ? 0xffu : operand_width == 16 ? 0xffffu : 0xffffffffu)) {
          fail("DOSVM: protected divide overflow\r\n"); return;
        }
      } else {
        INT64 numerator = operand_width == 8 ? (INT16)dividend
                        : operand_width == 16 ? (INT32)dividend : (INT64)dividend;
        INT64 divisor = operand_width == 8 ? (INT8)value
                      : operand_width == 16 ? (INT16)value : (INT32)value;
        if (numerator == (-9223372036854775807LL - 1LL) && divisor == -1) {
          fail("DOSVM: protected divide overflow\r\n"); return;
        }
        INT64 q = numerator / divisor, rem = numerator % divisor;
        if ((operand_width == 8 && (q < -128 || q > 127)) ||
            (operand_width == 16 && (q < -32768 || q > 32767)) ||
            (operand_width == 32 && (q < -2147483648LL || q > 2147483647LL))) {
          fail("DOSVM: protected divide overflow\r\n"); return;
        }
        quotient = (U64)q;
        remainder = (U64)rem;
      }
      if (operand_width == 8)
        pm_set_register(vm, AX, 16, (U16)(((U8)remainder << 8) | (U8)quotient));
      else {
        pm_set_register(vm, AX, operand_width, (U32)quotient);
        pm_set_register(vm, DX, operand_width, (U32)remainder);
      }
    }
    return;
  }
  if (op >= 0x70 && op <= 0x7f) {
    INT32 displacement = (INT8)protected_fetch(vm, 1);
    if (condition_flags(vm->Eflags, op & 15)) pm_set_near_ip(vm, vm->Eip + displacement, width);
    return;
  }
  if (op == 0x90) return;
  if (op >= 0x91 && op <= 0x97) {
    U32 old_accumulator = pm_register(vm, AX, width);
    U32 old_operand = pm_register(vm, op & 7u, width);
    pm_set_register(vm, AX, width, old_operand);
    pm_set_register(vm, op & 7u, width, old_accumulator);
    return;
  }
  if (op == 0x98) {
    pm_set_register(vm, AX, width, operand32 ? (U32)(INT32)(INT16)vm->Registers[AX]
                                           : (U16)(INT16)(INT8)vm->Registers[AX]);
    return;
  }
  if (op == 0x99) {
    pm_set_register(vm, DX, width, operand32 ? (vm->Registers32[AX] & 0x80000000u ? 0xffffffffu : 0u)
                                           : (vm->Registers[AX] & 0x8000u ? 0xffffu : 0u));
    return;
  }
  if (op == 0xd4 || op == 0xd5) {
    /* AAM/AAD are ordinary 8086 instructions and remain valid in
     * protected mode.  DOSBox's normal CPU core decodes the immediate radix
     * for both opcodes (the default radix is encoded by the guest as 0x0a).
     */
    U8 radix = (U8)protected_fetch(vm, 1);
    U8 al = (U8)pm_register(vm, AX, 8);
    if (op == 0xd4) {
      if (!radix) {
        vm->Eip = vm->CurrentInstructionIp;
        if (!queue_protected_fault(vm, 0, 0))
          fail("DOSVM: unable to deliver AAM divide error\r\n");
        return;
      }
      U8 ah = (U8)pm_register(vm, 4, 8);
      pm_set_register(vm, 4, 8, (U8)(ah / radix));
      al = (U8)(al % radix);
      pm_set_register(vm, AX, 8, al);
    } else {
      al = (U8)(al + (U16)pm_register(vm, 4, 8) * radix);
      pm_set_register(vm, AX, 8, al);
      pm_set_register(vm, 4, 8, 0);
    }
    vm->Eflags &= ~(CF | OF | AF | SF | ZF | 4u);
    vm->Eflags |= 2u;
    if (!al) vm->Eflags |= ZF;
    if (al & 0x80u) vm->Eflags |= SF;
    if (parity(al)) vm->Eflags |= 4u;
    vm->Flags = (U16)vm->Eflags;
    return;
  }
  if (op == 0x9e) { /* SAHF */
    vm->Eflags = (vm->Eflags & ~0xd5u) |
                 (pm_register(vm, 4, 8) & 0xd5u) | 2u;
    vm->Flags = (U16)vm->Eflags;
    return;
  }
  if (op == 0x9f) { /* LAHF */
    pm_set_register(vm, 4, 8, vm->Eflags);
    return;
  }
  /* Win95 keeps CR0.EM set while running its VMM and reflects client x87
   * instructions through #NM. The VMM itself must still be able to use the
   * software-backed FPU; delivering its CPL0 #NM through the client's LDT
   * gate is invalid and would fault before the guest handler can run. TS
   * remains a task-switch trap at every privilege level. */
  if (vm->BootDisk && op >= 0xd8u && op <= 0xdfu &&
      ((vm->Cr0 & 8u) || ((vm->Cr0 & 4u) && vm->Cpl != 0u))) {
    KeLog("[dos-w95-x87-nm] at=%04x:%08x op=%02x cr0=%08x cpl=%u flags=%08x\n",
          vm->Segments[CS], vm->CurrentInstructionIp, op, vm->Cr0,
          vm->Cpl, vm->Eflags);
    if (!queue_protected_fault(vm, 7u, 0u)) fail("DOSVM: unable to deliver x87 #NM\r\n");
    return;
  }
  if (op == 0xdb) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    if (m.is_reg && m.reg == 4 && m.rm <= 4) {
      if (m.rm == 2) { /* FNCLEX */
        if (!vm->FpuInitialized) x87_initialize(vm);
        __asm__ volatile("fnclex" : : : "memory");
        x87_capture_status(vm);
      } else if (m.rm == 3) { /* FNINIT */
        x87_initialize(vm);
      }
      return;
    }
    KeLog("[dos] unsupported x87 DB /%u mod=%u rm=%u at CS=%04x EIP=%08x\n",
          m.reg, m.mod, m.rm, vm->Segments[CS], vm->Eip);
    fail("DOSVM: unsupported x87 instruction\r\n");
    return;
  }
  if (op == 0xde) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    if (!m.is_reg) {
      /* DOSBox's x87 ESC path treats DE /0..7 as signed 16-bit integer
       * arithmetic against ST(0). Windows 95 uses this while probing its
       * protected-mode FPU support. */
      if (!vm->FpuInitialized) x87_initialize(vm);
      x87_apply_control(vm);
      U16 operand = (U16)pm_read_rm(vm, m, 16u);
      x87_integer_arithmetic(0xdeu, m.reg, operand, 16u);
      x87_capture_status(vm);
      return;
    }
    KeLog("[dos] unsupported protected x87 DE register /%u rm=%u at CS=%04x EIP=%08x\n",
          m.reg, m.rm, vm->Segments[CS], vm->CurrentInstructionIp);
    fail("DOSVM: unsupported protected x87 DE register instruction\r\n");
    return;
  }
  if (op == 0xdd) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    if (!m.is_reg && m.reg == 0) { /* FLD m64fp */
      U64 value = 0;
      for (unsigned i = 0; i < sizeof(value); i++) {
        U32 physical;
        if (m.offset > 0xffffffffu - i ||
            !protected_linear(vm, m.segment, m.offset + i, 1u, 0, 0,
                              &physical)) {
          if (!vm->PendingException)
            queue_protected_fault(vm, m.segment == SS ? 12u : 13u, 0u);
          return;
        }
        value |= (U64)vm->Memory[physical] << (i * 8u);
      }
      if (!vm->FpuInitialized) x87_initialize(vm);
      x87_apply_control(vm);
      __asm__ volatile("fldl %0" : : "m"(value) : "memory");
      x87_capture_status(vm);
      return;
    }
    if (!m.is_reg && m.reg == 7) { /* FNSTSW m16 */
      pm_write_rm(vm, m, 16, vm->FpuStatus);
      return;
    }
    if (!m.is_reg && (m.reg == 4 || m.reg == 6)) { /* FRSTOR / FNSAVE */
      U8 state[108], guest_state[94];
      U32 physical[108];
      U32 size = operand32 ? sizeof(state) : sizeof(guest_state);
      int save = m.reg == 6;
      U8 *guest = operand32 ? state : guest_state;
      for (U32 i = 0; i < size; i++) {
        if (m.offset > 0xffffffffu - i ||
            !protected_linear(vm, m.segment, m.offset + i, 1u, save, 0, &physical[i])) {
          if (!queue_protected_fault(vm, m.segment == SS ? 12u : 13u, 0u))
            fail("DOSVM: x87 state operand is outside its segment\r\n");
          return;
        }
      }
      if (!vm->FpuInitialized) x87_initialize(vm);
      if (save) {
        __asm__ volatile("fnsave %0" : "=m"(state) : : "memory");
        state[0] = (U8)vm->FpuControl;
        state[1] = (U8)(vm->FpuControl >> 8);
        if (!operand32) x87_state108_to_guest94(state, guest_state);
        for (U32 i = 0; i < size; i++) vm->Memory[physical[i]] = guest[i];
        vm->FpuControl = 0x037fu;
      } else {
        for (U32 i = 0; i < size; i++) guest[i] = vm->Memory[physical[i]];
        if (!operand32) x87_state16_to_host108(guest_state, state);
        vm->FpuControl = word(state);
        state[0] |= 0x3fu;
        __asm__ volatile("frstor %0" : : "m"(state) : "memory");
      }
      x87_capture_status(vm);
      return;
    }
    KeLog("[dos] unsupported x87 DD /%u mod=%u rm=%u at CS=%04x EIP=%08x\n",
          m.reg, m.mod, m.rm, vm->Segments[CS], vm->Eip);
    fail("DOSVM: unsupported x87 instruction\r\n");
    return;
  }
  if (op == 0xd9) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    if (m.is_reg) {
      if (!vm->FpuInitialized) x87_initialize(vm);
      x87_apply_control(vm);
      if (m.reg == 0) {
        switch (m.rm) {
#define PM_D9_ST_LOAD(n) case n: __asm__ volatile("fld %%st(" #n ")" : : : "memory"); break
          PM_D9_ST_LOAD(0); PM_D9_ST_LOAD(1); PM_D9_ST_LOAD(2); PM_D9_ST_LOAD(3);
          PM_D9_ST_LOAD(4); PM_D9_ST_LOAD(5); PM_D9_ST_LOAD(6); PM_D9_ST_LOAD(7);
#undef PM_D9_ST_LOAD
        }
      } else if (m.reg == 1) {
        switch (m.rm) {
#define PM_D9_ST_XCH(n) case n: __asm__ volatile("fxch %%st(" #n ")" : : : "memory"); break
          PM_D9_ST_XCH(0); PM_D9_ST_XCH(1); PM_D9_ST_XCH(2); PM_D9_ST_XCH(3);
          PM_D9_ST_XCH(4); PM_D9_ST_XCH(5); PM_D9_ST_XCH(6); PM_D9_ST_XCH(7);
#undef PM_D9_ST_XCH
        }
      } else if (m.reg == 2 && m.rm == 0) {
        __asm__ volatile("fnop" : : : "memory");
      } else if (m.reg == 4) {
        switch (m.rm) {
        case 0: __asm__ volatile("fchs" : : : "memory"); break;
        case 1: __asm__ volatile("fabs" : : : "memory"); break;
        case 4: __asm__ volatile("ftst" : : : "memory"); break;
        case 5: __asm__ volatile("fxam" : : : "memory"); break;
        default: goto unsupported_pm_d9;
        }
      } else if (m.reg == 5) {
        switch (m.rm) {
        case 0: __asm__ volatile("fld1" : : : "memory"); break;
        case 1: __asm__ volatile("fldl2t" : : : "memory"); break;
        case 2: __asm__ volatile("fldl2e" : : : "memory"); break;
        case 3: __asm__ volatile("fldpi" : : : "memory"); break;
        case 4: __asm__ volatile("fldlg2" : : : "memory"); break;
        case 5: __asm__ volatile("fldln2" : : : "memory"); break;
        case 6: __asm__ volatile("fldz" : : : "memory"); break;
        default: goto unsupported_pm_d9;
        }
      } else if (m.reg == 6) {
        switch (m.rm) {
        case 0: __asm__ volatile("f2xm1" : : : "memory"); break;
        case 1: __asm__ volatile("fyl2x" : : : "memory"); break;
        case 2: __asm__ volatile("fptan" : : : "memory"); break;
        case 3: __asm__ volatile("fpatan" : : : "memory"); break;
        case 4: __asm__ volatile("fxtract" : : : "memory"); break;
        case 5: __asm__ volatile("fprem1" : : : "memory"); break;
        case 6: __asm__ volatile("fdecstp" : : : "memory"); break;
        case 7: __asm__ volatile("fincstp" : : : "memory"); break;
        }
      } else if (m.reg == 7) {
        switch (m.rm) {
        case 0: __asm__ volatile("fprem" : : : "memory"); break;
        case 1: __asm__ volatile("fyl2xp1" : : : "memory"); break;
        case 2: __asm__ volatile("fsqrt" : : : "memory"); break;
        case 3: __asm__ volatile("fsincos" : : : "memory"); break;
        case 4: __asm__ volatile("frndint" : : : "memory"); break;
        case 5: __asm__ volatile("fscale" : : : "memory"); break;
        case 6: __asm__ volatile("fsin" : : : "memory"); break;
        case 7: __asm__ volatile("fcos" : : : "memory"); break;
        }
      } else {
unsupported_pm_d9:
        KeLog("[dos] unsupported protected x87 D9 /%u rm=%u at CS=%04x EIP=%08x\n",
              m.reg, m.rm, vm->Segments[CS], vm->CurrentInstructionIp);
        fail("DOSVM: unsupported x87 instruction\r\n");
      }
      return;
    }
    U16 control = vm->FpuControl ? vm->FpuControl : 0x037fu;
    if (!m.is_reg && m.reg == 5) { /* FLDCW m16 */
      vm->FpuControl = (U16)pm_read_rm(vm, m, 16);
      return;
    }
    if (!m.is_reg && m.reg == 7) { /* FNSTCW m16 */
      pm_write_rm(vm, m, 16, control);
      return;
    }
    KeLog("[dos] unsupported x87 D9 /%u mod=%u rm=%u at CS=%04x EIP=%08x\n",
          m.reg, m.mod, m.rm, vm->Segments[CS], vm->Eip);
    fail("DOSVM: unsupported x87 instruction\r\n");
    return;
  }
  if (op == 0x68 || op == 0x6a) {
    U32 value = op == 0x68 ? protected_fetch(vm, width / 8)
                           : (U32)(INT32)(INT8)protected_fetch(vm, 1);
    pm_push(vm, value, width);
    return;
  }
  if (op == 0x60) {
    U32 original_sp = operand32 ? vm->Registers32[SP] : vm->Registers[SP];
    if (!pm_push(vm, pm_register(vm, AX, width), width) ||
        !pm_push(vm, pm_register(vm, CX, width), width) ||
        !pm_push(vm, pm_register(vm, DX, width), width) ||
        !pm_push(vm, pm_register(vm, BX, width), width) ||
        !pm_push(vm, original_sp, width) ||
        !pm_push(vm, pm_register(vm, BP, width), width) ||
        !pm_push(vm, pm_register(vm, SI, width), width) ||
        !pm_push(vm, pm_register(vm, DI, width), width))
      return;
    return;
  }
  if (op == 0x61) {
    pm_set_register(vm, DI, width, pm_pop(vm, width)); pm_set_register(vm, SI, width, pm_pop(vm, width));
    pm_set_register(vm, BP, width, pm_pop(vm, width)); (void)pm_pop(vm, width);
    pm_set_register(vm, BX, width, pm_pop(vm, width)); pm_set_register(vm, DX, width, pm_pop(vm, width));
    pm_set_register(vm, CX, width, pm_pop(vm, width)); pm_set_register(vm, AX, width, pm_pop(vm, width));
    return;
  }
  if (op == 0x9c) {
    if ((vm->Eflags & 0x00020000u) && ((vm->Eflags >> 12) & 3u) < 3u) {
      if (!queue_protected_fault(vm, 13, 0))
        fail("DOSVM: virtual-8086 PUSHF privilege fault\r\n");
      return;
    }
    pm_push(vm, (vm->Eflags & 0x00fcffffu) | 2u, width);
    return;
  }
  if (op == 0x9d) {
    if ((vm->Eflags & 0x00020000u) && ((vm->Eflags >> 12) & 3u) < 3u) {
      vm->Eip = vm->CurrentInstructionIp;
      if (!queue_protected_fault(vm, 13, 0))
        fail("DOSVM: virtual-8086 POPF privilege fault\r\n");
      return;
    }
    U32 value = pm_pop(vm, width);
    if (vm->Eflags & 0x00020000u) {
      /* DOSBox preserves IOPL and VM when POPF executes inside V86. */
      U32 mask = width == 16 ? 0x00004fd5u : 0x00244fd5u;
      vm->Eflags = (vm->Eflags & ~mask) | (value & mask);
    } else {
      vm->Eflags = width == 16 ? ((vm->Eflags & 0xffff0000u) | (value & 0xffffu))
                              : value;
    }
    vm->Eflags |= 2u;
    vm->Flags = (U16)vm->Eflags;
    return;
  }
  if (op == 0xd7) {
    pm_xlat(vm, segment_override >= 0 ? (unsigned)segment_override : DS, address32);
    return;
  }
  if (op >= 0xa0 && op <= 0xa3) {
    U32 offset = protected_fetch(vm, address32 ? 4 : 2);
    unsigned w = (op & 1u) ? width : 8;
    if (op == 0xa0 || op == 0xa1)
      pm_set_register(vm, AX, w, pm_read(vm, segment_override >= 0 ? segment_override : DS,
                                     offset, w));
    else
      pm_write(vm, segment_override >= 0 ? segment_override : DS, offset, w,
               pm_register(vm, AX, w));
    return;
  }
  if (op == 0xa8 || op == 0xa9) {
    unsigned w = op == 0xa8 ? 8 : width;
    pm_alu(vm, 4, pm_register(vm, AX, w), protected_fetch(vm, w / 8), w);
    return;
  }
  if (op >= 0xa4 && op <= 0xaf && op != 0xa8 && op != 0xa9) {
    unsigned element = (op & 1u) ? width / 8 : 1;
    U32 count = rep ? (address32 ? vm->Registers32[CX] : vm->Registers[CX]) : 1;
    U32 remaining = count > 4096u ? count - 4096u : 0;
    int comparison_stopped = 0;
    if (count > 4096u) count = 4096u;
    U32 si = address32 ? vm->Registers32[SI] : vm->Registers[SI], di = address32 ? vm->Registers32[DI] : vm->Registers[DI];
    if (rep && count && (op == 0xa4 || op == 0xa5 || op == 0xaa || op == 0xab)) {
      U32 source_linear = 0, destination_linear = 0, span_bytes = 0, destination_bytes = 0;
      int backwards = !!(vm->Eflags & DF);
      U32 chunk_count = count;
      if (chunk_count > 4096u) chunk_count = 4096u;
      int destination_ok = dos_string_span(vm, ES, di, chunk_count, element,
                                           address32, backwards, 1,
                                           &destination_linear, &destination_bytes);
      unsigned bulk_source_segment = segment_override >= 0 ?
                                     (unsigned)segment_override : DS;
      int source_ok = (op == 0xaa || op == 0xab) ||
                      dos_string_span(vm, bulk_source_segment, si, chunk_count, element,
                                      address32, backwards, 0,
                                      &source_linear, &span_bytes);
      if (vm->BootDisk && (op == 0xa4 || op == 0xa5) && destination_ok &&
          destination_linear < 0x72be0u &&
          destination_bytes > 0x68be0u - (destination_linear < 0x68be0u ? destination_linear : 0x68be0u)) {
        static U32 vmm32_pm_target_copy_logs;
        if (vmm32_pm_target_copy_logs++ < 32u)
          KeLog("[dos-w95-vmm32-pm-target-copy] step=%08x from=%08x to=%08x bytes=%08x source_ok=%u first=%02x%02x%02x%02x\n",
                vm->Steps, source_ok ? source_linear : 0xffffffffu,
                destination_linear, destination_bytes, source_ok,
                source_ok ? vm->Memory[source_linear] : 0u,
                source_ok ? vm->Memory[source_linear + (span_bytes > 1u)] : 0u,
                source_ok ? vm->Memory[source_linear + (span_bytes > 2u ? 2u : 0u)] : 0u,
                source_ok ? vm->Memory[source_linear + (span_bytes > 3u ? 3u : 0u)] : 0u);
      }
      if (vm->BootDisk && (op == 0xa4 || op == 0xa5) && source_ok &&
          source_linear >= 0x0a000u && source_linear < 0x0e000u) {
        static U32 vmm32_pm_buffer_copy_logs;
        if (vmm32_pm_buffer_copy_logs++ < 64u)
          KeLog("[dos-w95-vmm32-pm-buffer-copy] step=%08x from=%08x to=%08x bytes=%08x first=%02x%02x%02x%02x\n",
                vm->Steps, source_linear, destination_linear, span_bytes,
                vm->Memory[source_linear], vm->Memory[source_linear + (span_bytes > 1u)],
                vm->Memory[source_linear + (span_bytes > 2u ? 2u : 0u)],
                vm->Memory[source_linear + (span_bytes > 3u ? 3u : 0u)]);
      }
      if (destination_ok && source_ok &&
          ((op == 0xaa || op == 0xab) ||
           ((source_linear + span_bytes <= destination_linear ||
             destination_linear + destination_bytes <= source_linear) &&
            span_bytes == destination_bytes))) {
        if (vm->BootDisk && destination_linear < 0x5cc8u &&
            destination_linear + destination_bytes > 0x3375u) {
          static U32 watched_bulk_writes;
          if (watched_bulk_writes++ < 128u)
            KeLog("[dos-w95-v86-bulk-write] step=%08x ip=%04x op=%02x from=%08x to=%08x bytes=%08x source=%02x%02x%02x%02x fill=%08x\n",
                  vm->Steps, vm->CurrentInstructionIp, op,
                  source_ok ? source_linear : 0xffffffffu,
                  destination_linear, destination_bytes,
                  source_ok ? vm->Memory[source_linear] : 0u,
                  source_ok ? vm->Memory[source_linear + (span_bytes > 1u)] : 0u,
                  source_ok ? vm->Memory[source_linear + (span_bytes > 2u ? 2u : 0u)] : 0u,
                  source_ok ? vm->Memory[source_linear + (span_bytes > 3u ? 3u : 0u)] : 0u,
                  pm_register(vm, AX, element * 8u));
        }
        if (vm->BootDisk && destination_linear < 0x72be0u &&
            destination_linear + destination_bytes > 0x68be0u) {
          static U32 vmm32_pm_copy_logs;
          if (vmm32_pm_copy_logs++ < 32u)
            KeLog("[dos-w95-vmm32-pm-copy] step=%08x from=%08x to=%08x bytes=%08x source=%02x%02x%02x%02x\n",
                  vm->Steps, source_linear, destination_linear, span_bytes,
                  vm->Memory[source_linear], vm->Memory[source_linear + (span_bytes > 1u)],
                  vm->Memory[source_linear + (span_bytes > 2u ? 2u : 0u)],
                  vm->Memory[source_linear + (span_bytes > 3u ? 3u : 0u)]);
        }
        if (op == 0xa4 || op == 0xa5) {
          /* Go through guest linear translation for every page. A REP may
           * cross non-contiguous physical frames and its writes to page
           * tables must be visible to subsequent guest translations. */
          U32 source_start = backwards
              ? si - (chunk_count - 1u) * element : si;
          U32 destination_start = backwards
              ? di - (chunk_count - 1u) * element : di;
          for (U32 index = 0; index < span_bytes; index++) {
            U32 offset = backwards ? span_bytes - 1u - index : index;
            U32 source_physical, destination_physical;
            if (!protected_linear(vm, bulk_source_segment,
                                  source_start + offset, 1u, 0, 0,
                                  &source_physical) ||
                !protected_linear(vm, ES, destination_start + offset,
                                  1u, 1, 0,
                                  &destination_physical))
              break;
            /* The bulk MOVS path writes guest physical memory directly for
             * speed. Preserve pageable guest pages before a REP clears a
             * present PTE to the VMM's 0x4000 swap marker, just as the
             * scalar dos_guest_store path does. */
            if (vm->BootDisk &&
                ((!backwards && !(destination_physical & 3u)) ||
                 (backwards && offset >= 3u &&
                  (destination_physical & 3u) == 3u)) &&
                dos_is_active_page_table(vm, destination_physical)) {
              U32 low_offset = backwards ? offset - 3u : offset;
              U32 new_pte = 0;
              int contiguous = 1;
              for (U32 byte = 0; byte < 4u; ++byte) {
                U32 src_p, dst_p;
                if (!protected_linear(vm, bulk_source_segment,
                                      source_start + low_offset + byte, 1u,
                                      0, 0, &src_p) ||
                    !protected_linear(vm, ES,
                                      destination_start + low_offset + byte,
                                      1u, 1, 0, &dst_p) ||
                    dst_p != (destination_physical & ~3u) + byte) {
                  contiguous = 0;
                  break;
                }
                new_pte |= (U32)vm->Memory[src_p] << (byte * 8u);
              }
              U32 pte_physical = destination_physical & ~3u;
              if (contiguous && new_pte == 0x4000u &&
                  pte_physical <= MEM_SIZE - 4u)
                dos_page_backing_save(vm, pte_physical,
                    dos_guest_load(vm->Memory + pte_physical, 4u));
            }
            if (vm->BootDisk && destination_physical >= 0x29bdc0u &&
                destination_physical < 0x29bdd0u) {
              static U32 page_table_bulk_writes;
              if (page_table_bulk_writes++ < 256u)
                KeLog("[dos-w95-target-pte-bulk-write] step=%08x at=%04x:%08x op=%02x source=%08x destination=%08x old=%02x new=%02x cr3=%08x\n",
                      vm->Steps, vm->Segments[CS], vm->CurrentInstructionIp,
                      op, source_physical, destination_physical,
                      vm->Memory[destination_physical],
                      vm->Memory[source_physical], vm->Cr3);
            }
            vm->Memory[destination_physical] = vm->Memory[source_physical];
          }
        } else {
          U32 accumulator = pm_register(vm, AX, element * 8u);
          for (U32 offset = 0; offset < destination_bytes; offset += element)
            dos_guest_store(vm->Memory + destination_linear + offset, element,
                            accumulator);
        }
        INT32 delta = backwards ? -(INT32)(chunk_count * element)
                                : (INT32)(chunk_count * element);
        if (op == 0xa4 || op == 0xa5)
          pm_set_register(vm, SI, address32 ? 32 : 16, si + delta);
        pm_set_register(vm, DI, address32 ? 32 : 16, di + delta);
        pm_set_register(vm, CX, address32 ? 32 : 16, remaining);
        if (remaining) vm->Eip = vm->CurrentInstructionIp;
        return;
      }
    }
    while (count-- && vm->Running) {
      unsigned source_segment = segment_override >= 0 ? segment_override : DS;
      U32 a = 0, b = 0;
      if (op <= 0xa7 || (op >= 0xac && op <= 0xad))
        a = pm_read(vm, source_segment, si, element * 8);
      if (vm->PendingException) break;
      if (op == 0xa4 || op == 0xa5)
        pm_write(vm, ES, di, element * 8, a);
      else if (op == 0xa6 || op == 0xa7) {
        b = pm_read(vm, ES, di, element * 8);
        if (vm->PendingException) break;
        pm_alu(vm, 7, a, b, element * 8);
      } else if (op == 0xaa || op == 0xab)
        pm_write(vm, ES, di, element * 8, pm_register(vm, AX, element * 8));
      else if (op == 0xac || op == 0xad)
        pm_set_register(vm, AX, element * 8, a);
      else if (op == 0xae || op == 0xaf) {
        b = pm_read(vm, ES, di, element * 8);
        if (vm->PendingException) break;
        pm_alu(vm, 7, pm_register(vm, AX, element * 8), b, element * 8);
      }
      /* A faulting REP element has not committed its index/count update.
       * Completed prior elements remain visible and are resumed from their
       * updated indices after the guest exception handler returns. */
      if (vm->PendingException) break;
      INT32 delta = (vm->Eflags & DF) ? -(INT32)element : (INT32)element;
      if (op <= 0xa7 || (op >= 0xac && op <= 0xad))
        si += delta;
      if (op <= 0xa7 || (op >= 0xaa && op <= 0xab) ||
          (op >= 0xae && op <= 0xaf))
        di += delta;
      pm_set_register(vm, SI, address32 ? 32 : 16, si);
      if (op <= 0xa7 || (op >= 0xaa && op <= 0xab) ||
          (op >= 0xae && op <= 0xaf))
        pm_set_register(vm, DI, address32 ? 32 : 16, di);
      if (rep) {
        pm_set_register(vm, CX, address32 ? 32 : 16,
                        (address32 ? vm->Registers32[CX] : vm->Registers[CX]) - 1);
        if ((op == 0xa6 || op == 0xa7 || op == 0xae || op == 0xaf) &&
            ((rep == 0xf3) != !!(vm->Eflags & ZF))) {
          comparison_stopped = 1;
          break;
        }
      }
      if (!address32) { si = (U16)si; di = (U16)di; }
    }
    if (vm->Running && rep && remaining && !comparison_stopped)
      vm->Eip = vm->CurrentInstructionIp;
    return;
  }
  if (op == 0x89 || op == 0x8b || op == 0x88 || op == 0x8a ||
      op == 0x84 || op == 0x85 || op == 0x86 || op == 0x87 ||
      op == 0x8d || op == 0xc6 || op == 0xc7 ||
      (op <= 0x3b && (op & 4u) == 0 && (op & 7u) <= 3) ||
      op == 0x80 || op == 0x81 || op == 0x82 || op == 0x83) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    if (op == 0x8d) {
      if (m.is_reg) fail("DOSVM: invalid protected LEA operand\r\n");
      else pm_set_register(vm, m.reg, width, m.offset);
      return;
    }
    unsigned w = width;
    if ((op <= 0x3b && !(op & 1u)) || op == 0x84 || op == 0x86 ||
        op == 0x88 || op == 0x8a || op == 0x80 || op == 0x82 || op == 0xc6)
      w = 8;
    U32 a = (op == 0x89 || op == 0x88 || op == 0xc6 || op == 0xc7)
              ? 0 : pm_read_rm(vm, m, w);
    if (!vm->Running) return;
    U32 b = pm_register(vm, m.reg, w), result;
    if (op == 0x89 || op == 0x88) pm_write_rm(vm, m, w, b);
    else if (op == 0x8b || op == 0x8a) pm_set_register(vm, m.reg, w, a);
    else if (op == 0x86 || op == 0x87) {
      pm_write_rm(vm, m, w, b); pm_set_register(vm, m.reg, w, a);
    } else if (op == 0xc6 || op == 0xc7) {
      if (m.reg) {
        /* C6/C7 only define /0. Reserved encodings raise #UD; let VMM32
         * inspect/emulate the fault instead of terminating the DOS VM. */
        if (!queue_invalid_opcode(vm))
          fail("DOSVM: unhandled invalid protected MOV group\r\n");
      }
      else pm_write_rm(vm, m, w, protected_fetch(vm, w / 8));
    } else if (op >= 0x80 && op <= 0x83) {
      U32 immediate = op == 0x83 ? (U32)(INT32)(INT8)protected_fetch(vm, 1)
                       : (op == 0x80 || op == 0x82) ? protected_fetch(vm, 1)
                                                   : protected_fetch(vm, width / 8);
      result = pm_alu(vm, m.reg, a, immediate, w);
      if (m.reg != 7) pm_write_rm(vm, m, w, result);
    } else if (op == 0x84 || op == 0x85) {
      pm_alu(vm, 4, a, b, w);
    } else {
      unsigned operation = (op >> 3) & 7u;
      int direction = (op & 2) != 0;
      result = pm_alu(vm, operation, direction ? b : a, direction ? a : b, w);
      if (operation != 7) {
        if (direction) pm_set_register(vm, m.reg, w, result);
        else pm_write_rm(vm, m, w, result);
      }
    }
    return;
  }
  if (op == 0x8c || op == 0x8e) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    if (m.reg >= 6 || (op == 0x8e && m.reg == CS)) {
      fail("DOSVM: invalid protected segment register\r\n");
      return;
    }
    if (op == 0x8c) {
      /* MOV r32,Sreg zero-extends the selector. The memory form stays 16-bit. */
      pm_write_rm(vm, m, m.mod == 3 ? width : 16u, vm->Segments[m.reg]);
    } else {
      U16 value = (U16)pm_read_rm(vm, m, 16);
      if (vm->Eflags & 0x00020000u)
        pm_set_v86_segment(vm, m.reg, value);
      else
        pm_load_segment(vm, m.reg, value);
    }
    return;
  }
  if (op == 0x63) { /* ARPL r/m16, r16 */
    if (vm->Eflags & 0x00020000u) {
      vm->Eip = vm->CurrentInstructionIp;
      if (!queue_protected_fault(vm, 6, 0))
        fail("DOSVM: invalid virtual-8086 ARPL\r\n");
      return;
    }
    PM_MOD m = pm_decode(vm, segment_override, address32);
    U32 destination = pm_read_rm(vm, m, 16u);
    U32 source = pm_register(vm, m.reg, 16u);
    if ((destination & 3u) < (source & 3u)) {
      destination = (destination & ~3u) | (source & 3u);
      pm_write_rm(vm, m, 16u, destination);
      vm->Eflags |= ZF;
    } else {
      vm->Eflags &= ~ZF;
    }
    vm->Flags = (U16)vm->Eflags;
    return;
  }
  if (op == 0x8f) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    if (m.reg) fail("DOSVM: invalid protected POP operand\r\n");
    else {
      U32 value = pm_pop(vm, width);
      /* Intel POP r/m computes an ESP-based destination after incrementing
       * ESP. This matters for POP [ESP+disp], used by the Win95 VMM while
       * constructing a far-return frame; other effective addresses retain
       * their pre-increment value. */
      if (!vm->PendingException && m.uses_sp)
        m.offset += width / 8u;
      if (!vm->PendingException) pm_write_rm(vm, m, width, value);
    }
    return;
  }
  if (op == 0xc4 || op == 0xc5) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    if (m.is_reg) {
      fail("DOSVM: far pointer load requires memory\r\n");
      return;
    }
    U32 offset = pm_read(vm, m.segment, m.offset, width);
    U16 selector = (U16)pm_read(vm, m.segment, m.offset + width / 8u, 16);
    if ((vm->Eflags & 0x00020000u) ||
        pm_load_segment(vm, op == 0xc4 ? ES : DS, selector)) {
      if (vm->Eflags & 0x00020000u)
        pm_set_v86_segment(vm, op == 0xc4 ? ES : DS, selector);
      pm_set_register(vm, m.reg, width, offset);
    }
    return;
  }
  if (op == 0xd0 || op == 0xd1 || op == 0xd2 || op == 0xd3 ||
      op == 0xc0 || op == 0xc1) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    unsigned w = (op & 1u) ? width : 8;
    U32 count = (op == 0xd0 || op == 0xd1) ? 1
                : (op == 0xd2 || op == 0xd3) ? (U8)vm->Registers32[CX]
                                               : (U8)protected_fetch(vm, 1);
    pm_write_rm(vm, m, w, pm_shift(vm, m.reg, pm_read_rm(vm, m, w), count, w));
    return;
  }
  if (op == 0xe8 || op == 0xe9) {
    INT32 displacement = width == 32 ? (INT32)protected_fetch(vm, 4)
                                     : (INT16)protected_fetch(vm, 2);
    if (op == 0xe8) pm_push(vm, vm->Eip, width);
    pm_set_near_ip(vm, vm->Eip + displacement, width);
    return;
  }
  if (op == 0xeb) {
    INT8 displacement = (INT8)protected_fetch(vm, 1);
    pm_set_near_ip(vm, vm->Eip + displacement,
                   (cs_flags & 4u) ? 32 : 16);
    return;
  }
  if (op >= 0xe0 && op <= 0xe3) {
    INT8 displacement = (INT8)protected_fetch(vm, 1);
    U32 count = address32 ? vm->Registers32[CX] : vm->Registers[CX];
    int branch;
    if (op == 0xe3) branch = count == 0;
    else {
      count = address32 ? count - 1u : (U16)(count - 1u);
      pm_set_register(vm, CX, address32 ? 32 : 16, count);
      branch = count != 0 && (op == 0xe2 ||
               (op == 0xe1 ? !!(vm->Eflags & ZF) : !(vm->Eflags & ZF)));
    }
    if (branch) pm_set_near_ip(vm, vm->Eip + displacement,
                               (cs_flags & 4u) ? 32 : 16);
    return;
  }
  if (op == 0xc8) {
    U16 size = (U16)protected_fetch(vm, 2);
    U8 nesting = (U8)protected_fetch(vm, 1) & 31u;
    U32 old = pm_register(vm, BP, width);
    if (!pm_push(vm, old, width)) return;
    U32 frame = pm_stack_pointer(vm);
    for (U8 i = 1; i < nesting; i++) {
      old -= width / 8u;
      if (!pm_push(vm, pm_read(vm, SS, old, width), width)) return;
    }
    if (nesting && !pm_push(vm, frame, width)) return;
    pm_set_register(vm, BP, width, frame);
    pm_set_stack_pointer(vm, pm_stack_pointer(vm) - size);
    return;
  }
  if (op == 0xc9) {
    pm_set_stack_pointer(vm, pm_register(vm, BP, width));
    pm_set_register(vm, BP, width, pm_pop(vm, width));
    return;
  }
  if (op == 0xc3 || op == 0xc2) {
    U32 target = pm_pop(vm, width);
    if (op == 0xc2) pm_set_stack_pointer(vm, pm_stack_pointer(vm) + (U16)protected_fetch(vm, 2));
    vm->Eip = target;
    return;
  }
  if (op == 0xcb || op == 0xca) {
    if (vm->BootDisk && vm->Segments[CS] == 0x0117u &&
        vm->CurrentInstructionIp >= 0x00006500u &&
        vm->CurrentInstructionIp <= 0x00006540u) {
      U32 sp = pm_stack_pointer(vm);
      U32 target_word = dos_debug_read(vm, SS, sp, width);
      U16 selector_word = (U16)dos_debug_read(vm, SS, sp + width / 8u, width);
      U32 new_sp_word = dos_debug_read(vm, SS, sp + width / 4u, width);
      U16 new_ss_word = (U16)dos_debug_read(vm, SS, sp + width * 3u / 8u, width);
      DOS_DESCRIPTOR descriptor = {0};
      int descriptor_valid = read_descriptor(selector_word, &descriptor);
      U32 descriptor_table_base = (selector_word & 4u)
          ? vm->LdtCache.Base : vm->Gdtr.Base;
      U32 descriptor_linear = descriptor_table_base + (selector_word & 0xfff8u);
      U32 descriptor_physical = 0;
      int descriptor_mapped = dos_debug_translate(vm, descriptor_linear,
          8u, &descriptor_physical);
      KeLog("[dos-w95-farret-debug] at=%04x:%08x op=%02x width=%u cpl=%u ss:sp=%04x:%08x cs=%04x target=%08x selector=%04x new-ss:sp=%04x:%08x desc-valid=%u base=%08x limit=%08x access=%02x ldtr=%04x ldt=%08x:%04x gdt=%08x:%04x desc-linear=%08x mapped=%u physical=%08x raw=%08x:%08x\n",
          vm->Segments[CS], vm->CurrentInstructionIp, op, width, vm->Cpl,
          vm->Segments[SS], sp, vm->Segments[CS], target_word, selector_word,
          new_ss_word, new_sp_word, descriptor_valid, descriptor.Base,
          descriptor.Limit, descriptor.Access, vm->Ldtr,
          vm->LdtCache.Base, vm->LdtCache.Limit,
          vm->Gdtr.Base, vm->Gdtr.Limit, descriptor_linear, descriptor_mapped,
          descriptor_physical,
          descriptor_mapped && descriptor_physical <= MEM_SIZE - 4u
              ? dos_guest_load(vm->Memory + descriptor_physical, 4u) : 0u,
          descriptor_mapped && descriptor_physical <= MEM_SIZE - 8u
              ? dos_guest_load(vm->Memory + descriptor_physical + 4u, 4u) : 0u);
    }
    U32 target = pm_pop(vm, width);
    U16 selector = (U16)pm_pop(vm, width);
    U16 discard = op == 0xca ? (U16)protected_fetch(vm, 2) : 0;
    pm_set_stack_pointer(vm, pm_stack_pointer(vm) + discard);
    if (vm->Eflags & 0x00020000u) {
      if (target > 0xffffu) {
        if (!queue_protected_fault(vm, 13, 0))
          fail("DOSVM: virtual-8086 far-return target limit\r\n");
        return;
      }
      pm_set_v86_segment(vm, CS, selector);
      vm->Eip = target;
      return;
    }
    if ((selector & 3u) > vm->Cpl) {
      U32 new_sp = pm_pop(vm, width);
      U16 new_ss = (U16)pm_pop(vm, width);
      vm->Cpl = selector & 3u;
      if (!pm_load_segment(vm, CS, selector) || !pm_load_segment(vm, SS, new_ss)) return;
      pm_set_stack_pointer(vm, new_sp + discard);
      vm->Eip = target;
    } else if (pm_load_segment(vm, CS, selector)) vm->Eip = target;
    return;
  }
  if (op == 0xcf) {
    if (vm->Eflags & 0x00020000u) {
      if (((vm->Eflags >> 12) & 3u) < 3u) {
        if (!queue_protected_fault(vm, 13, 0))
          fail("DOSVM: virtual-8086 IRET privilege fault\r\n");
        return;
      }
      U32 target = pm_pop(vm, width);
      U16 selector = (U16)pm_pop(vm, width);
      U32 new_flags = pm_pop(vm, width);
      if (target > 0xffffu) {
        if (!queue_protected_fault(vm, 13, 0))
          fail("DOSVM: virtual-8086 IRET target limit\r\n");
        return;
      }
      pm_set_v86_segment(vm, CS, selector);
      vm->Eip = target;
      /* IRET within V86 restores the client's flags but cannot change IOPL. */
      const U32 mask = 0x00004fd5u;
      vm->Eflags = ((vm->Eflags & ~mask) | (new_flags & mask) | 0x00020002u);
      vm->Flags = (U16)vm->Eflags;
      return;
    }
    U32 target = pm_pop(vm, width);
    U16 selector = (U16)pm_pop(vm, width);
    U32 new_flags = pm_pop(vm, width);
    if (vm->BootDisk && dos_trace_vmm_ud && vm->Segments[CS] == 0x28u) {
      static U32 vmm_iret_trace;
      if (selector == 0x28u && target == 0xc0261561u)
        dos_trace_vmm_exit = 1;
      if (vmm_iret_trace++ < 64u) {
        U32 physical = 0;
        U8 bytes[6] = {0};
        if (selector == vm->Segments[CS] &&
            dos_debug_translate(vm, vm->SegmentCache[CS].Base + target,
                                     sizeof(bytes), &physical) &&
            physical <= MEM_SIZE - sizeof(bytes))
          memcpy(bytes, vm->Memory + physical, sizeof(bytes));
        KeLog("[dos-vmm-iret] from=%08x to=%04x:%08x flags=%08x cpl=%u ss:sp=%04x:%08x eax=%08x ebx=%08x ecx=%08x edx=%08x bytes=%02x %02x %02x %02x %02x %02x\n",
              vm->CurrentInstructionIp, selector, target, new_flags, vm->Cpl,
              vm->Segments[SS], pm_stack_pointer(vm), vm->Registers32[AX],
              vm->Registers32[BX], vm->Registers32[CX], vm->Registers32[DX],
              bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5]);
      }
    }
    if (width == 32 && (new_flags & 0x00020000u)) {
      if (vm->Cpl != 0 || target > 0xffffu) {
        if (!queue_protected_fault(vm, 13, selector & 0xfffcu))
          fail("DOSVM: invalid virtual-8086 IRET frame\r\n");
        return;
      }
      U32 iret_frame_sp = pm_stack_pointer(vm);
      U32 new_sp = pm_pop(vm, 32);
      U16 new_ss = (U16)pm_pop(vm, 32);
      U16 new_es = (U16)pm_pop(vm, 32);
      U16 new_ds = (U16)pm_pop(vm, 32);
      U16 new_fs = (U16)pm_pop(vm, 32);
      U16 new_gs = (U16)pm_pop(vm, 32);
      U16 selectors[6] = {new_es, selector, new_ss, new_ds, new_fs, new_gs};
      for (unsigned i = 0; i < 6; i++) {
        vm->Segments[i] = selectors[i];
        vm->SegmentCache[i] = (DOS_DESCRIPTOR){
            (U32)selectors[i] << 4, 0xffffu,
            (U8)(i == CS ? 0xfbu : 0xf3u), 0, TRUE};
      }
      vm->Cpl = 3;
      vm->Registers32[SP] = new_sp;
      vm->Registers[SP] = (U16)new_sp;
      vm->Eip = target;
      vm->Eflags = new_flags | 2u;
      vm->Flags = (U16)vm->Eflags;
      if (vm->BootDisk) {
        static U32 v86_iret_logs;
        if (v86_iret_logs++ < 32u) {
          U32 linear = ((U32)selector << 4) + target, physical = 0;
          U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((linear >> 22) * 4u);
          U32 pde = pde_at <= MEM_SIZE - 4u ? dos_guest_load(vm->Memory + pde_at, 4u) : 0u;
          U32 pte_at = (pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u);
          U32 pte = pte_at <= MEM_SIZE - 4u ? dos_guest_load(vm->Memory + pte_at, 4u) : 0u;
          int mapped = dos_debug_translate(vm, linear, 16u, &physical);
          KeLog("[dos-v86-iret] from=%04x:%08x frame=%04x:%08x target=%04x:%08x flags=%08x return-ss:sp=%04x:%08x es=%04x ds=%04x fs=%04x gs=%04x\n",
                vm->Segments[CS], vm->CurrentInstructionIp,
                vm->Segments[SS], iret_frame_sp,
                selector, target, new_flags, new_ss, new_sp,
                new_es, new_ds, new_fs, new_gs);
          KeLog("[dos-v86-iret-target] linear=%08x cr3=%08x pde=%08x pte=%08x mapped=%u physical=%08x bytes=",
                linear, vm->Cr3, pde, pte, mapped, physical);
          for (unsigned i = 0; i < 16u; i++)
            KeLog("%02x%s", mapped && physical + i < MEM_SIZE ? vm->Memory[physical + i] : 0,
                  i == 15u ? "\n" : " ");
        }
      }
      return;
    }
    U8 old_cpl = vm->Cpl, new_cpl = selector & 3u;
    U32 new_sp = 0;
    U16 new_ss = 0;
    /* IRET to an outer privilege level has a five-field frame. DOS extenders
     * use this when returning from their ring-0 exception/interrupt stubs. */
    if (new_cpl > old_cpl) {
      new_sp = pm_pop(vm, width);
      new_ss = (U16)pm_pop(vm, width);
    }
    DOS_DESCRIPTOR code = {0};
    int code_valid = read_descriptor(selector, &code);
    if (!vm->Running) return;
    if (!code_valid || new_cpl < old_cpl || !(code.Access & 0x10u) || !(code.Access & 8u) ||
        (((code.Access & 4u) ? ((code.Access >> 5) & 3u) > new_cpl
                              : ((code.Access >> 5) & 3u) != new_cpl)) ||
        !(code.Access & 0x80u)) {
      KeLog("[dos] IRET reject selector=%04x target=%08x valid=%d access=%02x flags=%02x oldcpl=%u newcpl=%u eflags=%08x\n",
            selector, target, code_valid, code.Access, code.Flags, old_cpl, new_cpl, vm->Eflags);
      fail("DOSVM: invalid protected IRET code selector\r\n");
      return;
    }
    /* Validate both descriptors before committing a privilege return. A
     * normal MOV CS validator checks against the old CPL and cannot do this. */
    if (new_cpl > old_cpl) {
      DOS_DESCRIPTOR stack = {0};
      if (!read_descriptor(new_ss, &stack) || !(stack.Access & 0x10u) ||
          (stack.Access & 8u) || !(stack.Access & 2u) ||
          ((stack.Access >> 5) & 3u) != new_cpl ||
          (new_ss & 3u) != new_cpl || !(stack.Access & 0x80u)) {
        fail("DOSVM: invalid protected IRET stack selector\r\n");
        return;
      }
      vm->Cpl = new_cpl;
      vm->Segments[CS] = selector; vm->SegmentCache[CS] = code;
      vm->Segments[SS] = new_ss; vm->SegmentCache[SS] = stack;
      pm_set_stack_pointer(vm, new_sp);
    } else if (!pm_load_segment(vm, CS, selector)) return;
    vm->Eip = target;
    vm->Eflags = width == 16 ? ((vm->Eflags & 0xffff0000u) | (new_flags & 0xffffu))
                            : new_flags;
    vm->Eflags |= 2u;
    vm->Flags = (U16)vm->Eflags;
    if (vm->BootDisk && new_cpl >= 3u) {
      static U32 outer_iret_logs;
      if (outer_iret_logs++ < 32u)
        KeLog("[dos-outer-iret] from=%04x:%08x cpl=%u to=%04x:%08x cpl=%u flags=%08x ss:sp=%04x:%08x\n",
              vm->Segments[CS], vm->CurrentInstructionIp, old_cpl,
              selector, target, new_cpl, vm->Eflags, new_ss, new_sp);
    }
    return;
  }
  if (op == 0x9a) {
    U32 target = protected_fetch(vm, width / 8);
    U16 selector = (U16)protected_fetch(vm, 2);
    pm_far_call(vm, selector, target, width);
    return;
  }
  if (op == 0xff) {
    PM_MOD m = pm_decode(vm, segment_override, address32);
    U32 value = pm_read_rm(vm, m, width);
    if (m.reg == 0 || m.reg == 1) {
      U32 old_cf = vm->Eflags & CF;
      U32 result = pm_alu(vm, m.reg ? 5 : 0, value, 1, width);
      vm->Eflags = (vm->Eflags & ~CF) | old_cf;
      pm_write_rm(vm, m, width, result);
    } else if (m.reg == 2 || m.reg == 4) {
      if (m.reg == 2 && !pm_push(vm, vm->Eip, width)) return;
      vm->Eip = value;
    } else if ((m.reg == 3 || m.reg == 5) && !m.is_reg) {
      U16 selector = (U16)pm_read(vm, m.segment, m.offset + width / 8, 16);
      if (dos_trace_vmm_exit && m.reg == 5) {
        static U32 vmm_final_far_logs;
        if (vmm_final_far_logs++ < 16u)
          KeLog("[dos-vmm-final-far] at=%04x:%08x target=%04x:%08x\n",
                vm->Segments[CS], vm->CurrentInstructionIp, selector, value);
      }
      if (m.reg == 3) pm_far_call(vm, selector, value, width);
      else if (vm->Eflags & 0x00020000u) {
        if (value > 0xffffu) {
          if (!queue_protected_fault(vm, 13, 0))
            fail("DOSVM: virtual-8086 far-jump target limit\r\n");
        } else { pm_set_v86_segment(vm, CS, selector); vm->Eip = value; }
      } else if (pm_load_segment(vm, CS, selector)) vm->Eip = value;
    } else if (m.reg == 6)
      pm_push(vm, value, width);
    else {
      if (vm->BootDisk) {
        U32 code = vm->SegmentCache[CS].Base + vm->CurrentInstructionIp;
        KeLog("[dos-ff-invalid-context] cs:ip=%04x:%08x linear=%08x width=%u mod=%u reg=%u rm=%u is_reg=%u operand=%08x seg=%04x base=%08x limit=%08x flags=%08x bytes=",
              vm->Segments[CS], vm->CurrentInstructionIp, code, width,
              m.mod, m.reg, m.rm, m.is_reg, value,
              vm->Segments[m.segment], vm->SegmentCache[m.segment].Base,
              vm->SegmentCache[m.segment].Limit, vm->Eflags);
        for (unsigned i = 0; i < 8u; i++)
          KeLog("%02x%s", code + i < MEM_SIZE ? vm->Memory[code + i] : 0,
                i == 7u ? "\n" : " ");
      }
      KeLog("[dos] invalid protected FF group reg=%u is_reg=%u width=%u modrm=%02x at=%08x cpl=%u\n",
            m.reg, m.is_reg, width, vm->CurrentOpcode,
            vm->CurrentInstructionIp, vm->Cpl);
      if (!queue_invalid_opcode(vm))
        fail("DOSVM: invalid protected FF group operation\r\n");
    }
    return;
  }
  if (op == 0xea) {
    U32 target = protected_fetch(vm, width / 8);
    U16 selector = (U16)protected_fetch(vm, 2);
    if (vm->Eflags & 0x00020000u) {
      if (target > 0xffffu) {
        if (!queue_protected_fault(vm, 13, 0))
          fail("DOSVM: virtual-8086 far-jump target limit\r\n");
      } else { pm_set_v86_segment(vm, CS, selector); vm->Eip = target; }
    } else if (pm_load_segment(vm, CS, selector)) vm->Eip = target;
    return;
  }
  if (op == 0xfa || op == 0xfb) {
    if ((vm->Eflags & 0x00020000u) && ((vm->Eflags >> 12) & 3u) < 3u) {
      vm->Eip = vm->CurrentInstructionIp;
      if (!queue_protected_fault(vm, 13, 0))
        fail("DOSVM: virtual-8086 interrupt-flag privilege fault\r\n");
      return;
    }
    /* DPMI clients manipulate a virtual interrupt flag at ring 3. */
    if (op == 0xfa) vm->Eflags &= ~0x200u;
    else {
      if (!(vm->Eflags & 0x200u)) vm->InterruptShadow = 1;
      vm->Eflags |= 0x200u;
    }
    vm->Flags = (U16)vm->Eflags;
    return;
  }
  if (op == 0xf8 || op == 0xf9 || op == 0xf5 || op == 0xfc || op == 0xfd) {
    if (op == 0xf8) vm->Eflags &= ~CF;
    else if (op == 0xf9) vm->Eflags |= CF;
    else if (op == 0xf5) vm->Eflags ^= CF;
    else if (op == 0xfc) vm->Eflags &= ~DF;
    else vm->Eflags |= DF;
    vm->Flags = (U16)vm->Eflags;
    return;
  }
  if (op == 0x0f) {
    U8 second = (U8)protected_fetch(vm, 1);
    if (second == 0x06u) { /* CLTS */
      if (vm->Cpl) {
        if (!queue_protected_fault(vm, 13u, 0u)) fail("DOSVM: CLTS privilege fault\r\n");
      } else vm->Cr0 &= ~0x08u;
      return;
    }
    if (second >= 0xc8u && second <= 0xcfu) { /* BSWAP r32 */
      unsigned reg = second & 7u;
      U32 value = pm_register(vm, reg, 32u);
      value = (value >> 24) | ((value >> 8) & 0x0000ff00u) |
              ((value << 8) & 0x00ff0000u) | (value << 24);
      pm_set_register(vm, reg, 32u, value);
      return;
    }
    if (second == 0x0du || second == 0x18u) { /* PREFETCH / PREFETCHW */
      PM_MOD m = pm_decode(vm, segment_override, address32);
      if (m.is_reg) {
        fail("DOSVM: prefetch requires a memory operand\r\n");
        return;
      }
      /* These are cache hints. Decode the effective address but do not read
       * guest memory or alter flags; real hardware may ignore the hint. */
      return;
    }
    if (second == 0xbcu || second == 0xbdu) { /* BSF / BSR */
      PM_MOD m = pm_decode(vm, segment_override, address32);
      U32 source = pm_read_rm(vm, m, width);
      if (!source) {
        vm->Eflags |= ZF;
      } else {
        U32 index = 0;
        if (second == 0xbcu) {
          while (!(source & 1u)) { source >>= 1; index++; }
        } else {
          index = width - 1u;
          while (!(source & (1u << index))) index--;
        }
        pm_set_register(vm, m.reg, width, index);
        vm->Eflags &= ~ZF;
      }
      vm->Flags = (U16)vm->Eflags;
      return;
    }
    if (second == 0xa0 || second == 0xa1 ||
        second == 0xa8 || second == 0xa9) {
      unsigned segment = (second & 8u) ? GS : FS;
      if (second & 1u) {
        U16 selector = (U16)pm_pop(vm, width);
        if (vm->Running) {
          if (vm->Eflags & 0x00020000u) pm_set_v86_segment(vm, segment, selector);
          else pm_load_segment(vm, segment, selector);
        }
      } else pm_push(vm, vm->Segments[segment], width);
      return;
    }
    if (second == 0xb2 || second == 0xb4 || second == 0xb5) {
      PM_MOD m = pm_decode(vm, segment_override, address32);
      if (m.is_reg) {
        fail("DOSVM: far segment load requires memory\r\n");
        return;
      }
      U32 offset = pm_read(vm, m.segment, m.offset, width);
      U16 selector = (U16)pm_read(vm, m.segment, m.offset + width / 8u, 16);
      unsigned index = second == 0xb2 ? SS : second == 0xb4 ? FS : GS;
      if ((vm->Eflags & 0x00020000u) || pm_load_segment(vm, index, selector)) {
        if (vm->Eflags & 0x00020000u) pm_set_v86_segment(vm, index, selector);
        pm_set_register(vm, m.reg, width, offset);
        /* LSS suppresses maskable interrupts through the following
         * instruction; the virtual IRQ dispatcher observes IF separately. */
      }
      return;
    }
    if (second == 0x02 || second == 0x03) {
      PM_MOD m = pm_decode(vm, segment_override, address32);
      U16 selector = (U16)pm_read_rm(vm, m, 16);
      DOS_DESCRIPTOR descriptor;
      U8 cpl = vm->Cpl, rpl = selector & 3u;
      if (read_descriptor_raw(selector, &descriptor) &&
          (descriptor.Access & 0x10u) &&
          (((descriptor.Access & 12u) == 12u) ||
           ((descriptor.Access >> 5) & 3u) >= (cpl > rpl ? cpl : rpl))) {
        U32 result = second == 0x02
                     ? ((U32)descriptor.Access << 8) |
                       ((U32)(descriptor.Flags & 0x0fu) << 20)
                     : descriptor.Limit;
        pm_set_register(vm, m.reg, width, result);
        vm->Eflags |= ZF;
      } else vm->Eflags &= ~ZF;
      vm->Flags = (U16)vm->Eflags;
      return;
    }
    if (second >= 0x80 && second <= 0x8f) {
      INT32 displacement = width == 32 ? (INT32)protected_fetch(vm, 4)
                                       : (INT16)protected_fetch(vm, 2);
      if (condition_flags(vm->Eflags, second & 15)) pm_set_near_ip(vm, vm->Eip + displacement, width);
      return;
    }
    if (second == 0x31) {
      if ((vm->Cr4 & 4u) && vm->Cpl) {
        if (!queue_protected_fault(vm, 13u, 0u))
          fail("DOSVM: RDTSC privilege fault\r\n");
        return;
      }
      U64 counter = dos_read_tsc(vm);
      pm_set_register(vm, AX, 32, (U32)counter);
      pm_set_register(vm, DX, 32, (U32)(counter >> 32));
      return;
    }
    if (second >= 0x90 && second <= 0x9f) { /* SETcc r/m8 */
      PM_MOD m = pm_decode(vm, segment_override, address32);
      pm_write_rm(vm, m, 8, condition_flags(vm->Eflags, second & 15u) ? 1u : 0u);
      return;
    }
    if (second == 0xa4 || second == 0xa5 ||
        second == 0xac || second == 0xad) { /* SHLD/SHRD */
      PM_MOD m = pm_decode(vm, segment_override, address32);
      U32 destination = pm_read_rm(vm, m, width);
      U32 source = pm_register(vm, m.reg, width);
      U32 count = (second == 0xa4 || second == 0xac)
                    ? protected_fetch(vm, 1) : (U8)vm->Registers32[CX];
      count &= 0x1fu;
      if (!count) return;
      if (count > width) count = width; /* Intel leaves larger counts undefined. */
      U32 mask = width == 16 ? 0xffffu : 0xffffffffu;
      U32 sign = width == 16 ? 0x8000u : 0x80000000u;
      U32 result;
      BOOLEAN carry;
      if (second == 0xa4 || second == 0xa5) {
        carry = !!(destination & (1u << (width - count)));
        result = ((destination << count) |
                  (source >> (width - count))) & mask;
      } else {
        carry = !!(destination & (1u << (count - 1u)));
        result = (destination >> count) |
                  ((source << (width - count)) & mask);
      }
      vm->Eflags &= ~(CF | ZF | SF | 4u | OF);
      if (carry) vm->Eflags |= CF;
      if (!result) vm->Eflags |= ZF;
      if (result & sign) vm->Eflags |= SF;
      if (parity((U8)result)) vm->Eflags |= 4u;
      if (count == 1u) {
        BOOLEAN old_sign = !!(destination & sign);
        BOOLEAN new_sign = !!(result & sign);
        if ((second == 0xa4 || second == 0xa5) ? (new_sign != carry)
                                                : (old_sign != new_sign))
          vm->Eflags |= OF;
      }
      vm->Flags = (U16)vm->Eflags;
      pm_write_rm(vm, m, width, result);
      return;
    }
    if (second == 0xb0 || second == 0xb1) { /* CMPXCHG r/m,reg */
      PM_MOD m = pm_decode(vm, segment_override, address32);
      unsigned w = second == 0xb0 ? 8u : width;
      U32 accumulator = pm_register(vm, AX, w);
      U32 destination = pm_read_rm(vm, m, w);
      (void)pm_alu(vm, 5, accumulator, destination, w);
      if (vm->Eflags & ZF)
        pm_write_rm(vm, m, w, pm_register(vm, m.reg, w));
      else
        pm_set_register(vm, AX, w, destination);
      return;
    }
    if (second == 0xc0 || second == 0xc1) { /* XADD r/m,reg */
      PM_MOD m = pm_decode(vm, segment_override, address32);
      unsigned w = second == 0xc0 ? 8u : width;
      U32 destination = pm_read_rm(vm, m, w);
      U32 source = pm_register(vm, m.reg, w);
      U32 result = pm_alu(vm, 0, destination, source, w);
      pm_write_rm(vm, m, w, result);
      pm_set_register(vm, m.reg, w, destination);
      return;
    }
    if (second >= 0xc8 && second <= 0xcf) { /* BSWAP r32 */
      unsigned reg = second & 7u;
      U32 value = vm->Registers32[reg];
      value = ((value & 0x000000ffu) << 24) |
              ((value & 0x0000ff00u) << 8)  |
              ((value & 0x00ff0000u) >> 8)  |
              ((value & 0xff000000u) >> 24);
      vm->Registers32[reg] = value;
      vm->Registers[reg] = (U16)value;
      return;
    }
    if (second == 0xa2) {
      U32 leaf = vm->Registers32[AX];
      vm->Registers32[AX] = 0;
      vm->Registers32[BX] = 0;
      vm->Registers32[CX] = 0;
      vm->Registers32[DX] = 0;
      if (!leaf) {
        vm->Registers32[AX] = 1;
        vm->Registers32[BX] = 0x756e6547u; /* Genu */
        vm->Registers32[DX] = 0x49656e69u; /* ineI */
        vm->Registers32[CX] = 0x6c65746eu; /* ntel */
      } else if (leaf == 1) {
        /* Report only features implemented by this interpreter.  In
         * particular, vendor-string bits must never leak into EDX. */
        vm->Registers32[AX] = 0x00000522u;
        vm->Registers32[DX] = 0x00000011u; /* x87, RDTSC */
      }
      for (unsigned i = 0; i < 8; i++) vm->Registers[i] = (U16)vm->Registers32[i];
      return;
    }
    if (second == 0xb6 || second == 0xb7 || second == 0xbe || second == 0xbf) {
      PM_MOD m = pm_decode(vm, segment_override, address32);
      unsigned source_width = (second == 0xb6 || second == 0xbe) ? 8 : 16;
      U32 value = pm_read_rm(vm, m, source_width);
      if (second == 0xbe)
        value = (U32)(INT32)(INT8)value;
      else if (second == 0xbf)
        value = (U32)(INT32)(INT16)value;
      pm_set_register(vm, m.reg, width, value);
      return;
    }
    if (second == 0xaf) {
      PM_MOD m = pm_decode(vm, segment_override, address32);
      INT64 product = (width == 32
                           ? (INT64)(INT32)vm->Registers32[m.reg] * (INT32)pm_read_rm(vm, m, width)
                           : (INT32)(INT16)vm->Registers32[m.reg] * (INT16)pm_read_rm(vm, m, width));
      U32 result = (U32)product;
      pm_set_register(vm, m.reg, width, result);
      U32 upper = width == 32 ? (U32)(product >> 32)
                              : (U16)(product >> 16);
      U32 sign_extension = (result & (width == 32 ? 0x80000000u : 0x8000u))
                               ? (width == 32 ? 0xffffffffu : 0xffffu) : 0;
      vm->Eflags &= ~(CF | OF);
      if (upper != sign_extension) vm->Eflags |= CF | OF;
      vm->Flags = (U16)vm->Eflags;
      return;
    }
    if (second == 0xa3 || second == 0xab || second == 0xb3 || second == 0xbb) {
      PM_MOD m = pm_decode(vm, segment_override, address32);
      INT32 bit_index = (INT32)pm_register(vm, m.reg, width);
      U32 bit = (U32)bit_index & (width - 1), value;
      if (!m.is_reg) {
        INT32 bits_per_word = (INT32)width;
        INT32 word_index = bit_index / bits_per_word;
        if (bit_index < 0 && bit_index % bits_per_word) word_index--;
        m.offset += (U32)(word_index * (INT32)(width / 8));
        bit = (U32)(bit_index - word_index * bits_per_word);
      }
      value = pm_read_rm(vm, m, width);
      vm->Eflags = (vm->Eflags & ~CF) | ((value & (1u << bit)) ? CF : 0);
      if (second != 0xa3) {
        if (second == 0xab) value |= 1u << bit;
        else if (second == 0xb3) value &= ~(1u << bit);
        else value ^= 1u << bit;
        pm_write_rm(vm, m, width, value);
      }
      vm->Flags = (U16)vm->Eflags;
      return;
    }
    if (second == 0xba) {
      PM_MOD m = pm_decode(vm, segment_override, address32);
      U8 operation = m.reg;
      U32 bit_index = protected_fetch(vm, 1) & (width - 1);
      U32 value = pm_read_rm(vm, m, width);
      vm->Eflags = (vm->Eflags & ~CF) | ((value & (1u << bit_index)) ? CF : 0);
      if (operation >= 5) {
        if (operation == 5) value |= 1u << bit_index;
        else if (operation == 6) value &= ~(1u << bit_index);
        else value ^= 1u << bit_index;
        pm_write_rm(vm, m, width, value);
      } else if (operation != 4)
        fail("DOSVM: invalid protected bit-test group\r\n");
      vm->Flags = (U16)vm->Eflags;
      return;
    }
    if (second == 0x01) {
      PM_MOD m = pm_decode(vm, segment_override, address32);
      /* SMSW (extension /4) is unprivileged, including at CPL 3.
       * Watcom Win16 startup uses it to detect protected mode. */
      if (vm->Cpl && (m.reg == 2 || m.reg == 3 || m.reg == 6 || m.reg == 7)) {
        vm->Eip = vm->CurrentInstructionIp;
        if (!queue_protected_fault(vm, 13, 0))
          fail("DOSVM: privileged descriptor instruction fault\r\n");
        return;
      }
      if (m.reg == 0 || m.reg == 1) {
        DOS_TABLE_REGISTER *tr = m.reg ? &vm->Idtr : &vm->Gdtr;
        U8 bytes[6] = {(U8)tr->Limit, (U8)(tr->Limit >> 8),
                       (U8)tr->Base, (U8)(tr->Base >> 8),
                       (U8)(tr->Base >> 16), (U8)(tr->Base >> 24)};
        for (unsigned i = 0; i < 6; i++)
          if (!pm_write(vm, m.segment, m.offset + i, 8, bytes[i])) return;
      } else if (m.reg == 2 || m.reg == 3) {
        DOS_TABLE_REGISTER *tr = m.reg == 2 ? &vm->Gdtr : &vm->Idtr;
        tr->Limit = (U16)pm_read(vm, m.segment, m.offset, 16);
        tr->Base = pm_read(vm, m.segment, m.offset + 2, 32);
        if (width == 16) tr->Base &= 0x00ffffffu;
      } else if (m.reg == 4) {
        pm_write_rm(vm, m, 16, (U16)vm->Cr0);
      } else if (m.reg == 6) {
        U32 next_cr0 = vm->Cr0 | (pm_read_rm(vm, m, 16) & 0x0fu);
        enter_protected_mode(next_cr0);
      } else if (m.reg == 7) {
        if (m.is_reg) {
          if (!queue_invalid_opcode(vm))
            fail("DOSVM: invalid INVLPG operand\r\n");
          return;
        }
        if (vm->BootDisk) {
          static U32 invlpg_logs;
          if (invlpg_logs++ < 32u)
            KeLog("[dos-invlpg] cs:ip=%04x:%08x segment=%04x offset=%08x cpl=%u cr3=%08x\n",
                  vm->Segments[CS], vm->CurrentInstructionIp,
                  vm->Segments[m.segment], m.offset, vm->Cpl, vm->Cr3);
        }
        /* The guest VMM changes low-memory PTEs while creating its V86
         * address map, then invalidates individual TLB entries.  The local
         * cache has no hardware tags beyond linear page and CR3, so flushing
         * it here preserves the architectural INVLPG result. */
        memset(vm->PageCache, 0, sizeof(vm->PageCache));
      } else fail("DOSVM: unsupported protected 0F 01 operation\r\n");
      return;
    }
    if (second == 0x00) {
      PM_MOD m = pm_decode(vm, segment_override, address32);
      if (m.reg == 0) pm_write_rm(vm, m, 16, vm->Ldtr);
      else if (m.reg == 1) pm_write_rm(vm, m, 16, vm->Tr);
      else if (m.reg == 2) {
        if (vm->Cpl) { fail("DOSVM: privileged LLDT fault\r\n"); return; }
        if (!load_ldt((U16)pm_read_rm(vm, m, 16)))
          fail("DOSVM: invalid LDT selector\r\n");
      }
      else if (m.reg == 3) {
        if (vm->Cpl) { fail("DOSVM: privileged LTR fault\r\n"); return; }
        U16 selector = (U16)pm_read_rm(vm, m, 16);
        DOS_DESCRIPTOR d;
        if ((selector & 7u) || !read_descriptor(selector, &d) ||
            ((d.Access & 0x1fu) != 0x01u && (d.Access & 0x1fu) != 0x09u))
          fail("DOSVM: invalid task-register selector\r\n");
        else vm->Tr = selector;
      }
      else if (m.reg == 4 || m.reg == 5) {
        U16 selector = (U16)pm_read_rm(vm, m, 16);
        int valid = verify_selector(selector, m.reg == 5);
        if (m.reg == 4) vm->Eflags = (vm->Eflags & ~ZF) | (valid ? ZF : 0);
        else vm->Eflags = (vm->Eflags & ~ZF) | (valid ? ZF : 0);
        vm->Flags = (U16)vm->Eflags;
      }
      else fail("DOSVM: unsupported 0F 00 operation\r\n");
      return;
    }
    if (second == 0x20 || second == 0x22) {
      U8 modrm = (U8)protected_fetch(vm, 1);
      unsigned cr = (modrm >> 3) & 7, reg = modrm & 7;
      U32 value;
      if ((modrm >> 6) != 3 || vm->Cpl || !dos_read_control(vm, cr, &value)) {
        fail("DOSVM: invalid control-register operation\r\n"); return;
      }
      if (second == 0x20) pm_set_register(vm, reg, 32, value);
      else dos_write_control(vm, cr, vm->Registers32[reg]);
      return;
    }
    if (second == 0x21 || second == 0x23) {
      U8 modrm = (U8)protected_fetch(vm, 1);
      unsigned dr = (modrm >> 3) & 7u, reg = modrm & 7u;
      if ((modrm >> 6) != 3u || vm->Cpl) {
        if (!queue_protected_fault(vm, vm->Cpl ? 13 : 6, 0))
          fail("DOSVM: invalid debug-register operation\r\n");
        return;
      }
      U32 value = second == 0x21 ? 0u : vm->Registers32[reg];
      if (!dos_debug_register(vm, dr, second == 0x23, &value)) {
        if (!queue_invalid_opcode(vm))
          fail("DOSVM: reserved debug register\r\n");
        return;
      }
      if (second == 0x21) pm_set_register(vm, reg, 32, value);
      return;
    }
    if (second == 0x24 || second == 0x26) {
      /* MOV from/to the 386 test registers (TR6/TR7). In VM86 and in
       * less-privileged protected-mode code these are privileged, so the
       * processor raises #GP(0), not #UD. VMM32 uses this exact distinction
       * while reflecting its V86 instruction probe. */
      PM_MOD m = pm_decode(vm, segment_override, address32);
      if (vm->Cpl || (vm->Eflags & 0x00020000u)) {
        vm->Eip = vm->CurrentInstructionIp;
        if (!queue_protected_fault(vm, 13, 0))
          fail("DOSVM: test-register privilege fault\r\n");
        return;
      }
      if (!m.is_reg || m.reg < 6u) {
        if (!queue_invalid_opcode(vm))
          fail("DOSVM: invalid test-register operation\r\n");
        return;
      }
      U32 *test_register = &vm->TestRegisters[m.reg - 6u];
      if (second == 0x24)
        pm_set_register(vm, m.rm, 32u, *test_register);
      else
        *test_register = pm_register(vm, m.rm, 32u);
      return;
    }
    KeLog("[dos] unsupported protected 0F %02x at CS=%04x EIP=%08x\n",
          second, vm->Segments[CS], vm->Eip - 2u);
    if (!queue_invalid_opcode(vm))
      fail("DOSVM: unsupported protected extended instruction\r\n");
    return;
  }
  if (op == 0xcd || op == 0xcc || op == 0xce) {
    U8 vector = op == 0xcc ? 3 : op == 0xce ? 4 : (U8)protected_fetch(vm, 1);
    /* INTO does nothing when OF is clear, including in virtual-8086 mode.
     * Test it before the V86 software-interrupt privilege check. */
    if (op == 0xce && !(vm->Eflags & OF)) return;
    if ((vm->Eflags & 0x00020000u) && ((vm->Eflags >> 12) & 3u) < 3u) {
      /* Software INTs from V86 with IOPL<3 trap through #GP so the VMM can
       * reflect them through the virtual IVT and update the V86 frame. */
      /* Unlike a failed protected-mode IDT gate lookup, this #GP carries a
       * zero error code. The VMM uses that distinction when reflecting the
       * trapped virtual interrupt (DOSBox CPU_Interrupt follows this rule). */
      if (!queue_protected_fault(vm, 13, 0))
        fail("DOSVM: virtual-8086 interrupt reflection fault\r\n");
      return;
    }
    if (vector == 0x2f && vm->Registers[AX] == 0x5658 && vm->Registers[BX] == 0x5842) {
      U32 linear;
      if (protected_linear(vm, ES, vm->Registers[DI], DOS_X_PACKET_SIZE, 1, 0, &linear))
        DosXAgent(vm, vm->Memory + linear);
      return;
    }
    if (op != 0xce || (vm->Eflags & OF))
      protected_interrupt(vector, 1, width);
    return;
  }
  if (op == 0xf4) {
    /* HLT is privileged even when a V86 task has IOPL=3.  It must trap
     * through #GP so the VMM can virtualize it; treating it as an unknown
     * opcode terminates the whole DOS VM instead of letting the guest
     * monitor handle the instruction. */
    if (vm->Cpl != 0u || (vm->Eflags & 0x00020000u)) {
      if (!queue_protected_fault(vm, 13u, 0u))
        fail("DOSVM: unable to deliver HLT privilege fault\r\n");
      return;
    }
    if (vm->BootDisk) vm->Halted = TRUE;
    else if (vm->Eflags & 0x200u) KeYield();
    return;
  }
  if (op == 0x27u || op == 0x2fu || op == 0x37u || op == 0x3fu) {
    U16 adjusted_flags = (U16)vm->Eflags;
    U16 adjusted_ax = decimal_adjust(op, (U16)vm->Registers32[AX],
                                    &adjusted_flags);
    pm_set_register(vm, AX, 16u, adjusted_ax);
    vm->Eflags = (vm->Eflags & 0xffff0000u) | adjusted_flags | 2u;
    return;
  }
  U32 code_base = vm->SegmentCache[CS].Base;
  U32 code_offset = vm->Eip ? vm->Eip - 1u : 0;
  U32 code_linear = code_base <= 0xffffffffu - code_offset ?
                    code_base + code_offset : 0xffffffffu;
  U8 b0 = 0xffu, b1 = 0xffu, b2 = 0xffu, b3 = 0xffu;
  if (code_linear <= MEM_SIZE - 4u) {
    b0 = vm->Memory[code_linear];
    b1 = vm->Memory[code_linear + 1u];
    b2 = vm->Memory[code_linear + 2u];
    b3 = vm->Memory[code_linear + 3u];
  }
  KeLog("[dos] unsupported protected opcode 0x%02x at CS=%04x EIP=%08x BASE=%08x LINEAR=%08x next=%02x %02x %02x %02x\n",
        op, vm->Segments[CS], vm->Eip - 1u, code_base, code_linear,
        b0, b1, b2, b3);
  fail("DOSVM: unsupported protected-mode instruction\r\n");
}
static void push(U16 v) {
  r[SP] -= 2;
  ww(seg[SS], r[SP], v);
}
static void push32(U32 v) {
  r[SP] -= 4;
  write32(seg[SS], r[SP], v);
}
static U32 pop32(void) {
  U32 v = read32(seg[SS], r[SP]);
  r[SP] += 4;
  return v;
}
static U16 pop(void) {
  U16 v = rw(seg[SS], r[SP]);
  r[SP] += 2;
  return v;
}
static U8 parity(U8 v) {
  v ^= v >> 4;
  v ^= v >> 2;
  v ^= v >> 1;
  return !(v & 1);
}

/* CVTSS2SI uses the default MXCSR round-to-nearest-even mode in a fresh DOS
 * VM. Keep this bit-level so the freestanding kernel does not require host
 * SSE state. */
static U32 cvtss_to_i32(U32 bits) {
  U32 exponent = (bits >> 23) & 0xffu;
  U32 significand = bits & 0x7fffffu;
  BOOLEAN negative = !!(bits & 0x80000000u);
  if (exponent == 0xffu) return 0x80000000u;
  if (!exponent) return 0;
  significand |= 0x800000u;
  INT32 power = (INT32)exponent - 127;
  if (power < -1) return 0;
  if (power > 31) return 0x80000000u;
  U64 magnitude;
  if (power >= 23) {
    magnitude = (U64)significand << (power - 23);
  } else {
    U32 shift = (U32)(23 - power);
    magnitude = significand >> shift;
    U32 remainder = significand & ((1u << shift) - 1u);
    U32 halfway = 1u << (shift - 1u);
    if (remainder > halfway || (remainder == halfway && (magnitude & 1u)))
      magnitude++;
  }
  if ((!negative && magnitude > 0x7fffffffu) ||
      (negative && magnitude > 0x80000000u))
    return 0x80000000u;
  return negative ? (U32)(0u - (U32)magnitude) : (U32)magnitude;
}
/* 8086 decimal-adjust instructions used by older Windows/DOS runtimes.
 * DAA/DAS update the arithmetic status flags from the adjusted AL value;
 * AAA/AAS only define AF and CF and leave the other flags unchanged. */
static U16 decimal_adjust(U8 opcode, U16 value, U16 *flags_ptr) {
  U8 old_al = (U8)value;
  U8 al = old_al;
  U16 f = *flags_ptr;
  int adjust_low = ((old_al & 0x0fu) > 9u) || !!(f & AF);
  int adjust_high = (old_al > 0x99u) || !!(f & CF);

  if (opcode == 0x27u || opcode == 0x2fu) { /* DAA / DAS */
    if (opcode == 0x27u) {
      if (adjust_low) al = (U8)(al + 0x06u);
      if (adjust_high) al = (U8)(al + 0x60u);
    } else {
      if (adjust_low) al = (U8)(al - 0x06u);
      if (adjust_high) al = (U8)(al - 0x60u);
    }
    f &= (U16)~(CF | AF | ZF | SF | 4u);
    if (adjust_low) f |= AF;
    if (adjust_high) f |= CF;
    if (!al) f |= ZF;
    if (al & 0x80u) f |= SF;
    if (parity(al)) f |= 4u;
    *flags_ptr = f;
    return (U16)((value & 0xff00u) | al);
  }

  /* AAA/AAS adjust the unpacked BCD digit in AX.  Intel leaves SZP and OF
   * undefined, so deliberately preserve them instead of inventing values. */
  if (adjust_low) {
    value = opcode == 0x37u ? (U16)(value + 0x0106u)
                             : (U16)(value - 0x0106u);
    f |= CF | AF;
  } else {
    f &= (U16)~(CF | AF);
  }
  value = (U16)((value & 0xff00u) | ((U8)value & 0x0fu));
  *flags_ptr = f;
  return value;
}

static U16 alu(unsigned op, U16 a, U16 b, unsigned width) {
  U32 mask = width == 8 ? 0xffu : 0xffffu, sign = width == 8 ? 0x80u : 0x8000u;
  U32 result = 0, carry = 0;
  U16 f = flags & ~(CF | ZF | SF | OF | AF | 4u);
  if (op == 0 || op == 2) {
    carry = (op == 2 && (flags & CF)) ? 1 : 0;
    result = (a & mask) + (b & mask) + carry;
    if ((~(a ^ b) & (a ^ result) & sign))
      f |= OF;
  } else if (op == 5 || op == 7 || op == 3) {
    carry = (op == 3 && (flags & CF)) ? 1 : 0;
    result = (a & mask) - (b & mask) - carry;
    if (((a ^ b) & (a ^ result) & sign))
      f |= OF;
  } else if (op == 4)
    result = (a & mask) & (b & mask);
  else if (op == 1)
    result = (a & mask) | (b & mask);
  else if (op == 6)
    result = (a & mask) ^ (b & mask);
  if ((op == 0 || op == 2 || op == 3 || op == 5 || op == 7) && (result & ~mask))
    f |= CF;
  if ((op == 0 || op == 2 || op == 3 || op == 5 || op == 7) &&
      ((a ^ b ^ result) & 0x10))
    f |= AF;
  result &= mask;
  if (!result)
    f |= ZF;
  if (result & sign)
    f |= SF;
  if (parity((U8)result))
    f |= 4;
  flags = f;
  return (U16)result;
}
static U32 alu32(unsigned op, U32 a, U32 b) {
  U64 wide = 0;
  U32 result = 0, f = flags & ~(CF | ZF | SF | OF | AF | 4u);
  if (op == 0 || op == 2) {
    wide = (U64)a + b + (op == 2 && (flags & CF) ? 1u : 0u);
    result = (U32)wide;
    if (wide >> 32) f |= CF;
    if ((~(a ^ b) & (a ^ result) & 0x80000000u)) f |= OF;
    if ((a ^ b ^ result) & 0x10u) f |= AF;
  } else if (op == 5 || op == 7 || op == 3) {
    U32 borrow = op == 3 && (flags & CF) ? 1u : 0u;
    result = a - b - borrow;
    if ((U64)a < (U64)b + borrow) f |= CF;
    if (((a ^ b) & (a ^ result) & 0x80000000u)) f |= OF;
    if ((a ^ b ^ result) & 0x10u) f |= AF;
  } else if (op == 4) result = a & b;
  else if (op == 1) result = a | b;
  else result = a ^ b;
  if (!result) f |= ZF;
  if (result & 0x80000000u) f |= SF;
  if (parity((U8)result)) f |= 4u;
  flags = f;
  return result;
}

typedef struct {
  U8 mod, reg, rm;
  U32 off;
  U16 segment;
} MOD;
static MOD decode(int override, int address32) {
  MOD m;
  U8 x = fetch8();
  m.mod = x >> 6;
  m.reg = (x >> 3) & 7;
  m.rm = x & 7;
  if (address32) {
    if (m.mod == 3) {
      m.off = 0;
      m.segment = seg[override >= 0 ? override : DS];
      return m;
    }
    U32 base = 0, index = 0;
    int has_base = 1, uses_stack = 0;
    if (m.rm == 4) {
      U8 sib = fetch8();
      unsigned scale = sib >> 6, index_reg = (sib >> 3) & 7u;
      unsigned base_reg = sib & 7u;
      if (index_reg != 4u) index = r32[index_reg] << scale;
      if (m.mod == 0 && base_reg == 5u) has_base = 0;
      else {
        base = r32[base_reg];
        uses_stack = base_reg == SP || base_reg == BP;
      }
    } else if (m.mod == 0 && m.rm == 5u) {
      has_base = 0;
    } else {
      base = r32[m.rm];
      uses_stack = m.rm == SP || m.rm == BP;
    }
    if (!has_base) base = fetch32();
    if (m.mod == 1) base += (U32)(INT32)(signed char)fetch8();
    else if (m.mod == 2) base += fetch32();
    m.off = base + index;
    m.segment = seg[override >= 0 ? override : (uses_stack ? SS : DS)];
    return m;
  }
  U16 base = 0;
  int uses_bp = 0;
  switch (m.rm) {
  case 0:
    base = r[BX] + r[SI];
    break;
  case 1:
    base = r[BX] + r[DI];
    break;
  case 2:
    base = r[BP] + r[SI];
    uses_bp = 1;
    break;
  case 3:
    base = r[BP] + r[DI];
    uses_bp = 1;
    break;
  case 4:
    base = r[SI];
    break;
  case 5:
    base = r[DI];
    break;
  case 6:
    if (!m.mod)
      base = fetch16();
    else {
      base = r[BP];
      uses_bp = 1;
    }
    break;
  default:
    base = r[BX];
    break;
  }
  if (m.mod == 1)
    base += (U16)(signed char)fetch8();
  if (m.mod == 2)
    base += fetch16();
  m.off = base;
  m.segment = seg[override >= 0 ? override : (uses_bp ? SS : DS)];
  return m;
}
static U16 read_rm(MOD m, int wide) {
  return m.mod == 3 ? (wide ? r[m.rm] : get8(m.rm))
                    : (wide ? rw(m.segment, m.off) : rb(m.segment, m.off));
}
static void write_rm(MOD m, int wide, U16 v) {
  if (m.mod == 3) {
    if (wide)
      r[m.rm] = v;
    else
      set8(m.rm, (U8)v);
  } else if (wide)
    ww(m.segment, m.off, v);
  else
    wb(m.segment, m.off, (U8)v);
}
/*
 * Windows 1.x uses the 8087 instruction set even on machines where the host
 * kernel is built with -mgeneral-regs-only.  The kernel scheduler already
 * preserves the current thread's x87 state with FXSAVE/FXRSTOR, so execute
 * guest x87 operations on the host FPU while translating all guest memory
 * operands through the DOS segment helpers below.  Guest exception masks are
 * retained in FpuControl, but host exceptions are always masked so a guest
 * #MF can never escape into the kernel.
 */
static void x87_apply_control(DOS_VM *vm) {
  U16 host_control = (U16)(vm->FpuControl | 0x003fu);
  __asm__ volatile("fldcw %0" : : "m"(host_control) : "memory");
}

static void x87_capture_status(DOS_VM *vm) {
  __asm__ volatile("fnstsw %0" : "=m"(vm->FpuStatus) : : "memory");
}

static void x87_initialize(DOS_VM *vm) {
  __asm__ volatile("fninit" : : : "memory");
  vm->FpuControl = 0x037fu;
  vm->FpuStatus = 0;
  vm->FpuInitialized = TRUE;
  x87_apply_control(vm);
}

static MOD decode_x87(int override, int address32) {
  if (!address32) return decode(override, 0);

  MOD m = {0};
  U8 modrm = fetch8();
  m.mod = modrm >> 6;
  m.reg = (modrm >> 3) & 7u;
  m.rm = modrm & 7u;
  if (m.mod == 3) return m;

  U32 base = 0, index = 0;
  int has_base = 1, uses_bp = 0;
  if (m.rm == 4) {
    U8 sib = fetch8();
    unsigned scale = sib >> 6;
    unsigned index_reg = (sib >> 3) & 7u;
    unsigned base_reg = sib & 7u;
    if (index_reg != 4u) index = r32[index_reg] << scale;
    if (m.mod == 0 && base_reg == 5u) has_base = 0;
    else {
      base = r32[base_reg];
      uses_bp = base_reg == BP || base_reg == SP;
    }
  } else if (m.mod == 0 && m.rm == 5) {
    has_base = 0;
  } else {
    base = r32[m.rm];
    uses_bp = m.rm == BP || m.rm == SP;
  }

  if (!has_base) base = fetch32();
  if (m.mod == 1) base += (U32)(INT32)(INT8)fetch8();
  else if (m.mod == 2) base += fetch32();
  U32 offset = base + index;
  m.off = offset;
  m.segment = seg[override >= 0 ? override : (uses_bp ? SS : DS)];
  return m;
}

static void x87_read_bytes(MOD m, U8 *out, U32 size) {
  for (U32 i = 0; i < size; ++i)
    out[i] = rb(m.segment, (U16)(m.off + i));
}

static void x87_write_bytes(MOD m, const U8 *in, U32 size) {
  for (U32 i = 0; i < size; ++i)
    wb(m.segment, (U16)(m.off + i), in[i]);
}

#define X87_ST2(mnemonic, n) \
  __asm__ volatile(mnemonic " %%st(" #n "), %%st(0)" : : : "memory")
#define X87_ST1(mnemonic, n) \
  __asm__ volatile(mnemonic " %%st(" #n ")" : : : "memory")
#define X87_ST_LOAD(n) \
  __asm__ volatile("fld %%st(" #n ")" : : : "memory")
#define X87_ST_EXCHANGE(n) \
  __asm__ volatile("fxch %%st(" #n ")" : : : "memory")

static void x87_d8_register(U8 operation, U8 index) {
#define X87_REG_CASE(mnemonic, n) case n: X87_ST2(mnemonic, n); break
#define X87_CMP_CASE(mnemonic, n) case n: X87_ST1(mnemonic, n); break
  switch (operation) {
  case 0:
    switch (index) {
      X87_REG_CASE("fadd", 0); X87_REG_CASE("fadd", 1);
      X87_REG_CASE("fadd", 2); X87_REG_CASE("fadd", 3);
      X87_REG_CASE("fadd", 4); X87_REG_CASE("fadd", 5);
      X87_REG_CASE("fadd", 6); X87_REG_CASE("fadd", 7);
    }
    break;
  case 1:
    switch (index) {
      X87_REG_CASE("fmul", 0); X87_REG_CASE("fmul", 1);
      X87_REG_CASE("fmul", 2); X87_REG_CASE("fmul", 3);
      X87_REG_CASE("fmul", 4); X87_REG_CASE("fmul", 5);
      X87_REG_CASE("fmul", 6); X87_REG_CASE("fmul", 7);
    }
    break;
  case 2:
    switch (index) {
      X87_CMP_CASE("fcom", 0); X87_CMP_CASE("fcom", 1);
      X87_CMP_CASE("fcom", 2); X87_CMP_CASE("fcom", 3);
      X87_CMP_CASE("fcom", 4); X87_CMP_CASE("fcom", 5);
      X87_CMP_CASE("fcom", 6); X87_CMP_CASE("fcom", 7);
    }
    break;
  case 3:
    switch (index) {
      X87_CMP_CASE("fcomp", 0); X87_CMP_CASE("fcomp", 1);
      X87_CMP_CASE("fcomp", 2); X87_CMP_CASE("fcomp", 3);
      X87_CMP_CASE("fcomp", 4); X87_CMP_CASE("fcomp", 5);
      X87_CMP_CASE("fcomp", 6); X87_CMP_CASE("fcomp", 7);
    }
    break;
  case 4:
    switch (index) {
      X87_REG_CASE("fsub", 0); X87_REG_CASE("fsub", 1);
      X87_REG_CASE("fsub", 2); X87_REG_CASE("fsub", 3);
      X87_REG_CASE("fsub", 4); X87_REG_CASE("fsub", 5);
      X87_REG_CASE("fsub", 6); X87_REG_CASE("fsub", 7);
    }
    break;
  case 5:
    switch (index) {
      X87_REG_CASE("fsubr", 0); X87_REG_CASE("fsubr", 1);
      X87_REG_CASE("fsubr", 2); X87_REG_CASE("fsubr", 3);
      X87_REG_CASE("fsubr", 4); X87_REG_CASE("fsubr", 5);
      X87_REG_CASE("fsubr", 6); X87_REG_CASE("fsubr", 7);
    }
    break;
  case 6:
    switch (index) {
      X87_REG_CASE("fdiv", 0); X87_REG_CASE("fdiv", 1);
      X87_REG_CASE("fdiv", 2); X87_REG_CASE("fdiv", 3);
      X87_REG_CASE("fdiv", 4); X87_REG_CASE("fdiv", 5);
      X87_REG_CASE("fdiv", 6); X87_REG_CASE("fdiv", 7);
    }
    break;
  case 7:
    switch (index) {
      X87_REG_CASE("fdivr", 0); X87_REG_CASE("fdivr", 1);
      X87_REG_CASE("fdivr", 2); X87_REG_CASE("fdivr", 3);
      X87_REG_CASE("fdivr", 4); X87_REG_CASE("fdivr", 5);
      X87_REG_CASE("fdivr", 6); X87_REG_CASE("fdivr", 7);
    }
    break;
  }
#undef X87_REG_CASE
#undef X87_CMP_CASE
}

static void x87_integer_arithmetic(U8 opcode, U8 operation, U32 raw,
                                   unsigned width) {
  if (opcode == 0xda) {
    switch (operation) {
    case 0: __asm__ volatile("fiaddl %0" : : "m"(raw) : "memory"); break;
    case 1: __asm__ volatile("fimull %0" : : "m"(raw) : "memory"); break;
    case 2: __asm__ volatile("ficoml %0" : : "m"(raw) : "memory"); break;
    case 3: __asm__ volatile("ficompl %0" : : "m"(raw) : "memory"); break;
    case 4: __asm__ volatile("fisubl %0" : : "m"(raw) : "memory"); break;
    case 5: __asm__ volatile("fisubrl %0" : : "m"(raw) : "memory"); break;
    case 6: __asm__ volatile("fidivl %0" : : "m"(raw) : "memory"); break;
    case 7: __asm__ volatile("fidivrl %0" : : "m"(raw) : "memory"); break;
    }
  } else {
    U16 raw16 = (U16)raw;
    switch (operation) {
    case 0: __asm__ volatile("fiadds %0" : : "m"(raw16) : "memory"); break;
    case 1: __asm__ volatile("fimuls %0" : : "m"(raw16) : "memory"); break;
    case 2: __asm__ volatile("ficoms %0" : : "m"(raw16) : "memory"); break;
    case 3: __asm__ volatile("ficomps %0" : : "m"(raw16) : "memory"); break;
    case 4: __asm__ volatile("fisubs %0" : : "m"(raw16) : "memory"); break;
    case 5: __asm__ volatile("fisubrs %0" : : "m"(raw16) : "memory"); break;
    case 6: __asm__ volatile("fidivs %0" : : "m"(raw16) : "memory"); break;
    case 7: __asm__ volatile("fidivrs %0" : : "m"(raw16) : "memory"); break;
    }
  }
  (void)width;
}

/*
 * The guest is a 16-bit DOS program. In 16-bit operand-size mode its x87
 * environment is 14 bytes and its FSAVE image is 94 bytes. The 64-bit host
 * stores the corresponding legacy environment in 28 bytes and FSAVE image
 * in 108 bytes. Translate the headers explicitly; the 80-byte x87 register
 * stack has the same packed 10-byte-per-register representation.
 */
static void x87_env16_to_host28(const U8 *guest, U8 *host) {
  memset(host, 0, 28);
  host[0] = guest[0]; host[1] = guest[1];
  host[4] = guest[2]; host[5] = guest[3];
  host[8] = guest[4]; host[9] = guest[5];
  host[12] = guest[6]; host[13] = guest[7];
  host[16] = guest[8]; host[17] = guest[9];
  host[20] = guest[10]; host[21] = guest[11];
  host[24] = guest[12]; host[25] = guest[13];
}

static void x87_env28_to_guest16(const U8 *host, U8 *guest) {
  guest[0] = host[0]; guest[1] = host[1];
  guest[2] = host[4]; guest[3] = host[5];
  guest[4] = host[8]; guest[5] = host[9];
  guest[6] = host[12]; guest[7] = host[13];
  guest[8] = host[16]; guest[9] = host[17];
  guest[10] = host[20]; guest[11] = host[21];
  guest[12] = host[24]; guest[13] = host[25];
}

static void x87_state16_to_host108(const U8 *guest, U8 *host) {
  x87_env16_to_host28(guest, host);
  memcpy(host + 28, guest + 14, 80);
}

static void x87_state108_to_guest94(const U8 *host, U8 *guest) {
  x87_env28_to_guest16(host, guest);
  memcpy(guest + 14, host + 28, 80);
}

static int x87_real(DOS_VM *vm, U8 opcode, int override, int address32,
                    int operand32, U16 instruction_cs, U16 instruction_ip) {
  if (!vm->FpuInitialized) x87_initialize(vm);
  x87_apply_control(vm);
  MOD m = decode_x87(override, address32);
  if (!vm->Running) return 1;
  if (!vm->FpuTraceLogged) {
    KeLog("[dos-x87] first x87 op=%02x modrm=%02x at %04x:%04x SS:SP=%04x:%04x BP=%04x AX=%04x flags=%04x\n",
          opcode, (U8)((m.mod << 6) | (m.reg << 3) | m.rm),
          instruction_cs, instruction_ip, vm->Segments[SS],
          vm->Registers[SP], vm->Registers[BP], vm->Registers[AX], vm->Flags);
    vm->FpuTraceLogged = TRUE;
  }
  U32 raw32 = 0;
  U64 raw64 = 0;
  U16 raw16 = 0;
  U8 temp[108];
  switch (opcode) {
  case 0xd8: /* Real arithmetic and compare, m32real or ST(i). */
    if (m.mod == 3) {
      x87_d8_register(m.reg, m.rm);
    } else {
      raw32 = read32(m.segment, m.off);
      switch (m.reg) {
      case 0: __asm__ volatile("fadds %0" : : "m"(raw32) : "memory"); break;
      case 1: __asm__ volatile("fmuls %0" : : "m"(raw32) : "memory"); break;
      case 2: __asm__ volatile("fcoms %0" : : "m"(raw32) : "memory"); break;
      case 3: __asm__ volatile("fcomps %0" : : "m"(raw32) : "memory"); break;
      case 4: __asm__ volatile("fsubs %0" : : "m"(raw32) : "memory"); break;
      case 5: __asm__ volatile("fsubrs %0" : : "m"(raw32) : "memory"); break;
      case 6: __asm__ volatile("fdivs %0" : : "m"(raw32) : "memory"); break;
      case 7: __asm__ volatile("fdivrs %0" : : "m"(raw32) : "memory"); break;
      }
    }
    break;

  case 0xd9:
    if (m.mod == 3) {
      if (m.reg == 0) {
        switch (m.rm) {
        case 0: X87_ST_LOAD(0); break; case 1: X87_ST_LOAD(1); break;
        case 2: X87_ST_LOAD(2); break; case 3: X87_ST_LOAD(3); break;
        case 4: X87_ST_LOAD(4); break; case 5: X87_ST_LOAD(5); break;
        case 6: X87_ST_LOAD(6); break; case 7: X87_ST_LOAD(7); break;
        }
      } else if (m.reg == 1) {
        switch (m.rm) {
        case 0: X87_ST_EXCHANGE(0); break; case 1: X87_ST_EXCHANGE(1); break;
        case 2: X87_ST_EXCHANGE(2); break; case 3: X87_ST_EXCHANGE(3); break;
        case 4: X87_ST_EXCHANGE(4); break; case 5: X87_ST_EXCHANGE(5); break;
        case 6: X87_ST_EXCHANGE(6); break; case 7: X87_ST_EXCHANGE(7); break;
        }
      } else if (m.reg == 2 && m.rm == 0) {
        __asm__ volatile("fnop" : : : "memory");
      } else if (m.reg == 4) {
        switch (m.rm) {
        case 0: __asm__ volatile("fchs" : : : "memory"); break;
        case 1: __asm__ volatile("fabs" : : : "memory"); break;
        case 4: __asm__ volatile("ftst" : : : "memory"); break;
        case 5: __asm__ volatile("fxam" : : : "memory"); break;
        case 8: __asm__ volatile("fld1" : : : "memory"); break;
        default: break;
        }
      } else if (m.reg == 5) {
        switch (m.rm) {
        case 0: __asm__ volatile("fld1" : : : "memory"); break;
        case 1: __asm__ volatile("fldl2t" : : : "memory"); break;
        case 2: __asm__ volatile("fldl2e" : : : "memory"); break;
        case 3: __asm__ volatile("fldpi" : : : "memory"); break;
        case 4: __asm__ volatile("fldlg2" : : : "memory"); break;
        case 5: __asm__ volatile("fldln2" : : : "memory"); break;
        case 6: __asm__ volatile("fldz" : : : "memory"); break;
        default: break;
        }
      } else if (m.reg == 6) {
        switch (m.rm) {
        case 0: __asm__ volatile("f2xm1" : : : "memory"); break;
        case 1: __asm__ volatile("fyl2x" : : : "memory"); break;
        case 2: __asm__ volatile("fptan" : : : "memory"); break;
        case 3: __asm__ volatile("fpatan" : : : "memory"); break;
        case 4: __asm__ volatile("fxtract" : : : "memory"); break;
        case 5: __asm__ volatile("fprem1" : : : "memory"); break;
        case 6: __asm__ volatile("fdecstp" : : : "memory"); break;
        case 7: __asm__ volatile("fincstp" : : : "memory"); break;
        }
      } else if (m.reg == 7) {
        switch (m.rm) {
        case 0: __asm__ volatile("fprem" : : : "memory"); break;
        case 1: __asm__ volatile("fyl2xp1" : : : "memory"); break;
        case 2: __asm__ volatile("fsqrt" : : : "memory"); break;
        case 3: __asm__ volatile("fsincos" : : : "memory"); break;
        case 4: __asm__ volatile("frndint" : : : "memory"); break;
        case 5: __asm__ volatile("fscale" : : : "memory"); break;
        case 6: __asm__ volatile("fsin" : : : "memory"); break;
        case 7: __asm__ volatile("fcos" : : : "memory"); break;
        }
      } else {
        KeLog("[dos] unsupported x87 D9 /%u rm=%u at %04x:%04x\n",
              m.reg, m.rm, instruction_cs, instruction_ip);
        fail("DOSVM: unsupported x87 D9 instruction\r\n");
      }
    } else if (m.reg == 0) {
      raw32 = read32(m.segment, m.off);
      __asm__ volatile("flds %0" : : "m"(raw32) : "memory");
    } else if (m.reg == 2 || m.reg == 3) {
      __asm__ volatile("fsts %0" : "=m"(raw32) : : "memory");
      write32(m.segment, m.off, raw32);
      if (m.reg == 3) __asm__ volatile("fstp %%st(0)" : : : "memory");
    } else if (m.reg == 4 || m.reg == 6) {
      U32 env_size = operand32 ? 28u : 14u;
      if (m.reg == 4) {
        if (operand32) {
          x87_read_bytes(m, temp, 28);
        } else {
          U8 guest_env[14];
          x87_read_bytes(m, guest_env, 14);
          x87_env16_to_host28(guest_env, temp);
        }
        vm->FpuControl = word(temp);
        temp[0] = (U8)(vm->FpuControl | 0x3fu);
        temp[1] = (U8)((vm->FpuControl | 0x3fu) >> 8);
        __asm__ volatile("fldenv %0" : : "m"(*(U8 (*)[28])temp) : "memory");
        x87_apply_control(vm);
      } else {
        __asm__ volatile("fnstenv %0" : "=m"(*(U8 (*)[28])temp) : : "memory");
        if (operand32) {
          temp[0] = (U8)vm->FpuControl;
          temp[1] = (U8)(vm->FpuControl >> 8);
          x87_write_bytes(m, temp, env_size);
        } else {
          U8 guest_env[14];
          temp[0] = (U8)vm->FpuControl;
          temp[1] = (U8)(vm->FpuControl >> 8);
          x87_env28_to_guest16(temp, guest_env);
          x87_write_bytes(m, guest_env, 14);
        }
        x87_apply_control(vm);
      }
    } else if (m.reg == 1) {
      /* DOSBox's FPU_ESC1_EA leaves this reserved memory group inert. */
    } else if (m.reg == 5) {
      vm->FpuControl = rw(m.segment, m.off);
      x87_apply_control(vm);
    } else if (m.reg == 7) {
      raw16 = vm->FpuControl;
      ww(m.segment, m.off, raw16);
    } else {
      KeLog("[dos] unsupported x87 D9 /%u mod=%u rm=%u at %04x:%04x\n",
            m.reg, m.mod, m.rm, instruction_cs, instruction_ip);
      fail("DOSVM: unsupported x87 D9 instruction\r\n");
    }
    break;

  case 0xda:
  case 0xde:
    if (m.mod == 3) {
      /* FCMOV variants use the guest's arithmetic flags. Copy ST(i) to ST0
       * only when the condition is true; FLD + FSTP keeps the stack depth. */
      int move = 0;
      if (opcode == 0xda) {
        if (m.reg == 0) move = !!(vm->Flags & CF);
        else if (m.reg == 1) move = !!(vm->Flags & ZF);
        else if (m.reg == 2) move = !!(vm->Flags & (CF | ZF));
        else if (m.reg == 3) move = !!(vm->Flags & 4u);
        else if (m.reg == 4) move = !(vm->Flags & CF);
        else if (m.reg == 5) move = !(vm->Flags & ZF);
        else if (m.reg == 6) move = !(vm->Flags & (CF | ZF));
        else move = !(vm->Flags & 4u);
        if (move) {
          switch (m.rm) {
          case 0: __asm__ volatile("fld %%st(0); fstp %%st(1)" : : : "memory"); break;
          case 1: __asm__ volatile("fld %%st(1); fstp %%st(1)" : : : "memory"); break;
          case 2: __asm__ volatile("fld %%st(2); fstp %%st(1)" : : : "memory"); break;
          case 3: __asm__ volatile("fld %%st(3); fstp %%st(1)" : : : "memory"); break;
          case 4: __asm__ volatile("fld %%st(4); fstp %%st(1)" : : : "memory"); break;
          case 5: __asm__ volatile("fld %%st(5); fstp %%st(1)" : : : "memory"); break;
          case 6: __asm__ volatile("fld %%st(6); fstp %%st(1)" : : : "memory"); break;
          case 7: __asm__ volatile("fld %%st(7); fstp %%st(1)" : : : "memory"); break;
          }
        }
      } else {
        /* DE D9 (ModR/M /3,rm=1) is the special FCOMPP encoding.
         * DE C9 is FMULP ST(1),ST(0), handled by /1 below. */
        if (m.reg == 3 && m.rm == 1) __asm__ volatile("fcompp" : : : "memory");
        else if (m.reg == 3) {
          /* DE /3 compares ST(0) with ST(i), then pops once.  rm=1 is the
           * overlapping FCOMPP encoding handled above; the other stack
           * registers are ordinary FCOMP instructions. */
          switch (m.rm) {
          case 0: __asm__ volatile("fcomp %%st(0)" : : : "memory"); break;
          case 2: __asm__ volatile("fcomp %%st(2)" : : : "memory"); break;
          case 3: __asm__ volatile("fcomp %%st(3)" : : : "memory"); break;
          case 4: __asm__ volatile("fcomp %%st(4)" : : : "memory"); break;
          case 5: __asm__ volatile("fcomp %%st(5)" : : : "memory"); break;
          case 6: __asm__ volatile("fcomp %%st(6)" : : : "memory"); break;
          case 7: __asm__ volatile("fcomp %%st(7)" : : : "memory"); break;
          }
        }
        else {
          switch (m.reg) {
          case 0: switch (m.rm) {
            case 0: __asm__ volatile("faddp %%st(0), %%st(0)" : : : "memory"); break;
            case 1: __asm__ volatile("faddp %%st(0), %%st(1)" : : : "memory"); break;
            case 2: __asm__ volatile("faddp %%st(0), %%st(2)" : : : "memory"); break;
            case 3: __asm__ volatile("faddp %%st(0), %%st(3)" : : : "memory"); break;
            case 4: __asm__ volatile("faddp %%st(0), %%st(4)" : : : "memory"); break;
            case 5: __asm__ volatile("faddp %%st(0), %%st(5)" : : : "memory"); break;
            case 6: __asm__ volatile("faddp %%st(0), %%st(6)" : : : "memory"); break;
            case 7: __asm__ volatile("faddp %%st(0), %%st(7)" : : : "memory"); break;
          } break;
          case 1: switch (m.rm) {
            case 0: __asm__ volatile("fmulp %%st(0), %%st(0)" : : : "memory"); break;
            case 1: __asm__ volatile("fmulp %%st(0), %%st(1)" : : : "memory"); break;
            case 2: __asm__ volatile("fmulp %%st(0), %%st(2)" : : : "memory"); break;
            case 3: __asm__ volatile("fmulp %%st(0), %%st(3)" : : : "memory"); break;
            case 4: __asm__ volatile("fmulp %%st(0), %%st(4)" : : : "memory"); break;
            case 5: __asm__ volatile("fmulp %%st(0), %%st(5)" : : : "memory"); break;
            case 6: __asm__ volatile("fmulp %%st(0), %%st(6)" : : : "memory"); break;
            case 7: __asm__ volatile("fmulp %%st(0), %%st(7)" : : : "memory"); break;
          } break;
          case 4: case 5: case 6: case 7:
            /* Common DE pop arithmetic is used by Windows' FPU dispatch. */
            if (m.reg == 4) {
              switch (m.rm) {
              case 0: __asm__ volatile("fsubrp %%st(0), %%st(0)" : : : "memory"); break;
              case 1: __asm__ volatile("fsubrp %%st(0), %%st(1)" : : : "memory"); break;
              case 2: __asm__ volatile("fsubrp %%st(0), %%st(2)" : : : "memory"); break;
              case 3: __asm__ volatile("fsubrp %%st(0), %%st(3)" : : : "memory"); break;
              case 4: __asm__ volatile("fsubrp %%st(0), %%st(4)" : : : "memory"); break;
              case 5: __asm__ volatile("fsubrp %%st(0), %%st(5)" : : : "memory"); break;
              case 6: __asm__ volatile("fsubrp %%st(0), %%st(6)" : : : "memory"); break;
              case 7: __asm__ volatile("fsubrp %%st(0), %%st(7)" : : : "memory"); break;
              }
            } else if (m.reg == 5) {
              switch (m.rm) {
              case 0: __asm__ volatile("fsubp %%st(0), %%st(0)" : : : "memory"); break;
              case 1: __asm__ volatile("fsubp %%st(0), %%st(1)" : : : "memory"); break;
              case 2: __asm__ volatile("fsubp %%st(0), %%st(2)" : : : "memory"); break;
              case 3: __asm__ volatile("fsubp %%st(0), %%st(3)" : : : "memory"); break;
              case 4: __asm__ volatile("fsubp %%st(0), %%st(4)" : : : "memory"); break;
              case 5: __asm__ volatile("fsubp %%st(0), %%st(5)" : : : "memory"); break;
              case 6: __asm__ volatile("fsubp %%st(0), %%st(6)" : : : "memory"); break;
              case 7: __asm__ volatile("fsubp %%st(0), %%st(7)" : : : "memory"); break;
              }
            } else if (m.reg == 6) {
              switch (m.rm) {
              case 0: __asm__ volatile("fdivrp %%st(0), %%st(0)" : : : "memory"); break;
              case 1: __asm__ volatile("fdivrp %%st(0), %%st(1)" : : : "memory"); break;
              case 2: __asm__ volatile("fdivrp %%st(0), %%st(2)" : : : "memory"); break;
              case 3: __asm__ volatile("fdivrp %%st(0), %%st(3)" : : : "memory"); break;
              case 4: __asm__ volatile("fdivrp %%st(0), %%st(4)" : : : "memory"); break;
              case 5: __asm__ volatile("fdivrp %%st(0), %%st(5)" : : : "memory"); break;
              case 6: __asm__ volatile("fdivrp %%st(0), %%st(6)" : : : "memory"); break;
              case 7: __asm__ volatile("fdivrp %%st(0), %%st(7)" : : : "memory"); break;
              }
            } else {
              switch (m.rm) {
              case 0: __asm__ volatile("fdivp %%st(0), %%st(0)" : : : "memory"); break;
              case 1: __asm__ volatile("fdivp %%st(0), %%st(1)" : : : "memory"); break;
              case 2: __asm__ volatile("fdivp %%st(0), %%st(2)" : : : "memory"); break;
              case 3: __asm__ volatile("fdivp %%st(0), %%st(3)" : : : "memory"); break;
              case 4: __asm__ volatile("fdivp %%st(0), %%st(4)" : : : "memory"); break;
              case 5: __asm__ volatile("fdivp %%st(0), %%st(5)" : : : "memory"); break;
              case 6: __asm__ volatile("fdivp %%st(0), %%st(6)" : : : "memory"); break;
              case 7: __asm__ volatile("fdivp %%st(0), %%st(7)" : : : "memory"); break;
              }
            }
            break;
          default:
            KeLog("[dos] unsupported x87 DE register /%u rm=%u at %04x:%04x\n",
                  m.reg, m.rm, instruction_cs, instruction_ip);
            fail("DOSVM: unsupported x87 DE register instruction\r\n");
            break;
          }
        }
      }
    } else {
      if (opcode == 0xda) raw32 = read32(m.segment, m.off);
      else raw16 = rw(m.segment, m.off);
      x87_integer_arithmetic(opcode, m.reg, opcode == 0xda ? raw32 : raw16,
                             opcode == 0xda ? 32u : 16u);
    }
    break;

  case 0xdb:
    if (m.mod == 3) {
      if (m.reg <= 3) { /* FCMOVNB/NE/NBE/NU ST0,ST(i). */
        int move = m.reg == 0 ? !(vm->Flags & CF) :
                   m.reg == 1 ? !(vm->Flags & ZF) :
                   m.reg == 2 ? !(vm->Flags & (CF | ZF)) :
                                !(vm->Flags & 4u);
        if (move) {
          switch (m.rm) {
          case 0: __asm__ volatile("fld %%st(0); fstp %%st(1)" : : : "memory"); break;
          case 1: __asm__ volatile("fld %%st(1); fstp %%st(1)" : : : "memory"); break;
          case 2: __asm__ volatile("fld %%st(2); fstp %%st(1)" : : : "memory"); break;
          case 3: __asm__ volatile("fld %%st(3); fstp %%st(1)" : : : "memory"); break;
          case 4: __asm__ volatile("fld %%st(4); fstp %%st(1)" : : : "memory"); break;
          case 5: __asm__ volatile("fld %%st(5); fstp %%st(1)" : : : "memory"); break;
          case 6: __asm__ volatile("fld %%st(6); fstp %%st(1)" : : : "memory"); break;
          case 7: __asm__ volatile("fld %%st(7); fstp %%st(1)" : : : "memory"); break;
          }
        }
      } else if (m.reg == 4 && m.rm == 2) { /* FNCLEX */
        __asm__ volatile("fnclex" : : : "memory");
      } else if (m.reg == 4 && m.rm == 3) { /* FNINIT */
        __asm__ volatile("fninit" : : : "memory");
        vm->FpuControl = 0x037fu;
      } else if (m.reg == 4 && (m.rm == 0 || m.rm == 1 || m.rm == 4)) {
        /* FENI, FDISI and FSETPM are obsolete mode controls on 80387+. */
      } else if (m.reg == 5 || m.reg == 6) {
        /* FUCOMI/FCOMI ST(0),ST(i): DB E8+i / DB F0+i (Pentium Pro).
         * These write the integer condition flags directly, unlike FUCOM.
         * DOSBox's FPU interpreter implements the same status-to-EFLAGS
         * mapping.  FCOMI/UCOMI also clear OF, SF and AF. */
        U64 host_flags;
        switch (m.rm) {
        case 0: __asm__ volatile("fucomi %%st(0), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
        case 1: __asm__ volatile("fucomi %%st(1), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
        case 2: __asm__ volatile("fucomi %%st(2), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
        case 3: __asm__ volatile("fucomi %%st(3), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
        case 4: __asm__ volatile("fucomi %%st(4), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
        case 5: __asm__ volatile("fucomi %%st(5), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
        case 6: __asm__ volatile("fucomi %%st(6), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
        default: __asm__ volatile("fucomi %%st(7), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
        }
        if (m.reg == 6) {
          /* FCOMI raises the invalid-operation exception for any NaN. */
          /* The emulator's default masked-exception mode leaves the same
           * unordered condition codes as FUCOMI. */
        }
        vm->Flags = (vm->Flags & ~(CF | 0x04u | ZF | SF | OF | 0x10u)) |
                    ((U32)host_flags & (CF | 0x04u | ZF));
      } else {
        KeLog("[dos] unsupported x87 DB /%u rm=%u at %04x:%04x\n",
              m.reg, m.rm, instruction_cs, instruction_ip);
        fail("DOSVM: unsupported x87 DB instruction\r\n");
      }
    } else if (m.reg == 0 || m.reg == 1 || m.reg == 2 || m.reg == 3) {
      if (m.reg == 0) {
        raw32 = read32(m.segment, m.off);
        __asm__ volatile("fildl %0" : : "m"(raw32) : "memory");
      } else if (m.reg == 1) {
        U16 old = (U16)(vm->FpuControl | 0x003fu);
        U16 trunc = (U16)((old & ~0x0c00u) | 0x0c00u);
        __asm__ volatile("fldcw %0" : : "m"(trunc) : "memory");
        __asm__ volatile("fistpl %0" : "=m"(raw32) : : "memory");
        __asm__ volatile("fldcw %0" : : "m"(old) : "memory");
        write32(m.segment, m.off, raw32);
      } else if (m.reg == 2) {
        __asm__ volatile("fistl %0" : "=m"(raw32) : : "memory");
        write32(m.segment, m.off, raw32);
      } else {
        __asm__ volatile("fistpl %0" : "=m"(raw32) : : "memory");
        write32(m.segment, m.off, raw32);
      }
    } else if (m.reg == 5 || m.reg == 7) {
      if (m.reg == 5) {
        x87_read_bytes(m, temp, 10);
        __asm__ volatile("fldt %0" : : "m"(*(U8 (*)[10])temp) : "memory");
      } else {
        __asm__ volatile("fstpt %0" : "=m"(*(U8 (*)[10])temp) : : "memory");
        x87_write_bytes(m, temp, 10);
      }
    } else if (m.reg == 4 || m.reg == 6) {
      if (m.reg == 4) {
        x87_read_bytes(m, temp, 10);
        __asm__ volatile("fbld %0" : : "m"(*(U8 (*)[10])temp) : "memory");
      } else {
        __asm__ volatile("fbstp %0" : "=m"(*(U8 (*)[10])temp) : : "memory");
        x87_write_bytes(m, temp, 10);
      }
    }
    break;

  case 0xdc:
    if (m.mod == 3) {
      /* DC register forms write ST(i), unlike the D8 forms which write ST0. */
      switch (m.reg) {
#define X87_DC_CASE(mn, n) case n: __asm__ volatile(mn " %%st(0), %%st(" #n ")" : : : "memory"); break
      case 0: switch (m.rm) { X87_DC_CASE("fadd",0); X87_DC_CASE("fadd",1); X87_DC_CASE("fadd",2); X87_DC_CASE("fadd",3); X87_DC_CASE("fadd",4); X87_DC_CASE("fadd",5); X87_DC_CASE("fadd",6); X87_DC_CASE("fadd",7); } break;
      case 1: switch (m.rm) { X87_DC_CASE("fmul",0); X87_DC_CASE("fmul",1); X87_DC_CASE("fmul",2); X87_DC_CASE("fmul",3); X87_DC_CASE("fmul",4); X87_DC_CASE("fmul",5); X87_DC_CASE("fmul",6); X87_DC_CASE("fmul",7); } break;
      case 4: switch (m.rm) { X87_DC_CASE("fsubr",0); X87_DC_CASE("fsubr",1); X87_DC_CASE("fsubr",2); X87_DC_CASE("fsubr",3); X87_DC_CASE("fsubr",4); X87_DC_CASE("fsubr",5); X87_DC_CASE("fsubr",6); X87_DC_CASE("fsubr",7); } break;
      case 5: switch (m.rm) { X87_DC_CASE("fsub",0); X87_DC_CASE("fsub",1); X87_DC_CASE("fsub",2); X87_DC_CASE("fsub",3); X87_DC_CASE("fsub",4); X87_DC_CASE("fsub",5); X87_DC_CASE("fsub",6); X87_DC_CASE("fsub",7); } break;
      case 6: switch (m.rm) { X87_DC_CASE("fdivr",0); X87_DC_CASE("fdivr",1); X87_DC_CASE("fdivr",2); X87_DC_CASE("fdivr",3); X87_DC_CASE("fdivr",4); X87_DC_CASE("fdivr",5); X87_DC_CASE("fdivr",6); X87_DC_CASE("fdivr",7); } break;
      case 7: switch (m.rm) { X87_DC_CASE("fdiv",0); X87_DC_CASE("fdiv",1); X87_DC_CASE("fdiv",2); X87_DC_CASE("fdiv",3); X87_DC_CASE("fdiv",4); X87_DC_CASE("fdiv",5); X87_DC_CASE("fdiv",6); X87_DC_CASE("fdiv",7); } break;
      default:
        KeLog("[dos] unsupported x87 DC register /%u rm=%u at %04x:%04x\n", m.reg, m.rm, instruction_cs, instruction_ip);
        fail("DOSVM: unsupported x87 DC register instruction\r\n");
        break;
      }
#undef X87_DC_CASE
    } else {
      raw64 = 0;
      for (U32 i = 0; i < 8; ++i) raw64 |= (U64)rb(m.segment, (U16)(m.off + i)) << (i * 8u);
      switch (m.reg) {
      case 0: __asm__ volatile("faddl %0" : : "m"(raw64) : "memory"); break;
      case 1: __asm__ volatile("fmull %0" : : "m"(raw64) : "memory"); break;
      case 2: __asm__ volatile("fcoml %0" : : "m"(raw64) : "memory"); break;
      case 3: __asm__ volatile("fcompl %0" : : "m"(raw64) : "memory"); break;
      case 4: __asm__ volatile("fsubl %0" : : "m"(raw64) : "memory"); break;
      case 5: __asm__ volatile("fsubrl %0" : : "m"(raw64) : "memory"); break;
      case 6: __asm__ volatile("fdivl %0" : : "m"(raw64) : "memory"); break;
      case 7: __asm__ volatile("fdivrl %0" : : "m"(raw64) : "memory"); break;
      }
    }
    break;

  case 0xdd:
    if (m.mod == 3) {
      switch (m.reg) {
      case 0:
        switch (m.rm) {
        case 0: __asm__ volatile("ffree %%st(0)" : : : "memory"); break; case 1: __asm__ volatile("ffree %%st(1)" : : : "memory"); break;
        case 2: __asm__ volatile("ffree %%st(2)" : : : "memory"); break; case 3: __asm__ volatile("ffree %%st(3)" : : : "memory"); break;
        case 4: __asm__ volatile("ffree %%st(4)" : : : "memory"); break; case 5: __asm__ volatile("ffree %%st(5)" : : : "memory"); break;
        case 6: __asm__ volatile("ffree %%st(6)" : : : "memory"); break; case 7: __asm__ volatile("ffree %%st(7)" : : : "memory"); break;
        } break;
      case 2: case 3:
        switch (m.rm) {
        case 0: __asm__ volatile("fst %%st(0)" : : : "memory"); break; case 1: __asm__ volatile("fst %%st(1)" : : : "memory"); break;
        case 2: __asm__ volatile("fst %%st(2)" : : : "memory"); break; case 3: __asm__ volatile("fst %%st(3)" : : : "memory"); break;
        case 4: __asm__ volatile("fst %%st(4)" : : : "memory"); break; case 5: __asm__ volatile("fst %%st(5)" : : : "memory"); break;
        case 6: __asm__ volatile("fst %%st(6)" : : : "memory"); break; case 7: __asm__ volatile("fst %%st(7)" : : : "memory"); break;
        }
        if (m.reg == 3) __asm__ volatile("fstp %%st(0)" : : : "memory");
        break;
      case 4: case 5:
        switch (m.rm) {
        case 0: if (m.reg == 4) __asm__ volatile("fucom %%st(0)" : : : "memory"); else __asm__ volatile("fucomp %%st(0)" : : : "memory"); break;
        case 1: if (m.reg == 4) __asm__ volatile("fucom %%st(1)" : : : "memory"); else __asm__ volatile("fucomp %%st(1)" : : : "memory"); break;
        case 2: if (m.reg == 4) __asm__ volatile("fucom %%st(2)" : : : "memory"); else __asm__ volatile("fucomp %%st(2)" : : : "memory"); break;
        case 3: if (m.reg == 4) __asm__ volatile("fucom %%st(3)" : : : "memory"); else __asm__ volatile("fucomp %%st(3)" : : : "memory"); break;
        case 4: if (m.reg == 4) __asm__ volatile("fucom %%st(4)" : : : "memory"); else __asm__ volatile("fucomp %%st(4)" : : : "memory"); break;
        case 5: if (m.reg == 4) __asm__ volatile("fucom %%st(5)" : : : "memory"); else __asm__ volatile("fucomp %%st(5)" : : : "memory"); break;
        case 6: if (m.reg == 4) __asm__ volatile("fucom %%st(6)" : : : "memory"); else __asm__ volatile("fucomp %%st(6)" : : : "memory"); break;
        case 7: if (m.reg == 4) __asm__ volatile("fucom %%st(7)" : : : "memory"); else __asm__ volatile("fucomp %%st(7)" : : : "memory"); break;
        }
        break;
      default:
        /* Reserved register forms raise #UD. DOSX probes these encodings
         * while selecting an x87-compatible execution path. */
        if (dos_has_guest_interrupt_handler(6u)) {
          ip = instruction_ip;
          dos_int(6);
          return vm->Running;
        }
        break;
      }
    } else if (m.reg == 0) {
      raw64 = 0;
      for (U32 i = 0; i < 8; ++i) raw64 |= (U64)rb(m.segment, (U16)(m.off + i)) << (i * 8u);
      __asm__ volatile("fldl %0" : : "m"(raw64) : "memory");
    } else if (m.reg == 1) { /* FISTTP m64int (truncate, independent of RC). */
      U16 old = (U16)(vm->FpuControl | 0x003fu);
      U16 trunc = (U16)((old & ~0x0c00u) | 0x0c00u);
      __asm__ volatile("fldcw %0" : : "m"(trunc) : "memory");
      __asm__ volatile("fistpll %0" : "=m"(raw64) : : "memory");
      __asm__ volatile("fldcw %0" : : "m"(old) : "memory");
      for (U32 i = 0; i < 8; ++i)
        wb(m.segment, (U16)(m.off + i), (U8)(raw64 >> (i * 8u)));
    } else if (m.reg == 2 || m.reg == 3) {
      __asm__ volatile("fstl %0" : "=m"(raw64) : : "memory");
      for (U32 i = 0; i < 8; ++i) wb(m.segment, (U16)(m.off + i), (U8)(raw64 >> (i * 8u)));
      if (m.reg == 3) __asm__ volatile("fstp %%st(0)" : : : "memory");
    } else if (m.reg == 4 || m.reg == 6) {
      if (m.reg == 4) {
        if (operand32) {
          x87_read_bytes(m, temp, 108);
          vm->FpuControl = word(temp);
        } else {
          U8 guest_state[94];
          x87_read_bytes(m, guest_state, 94);
          vm->FpuControl = word(guest_state);
          x87_state16_to_host108(guest_state, temp);
        }
        temp[0] = (U8)(vm->FpuControl | 0x3fu);
        temp[1] = (U8)((vm->FpuControl | 0x3fu) >> 8);
        __asm__ volatile("frstor %0" : : "m"(*(U8 (*)[108])temp) : "memory");
        x87_apply_control(vm);
      } else {
        __asm__ volatile("fnsave %0" : "=m"(*(U8 (*)[108])temp) : : "memory");
        if (operand32) {
          temp[0] = (U8)vm->FpuControl;
          temp[1] = (U8)(vm->FpuControl >> 8);
          x87_write_bytes(m, temp, 108);
        } else {
          U8 guest_state[94];
          temp[0] = (U8)vm->FpuControl;
          temp[1] = (U8)(vm->FpuControl >> 8);
          x87_state108_to_guest94(temp, guest_state);
          x87_write_bytes(m, guest_state, 94);
        }
        x87_apply_control(vm);
      }
    } else if (m.reg == 7) {
      x87_capture_status(vm);
      ww(m.segment, m.off, vm->FpuStatus);
    } else {
      /* Reserved x87 memory forms are ignored by the DOS compatibility FPU.
       * DOSX uses DD /5 as a probe before choosing its protected-mode path. */
    }
    break;

  case 0xdf:
    if (m.mod == 3 && m.reg == 0) { /* FFREEP ST(i): free then pop ST0. */
      switch (m.rm) {
      case 0: __asm__ volatile("ffree %%st(0); fstp %%st(0)" : : : "memory"); break;
      case 1: __asm__ volatile("ffree %%st(1); fstp %%st(0)" : : : "memory"); break;
      case 2: __asm__ volatile("ffree %%st(2); fstp %%st(0)" : : : "memory"); break;
      case 3: __asm__ volatile("ffree %%st(3); fstp %%st(0)" : : : "memory"); break;
      case 4: __asm__ volatile("ffree %%st(4); fstp %%st(0)" : : : "memory"); break;
      case 5: __asm__ volatile("ffree %%st(5); fstp %%st(0)" : : : "memory"); break;
      case 6: __asm__ volatile("ffree %%st(6); fstp %%st(0)" : : : "memory"); break;
      case 7: __asm__ volatile("ffree %%st(7); fstp %%st(0)" : : : "memory"); break;
      }
    } else if (m.mod == 3 && m.reg == 1) { /* FXCH ST(i). */
      switch (m.rm) {
      case 0: X87_ST_EXCHANGE(0); break; case 1: X87_ST_EXCHANGE(1); break;
      case 2: X87_ST_EXCHANGE(2); break; case 3: X87_ST_EXCHANGE(3); break;
      case 4: X87_ST_EXCHANGE(4); break; case 5: X87_ST_EXCHANGE(5); break;
      case 6: X87_ST_EXCHANGE(6); break; case 7: X87_ST_EXCHANGE(7); break;
      }
    } else if (m.mod == 3 && m.reg == 4 && m.rm == 0) {
      x87_capture_status(vm);
      vm->Registers[AX] = vm->FpuStatus;
      vm->Registers32[AX] = (vm->Registers32[AX] & 0xffff0000u) | vm->FpuStatus;
    } else if (m.mod == 3 && (m.reg == 5 || m.reg == 6)) {
      U64 host_flags = 0;
      switch (m.rm) {
      case 0: if (m.reg == 5) __asm__ volatile("fucomip %%st(0), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); else __asm__ volatile("fcomip %%st(0), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
      case 1: if (m.reg == 5) __asm__ volatile("fucomip %%st(1), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); else __asm__ volatile("fcomip %%st(1), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
      case 2: if (m.reg == 5) __asm__ volatile("fucomip %%st(2), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); else __asm__ volatile("fcomip %%st(2), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
      case 3: if (m.reg == 5) __asm__ volatile("fucomip %%st(3), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); else __asm__ volatile("fcomip %%st(3), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
      case 4: if (m.reg == 5) __asm__ volatile("fucomip %%st(4), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); else __asm__ volatile("fcomip %%st(4), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
      case 5: if (m.reg == 5) __asm__ volatile("fucomip %%st(5), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); else __asm__ volatile("fcomip %%st(5), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
      case 6: if (m.reg == 5) __asm__ volatile("fucomip %%st(6), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); else __asm__ volatile("fcomip %%st(6), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
      case 7: if (m.reg == 5) __asm__ volatile("fucomip %%st(7), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); else __asm__ volatile("fcomip %%st(7), %%st(0); pushfq; popq %0" : "=r"(host_flags) : : "cc", "memory"); break;
      }
      vm->Flags = (U16)((vm->Flags & ~(CF | ZF | 4u | SF | OF | 0x10u)) |
                        (host_flags & (CF | ZF | 4u)) | 2u);
    } else if (m.mod == 3 && m.reg == 7) {
      /* The 8087/287 treated the otherwise-reserved DF register encodings
       * as empty FPU escape operations.  DOS extenders use these encodings
       * while probing the coprocessor, so preserve the legacy no-op behavior. */
    } else if (m.mod != 3 && (m.reg == 0 || m.reg == 1 || m.reg == 2 || m.reg == 3)) {
      if (m.reg == 0) {
        raw16 = rw(m.segment, m.off);
        __asm__ volatile("filds %0" : : "m"(raw16) : "memory");
      } else if (m.reg == 1) {
        U16 old = (U16)(vm->FpuControl | 0x003fu);
        U16 trunc = (U16)((old & ~0x0c00u) | 0x0c00u);
        __asm__ volatile("fldcw %0" : : "m"(trunc) : "memory");
        __asm__ volatile("fistps %0" : "=m"(raw16) : : "memory");
        __asm__ volatile("fldcw %0" : : "m"(old) : "memory");
        ww(m.segment, m.off, raw16);
      } else if (m.reg == 2) {
        __asm__ volatile("fists %0" : "=m"(raw16) : : "memory");
        ww(m.segment, m.off, raw16);
      } else {
        __asm__ volatile("fistps %0" : "=m"(raw16) : : "memory");
        ww(m.segment, m.off, raw16);
      }
    } else if (m.mod != 3 && (m.reg == 4 || m.reg == 5 ||
                              m.reg == 6 || m.reg == 7)) {
      if (m.reg == 4) { /* FBLD m80bcd */
        for (U32 i = 0; i < 10; i++) temp[i] = rb(m.segment, (U16)(m.off + i));
        __asm__ volatile("fbld %0" : : "m"(*(U8 (*)[10])temp) : "memory");
      } else if (m.reg == 5) {
        raw64 = 0;
        for (U32 i = 0; i < 8; ++i)
          raw64 |= (U64)rb(m.segment, (U16)(m.off + i)) << (i * 8u);
        __asm__ volatile("fildll %0" : : "m"(raw64) : "memory");
      } else if (m.reg == 6) { /* FBSTP m80bcd */
        __asm__ volatile("fbstp %0" : "=m"(*(U8 (*)[10])temp) : : "memory");
        for (U32 i = 0; i < 10; i++) wb(m.segment, (U16)(m.off + i), temp[i]);
      } else {
        __asm__ volatile("fistpll %0" : "=m"(raw64) : : "memory");
        for (U32 i = 0; i < 8; ++i)
          wb(m.segment, (U16)(m.off + i), (U8)(raw64 >> (i * 8u)));
      }
    } else {
      KeLog("[dos] unsupported x87 DF /%u mod=%u rm=%u at %04x:%04x\n", m.reg, m.mod, m.rm, instruction_cs, instruction_ip);
      fail("DOSVM: unsupported x87 DF instruction\r\n");
    }
    break;

  default:
    return 0;
  }

  x87_capture_status(vm);
  return vm->Running;
}

#undef X87_ST2
#undef X87_ST1
#undef X87_ST_LOAD
#undef X87_ST_EXCHANGE

void fail(const char *s) {
  if (current()->PendingException) return;
  if (!fault) {
    KeLog("[dos] fault %04x:%08x ss:sp=%04x:%08x %s", seg[CS], current()->CurrentInstructionIp, seg[SS], current()->ProtectedMode ? pm_stack_pointer(current()) : r[SP], s);
    say(s);
  }
  fault = 1;
  running = 0;
  exit_code = 255;
}

static U16 shift_value(U8 kind, U16 value, U8 count, int wide) {
  U16 mask = wide ? 0xffff : 0xff, sign = wide ? 0x8000 : 0x80;
  U16 original = value & mask;
  count &= 31;
  if (!count)
    return original;
  U16 v = original, carry = 0, rotate_carry = !!(flags & CF);
  for (U8 i = 0; i < count; i++) {
    if (kind == 0) {
      carry = !!(v & sign);
      v = ((v << 1) | carry) & mask;
    } else if (kind == 1) {
      carry = v & 1;
      v = (v >> 1) | (carry ? sign : 0);
    } else if (kind == 2) { /* RCL: rotate through the carry flag */
      carry = !!(v & sign);
      v = ((v << 1) | rotate_carry) & mask;
      rotate_carry = carry;
    } else if (kind == 3) { /* RCR: rotate through the carry flag */
      carry = v & 1;
      v = (v >> 1) | (rotate_carry ? sign : 0);
      rotate_carry = carry;
    } else if (kind == 4 || kind == 6) {
      carry = !!(v & sign);
      v = (v << 1) & mask;
    } else if (kind == 5) {
      carry = v & 1;
      v >>= 1;
    } else if (kind == 7) {
      carry = v & 1;
      v = (v >> 1) | (v & sign);
    } else {
      fail("DOS: unsupported rotate\r\n");
      return original;
    }
  }
  flags = (flags & ~CF) | (carry ? CF : 0);
  if (kind >= 4) {
    flags &= ~(ZF | SF | 4u);
    if (!v)
      flags |= ZF;
    if (v & sign)
      flags |= SF;
    if (parity((U8)v))
      flags |= 4;
  }
  if (count == 1) {
    flags &= ~OF;
    if (kind == 4 || kind == 6 || kind == 0 || kind == 2) {
      if (!!(v & sign) != carry)
        flags |= OF;
    } else if (kind == 5) {
      if (original & sign)
        flags |= OF;
    } else if (kind == 1 || kind == 3) {
      if ((v & sign) != (v & (sign >> 1)) << 1)
        flags |= OF;
    }
  }
  return v;
}

static int condition_flags(U32 tested_flags, unsigned cc) {
  int c = !!(tested_flags & CF), z = !!(tested_flags & ZF), s = !!(tested_flags & SF),
      o = !!(tested_flags & OF), p = !!(tested_flags & 4);
  switch (cc >> 1) {
  case 0:
    return o ^ (cc & 1);
  case 1:
    return c ^ (cc & 1);
  case 2:
    return z ^ (cc & 1);
  case 3:
    return (c || z) ^ (cc & 1);
  case 4:
    return s ^ (cc & 1);
  case 5:
    return p ^ (cc & 1);
  case 6:
    return (s != o) ^ (cc & 1);
  default:
    return (z || (s != o)) ^ (cc & 1);
  }
}

static int condition(unsigned cc) {
  DOS_VM *vm = current();
  return condition_flags(vm->ProtectedMode ? vm->Eflags : vm->Flags, cc);
}

static __attribute__((always_inline)) inline void step_vm_body(DOS_VM *vm) {

  if (vm && vm->BootDisk && !vm->ProtectedMode) {
    static U16 previous_cs, previous_ip;
    static BOOLEAN have_previous;
    if (vm->Segments[CS] == 0x0c01u &&
        (!have_previous || previous_cs != 0x0c01u)) {
      static U32 w95_c01_entries;
      if (w95_c01_entries++ < 24u) {
        U32 from = ((U32)previous_cs << 4) + previous_ip;
        U32 target = ((U32)vm->Segments[CS] << 4) + vm->Ip;
        U32 stack = ((U32)vm->Segments[SS] << 4) + vm->Registers[SP];
        KeLog("[dos-w95-c01-entry] step=%08x from=%04x:%04x code=%02x%02x%02x%02x to=%04x:%04x phys=%05x bytes=%02x%02x%02x%02x AX=%04x BX=%04x CX=%04x DX=%04x DS:ES=%04x:%04x SS:SP=%04x:%04x stack=%04x:%04x\n",
              vm->Steps, previous_cs, previous_ip,
              from < MEM_SIZE ? vm->Memory[from] : 0,
              from + 1u < MEM_SIZE ? vm->Memory[from + 1u] : 0,
              from + 2u < MEM_SIZE ? vm->Memory[from + 2u] : 0,
              from + 3u < MEM_SIZE ? vm->Memory[from + 3u] : 0,
              vm->Segments[CS], (U16)vm->Ip, target,
              target < MEM_SIZE ? vm->Memory[target] : 0,
              target + 1u < MEM_SIZE ? vm->Memory[target + 1u] : 0,
              target + 2u < MEM_SIZE ? vm->Memory[target + 2u] : 0,
              target + 3u < MEM_SIZE ? vm->Memory[target + 3u] : 0,
              vm->Registers[AX], vm->Registers[BX], vm->Registers[CX],
              vm->Registers[DX], vm->Segments[DS], vm->Segments[ES],
              vm->Segments[SS], vm->Registers[SP],
              stack + 3u < MEM_SIZE ? vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8) : 0,
              stack + 3u < MEM_SIZE ? vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8) : 0);
      }
    }
    if (vm->Segments[CS] == 0 && have_previous && previous_cs != 0 &&
        vm->Steps > 0x00100000u) {
      static U32 zero_segment_entries;
      if (zero_segment_entries++ < 24u) {
        U32 from = ((U32)previous_cs << 4) + previous_ip;
        KeLog("[dos-w95-zero-segment-entry] step=%08x from=%04x:%04x code=%02x%02x%02x%02x to=%04x:%04x bytes=%02x%02x%02x%02x SS:SP=%04x:%04x\n",
              vm->Steps, previous_cs, previous_ip,
              from < MEM_SIZE ? vm->Memory[from] : 0,
              from + 1u < MEM_SIZE ? vm->Memory[from + 1u] : 0,
              from + 2u < MEM_SIZE ? vm->Memory[from + 2u] : 0,
              from + 3u < MEM_SIZE ? vm->Memory[from + 3u] : 0,
              vm->Segments[CS], (U16)vm->Ip,
              vm->Memory[(U16)vm->Ip], vm->Memory[(U16)vm->Ip + 1u],
              vm->Memory[(U16)vm->Ip + 2u], vm->Memory[(U16)vm->Ip + 3u],
              vm->Segments[SS], vm->Registers[SP]);
      }
    }
    if (vm->Segments[CS] == 0 && vm->Ip >= 0x0700u && vm->Ip < 0x0780u &&
        (!have_previous || previous_cs != 0 || previous_ip < 0x0700u || previous_ip >= 0x0780u)) {
      static U32 low_region_entries;
      if (low_region_entries++ < 24u) {
        U32 from = ((U32)previous_cs << 4) + previous_ip;
        U32 stack = ((U32)vm->Segments[SS] << 4) + vm->Registers[SP];
        KeLog("[dos-w95-low-region-entry] step=%08x from=%04x:%04x code=%02x%02x%02x%02x to=%04x:%04x bytes=%02x%02x%02x%02x SS:SP=%04x:%04x top=%04x:%04x\n",
              vm->Steps, previous_cs, previous_ip,
              from < MEM_SIZE ? vm->Memory[from] : 0,
              from + 1u < MEM_SIZE ? vm->Memory[from + 1u] : 0,
              from + 2u < MEM_SIZE ? vm->Memory[from + 2u] : 0,
              from + 3u < MEM_SIZE ? vm->Memory[from + 3u] : 0,
              vm->Segments[CS], (U16)vm->Ip,
              vm->Memory[((U32)vm->Ip)], vm->Memory[((U32)vm->Ip) + 1u],
              vm->Memory[((U32)vm->Ip) + 2u], vm->Memory[((U32)vm->Ip) + 3u],
              vm->Segments[SS], vm->Registers[SP],
              stack + 3u < MEM_SIZE ? vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8) : 0,
              stack + 3u < MEM_SIZE ? vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8) : 0);
      }
    }
    if (vm->Segments[CS] == 0 && vm->Ip == 0x0760u &&
        (!have_previous || previous_cs != 0 || previous_ip != 0x0760u)) {
      static U32 callback_entries;
      if (callback_entries++ < 16u) {
        U32 from = ((U32)previous_cs << 4) + previous_ip;
        U32 stack = ((U32)vm->Segments[SS] << 4) + vm->Registers[SP];
        KeLog("[dos-w95-callback-entry] step=%08x from=%04x:%04x code=%02x%02x%02x%02x target=%02x%02x%02x%02x stack=%04x:%04x ret=%04x:%04x caller=%02x%02x%02x%02x ffbc=%02x%02x%02x%02x AX=%04x BX=%04x CX=%04x DX=%04x DS:ES=%04x:%04x\n",
              vm->Steps, previous_cs, previous_ip,
              from < MEM_SIZE ? vm->Memory[from] : 0,
              from + 1u < MEM_SIZE ? vm->Memory[from + 1u] : 0,
              from + 2u < MEM_SIZE ? vm->Memory[from + 2u] : 0,
              from + 3u < MEM_SIZE ? vm->Memory[from + 3u] : 0,
              vm->Memory[0x760u], vm->Memory[0x761u], vm->Memory[0x762u], vm->Memory[0x763u],
              vm->Segments[SS], vm->Registers[SP],
              stack + 3u < MEM_SIZE ? vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8) : 0,
              stack + 3u < MEM_SIZE ? vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8) : 0,
              (((U32)(stack + 3u < MEM_SIZE ? (vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8)) : 0) << 4) +
                 (stack + 1u < MEM_SIZE ? (vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8)) : 0)) < MEM_SIZE ?
                  vm->Memory[((U32)(stack + 3u < MEM_SIZE ? (vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8)) : 0) << 4) +
                             (stack + 1u < MEM_SIZE ? (vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8)) : 0)] : 0,
              (((U32)(stack + 3u < MEM_SIZE ? (vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8)) : 0) << 4) +
                 (stack + 1u < MEM_SIZE ? (vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8)) : 0) + 1u) < MEM_SIZE ?
                  vm->Memory[((U32)(stack + 3u < MEM_SIZE ? (vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8)) : 0) << 4) +
                             (stack + 1u < MEM_SIZE ? (vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8)) : 0) + 1u] : 0,
              (((U32)(stack + 3u < MEM_SIZE ? (vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8)) : 0) << 4) +
                 (stack + 1u < MEM_SIZE ? (vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8)) : 0) + 2u) < MEM_SIZE ?
                  vm->Memory[((U32)(stack + 3u < MEM_SIZE ? (vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8)) : 0) << 4) +
                             (stack + 1u < MEM_SIZE ? (vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8)) : 0) + 2u] : 0,
              (((U32)(stack + 3u < MEM_SIZE ? (vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8)) : 0) << 4) +
                 (stack + 1u < MEM_SIZE ? (vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8)) : 0) + 3u) < MEM_SIZE ?
                  vm->Memory[((U32)(stack + 3u < MEM_SIZE ? (vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8)) : 0) << 4) +
                             (stack + 1u < MEM_SIZE ? (vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8)) : 0) + 3u] : 0,
              vm->Memory[0xffbcu], vm->Memory[0xffbdu], vm->Memory[0xffbeu], vm->Memory[0xffbfu],
              vm->Registers[AX], vm->Registers[BX], vm->Registers[CX],
              vm->Registers[DX], vm->Segments[DS], vm->Segments[ES]);
      }
    }
    if (vm->Segments[CS] == 0 && vm->Ip == 0x075du &&
        (!have_previous || previous_cs != 0 || previous_ip != 0x075du)) {
      static U32 callback_thunk_entries;
      if (callback_thunk_entries++ < 12u) {
        U32 from = ((U32)previous_cs << 4) + previous_ip;
        KeLog("[dos-w95-callback-thunk] step=%08x from=%04x:%04x code=%02x%02x%02x%02x target=%02x%02x%02x%02x SS:SP=%04x:%04x\n",
              vm->Steps, previous_cs, previous_ip,
              from < MEM_SIZE ? vm->Memory[from] : 0,
              from + 1u < MEM_SIZE ? vm->Memory[from + 1u] : 0,
              from + 2u < MEM_SIZE ? vm->Memory[from + 2u] : 0,
              from + 3u < MEM_SIZE ? vm->Memory[from + 3u] : 0,
              vm->Memory[0x75du], vm->Memory[0x75eu],
              vm->Memory[0x75fu], vm->Memory[0x760u],
              vm->Segments[SS], vm->Registers[SP]);
      }
    }
    if (vm->Segments[CS] == 0 && vm->Ip >= 0xff00u &&
        (!have_previous || previous_cs != 0 || previous_ip < 0xff00u)) {
      static U32 low_vector_entries;
      if (low_vector_entries++ < 12u) {
        U32 from = ((U32)previous_cs << 4) + previous_ip;
        KeLog("[dos-w95-low-code-entry] step=%08x from=%04x:%04x code=%02x%02x%02x%02x to=%04x:%08x AX=%04x BX=%04x CX=%04x DX=%04x DS:ES=%04x:%04x SS:SP=%04x:%04x\n",
              vm->Steps, previous_cs, previous_ip,
              from < MEM_SIZE ? vm->Memory[from] : 0,
              from + 1u < MEM_SIZE ? vm->Memory[from + 1u] : 0,
              from + 2u < MEM_SIZE ? vm->Memory[from + 2u] : 0,
              from + 3u < MEM_SIZE ? vm->Memory[from + 3u] : 0,
              vm->Segments[CS], vm->Ip, vm->Registers[AX], vm->Registers[BX],
              vm->Registers[CX], vm->Registers[DX], vm->Segments[DS],
              vm->Segments[ES], vm->Segments[SS], vm->Registers[SP]);
      }
    }
    if (vm->Segments[CS] == 0xd352u &&
        (!have_previous || previous_cs != 0xd352u)) {
      static U32 d352_entries;
      U32 at = ((U32)vm->Segments[CS] << 4) + vm->Ip;
      U32 from = ((U32)previous_cs << 4) + previous_ip;
      U16 sp = vm->Registers[SP];
      U32 stack = ((U32)vm->Segments[SS] << 4) + sp;
      if (d352_entries++ < 24u)
      KeLog("[dos-w95-d352-entry] step=%08x from=%04x:%04x code=%02x%02x%02x%02x to=%04x:%08x bytes=%02x%02x%02x%02x AX=%04x BX=%04x CX=%04x DX=%04x DS=%04x ES=%04x SS:SP=%04x:%04x stack=%04x:%04x\n",
            vm->Steps, previous_cs, previous_ip,
            from < MEM_SIZE ? vm->Memory[from] : 0,
            from + 1u < MEM_SIZE ? vm->Memory[from + 1u] : 0,
            from + 2u < MEM_SIZE ? vm->Memory[from + 2u] : 0,
            from + 3u < MEM_SIZE ? vm->Memory[from + 3u] : 0,
            vm->Segments[CS], vm->Ip,
            at < MEM_SIZE ? vm->Memory[at] : 0,
            at + 1u < MEM_SIZE ? vm->Memory[at + 1u] : 0,
            at + 2u < MEM_SIZE ? vm->Memory[at + 2u] : 0,
            at + 3u < MEM_SIZE ? vm->Memory[at + 3u] : 0,
            vm->Registers[AX], vm->Registers[BX], vm->Registers[CX],
            vm->Registers[DX], vm->Segments[DS], vm->Segments[ES],
            vm->Segments[SS], sp,
            stack + 3u < MEM_SIZE ? vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8) : 0,
            stack + 3u < MEM_SIZE ? vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8) : 0);
    }
    if (vm->Segments[CS] == 0x68beu &&
        (!have_previous || previous_cs != 0x68beu))
      KeLog("[dos-w95-cs-entry] from=%04x:%04x to=%04x:%08x op=%02x\n",
            previous_cs, previous_ip, vm->Segments[CS], vm->Ip,
            vm->Memory[((U32)vm->Segments[CS] << 4) + vm->Ip]);
    if (vm->Segments[CS] == 0x68beu && vm->Ip == 0x2d4du) {
      static U32 vmm32_entry_probes;
      if (vmm32_entry_probes++ < 8u)
        KeLog("[dos-w95-vmm32-entry-probe] step=%08x target=%08x bytes=%02x%02x%02x%02x buffer=%08x bytes=%02x%02x%02x%02x base=%08x bytes=%02x%02x%02x%02x\n",
              vm->Steps, 0x68be0u + vm->Ip,
              vm->Memory[0x68be0u + vm->Ip], vm->Memory[0x68be0u + vm->Ip + 1u],
              vm->Memory[0x68be0u + vm->Ip + 2u], vm->Memory[0x68be0u + vm->Ip + 3u],
              0x5a00u + vm->Ip,
              vm->Memory[0x5a00u + vm->Ip], vm->Memory[0x5a00u + vm->Ip + 1u],
              vm->Memory[0x5a00u + vm->Ip + 2u], vm->Memory[0x5a00u + vm->Ip + 3u],
              0x5a00u, vm->Memory[0x5a00u], vm->Memory[0x5a01u],
              vm->Memory[0x5a02u], vm->Memory[0x5a03u]);
    }
    previous_cs = vm->Segments[CS];
    previous_ip = (U16)vm->Ip;
    have_previous = TRUE;
  }
  /* DOSMGR's INT 2Fh/1684h API entry is a far-call ABI whose function
   * number is passed in AX.  It is distinct from the INT 20h VxD service
   * ABI, whose service number is embedded inline after the instruction. */
  if (vm && vm->BootDisk && !vm->ProtectedMode &&
      vm->Segments[CS] == 0xf000u && vm->Ip == 0x0110u) {
    static U32 dosmgr_entry_calls;
    U16 function = vm->Registers[AX];
    U16 sp = vm->Registers[SP];
    U32 stack = ((U32)vm->Segments[SS] << 4) + sp;
    U16 return_ip = vm->Memory[stack] | ((U16)vm->Memory[stack + 1u] << 8);
    U16 return_cs = vm->Memory[stack + 2u] | ((U16)vm->Memory[stack + 3u] << 8);
    if (dosmgr_entry_calls++ < 32u)
      KeLog("[dos-w95-dosmgr-api] #%u fn=%04x BX=%04x CX=%04x DX=%04x BL=%02x SS:SP=%04x:%04x ret=%04x:%04x\n",
            dosmgr_entry_calls, function, vm->Registers[BX],
            vm->Registers[CX], vm->Registers[DX],
            (U8)vm->Registers[BX], vm->Segments[SS], sp,
            return_cs, return_ip);
    switch (function) {
    case 0x0000u: /* Get DOSMGR version. */
      vm->Registers[AX] = 0x0400u; /* Windows 95 DOSMGR, version 4.00. */
      vm->Flags &= (U16)~1u;
      break;
    case 0x0001u: /* Set critical focus. */
    case 0x0003u: /* Enter critical section. */
    case 0x0005u: /* Possible media change notification. */
      vm->Flags &= (U16)~1u;
      break;
    case 0x0002u: /* Crash current VM: not used for a successful boot. */
      vm->Flags |= 1u;
      break;
    case 0x0004u: /* Get VM ID byte; INT 2A patches are not installed. */
    default:
      vm->Flags |= 1u;
      break;
    }
    vm->Registers[SP] = (U16)(sp + 4u);
    vm->Segments[CS] = return_cs;
    vm->Ip = return_ip;
    vm->Registers32[SP] = (vm->Registers32[SP] & 0xffff0000u) | vm->Registers[SP];
    return;
  }
  /* Temporary Win95 boot-loop trace: keep the instructions immediately
   * before the VMM's HLT spin so its interrupt state can be diagnosed. */
  if (vm && vm->BootDisk && !vm->ProtectedMode &&
      vm->Segments[CS] == 0x035au && vm->Ip >= 0x0d20u && vm->Ip <= 0x0d80u) {
    typedef struct { U16 Ip, Flags, Ax, Bx, Cx, Dx, Si, Di, Sp; U8 Op; } W95_TRACE;
    static W95_TRACE trace[64];
    static U32 trace_index;
    static BOOLEAN dumped;
    U32 slot = trace_index++ & 63u;
    U32 at = ((U32)vm->Segments[CS] << 4) + vm->Ip;
    trace[slot] = (W95_TRACE){vm->Ip, vm->Flags, vm->Registers[AX],
      vm->Registers[BX], vm->Registers[CX], vm->Registers[DX],
      vm->Registers[SI], vm->Registers[DI], vm->Registers[SP], vm->Memory[at]};
    if (vm->Ip == 0x0d78u && !dumped) {
      dumped = TRUE;
      KeLog("[dos-w95-hlt-trace] IF=%u PIC=%02x PIT=%u phase=%u\n",
            !!(vm->Flags & 0x0200u), vm->PicMasterMask, vm->PitReload,
            vm->DosTimerPhase);
      U32 first = trace_index > 64u ? trace_index - 64u : 0u;
      for (U32 i = first; i < trace_index; i++) {
        W95_TRACE *t = &trace[i & 63u];
        KeLog("[dos-w95-hlt-trace] step=%08x ip=%04x op=%02x flags=%04x ax=%04x bx=%04x cx=%04x dx=%04x si=%04x di=%04x sp=%04x\n",
              i + 1u, t->Ip, t->Op, t->Flags, t->Ax, t->Bx, t->Cx,
              t->Dx, t->Si, t->Di, t->Sp);
      }
    }
  }
  if (vm && vm->BootDisk && !vm->ProtectedMode &&
      vm->Segments[CS] == 0x035au && vm->Ip >= 0x0d10u && vm->Ip <= 0x0d36u) {
    static U32 w95_loop_trace;
    if (w95_loop_trace++ < 160u) {
      U32 at = 0x035a0u + vm->Ip;
      KeLog("[dos-w95-loop] n=%u ip=%04x bytes=%02x %02x %02x %02x %02x %02x ax=%04x bx=%04x cx=%04x dx=%04x si=%04x di=%04x bp=%04x es=%04x flags=%04x if=%u pic=%02x\n",
            w95_loop_trace, vm->Ip, vm->Memory[at], vm->Memory[at + 1u],
            vm->Memory[at + 2u], vm->Memory[at + 3u], vm->Memory[at + 4u],
            vm->Memory[at + 5u], vm->Registers[AX], vm->Registers[BX],
            vm->Registers[CX], vm->Registers[DX], vm->Registers[SI],
            vm->Registers[DI], vm->Registers[BP], vm->Segments[ES],
            vm->Flags, !!(vm->Flags & 0x0200u), vm->PicMasterMask);
    }
  }
  if (vm && vm->BootDisk && !vm->ProtectedMode &&
      vm->Segments[CS] == 0x68beu && vm->Ip >= 0x03d0u && vm->Ip <= 0x03e8u) {
    static U32 w95_vmm_trace;
    if (w95_vmm_trace++ < 64u) {
      U32 at = 0x68be0u + vm->Ip;
      KeLog("[dos-w95-vmm-loop] n=%u ip=%04x bytes=%02x %02x %02x %02x ax=%04x bx=%04x cx=%04x dx=%04x si=%04x di=%04x bp=%04x ds=%04x es=%04x ss:sp=%04x:%04x flags=%04x\n",
            w95_vmm_trace, vm->Ip, vm->Memory[at], vm->Memory[at + 1u],
            vm->Memory[at + 2u], vm->Memory[at + 3u], vm->Registers[AX],
            vm->Registers[BX], vm->Registers[CX], vm->Registers[DX],
            vm->Registers[SI], vm->Registers[DI], vm->Registers[BP],
            vm->Segments[DS], vm->Segments[ES], vm->Segments[SS],
            vm->Registers[SP], vm->Flags);
    }
  }
  if (!vm || !vm->Running) return;
  if (vm->MouseCallbackActive && DosMouseCallbackReturn(vm)) return;
  if (vm->Halted) {
    /* A halted CPU resumes at its saved EIP after an interrupt, rather
     * than executing the next instruction on every host scheduler yield. */
    if (dos_dispatch_hardware(vm)) vm->Halted = FALSE;
    else KeYield();
    return;
  }
  if (dos_hardware_poll_due(vm) && dos_dispatch_hardware(vm)) return;
  if ((vm->Steps & 0x3fffu) == 0) {
    DosXPoll(vm);
    UINT32 tick = (UINT32)KeGetTickCount();
    if (vm->VideoActive && (tick - vm->LastVideoTick) >= 2u) {
      vm->LastVideoTick = tick;
      DosVideoPresent(vm);
    }
  }
  if (vm->ProtectedMode) {
    /* DOSBox-X's PageFaultCore stops recursive execution as soon as the
     * faulting CS:EIP is reached again and its saved paging entry is present.
     * Restore the caller's MPL before retrying that instruction so it sees
     * the same privilege level as the original access. */
    dos_page_fault_resume_mpl(vm);
    U16 saved_regs[8], saved_segments[6];
    U32 saved_regs32[8]; DOS_DESCRIPTOR saved_cache[6];
    __builtin_memcpy(saved_regs, vm->Registers, sizeof(saved_regs));
    __builtin_memcpy(saved_regs32, vm->Registers32, sizeof(saved_regs32));
    __builtin_memcpy(saved_segments, vm->Segments, sizeof(saved_segments));
    __builtin_memcpy(saved_cache, vm->SegmentCache, sizeof(saved_cache));
    U32 saved_ip = vm->Eip, saved_flags = vm->Eflags;
    U32 previous_ip = vm->CurrentInstructionIp;
    U32 previous_cs_base = vm->SegmentCache[CS].Base;
    U16 previous_cs = vm->Segments[CS];
    U8 saved_cpl = vm->Cpl;
    step_protected(vm);
    if (vm->PendingException) {
      int repeated_string = vm->CurrentRepeatPrefix != 0u &&
          vm->CurrentOpcode >= 0xa4u && vm->CurrentOpcode <= 0xafu &&
          vm->CurrentOpcode != 0xa8u && vm->CurrentOpcode != 0xa9u;
      U8 vector = vm->PendingException - 1u;
      U16 error = vm->PendingExceptionError;
      if (vm->BootDisk && vector == 14u && vm->PageFaultDepth) {
        static U32 recursive_fault_logs;
        if (recursive_fault_logs++ < 32u) {
          U32 linear = vm->Cr2;
          U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((linear >> 22) * 4u);
          U32 pde = pde_at <= MEM_SIZE - 4u
              ? dos_guest_load(vm->Memory + pde_at, 4u) : 0u;
          U32 pte_at = (pde & 1u)
              ? (pde & 0xfffff000u) + (((linear >> 12) & 0x3ffu) * 4u)
              : 0xffffffffu;
          U32 pte = pte_at <= MEM_SIZE - 4u
              ? dos_guest_load(vm->Memory + pte_at, 4u) : 0u;
          KeLog("[dos-w95-recursive-pf] depth=%u mpl=%u current=%04x:%08x linear=%08x error=%04x pte=%08x\n",
                vm->PageFaultDepth, vm->Mpl, saved_segments[CS], saved_ip,
                linear, error, pte);
        }
      }
      if (vm->BootDisk && vector == 14u &&
          (saved_ip == 0xc0373d62u || vm->Cr2 == 0xc0373d62u)) {
        U8 bytes[16] = {0};
        U32 saved_cr2 = vm->Cr2;
        U8 saved_exception = vm->PendingException;
        U16 saved_error = vm->PendingExceptionError;
        U32 physical = 0;
        if (dos_debug_translate(vm, previous_cs_base + previous_ip,
                                     sizeof(bytes), &physical) &&
            physical <= MEM_SIZE - sizeof(bytes))
          memcpy(bytes, vm->Memory + physical, sizeof(bytes));
        vm->Cr2 = saved_cr2;
        vm->PendingException = saved_exception;
        vm->PendingExceptionError = saved_error;
        KeLog("[dos-w95-pf-origin] depth=%u mpl=%u error=%04x previous=%04x:%08x linear=%08x fault=%04x:%08x eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x esp=%08x bytes=",
              vm->PageFaultDepth, vm->Mpl, error,
              previous_cs, previous_ip, previous_cs_base + previous_ip,
              vm->Segments[CS], saved_ip, vm->Registers32[AX],
              vm->Registers32[BX], vm->Registers32[CX], vm->Registers32[DX],
              vm->Registers32[SI], vm->Registers32[DI], vm->Registers32[BP],
              vm->Registers32[SP]);
        for (U32 i = 0; i < sizeof(bytes); ++i)
          KeLog("%02x%s", bytes[i], i + 1u == sizeof(bytes) ? "\n" : " ");
      }
      U16 progress_regs[8];
      U32 progress_regs32[8], progress_flags = vm->Eflags;
      if (repeated_string) {
        __builtin_memcpy(progress_regs, vm->Registers, sizeof(progress_regs));
        __builtin_memcpy(progress_regs32, vm->Registers32,
                         sizeof(progress_regs32));
      }
      vm->PendingException = 0;
      /* Match DOSBox's GuestPageFaultException path: a guest page fault
       * exits the current instruction, invalidates the emulator TLB, and
       * only then enters the guest handler. Windows may have changed a PTE
       * while servicing the previous fault, so retaining any cached
       * translation here can make the retried instruction fault forever or
       * access the old frame. */
      if (vector == 14u) {
        w95_ring_armed = 1;
        memset(vm->PageCache, 0, sizeof(vm->PageCache));
      }
      __builtin_memcpy(vm->Registers, saved_regs, sizeof(saved_regs));
      __builtin_memcpy(vm->Registers32, saved_regs32, sizeof(saved_regs32));
      __builtin_memcpy(vm->Segments, saved_segments, sizeof(saved_segments));
      __builtin_memcpy(vm->SegmentCache, saved_cache, sizeof(saved_cache));
      vm->Eip = saved_ip; vm->Eflags = saved_flags; vm->Flags = (U16)saved_flags; vm->Cpl = saved_cpl;
      /* Restore the completed REP iterations after the instruction context.
       * For CMPS/SCAS, flags describe the last completed comparison; other
       * string instructions leave them unchanged. */
      if (repeated_string) {
        vm->Registers[CX] = progress_regs[CX];
        vm->Registers[SI] = progress_regs[SI];
        vm->Registers[DI] = progress_regs[DI];
        vm->Registers32[CX] = progress_regs32[CX];
        vm->Registers32[SI] = progress_regs32[SI];
        vm->Registers32[DI] = progress_regs32[DI];
        if (vm->CurrentOpcode == 0xa6u || vm->CurrentOpcode == 0xa7u ||
            vm->CurrentOpcode == 0xaeu || vm->CurrentOpcode == 0xafu) {
          vm->Eflags = progress_flags;
          vm->Flags = (U16)progress_flags;
        }
      }
      static U32 v86_fault_logs;
      int log_fault = !(saved_flags & 0x00020000u) || v86_fault_logs < 2048u;
      if (log_fault) {
        if (saved_flags & 0x00020000u) v86_fault_logs++;
        KeLog("[dos] guest exception %u error=%04x cr2=%08x cr3=%08x at %04x:%08x cpl=%u flags=%08x\n",
              vector, error, vm->Cr2, vm->Cr3, seg[CS], saved_ip,
              saved_cpl, saved_flags);
      }
      if (vector == 14u) {
        /* Keep one instruction trace for the Win95 VMM code-page fault that
         * previously reached the protection-error path. Earlier boot faults
         * otherwise consume the bounded diagnostic window. */
        dos_trace_page_fault =
            (vm->BootDisk && vector == 14u &&
             saved_ip == 0xc0373d62u && vm->Cr2 == 0xc0373d62u) ||
            dos_page_fault_trace_count++ < 16u;
        dos_page_fault_trace_steps = 0;
      }
      if (vm->BootDisk && log_fault && vector == 6u && (saved_flags & 0x00020000u)) {
        U32 linear = ((U32)saved_segments[CS] << 4) + (saved_ip & 0xffffu);
        U32 physical = 0;
        int mapped = dos_debug_translate(vm, linear, 16u, &physical);
        KeLog("[dos-w95-v86-ud] cs:ip=%04x:%04x ss:sp=%04x:%04x ax=%04x dx=%04x ds:dx=%04x:%04x linear=%08x bytes=",
              saved_segments[CS], (U16)saved_ip, saved_segments[SS], saved_regs[SP],
              saved_regs[AX], saved_regs[DX], saved_segments[DS], saved_regs[DX], linear);
        for (unsigned i = 0; i < 16u; i++)
          KeLog("%02x%s", mapped && physical + i < MEM_SIZE ? vm->Memory[physical + i] : 0,
                i == 15u ? "\n" : " ");
      }
      if (vm->BootDisk && log_fault && vector == 13u && (saved_flags & 0x00020000u)) {
        U32 linear = ((U32)saved_segments[CS] << 4) + (saved_ip & 0xffffu);
        KeLog("[dos-v86-gp-context] cs:ip=%04x:%04x ss:sp=%04x:%04x ax=%04x bx=%04x cx=%04x dx=%04x si=%04x di=%04x bp=%04x bytes=",
              saved_segments[CS], (U16)saved_ip, saved_segments[SS], saved_regs[SP],
              saved_regs[AX], saved_regs[BX], saved_regs[CX], saved_regs[DX],
              saved_regs[SI], saved_regs[DI], saved_regs[BP]);
        for (unsigned i = 0; i < 16u; i++)
          KeLog("%02x%s", linear + i < MEM_SIZE ? vm->Memory[linear + i] : 0,
                i == 15u ? "\n" : " ");
        if (saved_segments[CS] == 0x0299u && (U16)saved_ip == 0x302fu) {
          U32 path = ((U32)saved_segments[DS] << 4) + saved_regs[DX];
          KeLog("[dos-v86-int21-delete] ds:dx=%04x:%04x ax=%04x flags=%08x data3375=%02x data474b=%02x path=",
                saved_segments[DS], saved_regs[DX], saved_regs[AX], saved_flags,
                vm->Memory[((U32)saved_segments[DS] << 4) + 0x3375u],
                vm->Memory[((U32)saved_segments[DS] << 4) + 0x474bu]);
          for (unsigned i = 0; i < 64u && path + i < MEM_SIZE; i++) {
            U8 ch = vm->Memory[path + i];
            if (!ch) break;
            KeLog("%c", ch >= 32u && ch < 127u ? ch : '.');
          }
          KeLog("\n");
        }
      }
      U32 gate_physical = 0;
      if (!dos_system_translate(vm, vm->Idtr.Base + (U32)vector * 8u,
                                    8, &gate_physical) ||
          gate_physical > MEM_SIZE - 8u) {
        fail("DOSVM: exception IDT translation failed\r\n");
        return;
      }
      U8 access = vm->Memory[gate_physical + 5u];
      unsigned frame_width = access & 8u ? 32u : 16u;
      int has_error = vector == 8 || (vector >= 10 && vector <= 14) || vector == 17;
      U32 exception_stack_before = pm_stack_pointer(vm);
      /* Fault return frames suppress an instruction breakpoint on retry. */
      if (vector == 0u || vector == 5u || vector == 6u || vector == 7u ||
          vector == 10u || vector == 11u || vector == 12u || vector == 13u ||
          vector == 14u || vector == 16u || vector == 17u || vector == 19u)
        vm->Eflags |= 0x10000u;
      if (vector == 14u && vm->PageFaultDepth <
                               sizeof(vm->PageFaultStack) /
                                   sizeof(vm->PageFaultStack[0])) {
        U32 pf_slot = vm->PageFaultDepth++;
        if (vm->BootDisk && pf_slot < 4u) {
          KeLog("[dos-w95-pf-push] slot=%u previous-mpl=%u current-mpl=%u cs=%04x eip=%08x linear=%08x\n",
                pf_slot, vm->Mpl, vm->Mpl,
                saved_segments[CS], saved_ip, vm->Cr2);
        }
        vm->PageFaultStack[pf_slot].PreviousMpl = vm->Mpl;
        vm->PageFaultStack[pf_slot].Cs = saved_segments[CS];
        vm->PageFaultStack[pf_slot].Eip = saved_ip;
        vm->PageFaultStack[pf_slot].Linear = vm->Cr2;
        U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((vm->Cr2 >> 22) * 4u);
        U32 pde = pde_at <= MEM_SIZE - 4u
            ? dos_guest_load(vm->Memory + pde_at, 4u) : 0u;
        U32 page_entry = pde_at;
        if ((pde & 1u) && !((vm->Cr4 & 0x10u) && (pde & 0x80u)))
          page_entry = (pde & 0xfffff000u) +
                       (((vm->Cr2 >> 12) & 0x3ffu) * 4u);
        vm->PageFaultStack[pf_slot].PageEntryAddress = page_entry;
        vm->Mpl = 3u;
      }
      if (!protected_interrupt(vector, 0, frame_width) ||
          (has_error && !pm_push(vm, error, frame_width))) {
        vm->PendingException = 0; fail("DOSVM: exception delivery failed\r\n");
      } else if (vm->BootDisk && vector == 14u) {
        U32 frame_sp = pm_stack_pointer(vm);
        U32 frame_physical = 0;
        U32 frame_size = exception_stack_before - frame_sp;
        /* protected_linear returns the translated physical address when
         * paging is active; do not walk that result a second time. */
        if (protected_linear(vm, SS, frame_sp, frame_size, 0, 0,
                             &frame_physical) &&
            frame_physical <= MEM_SIZE - frame_size) {
          KeLog("[dos-page-fault-frame] handler=%04x:%08x ss:sp=%04x:%08x width=%u bytes=%08x",
                vm->Segments[CS], vm->Eip, vm->Segments[SS], frame_sp,
                frame_width, frame_size);
          for (U32 i = 0; i < frame_size && i < 32u; i++)
            KeLog(" %02x", vm->Memory[frame_physical + i]);
          KeLog("\n");
        }
      }
    }
    if (!vm->ProtectedMode) {
      vm->Ip = (U16)vm->Eip;
      vm->Flags = (U16)vm->Eflags;
    }
    return;
  }
  int override = -1, rep = 0, operand32 = 0, address32 = 0;
  for (unsigned i = 0; i < 8; i++)
    r32[i] = (r32[i] & 0xffff0000u) | r[i];
  /* A saved BIOS/DOS vector can also be chained with PUSHF/CALL FAR.
   * Execute the built-in service, then consume its real-mode IRET frame. */
  if (seg[CS] == DOS_BUILTIN_SEGMENT && ip >= DOS_BUILTIN_OFFSET(0) &&
      ip <= DOS_BUILTIN_OFFSET(255) && !(ip & 3u)) {
    U8 vector = (U8)((ip - DOS_BUILTIN_OFFSET(0)) / 4u);
    U16 off = rw(0, (U16)(vector * 4u));
    U16 cs = rw(0, (U16)(vector * 4u + 2u));
    ww(0, (U16)(vector * 4u), 0);
    ww(0, (U16)(vector * 4u + 2u), 0);
    U16 bridge_cs = seg[CS], bridge_ip = ip;
    dos_int(vector);
    ww(0, (U16)(vector * 4u), off);
    ww(0, (U16)(vector * 4u + 2u), cs);
    if (running && seg[CS] == bridge_cs && ip == bridge_ip) {
      U16 return_ip = pop(), return_cs = pop(), return_flags = pop();
      ip = return_ip; seg[CS] = return_cs;
      U16 result_mask = vector == 0x13u ? 0x0ed5u : 0x0cd5u;
      flags = (flags & result_mask) | (return_flags & ~result_mask) | 2u;
      vm->Eflags = (vm->Eflags & 0xffff0000u) | flags;
    }
    return;
  }
  if (seg[CS] == 0xf000u && ip == 0x0100u) {
    dpmi_initial_switch();
    return;
  }
  if (seg[CS] == 0xf000u && ip == 0x010au) {
    dpmi_raw_to_protected();
    return;
  }
  U16 instruction_cs = seg[CS], instruction_ip = ip;
  if (vm->BootDisk && instruction_cs == 0x13feu &&
      (instruction_ip == 0x01b4u || instruction_ip == 0x01b7u ||
       (instruction_ip >= 0x0344u && instruction_ip <= 0x0372u))) {
    static U32 w95_exec_helper_logs;
    if (w95_exec_helper_logs++ < 64u)
      KeLog("[dos-w95-loader-helper] step=%08x pm=%u eip=%08x at=%04x:%04x AX=%04x BX=%04x CX=%04x DX=%04x SI=%04x DI=%04x DS:ES=%04x:%04x SS:SP=%04x:%04x flags=%04x bytes=%02x %02x %02x %02x\n",
            vm->Steps, vm->ProtectedMode, vm->Eip, instruction_cs, instruction_ip, r[AX], r[BX], r[CX],
            r[DX], r[SI], r[DI], seg[DS], seg[ES], seg[SS], r[SP], flags,
            rb(instruction_cs, instruction_ip),
            rb(instruction_cs, (U16)(instruction_ip + 1u)),
            rb(instruction_cs, (U16)(instruction_ip + 2u)),
            rb(instruction_cs, (U16)(instruction_ip + 3u)));
  }
  if (vm->BootDisk && instruction_cs == 0x13feu &&
      instruction_ip == 0x033cu) {
    static BOOLEAN w95_checksum_entry_logged;
    if (!w95_checksum_entry_logged) {
      w95_checksum_entry_logged = TRUE;
      U32 base = (U32)instruction_cs << 4;
      KeLog("[dos-w95-check-entry] AX=%04x BX=%04x CX=%04x DX=%04x SI=%04x DI=%04x DS:ES=%04x:%04x SS:SP=%04x:%04x flags=%04x bytes=",
            r[AX], r[BX], r[CX], r[DX], r[SI], r[DI], seg[DS], seg[ES],
            seg[SS], r[SP], flags);
      for (U32 i = 0; i < 96u; ++i)
        KeLog("%02x%s", vm->Memory[base + 0x033cu + i],
              i == 95u ? "\n" : " ");
    }
  }
  vm->CurrentInstructionIp = instruction_ip;
  U8 op = fetch8();
  for (unsigned i = 0; i < 8; i++) {
    if (op == 0x26)
      override = ES;
    else if (op == 0x2e)
      override = CS;
    else if (op == 0x36)
      override = SS;
    else if (op == 0x3e)
      override = DS;
    else if (op == 0x64)
      override = FS;
    else if (op == 0x65)
      override = GS;
    else if (op == 0xf2 || op == 0xf3)
      rep = op;
    else if (op == 0xf0)
      ; /* LOCK is redundant in this single-CPU DOS VM. */
    else if (op == 0x66)
      operand32 = 1;
    else if (op == 0x67)
      address32 = 1;
    else
      break;
    op = fetch8();
  }
  if (op >= 0xd8 && op <= 0xdf) {
    (void)x87_real(vm, op, override, address32, operand32, instruction_cs, instruction_ip);
    return;
  }
  if (op >= 0x70 && op <= 0x7f) {
    signed char d = (signed char)fetch8();
    if (condition(op & 15))
      ip += d;
    return;
  }
  if (op >= 0xb8 && op <= 0xbf) {
    if (operand32) {
      r32[op & 7] = fetch32();
      r[op & 7] = (U16)r32[op & 7];
    } else
      r[op & 7] = fetch16();
    return;
  }
  if (op >= 0xb0 && op <= 0xb7) {
    set8(op & 7, fetch8());
    return;
  }
  if (op >= 0x50 && op <= 0x57) {
    if (operand32)
      push32(r32[op & 7]);
    else
      push(r[op & 7]);
    return;
  }
  if (op >= 0x58 && op <= 0x5f) {
    if (operand32) {
      r32[op & 7] = pop32();
      r[op & 7] = (U16)r32[op & 7];
    } else
      r[op & 7] = pop();
    return;
  }
  if (op >= 0x40 && op <= 0x4f) {
    unsigned i = op & 7;
    U16 cf = flags & CF;
    if (operand32) {
      U32 value = r32[i], result = op < 0x48 ? value + 1u : value - 1u;
      U32 f = flags & ~(ZF | SF | OF | AF | 4u);
      if (!result) f |= ZF;
      if (result & 0x80000000u) f |= SF;
      if (op < 0x48 ? value == 0x7fffffffu : value == 0x80000000u) f |= OF;
      if ((value ^ result) & 0x10u) f |= AF;
      flags = f | cf;
      r32[i] = result;
      r[i] = (U16)result;
    } else
      r[i] = alu(op < 0x48 ? 0 : 5, r[i], 1, 16);
    flags = (flags & ~CF) | cf;
    return;
  }
  if (op >= 0x91 && op <= 0x97) {
    if (operand32) {
      U32 t = r32[AX];
      r32[AX] = r32[op & 7];
      r32[op & 7] = t;
      r[AX] = (U16)r32[AX];
      r[op & 7] = (U16)r32[op & 7];
    } else {
      U16 t = r[AX];
      r[AX] = r[op & 7];
      r[op & 7] = t;
    }
    return;
  }
  if (op <= 0x3d && (op & 7) >= 4 && (op & 7) <= 5) {
    unsigned operation = op >> 3, wide = op & 1;
    if (wide && operand32) {
      U32 immediate = fetch32();
      U32 result = alu32(operation, r32[AX], immediate);
      if (operation != 7) {
        r32[AX] = result;
        r[AX] = (U16)result;
      }
      return;
    }
    U16 immediate = wide ? fetch16() : fetch8();
    U16 result =
        alu(operation, wide ? r[AX] : get8(0), immediate, wide ? 16 : 8);
    if (operation != 7) {
      if (wide)
        r[AX] = result;
      else
        set8(0, (U8)result);
    }
    return;
  }
  if (op <= 0x3b && (op & 7) <= 3) {
    unsigned operation = op >> 3, wide = op & 1, direction = op & 2;
    MOD m = decode(override, address32);
    if (wide && operand32) {
      U32 rm_value = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
      U32 reg_value = r32[m.reg];
      U32 a = direction ? reg_value : rm_value;
      U32 b = direction ? rm_value : reg_value;
      U32 result = alu32(operation, a, b);
      if (operation != 7) {
        if (direction) { r32[m.reg] = result; r[m.reg] = (U16)result; }
        else if (m.mod == 3) { r32[m.rm] = result; r[m.rm] = (U16)result; }
        else write32(m.segment, m.off, result);
      }
      return;
    }
    U16 a = direction ? (wide ? r[m.reg] : get8(m.reg)) : read_rm(m, wide);
    U16 b = direction ? read_rm(m, wide) : (wide ? r[m.reg] : get8(m.reg));
    U16 result = alu(operation, a, b, wide ? 16 : 8);
    if (operation != 7) {
      if (direction) {
        if (wide)
          r[m.reg] = result;
        else
          set8(m.reg, (U8)result);
      } else
        write_rm(m, wide, result);
    }
    return;
  }
  if (op >= 0x88 && op <= 0x8b) {
    MOD m = decode(override, address32);
    unsigned wide = op & 1;
    if (wide && operand32) {
      if (op & 2) {
        U32 value = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
        r32[m.reg] = value;
        r[m.reg] = (U16)value;
      } else if (m.mod == 3) {
        r32[m.rm] = r32[m.reg];
        r[m.rm] = (U16)r32[m.rm];
      } else
        write32(m.segment, m.off, r32[m.reg]);
      return;
    }
    if (op & 2) {
      U16 v = read_rm(m, wide);
      if (wide)
        r[m.reg] = v;
      else
        set8(m.reg, (U8)v);
    } else
      write_rm(m, wide, wide ? r[m.reg] : get8(m.reg));
    return;
  }
  if (op >= 0x80 && op <= 0x83) {
    MOD m = decode(override, address32);
    int wide = op == 0x81 || op == 0x83;
    if (operand32 && wide) {
      U32 value = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
      U32 immediate = op == 0x83 ? (U32)(INT32)(signed char)fetch8() : fetch32();
      U32 result = alu32(m.reg, value, immediate);
      if (m.reg != 7) {
        if (m.mod == 3) { r32[m.rm] = result; r[m.rm] = (U16)result; }
        else write32(m.segment, m.off, result);
      }
      return;
    }
    U16 imm = op == 0x81   ? fetch16()
              : op == 0x83 ? (U16)(signed char)fetch8()
                           : fetch8();
    U16 v = alu(m.reg, read_rm(m, wide), imm, wide ? 16 : 8);
    if (m.reg != 7)
      write_rm(m, wide, v);
    return;
  }
  if ((op >= 0xa4 && op <= 0xa7) || (op >= 0xaa && op <= 0xaf)) {
    unsigned width = (op & 1u) ? (operand32 ? 32u : 16u) : 8u;
    unsigned bytes = width / 8u;
    U32 count = rep ? (address32 ? r32[CX] : r[CX]) : 1u;
    U32 si = address32 ? r32[SI] : r[SI];
    U32 di = address32 ? r32[DI] : r[DI];
    if (vm->BootDisk && rep && (op == 0xa4 || op == 0xa5)) {
      U32 source_linear = addr(seg[override >= 0 ? override : DS], si);
      U32 destination_linear = addr(seg[ES], di);
      U32 copy_bytes = count * bytes;
      if (destination_linear < 0x72be0u &&
          copy_bytes > 0x68be0u - (destination_linear < 0x68be0u ? destination_linear : 0x68be0u)) {
        static U32 vmm32_rm_target_copy_logs;
        if (vmm32_rm_target_copy_logs++ < 32u)
          KeLog("[dos-w95-vmm32-rm-target-copy] step=%08x from=%08x to=%08x count=%08x width=%u first=%02x%02x%02x%02x\n",
                vm->Steps, source_linear, destination_linear, count, bytes,
                rb(seg[override >= 0 ? override : DS], si),
                rb(seg[override >= 0 ? override : DS], si + 1u),
                rb(seg[override >= 0 ? override : DS], si + 2u),
                rb(seg[override >= 0 ? override : DS], si + 3u));
      }
      if (source_linear >= 0x0a000u && source_linear < 0x0e000u) {
        static U32 vmm32_rm_buffer_copy_logs;
        if (vmm32_rm_buffer_copy_logs++ < 64u)
          KeLog("[dos-w95-vmm32-rm-buffer-copy] step=%08x from=%08x to=%08x count=%08x width=%u first=%02x%02x%02x%02x\n",
                vm->Steps, source_linear, destination_linear, count, bytes,
                rb(seg[override >= 0 ? override : DS], si),
                rb(seg[override >= 0 ? override : DS], si + (bytes > 1u)),
                rb(seg[override >= 0 ? override : DS], si + (bytes > 2u ? 2u : 0u)),
                rb(seg[override >= 0 ? override : DS], si + (bytes > 3u ? 3u : 0u)));
      }
    }
    while (count--) {
      U16 source = seg[override >= 0 ? override : DS], dest = seg[ES];
      /* MOVS/LODS/CMPS read the source; only CMPS/SCAS read the
       * destination. Besides wasted work, speculative VGA reads alter its
       * latches even for write-only STOS. */
      U32 a = 0, b = 0;
      if (op <= 0xa7 || (op >= 0xac && op <= 0xad))
        a = width == 32u ? read32(source, si) :
            width == 16u ? rw(source, si) : rb(source, si);
      if (op == 0xa6 || op == 0xa7 || op >= 0xae)
        b = width == 32u ? read32(dest, di) :
            width == 16u ? rw(dest, di) : rb(dest, di);
      if (op <= 0xa5) {
        if (width == 32u)
          write32(dest, di, a);
        else if (width == 16u)
          ww(dest, di, (U16)a);
        else
          wb(dest, di, (U8)a);
      } else if (op <= 0xa7) {
        if (width == 32u) alu32(7, a, b);
        else (void)alu(7, (U16)a, (U16)b, width);
      } else if (op <= 0xab) {
        U32 accumulator = operand32 ? r32[AX] : r[AX];
        if (width == 32u)
          write32(dest, di, accumulator);
        else if (width == 16u)
          ww(dest, di, r[AX]);
        else
          wb(dest, di, (U8)r[AX]);
      } else if (op <= 0xad) {
        if (width == 32u) { r32[AX] = a; r[AX] = (U16)a; }
        else if (width == 16u)
          r[AX] = (U16)a;
        else
          set8(0, (U8)a);
      } else if (width == 32u)
        alu32(7, operand32 ? r32[AX] : r[AX], b);
      else
        (void)alu(7, width == 16u ? r[AX] : get8(0), (U16)b, width);
      INT32 delta = flags & DF ? -(INT32)bytes : (INT32)bytes;
      if (op <= 0xa7 || (op <= 0xad && op >= 0xac))
        si = address32 ? si + (U32)delta : (U16)(si + delta);
      if (op <= 0xab || op >= 0xae)
        di = address32 ? di + (U32)delta : (U16)(di + delta);
      if (rep) {
        if (address32) r32[CX] = count;
        else r[CX] = (U16)count;
        if ((op == 0xa6 || op == 0xa7 || op == 0xae || op == 0xaf) &&
            ((rep == 0xf3) != !!(flags & ZF)))
          break;
      }
    }
    if (address32) {
      r32[SI] = si; r32[DI] = di;
      r[SI] = (U16)si; r[DI] = (U16)di;
      if (rep) r[CX] = (U16)r32[CX];
    } else {
      r[SI] = (U16)si; r[DI] = (U16)di;
    }
    return;
  }
  if (op >= 0x6c && op <= 0x6f) {
    unsigned io_width = (op & 1u) ? (operand32 ? 32u : 16u) : 8u;
    unsigned bytes = io_width / 8u;
    U32 count = rep ? (address32 ? r32[CX] : r[CX]) : 1u;
    U32 si = address32 ? r32[SI] : r[SI];
    U32 di = address32 ? r32[DI] : r[DI];
    U16 port = r[DX];
    if (count > 0xffffu) count = 0xffffu;
    for (U32 i = 0; i < count && running; i++) {
      if (op == 0x6c || op == 0x6d) {
        U32 value = DosPortIn(current(), port, io_width);
        if (io_width == 8) wb(seg[ES], di, (U8)value);
        else if (io_width == 16) ww(seg[ES], di, (U16)value);
        else write32(seg[ES], di, value);
      } else {
        U32 value = io_width == 8 ? rb(seg[override >= 0 ? override : DS], si) :
                    io_width == 16 ? rw(seg[override >= 0 ? override : DS], si) :
                    read32(seg[override >= 0 ? override : DS], si);
        DosPortOut(current(), port, value, io_width);
      }
      INT16 delta = (flags & DF) ? -(INT16)bytes : (INT16)bytes;
      if (op == 0x6c || op == 0x6d)
        di = address32 ? di + (U32)delta : (U16)(di + delta);
      else si = address32 ? si + (U32)delta : (U16)(si + delta);
    }
    if (address32) {
      r32[SI] = si; r32[DI] = di;
      r[SI] = (U16)si; r[DI] = (U16)di;
      if (rep) { r32[CX] = 0; r[CX] = 0; }
    } else {
      r[SI] = (U16)si; r[DI] = (U16)di;
      if (rep) r[CX] = 0;
    }
    return;
  }

  switch (op) {
  case 0x62: { /* BOUND r16/r32, m16&16/m32&32 */
    MOD m = decode(override, address32);
    if (m.mod == 3) {
      if (dos_has_guest_interrupt_handler(6u)) dos_int(6);
      return;
    }
    if (operand32) {
      INT32 value = (INT32)r32[m.reg];
      INT32 lower = (INT32)read32(m.segment, m.off);
      INT32 upper = (INT32)read32(m.segment, (U16)(m.off + 4u));
      if (value < lower || value > upper) {
        if (rw(0, 20u) || rw(0, 22u)) dos_int(5);
        /* A missing real-mode vector means there is no guest handler for
         * this CPU exception. Keep the DOS VM alive so early CPU probes can
         * run before an extender installs its exception vectors. */
      }
    } else {
      INT16 value = (INT16)r[m.reg];
      INT16 lower = (INT16)rw(m.segment, m.off);
      INT16 upper = (INT16)rw(m.segment, (U16)(m.off + 2u));
      if (value < lower || value > upper) {
        if (rw(0, 20u) || rw(0, 22u)) dos_int(5);
      }
    }
    return;
  }
  case 0x63: { /* ARPL r/m16, r16 (DOSX CPU probe). */
    /* Intel defines ARPL as #UD in VM86 mode. Windows 95 relies on that
     * fault as a VMM rendezvous: the VMM emulates the one-byte probe and
     * resumes the virtual machine. Executing the protected-mode operation
     * here skips that VMM path and leaves its virtual CPU state inconsistent. */
    if (vm->Eflags & 0x00020000u) {
      if (!queue_invalid_opcode(vm))
        fail("DOSVM: unable to deliver VM86 ARPL exception\r\n");
      return;
    }
    MOD m = decode(override, address32);
    U16 destination = read_rm(m, 1);
    U16 source = r[m.reg];
    if ((destination & 3u) < (source & 3u)) {
      destination = (U16)((destination & ~3u) | (source & 3u));
      write_rm(m, 1, destination);
      flags |= ZF;
    } else flags &= ~ZF;
    return;
  }
  case 0x0f: {
    U8 extension = fetch8();
    if (extension == 0xb2u || extension == 0xb4u || extension == 0xb5u) {
      MOD m = decode(override, address32);
      if (m.mod == 3) {
        if (dos_has_guest_interrupt_handler(6u)) {
          ip = instruction_ip;
          dos_int(6);
        } else fail("DOS: invalid far pointer\r\n");
        return;
      }
      U32 offset = operand32 ? read32(m.segment, m.off) : rw(m.segment, m.off);
      U32 selector_offset = m.off + (operand32 ? 4u : 2u);
      if (!address32) selector_offset = (U16)selector_offset;
      U16 selector = rw(m.segment, selector_offset);
      r[m.reg] = (U16)offset;
      if (operand32) r32[m.reg] = offset;
      seg[extension == 0xb2u ? SS : extension == 0xb4u ? FS : GS] = selector;
      if (extension == 0xb2u) vm->InterruptShadow = 1;
      return;
    }
    if (extension == 0x06u) { /* CLTS */
      vm->Cr0 &= ~0x08u;
      return;
    }
    if (extension >= 0x19u && extension <= 0x1fu) {
      /* DOSBox treats 0F 19-1F as Pentium hinting NOPs. They still carry a
       * ModRM byte (and possibly an address displacement), which must be
       * consumed or execution resumes in the middle of the instruction. */
      (void)decode(override, address32);
      return;
    }
    if (extension == 0x14u || extension == 0x15u) {
      /* UNPCKLPS/HPS and their 66-prefixed UNPCKLPD/HPD forms. */
      MOD m = decode(override, address32);
      U32 source[4], destination[4], result[4];
      if (m.mod == 3u) {
        memcpy(source, vm->XmmRegisters[m.rm], sizeof(source));
      } else {
        for (unsigned i = 0; i < 4u; i++)
          source[i] = read32(m.segment, m.off + i * 4u);
      }
      memcpy(destination, vm->XmmRegisters[m.reg], sizeof(destination));
      if (operand32) {
        unsigned low = extension == 0x14u ? 0u : 2u;
        result[0] = destination[low];
        result[1] = source[low];
        result[2] = destination[low + 1u];
        result[3] = source[low + 1u];
      } else if (extension == 0x14u) {
        result[0] = destination[0]; result[1] = source[0];
        result[2] = destination[1]; result[3] = source[1];
      } else {
        result[0] = destination[2]; result[1] = source[2];
        result[2] = destination[3]; result[3] = source[3];
      }
      memcpy(vm->XmmRegisters[m.reg], result, sizeof(result));
      return;
    }
    if (extension == 0x12u || extension == 0x13u ||
        extension == 0x16u || extension == 0x17u) {
      /* MOVLPS/MOVHPS and the register-only MOVHLPS/MOVLHPS aliases.
       * The memory forms transfer exactly 64 bits; the register forms
       * preserve the other half of the destination XMM register. */
      MOD m = decode(override, address32);
      if ((extension == 0x13u || extension == 0x17u) && m.mod == 3u) {
        if (dos_has_guest_interrupt_handler(6u)) {
          ip = instruction_ip;
          dos_int(6);
        } else fail("DOS: invalid MOVLPS/MOVHPS register destination\r\n");
        return;
      }
      if (m.mod == 3u) {
        if (extension == 0x12u) { /* MOVHLPS xmm, xmm/m64 */
          vm->XmmRegisters[m.reg][0] = vm->XmmRegisters[m.rm][2];
          vm->XmmRegisters[m.reg][1] = vm->XmmRegisters[m.rm][3];
        } else { /* MOVLHPS xmm, xmm/m64 */
          vm->XmmRegisters[m.reg][2] = vm->XmmRegisters[m.rm][0];
          vm->XmmRegisters[m.reg][3] = vm->XmmRegisters[m.rm][1];
        }
      } else if (extension == 0x12u || extension == 0x16u) {
        unsigned half = extension == 0x12u ? 0u : 2u;
        vm->XmmRegisters[m.reg][half] = read32(m.segment, m.off);
        vm->XmmRegisters[m.reg][half + 1u] = read32(m.segment, m.off + 4u);
      } else {
        unsigned half = extension == 0x13u ? 0u : 2u;
        write32(m.segment, m.off, vm->XmmRegisters[m.reg][half]);
        write32(m.segment, m.off + 4u, vm->XmmRegisters[m.reg][half + 1u]);
      }
      return;
    }
    if (extension == 0x10u || extension == 0x11u ||
        extension == 0x28u || extension == 0x29u) {
      /* DOSBox's 0F 28/29 handlers implement MOVAPS and its 66-prefixed
       * MOVAPD alias; 0F 10/11 are the unaligned MOVUPS/MOVUPD forms,
       * with MOVSS/MOVSD selected by F3/F2. */
      MOD m = decode(override, address32);
      U32 lanes[4];
      unsigned width = (rep == 0xf3 ? 1u : rep == 0xf2 ? 2u : 4u);
      int load = extension == 0x10u || extension == 0x28u;
      int aligned = extension == 0x28u || extension == 0x29u;
      if (m.mod == 3u) {
        if (load) {
          memcpy(lanes, vm->XmmRegisters[m.rm], width * sizeof(U32));
          if (extension == 0x10u && rep == 0xf3) {
            vm->XmmRegisters[m.reg][0] = lanes[0];
          } else if (extension == 0x10u && rep == 0xf2) {
            vm->XmmRegisters[m.reg][0] = lanes[0];
            vm->XmmRegisters[m.reg][1] = lanes[1];
          } else {
            memcpy(vm->XmmRegisters[m.reg], lanes, width * sizeof(U32));
          }
        } else if (extension == 0x11u && (rep == 0xf2 || rep == 0xf3)) {
          vm->XmmRegisters[m.rm][0] = vm->XmmRegisters[m.reg][0];
          if (rep == 0xf2)
            vm->XmmRegisters[m.rm][1] = vm->XmmRegisters[m.reg][1];
        } else {
          memcpy(vm->XmmRegisters[m.rm], vm->XmmRegisters[m.reg],
                 width * sizeof(U32));
        }
      } else {
        if (aligned && (m.off & 15u)) {
          if (dos_has_guest_interrupt_handler(13u)) {
            ip = instruction_ip;
            dos_int(13);
          }
          return;
        }
        if (load) {
          for (unsigned lane = 0; lane < width; lane++)
            lanes[lane] = read32(m.segment, m.off + lane * 4u);
          memcpy(vm->XmmRegisters[m.reg], lanes, width * sizeof(U32));
          if (rep == 0xf2 || rep == 0xf3)
            for (unsigned lane = width; lane < 4; lane++)
              vm->XmmRegisters[m.reg][lane] = 0;
        } else {
          memcpy(lanes, vm->XmmRegisters[m.reg], sizeof(lanes));
          for (unsigned lane = 0; lane < width; lane++)
            write32(m.segment, m.off + lane * 4u, lanes[lane]);
        }
      }
      return;
    }
    if (extension == 0x24u || extension == 0x26u) {
      /* The 386 test-register transfers use a 32-bit GPR even in a 16-bit
       * code segment. DOSBox exposes TR6/TR7 and rejects other register
       * numbers or memory operands as #UD. */
      U8 modrm = fetch8();
      unsigned tr = (modrm >> 3) & 7u;
      unsigned reg = modrm & 7u;
      if ((modrm >> 6) != 3u || tr < 6u) {
        if (dos_has_guest_interrupt_handler(6u)) {
          ip = instruction_ip;
          dos_int(6);
        } else {
          KeLog("[dos] invalid 0F %02x test-register ModRM=%02x at %04x:%04x\n",
                extension, modrm, instruction_cs, instruction_ip);
          fail("DOS: invalid test-register instruction\r\n");
        }
        return;
      }
      if (extension == 0x24u) {
        r32[reg] = vm->TestRegisters[tr - 6u];
        r[reg] = (U16)r32[reg];
      } else {
        vm->TestRegisters[tr - 6u] = r32[reg];
      }
      return;
    }
    if (extension == 0x21u || extension == 0x23u) {
      U8 modrm = fetch8();
      unsigned dr = (modrm >> 3) & 7u, reg = modrm & 7u;
      if ((modrm >> 6) != 3u) {
        /* MOV DR, r/m is encoded with a register operand only. Invalid
         * encodings raise #UD on the 386; preserve the faulting IP for the
         * installed guest handler just as DOSBox's decoder does. */
        if (dos_has_guest_interrupt_handler(6u)) {
          ip = instruction_ip;
          dos_int(6);
        } else fail("DOSVM: invalid debug-register operand\r\n");
        return;
      }
      U32 value = extension == 0x21u ? 0u : r32[reg];
      if (!dos_debug_register(vm, dr, extension == 0x23u, &value)) {
        if (dos_has_guest_interrupt_handler(6u)) {
          ip = instruction_ip;
          dos_int(6);
        } else fail("DOSVM: reserved debug register\r\n");
        return;
      }
      if (extension == 0x21u) {
        r32[reg] = value;
        r[reg] = (U16)value;
      }
      return;
    }
    if (extension >= 0xc8u && extension <= 0xcfu) { /* BSWAP r32 */
      unsigned reg = extension & 7u;
      U32 value = r32[reg];
      r32[reg] = (value >> 24) | ((value >> 8) & 0x0000ff00u) |
                 ((value << 8) & 0x00ff0000u) | (value << 24);
      r[reg] = (U16)r32[reg];
      return;
    }
    if (extension == 0x0du || extension == 0x18u) {
      MOD m = decode(override, address32);
      if (m.mod == 3) {
        if (dos_has_guest_interrupt_handler(6)) {
          ip = instruction_ip;
          dos_int(6);
        } else
          fail("DOSVM: prefetch requires a memory operand\r\n");
      }
      /* PREFETCH-family operations are hints with no architectural state
       * change. The operand decoder consumes any displacement/SIB bytes. */
      return;
    }
    if (extension == 0xa4u || extension == 0xa5u ||
        extension == 0xacu || extension == 0xadu) { /* SHLD / SHRD */
      MOD m = decode(override, address32);
      U32 width = operand32 ? 32u : 16u;
      U32 destination = operand32
          ? (m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off))
          : read_rm(m, 1);
      U32 source = operand32 ? r32[m.reg] : r[m.reg];
      U32 count = (extension == 0xa4u || extension == 0xacu)
          ? fetch8() : (U8)r[CX];
      count &= 0x1fu;
      if (!count) return;
      if (count > width) count = width;
      U32 mask = width == 16u ? 0xffffu : 0xffffffffu;
      U32 sign = width == 16u ? 0x8000u : 0x80000000u;
      U32 result;
      BOOLEAN carry;
      if (extension == 0xa4u || extension == 0xa5u) {
        carry = !!(destination & (1u << (width - count)));
        result = ((destination << count) |
                  (source >> (width - count))) & mask;
      } else {
        carry = !!(destination & (1u << (count - 1u)));
        result = ((destination >> count) |
                  ((source << (width - count)) & mask));
      }
      flags &= (U16)~(CF | ZF | SF | 4u | OF);
      if (carry) flags |= CF;
      if (!result) flags |= ZF;
      if (result & sign) flags |= SF;
      if (parity((U8)result)) flags |= 4u;
      if (count == 1u) {
        BOOLEAN old_sign = !!(destination & sign);
        BOOLEAN new_sign = !!(result & sign);
        if ((extension == 0xa4u || extension == 0xa5u)
                ? (new_sign != carry) : (old_sign != new_sign))
          flags |= OF;
      }
      if (operand32) {
        if (m.mod == 3) {
          r32[m.rm] = result;
          r[m.rm] = (U16)result;
        }
        else write32(m.segment, m.off, result);
      } else {
        write_rm(m, 1, (U16)result);
      }
      return;
    }
    if (extension == 0xbcu || extension == 0xbdu) { /* BSF / BSR */
      MOD m = decode(override, address32);
      U32 operand_width = operand32 ? 32u : 16u;
      U32 source = read_rm(m, operand32 ? 4u : 2u);
      if (!source) {
        flags |= ZF;
      } else {
        U32 index = 0;
        if (extension == 0xbcu) {
          while (!(source & 1u)) { source >>= 1; index++; }
        } else {
          index = operand_width - 1u;
          while (!(source & (1u << index))) index--;
        }
        if (operand32) r32[m.reg] = index;
        else r[m.reg] = (U16)index;
        flags &= (U16)~ZF;
      }
      return;
    }
    if (extension == 0x02 || extension == 0x03) { /* LAR / LSL. */
      /* DOSBox's 286+ decoder rejects LAR/LSL outside protected mode and
       * in VM86, then reports #UD through the CPU exception path. */
      if ((vm->Eflags & 0x00020000u) || !vm->ProtectedMode) {
        if (!queue_invalid_opcode(vm))
          fail("DOSVM: unable to deliver LAR/LSL invalid-opcode exception\r\n");
        return;
      }
      MOD m = decode(override, address32);
      U16 selector = read_rm(m, 1);
      DOS_DESCRIPTOR descriptor;
      int valid = 0;
      if (selector && read_descriptor_raw(selector, &descriptor)) {
        U8 type = descriptor.Access & 0x0fu;
        U8 dpl = (descriptor.Access >> 5) & 3u;
        U8 cpl = vm->Cpl;
        U8 rpl = selector & 3u;
        int system = !(descriptor.Access & 0x10u);
        int code = !system && (type & 8u);
        int conforming = code && (type & 4u);
        int privilege_ok = conforming || (dpl >= cpl && dpl >= rpl);
        if (extension == 0x02) {
          /* LAR accepts the architecturally defined system descriptor types,
           * data descriptors, and non-conforming code descriptors. */
          int accepted_system = system &&
              (type == 1u || type == 2u || type == 3u || type == 4u ||
               type == 5u || type == 9u || type == 11u || type == 12u);
          int accepted_user = !system && (!code || !conforming);
          valid = (accepted_system || (accepted_user && privilege_ok));
          if (valid) {
            U32 raw_limit = descriptor.Limit;
            if (descriptor.Flags & 8u) raw_limit >>= 12;
            U32 rights = ((U32)descriptor.Access << 8) |
                         (((raw_limit >> 16) & 0x0fu) << 16) |
                         ((U32)(descriptor.Flags & 0x0fu) << 20);
            if (operand32) r32[m.reg] = rights;
            else r[m.reg] = (U16)rights;
          }
        } else {
          /* LSL additionally accepts conforming code and LDT/TSS system
           * descriptors; other system descriptors are not limit-readable. */
          int accepted_system = system &&
              (type == 1u || type == 2u || type == 3u || type == 9u ||
               type == 11u);
          int accepted_user = !system;
          valid = accepted_system || (accepted_user && privilege_ok);
          if (valid) {
            if (operand32) r32[m.reg] = descriptor.Limit;
            else r[m.reg] = (U16)descriptor.Limit;
          }
        }
      }
      if (valid) flags |= ZF;
      else flags &= (U16)~ZF;
      return;
    }
    if (extension == 0x2d) { /* CVTSS2SI r32, xmm/m32. */
      MOD m = decode(override, address32);
      U32 source = m.mod == 3 ? vm->XmmRegisters[m.rm][0]
                              : read32(m.segment, m.off);
      r32[m.reg] = cvtss_to_i32(source);
      r[m.reg] = (U16)r32[m.reg];
      return;
    }
    if (extension == 0x52 && !rep) { /* RSQRTPS xmm, xmm/m128. */
      MOD m = decode(override, address32);
      U32 source[4], result[4];
      if (m.mod == 3) {
        memcpy(source, vm->XmmRegisters[m.rm], sizeof(source));
      } else {
        for (unsigned lane = 0; lane < 4; lane++)
          source[lane] = read32(m.segment, (U16)(m.off + lane * 4u));
      }
      /* RSQRTPS is intentionally approximate on x86. Use the host's SSE
       * instruction so its NaN, zero, denormal, and rounding behavior match
       * the guest ISA without requiring a libm dependency. */
      __asm__ volatile("movdqu %1, %%xmm0; rsqrtps %%xmm0, %%xmm0; movdqu %%xmm0, %0"
                       : "=m"(result) : "m"(source) : "memory");
      memcpy(vm->XmmRegisters[m.reg], result, sizeof(result));
      return;
    }
    if (extension == 0x06) { /* CLTS: no task-switched FPU in this VM. */
      current()->Cr0 &= ~(1u << 3);
      return;
    }
    if (extension == 0x77) { /* EMMS: the VM does not track MMX tag aliases. */
      return;
    }
    if (extension == 0xdb || extension == 0xdf ||
        extension == 0xeb || extension == 0xef ||
        extension == 0x64 || extension == 0x65 || extension == 0x66 ||
        extension == 0x74 || extension == 0x75 || extension == 0x76 ||
        extension == 0xe1 || extension == 0xe3 || extension == 0xec ||
        extension == 0x6e || extension == 0x6f ||
        extension == 0x7e || extension == 0x7f) {
      MOD m = decode(override, address32);
      U64 source;
      if (extension == 0x6f || extension == 0x7f) {
        if (extension == 0x6f)
          vm->MmxRegisters[m.reg] = m.mod == 3 ? vm->MmxRegisters[m.rm] :
              ((U64)read32(m.segment, m.off) |
               ((U64)read32(m.segment, (U16)(m.off + 4u)) << 32));
        else if (m.mod == 3) vm->MmxRegisters[m.rm] = vm->MmxRegisters[m.reg];
        else {
          write32(m.segment, m.off, (U32)vm->MmxRegisters[m.reg]);
          write32(m.segment, (U16)(m.off + 4u), (U32)(vm->MmxRegisters[m.reg] >> 32));
        }
        return;
      }
      if (extension == 0x6e || extension == 0x7e) {
        if (extension == 0x6e)
          vm->MmxRegisters[m.reg] = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
        else if (m.mod == 3) {
          r32[m.rm] = (U32)vm->MmxRegisters[m.reg];
          r[m.rm] = (U16)r32[m.rm];
        } else write32(m.segment, m.off, (U32)vm->MmxRegisters[m.reg]);
        return;
      }
      if (m.mod == 3) source = vm->MmxRegisters[m.rm];
      else {
        source = (U64)rw(m.segment, m.off) |
                 ((U64)rw(m.segment, (U16)(m.off + 2u)) << 16) |
                 ((U64)rw(m.segment, (U16)(m.off + 4u)) << 32) |
                 ((U64)rw(m.segment, (U16)(m.off + 6u)) << 48);
      }
      if (extension == 0xdb) vm->MmxRegisters[m.reg] &= source;      /* PAND */
      else if (extension == 0xdf) vm->MmxRegisters[m.reg] =
          ~vm->MmxRegisters[m.reg] & source;                         /* PANDN */
      else if (extension == 0xeb) vm->MmxRegisters[m.reg] |= source; /* POR */
      else if (extension == 0xef) vm->MmxRegisters[m.reg] ^= source; /* PXOR */
      else if (extension == 0xec) { /* PADDSB: signed saturating byte add. */
        U64 result = 0;
        for (unsigned lane = 0; lane < 8; lane++) {
          INT16 sum = (INT8)(vm->MmxRegisters[m.reg] >> (lane * 8u)) +
                      (INT8)(source >> (lane * 8u));
          if (sum > 127) sum = 127;
          if (sum < -128) sum = -128;
          result |= (U64)(U8)(INT8)sum << (lane * 8u);
        }
        vm->MmxRegisters[m.reg] = result;
      }
      else if (extension == 0xe3) { /* PAVGB: rounded unsigned byte average. */
        U64 result = 0;
        for (unsigned lane = 0; lane < 8; lane++) {
          U32 left = (U8)(vm->MmxRegisters[m.reg] >> (lane * 8u));
          U32 right = (U8)(source >> (lane * 8u));
          result |= (U64)((left + right + 1u) >> 1u) << (lane * 8u);
        }
        vm->MmxRegisters[m.reg] = result;
      }
      else if (extension == 0xe1) { /* PSRAW: arithmetic shift right words. */
        U64 result = 0;
        unsigned count = (unsigned)(source & 0xffu);
        for (unsigned lane = 0; lane < 4; lane++) {
          INT16 value = (INT16)(vm->MmxRegisters[m.reg] >> (lane * 16u));
          INT16 shifted;
          if (count >= 16u) shifted = value < 0 ? -1 : 0;
          else shifted = (INT16)(value >> count);
          result |= (U64)(U16)shifted << (lane * 16u);
        }
        vm->MmxRegisters[m.reg] = result;
      }
      else {
        unsigned lane_bits = (extension == 0x64 || extension == 0x74) ? 8u :
                             (extension == 0x65 || extension == 0x75) ? 16u : 32u;
        U64 result = 0;
        for (unsigned shift = 0; shift < 64; shift += lane_bits) {
          U64 mask = lane_bits == 32u ? 0xffffffffULL : (1ULL << lane_bits) - 1u;
          U64 left = (vm->MmxRegisters[m.reg] >> shift) & mask;
          U64 right = (source >> shift) & mask;
          int equal = left == right;
          int greater = lane_bits == 8u ? (INT8)left > (INT8)right :
                        lane_bits == 16u ? (INT16)left > (INT16)right :
                                           (INT32)left > (INT32)right;
          int compare_equal = extension >= 0x74u;
          result |= (compare_equal ? (unsigned int)equal : greater ? 1u : 0u)
                    ? mask << shift : 0;
        }
        vm->MmxRegisters[m.reg] = result;
      }
      return;
    }
    if (extension >= 0x80 && extension <= 0x8f) {
      if (operand32) {
        INT32 displacement = (INT32)fetch32();
        if (condition(extension & 15)) {
          INT32 target = (INT32)ip + displacement;
          if (target < 0 || target > 0xffff) {
            fail("DOSVM: 32-bit branch exceeds real-mode code segment\r\n");
            return;
          }
          ip = (U16)target;
        }
      } else {
        U16 displacement = fetch16();
        if (condition(extension & 15))
          ip += displacement;
      }
      return;
    }
    if (extension == 0xa2) {
      U32 leaf = r32[AX];
      r32[AX] = 0;
      r32[BX] = r32[CX] = r32[DX] = 0;
      if (!leaf) {
        r32[AX] = 1;
        r32[BX] = 0x756e6547u;
        r32[DX] = 0x49656e69u;
        r32[CX] = 0x6c65746eu;
      } else if (leaf == 1) {
        r32[AX] = 0x00000522u;
        r32[DX] = 0x00000011u;
      }
      for (unsigned i = 0; i < 8; i++) r[i] = (U16)r32[i];
      return;
    }
    if (extension == 0x1f) { /* multi-byte NOP */
      (void)decode(override, address32);
      return;
    }
    if (extension >= 0x40 && extension <= 0x4f) { /* CMOVcc r16/r32,r/m */
      MOD m = decode(override, address32);
      if (condition(extension & 15u)) {
        if (operand32) {
          U32 value = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
          r32[m.reg] = value;
          r[m.reg] = (U16)value;
        } else {
          r[m.reg] = m.mod == 3 ? r[m.rm] : read_rm(m, 1);
        }
      }
      return;
    }
    if (extension >= 0x90 && extension <= 0x9f) { /* SETcc r/m8 */
      MOD m = decode(override, address32);
      write_rm(m, 0, (U16)condition(extension & 15));
      return;
    }
    if (extension == 0xb6 || extension == 0xb7 ||
        extension == 0xbe || extension == 0xbf) { /* MOVZX/MOVSX */
      MOD m = decode(override, address32);
      unsigned source_width = (extension == 0xb6 || extension == 0xbe) ? 8 : 16;
      U32 value = read_rm(m, source_width == 16);
      if (extension == 0xbe) value = (U32)(INT32)(INT8)value;
      else if (extension == 0xbf) value = (U32)(INT32)(INT16)value;
      if (operand32) {
        r32[m.reg] = value;
        r[m.reg] = (U16)value;
      } else r[m.reg] = (U16)value;
      return;
    }
    if (extension == 0xaf) { /* two-operand IMUL */
      MOD m = decode(override, address32);
      if (operand32) {
        INT64 product = (INT64)(INT32)r32[m.reg] * (INT32)(m.mod == 3
            ? r32[m.rm] : read32(m.segment, m.off));
        U32 result = (U32)product;
        r32[m.reg] = result;
        r[m.reg] = (U16)result;
        U32 sign_extension = (result & 0x80000000u) ? 0xffffffffu : 0;
        flags = (flags & ~(CF | OF)) | ((U32)(product >> 32) != sign_extension
                                             ? CF | OF : 0);
      } else {
        INT32 product = (INT32)(INT16)r[m.reg] * (INT16)read_rm(m, 1);
        r[m.reg] = (U16)product;
        flags = (flags & ~(CF | OF)) |
                (product < -32768 || product > 32767 ? CF | OF : 0);
      }
      return;
    }
    if (extension == 0xc0 || extension == 0xc1) { /* XADD r/m,reg */
      MOD m = decode(override, address32);
      if (extension == 0xc0) {
        U8 destination = (U8)read_rm(m, 0);
        U8 source = get8(m.reg);
        U8 result = (U8)alu(0, destination, source, 8);
        write_rm(m, 0, result);
        set8(m.reg, destination);
      } else if (operand32) {
        U32 destination = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
        U32 source = r32[m.reg];
        U32 result = alu32(0, destination, source);
        if (m.mod == 3) {
          r32[m.rm] = result;
          r[m.rm] = (U16)result;
        } else write32(m.segment, m.off, result);
        r32[m.reg] = destination;
        r[m.reg] = (U16)destination;
      } else {
        U16 destination = read_rm(m, 1);
        U16 source = r[m.reg];
        U16 result = alu(0, destination, source, 16);
        write_rm(m, 1, result);
        r[m.reg] = destination;
      }
      return;
    }
    if (extension == 0x31) {
      U64 ticks = dos_read_tsc(current());
      r32[AX] = (U32)ticks;
      r32[DX] = (U32)(ticks >> 32);
      r[AX] = (U16)r32[AX];
      r[DX] = (U16)r32[DX];
      return;
    }
    if (extension == 0xba) {
      MOD m = decode(override, address32);
      unsigned width = operand32 ? 32 : 16;
      U32 value = m.mod == 3 ? (width == 32 ? r32[m.rm] : r[m.rm])
                             : (width == 32 ? read32(m.segment, m.off)
                                            : read_rm(m, 1));
      U8 bit = fetch8() & (width - 1);
      flags = (flags & ~CF) | ((value & (1u << bit)) ? CF : 0);
      if (m.reg >= 5) {
        if (m.reg == 5) value |= 1u << bit;
        else if (m.reg == 6) value &= ~(1u << bit);
        else value ^= 1u << bit;
        if (m.mod == 3) {
          if (width == 32) { r32[m.rm] = value; r[m.rm] = (U16)value; }
          else r[m.rm] = (U16)value;
        } else if (width == 32)
          write32(m.segment, m.off, value);
        else
          write_rm(m, 1, (U16)value);
      } else if (m.reg != 4) {
        fail("DOSVM: invalid bit-test instruction group\r\n");
      }
      return;
    }
    if (extension == 0xa6 || extension == 0xa7) { /* 386 XBTS / IBTS */
      MOD m = decode(override, address32);
      unsigned width = operand32 ? 32u : 16u;
      unsigned count = r[CX] & 0x1fu;
      U32 bit_offset = operand32 ? r32[AX] : r[AX];
      if (count) {
        U32 value;
        unsigned shift = bit_offset & (width - 1u);
        if (m.mod == 3) value = operand32 ? r32[m.rm] : r[m.rm];
        else {
          U32 byte_offset = (bit_offset / width) * (width / 8u);
          value = width == 32 ? read32(m.segment, (U16)(m.off + byte_offset))
                              : (U32)rw(m.segment, (U16)(m.off + byte_offset)) |
                                ((U32)rw(m.segment, (U16)(m.off + byte_offset + 2u)) << 16);
        }
        U32 mask = count >= width ? (width == 32 ? 0xffffffffu : 0xffffu)
                                  : ((1u << count) - 1u);
        if (extension == 0xa6) {
          U32 result = (shift + count > width && m.mod != 3 && width == 16)
                         ? ((value >> shift) | (value << (32u - shift)))
                         : (value >> shift);
          if (operand32) { r32[m.reg] = result & mask; r[m.reg] = (U16)r32[m.reg]; }
          else r[m.reg] = (U16)(result & mask);
        } else {
          U32 insert = (operand32 ? r32[m.reg] : r[m.reg]) & mask;
          U32 shifted_mask = mask << shift;
          value = (value & ~shifted_mask) | (insert << shift);
          if (m.mod == 3) {
            if (operand32) { r32[m.rm] = value; r[m.rm] = (U16)value; }
            else r[m.rm] = (U16)value;
          } else if (width == 32) write32(m.segment, (U16)(m.off + (bit_offset / width) * 4u), value);
          else {
            U16 off = (U16)(m.off + (bit_offset / width) * 2u);
            ww(m.segment, off, (U16)value);
            if (shift + count > width) {
              U32 remaining_mask = mask >> (width - shift);
              U16 next = rw(m.segment, (U16)(off + 2u));
              next = (U16)((next & ~remaining_mask) | (insert >> (width - shift)));
              ww(m.segment, (U16)(off + 2u), next);
            }
          }
        }
      }
      return;
    }
    if (extension == 0xa3 || extension == 0xab ||
        extension == 0xb3 || extension == 0xbb) { /* BT/BTS/BTR/BTC r/m,reg */
      MOD m = decode(override, address32);
      unsigned width = operand32 ? 32u : 16u;
      INT32 index = operand32 ? (INT32)r32[m.reg] : (INT16)r[m.reg];
      INT32 word = 0;
      unsigned bit = (U32)index & (width - 1u);
      if (m.mod != 3) {
        word = index / (INT32)width;
        if (index < 0 && index % (INT32)width) word--;
        m.off = (U16)(m.off + word * (INT32)(width / 8u));
      }
      U32 value = m.mod == 3 ? (width == 32 ? r32[m.rm] : r[m.rm])
                             : (width == 32 ? read32(m.segment, m.off)
                                            : read_rm(m, 1));
      flags = (flags & ~CF) | ((value & (1u << bit)) ? CF : 0);
      if (extension != 0xa3) {
        if (extension == 0xab) value |= 1u << bit;
        else if (extension == 0xb3) value &= ~(1u << bit);
        else value ^= 1u << bit;
        if (m.mod == 3) {
          if (width == 32) { r32[m.rm] = value; r[m.rm] = (U16)value; }
          else r[m.rm] = (U16)value;
        } else if (width == 32) write32(m.segment, m.off, value);
        else write_rm(m, 1, (U16)value);
      }
      return;
    }
    if (extension == 0xa0 || extension == 0xa1 ||
        extension == 0xa8 || extension == 0xa9) {
      unsigned index = extension < 0xa8 ? FS : GS;
      if (extension == 0xa0 || extension == 0xa8) push(seg[index]);
      else seg[index] = pop();
      return;
    }
    if (extension == 0x01) {
      MOD m = decode(override, address32);
      if (m.mod == 3 && m.reg != 4 && m.reg != 6) {
        fail("DOSVM: invalid descriptor-table operand\r\n");
        return;
      }
      if (m.reg <= 3 || m.reg == 4 || m.reg == 6) {
        /* SGDT/SIDT are /0 and /1; LGDT/LIDT are /2 and /3. */
        if (m.reg <= 1) {
          DOS_TABLE_REGISTER *tr = m.reg ? &current()->Idtr : &current()->Gdtr;
          ww(m.segment, m.off, (U16)tr->Limit);
          write32(m.segment, (U16)(m.off + 2), tr->Base);
        } else if (m.reg == 2 || m.reg == 3) {
          DOS_TABLE_REGISTER *tr = m.reg == 2 ? &current()->Gdtr : &current()->Idtr;
          tr->Limit = rw(m.segment, m.off);
          tr->Base = read32(m.segment, (U16)(m.off + 2));
          if (!operand32) tr->Base &= 0x00ffffffu;
          if (current()->BootDisk && m.reg == 2)
            KeLog("[dos-w95-lgdt] at=%04x:%04x operand32=%u addr32=%u mem=%04x:%04x limit=%04x base=%08x bytes=%02x %02x %02x %02x %02x %02x\n",
                  instruction_cs, instruction_ip, operand32, address32,
                  m.segment, m.off, tr->Limit, tr->Base,
                  rb(m.segment, m.off), rb(m.segment, (U16)(m.off + 1u)),
                  rb(m.segment, (U16)(m.off + 2u)),
                  rb(m.segment, (U16)(m.off + 3u)),
                  rb(m.segment, (U16)(m.off + 4u)),
                  rb(m.segment, (U16)(m.off + 5u)));
        } else if (m.reg == 4) {
          write_rm(m, 1, (U16)current()->Cr0);
        } else if (m.reg == 6) {
          U32 next_cr0 = current()->Cr0 | (read_rm(m, 1) & 0x0fu);
          enter_protected_mode(next_cr0);
        } else {
          fail("DOSVM: unsupported 0F 01 group operation\r\n");
          return;
        }
        return;
      }
      fail("DOSVM: invalid 0F 01 group operation\r\n");
      return;
    }
    if (extension == 0x00) {
      /* DOSX probes the 386 system-selector instructions before selecting
       * its protected-mode startup path.  Model the selector-table state
       * maintained by this VM, including the non-faulting VERR/VERW tests. */
      MOD m = decode(override, address32);
      U16 selector = (U16)read_rm(m, 1);
      if (m.reg == 0) write_rm(m, 1, vm->Ldtr);       /* SLDT */
      else if (m.reg == 1) write_rm(m, 1, vm->Tr);   /* STR */
      else if (m.reg == 2) {                         /* LLDT */
        if (!load_ldt(selector))
          fail("DOSVM: invalid LDT selector\r\n");
      } else if (m.reg == 3) {                       /* LTR */
        DOS_DESCRIPTOR descriptor;
        if ((selector & 7u) || !read_descriptor(selector, &descriptor) ||
            ((descriptor.Access & 0x1fu) != 0x01u &&
             (descriptor.Access & 0x1fu) != 0x09u))
          fail("DOSVM: invalid task-register selector\r\n");
        else vm->Tr = selector;
      } else if (m.reg == 4 || m.reg == 5) {         /* VERR / VERW */
        int valid = verify_selector(selector, m.reg == 5);
        flags = (flags & ~ZF) | (valid ? ZF : 0);
      } else {
        fail("DOSVM: invalid 0F 00 operation\r\n");
      }
      return;
    }
    if (extension == 0x20 || extension == 0x22) {
      U8 modrm = fetch8();
      unsigned cr = (modrm >> 3) & 7, reg = modrm & 7;
      U32 value;
      if ((modrm >> 6) != 3 || !dos_read_control(vm, cr, &value)) {
        fail("DOSVM: unsupported control-register operation\r\n");
        return;
      }
      if (extension == 0x20) {
        r32[reg] = value;
        r[reg] = (U16)value;
      } else {
        dos_write_control(vm, cr, r32[reg]);
      }
      return;
    }
    /* Unimplemented 0F opcodes fault as #UD on the emulated 386. Give an
     * installed guest exception handler the original instruction address. */
    if (dos_has_guest_interrupt_handler(6u)) {
      ip = instruction_ip;
      dos_int(6);
    } else {
      KeLog("[dos] unsupported 0F %02x rep=%02x modrm=%02x at %04x:%04x AX=%04x BX=%04x CX=%04x DX=%04x DS:SI=%04x:%04x ES:DI=%04x:%04x steps=%08x\n",
            extension, rep, rb(seg[CS], ip), instruction_cs, instruction_ip,
            r[AX], r[BX], r[CX], r[DX], seg[DS], r[SI], seg[ES], r[DI],
            vm->Steps);
      fail("DOS: unsupported extended instruction\r\n");
    }
    return;
  }
  case 0x06:
    push(seg[ES]);
    return;
  case 0x07:
    seg[ES] = pop();
    return;
  case 0x0e:
    push(seg[CS]);
    return;
  case 0x16:
    push(seg[SS]);
    return;
  case 0x17:
    seg[SS] = pop();
    vm->InterruptShadow = 1;
    return;
  case 0x1e:
    push(seg[DS]);
    return;
  case 0x1f:
    seg[DS] = pop();
    return;
  case 0x68:
    if (operand32)
      push32(fetch32());
    else
      push(fetch16());
    return;
  case 0x6a:
    if (operand32)
      push32((U32)(INT32)(signed char)fetch8());
    else
      push((U16)(signed char)fetch8());
    return;
  case 0x60: {
    U16 old_sp = r[SP];
    if (operand32) {
      U32 old_esp = r32[SP];
      push32(r32[AX]); push32(r32[CX]); push32(r32[DX]); push32(r32[BX]);
      push32(old_esp); push32(r32[BP]); push32(r32[SI]); push32(r32[DI]);
    } else {
      push(r[AX]); push(r[CX]); push(r[DX]); push(r[BX]);
      push(old_sp); push(r[BP]); push(r[SI]); push(r[DI]);
    }
    return;
  }
  case 0x61:
    if (operand32) {
      r32[DI] = pop32(); r32[SI] = pop32(); r32[BP] = pop32();
      (void)pop32(); r32[BX] = pop32(); r32[DX] = pop32();
      r32[CX] = pop32(); r32[AX] = pop32();
      /* POPAD discards the saved ESP slot. Preserve the SP advanced by
       * pop32 rather than restoring its stale pre-instruction mirror. */
      r32[SP] = (r32[SP] & 0xffff0000u) | r[SP];
      for (unsigned i = 0; i < 8; i++) r[i] = (U16)r32[i];
    } else {
      r[DI] = pop(); r[SI] = pop(); r[BP] = pop(); (void)pop();
      r[BX] = pop(); r[DX] = pop(); r[CX] = pop(); r[AX] = pop();
    }
    return;
  case 0x69:
  case 0x6b: {
    MOD m = decode(override, address32);
    INT32 product =
        (INT16)read_rm(m, 1) *
        (op == 0x69 ? (INT16)fetch16() : (INT32)(signed char)fetch8());
    r[m.reg] = (U16)product;
    flags &= ~(CF | OF);
    if (product < -32768 || product > 32767)
      flags |= CF | OF;
    return;
  }
  case 0x8f: {
    MOD m = decode(override, address32);
    if (m.reg) {
      /* 8F /1-/7 are reserved. DOSX probes reserved encodings while
       * selecting its CPU path; let a guest #UD handler inspect the original
       * instruction instead of terminating the whole DOS VM. */
      if (dos_has_guest_interrupt_handler(6u)) {
        ip = instruction_ip;
        dos_int(6);
      }
      return;
    }
    if (operand32) {
      U32 value = pop32();
      if (m.mod == 3) {
        r32[m.rm] = value;
        r[m.rm] = (U16)value;
      } else write32(m.segment, m.off, value);
    } else
      write_rm(m, 1, pop());
    return;
  }
  case 0x84:
  case 0x85: {
    MOD m = decode(override, address32);
    if (op == 0x85 && operand32) {
      U32 a = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
      alu32(4, a, r32[m.reg]);
      return;
    }
    alu(4, read_rm(m, op & 1), op & 1 ? r[m.reg] : get8(m.reg),
        op & 1 ? 16 : 8);
    return;
  }
  case 0x86:
  case 0x87: {
    MOD m = decode(override, address32);
    if (op == 0x87 && operand32) {
      U32 a = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
      U32 b = r32[m.reg];
      if (m.mod == 3) { r32[m.rm] = b; r[m.rm] = (U16)b; }
      else write32(m.segment, m.off, b);
      r32[m.reg] = a;
      r[m.reg] = (U16)a;
      return;
    }
    U16 v = read_rm(m, op & 1), q = op & 1 ? r[m.reg] : get8(m.reg);
    write_rm(m, op & 1, q);
    if (op & 1)
      r[m.reg] = v;
    else
      set8(m.reg, (U8)v);
    return;
  }
  case 0x8c:
  case 0x8e: {
    MOD m = decode(override, address32);
    if (m.reg > 5 || (op == 0x8e && m.reg == CS)) {
      /* Invalid MOV Sreg encodings raise #UD; extenders probe these forms. */
      if (dos_has_guest_interrupt_handler(6u)) {
        ip = instruction_ip;
        dos_int(6);
      } /* No #UD vector is installed yet; ignore this CPU probe encoding. */
      return;
    }
    if (op == 0x8c) {
      write_rm(m, 1, seg[m.reg]);
      if (operand32 && m.mod == 3)
        r32[m.rm] = seg[m.reg];
    } else {
      seg[m.reg] = read_rm(m, 1);
      if (m.reg == SS) vm->InterruptShadow = 1;
    }
    return;
  }
  case 0x8d: {
    MOD m = decode(override, address32);
    if (m.mod == 3) {
      fail("DOSVM: invalid LEA\r\n");
      return;
    }
    if (operand32) r32[m.reg] = m.off;
    r[m.reg] = (U16)m.off;
    return;
  }
  case 0xc4:
  case 0xc5: {
    MOD m = decode(override, address32);
    if (m.mod == 3) {
      /* LES/LDS require a memory operand; register forms raise #UD. DOSX
       * probes the CPU with these encodings, so deliver the guest exception
       * when a real-mode handler is installed. */
      if (dos_has_guest_interrupt_handler(6u)) {
        ip = instruction_ip;
        dos_int(6);
      } else {
        KeLog("[dos] invalid LES/LDS modrm=%02x at %04x:%04x AX=%04x BX=%04x CX=%04x DX=%04x SI=%04x DI=%04x SS:SP=%04x:%04x\n",
              (U8)((m.mod << 6) | (m.reg << 3) | m.rm), instruction_cs,
              instruction_ip, r[AX], r[BX], r[CX], r[DX], r[SI], r[DI],
              seg[SS], r[SP]);
        fail("DOS: invalid far pointer\r\n");
      }
      return;
    }
    r[m.reg] = rw(m.segment, m.off);
    seg[op == 0xc4 ? ES : DS] = rw(m.segment, (U16)(m.off + 2));
    return;
  }
  case 0x90:
    return;
  case 0xdb: {
    MOD m = decode(override, address32);
    /* FENI, FDISI, FNCLEX, FNINIT and the legacy FSETPM are control
     * operations with no externally visible state in this no-FPU VM. */
    if (m.mod == 3 && m.reg == 4 && m.rm <= 4)
      return;
    KeLog("[dos] unsupported x87 DB /%u mod=%u rm=%u at %04x:%04x\n",
          m.reg, m.mod, m.rm, instruction_cs, instruction_ip);
    fail("DOSVM: unsupported x87 instruction\r\n");
    return;
  }
  case 0xdd: {
    MOD m = decode(override, address32);
    if (m.mod != 3 && m.reg == 1) { /* FISTTP m64int. */
      U16 old = (U16)((vm->FpuControl ? vm->FpuControl : 0x037fu) | 0x003fu);
      U16 trunc = (U16)((old & (U16)~0x0c00u) | 0x0c00u);
      U64 raw64;
      __asm__ volatile("fldcw %0" : : "m"(trunc) : "memory");
      __asm__ volatile("fistpll %0" : "=m"(raw64) : : "memory");
      __asm__ volatile("fldcw %0" : : "m"(old) : "memory");
      for (U32 i = 0; i < 8; ++i)
        wb(m.segment, (U16)(m.off + i), (U8)(raw64 >> (i * 8u)));
      return;
    }
    /* DOS4G uses FNSTSW as an FPU-presence/status probe.  The VM exposes a
     * cleared status word because it does not model a physical x87 unit. */
    if (m.mod != 3 && m.reg == 7) {
      ww(m.segment, m.off, 0);
      return;
    }
    KeLog("[dos] unsupported x87 DD /%u mod=%u rm=%u at %04x:%04x\n",
          m.reg, m.mod, m.rm, instruction_cs, instruction_ip);
    fail("DOSVM: unsupported x87 instruction\r\n");
    return;
  }
  case 0xd9: {
    MOD m = decode(override, address32);
    U16 control = current()->FpuControl ? current()->FpuControl : 0x037fu;
    if (m.mod != 3 && m.reg == 5) { /* FLDCW m16 */
      current()->FpuControl = rw(m.segment, m.off);
      return;
    }
    if (m.mod != 3 && m.reg == 7) { /* FNSTCW m16 */
      ww(m.segment, m.off, control);
      return;
    }
    KeLog("[dos] unsupported x87 D9 /%u mod=%u rm=%u at %04x:%04x\n",
          m.reg, m.mod, m.rm, instruction_cs, instruction_ip);
    fail("DOSVM: unsupported x87 instruction\r\n");
    return;
  }
  case 0x9b: /* WAIT has no external coprocessor in this personality. */
    return;
  case 0x27: /* DAA */
  case 0x2f: /* DAS */
  case 0x37: /* AAA */
  case 0x3f: /* AAS */
    r[AX] = decimal_adjust(op, r[AX], &flags);
    return;
  case 0x98:
    r[AX] = (U16)(signed char)r[AX];
    return;
  case 0x99:
    r[DX] = (r[AX] & 0x8000) ? 0xffff : 0;
    return;
  case 0x9a: {
    U32 target = operand32 ? fetch32() : fetch16();
    U16 selector = fetch16();
    if (vm->BootDisk && selector == 0x68beu)
      KeLog("[dos-w95-far-call] from=%04x:%04x to=%04x:%04x sp=%04x op=9a\n",
            instruction_cs, instruction_ip, selector, (U16)target, r[SP]);
    if (target > 0xffffu) {
      fail("DOSVM: far CALL target exceeds real-mode CS limit\r\n");
      return;
    }
    if (operand32) {
      push32(seg[CS]);
      push32(ip);
    } else {
      push(seg[CS]);
      push(ip);
    }
    seg[CS] = selector;
    ip = (U16)target;
    return;
  }
  case 0x9c:
    if (operand32) {
      current()->Eflags = (current()->Eflags & 0xffff0000u) | flags;
      push32(current()->Eflags | 2u);
    } else
      push(flags);
    return;
  case 0x9d:
    /* 386 real mode: POPFD has a 32-bit stack slot, while reserved upper
     * EFLAGS bits remain clear. */
    if (operand32) {
      current()->Eflags = (pop32() & 0x00007fffu) | 2u;
      flags = (U16)current()->Eflags;
    } else
      flags = (pop() & 0x7fffu) | 0x0002u;
    return;
  case 0x9e:
    flags = (flags & ~0xd5u) | (get8(4) & 0xd5u);
    return;
  case 0x9f:
    set8(4, (U8)flags);
    return;
  case 0xa0:
  case 0xa1: {
    U16 o = fetch16();
    U16 s = seg[override >= 0 ? override : DS];
    if ((op & 1) && operand32) {
      r32[AX] = read32(s, o);
      r[AX] = (U16)r32[AX];
    } else if (op & 1)
      r[AX] = rw(s, o);
    else
      set8(0, rb(s, o));
    return;
  }
  case 0xa2:
  case 0xa3: {
    U16 o = fetch16();
    U16 s = seg[override >= 0 ? override : DS];
    if ((op & 1) && operand32)
      write32(s, o, r32[AX]);
    else if (op & 1)
      ww(s, o, r[AX]);
    else
      wb(s, o, (U8)r[AX]);
    return;
  }
  case 0xa8:
    alu(4, get8(0), fetch8(), 8);
    return;
  case 0xa9:
    if (operand32) alu32(4, r32[AX], fetch32());
    else alu(4, r[AX], fetch16(), 16);
    return;
  case 0xc2: {
    U16 n = fetch16();
    U32 target = operand32 ? pop32() : pop();
    if (target > 0xffffu) {
      fail("DOSVM: RET target exceeds real-mode CS limit\r\n");
      return;
    }
    ip = (U16)target;
    r[SP] = (U16)(r[SP] + n);
    return;
  }
  case 0xc3: {
    U32 target = operand32 ? pop32() : pop();
    if (target > 0xffffu) {
      fail("DOSVM: RET target exceeds real-mode CS limit\r\n");
      return;
    }
    ip = (U16)target;
    return;
  }
  case 0xca: {
    U16 n = fetch16();
    U32 target = operand32 ? pop32() : pop();
    U32 selector = operand32 ? pop32() : pop();
    if (vm->BootDisk && !vm->ProtectedMode && selector == 0xd352u) {
      U16 frame_sp = (U16)(r[SP] - (operand32 ? 8u : 4u));
      U32 source = ((U32)instruction_cs << 4) + instruction_ip;
      KeLog("[dos-w95-retf-d352] from=%04x:%04x n=%04x op32=%u target=%08x selector=%08x frame=%04x:%04x words=%04x:%04x:%04x:%04x code=%02x%02x%02x%02x%02x%02x%02x%02x AX=%04x BX=%04x CX=%04x DX=%04x DS:ES=%04x:%04x\n",
            instruction_cs, instruction_ip, n, operand32, target, selector,
            seg[SS], frame_sp,
            rw(seg[SS], frame_sp), rw(seg[SS], (U16)(frame_sp + 2u)),
            rw(seg[SS], (U16)(frame_sp + 4u)), rw(seg[SS], (U16)(frame_sp + 6u)),
            source < MEM_SIZE ? vm->Memory[source] : 0,
            source + 1u < MEM_SIZE ? vm->Memory[source + 1u] : 0,
            source + 2u < MEM_SIZE ? vm->Memory[source + 2u] : 0,
            source + 3u < MEM_SIZE ? vm->Memory[source + 3u] : 0,
            source + 4u < MEM_SIZE ? vm->Memory[source + 4u] : 0,
            source + 5u < MEM_SIZE ? vm->Memory[source + 5u] : 0,
            source + 6u < MEM_SIZE ? vm->Memory[source + 6u] : 0,
            source + 7u < MEM_SIZE ? vm->Memory[source + 7u] : 0,
            vm->Registers[AX], vm->Registers[BX], vm->Registers[CX],
            vm->Registers[DX], vm->Segments[DS], vm->Segments[ES]);
    }
    if (vm->BootDisk && selector == 0x68beu)
      KeLog("[dos-w95-far-ret] from=%04x:%04x to=%04x:%04x sp=%04x op=ca\n",
            instruction_cs, instruction_ip, (U16)selector, (U16)target,
            (U16)(r[SP] - (operand32 ? 8u : 4u)));
    if (target > 0xffffu) {
      fail("DOSVM: RETF target exceeds real-mode CS limit\r\n");
      return;
    }
    ip = (U16)target;
    seg[CS] = (U16)selector;
    r[SP] = (U16)(r[SP] + n);
    return;
  }
  case 0xcb: {
    U32 target = operand32 ? pop32() : pop();
    U32 selector = operand32 ? pop32() : pop();
    if (vm->BootDisk && selector == 0x68beu)
      KeLog("[dos-w95-far-ret] from=%04x:%04x to=%04x:%04x sp=%04x op=cb\n",
            instruction_cs, instruction_ip, (U16)selector, (U16)target,
            (U16)(r[SP] - (operand32 ? 8u : 4u)));
    if (target > 0xffffu) {
      fail("DOSVM: RETF target exceeds real-mode CS limit\r\n");
      return;
    }
    ip = (U16)target;
    seg[CS] = (U16)selector;
    return;
  }
  case 0xc6:
  case 0xc7: {
    MOD m = decode(override, address32);
    if (m.reg) {
      /* C6/C7 reserve ModRM.reg=0; DOS extenders use the invalid form when
       * probing the processor and expect the #UD handler to decide. */
      if (dos_has_guest_interrupt_handler(6u)) {
        ip = instruction_ip;
        dos_int(6);
      }
      return;
    }
    if (op == 0xc7 && operand32) {
      U32 immediate = fetch32();
      if (m.mod == 3) {
        r32[m.rm] = immediate;
        r[m.rm] = (U16)immediate;
      } else write32(m.segment, m.off, immediate);
    } else
      write_rm(m, op & 1, op & 1 ? fetch16() : fetch8());
    return;
  }
  case 0xc8: {
    U16 size = fetch16();
    U8 nesting = fetch8() & 31;
    U16 old = r[BP];
    push(old);
    U16 frame = r[SP];
    for (U8 i = 1; i < nesting; i++) {
      old -= 2;
      push(rw(seg[SS], old));
    }
    if (nesting)
      push(frame);
    r[BP] = frame;
    r[SP] -= size;
    return;
  }
  case 0xc9:
    r[SP] = r[BP];
    r[BP] = pop();
    return;
  case 0xcd:
    {
      U8 vector = fetch8();
      U16 int_cs = seg[CS], int_ip = (U16)ip;
      U16 api_ax = r[AX], api_bx = r[BX], api_cx = r[CX], api_dx = r[DX];
      U8 api_ah = (U8)(api_ax >> 8);
      BOOLEAN api_trace = vm->BootDisk && vector == 0x21u &&
          (api_ah == 0x3du || api_ah == 0x3fu || api_ah == 0x42u ||
           api_ah == 0x44u || api_ah == 0x48u || api_ah == 0x49u ||
           api_ah == 0x4au || api_ah == 0x4bu || api_ah == 0x4cu ||
           api_ah == 0x67u);
      if (api_trace) {
        static U32 int21_api_trace;
        if (int21_api_trace++ < 800u) {
          KeLog("[dos-w95-api-enter] #%u AH=%02x AX=%04x BX=%04x CX=%04x DX=%04x DS:DX=%04x:%04x at=%04x:%04x path=",
                int21_api_trace, api_ah, api_ax, api_bx, api_cx, api_dx,
                seg[DS], api_dx, int_cs, int_ip);
          if (api_ah == 0x3du || api_ah == 0x4bu) {
            for (U32 i = 0; i < 80u; i++) {
              U8 ch = rb(seg[DS], (U16)(api_dx + i));
              if (!ch) break;
              KeLog("%c", ch >= 32u && ch < 127u ? ch : '.');
            }
          }
          KeLog("\n");
        }
      }
      /* The Windows swap file is created and grown through INT 21h from the
       * V86 system VM, not through the host file bridge.  Trace only paths
       * that contain SWP so the boot log stays readable. */
      if (vm->BootDisk && vector == 0x21u &&
          (api_ah == 0x3cu || api_ah == 0x3du || api_ah == 0x40u ||
           api_ah == 0x42u)) {
        BOOLEAN swp = FALSE;
        char swp_path[80];
        swp_path[0] = 0;
        if (api_ah == 0x3cu || api_ah == 0x3du) {
          for (U32 i = 0; i < sizeof(swp_path) - 1u; i++) {
            U8 ch = rb(seg[DS], (U16)(api_dx + i));
            swp_path[i] = ch >= 32u && ch < 127u ? (char)ch : 0;
            if (!ch) break;
          }
          swp_path[sizeof(swp_path) - 1u] = 0;
          for (const char *p = swp_path; *p; p++)
            if ((p[0] == 'S' || p[0] == 's') &&
                (p[1] == 'W' || p[1] == 'w') &&
                (p[2] == 'P' || p[2] == 'p')) swp = TRUE;
        } else if (api_bx < DOS_MAX_HANDLES && files[api_bx]) {
          const char *p = files[api_bx]->Path;
          for (; *p; p++)
            if ((p[0] == 'S' || p[0] == 's') &&
                (p[1] == 'W' || p[1] == 'w') &&
                (p[2] == 'P' || p[2] == 'p')) swp = TRUE;
        }
        if (swp) {
          static U32 swp_api_logs;
          if (swp_api_logs++ < 256u)
            KeLog("[dos-w95-swp-api] #%u AH=%02x BX=%04x CX=%04x DX=%04x path=%s at=%04x:%04x\n",
                  swp_api_logs, api_ah, api_bx, api_cx, api_dx, swp_path,
                  int_cs, int_ip);
        }
      }
      if (vm->BootDisk && vector == 0x21u) {
        static U32 int21_trace;
        if (int21_trace++ < 48u)
          KeLog("[dos-w95-int21-enter] #%u at=%04x:%04x AX=%04x BX=%04x CX=%04x DS:DX=%04x:%04x data=%02x %02x %02x %02x %02x %02x %02x %02x SS:SP=%04x:%04x ivt=%04x:%04x stack=%04x:%04x:%04x\n",
                int21_trace, int_cs, int_ip, r[AX], r[BX], r[CX],
                seg[DS], r[DX], rb(seg[DS], r[DX]), rb(seg[DS], (U16)(r[DX] + 1u)),
                rb(seg[DS], (U16)(r[DX] + 2u)), rb(seg[DS], (U16)(r[DX] + 3u)),
                rb(seg[DS], (U16)(r[DX] + 4u)), rb(seg[DS], (U16)(r[DX] + 5u)),
                rb(seg[DS], (U16)(r[DX] + 6u)), rb(seg[DS], (U16)(r[DX] + 7u)),
                seg[SS], r[SP], rw(0, 0x84u), rw(0, 0x86u),
                rw(seg[SS], r[SP]), rw(seg[SS], (U16)(r[SP] + 2u)),
                rw(seg[SS], (U16)(r[SP] + 4u)));
      }
      if (vm->BootDisk && vector == 0x21u && int_cs == 0x1004u && int_ip == 0x0052u) {
        static U32 psp_int21_logs;
        if (psp_int21_logs++ < 12u)
          KeLog("[dos-w95-psp-int21] #%u AX=%04x DS:DX=%04x:%04x SS:SP=%04x:%04x ret=%04x:%04x\n",
                psp_int21_logs, r[AX], seg[DS], r[DX], seg[SS], r[SP],
                rw(seg[SS], r[SP]), rw(seg[SS], (U16)(r[SP] + 2u)));
      }
      if (vector == 0x20u && vm->BootDisk) {
        U16 service = rw(seg[CS], ip);
        U16 device = rw(seg[CS], (U16)(ip + 2u));
        if (device == 0x0015u) { /* DOSMGR VxD API: INT 20h service stub */
          ip = (U16)(ip + 4u);
          static U32 dosmgr_service_logs;
          if (dosmgr_service_logs++ < 24u)
            KeLog("[dos-w95-dosmgr-service] service=%04x vm=%04x DS:DX=%04x:%04x AX=%04x\n",
                  service, r[CX], seg[DS], r[DX], r[AX]);
          switch (service) {
          case 0x0000u: /* Get DOSMGR version. */
            r[AX] = 0x0400u;
            return;
          case 0x0001u: /* Set exec VM data. */
            vm->DosExecVm = r[CX];
            vm->DosExecDataSegment = seg[DS];
            vm->DosExecDataOffset = r[DX];
            return;
          case 0x0004u: /* Get InDOS byte pointer. */
            seg[ES] = DOS_SYSTEM_DATA_SEGMENT;
            r[DI] = (U16)(DOS_SDA_OFFSET + 1u);
            return;
          default:
            return;
          }
        }
      }
      if (vector == 0x2f && r[AX] == 0x5658 && r[BX] == 0x5842) {
        U32 linear = ((U32)seg[ES] << 4) + r[DI];
        if (linear <= DOS_REAL_MEMORY_SIZE - DOS_X_PACKET_SIZE) DosXAgent(vm, vm->Memory + linear);
        return;
      }
      /* The raw-boot DOS image installs its own INT 2Fh chain, which has no
       * XMS driver.  WIN.COM's startup check requires INT 2Fh AX=4300h to
       * report an installed driver and AX=4310h to return its entry point.
       * Answer those two multiplex functions from the built-in XMS shim
       * before chaining, and keep the far-call bridge at F000:0600 on the
       * host implementation as well. */
      if (vector == 0x2fu && r[AX] == 0x4300u) {
        set8(0, 0x80u);
        flags &= ~CF;
        return;
      }
      if (vector == 0x2fu && r[AX] == 0x4310u) {
        seg[ES] = 0xf000u;
        r[BX] = 0x0600u;
        flags &= ~CF;
        return;
      }
      if (vector == 0x2fu && seg[CS] == 0xf000u && int_ip == 0x0607u) {
        DosXmsCall(vm);
        return;
      }
      /* INT 2Fh is a DOS multiplex chain. The installed DOS handler and any
       * TSR handlers chained behind it must run as guest code so DOS 7
       * services used by WIN.COM reach their previous handler. */
      if (vm->BootDisk && vector == 0x2fu) {
        static U32 w95_int2f_entry_logs;
        if (w95_int2f_entry_logs++ < 128u) {
          U16 ivt_ip = rw(0, 0x2fu * 4u);
          U16 ivt_cs = rw(0, 0x2fu * 4u + 2u);
          KeLog("[dos-w95-int2f-entry] #%u AX=%04x BX=%04x DS:DX=%04x:%04x ES:DI=%04x:%04x at=%04x:%04x ivt=%04x:%04x guest=%u\n",
                w95_int2f_entry_logs, r[AX], r[BX], seg[DS], r[DX], seg[ES],
                r[DI], int_cs, (U16)(int_ip - 2u), ivt_cs, ivt_ip,
                (unsigned)dos_has_guest_interrupt_handler(vector));
        }
      }
      if (vector == 0x2fu && dos_has_guest_interrupt_handler(vector)) {
        U16 handler_ip = rw(0, (U16)(vector * 4u));
        U16 handler_cs = rw(0, (U16)(vector * 4u + 2u));
        if (vm->BootDisk && r[AX] == 0x160eu) {
          static U32 w95_160e_chain_logs;
          if (w95_160e_chain_logs++ < 8u)
            KeLog("[dos-w95-160e-chain] #%u BL=%02x from=%04x:%04x handler=%04x:%04x flags=%04x ss:sp=%04x:%04x bytes=%02x %02x %02x %02x\n",
                  w95_160e_chain_logs, (U8)r[BX], int_cs, (U16)(int_ip - 2u),
                  handler_cs, handler_ip, flags, seg[SS], r[SP],
                  rb(handler_cs, handler_ip), rb(handler_cs, (U16)(handler_ip + 1u)),
                  rb(handler_cs, (U16)(handler_ip + 2u)), rb(handler_cs, (U16)(handler_ip + 3u)));
          if (w95_160e_chain_logs == 1u &&
              rb(handler_cs, handler_ip) == 0xeau) {
            U16 target_ip = rw(handler_cs, (U16)(handler_ip + 1u));
            U16 target_cs = rw(handler_cs, (U16)(handler_ip + 3u));
            U16 next_ip = rw(target_cs, 0x0f92u);
            U16 next_cs = rw(target_cs, 0x0f94u);
            KeLog("[dos-w95-160e-target] %04x:%04x next=%04x:%04x bytes=",
                  target_cs, target_ip, next_cs, next_ip);
            for (U32 i = 0; i < 32u; ++i)
              KeLog("%02x%s", rb(target_cs, (U16)(target_ip + i)),
                    i == 31u ? "\n" : " ");
            KeLog("[dos-w95-160e-next] %04x:%04x bytes=", next_cs, next_ip);
            for (U32 i = 0; i < 24u; ++i)
              KeLog("%02x%s", rb(next_cs, (U16)(next_ip + i)),
                    i == 23u ? "\n" : " ");
          }
        }
        push(flags);
        push(seg[CS]);
        push((U16)ip);
        flags &= (U16)~0x0300u; /* clear IF and TF on interrupt entry */
        vm->Eflags = (vm->Eflags & 0xffff0000u) | flags;
        seg[CS] = handler_cs;
        ip = handler_ip;
        return;
      }
      /* The default INT 31 vector is our DPMI entry. Once a DOS extender or
       * client installs its own real-mode handler, preserve normal IVT
       * dispatch so private INT 31 services reach that handler. */
      if (vector == 0x31 &&
          rw(0, 0x31u * 4u) == DOS_BUILTIN_OFFSET(0x31) &&
          rw(0, 0x31u * 4u + 2u) == DOS_BUILTIN_SEGMENT) {
        KeLog("[dos] real INT 31h AX=%04x at %04x:%04x SS:SP=%04x:%04x\n",
              r[AX], seg[CS], ip, seg[SS], r[SP]);
        dpmi_interrupt();
      } else {
        dos_int(vector);
        if (api_trace) {
          static U32 int21_api_return_trace;
          if (int21_api_return_trace++ < 800u)
            KeLog("[dos-w95-api-dispatch] #%u AH=%02x in=%04x/%04x/%04x/%04x state=%04x/%04x/%04x/%04x flags=%04x at=%04x:%04x\n",
                  int21_api_return_trace, api_ah, api_ax, api_bx, api_cx,
                  api_dx, r[AX], r[BX], r[CX], r[DX], flags, int_cs, int_ip);
        }
        if (vm->BootDisk && vector == 0x21u) {
          static U32 int21_returns;
          if (int21_returns++ < 48u)
            KeLog("[dos-w95-int21-return] #%u from=%04x:%04x now=%04x:%04x AX=%04x DS:ES=%04x:%04x SS:SP=%04x:%04x\n",
                  int21_returns, int_cs, int_ip, seg[CS], (U16)ip, r[AX],
                  seg[DS], seg[ES], seg[SS], r[SP]);
        }
        if (vm->BootDisk && vector == 0x21u && int_cs == 0x1004u && int_ip == 0x0052u) {
          static U32 psp_int21_returns;
          if (psp_int21_returns++ < 12u)
            KeLog("[dos-w95-psp-int21-return] #%u now=%04x:%04x AX=%04x DS:ES=%04x:%04x SS:SP=%04x:%04x\n",
                  psp_int21_returns, seg[CS], (U16)ip, r[AX], seg[DS], seg[ES],
                  seg[SS], r[SP]);
        }
      }
    }
    return;
  case 0xcf:
    if (operand32) {
      U32 target = pop32();
      U32 selector = pop32();
      U32 new_flags = pop32();
      if (vm->BootDisk && selector == 0x68beu)
        KeLog("[dos-w95-iret] from=%04x:%04x to=%04x:%04x sp=%04x op=cf32\n",
              instruction_cs, instruction_ip, (U16)selector, (U16)target, r[SP]);
      if (target > 0xffffu) {
        fail("DOSVM: IRETD target exceeds real-mode CS limit\r\n");
        return;
      }
      ip = (U16)target;
      seg[CS] = (U16)selector;
      current()->Eflags = (new_flags & 0x003f7fd7u) | 2u;
      flags = (U16)current()->Eflags;
    } else {
      U16 return_ip = pop();
      U16 return_cs = pop();
      U16 return_flags = pop();
      if (vm->BootDisk && (!return_cs || return_cs == 0xffffu)) {
        static U32 bad_real_iret_logs;
        if (bad_real_iret_logs++ < 32u)
          KeLog("[dos-w95-bad-real-iret] step=%08x from=%04x:%04x stack=%04x:%04x frame=%04x:%04x flags=%04x nextsp=%04x bytes=%02x%02x%02x%02x\n",
                vm->Steps, instruction_cs, instruction_ip, seg[SS],
                (U16)(r[SP] - 6u), return_cs, return_ip, return_flags, r[SP],
                rb(seg[SS], (U16)(r[SP] - 6u)),
                rb(seg[SS], (U16)(r[SP] - 5u)),
                rb(seg[SS], (U16)(r[SP] - 4u)),
                rb(seg[SS], (U16)(r[SP] - 3u)));
      }
      if (vm->BootDisk && return_cs == 0x68beu)
        KeLog("[dos-w95-iret] from=%04x:%04x to=%04x:%04x sp=%04x op=cf\n",
              instruction_cs, instruction_ip, return_cs, return_ip, r[SP]);
      ip = return_ip;
      seg[CS] = return_cs;
      flags = (return_flags & 0x7fffu) | 0x0002u;
      current()->Eflags = (current()->Eflags & 0xffff0000u) | flags;
    }
    return;
  case 0xcc:
    /* A DOS program may use INT3 as an optional debugger probe. */
    if (rw(0, 12) || rw(0, 14)) dos_int(3);
    return;
  case 0xce: /* INTO: interrupt on overflow. */
    if (flags & OF) dos_int(4);
    return;
  case 0xf1: /* ICEBP / INT1: deliver a guest debug trap if installed. */
    if (rw(0, 4u) || rw(0, 6u)) dos_int(1);
    return;
  case 0xf4: /* HLT: let the host scheduler advance virtual interrupt time. */
    if (flags & 0x0200u) KeYield();
    return;
  case 0xe4: case 0xe5: case 0xec: case 0xed: {
    U16 port = (op == 0xe4 || op == 0xe5) ? fetch8() : r[DX];
    unsigned io_width = (op == 0xe4 || op == 0xec) ? 8u :
                        (operand32 ? 32u : 16u);
    U32 value = DosPortIn(current(), port, io_width);
    if (io_width == 8) set8(0, (U8)value);
    else if (io_width == 16) r[AX] = (U16)value;
    else { r32[AX] = value; r[AX] = (U16)value; }
    return;
  }
  case 0xe6: case 0xe7: case 0xee: case 0xef: {
    U16 port = (op == 0xe6 || op == 0xe7) ? fetch8() : r[DX];
    unsigned io_width = (op == 0xe6 || op == 0xee) ? 8u :
                        (operand32 ? 32u : 16u);
    U32 value = io_width == 8 ? get8(0) :
                io_width == 16 ? r[AX] : r32[AX];
    DosPortOut(current(), port, value, io_width);
    return;
  }
  case 0xe0:
  case 0xe1:
  case 0xe2:
  case 0xe3: {
    signed char d = (signed char)fetch8();
    BOOLEAN take;
    if (op == 0xe3)
      take = r[CX] == 0;
    else {
      r[CX]--;
      take = r[CX] != 0 &&
             (op == 0xe2 || (op == 0xe1 ? !!(flags & ZF) : !(flags & ZF)));
    }
    if (take)
      ip += d;
    return;
  }
  case 0xe8: {
    if (operand32) {
      INT32 displacement = (INT32)fetch32();
      INT64 target = (INT64)ip + displacement;
      if (target < 0 || target > 0xffff) {
        fail("DOSVM: 32-bit CALL target exceeds real-mode CS limit\r\n");
        return;
      }
      push32(ip);
      ip = (U16)target;
    } else {
      U16 displacement = fetch16();
      push(ip);
      ip = (U16)(ip + displacement);
    }
    return;
  }
  case 0xe9:
    if (operand32) {
      INT32 displacement = (INT32)fetch32();
      INT64 target = (INT64)ip + displacement;
      if (target < 0 || target > 0xffff) {
        fail("DOSVM: 32-bit JMP target exceeds real-mode CS limit\r\n");
        return;
      }
      ip = (U16)target;
    } else {
      U16 displacement = fetch16();
      ip = (U16)(ip + displacement);
    }
    return;
  case 0xeb: {
    signed char displacement = (signed char)fetch8();
    ip = (U16)(ip + displacement);
    return;
  }
  case 0xd0:
  case 0xd1:
  case 0xd2:
  case 0xd3: {
    MOD m = decode(override, address32);
    int wide = op & 1;
    U8 count = op & 2 ? get8(1) : 1;
    if (wide && operand32) {
      U32 value = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
      current()->Eflags = (current()->Eflags & 0xffff0000u) | flags;
      value = pm_shift(current(), m.reg, value, count, 32u);
      if (m.mod == 3) { r32[m.rm] = value; r[m.rm] = (U16)value; }
      else write32(m.segment, m.off, value);
      return;
    }
    write_rm(m, wide, shift_value(m.reg, read_rm(m, wide), count, wide));
    return;
  }
  case 0xd6: /* SALC: undocumented 8086 instruction used by DOSX. */
    set8(0, (flags & CF) ? 0xffu : 0x00u);
    return;
  case 0xd7: {
    U16 source = seg[override >= 0 ? override : DS];
    set8(0, rb(source, (U16)(r[BX] + get8(0))));
    return;
  }
  case 0xd4: /* AAM imm8 */
  case 0xd5: { /* AAD imm8 */
    U8 radix = fetch8();
    U8 al = get8(0);
    if (op == 0xd4) {
      if (!radix) {
        if (dos_has_guest_interrupt_handler(0)) {
          ip = instruction_ip;
          dos_int(0);
        } else {
          /* With no guest INT 0 handler, keep a malformed legacy divide from
           * killing the entire DOS VM. The quotient/remainder are undefined. */
          set8(0, 0);
          set8(4, 0);
          flags &= ~(CF | OF);
        }
        return;
      }
      set8(4, (U8)(al / radix));
      al = (U8)(al % radix);
      set8(0, al);
    } else {
      al = (U8)((U16)get8(4) * radix + al);
      set8(0, al);
      set8(4, 0);
    }
    flags &= ~(SF | ZF | 4u);
    if (!al) flags |= ZF;
    if (al & 0x80u) flags |= SF;
    if (parity(al)) flags |= 4u;
    return;
  }
  case 0xc0:
  case 0xc1: {
    MOD m = decode(override, address32);
    int wide = op & 1;
    U8 count = fetch8();
    if (wide && operand32) {
      U32 value = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
      current()->Eflags = (current()->Eflags & 0xffff0000u) | flags;
      value = pm_shift(current(), m.reg, value, count, 32u);
      if (m.mod == 3) { r32[m.rm] = value; r[m.rm] = (U16)value; }
      else write32(m.segment, m.off, value);
      return;
    }
    write_rm(m, wide, shift_value(m.reg, read_rm(m, wide), count, wide));
    return;
  }
  case 0xf6:
  case 0xf7: {
    MOD m = decode(override, address32);
    int wide = op & 1;
    if (wide && operand32) {
      U32 value = m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off);
      if (m.reg <= 3u) {
        if (m.reg <= 1u) { (void)alu32(4, value, fetch32()); return; }
        U32 result = m.reg == 2u ? ~value : alu32(5, 0, value);
        if (m.mod == 3) { r32[m.rm] = result; r[m.rm] = (U16)result; }
        else write32(m.segment, m.off, result);
        return;
      }
      if (m.reg == 4u || m.reg == 5u) {
        U64 product = m.reg == 4u ? (U64)r32[AX] * value
            : (U64)((INT64)(INT32)r32[AX] * (INT32)value);
        r32[AX] = (U32)product;
        r32[DX] = (U32)(product >> 32);
        U32 expected_high = m.reg == 5u && (r32[AX] & 0x80000000u)
            ? 0xffffffffu : 0;
        flags = (flags & ~(CF | OF)) |
            (r32[DX] != expected_high ? CF | OF : 0);
      } else {
        U64 dividend32 = ((U64)r32[DX] << 32) | r32[AX];
        BOOLEAN divide_error = !value;
        U32 quotient32 = 0, remainder32 = 0;
        if (!divide_error && m.reg == 6u) {
          U64 result = dividend32 / value;
          divide_error = result > 0xffffffffu;
          quotient32 = (U32)result;
          remainder32 = (U32)(dividend32 % value);
        } else if (!divide_error) {
          INT64 signed_value = (INT64)dividend32;
          INT64 divisor32 = (INT32)value;
          divide_error = dividend32 == 0x8000000000000000ull && divisor32 == -1;
          if (!divide_error) {
            INT64 result = signed_value / divisor32;
            divide_error = result < -2147483648ll || result > 2147483647ll;
            quotient32 = (U32)result;
            remainder32 = (U32)(signed_value % divisor32);
          }
        }
        if (divide_error) {
          ip = instruction_ip;
          if (dos_has_guest_interrupt_handler(0)) dos_int(0);
          else fail("DOSVM: 32-bit divide error\r\n");
          return;
        }
        r32[AX] = quotient32; r32[DX] = remainder32;
      }
      r[AX] = (U16)r32[AX]; r[DX] = (U16)r32[DX];
      return;
    }
    U16 v = read_rm(m, wide);
    U32 dividend, quotient;
    /* Several 16-bit programs use the 8086-compatible undocumented /1 alias
     * of TEST. Treat it like /0 (the immediate TEST operation) instead of
     * aborting the DOS VM. */
    if (m.reg == 0 || m.reg == 1) {
      alu(4, v, wide ? fetch16() : fetch8(), wide ? 16 : 8);
      return;
    }
    if (m.reg == 2) {
      write_rm(m, wide, ~v);
      return;
    }
    if (m.reg == 3) {
      write_rm(m, wide, alu(5, 0, v, wide ? 16 : 8));
      return;
    }
    if (m.reg == 4 || m.reg == 5) {
      if (wide) {
        INT32 product = m.reg == 4 ? (INT32)((U32)r[AX] * v)
                                   : (INT32)((INT16)r[AX] * (INT16)v);
        r[AX] = (U16)product;
        r[DX] = (U16)(product >> 16);
        flags &= ~(CF | OF);
        if (m.reg == 4 ? r[DX] != 0 : r[DX] != (r[AX] & 0x8000 ? 0xffff : 0))
          flags |= CF | OF;
      } else {
        INT16 product = m.reg == 4
                            ? (U16)((U8)r[AX] * (U8)v)
                            : (INT16)((signed char)r[AX] * (signed char)v);
        r[AX] = (U16)product;
        flags &= ~(CF | OF);
        if (m.reg == 4 ? (r[AX] >> 8) != 0
                       : (INT16)(signed char)r[AX] != product)
          flags |= CF | OF;
      }
      return;
    }
    if (m.reg == 6 || m.reg == 7) {
      if (!v) {
        if (dos_has_guest_interrupt_handler(0)) {
          ip = instruction_ip;
          dos_int(0);
        } else {
          r[AX] = 0;
          r[DX] = 0;
          flags &= ~(CF | OF);
        }
        return;
      }
      dividend = wide ? ((U32)r[DX] << 16) | r[AX] : r[AX];
      if (m.reg == 6) {
        quotient = dividend / v;
        if (quotient > (wide ? 0xffffu : 0xffu)) {
          if (dos_has_guest_interrupt_handler(0)) {
            ip = instruction_ip;
            dos_int(0);
          } else {
            r[AX] = 0;
            r[DX] = 0;
            flags &= ~(CF | OF);
          }
          return;
        }
        if (wide) {
          r[AX] = (U16)quotient;
          r[DX] = (U16)(dividend % v);
        } else
          r[AX] = (U16)((dividend % v) << 8) | quotient;
      } else {
        INT32 signed_dividend = wide ? (INT32)dividend : (INT16)dividend;
        INT32 divisor = wide ? (INT16)v : (signed char)v;
        if (signed_dividend == (INT32)0x80000000u && divisor == -1) {
          if (dos_has_guest_interrupt_handler(0)) {
            ip = instruction_ip;
            dos_int(0);
          } else {
            r[AX] = 0;
            r[DX] = 0;
            flags &= ~(CF | OF);
          }
          return;
        }
        INT32 q = signed_dividend / divisor;
        if (q < (wide ? -32768 : -128) || q > (wide ? 32767 : 127)) {
          if (dos_has_guest_interrupt_handler(0)) {
            ip = instruction_ip;
            dos_int(0);
          } else {
            r[AX] = 0;
            r[DX] = 0;
            flags &= ~(CF | OF);
          }
          return;
        }
        if (wide) {
          r[AX] = (U16)q;
          r[DX] = (U16)(signed_dividend % divisor);
        } else
          r[AX] = (U16)((U8)(signed_dividend % divisor) << 8) | (U8)q;
      }
      return;
    }
    fail("DOS: unsupported F6/F7 group\r\n");
    return;
  }
  case 0xea: {
    U32 target = operand32 ? fetch32() : fetch16();
    U16 selector = fetch16();
    if (vm->BootDisk && selector == 0x68beu)
      KeLog("[dos-w95-far-jmp] from=%04x:%04x to=%04x:%04x sp=%04x op=ea\n",
            instruction_cs, instruction_ip, selector, (U16)target, r[SP]);
    if (target > 0xffffu) {
      fail("DOSVM: far JMP target exceeds real-mode CS limit\r\n");
      return;
    }
    seg[CS] = selector;
    ip = (U16)target;
    return;
  }
  case 0xf8:
    flags &= ~CF;
    return;
  case 0xf9:
    flags |= CF;
    return;
  case 0xf5:
    flags ^= CF;
    return;
  case 0xfc:
    flags &= ~DF;
    return;
  case 0xfd:
    flags |= DF;
    return;
  case 0xfa:
    flags &= ~0x200u;
    return;
  case 0xfb:
    flags |= 0x200u;
    return;
  case 0xfe:
  case 0xff: {
    MOD m = decode(override, address32);
    U16 cf = flags & CF;

    /* FE is the byte-sized INC/DEC group and only /0 and /1 are defined. */
    if (op == 0xfe) {
      if (m.reg > 1) {
        /* Reserved group selectors raise #UD; DOS extenders install a guest
         * handler while probing CPU behavior. On older 8086-compatible
         * clients without one, preserve their historical undefined no-op. */
        if (dos_has_guest_interrupt_handler(6u)) dos_int(6);
        return;
      }
      U16 value = read_rm(m, 0);
      U16 result = alu(m.reg ? 5u : 0u, value, 1, 8);
      flags = (flags & ~CF) | cf;
      write_rm(m, 0, result);
      return;
    }

    /* FF uses the current operand size.  Windows 1.x mixes 16-bit code with
     * 32-bit operand-size overrides for indirect calls, jumps and stack
     * arguments, so truncating these operands to a word corrupts control flow. */
    U32 value = operand32
                    ? (m.mod == 3 ? r32[m.rm] : read32(m.segment, m.off))
                    : read_rm(m, 1);
    switch (m.reg) {
    case 0: /* INC r/m16|32 */
    case 1: { /* DEC r/m16|32 */
      if (operand32) {
        U32 result = alu32(m.reg ? 5u : 0u, value, 1u);
        flags = (flags & ~CF) | cf;
        if (m.mod == 3) {
          r32[m.rm] = result;
          r[m.rm] = (U16)result;
        } else write32(m.segment, m.off, result);
      } else {
        U16 result = alu(m.reg ? 5u : 0u, (U16)value, 1, 16);
        flags = (flags & ~CF) | cf;
        write_rm(m, 1, result);
      }
      return;
    }
    case 2: { /* near indirect CALL */
      if (value > 0xffffu) {
        fail("DOSVM: 32-bit near CALL target exceeds real-mode CS limit\r\n");
        return;
      }
      if (operand32) push32(ip); else push(ip);
      ip = (U16)value;
      return;
    }
    case 3: /* far indirect CALL m16:16|32 */
    case 5: { /* far indirect JMP m16:16|32 */
      if (m.mod == 3) {
        /* Invalid FF register encodings raise #UD on x86. DOSX probes these
         * encodings during CPU detection; dispatch a guest handler if set. */
        if (dos_has_guest_interrupt_handler(6u)) dos_int(6);
        return;
      }
      U16 target_segment = rw(m.segment, (U16)(m.off + (operand32 ? 4u : 2u)));
      if (operand32 && value > 0xffffu) {
        fail("DOSVM: 32-bit far target exceeds real-mode CS limit\r\n");
        return;
      }
      if (m.reg == 3) {
        if (vm->BootDisk && instruction_cs == 0x1014u &&
            instruction_ip == 0x0580u) {
          static U32 vmm32_dos_far_calls;
          if (vmm32_dos_far_calls++ < 8u)
            KeLog("[dos-w95-vmm32-dos-call] #%u at=%04x:%04x ptr=%04x:%04x bytes=%02x%02x%02x%02x before=%04x:%04x SS:SP=%04x:%04x\n",
                  vmm32_dos_far_calls, instruction_cs, instruction_ip,
                  target_segment, (U16)value, rb(m.segment, m.off),
                  rb(m.segment, (U16)(m.off + 1u)),
                  rb(m.segment, (U16)(m.off + 2u)),
                  rb(m.segment, (U16)(m.off + 3u)), seg[CS], (U16)ip,
                  seg[SS], r[SP]);
          if (vmm32_dos_far_calls <= 8u)
            KeLog("[dos-w95-vmm32-dos-stub] target=%04x:%04x bytes=%02x%02x%02x%02x psp=%04x:%02x%02x%02x\n",
                  target_segment, (U16)value, rb(target_segment, (U16)value),
                  rb(target_segment, (U16)(value + 1u)),
                  rb(target_segment, (U16)(value + 2u)),
                  rb(target_segment, (U16)(value + 3u)), 0x1004u,
                  rb(0x1004u, 0x50u), rb(0x1004u, 0x51u), rb(0x1004u, 0x52u));
        }
        if (vm->BootDisk && target_segment == 0x68beu)
          KeLog("[dos-w95-ff-call] from=%04x:%04x to=%04x:%04x ptr=%04x:%04x sp=%04x\n",
                instruction_cs, instruction_ip, target_segment, (U16)value,
                m.segment, (U16)m.off, r[SP]);
        if (operand32) {
          push32(seg[CS]);
          push32(ip);
        } else {
          push(seg[CS]);
          push(ip);
        }
      }
      if (m.reg == 5 && vm->BootDisk && target_segment == 0x68beu)
        KeLog("[dos-w95-ff-jmp] from=%04x:%04x to=%04x:%04x ptr=%04x:%04x\n",
              instruction_cs, instruction_ip, target_segment, (U16)value,
              m.segment, (U16)m.off);
      seg[CS] = target_segment;
      ip = (U16)value;
      return;
    }
    case 4: /* near indirect JMP */
      if (value > 0xffffu) {
        fail("DOSVM: 32-bit near JMP target exceeds real-mode CS limit\r\n");
        return;
      }
      ip = (U16)value;
      return;
    case 6: /* PUSH r/m16|32 */
      if (operand32) push32(value); else push((U16)value);
      return;
    default: /* /7 is reserved and raises #UD. */
      if (dos_has_guest_interrupt_handler(6u)) dos_int(6);
      return;
    }
  }
  default:
    KeLog("[dos] unsupported opcode 0x%02x at %04x:%04x AX=%04x SS:SP=%04x:%04x BP=%04x DS=%04x ES=%04x flags=%04x next=%02x %02x %02x %02x\n",
          op, instruction_cs, instruction_ip, r[AX], seg[SS], r[SP], r[BP],
          seg[DS], seg[ES], flags, rb(seg[CS], ip), rb(seg[CS], (U16)(ip + 1u)),
          rb(seg[CS], (U16)(ip + 2u)), rb(seg[CS], (U16)(ip + 3u)));
    fail("DOSVM: unsupported 8086 instruction\r\n");
    return;
  }
}


/* Public one-step entry for diagnostics and compatibility callers. */
void step_vm(DOS_VM *vm) { step_vm_body(vm); }

/* A short instruction batch keeps the interpreter's tight loop in this
 * translation unit. step_vm_body is forced inline here so the protected-mode
 * hot path does not pay an external C call for every emulated instruction. */
U32 DosCpuRunBatch(DOS_VM *vm, U32 max_steps) {
  if (!vm || !max_steps) return 0;
  U32 executed = 0;
  /* DOSBox-X's PageFaultCore runs DOSBOX_RunMachine() recursively until the
   * faulting CS:EIP is reached again with a present PTE. Keep executing the
   * guest across ordinary batch boundaries while any such recursive fault
   * is outstanding; returning to run_vm here would split that synchronous
   * page-in operation across scheduler turns. */
  while ((executed < max_steps || vm->PageFaultDepth) && vm->Running) {
    if (vm->PanicScreen) break;
    if (vm->BootDisk && vm->Segments[CS] == 0x13feu &&
        ((vm->Ip >= 0x01aeu && vm->Ip <= 0x01ecu) ||
         (vm->Ip >= 0x0344u && vm->Ip <= 0x0372u))) {
      static U32 w95_loader_path_trace;
      if (w95_loader_path_trace++ < 160u)
        KeLog("[dos-w95-loader-path] step=%08x pm=%u eip=%08x at=%04x:%04x AX=%04x BX=%04x CX=%04x DX=%04x DS:DX=%04x:%04x ES=%04x SI=%04x DI=%04x SS:SP=%04x:%04x flags=%04x op=%02x\n",
              vm->Steps, vm->ProtectedMode, vm->Eip, vm->Segments[CS], vm->Ip, vm->Registers[AX],
              vm->Registers[BX], vm->Registers[CX], vm->Registers[DX],
              vm->Segments[DS], vm->Registers[DX], vm->Segments[ES],
              vm->Registers[SI], vm->Registers[DI], vm->Segments[SS],
              vm->Registers[SP], vm->Flags,
              vm->Memory[(((U32)vm->Segments[CS] << 4) + vm->Ip) & 0xfffffu]);
    }
    if (vm->BootDisk && !vm->ProtectedMode &&
        vm->Segments[CS] == 0x13feu && vm->Ip == 0x033cu) {
      static BOOLEAN w95_checksum_entry_logged;
      if (!w95_checksum_entry_logged) {
        w95_checksum_entry_logged = TRUE;
        U32 base = (U32)vm->Segments[CS] << 4;
        KeLog("[dos-w95-check-entry] AX=%04x BX=%04x CX=%04x DX=%04x SI=%04x DI=%04x DS:ES=%04x:%04x SS:SP=%04x:%04x flags=%04x bytes=",
              vm->Registers[AX], vm->Registers[BX], vm->Registers[CX],
              vm->Registers[DX], vm->Registers[SI], vm->Registers[DI],
              vm->Segments[DS], vm->Segments[ES], vm->Segments[SS],
              vm->Registers[SP], vm->Flags);
        for (U32 i = 0; i < 96u; ++i)
          KeLog("%02x%s", vm->Memory[base + 0x033cu + i],
                i == 95u ? "\n" : " ");
      }
    }
    if (vm->BootDisk && !vm->ProtectedMode &&
        vm->Segments[CS] == 0x13feu) {
      static U32 w95_startup_trace;
      U16 tip = vm->Ip;
      if (w95_startup_trace < 256u &&
          (tip == 0x09e3u || tip == 0x09f2u || tip == 0x0a0bu ||
           tip == 0x1011u || tip == 0x1014u || tip == 0x101cu ||
           tip == 0x11ecu || tip == 0x11f2u || tip == 0x11fau ||
           tip == 0x12f4u || tip == 0x12fau ||
           tip == 0x1345u || tip == 0x1348u || tip == 0x134eu ||
           tip == 0x1351u || tip == 0x136du || tip == 0x1375u ||
           tip == 0x3c71u || tip == 0x3c75u || tip == 0x3bd2u ||
           tip == 0x3bd4u)) {
        w95_startup_trace++;
        KeLog("[dos-w95-startup] at=%04x:%04x AX=%04x BX=%04x CX=%04x DX=%04x SI=%04x DI=%04x DS:ES=%04x:%04x SS:SP=%04x:%04x flags=%04x psp16=%04x ivt2f=%04x:%04x op=%02x\n",
              vm->Segments[CS], tip, vm->Registers[AX], vm->Registers[BX],
              vm->Registers[CX], vm->Registers[DX], vm->Registers[SI],
              vm->Registers[DI], vm->Segments[DS], vm->Segments[ES],
              vm->Segments[SS], vm->Registers[SP], vm->Flags,
              rw(0x13feu, 0x16u), rw(0, 0xbcu), rw(0, 0xbeu),
              vm->Memory[(((U32)vm->Segments[CS] << 4) + tip) & 0xfffffu]);
      }
    }
    /* Capture the path into Win95's real-mode post-logo idle loop. */
    if (vm->BootDisk && !vm->ProtectedMode && vm->Segments[CS] == 0x04e2u &&
        vm->Ip < 0x0200u) {
      typedef struct { U16 Ip, Ax, Bx, Cx, Dx, Si, Di, Sp, Flags; U8 Op; } W95_IDLE_TRACE;
      static W95_IDLE_TRACE idle_trace[64];
      static U32 idle_trace_index;
      static BOOLEAN idle_trace_dumped;
      U32 slot = idle_trace_index++ & 63u;
      U32 linear = ((U32)vm->Segments[CS] << 4) + vm->Ip;
      idle_trace[slot] = (W95_IDLE_TRACE){(U16)vm->Ip, vm->Registers[AX],
        vm->Registers[BX], vm->Registers[CX], vm->Registers[DX],
        vm->Registers[SI], vm->Registers[DI], vm->Registers[SP], vm->Flags,
        vm->Memory[linear]};
      if (vm->Ip == 0x01e5u && vm->Memory[linear] == 0x90u &&
          !idle_trace_dumped) {
        idle_trace_dumped = TRUE;
        U32 first = idle_trace_index > 64u ? idle_trace_index - 64u : 0u;
        for (U32 i = first; i < idle_trace_index; i++) {
          W95_IDLE_TRACE *t = &idle_trace[i & 63u];
          KeLog("[dos-w95-idle-trace] ip=%04x op=%02x flags=%04x ax=%04x bx=%04x cx=%04x dx=%04x si=%04x di=%04x sp=%04x\n",
                t->Ip, t->Op, t->Flags, t->Ax, t->Bx, t->Cx, t->Dx,
                t->Si, t->Di, t->Sp);
        }
      }
    }
    vm->Steps++;
    if (vm->BootDisk && !vm->ProtectedMode && vm->Segments[CS] == 0x0206u &&
        vm->Ip == 0x049bu) {
      static U32 w95_wait_loop_logs;
      if (w95_wait_loop_logs++ < 2u) {
        U32 at = 0x02060u + vm->Ip;
        KeLog("[dos-w95-wait] step=%08x bytes=%02x %02x %02x %02x %02x %02x %02x %02x ax=%04x bx=%04x cx=%04x dx=%04x ds=%04x es=%04x si=%04x di=%04x flags=%04x\n",
              vm->Steps, vm->Memory[at], vm->Memory[at + 1u],
              vm->Memory[at + 2u], vm->Memory[at + 3u],
              vm->Memory[at + 4u], vm->Memory[at + 5u],
              vm->Memory[at + 6u], vm->Memory[at + 7u],
              vm->Registers[AX], vm->Registers[BX], vm->Registers[CX],
              vm->Registers[DX], vm->Segments[DS], vm->Segments[ES],
              vm->Registers[SI], vm->Registers[DI], vm->Flags);
      }
    }
    if (vm->BootDisk && !vm->ProtectedMode &&
        vm->Segments[CS] == 0x05a0u && vm->Ip == 0x072cu) {
      static U32 w95_spin_dump;
      if (w95_spin_dump++ < 1u) {
        /* Present the protection-error frame before the serial dump below:
         * the dump is large enough that a screenshot taken as soon as the
         * message reaches the log would otherwise miss the frame. */
        vm->VideoDirty = TRUE;
        DosVideoPresent(vm);
        KeLog("[dos-w95-spin-video] active=%u dirty=%u mode=%02x display=%02x x=%u\n",
              vm->VideoActive, vm->VideoDirty, vm->VideoMode,
              vm->VideoDisplayMode, vm->XSession);
        U16 spin_flags = (U16)(vm->Memory[0x5a2au] |
                               ((U16)vm->Memory[0x5a2bu] << 8));
        KeLog("[dos-w95-spin] flags=%04x w26=%04x w2c=%04x w4e=%04x w56=%08x w5d=%04x ss:sp=%04x:%04x\n",
              spin_flags,
              (unsigned)(vm->Memory[0x5a26u] | (vm->Memory[0x5a27u] << 8)),
              (unsigned)(vm->Memory[0x5a2cu] | (vm->Memory[0x5a2du] << 8)),
              (unsigned)(vm->Memory[0x5a4eu] | (vm->Memory[0x5a4fu] << 8)),
              (unsigned)(vm->Memory[0x5a56u] | (vm->Memory[0x5a57u] << 8) |
                         (vm->Memory[0x5a58u] << 16) | (vm->Memory[0x5a59u] << 24)),
              (unsigned)(vm->Memory[0x5a5du] | (vm->Memory[0x5a5eu] << 8)),
              vm->Segments[SS], vm->Registers[SP]);
        KeLog("[dos-w95-spin-msg] ");
        for (U32 i = 0; i < 300u; i++) {
          U8 ch = vm->Memory[0x5a2du + i];
          if (!ch) break;
          KeLog("%c", (ch >= 32u && ch < 127u) ? (char)ch : '.');
        }
        KeLog("\n[dos-w95-spin-mem]");
        for (U32 i = 0; i < 0x60u; i++)
          KeLog(" %02x", vm->Memory[0x5a10u + i]);
        KeLog("\n[dos-w95-spin-code]");
        for (U32 i = 0; i < 0x30u; i++)
          KeLog(" %02x", vm->Memory[0x5ff0u + i]);
        KeLog("\n[dos-w95-spin-tramp]");
        for (U32 i = 0; i < 0x30u; i++)
          KeLog(" %02x", vm->Memory[0x5b0u + i]);
        KeLog("\n[dos-w95-spin-stack]");
        for (U32 i = 0; i < 0x40u; i++)
          KeLog(" %02x", vm->Memory[0x65ccu + i]);
        KeLog("\n");
        if (vm->VideoMode == 3u) {
          for (U32 row = 0; row < 25u; row++) {
            char screen_row[81];
            const U8 *cell = vm->Memory + 0xb8000u + row * 160u;
            for (U32 col = 0; col < 80u; col++) {
              U8 ch = cell[col * 2u];
              screen_row[col] = ch >= 32u && ch < 127u ? (char)ch : ' ';
            }
            screen_row[80] = 0;
            KeLog("[dos-w95-spin-screen] row=%u |%s|\n", row, screen_row);
          }
        }
        /* The VMM error stub prints and then immediately exits to DOS.  Push
         * the text frame out now so the message is visible even if the shell
         * clears the screen in the same host scheduling quantum. */
        vm->VideoDirty = TRUE;
        DosVideoPresent(vm);
        /* Stop before the stub's INT 21h/AH=4Ch so COMMAND.COM never gets a
         * chance to switch back to mode 3 and erase the message. */
        vm->PanicScreen = TRUE;
      }
    }
    if (vm->BootDisk && !(vm->Steps & 0x00ffffffu)) {
      U32 w95_ip = vm->ProtectedMode ? vm->Eip : vm->Ip;
      U32 w95_linear = vm->ProtectedMode
          ? vm->SegmentCache[CS].Base + w95_ip
          : ((U32)vm->Segments[CS] << 4) + w95_ip;
      U32 w95_probe = ((U32)vm->Segments[ES] << 4) + vm->Registers[BP];
      U8 w95_bytes[4] = {0}, w95_code[24] = {0}, w95_data[2] = {0};
      U8 ivt08[4] = {0};
      /* This is diagnostics only: protected-mode EIP is a guest linear
       * address, not an offset into the host-backed DOS memory arena. */
      if (!vm->ProtectedMode && w95_linear >= 8u &&
          w95_linear <= MEM_SIZE - sizeof(w95_code)) {
        memcpy(w95_code, vm->Memory + w95_linear - 8u, sizeof(w95_code));
        memcpy(w95_bytes, vm->Memory + w95_linear, sizeof(w95_bytes));
      }
      else if (vm->ProtectedMode && (vm->Cr0 & 0x80000000u)) {
        /* Decode only the guest page tables for diagnostics. Do not use the
         * normal translator here: a trace must never queue a guest fault. */
        U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((w95_linear >> 22) * 4u);
        if (pde_at <= MEM_SIZE - 4u) {
          U32 pde = dos_guest_load(vm->Memory + pde_at, 4u);
          U32 physical = 0;
          int mapped = 0;
          if ((pde & 0x81u) == 0x81u && (vm->Cr4 & 0x10u)) {
            physical = (pde & 0xffc00000u) | (w95_linear & 0x003fffffu);
            mapped = 1;
          } else if (pde & 1u) {
            U32 pte_at = (pde & 0xfffff000u) + (((w95_linear >> 12) & 0x3ffu) * 4u);
            if (pte_at <= MEM_SIZE - 4u) {
              U32 pte = dos_guest_load(vm->Memory + pte_at, 4u);
              if (pte & 1u) {
                physical = (pte & 0xfffff000u) | (w95_linear & 0xfffu);
                mapped = 1;
              }
            }
          }
          if (mapped && physical >= 8u &&
              physical <= MEM_SIZE - sizeof(w95_code) &&
              (physical & 0xfffu) >= 8u &&
              (physical & 0xfffu) <= 0xfe8u) {
            memcpy(w95_code, vm->Memory + physical - 8u, sizeof(w95_code));
            memcpy(w95_bytes, vm->Memory + physical, sizeof(w95_bytes));
          }
        }
      }
      if (!vm->ProtectedMode && w95_probe < MEM_SIZE - 1u) {
        w95_data[0] = vm->Memory[w95_probe];
        w95_data[1] = vm->Memory[w95_probe + 1u];
      }
      if (!vm->ProtectedMode) memcpy(ivt08, vm->Memory + 0x20u, sizeof(ivt08));
      if (!vm->ProtectedMode && vm->Segments[CS] == 0x05a0u &&
          vm->Ip >= 0x05f0u && vm->Ip <= 0x0730u) {
        static U32 stub_dumps;
        if (stub_dumps++ < 1u) {
          U16 stub_flags = (U16)(vm->Memory[0x5a2au] |
                                 ((U16)vm->Memory[0x5a2bu] << 8));
          KeLog("[dos-w95-stub] ip=%04x flag=%04x word4e=%04x word56=%04x msg=",
                vm->Ip, stub_flags,
                (unsigned)(vm->Memory[0x5a4eu] | (vm->Memory[0x5a4fu] << 8)),
                (unsigned)(vm->Memory[0x5a56u] | (vm->Memory[0x5a57u] << 8)));
          for (U32 i = 0; i < 240u; i++) {
            U8 ch = vm->Memory[0x5a2du + i];
            if (!ch) break;
            KeLog("%c", (ch >= 32u && ch < 127u) ? (char)ch : '.');
          }
          KeLog("\n[dos-w95-stub-hex]");
          for (U32 i = 0; i < 96u; i++)
            KeLog(" %02x", vm->Memory[0x5a10u + i]);
          KeLog("\n");
        }
      }
      KeLog("[dos-w95-progress] step=%08x mode=%u cs:ip=%04x:%08x bytes=%02x %02x %02x %02x flags=%04x ax=%04x bx=%04x cx=%04x es:bp=%04x:%04x data=%02x%02x di=%04x ss:sp=%04x:%04x ivt08=%02x %02x %02x %02x irq-mask=%02x pit=%u phase=%u speaker=%02x\n",
            vm->Steps, vm->ProtectedMode, vm->Segments[CS],
            w95_ip, w95_bytes[0], w95_bytes[1], w95_bytes[2], w95_bytes[3], vm->Flags,
            vm->Registers[AX], vm->Registers[BX], vm->Registers[CX],
            vm->Segments[ES], vm->Registers[BP], w95_data[1], w95_data[0],
            vm->Registers[DI], vm->Segments[SS], vm->Registers[SP],
            ivt08[0], ivt08[1], ivt08[2], ivt08[3],
            vm->PicMasterMask, vm->PitReload, vm->DosTimerPhase,
            vm->VgaSpeakerControl);
      if (vm->ProtectedMode) {
        KeLog("[dos-w95-code] linear=%08x around=", w95_linear);
        for (U32 i = 0; i < sizeof(w95_code); i++)
          KeLog("%02x%s", w95_code[i], i + 1u == sizeof(w95_code) ? "\n" : " ");
        KeLog("[dos-w95-regs] eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x esp=%08x ds=%04x:%08x ss=%04x:%08x eflags=%08x\n",
              vm->Registers32[AX], vm->Registers32[BX], vm->Registers32[CX],
              vm->Registers32[DX], vm->Registers32[SI], vm->Registers32[DI],
              vm->Registers32[BP], vm->Registers32[SP], vm->Segments[DS],
              vm->SegmentCache[DS].Base, vm->Segments[SS],
              vm->SegmentCache[SS].Base, vm->Eflags);
        U32 wait_linear = vm->SegmentCache[DS].Base + vm->Registers32[DI] + 0x10u;
        U32 wait_value = 0, wait_physical = 0;
        int wait_mapped = 0;
        if (wait_linear >= vm->SegmentCache[DS].Base &&
            (vm->Cr0 & 0x80000000u)) {
          U32 pde_at = (vm->Cr3 & 0xfffff000u) + ((wait_linear >> 22) * 4u);
          if (pde_at <= MEM_SIZE - 4u) {
            U32 pde = dos_guest_load(vm->Memory + pde_at, 4u);
            if ((pde & 0x81u) == 0x81u && (vm->Cr4 & 0x10u)) {
              wait_physical = (pde & 0xffc00000u) | (wait_linear & 0x003fffffu);
              wait_mapped = 1;
            } else if (pde & 1u) {
              U32 pte_at = (pde & 0xfffff000u) + (((wait_linear >> 12) & 0x3ffu) * 4u);
              if (pte_at <= MEM_SIZE - 4u) {
                U32 pte = dos_guest_load(vm->Memory + pte_at, 4u);
                if (pte & 1u) {
                  wait_physical = (pte & 0xfffff000u) | (wait_linear & 0xfffu);
                  wait_mapped = 1;
                }
              }
            }
            if (wait_mapped && wait_physical <= MEM_SIZE - 4u)
              wait_value = dos_guest_load(vm->Memory + wait_physical, 4u);
            else wait_mapped = 0;
          }
        }
        KeLog("[dos-w95-spin-word] linear=%08x physical=%08x mapped=%u value=%08x pic-mask=%02x pit=%u phase=%u\n",
              wait_linear, wait_physical, wait_mapped, wait_value,
              vm->PicMasterMask, vm->PitReload, vm->DosTimerPhase);
      }
      if (!vm->ProtectedMode && vm->VideoMode == 3u) {
        static const U8 rows[] = {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u, 16u, 17u, 18u, 19u, 20u, 21u, 22u, 23u, 24u};
        char screen_row[81];
        for (U32 row = 0; row < sizeof(rows); row++) {
          const U8 *cell = vm->Memory + 0xb8000u + (U32)rows[row] * 160u;
          for (U32 col = 0; col < 80u; col++) {
            U8 ch = cell[col * 2u];
            screen_row[col] = ch >= 32u && ch < 127u ? (char)ch : ' ';
          }
          screen_row[80] = 0;
          KeLog("[dos-w95-screen] row=%u |%s|\n", rows[row], screen_row);
        }
      }
    }
    if (vm->BootDisk && !vm->ProtectedMode && vm->Segments[CS] == 0x9d09u &&
        vm->Ip >= 0x02a0u && vm->Ip < 0x0350u) {
      static U32 timer_setup_trace_logs;
      if (timer_setup_trace_logs++ < 160u) {
        U32 at = 0x9d090u + vm->Ip;
        KeLog("[dos-timer-setup] step=%08x ip=%04x code=%02x %02x %02x %02x ax=%04x eax=%08x bx=%04x cx=%04x si=%04x ds=%04x es=%04x flags=%04x ivt=%02x %02x %02x %02x\n",
              vm->Steps, vm->Ip, vm->Memory[at], vm->Memory[at + 1u],
              vm->Memory[at + 2u], vm->Memory[at + 3u],
              vm->Registers[AX], vm->Registers32[AX], vm->Registers[BX],
              vm->Registers[CX], vm->Registers[SI], vm->Segments[DS],
              vm->Segments[ES], vm->Flags,
              vm->Memory[0x20u], vm->Memory[0x21u],
              vm->Memory[0x22u], vm->Memory[0x23u]);
      }
    }
    if (vm->BootDisk && !vm->ProtectedMode && vm->Segments[CS] == 0x13feu &&
        vm->Ip >= 0x01b0u && vm->Ip <= 0x01e5u) {
      static U32 w95_io_error_trace;
      if (w95_io_error_trace++ < 48u) {
        U32 at = ((U32)vm->Segments[CS] << 4) + vm->Ip;
        if (w95_io_error_trace == 1u) {
          KeLog("[dos-w95-io-context] %04x:%04x bytes=",
                vm->Segments[CS], (U16)(vm->Ip - 0x40u));
          for (U32 i = 0; i < 0x90u; ++i)
            KeLog("%02x%s", vm->Memory[(((U32)vm->Segments[CS] << 4) +
                     (U16)(vm->Ip - 0x40u + i)) & 0xfffffu],
                  (i & 15u) == 15u ? "\n" : " ");
          KeLog("[dos-w95-io-data] ES=%04x:0f00 bytes=", vm->Segments[ES]);
          for (U32 i = 0; i < 0x80u; ++i)
            KeLog("%02x%s", vm->Memory[(((U32)vm->Segments[ES] << 4) +
                     0x0f00u + i) & 0xfffffu],
                  (i & 15u) == 15u ? "\n" : " ");
          KeLog("[dos-w95-check-code] %04x:033c bytes=", vm->Segments[CS]);
          for (U32 i = 0; i < 0x80u; ++i)
            KeLog("%02x%s", vm->Memory[(((U32)vm->Segments[CS] << 4) +
                     0x033cu + i) & 0xfffffu],
                  (i & 15u) == 15u ? "\n" : " ");
        }
        U32 expected = ((U32)vm->Segments[ES] << 4) + 0x0f5eu;
        U16 check_ds = vm->Memory[((U32)vm->Segments[ES] << 4) + 0x0f21u] |
                       ((U16)vm->Memory[((U32)vm->Segments[ES] << 4) + 0x0f22u] << 8);
        U16 check_words = vm->Memory[((U32)vm->Segments[ES] << 4) + 0x0f54u] |
                          ((U16)vm->Memory[((U32)vm->Segments[ES] << 4) + 0x0f55u] << 8);
        U16 check_end = vm->Memory[((U32)vm->Segments[ES] << 4) + 0x0ff9u] |
                        ((U16)vm->Memory[((U32)vm->Segments[ES] << 4) + 0x0ffau] << 8);
        U16 check_count = (U16)(0xa760u + check_end - 0x159eu) >> 1;
        U16 check_sum = 0;
        for (U32 i = 0; i < (check_words >> 1); i++)
          check_sum = (U16)(check_sum + rw(check_ds, i * 2u));
        for (U32 i = 0; i < check_count; i++)
          check_sum = (U16)(check_sum + rw(vm->Segments[ES], 0x159eu + i * 2u));
        KeLog("[dos-w95-io-tail] step=%08x cs:ip=%04x:%04x code=%02x %02x %02x %02x ax=%04x bx=%04x dx=%04x es=%04x expected=%04x check-ds=%04x check-words=%04x check-end=%04x flags=%04x sp=%04x\n",
              vm->Steps, vm->Segments[CS], vm->Ip, vm->Memory[at],
              vm->Memory[at + 1u], vm->Memory[at + 2u], vm->Memory[at + 3u],
              vm->Registers[AX], vm->Registers[BX], vm->Registers[DX],
              vm->Segments[ES], vm->Memory[expected] |
                ((U16)vm->Memory[expected + 1u] << 8),
              check_ds, check_words, check_end,
              vm->Flags,
              vm->Registers[SP]);
        KeLog("[dos-w95-io-sum] interpreted=%04x memory=%04x count=%04x/%04x\n",
              vm->Registers[AX], check_sum, check_words >> 1, check_count);
      }
    }
    if (vm->BootDisk && !vm->ProtectedMode && vm->Segments[CS] == 0x8785u &&
        vm->Ip == 0x49e4u) {
      static U32 w95_exec_return_logs;
      if (w95_exec_return_logs++ < 4u)
        KeLog("[dos-w95-exec-return] step=%08x ax=%04x bx=%04x cx=%04x dx=%04x flags=%04x cs:ip=%04x:%04x ss:sp=%04x:%04x\n",
              vm->Steps, vm->Registers[AX], vm->Registers[BX],
              vm->Registers[CX], vm->Registers[DX], vm->Flags,
              vm->Segments[CS], vm->Ip, vm->Segments[SS], vm->Registers[SP]);
    }
    U8 watch_before = vm->BootDisk ? vm->Memory[0x5a10u] : 0;
    U8 watch_next = vm->BootDisk ? vm->Memory[0x5a11u] : 0;
    U8 watch_code = vm->BootDisk ? vm->Memory[0x59c1u] : 0;
    U16 watch_cs = vm->Segments[CS];
    U32 watch_ip = vm->ProtectedMode ? vm->Eip : vm->Ip;
    U8 watch_mode = vm->ProtectedMode;
    if (vm->BootDisk && !watch_mode && watch_cs == 0xff03u &&
        watch_ip == 0x4fd5u) {
      KeLog("[dos-w95-io-copy] step=%08x cs:ip=%04x:%04x ax=%04x bx=%04x cx=%04x dx=%04x si=%04x di=%04x ds=%04x es=%04x ss:sp=%04x:%04x bytes=",
            vm->Steps, watch_cs, (U16)watch_ip, vm->Registers[AX],
            vm->Registers[BX], vm->Registers[CX], vm->Registers[DX],
            vm->Registers[SI], vm->Registers[DI], vm->Segments[DS],
            vm->Segments[ES], vm->Segments[SS], vm->Registers[SP]);
      for (unsigned i = 0; i < 12u; i++)
        KeLog("%02x%s", vm->Memory[(((U32)watch_cs << 4) + watch_ip + i) & 0xfffffu],
              i == 11u ? "\n" : " ");
    }
    step_vm_body(vm);
    if (vm->BootDisk &&
        (watch_before != vm->Memory[0x5a10u] ||
         watch_next != vm->Memory[0x5a11u] ||
         watch_code != vm->Memory[0x59c1u])) {
      static U32 watch_logs;
      if (watch_logs++ < 64u)
        KeLog("[dos-w95-code-overwrite] step=%08x at=%04x:%08x mode=%u code=%02x>%02x data=%02x%02x>%02x%02x bytes=%02x %02x %02x %02x %02x %02x %02x %02x\n",
              vm->Steps, watch_cs, watch_ip, watch_mode,
              watch_code, vm->Memory[0x59c1u], watch_before, watch_next,
              vm->Memory[0x5a10u], vm->Memory[0x5a11u], vm->Memory[0x5a10u],
              vm->Memory[0x5a11u], vm->Memory[0x5a12u],
              vm->Memory[0x5a13u], vm->Memory[0x5a14u],
              vm->Memory[0x5a15u], vm->Memory[0x5a16u],
              vm->Memory[0x5a17u]);
    }
    executed++;
  }
  return executed;
}

/* Compatibility entry point for callers that run the current DOS thread. */
void step(void) { step_vm(current()); }
