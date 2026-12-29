/* Windows 7 IPinnedList. The two shell lists have independent lifetimes
 * from interface pointers. Enumerators own snapshots so Modify can run
 * while clients are navigating a list. */
static const SHELL_GUID pin_iid = {0xbbd20037,0xbc0e,0x42f1,{0x91,0x3f,0xe2,0x93,0x6b,0xb0,0xea,0x0c}};
static const SHELL_GUID menu_cache_iid = {0x05a232fd,0x2bfb,0x4349,{0x9d,0x48,0x47,0x87,0xf3,0x17,0xf5,0x0a}};
static const SHELL_GUID shell_class_ids[] = {
    {0xa2a9545d,0xa0c2,0x42b4,{0x97,0x08,0xa0,0xb2,0xba,0xdd,0x77,0xc8}},
    {0x90aa3a4e,0x1cba,0x4233,{0xb8,0xbb,0x53,0x57,0x73,0xd4,0x84,0x49}},
    {0x660b90c8,0x73a9,0x4b58,{0x8c,0xae,0x35,0x5b,0x7f,0x55,0x34,0x1b}},
    {0x603d3800,0xbd81,0x11d0,{0xa3,0xa5,0,0xc0,0x4f,0xd7,6,0xec}},
    {0x104846ab,0x42b1,0x4e38,{0xa8,0x0d,0x13,0x6f,0x78,0xc3,0xf2,0x58}},
    {0xbde9ee7c,0x329f,0x4fcf,{0xba,0x7a,0xf8,0xc6,0xe9,0xb4,0x57,0x9d}},
    {0xc206f324,0xbb45,0x4765,{0x93,0xff,0x3b,0xca,0x73,0x06,0xff,0x2e}}
};
#define PIN_NOMEM ((HRESULT)0x8007000eu)
#define PIN_INVALID ((HRESULT)0x80070057u)
typedef struct {
    const void *methods;
    DWORD refs;
    const SHELL_GUID *iid;
    UINT kind;
} SHELL_COMPONENT;

static HRESULT component_query(SHELL_COMPONENT *self, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!iid || (!equal_guid(iid,&iid_unknown) && !equal_guid(iid,self->iid)))
        return SHELL_E_NOINTERFACE;
    __atomic_add_fetch(&self->refs,1,__ATOMIC_RELAXED);
    *out = self;
    return S_OK;
}
static DWORD component_add(SHELL_COMPONENT *self)
{ return __atomic_add_fetch(&self->refs,1,__ATOMIC_RELAXED); }
static DWORD component_release(SHELL_COMPONENT *self)
{
    DWORD n = __atomic_sub_fetch(&self->refs,1,__ATOMIC_ACQ_REL);
    if (!n) CoTaskMemFree(self);
    return n;
}

typedef struct {
    FS_ITEM_ID **items;
    DWORD count, changes;
    unsigned lock;
} PIN_SET;
static PIN_SET pin_sets[2];
static void pin_enter(PIN_SET *set)
{ while (__atomic_exchange_n(&set->lock,1,__ATOMIC_ACQUIRE)) {} }
static void pin_leave(PIN_SET *set)
{ __atomic_store_n(&set->lock,0,__ATOMIC_RELEASE); }

typedef struct {
    SHELL_COMPONENT base;
    DWORD index, count;
    FS_ITEM_ID *items[];
} PIN_ENUM;

