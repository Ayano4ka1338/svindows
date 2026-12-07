#include "Internal.h"

enum {
  IDE_DATA = 0, IDE_ERROR = 1, IDE_COUNT = 2, IDE_SECTOR = 3,
  IDE_CYL_LOW = 4, IDE_CYL_HIGH = 5, IDE_DRIVE = 6, IDE_STATUS = 7,
  IDE_READY = 0x50, IDE_DRQ = 0x08, IDE_ERR = 0x01,
};

static void dos_ide_irq(DOS_VM *vm, BOOLEAN pending) {
  if (pending && !(vm->IdeControl & 2u)) {
    vm->PicIrr[1] |= 0x40u;
    vm->PicIrr[0] |= 0x04u;
  } else {
    vm->PicIrr[1] &= (U8)~0x40u;
    if (!vm->PicIrr[1]) vm->PicIrr[0] &= (U8)~0x04u;
  }
}

void DosIdeReset(DOS_VM *vm) {
  memset(vm->IdeTaskFile, 0, sizeof(vm->IdeTaskFile));
  vm->IdeTaskFile[IDE_ERROR] = 1;
  vm->IdeTaskFile[IDE_COUNT] = 1;
  vm->IdeTaskFile[IDE_SECTOR] = 1;
  vm->IdeTaskFile[IDE_DRIVE] = 0xa0;
  vm->IdeStatus = IDE_READY;
  vm->IdeCommand = 0;
  vm->IdeRemaining = 0;
  vm->IdeOffset = 0;
  vm->IdeMultipleCount = 1;
  vm->IdeBlockSectors = 0;
  dos_ide_irq(vm, FALSE);
}

BOOLEAN DosIdePort(DOS_VM *vm, U16 port) {
  return vm->BootDisk && vm->BootDrive >= 0x80u &&
         ((port >= 0x1f0u && port <= 0x1f7u) || port == 0x3f6u);
}

static void dos_ide_set_address(DOS_VM *vm, U32 lba, BOOLEAN extended) {
  U8 *tf = vm->IdeTaskFile;
  if (extended) {
    tf[IDE_DRIVE] = 0xe0u | (U8)((lba >> 24) & 0x0fu);
    tf[IDE_SECTOR] = (U8)lba;
    tf[IDE_CYL_LOW] = (U8)(lba >> 8);
    tf[IDE_CYL_HIGH] = (U8)(lba >> 16);
    return;
  }
  U32 track = lba / vm->BootDiskSectorsPerTrack;
  U32 cylinder = track / vm->BootDiskHeads;
  tf[IDE_DRIVE] = 0xa0u | (U8)(track % vm->BootDiskHeads);
  tf[IDE_SECTOR] = (U8)(lba % vm->BootDiskSectorsPerTrack + 1u);
  tf[IDE_CYL_LOW] = (U8)cylinder;
  tf[IDE_CYL_HIGH] = (U8)(cylinder >> 8);
}

/* Mirror the completed BIOS read in the task file, like DOSBox-X's
 * IDE_EmuINT13DiskReadByBIOS. The BIOS has already consumed the data. */
void DosIdeBiosRead(DOS_VM *vm, U32 lba, BOOLEAN extended) {
  if (!DosIdePort(vm, 0x1f0u)) return;
  dos_ide_set_address(vm, lba, extended);
  vm->IdeTaskFile[IDE_COUNT] = 0;
  vm->IdeTaskFile[IDE_ERROR] = 0;
  vm->IdeStatus = IDE_READY;
  vm->IdeCommand = 0;
  vm->IdeRemaining = 0;
  dos_ide_irq(vm, FALSE);
}

static BOOLEAN dos_ide_get_address(DOS_VM *vm, U32 *lba) {
  U8 *tf = vm->IdeTaskFile;
  U32 cylinder = tf[IDE_CYL_LOW] | ((U32)tf[IDE_CYL_HIGH] << 8);
  U32 head = tf[IDE_DRIVE] & 15u;
  U32 sector = tf[IDE_SECTOR];
  if (tf[IDE_DRIVE] & 0x40u) {
    *lba = (head << 24) | (cylinder << 8) | sector;
    return TRUE;
  }
  if (!sector || sector > vm->BootDiskSectorsPerTrack || head >= vm->BootDiskHeads)
    return FALSE;
  *lba = ((cylinder * vm->BootDiskHeads + head) * vm->BootDiskSectorsPerTrack)
       + sector - 1u;
  return TRUE;
}

