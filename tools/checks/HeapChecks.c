/* Exercise the actual kernel32 heap with concurrent callers and host VM stubs. */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define __declspec(x)
#define NT_INVALID_HANDLE ((void *)-1)
#define NT_SUCCESS(s) ((s) >= 0)
#define HEAP_ZERO_MEMORY 8
typedef void *HANDLE, *LPVOID;
typedef uint32_t DWORD;
typedef int BOOL, NTSTATUS;
typedef uint64_t SIZE_T, ULONGLONG;
static struct { void *ProcessHeap; } peb;
#define NtCurrentPeb() (&peb)
static void SetLastError(int error) { (void)error; }
static int ntstatus_to_win32(int status) { return status; }
static void *nt_alloc(ULONGLONG size) { return calloc(1, size); }
static NTSTATUS NtFreeVirtualMemory(HANDLE process, void **base, ULONGLONG *size, DWORD type)
{
    assert(process == NT_INVALID_HANDLE && !*size && type == 0x8000);
    free(*base);
    return 0;
}
NTSTATUS NtYieldExecution(void) { return sched_yield(); }

#include "../../user/w/kernel32/ProcessHeap.inc"

enum { THREADS = 8, SLOTS = 24 };
static pthread_barrier_t start;
static HANDLE heaps[THREADS];
static void *exercise(void *arg)
{
    uintptr_t id = (uintptr_t)arg;
    pthread_barrier_wait(&start);
    HANDLE heap = heaps[id] = GetProcessHeap();
    assert(heap);
    unsigned char *blocks[SLOTS] = {0};
    size_t sizes[SLOTS] = {0};
    unsigned seed = 173 + id;
    for (unsigned i = 0; i < 5000; ++i) {
        unsigned j = rand_r(&seed) % SLOTS;
        unsigned char tag = 1 + id * SLOTS + j;
        size_t n = 1 + rand_r(&seed) % 1200;
        unsigned char *p = blocks[j];
        size_t old = sizes[j];
        if (p) {
            assert(HeapSize(heap, 0, p) == old);
            for (size_t k = 0; k < old; ++k) assert(p[k] == tag);
            if (i % 3 == 0) {
                assert(HeapFree(heap, 0, p));
                blocks[j] = NULL;
                sizes[j] = 0;
                continue;
            }
            p = HeapReAlloc(heap, HEAP_ZERO_MEMORY, p, n);
        } else p = HeapAlloc(heap, HEAP_ZERO_MEMORY, n);
        assert(p && !((uintptr_t)p & 15));
        for (size_t k = 0; k < n; ++k) assert(p[k] == (k < old ? tag : 0));
        memset(p, tag, n);
        blocks[j] = p;
        sizes[j] = n;
    }
    for (int i = 0; i < SLOTS; ++i) assert(HeapFree(heap, 0, blocks[i]));
    return NULL;
}

int main(void)
{
    pthread_t workers[THREADS];
    pthread_barrier_init(&start, NULL, THREADS);
    for (uintptr_t i = 0; i < THREADS; ++i)
        assert(!pthread_create(&workers[i], NULL, exercise, (void *)i));
    for (int i = 0; i < THREADS; ++i) assert(!pthread_join(workers[i], NULL));
    for (int i = 0; i < THREADS; ++i) assert(heaps[i] == peb.ProcessHeap);
    assert(HeapValidate(GetProcessHeap(), 0, NULL));
    assert(!HeapDestroy(GetProcessHeap()));
    HANDLE other = HeapCreate(0, 64, 0);
    void *p = HeapAlloc(other, 0, 64);
    assert(p && !HeapFree(GetProcessHeap(), 0, p));
    assert(!HeapReAlloc(other, 0x10, p, 4096));
    assert(HeapSize(other, 0, p) == 64);
    assert(!HeapAlloc(other, 0, (SIZE_T)-1));
    assert(!HeapFree(other, 0, (char *)p + 16));
    BLOCK *header = (BLOCK *)p - 1;
    SIZE_T saved = header->size;
    header->size = 0x007200650072006fULL;
    assert(!HeapValidate(other, 0, NULL));
    assert(!HeapAlloc(other, 0, 0x210));
    header->size = saved;
    assert(HeapValidate(other, 0, NULL));
    assert(HeapFree(other, 0, p) && !HeapFree(other, 0, p));
    assert(HeapDestroy(other));
    assert(!HeapValidate(other, 0, NULL));
    puts("PASS concurrent heap initialization, split, grow, resize and free");
}