static DWORD pin_enum_release(PIN_ENUM *self)
{
    DWORD n = __atomic_sub_fetch(&self->base.refs,1,__ATOMIC_ACQ_REL);
    if (!n) {
        for (DWORD i=0;i<self->count;++i) ILFree(self->items[i]);
        CoTaskMemFree(self);
    }
    return n;
}
static HRESULT pin_next(PIN_ENUM *self, DWORD requested, FS_ITEM_ID **items, DWORD *fetched)
{
    if (fetched) *fetched = 0;
    if (!items || (!fetched && requested != 1)) return SHELL_E_POINTER;
    DWORD n = 0;
    while (n < requested && self->index+n < self->count) {
        items[n] = ILClone(self->items[self->index+n]);
        if (!items[n]) {
            while (n) ILFree(items[--n]);
            return PIN_NOMEM;
        }
        ++n;
    }
    self->index += n;
    if (fetched) *fetched = n;
    return n == requested ? S_OK : 1;
}
static HRESULT pin_skip(PIN_ENUM *self,DWORD n)
{
    if (n > self->count-self->index) { self->index = self->count; return 1; }
    self->index += n;
    return S_OK;
}
static HRESULT pin_reset(PIN_ENUM *self)
{ self->index = 0; return S_OK; }
static HRESULT pin_snapshot(FS_ITEM_ID **items,DWORD count,DWORD index,PIN_ENUM **out);
static HRESULT pin_clone(PIN_ENUM *self,PIN_ENUM **out)
{
    HRESULT hr = pin_snapshot(self->items,self->count,self->index,out);
    if (hr >= 0) (*out)->base.iid = self->base.iid;
    return hr;
}
static HRESULT pin_snapshot(FS_ITEM_ID **items,DWORD count,DWORD index,PIN_ENUM **out)
{
    static const SHELL_GUID iid_enum = {0xd0191542,0x7954,0x4908,{0xbc,0x06,0xb2,0x36,0x0b,0xbe,0x45,0xba}};
    static const void *const methods[] = {component_query,component_add,pin_enum_release,
        pin_next,pin_skip,pin_reset,pin_clone};
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    PIN_ENUM *e = CoTaskMemAlloc(sizeof(*e)+count*sizeof(*items));
    if (!e) return PIN_NOMEM;
    e->base = (SHELL_COMPONENT){methods,1,&iid_enum,0};
    e->index = index;
    e->count = 0;
    for (;e->count<count;++e->count) {
        e->items[e->count] = ILClone(items[e->count]);
        if (!e->items[e->count]) { pin_enum_release(e); return PIN_NOMEM; }
    }
    *out = e;
    return S_OK;
}
static HRESULT pin_enum(SHELL_COMPONENT *self,PIN_ENUM **out)
{
    PIN_SET *set = &pin_sets[self->kind];
    pin_enter(set);
    HRESULT hr = pin_snapshot(set->items,set->count,0,out);
    pin_leave(set);
    return hr;
}
static DWORD pin_index(PIN_SET *set,const FS_ITEM_ID *id)
{
    for (DWORD i=0;i<set->count;++i) if (ILIsEqual(set->items[i],id)) return i;
    return set->count;
}
static HRESULT pin_modify(SHELL_COMPONENT *self,const FS_ITEM_ID *old,const FS_ITEM_ID *add)
{
    if (!old && !add) return PIN_INVALID;
    PIN_SET *set = &pin_sets[self->kind];
    FS_ITEM_ID *copy = add ? ILClone(add) : NULL;
    if (add && !copy) return PIN_NOMEM;
    pin_enter(set);
    DWORD i = old ? pin_index(set,old) : set->count;
    HRESULT hr = S_OK;
    if ((old && i == set->count) || (add && pin_index(set,add) < set->count)) hr = 1;
    else if (!old) {
        FS_ITEM_ID **items = CoTaskMemAlloc((set->count+1ull)*sizeof(*items));
        if (!items) hr = PIN_NOMEM;
        else {
            for (DWORD j=0;j<set->count;++j) items[j] = set->items[j];
            CoTaskMemFree(set->items);
            set->items = items;
            set->items[set->count++] = copy;
        }
    } else {
        ILFree(set->items[i]);
        if (copy) set->items[i] = copy;
        else {
            --set->count;
            for (;i<set->count;++i) set->items[i] = set->items[i+1];
        }
    }
    if (!hr) ++set->changes;
    pin_leave(set);
    if (hr) ILFree(copy);
    return hr;
}
static HRESULT pin_count(SHELL_COMPONENT *self,DWORD *out)
{
    if (!out) return SHELL_E_POINTER;
    PIN_SET *set = &pin_sets[self->kind];
    pin_enter(set);
    *out = set->changes;
    pin_leave(set);
    return S_OK;
}
static HRESULT pin_info(SHELL_COMPONENT *self,SHELL_DATA_OBJECT *data,DWORD flags,
                        SHELL_ITEM **source,SHELL_ITEM **target,WCHAR **app_id,int *index)
{
    (void)self;
    if (source) *source = NULL;
    if (target) *target = NULL;
    if (app_id) *app_id = NULL;
    if (index) *index = -1;
    if (flags) return SHELL_E_NOTIMPL;
    SHELL_ITEM *item;
    HRESULT hr = SHGetItemFromDataObject(data,8,&iid_shell_item,(void **)&item);
    if (hr < 0) return hr;
    if (!(item->Attributes & 0x40000000u)) hr = 1;
    else {
        if (source) { shell_item_add_ref(item); *source = item; }
        if (target) { shell_item_add_ref(item); *target = item; }
    }
    shell_item_release(item);
    return hr;
}
static HRESULT pin_pinnable(SHELL_COMPONENT *self,SHELL_DATA_OBJECT *data,DWORD flags)
{ return pin_info(self,data,flags,NULL,NULL,NULL,NULL); }
static HRESULT pin_resolve(SHELL_COMPONENT *self,HWND owner,DWORD flags,const FS_ITEM_ID *id,FS_ITEM_ID **out)
{
    (void)self; (void)owner; (void)flags;
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    WCHAR path[MAX_PATH], target[MAX_PATH];
    if (!SHGetPathFromIDListW(id,path)) return PIN_INVALID;
    if (desktop_link_target(path,target)) return SHParseDisplayName(target,NULL,(void **)out,0,NULL);
    *out = ILClone(id);
    return *out ? S_OK : PIN_NOMEM;
}
static HRESULT pin_get(SHELL_COMPONENT *self,const FS_ITEM_ID *id,FS_ITEM_ID **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!id) return PIN_INVALID;
    PIN_SET *set = &pin_sets[self->kind];
    pin_enter(set);
    DWORD i = pin_index(set,id);
    HRESULT hr = i == set->count ? 1 : S_OK;
    if (!hr && !(*out = ILClone(set->items[i]))) hr = PIN_NOMEM;
    pin_leave(set);
    return hr;
}
static HRESULT pin_contains(SHELL_COMPONENT *self,const FS_ITEM_ID *id)
{
    FS_ITEM_ID *copy = NULL;
    HRESULT hr = pin_get(self,id,&copy);
    ILFree(copy);
    return hr;
}
static HRESULT pin_app_id(SHELL_COMPONENT *self,const FS_ITEM_ID *id,WCHAR **name)
{
    if (!name) return SHELL_E_POINTER;
    *name = NULL;
    HRESULT hr = pin_contains(self,id);
    if (hr) return hr;
    return SHELL_E_NOTIMPL;
}
static HRESULT pin_update(SHELL_COMPONENT *self)
{
    PIN_ENUM *e;
    HRESULT hr = pin_enum(self,&e);
    if (hr < 0) return hr;
    WCHAR path[MAX_PATH];
    for (DWORD i=0;i<e->count;++i) {
        if (SHGetPathFromIDListW(e->items[i],path) && GetFileAttributesW(path) == (DWORD)-1 &&
            (GetLastError()==2 || GetLastError()==3)) pin_modify(self,e->items[i],NULL);
    }
    pin_enum_release(e);
    return S_OK;
}
static HRESULT pin_changed(SHELL_COMPONENT *self,const FS_ITEM_ID *before,const FS_ITEM_ID *after)
{ return before ? pin_modify(self,before,after) : pin_update(self); }
static const void *const pin_methods[] = {component_query,component_add,component_release,
    pin_enum,pin_modify,pin_count,pin_info,pin_pinnable,pin_resolve,pin_contains,pin_get,
    pin_app_id,pin_changed,pin_update};

