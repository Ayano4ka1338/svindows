#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef uint32_t UINT32;
#include "../../user/w/ntdll/Rtl/Bitmap.inc"

static unsigned find(const unsigned char *bits, unsigned size, unsigned count, unsigned hint)
{
    if (hint >= size) hint = 0;
    if (!count) return hint & ~7u;
    for (unsigned i = 0; i < size; i++) {
        unsigned start = (i + hint) % size;
        if (start + count > size) continue;
        unsigned n = 0;
        while (n < count && !bits[start+n]) n++;
        if (n == count) return start;
    }
    return UINT32_MAX;
}

int main(void)
{
    for (unsigned size = 0; size <= 129; size++) {
        UINT32 words[5];
        memset(words,0xff,sizeof(words));
        unsigned char bits[160];
        memset(bits,1,sizeof(bits));
        SV_RTL_BITMAP map;
        RtlInitializeBitMap(&map,words,size);
        for (unsigned i = 0; i < 500; ++i) {
            unsigned start = rand() % (size+1), n = rand() % (size-start+1);
            if (i & 1) RtlSetBits(&map,start,n);
            else RtlClearBits(&map,start,n);
            memset(bits+start,i&1,n);
            unsigned hint = rand() % 160, count = rand() % 66;
            unsigned expected = find(bits,size,count,hint);
            assert(RtlFindClearBitsAndSet(&map,count,hint) == expected);
            if (expected != UINT32_MAX) memset(bits+expected,1,count);
            for (unsigned j = 0; j < 160; ++j)
                assert(((words[j/32] >> (j%32)) & 1) == bits[j]);
        }
    }
}
