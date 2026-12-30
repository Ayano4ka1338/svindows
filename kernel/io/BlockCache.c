/*
 * io/BlockCache.c - small write-back cache for the boot disk.
 *
 * Disk requests complete synchronously. A cache entry is only valid while
 * holding the cache lock, including the copy to or from the caller.
 * Dirty entries remain memory-resident until an explicit flush, close-time
 * filesystem flush, or dirty eviction. Reads always observe cached writes.
 */
#include <svindows/Io.h>
#include <svindows/Ke.h>
#include <svindows/Rtl.h>

#define IO_BLOCK_CACHE_ENTRIES 64
/* Large APK installs replace and delete multi-megabyte temporary files.
 * Their FAT chains can touch far more than 64 distinct FAT sectors. Keep a
 * separate, larger undo log while the data cache stays small. */
#define IO_BLOCK_TRANSACTION_BACKUPS 2048
#ifndef IO_FAULT_AFTER_WRITES
#define IO_FAULT_AFTER_WRITES (-1)
#endif

typedef struct _IO_BLOCK_CACHE_ENTRY {
    UINT32 Lba;
    UINT32 Stamp;
    BOOLEAN Valid;
    BOOLEAN Dirty;
    UINT8 Data[ATA_SECTOR_SIZE];
} IO_BLOCK_CACHE_ENTRY;

typedef struct _IO_BLOCK_BACKUP {
    UINT32 Lba;
    UINT8 Data[ATA_SECTOR_SIZE];
} IO_BLOCK_BACKUP;

static KSPIN_LOCK g_block_lock;
static PKTHREAD g_transaction_owner;
static IO_BLOCK_CACHE_ENTRY g_block_cache[IO_BLOCK_CACHE_ENTRIES];
static UINT32 g_block_stamp;
static INT64 g_write_fault_after = IO_FAULT_AFTER_WRITES;
static INT64 g_physical_write_count;
static IO_BLOCK_BACKUP g_transaction_backup[IO_BLOCK_TRANSACTION_BACKUPS];
static UINT32 g_transaction_count;
static BOOLEAN g_transaction_active;

static BOOLEAN IopWriteSector(UINT32 lba, const void *data)
{
    if (g_write_fault_after == 0) {
        /* One-shot failure: later writes remain available to rollback paths. */
        g_write_fault_after = -1;
        return FALSE;
    }
    if (!IoDiskWriteSectors(lba, 1, data))
        return FALSE;
    g_physical_write_count++;
    if (g_write_fault_after > 0)
        g_write_fault_after--;
    return TRUE;
}

void IoBlockSetWriteFault(INT64 count)
{
    UINT64 state = KiAcquireRawSpinLock(&g_block_lock);
    g_write_fault_after = count;
    KiReleaseRawSpinLock(&g_block_lock,state);
}

INT64 IoBlockGetWriteCount(void)
{
    UINT64 state = KiAcquireRawSpinLock(&g_block_lock);
    INT64 count = g_physical_write_count;
    KiReleaseRawSpinLock(&g_block_lock,state);
    return count;
}

static IO_BLOCK_CACHE_ENTRY *IopFindBlock(UINT32 lba)
{
    for (UINT32 i = 0; i < IO_BLOCK_CACHE_ENTRIES; i++)
        if (g_block_cache[i].Valid && g_block_cache[i].Lba == lba)
            return &g_block_cache[i];
    return NULL;
}

static IO_BLOCK_CACHE_ENTRY *IopAcquireBlock(UINT32 lba, BOOLEAN load)
{
    IO_BLOCK_CACHE_ENTRY *entry = IopFindBlock(lba);
    if (entry) {
        entry->Stamp = ++g_block_stamp;
        return entry;
    }

    entry = &g_block_cache[0];
    for (UINT32 i = 0; i < IO_BLOCK_CACHE_ENTRIES; i++) {
        if (!g_block_cache[i].Valid) {
            entry = &g_block_cache[i];
            break;
        }
        if (g_block_cache[i].Stamp < entry->Stamp)
            entry = &g_block_cache[i];
    }
    if (entry->Valid && entry->Dirty) {
        if (!IopWriteSector(entry->Lba, entry->Data) ||
            !IoDiskFlush())
            return NULL;
        entry->Dirty = FALSE;
    }
    /* A failed ATA read may partially overwrite the buffer. Do not leave
     * those bytes published under the evicted block's old identity. */
    entry->Valid = FALSE;
    if (load && !IoDiskReadSectors(lba, 1, entry->Data))
        return NULL;
    entry->Lba = lba;
    entry->Stamp = ++g_block_stamp;
    entry->Valid = TRUE;
    entry->Dirty = FALSE;
    return entry;
}

BOOLEAN IoBlockReadSectors(UINT32 lba, UINT8 count, void *buffer)
{
    if (!count || !buffer)
        return FALSE;
    UINT8 *out = (UINT8 *)buffer;
    for (UINT32 i = 0; i < count; i++) {
        UINT64 state = KiAcquireRawSpinLock(&g_block_lock);
        IO_BLOCK_CACHE_ENTRY *entry = IopAcquireBlock(lba + i, TRUE);
        if (entry) memcpy(out + i * ATA_SECTOR_SIZE, entry->Data, ATA_SECTOR_SIZE);
        KiReleaseRawSpinLock(&g_block_lock,state);
        if (!entry) return FALSE;
    }
    return TRUE;
}