static void dos_ide_identify_word(DOS_VM *vm, U16 word, U16 value) {
  vm->IdeSector[word * 2u] = (U8)value;
  vm->IdeSector[word * 2u + 1u] = (U8)(value >> 8);
}

static void dos_ide_identify(DOS_VM *vm) {
  memset(vm->IdeSector, 0, sizeof(vm->IdeSector));
  dos_ide_identify_word(vm, 0, 0x0040);
  dos_ide_identify_word(vm, 1, vm->BootDiskCylinders);
  dos_ide_identify_word(vm, 3, vm->BootDiskHeads);
  dos_ide_identify_word(vm, 6, vm->BootDiskSectorsPerTrack);
  dos_ide_identify_word(vm, 47, 0x8010u); /* up to 16 sectors per multiple block */
  dos_ide_identify_word(vm, 59, (U16)(0x0100u | vm->IdeMultipleCount));
  static const char name[] = "SVINDOWS IMAGE DISK";
  for (U16 i = 0; i < 40u; i++)
    vm->IdeSector[54u + (i ^ 1u)] = i < sizeof(name) - 1u ? (U8)name[i] : ' ';
  dos_ide_identify_word(vm, 49, 0x0200);
  dos_ide_identify_word(vm, 53, 1);
  dos_ide_identify_word(vm, 54, vm->BootDiskCylinders);
  dos_ide_identify_word(vm, 55, vm->BootDiskHeads);
  dos_ide_identify_word(vm, 56, vm->BootDiskSectorsPerTrack);
  dos_ide_identify_word(vm, 57, (U16)vm->BootDiskSectors);
  dos_ide_identify_word(vm, 58, (U16)(vm->BootDiskSectors >> 16));
  dos_ide_identify_word(vm, 60, (U16)vm->BootDiskSectors);
  dos_ide_identify_word(vm, 61, (U16)(vm->BootDiskSectors >> 16));
}

static BOOLEAN dos_ide_writing(DOS_VM *vm) {
  return vm->IdeCommand == 0x30u || vm->IdeCommand == 0x31u ||
         vm->IdeCommand == 0xc5u;
}

static void dos_ide_finish_sector(DOS_VM *vm);

static void dos_ide_prepare_block(DOS_VM *vm) {
  U16 block = 1u;
  if (vm->IdeCommand == 0xc4u || vm->IdeCommand == 0xc5u) {
    block = vm->IdeMultipleCount;
    if (block > vm->IdeRemaining) block = vm->IdeRemaining;
  }
  vm->IdeBlockSectors = (U8)block;
  vm->IdeOffset = 0;
  vm->IdeStatus = IDE_READY | IDE_DRQ;
  if (!dos_ide_writing(vm))
    memcpy(vm->IdeSector, vm->BootDisk + vm->IdeLba * 512u,
           (SIZE_T)block * 512u);
}

