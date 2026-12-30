/* Drive the kernel cache with overlapping misses on a synchronous RAM disk. */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <svindows/Ke.h>
#include "../../kernel/io/BlockCache.c"

static UINT8 disk[256][ATA_SECTOR_SIZE];
static _Thread_local KTHREAD thread;
static pthread_barrier_t start;

PKTHREAD KeGetCurrentThread(void) { return &thread; }

UINT64 KiAcquireRawSpinLock(PKSPIN_LOCK lock)
{
    while (__atomic_exchange_n(&lock->Held, 1, __ATOMIC_ACQUIRE))
        sched_yield();
    return 0;
}

void KiReleaseRawSpinLock(PKSPIN_LOCK lock, UINT64 state)
{
    (void)state;
    __atomic_store_n(&lock->Held, 0, __ATOMIC_RELEASE);
}

BOOLEAN IoDiskReadSectors(UINT32 lba, UINT8 count, void *buffer)
{
    assert(count == 1 && lba < 256);
    memcpy(buffer, disk[lba], ATA_SECTOR_SIZE / 2);
    sched_yield();
    memcpy((UINT8 *)buffer + ATA_SECTOR_SIZE / 2,
           disk[lba] + ATA_SECTOR_SIZE / 2, ATA_SECTOR_SIZE / 2);
    return TRUE;
}

BOOLEAN IoDiskWriteSectors(UINT32 lba, UINT8 count, const void *buffer)
{
    assert(count == 1 && lba < 256);
    memcpy(disk[lba], buffer, ATA_SECTOR_SIZE);
    return TRUE;
}

BOOLEAN IoDiskFlush(void) { return TRUE; }

static void *reader(void *arg)
{
    UINT8 data[ATA_SECTOR_SIZE];
    UINT32 sector = *(UINT32 *)arg;
    pthread_barrier_wait(&start);
    for (unsigned i = 0; i < 10000; ++i) {
        sector = (sector + 73) % 256;
        assert(IoBlockReadSectors(sector, 1, data));
        assert(!memcmp(data, disk[sector], sizeof(data)));
    }
    return NULL;
}

static void *other_writer(void *arg)
{
    assert(!IoBlockBeginTransaction());
    assert(!IoBlockWriteSectors(1, 1, arg));
    assert(!IoBlockCommitTransaction());
    assert(!IoBlockRollbackTransaction());
    return NULL;
}

int main(void)
{
    pthread_t workers[4];
    UINT32 seeds[] = {0, 64, 128, 192};
    for (unsigned i = 0; i < 256; ++i)
        memset(disk[i], i, ATA_SECTOR_SIZE);
    assert(!pthread_barrier_init(&start, NULL, 4));
    for (unsigned i = 0; i < 4; ++i)
        assert(!pthread_create(&workers[i], NULL, reader, &seeds[i]));
    for (unsigned i = 0; i < 4; ++i)
        assert(!pthread_join(workers[i], NULL));
    pthread_barrier_destroy(&start);

    UINT8 data[ATA_SECTOR_SIZE];
    assert(IoBlockBeginTransaction());
    assert(IoBlockWriteSectors(1, 1, disk[2]));
    assert(!pthread_create(&workers[0], NULL, other_writer, disk[3]));
    assert(!pthread_join(workers[0], NULL));
    IoBlockSetWriteFault(0);
    assert(!IoBlockCommitTransaction());
    assert(IoBlockRollbackTransaction());
    assert(IoBlockReadSectors(1, 1, data));
    for (unsigned i = 0; i < sizeof(data); ++i)
        assert(data[i] == 1 && disk[1][i] == 1);
    puts("Block cache passed 40000 concurrent reads and transaction rollback");
}