static BOOLEAN IopWriteSectorsLocked(UINT32 lba, UINT8 count, const void *buffer)
{
    if (!count || !buffer)
        return FALSE;
    if (g_transaction_active && g_transaction_owner != KeGetCurrentThread()) return FALSE;
    const UINT8 *in = (const UINT8 *)buffer;
    for (UINT32 i = 0; i < count; i++) {
        UINT32 sector = lba + i;
        IO_BLOCK_CACHE_ENTRY *entry = IopAcquireBlock(sector,
                                                       g_transaction_active);
        if (!entry)
            return FALSE;
        if (g_transaction_active) {
            BOOLEAN saved = FALSE;
            for (UINT32 j = 0; j < g_transaction_count; j++) {
                if (g_transaction_backup[j].Lba == sector) {
                    saved = TRUE;
                    break;
                }
            }
            if (!saved) {
                if (g_transaction_count == IO_BLOCK_TRANSACTION_BACKUPS)
                    return FALSE;
                IO_BLOCK_BACKUP *backup =
                    &g_transaction_backup[g_transaction_count++];
                backup->Lba = sector;
                memcpy(backup->Data, entry->Data, ATA_SECTOR_SIZE);
            }
        }
        memcpy(entry->Data, in + i * ATA_SECTOR_SIZE, ATA_SECTOR_SIZE);
        entry->Dirty = TRUE;
    }
    return TRUE;
}

static BOOLEAN IopFlushLocked(void)
{
    BOOLEAN dirty = FALSE;
    for (UINT32 i = 0; i < IO_BLOCK_CACHE_ENTRIES; i++) {
        IO_BLOCK_CACHE_ENTRY *entry = &g_block_cache[i];
        if (!entry->Valid || !entry->Dirty)
            continue;
        dirty = TRUE;
        if (!IopWriteSector(entry->Lba, entry->Data))
            return FALSE;
    }
    if (dirty && !IoDiskFlush())
        return FALSE;
    for (UINT32 i = 0; i < IO_BLOCK_CACHE_ENTRIES; i++)
        g_block_cache[i].Dirty = FALSE;
    return TRUE;
}

static BOOLEAN IopBeginTransactionLocked(void)
{
    if (g_transaction_active)
        return FALSE;
    g_transaction_count = 0;
    g_transaction_owner = KeGetCurrentThread();
    g_transaction_active = TRUE;
    return TRUE;
}

static BOOLEAN IopCommitTransactionLocked(void)
{
    if (!g_transaction_active || g_transaction_owner != KeGetCurrentThread())
        return FALSE;
    if (!IopFlushLocked())
        return FALSE;
    g_transaction_owner = NULL;
    g_transaction_active = FALSE;
    g_transaction_count = 0;
    return TRUE;
}

static BOOLEAN IopRollbackTransactionLocked(void)
{
    if (!g_transaction_active || g_transaction_owner != KeGetCurrentThread())
        return FALSE;
    for (UINT32 i = 0; i < g_transaction_count; i++) {
        IO_BLOCK_BACKUP *backup = &g_transaction_backup[i];
        IO_BLOCK_CACHE_ENTRY *entry = IopAcquireBlock(backup->Lba, FALSE);
        if (!entry)
            return FALSE;
        memcpy(entry->Data, backup->Data, ATA_SECTOR_SIZE);
        entry->Dirty = TRUE;
    }
    if (!IopFlushLocked())
        return FALSE;
    g_transaction_owner = NULL;
    g_transaction_active = FALSE;
    g_transaction_count = 0;
    return TRUE;
}

BOOLEAN IoBlockWriteSectors(UINT32 lba, UINT8 count, const void *buffer)
{
    UINT64 state = KiAcquireRawSpinLock(&g_block_lock);
    BOOLEAN ok = IopWriteSectorsLocked(lba,count,buffer);
    KiReleaseRawSpinLock(&g_block_lock,state);
    return ok;
}

BOOLEAN IoBlockFlush(void)
{
    UINT64 state = KiAcquireRawSpinLock(&g_block_lock);
    BOOLEAN ok = IopFlushLocked();
    KiReleaseRawSpinLock(&g_block_lock,state);
    return ok;
}

BOOLEAN IoBlockBeginTransaction(void)
{
    UINT64 state = KiAcquireRawSpinLock(&g_block_lock);
    BOOLEAN ok = IopBeginTransactionLocked();
    KiReleaseRawSpinLock(&g_block_lock,state);
    return ok;
}

BOOLEAN IoBlockCommitTransaction(void)
{
    UINT64 state = KiAcquireRawSpinLock(&g_block_lock);
    BOOLEAN ok = IopCommitTransactionLocked();
    KiReleaseRawSpinLock(&g_block_lock,state);
    return ok;
}

BOOLEAN IoBlockRollbackTransaction(void)
{
    UINT64 state = KiAcquireRawSpinLock(&g_block_lock);
    BOOLEAN ok = IopRollbackTransactionLocked();
    KiReleaseRawSpinLock(&g_block_lock,state);
    return ok;
}
