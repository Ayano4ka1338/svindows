/* The count and pointer array are the public prefix read by the DPA macros. */
typedef struct {
    int Count;
    void **Pointers;
    HANDLE Heap;
    int Grow, Capacity;
} SV_DPA;

typedef int (*SV_DPA_COMPARE)(void *, void *, LPARAM);
__declspec(dllimport) void *HeapReAlloc(HANDLE, DWORD, void *, ULONG_PTR);

COMCTL32_API SV_DPA *DPA_CreateEx(int grow, HANDLE heap)
{
    if (grow < 8) grow = 8;
    if (!heap) heap = GetProcessHeap();
    SV_DPA *array = HeapAlloc(heap, 8, sizeof(*array));
    if (!array) return 0;
    array->Heap = heap;
    array->Grow = grow;
    return array;
}

COMCTL32_API SV_DPA *DPA_Create(int grow)
{
    return DPA_CreateEx(grow, 0);
}

COMCTL32_API void *DPA_GetPtr(SV_DPA *array, int index)
{
    return array && index >= 0 && index < array->Count ? array->Pointers[index] : 0;
}

COMCTL32_API void *DPA_DeletePtr(SV_DPA *array, int index)
{
    if (!array || index < 0 || index >= array->Count) return 0;
    void *previous = array->Pointers[index];
    for (int i = index + 1; i < array->Count; ++i)
        array->Pointers[i - 1] = array->Pointers[i];
    array->Pointers[--array->Count] = 0;
    return previous;
}

COMCTL32_API BOOL DPA_Destroy(SV_DPA *array)
{
    if (!array) return FALSE;
    HANDLE heap = array->Heap;
    if (array->Pointers) HeapFree(heap, 0, array->Pointers);
    return HeapFree(heap, 0, array);
}

typedef int (*SV_DPA_ENUM)(void *, void *);

COMCTL32_API void DPA_EnumCallback(SV_DPA *array, SV_DPA_ENUM visit, void *context)
{
    if (!array || !visit) return;
    for (int i = 0; i < array->Count; ++i)
        if (!visit(array->Pointers[i], context)) break;
}

COMCTL32_API void DPA_DestroyCallback(SV_DPA *array, SV_DPA_ENUM visit, void *context)
{
    DPA_EnumCallback(array, visit, context);
    DPA_Destroy(array);
}

COMCTL32_API SV_DPA *DPA_Clone(SV_DPA *source, SV_DPA *dest)
{
    if (!source || source == dest) return source;
    BOOL owned = !dest;
    if (owned) dest = DPA_CreateEx(source->Grow, source->Heap);
    if (!dest) return 0;
    if (source->Count > dest->Capacity) {
        void **copy = HeapAlloc(dest->Heap, 0, sizeof(void *) * (ULONG_PTR)source->Count);
        if (!copy) {
            if (owned) DPA_Destroy(dest);
            return 0;
        }
        if (dest->Pointers) HeapFree(dest->Heap, 0, dest->Pointers);
        dest->Pointers = copy;
        dest->Capacity = source->Count;
    }
    for (int i = 0; i < source->Count; ++i) dest->Pointers[i] = source->Pointers[i];
    dest->Count = source->Count;
    return dest;
}

COMCTL32_API BOOL DPA_DeleteAllPtrs(SV_DPA *array)
{
    if (!array) return FALSE;
    for (int i = 0; i < array->Count; i++) array->Pointers[i] = 0;
    array->Count = 0;
    return TRUE;
}

static BOOL dpa_reserve(SV_DPA *array, int count, int grow)
{
    ULONG_PTR capacity = ((ULONG_PTR)count + grow - 1) / grow * grow;
    if (capacity <= (ULONG_PTR)array->Capacity) return TRUE;
    if (capacity > 0x7fffffff) return FALSE;
    ULONG_PTR bytes = capacity * sizeof(void *);
    void **data = array->Pointers ? HeapReAlloc(array->Heap, 8, array->Pointers, bytes)
                                  : HeapAlloc(array->Heap, 8, bytes);
    if (!data) return FALSE;
    array->Pointers = data;
    array->Capacity = (int)capacity;
    return TRUE;
}

