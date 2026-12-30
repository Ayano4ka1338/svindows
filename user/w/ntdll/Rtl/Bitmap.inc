/* RTL_BITMAP borrows an array of 32-bit words. Bits outside the declared
 * length, including unused bits in the last word, belong to the caller. */
typedef struct {
    UINT32 SizeOfBitMap;
    UINT32 *Buffer;
} SV_RTL_BITMAP;

void RtlInitializeBitMap(SV_RTL_BITMAP *map, UINT32 *buffer, UINT32 bits)
{
    map->SizeOfBitMap = bits;
    map->Buffer = buffer;
}

static void bitmap_range(SV_RTL_BITMAP *map, UINT32 start, UINT32 count, int set)
{
    if (start > map->SizeOfBitMap || count > map->SizeOfBitMap - start) return;
    while (count) {
        UINT32 offset = start & 31, n = 32 - offset;
        if (n > count) n = count;
        UINT32 mask = (0xffffffffu >> (32 - n)) << offset;
        if (set) map->Buffer[start >> 5] |= mask;
        else map->Buffer[start >> 5] &= ~mask;
        start += n;
        count -= n;
    }
}

void RtlClearBits(SV_RTL_BITMAP *map, UINT32 start, UINT32 count)
{ bitmap_range(map, start, count, 0); }

void RtlSetBits(SV_RTL_BITMAP *map, UINT32 start, UINT32 count)
{ bitmap_range(map, start, count, 1); }

UINT32 RtlFindClearBits(SV_RTL_BITMAP *map, UINT32 count, UINT32 hint)
{
    if (count > map->SizeOfBitMap) return 0xffffffffu;
    if (hint >= map->SizeOfBitMap) hint = 0;
    if (!count) return hint & ~7u;
    UINT32 last = map->SizeOfBitMap - count;
    for (UINT32 start = hint;; start = 0) {
        while (start <= last) {
            UINT32 end = start + count, i = start;
            while (i < end) {
                UINT32 bits = map->Buffer[i >> 5] >> (i & 31);
                UINT32 span = 32 - (i & 31);
                if (span > end - i) span = end - i;
                if (bits && (UINT32)__builtin_ctz(bits) < span) {
                    start = i + __builtin_ctz(bits) + 1;
                    break;
                }
                i += span;
            }
            if (i == end) return start;
        }
        if (!hint) break;
        if (last >= hint) last = hint - 1;
        hint = 0;
    }
    return 0xffffffffu;
}

UINT32 RtlFindClearBitsAndSet(SV_RTL_BITMAP *map, UINT32 count, UINT32 hint)
{
    UINT32 start = RtlFindClearBits(map, count, hint);
    if (start != 0xffffffffu) RtlSetBits(map, start, count);
    return start;
}
