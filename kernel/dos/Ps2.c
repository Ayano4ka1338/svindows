/* Guest 8042 auxiliary port and standard three-byte PS/2 mouse. */
#include <svindows/Input.h>
#include "Internal.h"

static void ps2_raise_aux_irq(DOS_VM *vm) {
  if (vm->Ps2Count && vm->Ps2QueueAux[vm->Ps2Head] &&
      (vm->Ps2CommandByte & 2u)) {
    vm->PicIrr[1] |= 0x10u;
    vm->PicIrr[0] |= 0x04u;
  }
}

static void ps2_enqueue(DOS_VM *vm, U8 value, U8 auxiliary) {
  if (vm->Ps2Count == sizeof(vm->Ps2Queue)) return;
  U8 slot = (vm->Ps2Head + vm->Ps2Count) % sizeof(vm->Ps2Queue);
  vm->Ps2Queue[slot] = value;
  vm->Ps2QueueAux[slot] = auxiliary;
  vm->Ps2Count++;
  if (vm->Ps2Count == 1u) ps2_raise_aux_irq(vm);
}

U8 DosPs2Read(DOS_VM *vm) {
  if (!vm->Ps2Count) return 0;
  U8 value = vm->Ps2Queue[vm->Ps2Head];
  vm->Ps2Head = (vm->Ps2Head + 1u) % sizeof(vm->Ps2Queue);
  vm->Ps2Count--;
  ps2_raise_aux_irq(vm);
  return value;
}

U8 DosPs2Status(DOS_VM *vm) {
  return vm->Ps2Count ? 1u | (vm->Ps2QueueAux[vm->Ps2Head] ? 0x20u : 0u) : 0;
}

static void ps2_mouse_baseline(DOS_VM *vm) {
  const MOUSE_STATE *host = DosHostMouse(vm);
  vm->Ps2MouseX = host->X; vm->Ps2MouseY = host->Y;
  vm->Ps2MouseSeq = host->Seq;
  vm->Ps2MouseButtons = host->Buttons & 7u;
}

static void ps2_mouse_defaults(DOS_VM *vm) {
  vm->Ps2MouseEnabled = vm->Ps2MouseRemote = vm->Ps2MouseScaling = 0;
  vm->Ps2MouseParameter = 0;
  vm->Ps2MouseRate = 100;
  vm->Ps2MouseResolution = 2;
  ps2_mouse_baseline(vm);
}

static U8 ps2_mouse_status(DOS_VM *vm) {
  U8 buttons = DosHostMouse(vm)->Buttons;
  return ((buttons & 1u) << 2) | ((buttons >> 2) & 1u) | (buttons & 2u) |
         (vm->Ps2MouseEnabled ? 0x20u : 0u) |
         (vm->Ps2MouseRemote ? 0x40u : 0u) |
         (vm->Ps2MouseScaling ? 0x10u : 0u);
}

static void ps2_bios_enable(DOS_VM *vm, BOOLEAN enabled) {
  /* BIOS reconfiguration discards pending controller replies and any
   * partial AUX packet before exposing the new reporting state. */
  vm->Ps2Head = vm->Ps2Count = 0;
  vm->PicIrr[1] &= ~0x10u;
  if (!vm->PicIrr[1]) vm->PicIrr[0] &= ~4u;
  vm->Ps2MouseEnabled = enabled;
  vm->Memory[DOS_PS2_BIOS_DATA + 4u] = 0; /* bytes in partial packet */
  if (enabled) {
    vm->Ps2CommandByte = (vm->Ps2CommandByte & ~0x20u) | 2u;
    vm->PicMasterMask &= ~4u;
    vm->PicSlaveMask &= ~0x10u;
    ps2_mouse_baseline(vm);
  } else {
    vm->Ps2CommandByte = (vm->Ps2CommandByte | 0x20u) & ~2u;
  }
}

/* INT 15h AH=C2h. The ROM IRQ12 handler consumes the same AUX packets
 * that a guest driver can read directly from the 8042. */
void DosPs2Bios(DOS_VM *vm) {
  static const U8 rates[] = {10, 20, 40, 60, 80, 100, 200};
  U16 *regs = vm->Registers;
  U8 *data = vm->Memory + DOS_PS2_BIOS_DATA;
  U8 parameter = regs[BX] >> 8;
  U8 result = 0;
  switch ((U8)regs[AX]) {
  case 0:
    if (parameter > 1u) result = 2;
    else if (parameter && !(data[0] | data[1] | data[2] | data[3])) result = 5;
    else ps2_bios_enable(vm, parameter);
    break;
  case 1:
    ps2_mouse_defaults(vm);
    ps2_bios_enable(vm, FALSE);
    regs[BX] = 0x00aau;
    break;
  case 2:
    if (parameter >= sizeof(rates)) result = 2;
    else vm->Ps2MouseRate = rates[parameter];
    break;
  case 3:
    if (parameter > 3u) result = 2;
    else vm->Ps2MouseResolution = parameter;
    break;
  case 4:
    regs[BX] &= 0xffu; /* standard PS/2 device ID */
    break;
  case 5:
    if (parameter != 3u) result = 2;
    else {
      ps2_mouse_defaults(vm);
      ps2_bios_enable(vm, FALSE);
    }
    break;
  case 6:
    if (parameter == 0u) {
      regs[BX] = ps2_mouse_status(vm);
      regs[CX] = vm->Ps2MouseResolution;
      regs[DX] = vm->Ps2MouseRate;
    } else if (parameter <= 2u) vm->Ps2MouseScaling = parameter == 2u;
    else result = 2;
    break;
  case 7:
    data[0] = (U8)regs[BX];
    data[1] = regs[BX] >> 8;
    data[2] = (U8)vm->Segments[ES];
    data[3] = vm->Segments[ES] >> 8;
    data[4] = 0;
    if (!(regs[BX] | vm->Segments[ES])) ps2_bios_enable(vm, FALSE);
    break;
  default:
    result = 1;
    break;
  }
  regs[AX] = (regs[AX] & 0xffu) | ((U16)result << 8);
  vm->Flags = (vm->Flags & ~CF) | (result ? CF : 0u);
}

