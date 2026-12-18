typedef unsigned short WCHAR;
typedef unsigned char BYTE;
typedef unsigned int UINT;
typedef unsigned long DWORD;
typedef unsigned long long SIZE_T;
typedef long HRESULT;
int _fltused = 0;

__declspec(dllimport) void *GlobalAlloc(unsigned int flags, SIZE_T bytes);
__declspec(dllimport) void *GlobalFree(void *memory);

#define GMEM_FIXED 0
#define VT_EMPTY 0
#define VT_BSTR 8
#define VT_BYREF 0x4000
#define DISP_E_BADVARTYPE ((HRESULT)0x80020008u)

static WCHAR *ole_alloc_bstr(const void *source, UINT bytes)
{
    BYTE *allocation = (BYTE *)GlobalAlloc(GMEM_FIXED,
                                  (SIZE_T)sizeof(DWORD) + bytes + sizeof(WCHAR));
    if (!allocation) return 0;
    *(DWORD *)allocation = bytes;
    WCHAR *result = (WCHAR *)(allocation + sizeof(DWORD));
    if (source && bytes) {
        const BYTE *in = (const BYTE *)source;
        for (UINT i = 0; i < bytes; i++) allocation[sizeof(DWORD) + i] = in[i];
    }
    result[bytes / sizeof(WCHAR)] = 0;
    return result;
}

__declspec(dllexport) WCHAR *SysAllocString(const WCHAR *text)
{
    if (!text) return 0;
    UINT units = 0;
    while (text[units] && units < 0x3fffffffu) units++;
    if (units == 0x3fffffffu) return 0;
    return ole_alloc_bstr(text, units * sizeof(WCHAR));
}

__declspec(dllexport) WCHAR *SysAllocStringByteLen(const char *text,
                                                    UINT length)
{
    return ole_alloc_bstr(text, length);
}

__declspec(dllexport) WCHAR *SysAllocStringLen(const WCHAR *text, UINT length)
{
    if (length >= 0x7fffffffu) return 0;
    return ole_alloc_bstr(text, length * sizeof(WCHAR));
}

__declspec(dllexport) void SysFreeString(WCHAR *text)
{
    if (text) (void)GlobalFree((BYTE *)text - sizeof(DWORD));
}

__declspec(dllexport) UINT SysStringLen(const WCHAR *text)
{
    if (!text) return 0;
    return *(const DWORD *)((const BYTE *)text - sizeof(DWORD)) / sizeof(WCHAR);
}

__declspec(dllexport) UINT SysStringByteLen(const WCHAR *text)
{ return text ? *(const DWORD *)((const BYTE *)text - sizeof(DWORD)) : 0; }
__declspec(dllexport) int SysReAllocStringLen(WCHAR **text,const WCHAR *source,UINT length)
{
    if(!text)return 0;
    WCHAR *replacement=ole_alloc_bstr(source,length*sizeof(WCHAR));
    if(!replacement)return 0;
    if(*text)(void)GlobalFree((BYTE *)*text-sizeof(DWORD));
    *text=replacement;return 1;
}
__declspec(dllexport) int SysReAllocString(WCHAR **text,const WCHAR *source)
{
    UINT length=0;
    if(source){while(source[length]&&length<0x3fffffffu)length++;if(length==0x3fffffffu)return 0;}
    return SysReAllocStringLen(text,source,length);
}

__declspec(dllexport) void VariantInit(void *variant)
{
    if (!variant) return;
    BYTE *p = (BYTE *)variant;
    for (UINT i = 0; i < 24; i++) p[i] = 0;
}