/* Each cache subscriber is an independent COM reference. A null callback
 * unregisters it. Release outside the swap to permit reentrant callbacks. */
typedef struct {
    SHELL_COMPONENT base;
    SHELL_PROCESS_REFERENCE *listeners[2];
    DWORD generation, paused;
    BOOL watching;
} MENU_CACHE;
static HRESULT cache_listener(MENU_CACHE *cache,UINT index,SHELL_PROCESS_REFERENCE *listener)
{
    if (listener) listener->Methods->AddRef(listener);
    SHELL_PROCESS_REFERENCE *old = __atomic_exchange_n(&cache->listeners[index],listener,__ATOMIC_ACQ_REL);
    if (old) old->Methods->Release(old);
    return S_OK;
}
static HRESULT cache_menu_listener(MENU_CACHE *cache,SHELL_PROCESS_REFERENCE *listener)
{ return cache_listener(cache,0,listener); }
static HRESULT cache_app_listener(MENU_CACHE *cache,SHELL_PROCESS_REFERENCE *listener)
{ return cache_listener(cache,1,listener); }
static DWORD cache_release(MENU_CACHE *cache)
{
    DWORD n = __atomic_sub_fetch(&cache->base.refs,1,__ATOMIC_ACQ_REL);
    if (!n) {
        cache_menu_listener(cache,NULL);
        cache_app_listener(cache,NULL);
        CoTaskMemFree(cache);
    }
    return n;
}
static HRESULT cache_change(MENU_CACHE *cache,DWORD source,LONG event,
                            const FS_ITEM_ID *first,const FS_ITEM_ID *second)
{
    (void)source;
    if (cache->paused) return 1;
    ++cache->generation;
    if (event & (1 | 4 | 16 | 0x20000)) {
        for (UINT i=0;i<2;++i) {
            SHELL_COMPONENT list = {pin_methods,1,&pin_iid,i};
            if (first && pin_contains(&list,first)==S_OK)
                pin_modify(&list,first,(event & (1|0x20000)) ? second : NULL);
        }
    }
    return S_OK;
}
static HRESULT cache_watch(MENU_CACHE *c) { c->watching = TRUE; return S_OK; }
static HRESULT cache_pinned_count(MENU_CACHE *c,DWORD *count)
{
    (void)c;
    if (!count) return SHELL_E_POINTER;
    pin_enter(&pin_sets[0]);
    *count=pin_sets[0].count;
    pin_leave(&pin_sets[0]);
    return S_OK;
}

