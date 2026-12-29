/* Windows 7 IApplicationResolver. For applications without an explicit
 * AppUserModelID, use the same canonical image path for windows and links. */
__declspec(dllimport) HANDLE OpenProcess(DWORD,BOOL,DWORD);
__declspec(dllimport) BOOL QueryFullProcessImageNameW(HANDLE,DWORD,WCHAR *,DWORD *);
static const SHELL_GUID resolver_iid={0x46a6eeff,0x908e,0x4dc6,{0x92,0xa6,0x64,0xbe,0x91,0x77,0xb4,0x1c}};

static HRESULT resolver_copy(const WCHAR *text,WCHAR **out)
{
    if (!out) return SHELL_E_POINTER;
    *out=NULL;
    if (!text || !*text) return PIN_INVALID;
    UINT n=0;
    while (text[n]) ++n;
    WCHAR *copy=CoTaskMemAlloc((n+1)*sizeof(*copy));
    if (!copy) return PIN_NOMEM;
    for (UINT i=0;i<=n;++i) copy[i]=text[i];
    *out=copy;
    return S_OK;
}

static HRESULT resolver_property(HWND hwnd,DWORD id,WCHAR **out)
{
    WINDOW_KEY key={{0x9f4c2855,0x9f79,0x4b39,{0xa8,0xd0,0xe1,0xd4,0x2d,0xe1,0xd5,0xf3}},id};
    WINDOW_STORE *store=NULL;
    WINDOW_VALUE value={0};
    *out=NULL;
    HRESULT hr=SHGetPropertyStoreForWindow(hwnd,&iid_property_store,(void **)&store);
    if (hr<0) return hr;
    hr=store->methods->Get(store,&key,&value);
    if (hr>=0) hr=value.type==31 && value.value.text && *value.value.text ?
        resolver_copy(value.value.text,out) : (HRESULT)0x80070490u;
    PropVariantClear(&value);
    store->methods->Release(store);
    return hr;
}

static HRESULT resolver_process(SHELL_COMPONENT *self,DWORD pid,WCHAR **id,
                                BOOL *prevented,BOOL *explicit_id,BOOL *embedded)
{
    (void)self;
    if (prevented) *prevented=FALSE;
    if (explicit_id) *explicit_id=FALSE;
    if (embedded) *embedded=FALSE;
    if (!id) return SHELL_E_POINTER;
    *id=NULL;
    WCHAR path[MAX_PATH];
    DWORD size=MAX_PATH;
    HANDLE process=OpenProcess(0x1000,FALSE,pid);
    if (!process) return (HRESULT)0x80070005u;
    BOOL ok=QueryFullProcessImageNameW(process,0,path,&size);
    CloseHandle(process);
    if (!ok) return (HRESULT)0x80070490u;
    return resolver_copy(path,id);
}

static HRESULT resolver_window(SHELL_COMPONENT *self,HWND hwnd,WCHAR **id,
                               BOOL *prevented,BOOL *explicit_id,BOOL *embedded)
{
    if (!id) return SHELL_E_POINTER;
    *id=NULL;
    DWORD pid=0;
    if (!GetWindowThreadProcessId(hwnd,&pid)) return (HRESULT)0x80070578u;
    if (resolver_property(hwnd,5,id)==S_OK) {
        if (prevented) *prevented=FALSE;
        if (explicit_id) *explicit_id=TRUE;
        if (embedded) *embedded=FALSE;
        return S_OK;
    }
    return resolver_process(self,pid,id,prevented,explicit_id,embedded);
}

static HRESULT resolver_link(SHELL_COMPONENT *self,SHELL_ITEM *item,WCHAR **id)
{
    (void)self;
    if (!id) return SHELL_E_POINTER;
    *id=NULL;
    if (!item) return PIN_INVALID;
    WCHAR *path=NULL,target[MAX_PATH];
    HRESULT hr=item->Vtable->GetDisplayName(item,0x80058000u,&path);
    if (hr<0) return hr;
    hr=desktop_link_target(path,target) ? resolver_copy(target,id) : (HRESULT)0x80070490u;
    CoTaskMemFree(path);
    return hr;
}

