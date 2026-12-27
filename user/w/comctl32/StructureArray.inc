/* DSA_GetItemCount reads the first int directly. Unlike DPA, a DSA owns
 * the bytes of each fixed-size record, including padding. */
typedef struct {
    int Count;
    unsigned char *Data;
    int Capacity, Size, Grow;
} SV_DSA;

static void dsa_move(unsigned char *dst, const unsigned char *src, ULONG_PTR bytes)
{
    if ((ULONG_PTR)dst > (ULONG_PTR)src) {
        while (bytes) { --bytes; dst[bytes] = src[bytes]; }
    } else {
        for (ULONG_PTR i = 0; i < bytes; ++i) dst[i] = src[i];
    }
}

COMCTL32_API SV_DSA *DSA_Create(int size, int grow)
{
    if (size <= 0) return 0;
    SV_DSA *a = SvComctlAlloc(sizeof(*a));
    if (a) {
        a->Size = size;
        a->Grow = grow > 0 ? grow : 1;
    }
    return a;
}

COMCTL32_API BOOL DSA_DeleteAllItems(SV_DSA *a)
{
    if (!a) return FALSE;
    SvComctlFree(a->Data);
    a->Data = 0;
    a->Count = a->Capacity = 0;
    return TRUE;
}

COMCTL32_API BOOL DSA_Destroy(SV_DSA *a)
{
    if (!DSA_DeleteAllItems(a)) return FALSE;
    SvComctlFree(a);
    return TRUE;
}

COMCTL32_API void *DSA_GetItemPtr(SV_DSA *a, int index)
{
    if (!a || index < 0 || index >= a->Count) return 0;
    return a->Data + (ULONG_PTR)index * a->Size;
}

COMCTL32_API BOOL DSA_GetItem(SV_DSA *a, int index, void *out)
{
    void *record = DSA_GetItemPtr(a, index);
    if (!record || !out) return FALSE;
    dsa_move(out, record, a->Size);
    return TRUE;
}

static BOOL dsa_store(SV_DSA *a, int index, const void *item, BOOL insert)
{
    if (!a || !item || index < 0) return FALSE;
    int last = insert ? a->Count : index;
    if (last == 0x7fffffff) return FALSE;
    ULONG_PTR size = a->Size, offset = size * index;
    unsigned char *data = a->Data;
    if (last >= a->Capacity) {
        ULONG_PTR capacity = ((ULONG_PTR)last / a->Grow + 1) * a->Grow;
        if (capacity > 0x7fffffff / size) return FALSE;
        data = SvComctlAlloc(size * capacity);
        if (!data) return FALSE;
        dsa_move(data, a->Data, size * a->Count);
        a->Capacity = (int)capacity;
    }
    if (insert) {
        /* The caller can insert an existing record from this same array. */
        if (data == a->Data && (ULONG_PTR)item >= (ULONG_PTR)data + offset &&
            (ULONG_PTR)item < (ULONG_PTR)data + size * a->Count)
            item = (const unsigned char *)item + size;
        dsa_move(data + offset + size, data + offset, size * (a->Count - index));
    }
    dsa_move(data + offset, item, size);
    if (a->Data != data) SvComctlFree(a->Data);
    a->Data = data;
    if (last >= a->Count) a->Count = last + 1;
    return TRUE;
}

COMCTL32_API int DSA_InsertItem(SV_DSA *a, int index, const void *item)
{
    if (!a) return -1;
    if (index > a->Count) index = a->Count;
    return dsa_store(a, index, item, TRUE) ? index : -1;
}

COMCTL32_API BOOL DSA_SetItem(SV_DSA *a, int index, const void *item)
{
    return dsa_store(a, index, item, FALSE);
}

COMCTL32_API int DSA_DeleteItem(SV_DSA *a, int index)
{
    unsigned char *record = DSA_GetItemPtr(a, index);
    if (!record) return -1;
    --a->Count;
    dsa_move(record, record + a->Size, (ULONG_PTR)(a->Count - index) * a->Size);
    return index;
}

COMCTL32_API void DSA_EnumCallback(SV_DSA *a, SV_DPA_ENUM visit, void *context)
{
    if (!a || !visit) return;
    for (int i = 0; i < a->Count; ++i)
        if (!visit(DSA_GetItemPtr(a, i), context)) break;
}

COMCTL32_API void DSA_DestroyCallback(SV_DSA *a, SV_DPA_ENUM visit, void *context)
{
    DSA_EnumCallback(a, visit, context);
    DSA_Destroy(a);
}