#include "ShellResolver.inc"

/* The Win7 menu enumerates records, not bare PIDLs. The enumerator owns
 * the two PIDLs and the application ID until its snapshot is released. */
typedef struct {
    FS_ITEM_ID *parent, *child;
    WCHAR *app_id;
    BYTE usage[36];
    int pin;
    DWORD flags;
} MENU_PROGRAM;
_Static_assert(__builtin_offsetof(MENU_PROGRAM,pin)==60, "menu position");
typedef struct {
    SHELL_COMPONENT base;
    DWORD index, count;
    MENU_PROGRAM *items;
} PROGRAM_ENUM;

static DWORD programs_release(PROGRAM_ENUM *e)
{
    DWORD refs = __atomic_sub_fetch(&e->base.refs,1,__ATOMIC_ACQ_REL);
    if (!refs) {
        for (DWORD i=0;i<e->count;++i) {
            ILFree(e->items[i].parent);
            ILFree(e->items[i].child);
            CoTaskMemFree(e->items[i].app_id);
        }
        CoTaskMemFree(e->items);
        CoTaskMemFree(e);
    }
    return refs;
}

static HRESULT programs_next(PROGRAM_ENUM *e,DWORD n,MENU_PROGRAM *items,DWORD *fetched)
{
    if (!items || (!fetched && n!=1)) return SHELL_E_POINTER;
    DWORD i=0;
    while (i<n && e->index<e->count) items[i++]=e->items[e->index++];
    if (fetched) *fetched=i;
    return i==n ? S_OK : 1;
}

static HRESULT programs_add(PROGRAM_ENUM *e,const FS_ITEM_ID *id,const WCHAR *app,int pin)
{
    for (DWORD i=0;i<e->count;i++)
        if (CompareStringOrdinal(e->items[i].app_id,-1,app,-1,TRUE)==2) return 1;
    MENU_PROGRAM *items=CoTaskMemRealloc(e->items,((UINT_PTR)e->count+1)*sizeof(*items));
    if (!items) return PIN_NOMEM;
    e->items=items;
    MENU_PROGRAM *p=&items[e->count++];
    *p=(MENU_PROGRAM){0};
    p->pin=pin;
    p->parent=ILClone(id);
    p->child=ILCloneFirst(ILFindLastID(id));
    if (!p->parent || !p->child) return PIN_NOMEM;
    ILRemoveLastID(p->parent);
    return resolver_copy(app,&p->app_id);
}

