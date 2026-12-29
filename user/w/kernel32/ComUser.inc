/* COM bootstrap, version APIs and USER class support.
 * Included by the owning translation unit. */
/* ------------------------------------------------------------------ */
/* COM bootstrap (COM API-set contracts are currently aliased here)    */
/* ------------------------------------------------------------------ */

/* TEB.ReservedForOle on x64. Genuine OLE32 expects CoInitializeEx to
 * establish a per-apartment block here before OleInitialize increments its
 * apartment/OLE counters. The full combase apartment object will replace this
 * bootstrap allocation as more COM services move out of the kernel32 host. */
#define TEB_RESERVED_FOR_OLE_OFFSET 0x1758

/* Keep the apartment counters in the private tail of our TEB OLE page. */
typedef struct SV_INIT_SPY SV_INIT_SPY;
struct SV_INIT_SPY {
    const struct {
        LONG (*query)(SV_INIT_SPY *,const void *,void **);
        DWORD (*add)(SV_INIT_SPY *);
        DWORD (*release)(SV_INIT_SPY *);
        LONG (*pre_init)(SV_INIT_SPY *,DWORD,DWORD);
        LONG (*post_init)(SV_INIT_SPY *,LONG,DWORD,DWORD);
        LONG (*pre_uninit)(SV_INIT_SPY *,DWORD);
        LONG (*post_uninit)(SV_INIT_SPY *,DWORD);
    } *vt;
};
typedef struct SV_SPY_ENTRY {
    struct SV_SPY_ENTRY *next;
    SV_INIT_SPY *spy;
    DWORD id;
} SV_SPY_ENTRY;
typedef struct {
    DWORD depth, ole_depth, type, serial, notifying;
    SV_SPY_ENTRY *spies;
} SV_APARTMENT;
static DWORD sv_main_sta;
static SV_APARTMENT *sv_apartment(void)
{
    ULONGLONG page = read_gs_qword(TEB_RESERVED_FOR_OLE_OFFSET);
    return page ? (SV_APARTMENT *)(page + 0x1000 - sizeof(SV_APARTMENT)) : 0;
}

static SV_APARTMENT *sv_ensure_apartment(void)
{
    SV_APARTMENT *apt = sv_apartment();
    if (!apt) {
        void *page = nt_alloc(0x1000);
        if (!page) return 0;
        memset(page, 0, 0x1000);
        write_gs_qword(TEB_RESERVED_FOR_OLE_OFFSET, (ULONGLONG)page);
        apt = sv_apartment();
    }
    return apt;
}

__declspec(dllexport) LONG CoRegisterInitializeSpy(SV_INIT_SPY *spy, ULONGLONG *cookie)
{
    static const DWORD iid[] = {0x34,0,0xc0,0x46000000};
    if (!spy || !cookie) return (LONG)0x80070057u;
    SV_APARTMENT *apt = sv_ensure_apartment();
    if (!apt) return (LONG)0x8007000eu;
    SV_SPY_ENTRY *e = HeapAlloc(GetProcessHeap(), 0, sizeof(*e));
    if (!e) return (LONG)0x8007000eu;
    LONG hr = spy->vt->query(spy, iid, (void **)&e->spy);
    if (hr < 0) { HeapFree(GetProcessHeap(),0,e); return hr; }
    e->id = ++apt->serial;
    e->next = apt->spies;
    apt->spies = e;
    *cookie = (read_gs_qword(0x48) << 32) | e->id;
    return 0;
}

/* Revocation is allowed from inside a notification. Keep the list nodes
 * alive until all nested iterators have finished. */
static void sv_collect_spies(SV_APARTMENT *apt)
{
    if (apt->notifying) return;
    SV_SPY_ENTRY **link = &apt->spies;
    while (*link) {
        SV_SPY_ENTRY *e = *link;
        if (e->spy) link = &e->next;
        else { *link = e->next; HeapFree(GetProcessHeap(),0,e); }
    }
}

__declspec(dllexport) LONG CoRevokeInitializeSpy(ULONGLONG cookie)
{
    SV_APARTMENT *apt = sv_apartment();
    if (apt && (cookie >> 32) == (DWORD)read_gs_qword(0x48)) {
        for (SV_SPY_ENTRY *e = apt->spies; e; e = e->next) {
            if (!e->spy || e->id != (DWORD)cookie) continue;
            SV_INIT_SPY *spy = e->spy;
            e->spy = 0;
            sv_collect_spies(apt);
            spy->vt->release(spy);
            return 0;
        }
    }
    return (LONG)0x80070057u;
}

static LONG sv_init_apartment(SV_APARTMENT *apt, DWORD flags)
{
    BOOL sta = (flags & 2) != 0;
    if (apt->depth) {
        if (sta != (apt->type != 1)) return (LONG)0x80010106u; /* RPC_E_CHANGED_MODE */
        ++apt->depth;
        return 1;
    }
    apt->type = 1; /* APTTYPE_MTA */
    if (sta) {
        DWORD tid = (DWORD)read_gs_qword(0x48);
        apt->type = __sync_bool_compare_and_swap(&sv_main_sta, 0, tid) ? 3 : 0;
    }
    apt->depth = 1;
    return 0;
}

__declspec(dllexport) LONG CoInitializeEx(void *reserved, DWORD flags)
{
    (void)reserved;
    SV_APARTMENT *apt = sv_ensure_apartment();
    if (!apt) return (LONG)0x8007000eu;
    ++apt->notifying;
    for (SV_SPY_ENTRY *e = apt->spies; e; e = e->next)
        if (e->spy) e->spy->vt->pre_init(e->spy, flags, apt->depth);
    LONG hr = sv_init_apartment(apt, flags);
    for (SV_SPY_ENTRY *e = apt->spies; e; e = e->next)
        if (e->spy) hr = e->spy->vt->post_init(e->spy, hr, flags, apt->depth);
    --apt->notifying;
    sv_collect_spies(apt);
    return hr;
}

__declspec(dllexport) LONG CoGetApartmentType(int *type, int *qualifier)
{
    if (!type || !qualifier) return (LONG)0x80070057u;
    SV_APARTMENT *apt = sv_apartment();
    *type = -1;
    *qualifier = 0;
    if (!apt || !apt->depth) return (LONG)0x800401f0u; /* CO_E_NOTINITIALIZED */
    *type = (int)apt->type;
    return 0;
}

__declspec(dllexport) LONG CoInitialize(void *reserved)
{
    return CoInitializeEx(reserved, 2);
}

__declspec(dllexport) void CoUninitialize(void)
{
    SV_APARTMENT *apt = sv_apartment();
    if (!apt || !apt->depth) return;
    ++apt->notifying;
    for (SV_SPY_ENTRY *e = apt->spies; e; e = e->next)
        if (e->spy) e->spy->vt->pre_uninit(e->spy, apt->depth);
    if (apt->depth && !--apt->depth) {
        if (apt->type == 3)
            __sync_bool_compare_and_swap(&sv_main_sta, (DWORD)read_gs_qword(0x48), 0);
        apt->ole_depth = 0;
    }
    for (SV_SPY_ENTRY *e = apt->spies; e; e = e->next)
        if (e->spy) e->spy->vt->post_uninit(e->spy, apt->depth);
    --apt->notifying;
    sv_collect_spies(apt);
}

__declspec(dllexport) void *CoTaskMemAlloc(SIZE_T bytes)
{
    return HeapAlloc(GetProcessHeap(), 0, bytes);
}

__declspec(dllexport) void *CoTaskMemRealloc(void *memory, SIZE_T bytes)
{
    if (!memory)
        return CoTaskMemAlloc(bytes);
    return HeapReAlloc(GetProcessHeap(), 0, memory, bytes);
}

__declspec(dllexport) void CoTaskMemFree(void *memory)
{
    if (memory)
        HeapFree(GetProcessHeap(), 0, memory);
}

typedef struct _SV_IMALLOC SV_IMALLOC;
typedef struct { DWORD Data1; WORD Data2,Data3; BYTE Data4[8]; } SV_GUID;
typedef struct _SV_IMALLOC_VTBL {
    LONG (*QueryInterface)(SV_IMALLOC *,const SV_GUID *,void **);
    DWORD (*AddRef)(SV_IMALLOC *);
    DWORD (*Release)(SV_IMALLOC *);
    void *(*Alloc)(SV_IMALLOC *,SIZE_T);
    void *(*Realloc)(SV_IMALLOC *,void *,SIZE_T);
    void (*Free)(SV_IMALLOC *,void *);
    SIZE_T (*GetSize)(SV_IMALLOC *,void *);
    int (*DidAlloc)(SV_IMALLOC *,void *);
    void (*HeapMinimize)(SV_IMALLOC *);
} SV_IMALLOC_VTBL;
struct _SV_IMALLOC { const SV_IMALLOC_VTBL *Vtbl; volatile LONG References; };
static SV_IMALLOC g_task_malloc;
static const SV_GUID g_iid_imalloc={0x00000002,0,0,{0xC0,0,0,0,0,0,0,0x46}};
static BOOL sv_malloc_guid_equal(const SV_GUID *a,const SV_GUID *b)
{ if(!a||!b||a->Data1!=b->Data1||a->Data2!=b->Data2||a->Data3!=b->Data3)return 0;
  for(int i=0;i<8;i++)if(a->Data4[i]!=b->Data4[i])return 0;return 1; }