static void dos_ide_command(DOS_VM *vm, U8 command) {
  if (vm->BootDisk) {
    static U32 command_logs;
    if (command_logs++ < 256u ||
        (vm->Steps >= 0x2900000u && vm->Steps <= 0x2a00000u)) {
      U32 lba = 0xffffffffu;
      BOOLEAN valid = dos_ide_get_address(vm, &lba);
      KeLog("[dos-ide-command] step=%08x cmd=%02x drive=%02x count=%u lba=%08x valid=%u multiple=%u status=%02x\n",
            vm->Steps, command, vm->IdeTaskFile[IDE_DRIVE], vm->IdeTaskFile[IDE_COUNT],
            lba, valid, vm->IdeMultipleCount, vm->IdeStatus);
    }
    if (command == 0x30u || command == 0x31u || command == 0xc5u) {
      static U32 write_logs;
      if (write_logs++ < 512u) {
        U32 lba = 0xffffffffu;
        BOOLEAN valid = dos_ide_get_address(vm, &lba);
        KeLog("[dos-ide-write] step=%08x cmd=%02x drive=%02x count=%u lba=%08x valid=%u\n",
              vm->Steps, command, vm->IdeTaskFile[IDE_DRIVE],
              vm->IdeTaskFile[IDE_COUNT], lba, valid);
      }
    }
  }
  dos_ide_irq(vm, FALSE);
  vm->IdeCommand = command;
  vm->IdeOffset = 0;
  vm->IdeRemaining = 0;
  vm->IdeBlockSectors = 0;
  vm->IdeStatus = IDE_READY;
  vm->IdeTaskFile[IDE_ERROR] = 0;
  switch (command) {
  case 0x08: case 0x90:
    DosIdeReset(vm);
    break;
  case 0xec:
    dos_ide_identify(vm);
    vm->IdeBlockSectors = 1u;
    vm->IdeOffset = 0;
    vm->IdeStatus |= IDE_DRQ;
    break;
  case 0xc6: /* SET MULTIPLE MODE */
    if (vm->IdeTaskFile[IDE_COUNT] &&
        vm->IdeTaskFile[IDE_COUNT] <= 16u &&
        !(vm->IdeTaskFile[IDE_COUNT] & (vm->IdeTaskFile[IDE_COUNT] - 1u))) {
      vm->IdeMultipleCount = vm->IdeTaskFile[IDE_COUNT];
      dos_ide_irq(vm, TRUE);
    } else {
      vm->IdeTaskFile[IDE_ERROR] = 4u; /* ABRT */
      vm->IdeStatus = IDE_READY | IDE_ERR;
      dos_ide_irq(vm, TRUE);
    }
    break;
  case 0x20: case 0x21: case 0x30: case 0x31:
  case 0xc4: case 0xc5: {
    U16 count = vm->IdeTaskFile[IDE_COUNT] ? vm->IdeTaskFile[IDE_COUNT] : 256u;
    U32 lba;
    if (!dos_ide_get_address(vm, &lba) || lba >= vm->BootDiskSectors ||
        count > vm->BootDiskSectors - lba) {
      vm->IdeStatus |= IDE_ERR;
      vm->IdeTaskFile[IDE_ERROR] = 0x10u;
      break;
    }
    if (command == 0x40u || command == 0x41u) {
      dos_ide_set_address(vm, lba + count - 1u, !!(vm->IdeTaskFile[IDE_DRIVE] & 0x40u));
      vm->IdeTaskFile[IDE_COUNT] = 0;
      break;
    }
    vm->IdeLba = lba;
    vm->IdeRemaining = count;
    dos_ide_prepare_block(vm);
    return;
  }
  case 0x40: case 0x41: { /* READ VERIFY: check the range without data transfer */
    U16 count = vm->IdeTaskFile[IDE_COUNT] ? vm->IdeTaskFile[IDE_COUNT] : 256u;
    U32 lba;
    if (!dos_ide_get_address(vm, &lba) || lba >= vm->BootDiskSectors ||
        count > vm->BootDiskSectors - lba) {
      vm->IdeStatus |= IDE_ERR;
      vm->IdeTaskFile[IDE_ERROR] = 0x10u;
      break;
    }
    dos_ide_set_address(vm, lba + count - 1u,
                        !!(vm->IdeTaskFile[IDE_DRIVE] & 0x40u));
    vm->IdeTaskFile[IDE_COUNT] = 0;
    break;
  }
  case 0x91: /* CHS initialization with the BIOS geometry. */
    if (vm->IdeTaskFile[IDE_COUNT] == vm->BootDiskSectorsPerTrack &&
        (vm->IdeTaskFile[IDE_DRIVE] & 15u) + 1u == vm->BootDiskHeads)
      break;
    __attribute__((fallthrough)); /* unsupported geometry */
  default:
    vm->IdeStatus |= IDE_ERR;
    vm->IdeTaskFile[IDE_ERROR] = 4u;
    break;
  }
  dos_ide_irq(vm, TRUE);
}