static HRESULT resolver_find(SHELL_COMPONENT *self,const WCHAR *id,SHELL_ITEM **out)
{
    (void)self;
    if (!out) return SHELL_E_POINTER;
    *out=NULL;
    if (!id) return PIN_INVALID;
    const int folders[]={2,0x17,0x10,0x19};
    for (UINT i=0;i<4;++i) {
        const WCHAR *dir=folder_path(folders[i]);
        if (!dir) continue;
        WCHAR path[MAX_PATH],target[MAX_PATH];
        UINT base=0;
        while (dir[base] && base<MAX_PATH-7) { path[base]=dir[base]; ++base; }
        if (dir[base]) continue;
        path[base++]=92;
        copy_path(path+base,L"*.lnk");
        SHELL_FIND_DATA data;
        HANDLE search=FindFirstFileW(path,&data);
        if (!search || search==(HANDLE)-1) continue;
        do {
            UINT n=0;
            while (data.name[n]) ++n;
            if (n+base>=MAX_PATH || (data.attributes&16)) continue;
            for (UINT j=0;j<=n;++j) path[base+j]=data.name[j];
            if (desktop_link_target(path,target) && CompareStringOrdinal(target,-1,id,-1,TRUE)==2) {
                FindClose(search);
                return make_shell_item(path,out);
            }
        } while (FindNextFileW(search,&data));
        FindClose(search);
    }
    return (HRESULT)0x80070490u;
}

static HRESULT resolver_shortcut(SHELL_COMPONENT *self,DWORD pid,SHELL_ITEM **out)
{
    if (!out) return SHELL_E_POINTER;
    *out=NULL;
    WCHAR *id=NULL;
    HRESULT hr=resolver_process(self,pid,&id,NULL,NULL,NULL);
    if (hr<0) return hr;
    hr=resolver_find(self,id,out);
    CoTaskMemFree(id);
    return hr;
}

static HRESULT resolver_best(SHELL_COMPONENT *self,const WCHAR *path,SHELL_ITEM **item,WCHAR **id)
{
    if (item) *item=NULL;
    if (id) *id=NULL;
    if (!path || (!id && !item)) return PIN_INVALID;
    HRESULT hr=item ? resolver_find(self,path,item) : S_OK;
    if (!id) return hr;
    hr=resolver_copy(path,id);
    if (hr<0 && item && *item) {
        (*item)->Vtable->Release(*item);
        *item=NULL;
    }
    return hr;
}

static HRESULT resolver_can_pin(SHELL_COMPONENT *self,SHELL_ITEM *item)
{
    WCHAR *target=NULL;
    HRESULT hr=resolver_link(self,item,&target);
    CoTaskMemFree(target);
    return hr<0 ? 1 : S_OK;
}

static HRESULT resolver_relaunch(SHELL_COMPONENT *self,HWND hwnd,WCHAR **id,WCHAR **cmd,
                                 WCHAR **icon,WCHAR **name,BOOL *pinnable)
{
    if (cmd) *cmd=NULL;
    if (icon) *icon=NULL;
    if (name) *name=NULL;
    if (pinnable) *pinnable=FALSE;
    if (id) {
        HRESULT hr=resolver_window(self,hwnd,id,NULL,NULL,NULL);
        if (hr<0) return hr;
    }
    if (!IsWindow(hwnd)) return (HRESULT)0x80070578u;
    if (cmd) resolver_property(hwnd,2,cmd);
    if (icon) resolver_property(hwnd,3,icon);
    if (name) resolver_property(hwnd,4,name);
    if (pinnable) *pinnable=cmd && *cmd;
    return S_OK;
}

/* Win7 passes the source HWND before the IShellItem output at slot 11. */
static HRESULT resolver_generate(SHELL_COMPONENT *self,HWND window,SHELL_ITEM **out)
{
    if (!out) return SHELL_E_POINTER;
    *out=NULL;
    WCHAR *id=NULL;
    HRESULT hr=resolver_window(self,window,&id,NULL,NULL,NULL);
    if (hr<0) return hr;
    hr=resolver_find(self,id,out);
    CoTaskMemFree(id);
    return hr;
}

static HRESULT resolver_generate_item(SHELL_COMPONENT *self,SHELL_ITEM *item,SHELL_ITEM **out)
{
    if (!out) return SHELL_E_POINTER;
    *out=NULL;
    WCHAR *id=NULL;
    HRESULT hr=resolver_link(self,item,&id);
    if (hr<0) return hr;
    hr=resolver_find(self,id,out);
    CoTaskMemFree(id);
    return hr;
}

static const void *const resolver_methods[]={component_query,component_add,component_release,
    resolver_link,resolver_window,resolver_process,resolver_shortcut,resolver_find,resolver_best,
    resolver_can_pin,resolver_relaunch,resolver_generate,resolver_generate_item};