__declspec(dllexport) HRESULT VariantClear(void *variant)
{
    if (!variant) return DISP_E_BADVARTYPE;
    BYTE *p = (BYTE *)variant;
    unsigned short type = *(unsigned short *)p;
    if (!(type & VT_BYREF) && (type & 0x0fff) == VT_BSTR)
        SysFreeString(*(WCHAR **)(p + 8));
    /* Interface variants own one COM reference. The IUnknown vtable starts
     * with QueryInterface/AddRef/Release under the standard COM ABI. */
    else if (!(type & VT_BYREF) && ((type & 0x0fff) == 9 ||
                                   (type & 0x0fff) == 13)) {
        void **object = *(void ***)(p + 8);
        if (object && object[0]) {
            void (**vtable)(void) = (void (**)(void))object[0];
            ((unsigned long long (*)(void *))vtable[2])(object);
        }
    } else if ((type & 0x0fff) > 23 && !(type & VT_BYREF)) {
        return DISP_E_BADVARTYPE;
    }
    VariantInit(variant);
    return 0;
}

__declspec(dllexport) HRESULT VariantCopy(void *destination,const void *source)
{
    if(!destination||!source)return (HRESULT)0x80070057u;
    BYTE *dst=(BYTE *)destination;const BYTE *src=(const BYTE *)source;
    for(UINT i=0;i<24;i++)dst[i]=src[i];return 0;
}
__declspec(dllexport) HRESULT VariantChangeType(void *destination,const void *source,
                                                 unsigned short flags,unsigned short type)
{ (void)source;(void)flags;(void)type;if(destination)VariantInit(destination);return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT VarDateFromStr(const WCHAR *text,unsigned int locale,
                                              unsigned long flags,double *date)
{ (void)text;(void)locale;(void)flags;if(date)*(unsigned long long *)date=0;return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT VarBstrFromCy(long long value,unsigned int locale,
                                             unsigned long flags,WCHAR **text)
{ (void)value;(void)locale;(void)flags;if(text)*text=0;return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT VarBstrFromDate(double value,unsigned int locale,
                                               unsigned long flags,WCHAR **text)
{ (void)value;(void)locale;(void)flags;if(text)*text=0;return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT VarCyFromStr(const WCHAR *text,unsigned int locale,
                                            unsigned long flags,long long *value)
{ (void)text;(void)locale;(void)flags;if(value)*value=0;return (HRESULT)0x80004001u; }
typedef unsigned __int128 DEC_WIDE;
typedef struct {
    unsigned short reserved;
    BYTE scale, sign;
    DWORD high;
    unsigned long long low;
} SV_DECIMAL;

#define DEC_INVALID ((HRESULT)0x80070057u)
#define DEC_OVERFLOW ((HRESULT)0x8002000au)
#define DEC_MISMATCH ((HRESULT)0x80020005u)
#define DEC_DIV_ZERO ((HRESULT)0x80020012u)

static DEC_WIDE dec_magnitude(const SV_DECIMAL *value)
{
    return ((DEC_WIDE)value->high << 64) | value->low;
}

static int dec_valid(const SV_DECIMAL *value)
{
    return value && value->scale <= 28 && !(value->sign & 0x7f);
}

static DEC_WIDE dec_div(DEC_WIDE numerator, DEC_WIDE denominator, DEC_WIDE *remainder)
{
    DEC_WIDE quotient = 0, bit = 1;
    while (denominator <= (numerator >> 1)) {
        denominator <<= 1;
        bit <<= 1;
    }
    while (bit) {
        if (numerator >= denominator) {
            numerator -= denominator;
            quotient |= bit;
        }
        denominator >>= 1;
        bit >>= 1;
    }
    if (remainder) *remainder = numerator;
    return quotient;
}

static HRESULT dec_pack(SV_DECIMAL *out, DEC_WIDE magnitude, UINT scale, BYTE sign)
{
    if (!out) return DEC_INVALID;
    if (scale > 28 || (magnitude >> 96)) return DEC_OVERFLOW;
    *out = (SV_DECIMAL){0, (BYTE)scale, magnitude ? sign : 0,
                        (DWORD)(magnitude >> 64), (unsigned long long)magnitude};
    return 0;
}

static DEC_WIDE dec_drop_digits(DEC_WIDE magnitude, UINT count, int round, int *lost)
{
    DEC_WIDE digit = 0;
    int tail = 0;
    for (UINT i = 0; i < count; ++i) {
        if (digit) tail = 1;
        magnitude = dec_div(magnitude, 10, &digit);
    }
    if (lost) *lost = digit || tail;
    if (round && (digit > 5 || (digit == 5 && (tail || (magnitude & 1))))) ++magnitude;
    return magnitude;
}

static HRESULT dec_scale_up(DEC_WIDE *value, UINT digits)
{
    const DEC_WIDE limit = dec_div(~(DEC_WIDE)0, 10, 0);
    for (UINT i = 0; i < digits; ++i) {
        if (*value > limit) return DEC_OVERFLOW;
        *value *= 10;
    }
    return 0;
}

static HRESULT dec_add(const SV_DECIMAL *a, const SV_DECIMAL *b, SV_DECIMAL *out,
                        int subtract)
{
    if (!dec_valid(a) || !dec_valid(b) || !out) return DEC_INVALID;
    UINT scale = a->scale > b->scale ? a->scale : b->scale;
    DEC_WIDE x = dec_magnitude(a), y = dec_magnitude(b);
    if (dec_scale_up(&x, scale - a->scale) || dec_scale_up(&y, scale - b->scale))
        return DEC_OVERFLOW;
    BYTE sign_a = a->sign, sign_b = b->sign ^ (subtract ? 0x80 : 0);
    DEC_WIDE value;
    BYTE sign;
    if (sign_a == sign_b) {
        if (x > ~(DEC_WIDE)0 - y) return DEC_OVERFLOW;
        value = x + y;
        sign = sign_a;
    } else {
        value = x >= y ? x - y : y - x;
        sign = x >= y ? sign_a : sign_b;
    }
    UINT drop = 0;
    DEC_WIDE rounded = value;
    while ((rounded >> 96) && drop < scale)
        rounded = dec_drop_digits(value, ++drop, 1, 0);
    return dec_pack(out, rounded, scale - drop, sign);
}

__declspec(dllexport) HRESULT VarDecAdd(const SV_DECIMAL *a, const SV_DECIMAL *b,
                                        SV_DECIMAL *out)
{ return dec_add(a, b, out, 0); }

__declspec(dllexport) HRESULT VarDecSub(const SV_DECIMAL *a, const SV_DECIMAL *b,
                                        SV_DECIMAL *out)
{ return dec_add(a, b, out, 1); }

__declspec(dllexport) HRESULT VarDecMul(const SV_DECIMAL *a, const SV_DECIMAL *b,
                                        SV_DECIMAL *out)
{
    if (!dec_valid(a) || !dec_valid(b) || !out) return DEC_INVALID;
    DEC_WIDE x = dec_magnitude(a), y = dec_magnitude(b);
    if (y && x > dec_div(~(DEC_WIDE)0, y, 0)) return DEC_OVERFLOW;
    DEC_WIDE value = x * y;
    UINT scale = a->scale + b->scale, drop = scale > 28 ? scale - 28 : 0;
    DEC_WIDE rounded = dec_drop_digits(value, drop, 1, 0);
    while ((rounded >> 96) && drop < scale)
        rounded = dec_drop_digits(value, ++drop, 1, 0);
    return dec_pack(out, rounded, scale - drop, a->sign ^ b->sign);
}

__declspec(dllexport) HRESULT VarDecDiv(const SV_DECIMAL *a, const SV_DECIMAL *b,
                                        SV_DECIMAL *out)
{
    if (!dec_valid(a) || !dec_valid(b) || !out) return DEC_INVALID;
    DEC_WIDE x = dec_magnitude(a), y = dec_magnitude(b);
    if (!y) return DEC_DIV_ZERO;
    int scale = (int)a->scale - b->scale;
    if (scale < 0) {
        if (dec_scale_up(&x, (UINT)-scale)) return DEC_OVERFLOW;
        scale = 0;
    }
    DEC_WIDE remainder;
    DEC_WIDE value = dec_div(x, y, &remainder);
    if (value >> 96) return DEC_OVERFLOW;
    while (remainder && scale < 28) {
        DEC_WIDE next_remainder;
        DEC_WIDE next = value * 10 + dec_div(remainder * 10, y, &next_remainder);
        if (next >> 96) break;
        value = next;
        remainder = next_remainder;
        ++scale;
    }
    DEC_WIDE twice_remainder = remainder * 2;
    if (twice_remainder > y || (twice_remainder == y && (value & 1)))
        ++value;
    return dec_pack(out, value, scale, a->sign ^ b->sign);
}

__declspec(dllexport) HRESULT VarDecInt(const SV_DECIMAL *value, SV_DECIMAL *out)
{
    if (!dec_valid(value)) return DEC_INVALID;
    int fraction;
    DEC_WIDE integral = dec_drop_digits(dec_magnitude(value), value->scale, 0, &fraction);
    return dec_pack(out, integral + (value->sign && fraction), 0, value->sign);
}

__declspec(dllexport) HRESULT VarDecRound(const SV_DECIMAL *value, int decimals,
                                          SV_DECIMAL *out)
{
    if (!dec_valid(value) || decimals < 0 || decimals > 28) return DEC_INVALID;
    UINT scale = (UINT)decimals < value->scale ? (UINT)decimals : value->scale;
    return dec_pack(out, dec_drop_digits(dec_magnitude(value), value->scale - scale,
                                        1, 0), scale, value->sign);
}

__declspec(dllexport) HRESULT VarDecCmp(const SV_DECIMAL *a, const SV_DECIMAL *b)
{
    if (!dec_valid(a) || !dec_valid(b)) return DEC_INVALID;
    DEC_WIDE x = dec_magnitude(a), y = dec_magnitude(b);
    int negative_a = x && a->sign, negative_b = y && b->sign;
    if (negative_a != negative_b) return negative_a ? 0 : 2;
    UINT scale = a->scale > b->scale ? a->scale : b->scale;
    if (dec_scale_up(&x, scale - a->scale)) return negative_a ? 0 : 2;
    if (dec_scale_up(&y, scale - b->scale)) return negative_a ? 2 : 0;
    if (x == y) return 1;
    return (x < y) != negative_a ? 0 : 2;
}

__declspec(dllexport) HRESULT VarUI4FromDec(const SV_DECIMAL *value, DWORD *out)
{
    if (!dec_valid(value) || !out) return DEC_INVALID;
    DEC_WIDE integral = dec_drop_digits(dec_magnitude(value), value->scale, 1, 0);
    if (integral > 0xffffffffu || (value->sign && integral)) return DEC_OVERFLOW;
    *out = (DWORD)integral;
    return 0;
}

__declspec(dllexport) HRESULT VarBstrFromDec(const SV_DECIMAL *value, DWORD locale,
                                            DWORD flags, WCHAR **out)
{
    (void)locale; (void)flags;
    if (!dec_valid(value) || !out) return DEC_INVALID;
    WCHAR reversed[32], text[34];
    UINT count = 0, length = 0;
    DEC_WIDE magnitude = dec_magnitude(value);
    if (value->sign && magnitude) text[length++] = '-';
    do {
        DEC_WIDE digit = 0;
        magnitude = dec_div(magnitude, 10, &digit);
        reversed[count++] = (WCHAR)('0' + digit);
    } while (magnitude || count <= value->scale);
    while (count) {
        if (count == value->scale) text[length++] = '.';
        text[length++] = reversed[--count];
    }
    *out = ole_alloc_bstr(text, length * sizeof(WCHAR));
    return *out ? 0 : (HRESULT)0x8007000eu;
}

__declspec(dllexport) HRESULT VarDecFromStr(const WCHAR *text, DWORD locale,
                                           DWORD flags, SV_DECIMAL *out)
{
    (void)locale; (void)flags;
    if (!text || !out) return DEC_INVALID;
    while (*text == ' ' || *text == '\t') ++text;
    BYTE sign = *text == '-' ? 0x80 : 0;
    if (*text == '-' || *text == '+') ++text;
    DEC_WIDE value = 0;
    UINT scale = 0, digits = 0;
    int fraction = 0;
    for (; *text; ++text) {
        if (*text == '.' && !fraction) { fraction = 1; continue; }
        if (*text < '0' || *text > '9') break;
        if (value >> 96 || (fraction && scale == 28)) return DEC_OVERFLOW;
        value = value * 10 + (*text - '0');
        if (fraction) ++scale;
        ++digits;
    }
    while (*text == ' ' || *text == '\t') ++text;
    if (*text || !digits) return DEC_MISMATCH;
    return dec_pack(out, value, scale, sign);
}

__declspec(dllexport) HRESULT VarDecFromI4(long value, SV_DECIMAL *out)
{
    return dec_pack(out, value < 0 ? -(long long)value : value, 0,
                    value < 0 ? 0x80 : 0);
}

__declspec(dllexport) HRESULT VarR8FromDec(const SV_DECIMAL *value, double *out)
{
    if (!dec_valid(value) || !out) return DEC_INVALID;
    double number = (double)value->high * 18446744073709551616.0 + (double)value->low;
    for (UINT i = 0; i < value->scale; ++i) number /= 10.0;
    *out = value->sign ? -number : number;
    return 0;
}

__declspec(dllexport) HRESULT VarDecFromR8(double value, SV_DECIMAL *out)
{
    if (!out) return DEC_INVALID;
    BYTE sign = value < 0 ? 0x80 : 0;
    double number = sign ? -value : value;
    if (!(number < 79228162514264337593543950336.0)) return DEC_OVERFLOW;
    UINT scale = 0;
    while (scale < 28 && number < 1000000000000000.0 &&
           number != (double)(unsigned long long)number) {
        number *= 10.0;
        ++scale;
    }
    DWORD high = (DWORD)(number / 18446744073709551616.0);
    double tail = number - (double)high * 18446744073709551616.0;
    unsigned long long low = (unsigned long long)tail;
    if (tail - (double)low > 0.5 ||
        (tail - (double)low == 0.5 && (low & 1))) {
        if (!++low) ++high;
    }
    return dec_pack(out, ((DEC_WIDE)high << 64) | low, scale, sign);
}

__declspec(dllexport) int VariantTimeToSystemTime(double value,void *system_time)
{ (void)value;if(system_time)for(UINT i=0;i<16;i++)((BYTE *)system_time)[i]=0;return 0; }

/* MFC probes registered Automation type libraries during startup. The guest
 * registry does not currently contain type-library registrations. */
__declspec(dllexport) HRESULT LoadRegTypeLib(const void *type_library_id,
                                              unsigned short major_version,
                                              unsigned short minor_version,
                                              DWORD locale,
                                              void **type_library)
{
    (void)type_library_id;
    (void)major_version;
    (void)minor_version;
    (void)locale;
    if (type_library) *type_library = 0;
    return (HRESULT)0x8002801du; /* TYPE_E_LIBNOTREGISTERED */
}

__declspec(dllexport) HRESULT LoadTypeLib(const WCHAR *file_name,
                                           void **type_library)
{
    (void)file_name;
    if (type_library) *type_library = 0;
    return (HRESULT)0x80029c4au; /* TYPE_E_CANTLOADLIBRARY */
}

__declspec(dllexport) void *SafeArrayCreateVector(unsigned short element_type,
                                                   long lower_bound,
                                                   unsigned int element_count)
{
    (void)element_type;(void)lower_bound;(void)element_count;
    return 0;
}

__declspec(dllexport) HRESULT SafeArrayDestroyDescriptor(void *array)
{
    (void)array;
    return 0;
}

__declspec(dllexport) HRESULT SafeArrayDestroyData(void *array)
{
    (void)array;
    return 0;
}

__declspec(dllexport) HRESULT SafeArrayDestroy(void *array)
{
    (void)array;
    return 0;
}

__declspec(dllexport) HRESULT SafeArrayLock(void *array)
{ (void)array;return 0; }
__declspec(dllexport) HRESULT SafeArrayUnlock(void *array)
{ (void)array;return 0; }
__declspec(dllexport) HRESULT SafeArrayAccessData(void *array,void **data)
{ (void)array;if(data)*data=0;return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT SafeArrayUnaccessData(void *array)
{ (void)array;return 0; }
__declspec(dllexport) HRESULT SafeArrayGetElement(void *array,const long *indices,void *value)
{ (void)array;(void)indices;(void)value;return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT SafeArrayPutElement(void *array,const long *indices,void *value)
{ (void)array;(void)indices;(void)value;return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT SafeArrayPtrOfIndex(void *array,const long *indices,void **value)
{ (void)array;(void)indices;if(value)*value=0;return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT SafeArrayAllocDescriptor(unsigned int dimensions,void **array)
{ (void)dimensions;if(array)*array=0;return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT SafeArrayAllocData(void *array)
{ (void)array;return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT SafeArrayCopy(void *array,void **copy)
{ (void)array;if(copy)*copy=0;return (HRESULT)0x80004001u; }
__declspec(dllexport) void *SafeArrayCreate(unsigned short type,unsigned int dims,const void *bounds)
{ (void)type;(void)dims;(void)bounds;return 0; }
__declspec(dllexport) HRESULT SafeArrayRedim(void *array,const void *bound)
{ (void)array;(void)bound;return (HRESULT)0x80004001u; }
__declspec(dllexport) unsigned int SafeArrayGetDim(void *array)
{ (void)array;return 0; }
__declspec(dllexport) unsigned int SafeArrayGetElemsize(void *array)
{ (void)array;return 0; }
__declspec(dllexport) HRESULT SafeArrayGetLBound(void *array,unsigned int dim,long *bound)
{ (void)array;(void)dim;if(bound)*bound=0;return (HRESULT)0x80004001u; }
__declspec(dllexport) HRESULT SafeArrayGetUBound(void *array,unsigned int dim,long *bound)
{ (void)array;(void)dim;if(bound)*bound=-1;return (HRESULT)0x80004001u; }

__declspec(dllexport) HRESULT RegisterTypeLib(void *type_library,
                                              const WCHAR *full_path,
                                              const WCHAR *help_directory)
{
    (void)type_library;
    (void)full_path;
    (void)help_directory;
    return (HRESULT)0x80004001u; /* E_NOTIMPL */
}

__declspec(dllexport) HRESULT OleLoadPicture(void *stream, long image_size,
                                              int run_mode,
                                              const void *interface_id,
                                              void **picture)
{
    (void)stream;
    (void)image_size;
    (void)run_mode;
    (void)interface_id;
    if (picture) *picture = 0;
    return (HRESULT)0x80004001u; /* E_NOTIMPL */
}

__declspec(dllexport) HRESULT OleCreatePictureIndirect(const void *description,
                                                        const void *interface_id,
                                                        int own_picture,
                                                        void **picture)
{
    (void)description;
    (void)interface_id;
    (void)own_picture;
    if (picture) *picture = 0;
    return (HRESULT)0x80004001u;
}

__declspec(dllexport) HRESULT OleCreateFontIndirect(const void *description,
                                                     const void *interface_id,
                                                     void **font)
{
    (void)description;
    (void)interface_id;
    if (font) *font = 0;
    return (HRESULT)0x80004001u;
}

__declspec(dllexport) HRESULT OleTranslateColor(unsigned int ole_color,
                                                 void *palette,
                                                 unsigned int *color_ref)
{
    (void)palette;
    if (!color_ref) return (HRESULT)0x80070057u;
    if (ole_color & 0x80000000u) return (HRESULT)0x80004001u;
    *color_ref = ole_color & 0x00ffffffu;
    return 0;
}

__declspec(dllexport) HRESULT OleCreatePropertyFrame(void *owner, unsigned int x,
                                                     unsigned int y,
                                                     const WCHAR *caption,
                                                     unsigned int object_count,
                                                     void **objects,
                                                     unsigned int page_count,
                                                     const void *page_ids,
                                                     unsigned int locale,
                                                     unsigned int reserved,
                                                     void *reserved_pointer)
{
    (void)owner;(void)x;(void)y;(void)caption;(void)object_count;(void)objects;
    (void)page_count;(void)page_ids;(void)locale;(void)reserved;(void)reserved_pointer;
    return (HRESULT)0x80004001u;
}

static HRESULT variant_decimal(const void *variant, SV_DECIMAL *out)
{
    const BYTE *bytes = variant;
    if (!bytes) return DEC_INVALID;
    unsigned short type = *(const unsigned short *)bytes;
    int signed_value = 0;
    switch (type) {
    case 0: break;
    case 2: case 11: signed_value = *(const short *)(bytes + 8); break;
    case 3: case 22: signed_value = *(const int *)(bytes + 8); break;
    case 4: return VarDecFromR8(*(const float *)(bytes + 8), out);
    case 5: case 7: return VarDecFromR8(*(const double *)(bytes + 8), out);
    case 6: {
        long long value = *(const long long *)(bytes + 8);
        return dec_pack(out, value < 0 ? -(DEC_WIDE)value : (DEC_WIDE)value,
                        4, value < 0 ? 0x80 : 0);
    }
    case 8: return VarDecFromStr(*(const WCHAR *const *)(bytes + 8), 0, 0, out);
    case 14: *out = *(const SV_DECIMAL *)variant; out->reserved = 0;
             return dec_valid(out) ? 0 : DEC_INVALID;
    case 16: signed_value = *(const signed char *)(bytes + 8); break;
    case 17: signed_value = bytes[8]; break;
    case 18: signed_value = *(const unsigned short *)(bytes + 8); break;
    case 19: case 23: return dec_pack(out, *(const DWORD *)(bytes + 8), 0, 0);
    case 20: {
        long long value = *(const long long *)(bytes + 8);
        return dec_pack(out, value < 0 ? -(DEC_WIDE)value : (DEC_WIDE)value,
                        0, value < 0 ? 0x80 : 0);
    }
    case 21: return dec_pack(out, *(const unsigned long long *)(bytes + 8), 0, 0);
    default: return DEC_MISMATCH;
    }
    return VarDecFromI4(signed_value, out);
}

__declspec(dllexport) HRESULT VarCmp(const void *left, const void *right,
                                     DWORD locale, DWORD flags)
{
    (void)locale;
    if (!left || !right) return DEC_INVALID;
    unsigned short a = *(const unsigned short *)left, b = *(const unsigned short *)right;
    if (a == 1 || b == 1) return 3; /* VARCMP_NULL */
    if (a == VT_BSTR && b == VT_BSTR) {
        const WCHAR *x = *(const WCHAR * const *)((const BYTE *)left + 8);
        const WCHAR *y = *(const WCHAR * const *)((const BYTE *)right + 8);
        UINT nx = SysStringLen(x), ny = SysStringLen(y);
        for (UINT i = 0; i < nx && i < ny; ++i) {
            WCHAR cx = x[i], cy = y[i];
            if (flags & 1) {
                if (cx >= 'A' && cx <= 'Z') cx += 32;
                if (cy >= 'A' && cy <= 'Z') cy += 32;
            }
            if (cx != cy) return cx < cy ? 0 : 2;
        }
        return nx == ny ? 1 : nx < ny ? 0 : 2;
    }
    SV_DECIMAL x, y;
    HRESULT result = variant_decimal(left, &x);
    if (result < 0) return result;
    result = variant_decimal(right, &y);
    return result < 0 ? result : VarDecCmp(&x, &y);
}

__declspec(dllexport) HRESULT VariantChangeTypeEx(void *destination,
    const void *source, DWORD locale, unsigned short flags, unsigned short type)
{
    if (!destination || !source) return DEC_INVALID;
    unsigned short source_type = *(const unsigned short *)source;
    union { BYTE bytes[24]; SV_DECIMAL number; } temporary = {0};
    HRESULT result = 0;
    if (type == source_type && type != VT_BSTR)
        return destination == source ? 0 : VariantCopy(destination, source);
    if (type == VT_BSTR && source_type == VT_BSTR) {
        const WCHAR *text = *(const WCHAR * const *)((const BYTE *)source + 8);
        WCHAR *copy = text ? SysAllocStringLen(text, SysStringLen(text)) : 0;
        if (text && !copy) return (HRESULT)0x8007000eu;
        *(WCHAR **)(temporary.bytes + 8) = copy;
    } else {
        SV_DECIMAL value;
        result = variant_decimal(source, &value);
        if (result < 0) return result;
        switch (type) {
        case 14: temporary.number = value; break;
        case 5: result = VarR8FromDec(&value, (double *)(temporary.bytes + 8)); break;
        case 4: {
            double scalar;
            result = VarR8FromDec(&value, &scalar);
            *(float *)(temporary.bytes + 8) = (float)scalar;
            break;
        }
        case 11:
            *(short *)(temporary.bytes + 8) = dec_magnitude(&value) ? -1 : 0;
            break;
        case VT_BSTR:
            result = VarBstrFromDec(&value, locale, flags,
                                    (WCHAR **)(temporary.bytes + 8));
            break;
        case 19:
            result = VarUI4FromDec(&value, (DWORD *)(temporary.bytes + 8));
            break;
        case 2: case 3: {
            DEC_WIDE magnitude = dec_drop_digits(dec_magnitude(&value), value.scale, 1, 0);
            UINT limit = type == 2 ? 32767u : 2147483647u;
            if (magnitude > limit + (value.sign != 0)) return DEC_OVERFLOW;
            long long number = value.sign ? -(long long)magnitude : (long long)magnitude;
            if (type == 2) *(short *)(temporary.bytes + 8) = (short)number;
            else *(int *)(temporary.bytes + 8) = (int)number;
            break;
        }
        default: return (HRESULT)0x80004001u;
        }
    }
    if (result < 0) return result;
    *(unsigned short *)temporary.bytes = type;
    result = VariantClear(destination);
    if (result < 0) {
        VariantClear(temporary.bytes);
        return result;
    }
    return VariantCopy(destination, temporary.bytes);
}

__declspec(dllexport) HRESULT SafeArrayGetVartype(const void *array, unsigned short *type)
{
    if (!array || !type) return DEC_INVALID;
    unsigned short features = ((const unsigned short *)array)[1];
    if (features & 0x80) *type = (unsigned short)((const DWORD *)array)[-1];
    else if (features & 0x100) *type = 8;
    else if (features & 0x200) *type = 13;
    else if (features & 0x400) *type = 9;
    else if (features & 0x800) *type = 12;
    else return DEC_INVALID;
    return 0;
}

__declspec(dllimport) DWORD TlsAlloc(void);
__declspec(dllimport) void *TlsGetValue(DWORD);
__declspec(dllimport) int TlsSetValue(DWORD, void *);
static DWORD error_info_slot;
static volatile long error_info_initialized;

static DWORD error_slot(void)
{
    if (__sync_bool_compare_and_swap(&error_info_initialized, 0, 1)) {
        error_info_slot = TlsAlloc();
        __sync_synchronize();
        error_info_initialized = 2;
    }
    while (error_info_initialized == 1) __asm__ volatile("pause");
    return error_info_slot;
}

__declspec(dllexport) HRESULT SetErrorInfo(DWORD reserved, void *info)
{
    if (reserved) return DEC_INVALID;
    DWORD slot = error_slot();
    if (slot == 0xffffffff) return (HRESULT)0x8007000eu;
    void *previous = TlsGetValue(slot);
    if (!TlsSetValue(slot, info)) return (HRESULT)0x8007000eu;
    if (info) {
        void **table = *(void ***)info;
        ((DWORD (*)(void *))table[1])(info);
    }
    if (previous) {
        void **table = *(void ***)previous;
        ((DWORD (*)(void *))table[2])(previous);
    }
    return 0;
}

__declspec(dllexport) HRESULT GetErrorInfo(DWORD reserved, void **out)
{
    if (reserved || !out) return DEC_INVALID;
    *out = 0;
    DWORD slot = error_slot();
    if (slot == 0xffffffff) return 1;
    void *info = TlsGetValue(slot);
    if (!info) return 1;
    if (!TlsSetValue(slot, 0)) return (HRESULT)0x8007000eu;
    *out = info;
    return 0;
}