static HRESULT programs_skip(PROGRAM_ENUM *e,DWORD n)
{
    if (n>e->count-e->index) { e->index=e->count; return 1; }
    e->index+=n;
    return S_OK;
}
static HRESULT programs_reset(PROGRAM_ENUM *e) { e->index=0; return S_OK; }
static HRESULT programs_clone(PROGRAM_ENUM *e,PROGRAM_ENUM **out)
{
    if (!out) return SHELL_E_POINTER;
    *out=NULL;
    PROGRAM_ENUM *copy=CoTaskMemAlloc(sizeof(*copy));
    if (!copy) return PIN_NOMEM;
    *copy=(PROGRAM_ENUM){.base={e->base.methods,1,&iid_unknown,0}};
    for (DWORD i=0;i<e->count;++i) {
        MENU_PROGRAM *p=&e->items[i];
        FS_ITEM_ID *id=ILCombine(p->parent,p->child);
        HRESULT hr=id ? programs_add(copy,id,p->app_id,p->pin) : PIN_NOMEM;
        ILFree(id);
        if (hr<0) { programs_release(copy); return hr; }
    }
    copy->index=e->index;
    *out=copy;
    return S_OK;
}

/* Populate an unused profile from installed shortcuts, with per-user
 * entries taking precedence over common ones for the same application. */
static HRESULT programs_directory(PROGRAM_ENUM *e,const WCHAR *dir,DWORD limit)
{
    WCHAR path[MAX_PATH],target[MAX_PATH];
    unsigned n=0;
    while (dir[n]) ++n;
    if (n+3>MAX_PATH) return PIN_INVALID;
    copy_path(path,dir);
    path[n++]='\\'; path[n]='*'; path[n+1]=0;
    SHELL_FIND_DATA data;
    HANDLE search=FindFirstFileW(path,&data);
    if (!search || search==(HANDLE)-1) return S_OK;
    HRESULT hr=S_OK;
    do {
        if (e->count>=limit) break;
        if (data.attributes & (16|2|4)) continue;
        unsigned len=0;
        while (data.name[len]) ++len;
        if (len<=4 || n+len>=MAX_PATH ||
            CompareStringOrdinal(data.name+len-4,-1,L".lnk",-1,TRUE)!=2) continue;
        for (unsigned i=0;i<=len;++i) path[n+i]=data.name[i];
        if (!desktop_link_target(path,target)) continue;
        FS_ITEM_ID *id=ILCreateFromPathW(path);
        if (!id) continue;
        hr=programs_add(e,id,target,-1);
        ILFree(id);
        if (hr<0) break;
    } while (FindNextFileW(search,&data));
    FindClose(search);
    return hr;
}

static HRESULT cache_programs(MENU_CACHE *c,DWORD limit,PROGRAM_ENUM **programs,
                              PIN_ENUM **ids,unsigned long long *stamp)
{
    static const void *const methods[]={component_query,component_add,programs_release,
        programs_next,programs_skip,programs_reset,programs_clone};
    if (!programs || !ids || !stamp) return SHELL_E_POINTER;
    *programs=NULL;
    *ids=NULL;
    *stamp=c->generation;
    PROGRAM_ENUM *e=CoTaskMemAlloc(sizeof(*e));
    if (!e) return PIN_NOMEM;
    *e=(PROGRAM_ENUM){.base={methods,1,&iid_unknown,0}};
    PIN_ENUM *pins=NULL;
    SHELL_COMPONENT list={pin_methods,1,&pin_iid,0};
    HRESULT hr=pin_enum(&list,&pins);
    if (hr>=0) {
        for (DWORD i=0;i<pins->count && e->count<limit;++i) {
            WCHAR path[MAX_PATH],target[MAX_PATH];
            if (!SHGetPathFromIDListW(pins->items[i],path)) continue;
            hr=programs_add(e,pins->items[i],desktop_link_target(path,target)?target:path,(int)i);
            if (hr<0) break;
        }
        pin_enum_release(pins);
    }
    if (hr>=0) hr=programs_directory(e,folder_path(2),limit);
    if (hr>=0) hr=programs_directory(e,folder_path(0x17),limit);
    if (hr>=0) hr=pin_snapshot(NULL,0,0,ids);
    if (hr<0) programs_release(e);
    else *programs=e;
    return hr;
}
static HRESULT cache_resume(MENU_CACHE *c)
{ if (!c->paused) return 1; --c->paused; return S_OK; }
static HRESULT cache_refresh(MENU_CACHE *c,DWORD flags)
{
    (void)flags;
    ++c->generation;
    for (UINT i=0;i<2;++i) {
        SHELL_COMPONENT list = {pin_methods,1,&pin_iid,i};
        HRESULT hr = pin_update(&list);
        if (hr<0) return hr;
    }
    return S_OK;
}
static const void *const cache_methods[] = {component_query,component_add,cache_release,
    cache_change,cache_watch,cache_pinned_count,cache_programs,cache_menu_listener,cache_app_listener,
    cache_resume,cache_refresh};

