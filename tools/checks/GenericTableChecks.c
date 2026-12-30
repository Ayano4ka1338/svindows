/* Host-side ABI and splay tree invariants for the freestanding NTDLL code. */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t BYTE;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef size_t SIZE_T;
#define TRUE 1
#define FALSE 0
#include "../../user/w/ntdll/Rtl/GenericTable.inc"

static int compare(GT_TABLE *t, const void *a, const void *b)
{
    (void)t;
    int x = *(const int *)a, y = *(const int *)b;
    return x < y ? 0 : x > y ? 1 : 2;
}

static void *allocate(GT_TABLE *t, LONG size)
{
    return t->context ? NULL : malloc(size);
}

static void release(GT_TABLE *t, void *memory)
{
    (void)t;
    free(memory);
}

int main(void)
{
    GT_TABLE t;
    RtlInitializeGenericTable(&t, compare, allocate, release, NULL);
    BYTE present[97] = {0}, created = 1;
    unsigned count = 0;
    int key = 0;
    t.context = &key;
    assert(!RtlInsertElementGenericTable(&t, &key, sizeof(key), &created) && !created);
    t.context = NULL;
    srand(314);
    for (unsigned step = 0; step < 10000; ++step) {
        key = rand() % 97;
        if (rand() % 2) {
            int *value = RtlInsertElementGenericTable(&t, &key, sizeof(key), &created);
            assert(value && *value == key && created == !present[key]);
            count += created;
            present[key] = 1;
        } else {
            assert(RtlDeleteElementGenericTable(&t, &key) == present[key]);
            count -= present[key];
            present[key] = 0;
        }
        assert(RtlNumberGenericTableElements(&t) == count);
        assert(RtlIsGenericTableEmpty(&t) == !count);
        key = rand() % 97;
        assert(!!RtlLookupElementGenericTable(&t, &key) == present[key]);
        GT_NODE *cursor = NULL, *root = t.root;
        assert(!root || root->parent == root);
        for (int i = 0; i < 97; ++i) if (present[i]) {
            int *value = RtlEnumerateGenericTableWithoutSplaying(&t, &cursor);
            assert(value && *value == i && t.root == root);
        }
        assert(!RtlEnumerateGenericTableWithoutSplaying(&t, &cursor));
        unsigned links = 0;
        for (GT_LIST *l = t.order.next; l != &t.order; l = l->next) {
            assert(l->prev->next == l && l->next->prev == l);
            assert(++links <= count);
        }
        assert(links == count);
    }
    for (key = 0; key < 97; ++key) RtlDeleteElementGenericTable(&t, &key);
    assert(RtlIsGenericTableEmpty(&t));
}