static LONG sv_malloc_query(SV_IMALLOC *self,const SV_GUID *iid,void **out)
{
    if(!out)return (LONG)0x80004003u;*out=0;
    static const SV_GUID unknown={0,0,0,{0xC0,0,0,0,0,0,0,0x46}};
    if(!sv_malloc_guid_equal(iid,&unknown)&&!sv_malloc_guid_equal(iid,&g_iid_imalloc))return (LONG)0x80004002u;
    __sync_add_and_fetch(&self->References,1);*out=self;return 0;
}
static DWORD sv_malloc_addref(SV_IMALLOC *self){return (DWORD)__sync_add_and_fetch(&self->References,1);}
static DWORD sv_malloc_release(SV_IMALLOC *self)
{ LONG n=__sync_sub_and_fetch(&self->References,1);if(n<1){self->References=1;n=1;}return (DWORD)n; }
static void *sv_malloc_alloc(SV_IMALLOC *self,SIZE_T n){(void)self;return CoTaskMemAlloc(n);}
static void *sv_malloc_realloc(SV_IMALLOC *self,void *p,SIZE_T n){(void)self;return CoTaskMemRealloc(p,n);}
static void sv_malloc_free(SV_IMALLOC *self,void *p){(void)self;CoTaskMemFree(p);}
static SIZE_T sv_malloc_size(SV_IMALLOC *self,void *p){(void)self;return p?HeapSize(GetProcessHeap(),0,p):(SIZE_T)-1;}
static int sv_malloc_did_alloc(SV_IMALLOC *self,void *p){(void)self;return p?1:0;}
static void sv_malloc_minimize(SV_IMALLOC *self){(void)self;}
static const SV_IMALLOC_VTBL g_task_malloc_vtbl={sv_malloc_query,sv_malloc_addref,
    sv_malloc_release,sv_malloc_alloc,sv_malloc_realloc,sv_malloc_free,
    sv_malloc_size,sv_malloc_did_alloc,sv_malloc_minimize};
__declspec(dllexport) LONG CoGetMalloc(DWORD context,void **allocator)
{
    if(!allocator)return (LONG)0x80004003u;*allocator=0;
    if(context>3)return (LONG)0x80070057u;
    g_task_malloc.Vtbl=&g_task_malloc_vtbl;
    if(!g_task_malloc.References)g_task_malloc.References=1;
    *allocator=&g_task_malloc;sv_malloc_addref(&g_task_malloc);return 0;
}
__declspec(dllexport) LONG CoDisconnectObject(void *object,DWORD reserved)
{
    (void)object;(void)reserved;return (LONG)0x80004001u; /* E_NOTIMPL */
}

__declspec(dllexport) LONG CreateBindCtx(DWORD reserved, void **bind_context);

typedef struct _GUID_K {
    DWORD Data1;
    WORD Data2;
    WORD Data3;
    BYTE Data4[8];
} GUID_K;

static WCHAR guid_hex(unsigned int value)
{
    return (WCHAR)(value < 10 ? '0' + value : 'A' + value - 10);
}

__declspec(dllexport) int StringFromGUID2(const GUID_K *guid, WCHAR *out,
                                          int capacity)
{
    if (!guid || !out || capacity < 39)
        return 0;
    int p = 0;
    out[p++] = '{';
#define PUT_HEX(value, digits) do { \
        unsigned long long _v = (unsigned long long)(value); \
        for (int _i = (digits) - 1; _i >= 0; _i--) \
            out[p++] = guid_hex((unsigned int)((_v >> (_i * 4)) & 0xf)); \
    } while (0)
    PUT_HEX(guid->Data1, 8); out[p++] = '-';
    PUT_HEX(guid->Data2, 4); out[p++] = '-';
    PUT_HEX(guid->Data3, 4); out[p++] = '-';
    PUT_HEX(guid->Data4[0], 2); PUT_HEX(guid->Data4[1], 2); out[p++] = '-';
    for (int i = 2; i < 8; i++) PUT_HEX(guid->Data4[i], 2);
    out[p++] = '}';
    out[p] = 0;
#undef PUT_HEX
    return p + 1;
}

__declspec(dllexport) LONG StringFromCLSID(const GUID_K *guid, WCHAR **text)
{
    if (!text) return (LONG)0x80004003u; /* E_POINTER */
    *text=0;
    if (!guid) return (LONG)0x80070057u;
    WCHAR *copy=CoTaskMemAlloc(39*sizeof(WCHAR));
    if (!copy) return (LONG)0x8007000eu;
    if (!StringFromGUID2(guid,copy,39)) {
        CoTaskMemFree(copy);
        return (LONG)0x80070057u;
    }
    *text=copy;
    return 0;
}

__declspec(dllexport) LONG CLSIDFromProgID(const WCHAR *program_id,GUID_K *class_id)
{
    (void)program_id;if(class_id)memset(class_id,0,sizeof(*class_id));
    return class_id?(LONG)0x80040154u:(LONG)0x80004003u;
}
__declspec(dllexport) LONG CLSIDFromString(const WCHAR *text,GUID_K *guid)
{
    if(!text||!guid)return (LONG)0x80004003u;
    if(*text=='{')text++;
    unsigned long long value[5]={0};unsigned part=0,digits=0;
    for(;*text&&*text!='}';text++){
        if(*text=='-'){if(part>=4||digits==0)return (LONG)0x80070057u;part++;digits=0;continue;}
        unsigned d=*text>='0'&&*text<='9'?*text-'0':*text>='a'&&*text<='f'?*text-'a'+10:*text>='A'&&*text<='F'?*text-'A'+10:16;
        if(d>15||digits>=16)return (LONG)0x80070057u;value[part]=(value[part]<<4)|d;digits++;
    }
    if(part!=4||!digits)return (LONG)0x80070057u;
    guid->Data1=(DWORD)value[0];guid->Data2=(WORD)value[1];guid->Data3=(WORD)value[2];
    /* Data4 is split into a two-byte and a six-byte group. */
    guid->Data4[0]=(BYTE)(value[3]>>8);
    guid->Data4[1]=(BYTE)value[3];
    for(int i=2;i<8;i++) guid->Data4[i]=(BYTE)(value[4]>>((7-i)*8));
    return 0;
}

static const GUID_K g_iid_iunknown = {
    0x00000000, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00,
                                   0x00, 0x00, 0x00, 0x46 }
};
static const GUID_K g_iid_ibindctx = {
    0x0000000E, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00,
                                   0x00, 0x00, 0x00, 0x46 }
};

static BOOL guid_equal(const GUID_K *a, const GUID_K *b)
{
    if (!a || !b || a->Data1 != b->Data1 || a->Data2 != b->Data2 ||
        a->Data3 != b->Data3)
        return 0;
    for (int i = 0; i < 8; i++)
        if (a->Data4[i] != b->Data4[i])
            return 0;
    return 1;
}