#include "ShellScheduler.inc"
#include "ShellProgress.inc"
#include "ShellViewFrame.inc"

static HRESULT shell_component_create(SHELL_COMPONENT *factory,void *outer,
                                      const SHELL_GUID *iid,void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (outer) return (HRESULT)0x80040110u;
    if (factory->kind == 3) return scheduler_create(iid,out);
    if (factory->kind == 4) return progress_create(iid,out);
    if (factory->kind == 5) return view_frame_create(iid,out);
    if (factory->kind == 6) return layout_create(iid,out);
    BOOL cache = factory->kind == 2;
    if (cache && iid && equal_guid(iid,&resolver_iid)) {
        SHELL_COMPONENT *object=CoTaskMemAlloc(sizeof(*object));
        if (!object) return PIN_NOMEM;
        *object=(SHELL_COMPONENT){resolver_methods,1,&resolver_iid,factory->kind};
        *out=object;
        return S_OK;
    }
    const SHELL_GUID *type = cache ? &menu_cache_iid : &pin_iid;
    if (!iid || (!equal_guid(iid,type) && !equal_guid(iid,&iid_unknown)))
        return SHELL_E_NOINTERFACE;
    MENU_CACHE *object = CoTaskMemAlloc(cache ? sizeof(*object) : sizeof(object->base));
    if (!object) return PIN_NOMEM;
    if (cache) *object = (MENU_CACHE){0};
    object->base = (SHELL_COMPONENT){cache ? cache_methods : pin_methods,1,type,factory->kind};
    *out = object;
    return S_OK;
}
static DWORD shell_server_locks;
static HRESULT shell_server_lock(SHELL_COMPONENT *factory,BOOL lock)
{
    (void)factory;
    if (lock) __atomic_add_fetch(&shell_server_locks,1,__ATOMIC_RELAXED);
    else {
        DWORD n = __atomic_load_n(&shell_server_locks,__ATOMIC_RELAXED);
        do { if (!n) return E_FAIL; }
        while (!__atomic_compare_exchange_n(&shell_server_locks,&n,n-1,FALSE,__ATOMIC_RELAXED,__ATOMIC_RELAXED));
    }
    return S_OK;
}
__declspec(dllexport) HRESULT DllGetClassObject(const SHELL_GUID *clsid,
                                               const SHELL_GUID *iid,void **out)
{
    static const SHELL_GUID factory_iid = {1,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    static const void *const methods[] = {component_query,component_add,component_release,
        shell_component_create,shell_server_lock};
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!clsid || !iid) return PIN_INVALID;
    for (UINT i=0;i<sizeof(shell_class_ids)/sizeof(shell_class_ids[0]);++i) {
        if (!equal_guid(clsid,&shell_class_ids[i])) continue;
        if (!equal_guid(iid,&factory_iid) && !equal_guid(iid,&iid_unknown))
            return SHELL_E_NOINTERFACE;
        SHELL_COMPONENT *factory = CoTaskMemAlloc(sizeof(*factory));
        if (!factory) return PIN_NOMEM;
        *factory = (SHELL_COMPONENT){methods,1,&factory_iid,i};
        *out = factory;
        return S_OK;
    }
    return (HRESULT)0x80040111u;
}