static void dos_ide_finish_sector(DOS_VM *vm) {
  BOOLEAN writing = dos_ide_writing(vm);
  if (vm->IdeCommand == 0xecu) {
    vm->IdeStatus = IDE_READY;
    return;
  }
  if (writing) {
    memcpy(vm->BootDisk + vm->IdeLba * 512u, vm->IdeSector,
           (SIZE_T)vm->IdeBlockSectors * 512u);
    vm->BootDiskDirty = TRUE;
  }
  if (vm->IdeBlockSectors > vm->IdeRemaining)
    vm->IdeBlockSectors = (U8)vm->IdeRemaining;
  vm->IdeRemaining = (U16)(vm->IdeRemaining - vm->IdeBlockSectors);
  vm->IdeTaskFile[IDE_COUNT] = (U8)vm->IdeRemaining;
  if (vm->IdeRemaining) {
    vm->IdeLba += vm->IdeBlockSectors;
    dos_ide_set_address(vm, vm->IdeLba, !!(vm->IdeTaskFile[IDE_DRIVE] & 0x40u));
    dos_ide_prepare_block(vm);
  } else {
    vm->IdeStatus = IDE_READY;
    vm->IdeBlockSectors = 0;
  }
  if (writing || vm->IdeRemaining) dos_ide_irq(vm, TRUE);
}

U32 DosIdeRead(DOS_VM *vm, U16 port, unsigned width) {
  U8 reg = port == 0x3f6u ? IDE_STATUS : (U8)(port - 0x1f0u);
  if (vm->IdeTaskFile[IDE_DRIVE] & 0x10u) return 0;
  if (reg == IDE_STATUS) {
    if (port == 0x1f7u) dos_ide_irq(vm, FALSE);
    return vm->IdeStatus;
  }
  if (reg != IDE_DATA) return vm->IdeTaskFile[reg];
  if (!(vm->IdeStatus & IDE_DRQ) || dos_ide_writing(vm)) return 0xffffffffu;
  U32 value = 0;
  U32 block_bytes = (U32)vm->IdeBlockSectors * 512u;
  for (unsigned byte = 0; byte < width / 8u; byte++) {
    if (vm->IdeOffset >= block_bytes) break;
    value |= (U32)vm->IdeSector[vm->IdeOffset++] << (byte * 8u);
  }
  if (vm->IdeOffset == block_bytes) dos_ide_finish_sector(vm);
  return value;
}

void DosIdeWrite(DOS_VM *vm, U16 port, U32 value, unsigned width) {
  if (port == 0x3f6u) {
    U8 previous = vm->IdeControl;
    vm->IdeControl = (U8)value;
    if (vm->IdeControl & 4u) {
      vm->IdeStatus = 0x80u;
      dos_ide_irq(vm, FALSE);
    } else if (previous & 4u) {
      DosIdeReset(vm);
    } else if (vm->IdeControl & 2u) {
      dos_ide_irq(vm, FALSE);
    }
    return;
  }
  U8 reg = (U8)(port - 0x1f0u);
  if (reg == IDE_DRIVE) {
    vm->IdeTaskFile[reg] = (U8)value;
    return;
  }
  if (vm->IdeTaskFile[IDE_DRIVE] & 0x10u) return;
  if (reg == IDE_STATUS) {
    dos_ide_command(vm, (U8)value);
    return;
  }
  if (reg != IDE_DATA) {
    vm->IdeTaskFile[reg] = (U8)value;
    return;
  }
  if (!(vm->IdeStatus & IDE_DRQ) || !dos_ide_writing(vm)) return;
  U32 block_bytes = (U32)vm->IdeBlockSectors * 512u;
  for (unsigned byte = 0; byte < width / 8u; byte++) {
    if (vm->IdeOffset >= block_bytes) break;
    vm->IdeSector[vm->IdeOffset++] = (U8)(value >> (byte * 8u));
  }
  if (vm->IdeOffset == block_bytes) dos_ide_finish_sector(vm);
}