typedef struct { GUID_K ClassId; void *Object; DWORD Cookie, Context; BOOL Used; } SV_CLASS_OBJECT;
static SV_CLASS_OBJECT g_class_objects[32];
static DWORD g_class_object_cookie=1;
static void sv_com_addref(void *object)
{ if(object){void **v=*(void ***)object;((DWORD(*)(void*))v[1])(object);} }
static void sv_com_release(void *object)
{ if(object){void **v=*(void ***)object;((DWORD(*)(void*))v[2])(object);} }
__declspec(dllexport) LONG CoRegisterClassObject(const GUID_K *class_id,
    void *factory,DWORD context,DWORD flags,DWORD *cookie)
{
    /* REGCLS_MULTIPLEUSE also makes a local server available in-process. */
    if ((context & 4u) && (flags & 1u)) context |= 1u;
    if(!class_id||!factory||!cookie||!context)return (LONG)0x80070057u;
    for(unsigned i=0;i<32;i++)if(!g_class_objects[i].Used){
        g_class_objects[i].ClassId=*class_id;g_class_objects[i].Object=factory;
        g_class_objects[i].Context=context;
        g_class_objects[i].Cookie=g_class_object_cookie++;
        if(!g_class_object_cookie)g_class_object_cookie=1;
        g_class_objects[i].Used=1;sv_com_addref(factory);*cookie=g_class_objects[i].Cookie;return 0;
    }
    return (LONG)0x8007000eu;
}
__declspec(dllexport) LONG CoRevokeClassObject(DWORD cookie)
{
    for(unsigned i=0;i<32;i++)if(g_class_objects[i].Used&&g_class_objects[i].Cookie==cookie){
        sv_com_release(g_class_objects[i].Object);g_class_objects[i]=(SV_CLASS_OBJECT){0};return 0;
    }
    return (LONG)0x800401f8u;
}
__declspec(dllexport) LONG CoLockObjectExternal(void *object,BOOL lock,BOOL last_unlock_releases)
{
    if(!object)return (LONG)0x80004003u;
    if(lock)sv_com_addref(object);else if(last_unlock_releases)sv_com_release(object);
    return 0;
}
__declspec(dllexport) LONG CoRegisterMessageFilter(void *filter,void **previous)
{ (void)filter;if(previous)*previous=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG CoTreatAsClass(const GUID_K *class_id,const GUID_K *treat_as)
{ (void)class_id;(void)treat_as;return (LONG)0x80004001u; }
__declspec(dllexport) void CoFreeUnusedLibraries(void) { }

typedef struct { ULONGLONG Value; } SV_ULARGE;
typedef struct { long long Value; } SV_LARGE;
typedef struct _SV_ISTREAM SV_ISTREAM;
typedef struct _SV_ISTREAM_VTBL {
    LONG (*QueryInterface)(SV_ISTREAM *,const GUID_K *,void **);
    DWORD (*AddRef)(SV_ISTREAM *);
    DWORD (*Release)(SV_ISTREAM *);
    LONG (*Read)(SV_ISTREAM *,void *,DWORD,DWORD *);
    LONG (*Write)(SV_ISTREAM *,const void *,DWORD,DWORD *);
    LONG (*Seek)(SV_ISTREAM *,SV_LARGE,DWORD,SV_ULARGE *);
    LONG (*SetSize)(SV_ISTREAM *,SV_ULARGE);
    LONG (*CopyTo)(SV_ISTREAM *,SV_ISTREAM *,SV_ULARGE,SV_ULARGE *,SV_ULARGE *);
    LONG (*Commit)(SV_ISTREAM *,DWORD);
    LONG (*Revert)(SV_ISTREAM *);
    LONG (*LockRegion)(SV_ISTREAM *,SV_ULARGE,SV_ULARGE,DWORD);
    LONG (*UnlockRegion)(SV_ISTREAM *,SV_ULARGE,SV_ULARGE,DWORD);
    LONG (*Stat)(SV_ISTREAM *,void *,DWORD);
    LONG (*Clone)(SV_ISTREAM *,SV_ISTREAM **);
} SV_ISTREAM_VTBL;
struct _SV_ISTREAM { const SV_ISTREAM_VTBL *Vtbl; volatile LONG References;
    BYTE *Data; ULONGLONG Size,Capacity,Position; BOOL DeleteOnRelease; };
static const GUID_K g_iid_istream={0x0000000c,0,0,{0xC0,0,0,0,0,0,0,0x46}};
static const GUID_K g_iid_isequential={0x0c733a30,0x2a1c,0x11ce,{0xad,0xe5,0,0xaa,0,0x44,0x77,0x3d}};
static LONG sv_stream_qi(SV_ISTREAM *s,const GUID_K *iid,void **out)
{ if(!out)return (LONG)0x80004003u;*out=0;if(!guid_equal(iid,&g_iid_iunknown)&&!guid_equal(iid,&g_iid_istream)&&!guid_equal(iid,&g_iid_isequential))return (LONG)0x80004002u;__sync_add_and_fetch(&s->References,1);*out=s;return 0; }
static DWORD sv_stream_addref(SV_ISTREAM *s){return (DWORD)__sync_add_and_fetch(&s->References,1);}
static DWORD sv_stream_release(SV_ISTREAM *s)
{ LONG n=__sync_sub_and_fetch(&s->References,1);if(n>0)return (DWORD)n;if(s->DeleteOnRelease&&s->Data)HeapFree(GetProcessHeap(),0,s->Data);HeapFree(GetProcessHeap(),0,s);return 0; }
static LONG sv_stream_read(SV_ISTREAM *s,void *out,DWORD count,DWORD *read)
{ if(read)*read=0;if(!out&&count)return (LONG)0x80030005u;ULONGLONG n=s->Position<s->Size?s->Size-s->Position:0;if(n>count)n=count;if(n)memcpy(out,s->Data+s->Position,(SIZE_T)n);s->Position+=n;if(read)*read=(DWORD)n;extern long NtDisplayString(const char *text);if(count>0x100||n==0)NtDisplayString("[com] IStream::Read diagnostic boundary\n");return n==count?0:(LONG)0x00000001u; }
static LONG sv_stream_write(SV_ISTREAM *s,const void *in,DWORD count,DWORD *written)
{ if(written)*written=0;if(!in&&count)return (LONG)0x80030005u;if(s->Position>~0ULL-count)return (LONG)0x8003000fu;ULONGLONG end=s->Position+count;if(end>s->Capacity){ULONGLONG cap=s->Capacity?s->Capacity:256;while(cap<end){if(cap>~0ULL/2){cap=end;break;}cap*=2;}BYTE *p=HeapReAlloc(GetProcessHeap(),0,s->Data,(SIZE_T)cap);if(!p)return (LONG)0x8007000eu;s->Data=p;s->Capacity=cap;}if(count)memcpy(s->Data+s->Position,in,count);s->Position=end;if(end>s->Size)s->Size=end;if(written)*written=count;return 0; }
static LONG sv_stream_seek(SV_ISTREAM *s,SV_LARGE move,DWORD origin,SV_ULARGE *out)
{ long long base=origin==0?0:origin==1?(long long)s->Position:origin==2?(long long)s->Size:-1;if(base<0||move.Value< -base)return (LONG)0x80030001u;ULONGLONG pos=(ULONGLONG)(base+move.Value);if(out)out->Value=pos;s->Position=pos;return 0; }
static LONG sv_stream_setsize(SV_ISTREAM *s,SV_ULARGE size)
{ if(size.Value>0x7fffffffULL)return (LONG)0x8003000fu;if(size.Value>s->Capacity){BYTE *p=HeapReAlloc(GetProcessHeap(),0,s->Data,(SIZE_T)size.Value);if(!p&&size.Value)return (LONG)0x8007000eu;s->Data=p;s->Capacity=size.Value;}s->Size=size.Value;if(s->Position>s->Size)s->Position=s->Size;return 0; }
static LONG sv_stream_copyto(SV_ISTREAM *s,SV_ISTREAM *dst,SV_ULARGE cb,SV_ULARGE *read,SV_ULARGE *written)
{ if(read)read->Value=0;if(written)written->Value=0;if(!dst)return (LONG)0x80004003u;BYTE temp[1024];ULONGLONG total=0;while(total<cb.Value){DWORD want=(DWORD)((cb.Value-total)>sizeof(temp)?sizeof(temp):(cb.Value-total)),got=0,sent=0;LONG hr=sv_stream_read(s,temp,want,&got);if(got){LONG whr=dst->Vtbl->Write(dst,temp,got,&sent);total+=sent;if(((LONG)whr<0)||sent<got)break;}if(got<want||((LONG)hr<0))break;}if(read)read->Value=total;if(written)written->Value=total;return total==cb.Value?0:(LONG)0x00000001u; }
static LONG sv_stream_commit(SV_ISTREAM *s,DWORD flags){(void)s;(void)flags;return 0;}
static LONG sv_stream_revert(SV_ISTREAM *s){(void)s;return (LONG)0x80030102u;}
static LONG sv_stream_lock(SV_ISTREAM *s,SV_ULARGE a,SV_ULARGE b,DWORD f){(void)s;(void)a;(void)b;(void)f;return (LONG)0x80030001u;}
static LONG sv_stream_stat(SV_ISTREAM *s,void *stat,DWORD flags)
{
    (void)flags;
    if (!stat) return (LONG)0x80004003u;
    /* STATSTG.type precedes the aligned cbSize on x64. */
    memset(stat, 0, 80);
    *(DWORD *)((BYTE *)stat + 8) = 2; /* STGTY_STREAM */
    ((SV_ULARGE *)((BYTE *)stat + 16))->Value = s->Size;
    return 0;
}
static LONG sv_stream_clone(SV_ISTREAM *s,SV_ISTREAM **out)
{ if(!out)return (LONG)0x80004003u;*out=0;SV_ISTREAM *c=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*c));if(!c)return (LONG)0x8007000eu;extern const SV_ISTREAM_VTBL g_sv_stream_vtbl;c->Vtbl=&g_sv_stream_vtbl;c->References=1;c->Capacity=c->Size=s->Size;c->Position=s->Position;c->DeleteOnRelease=1;if(c->Size){c->Data=HeapAlloc(GetProcessHeap(),0,(SIZE_T)c->Size);if(!c->Data){HeapFree(GetProcessHeap(),0,c);return (LONG)0x8007000eu;}memcpy(c->Data,s->Data,(SIZE_T)c->Size);}*out=c;return 0; }
const SV_ISTREAM_VTBL g_sv_stream_vtbl={sv_stream_qi,sv_stream_addref,sv_stream_release,sv_stream_read,sv_stream_write,sv_stream_seek,sv_stream_setsize,sv_stream_copyto,sv_stream_commit,sv_stream_revert,sv_stream_lock,sv_stream_lock,sv_stream_stat,sv_stream_clone};
__declspec(dllexport) LONG CreateStreamOnHGlobal(void *global,BOOL delete_on_release,SV_ISTREAM **out)
{ if(!out)return (LONG)0x80004003u;*out=0;SV_ISTREAM *s=HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*s));if(!s)return (LONG)0x8007000eu;s->Vtbl=&g_sv_stream_vtbl;s->References=1;s->Data=global;s->DeleteOnRelease=delete_on_release!=0;if(global)s->Size=s->Capacity=HeapSize(GetProcessHeap(),0,global);else {s->Data=HeapAlloc(GetProcessHeap(),0,256);if(!s->Data){HeapFree(GetProcessHeap(),0,s);return (LONG)0x8007000eu;}s->Capacity=256;}*out=s;extern long NtDisplayString(const char *text);NtDisplayString(global?"[com] CreateStreamOnHGlobal with data\n":"[com] CreateStreamOnHGlobal empty stream\n");return 0; }
__declspec(dllexport) LONG GetHGlobalFromStream(SV_ISTREAM *stream, void **global)
{
    if (!stream || !global)
        return (LONG)0x80004003u; /* E_POINTER */
    *global = 0;
    if (stream->Vtbl != &g_sv_stream_vtbl || !stream->Data)
        return (LONG)0x80030002u; /* STG_E_FILENOTFOUND */
    *global = stream->Data;
    return 0;
}