static void ps2_mouse_packet(DOS_VM *vm, int force) {
  const MOUSE_STATE *host = DosHostMouse(vm);
  if (sizeof(vm->Ps2Queue) - vm->Ps2Count < 3u) return;
  INT32 dx = host->X - vm->Ps2MouseX, dy = vm->Ps2MouseY - host->Y;
  U8 buttons = host->Buttons & 7u;
  vm->Ps2MouseSeq = host->Seq;
  if (!force && !dx && !dy && buttons == vm->Ps2MouseButtons) return;
  if (dx > 127) dx = 127;
  if (dx < -127) dx = -127;
  if (dy > 127) dy = 127;
  if (dy < -127) dy = -127;
  ps2_enqueue(vm, 8u | buttons | (dx < 0 ? 0x10u : 0u) | (dy < 0 ? 0x20u : 0u), 1);
  ps2_enqueue(vm, (U8)dx, 1); ps2_enqueue(vm, (U8)dy, 1);
  vm->Ps2MouseX += dx; vm->Ps2MouseY -= dy;
  vm->Ps2MouseButtons = buttons;
}

U8 DosPs2PendingIrq(DOS_VM *vm) {
  if (!vm->BootDisk) return 0xffu;
  if (!vm->Ps2Count && !vm->KeyboardDataReady &&
      vm->Ps2MouseEnabled && !vm->Ps2MouseRemote &&
      !(vm->Ps2CommandByte & 0x20u)) ps2_mouse_packet(vm, 0);
  return vm->PicIrr[1] & 0x10u ? 12u : 0xffu;
}

static void ps2_mouse_command(DOS_VM *vm, U8 value) {
  if (value == 0xfeu) { ps2_enqueue(vm, vm->Ps2MouseLastByte, 1); return; }
  ps2_enqueue(vm, 0xfau, 1);
  vm->Ps2MouseLastByte = 0xfau;
  if (vm->Ps2MouseParameter) {
    if (vm->Ps2MouseParameter == 0xf3u) vm->Ps2MouseRate = value;
    else vm->Ps2MouseResolution = value & 3u;
    vm->Ps2MouseParameter = 0;
    return;
  }
  switch (value) {
  case 0xff: case 0xf6:
    ps2_mouse_defaults(vm);
    if (value == 0xffu) { ps2_enqueue(vm, 0xaau, 1); ps2_enqueue(vm, 0, 1); }
    break;
  case 0xf2: ps2_enqueue(vm, 0, 1); break;
  case 0xf3: case 0xe8: vm->Ps2MouseParameter = value; break;
  case 0xf4: vm->Ps2MouseEnabled = 1; ps2_mouse_baseline(vm); break;
  case 0xf5: vm->Ps2MouseEnabled = 0; break;
  case 0xea: vm->Ps2MouseRemote = 0; break;
  case 0xf0: vm->Ps2MouseRemote = 1; break;
  case 0xe6: vm->Ps2MouseScaling = 0; break;
  case 0xe7: vm->Ps2MouseScaling = 1; break;
  case 0xe9:
    ps2_enqueue(vm, ps2_mouse_status(vm), 1);
    ps2_enqueue(vm, vm->Ps2MouseResolution, 1);
    ps2_enqueue(vm, vm->Ps2MouseRate, 1);
    break;
  case 0xeb: ps2_mouse_packet(vm, 1); break;
  default: break;
  }
}

void DosPs2Write(DOS_VM *vm, U16 port, U8 value) {
  if (port == 0x64u) {
    switch (value) {
    case 0x20: ps2_enqueue(vm, vm->Ps2CommandByte, 0); break;
    case 0x60: case 0xd1: case 0xd2: case 0xd3: case 0xd4:
      vm->Ps2WriteCommand = value; break;
    case 0xa7: vm->Ps2CommandByte |= 0x20u; break;
    case 0xa8: vm->Ps2CommandByte &= ~0x20u; break;
    case 0xa9: case 0xab: ps2_enqueue(vm, 0, 0); break;
    case 0xaa: ps2_enqueue(vm, 0x55u, 0); break;
    case 0xad: vm->Ps2CommandByte |= 0x10u; break;
    case 0xae: vm->Ps2CommandByte &= ~0x10u; break;
    case 0xd0: ps2_enqueue(vm, 3u, 0); break;
    default: break;
    }
    return;
  }
  U8 command = vm->Ps2WriteCommand; vm->Ps2WriteCommand = 0;
  if (command == 0xd4u) ps2_mouse_command(vm, value);
  else if (command == 0x60u) {
    U8 old_value = vm->Ps2CommandByte;
    vm->Ps2CommandByte = value;
    if (!(old_value & 2u) && (value & 2u)) ps2_raise_aux_irq(vm);
  }
  else if (command == 0xd2u || command == 0xd3u) ps2_enqueue(vm, value, command == 0xd3u);
  else if (command != 0xd1u) {
    /* Keyboard device commands are acknowledged independently of mouse data. */
    ps2_enqueue(vm, 0xfau, 0);
    if (value == 0xffu) ps2_enqueue(vm, 0xaau, 0);
  }
}