COMCTL32_API BOOL DPA_Grow(SV_DPA *array, int grow)
{
    if (!array) return FALSE;
    if (grow < 8) grow = 8;
    if (!dpa_reserve(array, array->Capacity ? array->Capacity : 1, grow)) return FALSE;
    array->Grow = grow;
    return TRUE;
}

COMCTL32_API int DPA_GetPtrIndex(SV_DPA *array, const void *value)
{
    if (array)
        for (int i = 0; i < array->Count; ++i)
            if (array->Pointers[i] == value) return i;
    return -1;
}

COMCTL32_API BOOL DPA_SetPtr(SV_DPA *array, int index, void *value)
{
    if (!array || index < 0 || index == 0x7fffffff ||
        !dpa_reserve(array, index + 1, array->Grow)) return FALSE;
    while (array->Count < index) array->Pointers[array->Count++] = 0;
    array->Pointers[index] = value;
    if (array->Count == index) ++array->Count;
    return TRUE;
}

COMCTL32_API int DPA_Search(SV_DPA *array, void *value, int start,
                           SV_DPA_COMPARE compare, LPARAM context, unsigned options)
{
    enum { SORTED = 1, INSERT_BEFORE = 2, INSERT_AFTER = 4 };
    if (!array || !compare || !value) return -1;
    if (!(options & SORTED)) {
        for (int i = start < 0 ? 0 : start; i < array->Count; ++i)
            if (!compare(value, array->Pointers[i], context)) return i;
        return -1;
    }
    int low = 0, high = array->Count;
    while (low < high) {
        int mid = low + (high - low - 1) / 2;
        int order = compare(value, array->Pointers[mid], context);
        if (!order) return mid;
        if (order < 0) high = mid;
        else low = mid + 1;
    }
    return options & (INSERT_BEFORE | INSERT_AFTER) ? low : -1;
}

COMCTL32_API int DPA_InsertPtr(SV_DPA *array, int index, void *value)
{
    if (!array || index < 0 || array->Count == 0x7fffffff) return -1;
    if (index > array->Count) index = array->Count;
    if (!dpa_reserve(array, array->Count + 1, array->Grow)) return -1;
    for (int i = array->Count; i > index; i--)
        array->Pointers[i] = array->Pointers[i - 1];
    array->Pointers[index] = value;
    array->Count++;
    return index;
}

static void dpa_merge(void **items, void **scratch, int first, int last,
                      SV_DPA_COMPARE compare, LPARAM context)
{
    if (last - first < 2) return;
    int middle = first + (last - first) / 2;
    dpa_merge(items, scratch, first, middle, compare, context);
    dpa_merge(items, scratch, middle, last, compare, context);

    int left = first, right = middle;
    for (int i = first; i < last; i++) {
        if (right == last || (left < middle && compare(items[left], items[right], context) <= 0))
            scratch[i] = items[left++];
        else
            scratch[i] = items[right++];
    }
    for (int i = first; i < last; i++) items[i] = scratch[i];
}

COMCTL32_API BOOL DPA_Sort(SV_DPA *array, SV_DPA_COMPARE compare, LPARAM context)
{
    if (!array || !compare) return FALSE;
    if (array->Count < 2) return TRUE;
    void **scratch = HeapAlloc(array->Heap, 0, (ULONG_PTR)array->Count * sizeof(void *));
    if (!scratch) return FALSE;
    dpa_merge(array->Pointers, scratch, 0, array->Count, compare, context);
    HeapFree(array->Heap, 0, scratch);
    return TRUE;
}

COMCTL32_API BOOL Str_SetPtrW(WCHAR **slot, const WCHAR *text)
{
    if (!slot) return FALSE;
    WCHAR *copy = 0;
    if (text) {
        ULONG_PTR size = 1;
        while (text[size - 1]) size++;
        copy = SvComctlAlloc(size * sizeof(*copy));
        if (!copy) return FALSE;
        for (ULONG_PTR i = 0; i < size; i++) copy[i] = text[i];
    }
    SvComctlFree(*slot);
    *slot = copy;
    return TRUE;
}