#include "FreeThreadedMarshaler.inc"

/* oleacc imports these OLE32 entry points even when it only uses the
 * accessibility proxy locally. Keep unsupported interface marshaling
 * explicit; a false S_OK here makes callers consume an invalid stream. */
__declspec(dllexport) LONG CoMarshalInterface(SV_ISTREAM *stream,
    const GUID_K *iid, void *object, DWORD destination, void *context,
    DWORD flags)
{
    (void)stream; (void)iid; (void)object; (void)destination;
    (void)context; (void)flags;
    return (LONG)0x80004001u;
}
__declspec(dllexport) LONG CoReleaseMarshalData(SV_ISTREAM *stream)
{ (void)stream; return (LONG)0x80004001u; }
__declspec(dllexport) LONG CoUnmarshalInterface(SV_ISTREAM *stream,
    const GUID_K *iid, void **object)
{
    (void)stream; (void)iid;
    if (object) *object = 0;
    return object ? (LONG)0x80004001u : (LONG)0x80004003u;
}
/* oleacc's HWND/HMENU NDR user-marshaling helpers carry local handle values.
 * These are sufficient for same-process calls; the 64-suffixed exports use
 * the same native-width representation in this x64-only build. */
#define SV_DEFINE_HANDLE_USER_MARSHAL(Name) \
__declspec(dllexport) unsigned long Name##_UserSize(unsigned long *flags, \
    unsigned long offset, void **value) \
{ (void)flags; (void)value; return offset + sizeof(void *); } \
__declspec(dllexport) unsigned char *Name##_UserMarshal(unsigned long *flags, \
    unsigned char *buffer, void **value) \
{ (void)flags; *(void **)buffer = value ? *value : 0; return buffer + sizeof(void *); } \
__declspec(dllexport) unsigned char *Name##_UserUnmarshal(unsigned long *flags, \
    unsigned char *buffer, void **value) \
{ (void)flags; if (value) *value = *(void **)buffer; return buffer + sizeof(void *); } \
__declspec(dllexport) void Name##_UserFree(unsigned long *flags, void **value) \
{ (void)flags; (void)value; } \
__declspec(dllexport) unsigned long Name##_UserSize64(unsigned long *flags, \
    unsigned long offset, void **value) \
{ return Name##_UserSize(flags, offset, value); } \
__declspec(dllexport) unsigned char *Name##_UserMarshal64(unsigned long *flags, \
    unsigned char *buffer, void **value) \
{ return Name##_UserMarshal(flags, buffer, value); } \
__declspec(dllexport) unsigned char *Name##_UserUnmarshal64(unsigned long *flags, \
    unsigned char *buffer, void **value) \
{ return Name##_UserUnmarshal(flags, buffer, value); } \
__declspec(dllexport) void Name##_UserFree64(unsigned long *flags, void **value) \
{ Name##_UserFree(flags, value); }
SV_DEFINE_HANDLE_USER_MARSHAL(HWND)
SV_DEFINE_HANDLE_USER_MARSHAL(HMENU)
#undef SV_DEFINE_HANDLE_USER_MARSHAL

__declspec(dllexport) LONG OleLoadFromStream(SV_ISTREAM *stream,const GUID_K *iid,void **object)
{ (void)stream;(void)iid;if(object)*object=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleLoad(void *storage,const GUID_K *iid,void *client_site,void *bind_context,void **object)
{ (void)storage;(void)iid;(void)client_site;(void)bind_context;if(object)*object=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleCreate(const GUID_K *class_id,const GUID_K *iid,DWORD render_option,void *format,void *client_site,void *storage,void **object)
{ (void)class_id;(void)iid;(void)render_option;(void)format;(void)client_site;(void)storage;if(object)*object=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleCreateLinkToFile(const WCHAR *path,const GUID_K *iid,DWORD render_option,void *format,void *client_site,void *storage,void **object)
{ (void)path;(void)iid;(void)render_option;(void)format;(void)client_site;(void)storage;if(object)*object=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleCreateFromFile(const GUID_K *class_id,const WCHAR *path,const GUID_K *iid,DWORD render_option,void *format,void *client_site,void *storage,void **object)
{ (void)class_id;(void)path;(void)iid;(void)render_option;(void)format;(void)client_site;(void)storage;if(object)*object=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleCreateFromData(void *data,const GUID_K *iid,DWORD render_option,void *format,void *client_site,void *storage,void **object)
{ (void)data;(void)iid;(void)render_option;(void)format;(void)client_site;(void)storage;if(object)*object=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleCreateStaticFromData(void *data,const GUID_K *iid,DWORD render_option,void *format,void *client_site,void *storage,void **object)
{ (void)data;(void)iid;(void)render_option;(void)format;(void)client_site;(void)storage;if(object)*object=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleCreateLink(void *moniker,const GUID_K *iid,DWORD render_option,void *format,void *client_site,void *storage,void **object)
{ (void)moniker;(void)iid;(void)render_option;(void)format;(void)client_site;(void)storage;if(object)*object=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleCreateLinkFromData(void *data,const GUID_K *iid,DWORD render_option,void *format,void *client_site,void *storage,void **object)
{ (void)data;(void)iid;(void)render_option;(void)format;(void)client_site;(void)storage;if(object)*object=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG CreateDataCache(void *unknown,const GUID_K *class_id,const GUID_K *iid,void **object)
{ (void)unknown;(void)class_id;(void)iid;if(object)*object=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG CreateDataAdviseHolder(void **holder)
{ if(holder)*holder=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG CreateOleAdviseHolder(void **holder)
{ if(holder)*holder=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleRegGetMiscStatus(const GUID_K *class_id,DWORD aspect,DWORD *status)
{ (void)class_id;(void)aspect;if(status)*status=0;return (LONG)0x80040154u; }
__declspec(dllexport) LONG OleRegEnumVerbs(const GUID_K *class_id,void **verbs)
{ (void)class_id;if(verbs)*verbs=0;return (LONG)0x80040154u; }
__declspec(dllexport) LONG OleRegGetUserType(const GUID_K *class_id,DWORD form,WCHAR **user_type)
{ (void)class_id;(void)form;if(user_type)*user_type=0;return (LONG)0x80040154u; }
__declspec(dllexport) LONG OleGetIconOfClass(const GUID_K *class_id,WCHAR *user_type,BOOL use_type,void **icon)
{ (void)class_id;(void)user_type;(void)use_type;if(icon)*icon=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG SetConvertStg(void *storage,BOOL convert)
{ (void)storage;(void)convert;return 0; }
__declspec(dllexport) LONG WriteFmtUserTypeStg(void *storage,DWORD format,const WCHAR *user_type)
{ (void)storage;(void)format;(void)user_type;return (LONG)0x80004001u; }
__declspec(dllexport) LONG ReadFmtUserTypeStg(void *storage,DWORD *format,WCHAR **user_type)
{ (void)storage;if(format)*format=0;if(user_type)*user_type=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleSaveToStream(void *object,void *stream)
{ (void)object;(void)stream;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleSave(void *object,void *storage,BOOL same_as_load)
{ (void)object;(void)storage;(void)same_as_load;return (LONG)0x80004001u; }
typedef struct {
    WORD type, reserved[3];
    union {
        ULONGLONG scalar;
        void *object;
        struct { DWORD count; void *data; } vector;
    } value;
} COM_PROPVARIANT;

enum {
    PV_BSTR = 8, PV_DISPATCH = 9, PV_UNKNOWN = 13, PV_LPSTR = 30,
    PV_LPWSTR = 31, PV_BLOB = 65, PV_STREAM = 66, PV_STORAGE = 67,
    PV_CLSID = 72, PV_VECTOR = 0x1000, PV_ARRAY = 0x2000,
    PV_BYREF = 0x4000
};

static BOOL pv_is_interface(WORD type)
{
    return type == PV_UNKNOWN || type == PV_DISPATCH ||
           type == PV_STREAM || type == PV_STORAGE;
}

static BOOL pv_is_string(WORD type)
{
    return type == PV_LPSTR || type == PV_LPWSTR || type == PV_BSTR;
}

static SIZE_T pv_vector_stride(WORD type)
{
    switch (type) {
    case 16: case 17: return 1; /* I1, UI1 */
    case 2: case 11: case 18: return 2; /* I2, BOOL, UI2 */
    case 3: case 4: case 10: case 19: case 22: case 23:
        return 4; /* I4, R4, ERROR, UI4, INT, UINT */
    case 5: case 6: case 7: case 20: case 21: case 64:
        return 8; /* R8, CY, DATE, I8, UI8, FILETIME */
    case PV_CLSID: return sizeof(GUID_K);
    default: return pv_is_string(type) ? sizeof(void *) : 0;
    }
}

static BOOL pv_copy_string(WORD type, const void *input, void **output)
{
    *output = 0;
    if (!input) return 1;
    SIZE_T size;
    if (type == PV_BSTR) {
        HANDLE oleaut = LoadLibraryA("oleaut32.dll");
        WCHAR *(*allocate)(const WCHAR *, UINT) =
            (void *)GetProcAddress(oleaut, "SysAllocStringLen");
        if (!allocate) return 0;
        DWORD bytes = ((const DWORD *)input)[-1];
        *output = allocate(input, bytes / sizeof(WCHAR));
        return *output != 0;
    }
    if (type == PV_LPWSTR) {
        const WCHAR *str = input;
        SIZE_T length = 0;
        while (str[length]) ++length;
        size = (length + 1) * sizeof(*str);
    } else {
        const char *str = input;
        size = 0;
        while (str[size++]) {}
    }
    *output = CoTaskMemAlloc(size);
    if (!*output) return 0;
    memcpy(*output, input, size);
    return 1;
}

static void pv_free_string(WORD type, void *string)
{
    if (!string) return;
    if (type != PV_BSTR) {
        CoTaskMemFree(string);
        return;
    }
    HANDLE oleaut = GetModuleHandleA("oleaut32.dll");
    void (*release)(WCHAR *) = (void *)GetProcAddress(oleaut, "SysFreeString");
    if (release) release(string);
}

__declspec(dllexport) LONG PropVariantClear(COM_PROPVARIANT *value)
{
    if (!value) return 0;
    WORD type = value->type;
    if (type & PV_BYREF) {
        memset(value, 0, sizeof(*value));
        return 0;
    }
    if (type & PV_VECTOR) {
        WORD element = type & ~PV_VECTOR;
        if (pv_is_string(element) && value->value.vector.data) {
            void **strings = value->value.vector.data;
            for (DWORD i = 0; i < value->value.vector.count; ++i)
                pv_free_string(element, strings[i]);
        }
        CoTaskMemFree(value->value.vector.data);
    } else if (pv_is_interface(type)) {
        sv_com_release(value->value.object);
    } else if (pv_is_string(type)) {
        pv_free_string(type, value->value.object);
    } else if (type == PV_BLOB) {
        CoTaskMemFree(value->value.vector.data);
    } else if (type == PV_CLSID) {
        CoTaskMemFree(value->value.object);
    } else if (type & PV_ARRAY) {
        HANDLE oleaut = GetModuleHandleA("oleaut32.dll");
        LONG (*destroy)(void *) = (void *)GetProcAddress(oleaut, "SafeArrayDestroy");
        if (value->value.object && !destroy) return (LONG)0x80004001u;
        if (value->value.object) {
            LONG result = destroy(value->value.object);
            if (result < 0) return result;
        }
    }
    memset(value, 0, sizeof(*value));
    return 0;
}

__declspec(dllexport) LONG PropVariantCopy(COM_PROPVARIANT *destination,
                                          const COM_PROPVARIANT *source)
{
    if (!destination || !source) return (LONG)0x80070057u;
    if (destination == source) return 0;
    COM_PROPVARIANT copy = *source;
    WORD type = copy.type;
    if (type & PV_BYREF) {
        *destination = copy;
        return 0;
    }
    if (type & PV_ARRAY) {
        HANDLE oleaut = GetModuleHandleA("oleaut32.dll");
        LONG (*copy_array)(void *, void **) =
            (void *)GetProcAddress(oleaut, "SafeArrayCopy");
        if (copy.value.object && !copy_array) return (LONG)0x80004001u;
        if (copy.value.object) {
            LONG result = copy_array(source->value.object, &copy.value.object);
            if (result < 0) return result;
        }
    } else if ((type & PV_VECTOR) || type == PV_BLOB) {
        WORD element = type & ~PV_VECTOR;
        SIZE_T stride = type == PV_BLOB ? 1 : pv_vector_stride(element);
        DWORD count = copy.value.vector.count;
        if (!stride || (count && !source->value.vector.data))
            return (LONG)0x80070057u;
        SIZE_T bytes = count * stride;
        copy.value.vector.data = bytes ? CoTaskMemAlloc(bytes) : 0;
        if (bytes && !copy.value.vector.data) return (LONG)0x8007000eu;
        if (bytes && pv_is_string(element)) {
            void **output = copy.value.vector.data;
            void *const *input = source->value.vector.data;
            memset(output, 0, bytes);
            for (DWORD i = 0; i < count; ++i) {
                if (pv_copy_string(element, input[i], &output[i])) continue;
                PropVariantClear(&copy);
                return (LONG)0x8007000eu;
            }
        } else if (bytes) {
            memcpy(copy.value.vector.data, source->value.vector.data, bytes);
        }
    } else if (pv_is_string(type)) {
        if (!pv_copy_string(type, source->value.object, &copy.value.object))
            return (LONG)0x8007000eu;
    } else if (pv_is_interface(type)) {
        sv_com_addref(copy.value.object);
    } else if (type == PV_CLSID && copy.value.object) {
        copy.value.object = CoTaskMemAlloc(sizeof(GUID_K));
        if (!copy.value.object) return (LONG)0x8007000eu;
        memcpy(copy.value.object, source->value.object, sizeof(GUID_K));
    }
    *destination = copy;
    return 0;
}

__declspec(dllexport) LONG FreePropVariantArray(DWORD count, COM_PROPVARIANT *values)
{
    if (!values && count) return (LONG)0x80070057u;
    LONG status = 0;
    for (DWORD i = 0; i < count; ++i) {
        LONG result = PropVariantClear(&values[i]);
        if (result < 0 && status >= 0) status = result;
    }
    return status;
}
__declspec(dllexport) LONG WriteClassStg(void *storage,const GUID_K *class_id)
{ (void)storage;(void)class_id;return (LONG)0x80004001u; }
__declspec(dllexport) LONG CoGetInterfaceAndReleaseStream(SV_ISTREAM *stream,const GUID_K *iid,void **object)
{ (void)iid;if(object)*object=0;if(stream&&stream->Vtbl)stream->Vtbl->Release(stream);return (LONG)0x80004002u; }
__declspec(dllexport) LONG CoMarshalInterThreadInterfaceInStream(const GUID_K *iid,void *object,SV_ISTREAM **stream)
{ (void)iid;(void)object;if(stream)*stream=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG GetClassFile(const WCHAR *filename,GUID_K *class_id)
{ (void)filename;if(class_id)memset(class_id,0,sizeof(*class_id));return (LONG)0x80040154u; }
__declspec(dllexport) LONG CreateFileMoniker(const WCHAR *path,void **moniker)
{ (void)path;if(moniker)*moniker=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG CreateItemMoniker(const WCHAR *delimiter,const WCHAR *item,void **moniker)
{ (void)delimiter;(void)item;if(moniker)*moniker=0;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleIsCurrentClipboard(void *data)
{ (void)data;return (LONG)0x800401d0u; }
__declspec(dllexport) LONG OleFlushClipboard(void)
{ return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleSetClipboard(void *data)
{ (void)data;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleGetClipboard(void **data)
{ if(data)*data=0;return (LONG)0x800401d0u; }
__declspec(dllexport) LONG OleRun(void *object)
{ (void)object;return (LONG)0x80004001u; }

typedef struct OLE_VIEW_OBJECT OLE_VIEW_OBJECT;
typedef struct {
    LONG (*QueryInterface)(OLE_VIEW_OBJECT *, const SV_GUID *, void **);
    DWORD (*AddRef)(OLE_VIEW_OBJECT *);
    DWORD (*Release)(OLE_VIEW_OBJECT *);
    LONG (*Draw)(OLE_VIEW_OBJECT *, DWORD, LONG, void *, void *, HANDLE, HANDLE,
                 const void *, const void *, BOOL (*)(DWORD_PTR), DWORD_PTR);
} OLE_VIEW_VTBL;
struct OLE_VIEW_OBJECT { const OLE_VIEW_VTBL *Vtbl; };

__declspec(dllexport) LONG OleDraw(OLE_VIEW_OBJECT *object, DWORD aspect,
                                   HANDLE dc, const void *bounds)
{
    static const SV_GUID iid = {0x10d, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
    if (!object || !dc || !bounds) return (LONG)0x80070057u;
    OLE_VIEW_OBJECT *view = 0;
    LONG result = object->Vtbl->QueryInterface(object, &iid, (void **)&view);
    if (result < 0) return result;
    result = view->Vtbl->Draw(view, aspect, -1, 0, 0, 0, dc, bounds, 0, 0, 0);
    view->Vtbl->Release(view);
    return result;
}

__declspec(dllexport) LONG OleIsRunning(void *object)
{ (void)object;return 1; }
__declspec(dllexport) LONG OleSetContainedObject(void *object,BOOL contained)
{ (void)object;(void)contained;return 0; }
__declspec(dllexport) LONG OleLockRunning(void *object,BOOL lock,BOOL last_unlock_closes)
{ (void)object;(void)lock;(void)last_unlock_closes;return 0; }
__declspec(dllexport) void OleUninitialize(void)
{
    SV_APARTMENT *apt = sv_apartment();
    if (apt && apt->ole_depth) {
        --apt->ole_depth;
        CoUninitialize();
    }
}
__declspec(dllexport) LONG OleInitialize(void *reserved)
{
    LONG hr = CoInitialize(reserved);
    if (hr < 0) return hr;
    return sv_apartment()->ole_depth++ ? 1 : 0;
}
__declspec(dllexport) LONG OleQueryLinkFromData(void *data,void *class_id,void *source,void *link_source)
{ (void)data;(void)class_id;(void)source;(void)link_source;return (LONG)0x80004001u; }
__declspec(dllexport) LONG OleQueryCreateFromData(void *data,void *class_id,void *source,void *create)
{ (void)data;(void)class_id;(void)source;(void)create;return (LONG)0x80004001u; }
__declspec(dllexport) void *OleDuplicateData(void *data,DWORD format,UINT flags)
{ (void)data;(void)format;(void)flags;return 0; }
__declspec(dllexport) LONG GetRunningObjectTable(DWORD reserved,void **table)
{ (void)reserved;if(table)*table=0;return (LONG)0x80004001u; }
__declspec(dllexport) BOOL OleDestroyMenuDescriptor(void *descriptor)
{ (void)descriptor;return 1; }
__declspec(dllexport) LONG OleSetMenuDescriptor(void *descriptor,void *window,void *frame,void *active_object,void *frame_info)
{ (void)descriptor;(void)window;(void)frame;(void)active_object;(void)frame_info;return 0; }
__declspec(dllexport) LONG CreateGenericComposite(void *outer,void *inner,void **composite)
{ (void)outer;(void)inner;if(composite)*composite=0;return (LONG)0x80004001u; }
__declspec(dllexport) void *OleCreateMenuDescriptor(void *menu,void *group_widths)
{ (void)menu;(void)group_widths;return 0; }
__declspec(dllexport) LONG OleTranslateAccelerator(void *frame,void *active_object,void *message)
{ (void)frame;(void)active_object;(void)message;return (LONG)0x80004001u; }
__declspec(dllexport) BOOL IsAccelerator(void *table,void *message,WORD *command)
{ (void)table;(void)message;if(command)*command=0;return 0; }
__declspec(dllexport) LONG RevokeDragDrop(void *window)
{ (void)window;return (LONG)0x80004001u; }
__declspec(dllexport) LONG RegisterDragDrop(void *window,void *target)
{ (void)window;(void)target;return (LONG)0x80004001u; }
__declspec(dllexport) LONG DoDragDrop(void *data,void *source,DWORD effects,DWORD *result)
{ (void)data;(void)source;(void)effects;if(result)*result=0;return (LONG)0x80004001u; }

typedef struct _BIND_CONTEXT BIND_CONTEXT;
typedef struct _BIND_CONTEXT_VTBL {
    LONG  (*QueryInterface)(BIND_CONTEXT *, const GUID_K *, void **);
    DWORD (*AddRef)(BIND_CONTEXT *);
    DWORD (*Release)(BIND_CONTEXT *);
    LONG  (*RegisterObjectBound)(BIND_CONTEXT *, void *);
    LONG  (*RevokeObjectBound)(BIND_CONTEXT *, void *);
    LONG  (*ReleaseBoundObjects)(BIND_CONTEXT *);
    LONG  (*SetBindOptions)(BIND_CONTEXT *, void *);
    LONG  (*GetBindOptions)(BIND_CONTEXT *, void *);
    LONG  (*GetRunningObjectTable)(BIND_CONTEXT *, void **);
    LONG  (*RegisterObjectParam)(BIND_CONTEXT *, WCHAR *, void *);
    LONG  (*GetObjectParam)(BIND_CONTEXT *, WCHAR *, void **);
    LONG  (*EnumObjectParam)(BIND_CONTEXT *, void **);
    LONG  (*RevokeObjectParam)(BIND_CONTEXT *, WCHAR *);
} BIND_CONTEXT_VTBL;

typedef struct bind_entry {
    struct bind_entry *next;
    void *object;
    BOOL named, null_key;
    WCHAR key[];
} BIND_ENTRY;

struct _BIND_CONTEXT {
    const BIND_CONTEXT_VTBL *Vtbl;
    volatile LONG References;
    BIND_ENTRY *entries;
    DWORD options[12]; /* BIND_OPTS3 on Win64 */
};

static LONG bind_context_query_interface(BIND_CONTEXT *context,
                                          const GUID_K *iid, void **object)
{
    if (!object)
        return (LONG)0x80070057L;
    *object = 0;
    if (!guid_equal(iid, &g_iid_iunknown) &&
        !guid_equal(iid, &g_iid_ibindctx))
        return (LONG)0x80004002L;
    __sync_add_and_fetch(&context->References, 1);
    *object = context;
    return 0;
}

static DWORD bind_context_add_ref(BIND_CONTEXT *context)
{
    return (DWORD)__sync_add_and_fetch(&context->References, 1);
}

static DWORD bind_ref(void *object, unsigned method)
{
    void **vt = *(void ***)object;
    return ((DWORD (*)(void *))vt[method])(object);
}

/* Bound objects and named parameters have different lifetimes. Detach
 * entries before calling Release, which may call back into the context. */
static void bind_dispose(BIND_ENTRY *entry)
{
    bind_ref(entry->object, 2);
    CoTaskMemFree(entry);
}

static DWORD bind_context_release(BIND_CONTEXT *context)
{
    DWORD refs = __sync_sub_and_fetch(&context->References, 1);
    if (!refs) {
        while (context->entries) {
            BIND_ENTRY *entry = context->entries;
            context->entries = entry->next;
            bind_dispose(entry);
        }
        CoTaskMemFree(context);
    }
    return refs;
}

static BIND_ENTRY **bind_find(BIND_CONTEXT *ctx, const WCHAR *key, void *bound)
{
    BIND_ENTRY **link = &ctx->entries;
    for (; *link; link = &(*link)->next) {
        BIND_ENTRY *entry = *link;
        if (!entry->named) {
            if (bound && entry->object == bound) break;
        } else if (!bound) {
            if (!key || entry->null_key) {
                if (!key && entry->null_key) break;
                continue;
            }
            SIZE_T i = 0;
            while (key[i] && key[i] == entry->key[i]) ++i;
            if (key[i] == entry->key[i]) break;
        }
    }
    return link;
}

static LONG bind_store(BIND_CONTEXT *ctx, const WCHAR *key, void *object, BOOL named)
{
    if (!object) return (LONG)0x80070057u;
    SIZE_T length = 0;
    if (key) while (key[length]) ++length;
    BIND_ENTRY *entry = CoTaskMemAlloc(sizeof(*entry) + (length+1)*sizeof(WCHAR));
    if (!entry) return (LONG)0x8007000eu;
    entry->named = named;
    entry->null_key = !key;
    entry->object = object;
    if (key) for (SIZE_T i=0; i<=length; ++i) entry->key[i] = key[i];
    bind_ref(object, 1);
    BIND_ENTRY *old = 0;
    if (named) {
        BIND_ENTRY **link = bind_find(ctx,key,0);
        old = *link;
        if (old) *link = old->next;
    }
    entry->next = ctx->entries;
    ctx->entries = entry;
    if (old) bind_dispose(old);
    return 0;
}

static LONG bind_register(BIND_CONTEXT *ctx, void *object)
{ return bind_store(ctx,0,object,0); }

static LONG bind_set_param(BIND_CONTEXT *ctx, WCHAR *key, void *object)
{ return bind_store(ctx,key,object,1); }

static LONG bind_get_param(BIND_CONTEXT *ctx, WCHAR *key, void **out)
{
    if (!out) return (LONG)0x80004003u;
    *out = 0;
    BIND_ENTRY *entry = *bind_find(ctx,key,0);
    if (!entry) return (LONG)0x80004005u;
    *out = entry->object;
    bind_ref(*out,1);
    return 0;
}

static LONG bind_remove(BIND_ENTRY **link)
{
    BIND_ENTRY *entry = *link;
    if (!entry) return (LONG)0x800401e9u; /* MK_E_NOTBOUND */
    *link = entry->next;
    bind_dispose(entry);
    return 0;
}

static LONG bind_revoke(BIND_CONTEXT *ctx, void *object)
{ return object ? bind_remove(bind_find(ctx,0,object)) : (LONG)0x80070057u; }

static LONG bind_revoke_param(BIND_CONTEXT *ctx, WCHAR *key)
{ return bind_remove(bind_find(ctx,key,0)); }

static LONG bind_release_objects(BIND_CONTEXT *ctx)
{
    BIND_ENTRY **link = &ctx->entries, *detached = 0;
    while (*link) {
        BIND_ENTRY *entry = *link;
        if (entry->named) { link = &entry->next; continue; }
        *link = entry->next;
        entry->next = detached;
        detached = entry;
    }
    while (detached) {
        BIND_ENTRY *entry = detached;
        detached = entry->next;
        bind_dispose(entry);
    }
    return 0;
}

static LONG bind_options(BIND_CONTEXT *ctx, void *options, BOOL set)
{
    if (!options || *(DWORD *)options < 16) return (LONG)0x80070057u;
    DWORD size = *(DWORD *)options;
    if (size > sizeof(ctx->options)) size = sizeof(ctx->options);
    BYTE *data = options, *stored = (BYTE *)ctx->options;
    for (DWORD i=4; i<size; ++i) {
        if (set) stored[i] = data[i];
        else data[i] = stored[i];
    }
    if (!set) *(DWORD *)options = size;
    return 0;
}
static LONG bind_set_options(BIND_CONTEXT *ctx, void *opts)
{ return bind_options(ctx,opts,1); }
static LONG bind_get_options(BIND_CONTEXT *ctx, void *opts)
{ return bind_options(ctx,opts,0); }
static LONG bind_unavailable(BIND_CONTEXT *ctx, void **out)
{
    (void)ctx;
    if (out) *out = 0;
    return (LONG)0x80004001u;
}

static const BIND_CONTEXT_VTBL g_bind_context_vtbl = {
    bind_context_query_interface, bind_context_add_ref, bind_context_release,
    bind_register, bind_revoke, bind_release_objects, bind_set_options, bind_get_options,
    bind_unavailable, bind_set_param, bind_get_param, bind_unavailable, bind_revoke_param
};

__declspec(dllexport) LONG CreateBindCtx(DWORD reserved, void **bind_context)
{
    if (!bind_context) return (LONG)0x80070057u;
    *bind_context = 0;
    if (reserved) return (LONG)0x80070057u;
    BIND_CONTEXT *ctx = HeapAlloc(GetProcessHeap(), 8, sizeof(*ctx));
    if (!ctx) return (LONG)0x8007000eu;
    ctx->Vtbl = &g_bind_context_vtbl;
    ctx->References = 1;
    ctx->options[2] = 2; /* STGM_READWRITE */
    ctx->options[5] = 21; /* CLSCTX_SERVER */
    *bind_context = ctx;
    return 0;
}

extern NTSTATUS NtOpenKey(HANDLE *key, DWORD access, OBJECT_ATTRIBUTES *attributes);
extern NTSTATUS NtQueryValueKey(HANDLE key, const UNICODE_STRING_K *name,
                               DWORD info_class, void *info, DWORD capacity,
                               DWORD *used);

static HANDLE com_load_inproc_server(const GUID_K *class_id, LONG *status)
{
    WCHAR path[112] = L"\\Registry\\Machine\\Software\\Classes\\CLSID\\";
    const WCHAR suffix[] = L"\\InprocServer32";
    UINT length = 0;
    while (path[length]) ++length;
    if (!StringFromGUID2(class_id, path + length, 39))
        return 0;
    length += 38;
    memcpy(path + length, suffix, sizeof(suffix));
    length += sizeof(suffix) / sizeof(WCHAR) - 1;
    UNICODE_STRING_K key_name = {length * 2, (length + 1) * 2, path};
    OBJECT_ATTRIBUTES attributes = {
        sizeof(attributes), 0, &key_name, 0x40, 0, 0
    };
    HANDLE key = 0;
    if (NtOpenKey(&key, 1, &attributes) < 0)
        return 0;

    struct {
        DWORD title_index, type, size;
        WCHAR data[260];
        DWORD padding;
    } value;
    UNICODE_STRING_K default_name = {0};
    DWORD used = 0;
    NTSTATUS result = NtQueryValueKey(key, &default_name, 2, &value,
                                      sizeof(value), &used);
    NtClose(key);
    if (result < 0 || used > sizeof(value) || value.type != 1 ||
        value.size < sizeof(WCHAR) || value.size > sizeof(value.data) ||
        value.size % sizeof(WCHAR) ||
        value.data[value.size / sizeof(WCHAR) - 1] != 0)
        return 0;

    *status = (LONG)0x800401f8u; /* CO_E_DLLNOTFOUND */
    return LoadLibraryW(value.data);
}

static LONG com_get_inproc_class_object(const GUID_K *class_id,
                                        const GUID_K *iid, void **object)
{
    typedef LONG (*GET_CLASS_OBJECT)(const GUID_K *, const GUID_K *, void **);
    LONG result = (LONG)0x80040154u; /* REGDB_E_CLASSNOTREG */
    HANDLE module = com_load_inproc_server(class_id, &result);
    if (!module)
        return result;

    GET_CLASS_OBJECT get_class_object =
        (GET_CLASS_OBJECT)GetProcAddress(module, "DllGetClassObject");
    if (!get_class_object)
        return (LONG)0x800401f9u; /* CO_E_ERRORINDLL */
    return get_class_object(class_id, iid, object);
}

__declspec(dllexport) LONG CoGetClassObject(const GUID_K *class_id, DWORD context,
                                           void *server, const GUID_K *iid,
                                           void **object)
{
    (void)server;
    if (!object)
        return (LONG)0x80004003u; /* E_POINTER */
    *object = 0;
    if (!class_id || !iid)
        return (LONG)0x80070057u; /* E_INVALIDARG */

    for (unsigned i = 0; i < 32; ++i) {
        if (g_class_objects[i].Used && (g_class_objects[i].Context & context) &&
            guid_equal(class_id, &g_class_objects[i].ClassId)) {
            void *registered = g_class_objects[i].Object;
            void **vtable = *(void ***)registered;
            return ((LONG (*)(void *, const GUID_K *, void **))vtable[0])(registered, iid, object);
        }
    }

    if (context & 1u) /* CLSCTX_INPROC_SERVER */
        return com_get_inproc_class_object(class_id, iid, object);
    return (LONG)0x80040154u; /* REGDB_E_CLASSNOTREG */
}

__declspec(dllexport) LONG CoCreateInstance(const GUID_K *class_id,
                                             void *outer, DWORD context,
                                             const GUID_K *interface_id,
                                             void **object)
{
    static const GUID_K class_factory = {1, 0, 0,
        {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};
    typedef struct SV_CLASS_FACTORY SV_CLASS_FACTORY;
    typedef struct {
        LONG (*QueryInterface)(SV_CLASS_FACTORY *, const GUID_K *, void **);
        DWORD (*AddRef)(SV_CLASS_FACTORY *);
        DWORD (*Release)(SV_CLASS_FACTORY *);
        LONG (*CreateInstance)(SV_CLASS_FACTORY *, void *, const GUID_K *, void **);
    } SV_CLASS_FACTORY_VTBL;
    struct SV_CLASS_FACTORY { const SV_CLASS_FACTORY_VTBL *Vtbl; };
    if (!object)
        return (LONG)0x80004003u; /* E_POINTER */
    *object = 0;
    if (!class_id || !interface_id)
        return (LONG)0x80070057u; /* E_INVALIDARG */

    SV_CLASS_FACTORY *factory = 0;
    LONG result = CoGetClassObject(class_id, context, 0, &class_factory, (void **)&factory);
    if (result < 0)
        return result;
    if (!factory)
        return (LONG)0x800401f9u;
    result = factory->Vtbl->CreateInstance(factory, outer, interface_id, object);
    factory->Vtbl->Release(factory);
    return result;
}

/* ------------------------------------------------------------------ */
/* Minimal VERSION.dll surface (the loader aliases VERSION to us)      */
/* ------------------------------------------------------------------ */

static BOOL wide_contains_ascii(const WCHAR *wide, const char *ascii)
{
    if (!wide || !ascii)
        return 0;
    for (; *wide; wide++) {
        const WCHAR *w = wide;
        const char *a = ascii;
        while (*a && *w == (WCHAR)(BYTE)*a) {
            w++;
            a++;
        }
        if (!*a)
            return 1;
    }
    return 0;
}

__declspec(dllexport) DWORD GetFileVersionInfoSizeExW(DWORD flags,
                                                       const WCHAR *filename,
                                                       DWORD *handle)
{
    (void)flags; (void)filename;
    if (handle)
        *handle = 0;
    return 64;
}

__declspec(dllexport) BOOL GetFileVersionInfoExW(DWORD flags,
                                                 const WCHAR *filename,
                                                 DWORD handle, DWORD length,
                                                 void *data)
{
    (void)flags; (void)filename; (void)handle;
    if (!data || length < 4) {
        SetLastError(122);
        return 0;
    }
    memset(data, 0, length);
    return 1;
}

__declspec(dllexport) BOOL VerQueryValueW(const void *block,
                                          const WCHAR *subblock,
                                          void **value, unsigned *length)
{
    static DWORD translation = 0x04B00409; /* en-US, Unicode code page */
    static WCHAR internal_name[] = {
        'w','h','e','r','e','.','e','x','e',0
    };
    (void)block;
    if (!subblock || !value || !length)
        return 0;
    if (wide_contains_ascii(subblock, "Translation")) {
        *value = &translation;
        *length = sizeof(translation);
        return 1;
    }
    if (wide_contains_ascii(subblock, "InternalName")) {
        *value = internal_name;
        *length = sizeof(internal_name) / sizeof(internal_name[0]);
        return 1;
    }
    *value = 0;
    *length = 0;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Module file name (from PEB->ProcessParameters ImagePathName)        */
/* ------------------------------------------------------------------ */

__declspec(dllexport) DWORD GetModuleFileNameA(HANDLE module, char *buf,
                                               DWORD size)
{
    PEB *peb = NtCurrentPeb();
    if (!module)
        module = (HANDLE)peb->ImageBaseAddress;
    if (!buf || !size || !peb->Ldr)
        return 0;

    UNICODE_STRING *path = 0;
    LIST_ENTRY *head = &peb->Ldr->InLoadOrderModuleList;
    for (LIST_ENTRY *p = head->Flink; p && p != head; p = p->Flink) {
        LDR_ENTRY *entry = (LDR_ENTRY *)p;
        if (entry->DllBase == module) {
            path = &entry->FullDllName;
            break;
        }
    }
    if (!path || !path->Buffer)
        return 0;

    DWORD length = path->Length / sizeof(WCHAR);
    DWORD n = length < size - 1 ? length : size - 1;
    for (DWORD i = 0; i < n; i++)
        buf[i] = (char)path->Buffer[i];
    buf[n] = 0;
    if (n < length)
        SetLastError(122);
    return n;
}

__declspec(dllexport) DWORD GetModuleFileNameW(HANDLE module, WCHAR *buf,
                                               DWORD size)
{
    PEB *peb = NtCurrentPeb();
    if (!module)
        module = (HANDLE)peb->ImageBaseAddress;
    if (!buf || !size || !peb->Ldr)
        return 0;

    UNICODE_STRING *path = 0;
    LIST_ENTRY *head = &peb->Ldr->InLoadOrderModuleList;
    for (LIST_ENTRY *p = head->Flink; p && p != head; p = p->Flink) {
        LDR_ENTRY *entry = (LDR_ENTRY *)p;
        if (entry->DllBase == module) {
            path = &entry->FullDllName;
            break;
        }
    }
    if (!path || !path->Buffer)
        return 0;

    DWORD len = path->Length / sizeof(WCHAR);
    DWORD n = len < size - 1 ? len : size - 1;
    for (DWORD i = 0; i < n; i++)
        buf[i] = path->Buffer[i];
    buf[n] = 0;
    if (n < len)
        SetLastError(122); /* ERROR_INSUFFICIENT_BUFFER */
    return n;
}

/* ------------------------------------------------------------------ */
/* Minimal USER32 window-class registry                                */
/* ------------------------------------------------------------------ */

typedef WORD ATOM;
typedef long long LRESULT;
typedef LRESULT (*WNDPROC)(HANDLE window, DWORD message,
                          ULONGLONG wparam, long long lparam);

typedef struct _WNDCLASSEXW {
    DWORD   cbSize;
    DWORD   style;
    WNDPROC lpfnWndProc;
    int     cbClsExtra;
    int     cbWndExtra;
    HANDLE  hInstance;
    HANDLE  hIcon;
    HANDLE  hCursor;
    HANDLE  hbrBackground;
    const WCHAR *lpszMenuName;
    const WCHAR *lpszClassName;
    HANDLE  hIconSm;
} WNDCLASSEXW;

#define USER_MAX_CLASSES 32
#define USER_CLASS_NAME_MAX 128

typedef struct _USER_CLASS {
    BOOL    Used;
    ATOM    Atom;
    DWORD   Style;
    WNDPROC WindowProc;
    int     WindowExtra;
    HANDLE  Instance;
    WCHAR   Name[USER_CLASS_NAME_MAX];
} USER_CLASS;

static USER_CLASS g_user_classes[USER_MAX_CLASSES];

#define USER_MAX_WINDOWS 64
typedef struct _USER_WINDOW {
    BOOL       Used;
    USER_CLASS *Class;
    DWORD      ExStyle;
    DWORD      Style;
    int        X;
    int        Y;
    int        Width;
    int        Height;
    HANDLE     Parent;
    HANDLE     Menu;
    HANDLE     Instance;
    void       *CreateParameter;
    DWORD      Band;
} USER_WINDOW;

static USER_WINDOW g_user_windows[USER_MAX_WINDOWS];
static HANDLE g_user_message_event;

typedef struct _USER_CURSOR {
    DWORD ResourceId;
} USER_CURSOR;

static USER_CURSOR g_user_system_cursors[] = {
    { 32512 }, /* IDC_ARROW */
    { 32513 }, /* IDC_IBEAM */
    { 32514 }, /* IDC_WAIT */
    { 32515 }, /* IDC_CROSS */
    { 32516 }, /* IDC_UPARROW */
    { 32642 }, /* IDC_SIZENWSE */
    { 32643 }, /* IDC_SIZENESW */
    { 32644 }, /* IDC_SIZEWE */
    { 32645 }, /* IDC_SIZENS */
    { 32646 }, /* IDC_SIZEALL */
    { 32648 }, /* IDC_NO */
    { 32649 }, /* IDC_HAND */
    { 32650 }, /* IDC_APPSTARTING */
    { 32651 }  /* IDC_HELP */
};

static BOOL user_class_name_equal(const WCHAR *a, const WCHAR *b)
{
    if (!a || !b)
        return 0;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

__declspec(dllexport) ATOM RegisterClassExW(const WNDCLASSEXW *window_class)
{
    if (!window_class || window_class->cbSize < sizeof(WNDCLASSEXW) ||
        !window_class->lpszClassName || !window_class->lpfnWndProc) {
        SetLastError(87); /* ERROR_INVALID_PARAMETER */
        return 0;
    }

    for (int i = 0; i < USER_MAX_CLASSES; i++) {
        USER_CLASS *entry = &g_user_classes[i];
        if (entry->Used && entry->Instance == window_class->hInstance &&
            user_class_name_equal(entry->Name, window_class->lpszClassName)) {
            SetLastError(1410); /* ERROR_CLASS_ALREADY_EXISTS */
            return 0;
        }
    }

    for (int i = 0; i < USER_MAX_CLASSES; i++) {
        USER_CLASS *entry = &g_user_classes[i];
        if (!entry->Used) {
            int n = 0;
            while (window_class->lpszClassName[n] &&
                   n + 1 < USER_CLASS_NAME_MAX) {
                entry->Name[n] = window_class->lpszClassName[n];
                n++;
            }
            entry->Name[n] = 0;
            entry->Atom = (ATOM)(i + 1);
            entry->Style = window_class->style;
            entry->WindowProc = window_class->lpfnWndProc;
            entry->WindowExtra = window_class->cbWndExtra;
            entry->Instance = window_class->hInstance;
            entry->Used = 1;
            SetLastError(0);
            return entry->Atom;
        }
    }

    SetLastError(8); /* ERROR_NOT_ENOUGH_MEMORY */
    return 0;
}

extern ULONGLONG NtUserRegisterWindowMessage(const UNICODE_STRING_K *name);

__declspec(dllexport) DWORD RegisterWindowMessageW(const WCHAR *message_name)
{
    DWORD length = 0;
    if (message_name)
        while (length < 64 && message_name[length]) length++;
    if (!length || length >= 64) {
        SetLastError(87); /* ERROR_INVALID_PARAMETER */
        return 0;
    }

    UNICODE_STRING_K name = {
        (WCHAR)(length * sizeof(WCHAR)),
        (WCHAR)((length + 1) * sizeof(WCHAR)),
        (WCHAR *)message_name
    };
    DWORD id = (DWORD)NtUserRegisterWindowMessage(&name);
    if (!id) SetLastError(8); /* ERROR_NOT_ENOUGH_MEMORY */
    return id;
}

__declspec(dllexport) HANDLE LoadCursorW(HANDLE instance,
                                         const WCHAR *cursor_name)
{
    /* The standard cursor identifiers are MAKEINTRESOURCE values.  SVINDOWS does
     * not draw cursor bitmaps in USER32 yet, but callers still need stable,
     * typed handles while registering their window classes. */
    ULONGLONG raw_name = (ULONGLONG)cursor_name;
    if (!instance && raw_name <= 0xFFFFu) {
        DWORD id = (DWORD)raw_name;
        for (DWORD i = 0;
             i < sizeof(g_user_system_cursors) / sizeof(g_user_system_cursors[0]);
             i++) {
            if (g_user_system_cursors[i].ResourceId == id) {
                SetLastError(0);
                return &g_user_system_cursors[i];
            }
        }
    }

    SetLastError(1813); /* ERROR_RESOURCE_TYPE_NOT_FOUND */
    return 0;
}

static USER_CLASS *user_find_class(const WCHAR *class_name, HANDLE instance)
{
    ULONGLONG raw_name = (ULONGLONG)class_name;
    for (int i = 0; i < USER_MAX_CLASSES; i++) {
        USER_CLASS *entry = &g_user_classes[i];
        if (!entry->Used)
            continue;
        if (raw_name <= 0xFFFFu) {
            if (entry->Atom == (ATOM)raw_name)
                return entry;
        } else if (user_class_name_equal(entry->Name, class_name) &&
                   (!instance || !entry->Instance || entry->Instance == instance)) {
            return entry;
        }
    }
    return 0;
}

__declspec(dllexport) HANDLE CreateWindowInBand(
    DWORD ex_style, const WCHAR *class_name, const WCHAR *window_name,
    DWORD style, int x, int y, int width, int height, HANDLE parent,
    HANDLE menu, HANDLE instance, void *parameter, DWORD band)
{
    (void)window_name;
    USER_CLASS *window_class = user_find_class(class_name, instance);
    if (!window_class) {
        SetLastError(1407); /* ERROR_CANNOT_FIND_WND_CLASS */
        return 0;
    }

    for (int i = 0; i < USER_MAX_WINDOWS; i++) {
        USER_WINDOW *window = &g_user_windows[i];
        if (!window->Used) {
            window->Class = window_class;
            window->ExStyle = ex_style;
            window->Style = style;
            window->X = x;
            window->Y = y;
            window->Width = width;
            window->Height = height;
            window->Parent = parent;
            window->Menu = menu;
            window->Instance = instance;
            window->CreateParameter = parameter;
            window->Band = band;
            window->Used = 1;
            SetLastError(0);
            return window;
        }
    }

    SetLastError(8); /* ERROR_NOT_ENOUGH_MEMORY */
    return 0;
}

__declspec(dllexport) BOOL GetMessageW(void *message, HANDLE window,
                                       DWORD minimum, DWORD maximum)
{
    (void)window;
    (void)minimum;
    (void)maximum;
    if (!message) {
        SetLastError(87);
        return -1;
    }

    if (!g_user_message_event) {
        HANDLE event = CreateEventW(0, 0, 0, 0);
        if (!event)
            return -1;
        if (!__sync_bool_compare_and_swap(&g_user_message_event, 0, event))
            CloseHandle(event);
    }

    /* There is no WM_QUIT and no queued input yet. Waiting is the correct
     * observable behavior: returning zero would falsely tell the GUI thread to tear
     * down its GUI thread and immediately start another one. */
    for (;;) {
        NTSTATUS status = NtWaitForSingleObject(g_user_message_event, 0, 0);
        if (!NT_SUCCESS(status)) {
            SetLastError(ntstatus_to_win32(status));
            return -1;
        }
    }
}
