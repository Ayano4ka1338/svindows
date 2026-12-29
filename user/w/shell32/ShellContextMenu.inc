/* Default verb for a single filesystem child. The menu keeps a resolved
 * path since the caller may release both folder and PIDL before invoking. */
static const SHELL_GUID iid_context_menu={0x214e4,0,0,{0xc0,0,0,0,0,0,0,0x46}};
typedef struct {
    const void *methods;
    DWORD refs;
    WCHAR path[MAX_PATH];
} FS_MENU;

typedef struct {
    DWORD size,mask;
    HWND owner;
    const char *verb,*parameters,*directory;
    int show;
    DWORD hotkey;
    HANDLE icon;
} FS_INVOKE;

__declspec(dllimport) BOOL InsertMenuW(HMENU,UINT,UINT,UINT_PTR,const WCHAR *);
__declspec(dllimport) BOOL SetMenuDefaultItem(HMENU,UINT,UINT);

static DWORD fs_menu_add(FS_MENU *menu)
{ return __atomic_add_fetch(&menu->refs,1,__ATOMIC_RELAXED); }

static DWORD fs_menu_release(FS_MENU *menu)
{
    DWORD refs=__atomic_sub_fetch(&menu->refs,1,__ATOMIC_ACQ_REL);
    if (!refs) CoTaskMemFree(menu);
    return refs;
}

static HRESULT fs_menu_query(FS_MENU *menu,const SHELL_GUID *iid,void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out=NULL;
    if (!iid || (!equal_guid(iid,&iid_unknown) && !equal_guid(iid,&iid_context_menu)))
        return SHELL_E_NOINTERFACE;
    fs_menu_add(menu);
    *out=menu;
    return S_OK;
}

static HRESULT fs_menu_populate(FS_MENU *menu,HMENU popup,UINT at,UINT first,UINT last,UINT flags)
{
    (void)menu;
    if (first>last || !InsertMenuW(popup,at,0x400,first,L"&Open")) return E_FAIL;
    if (!(flags&0x20)) SetMenuDefaultItem(popup,first,FALSE);
    return 1; /* one command ID consumed */
}

static HRESULT fs_menu_invoke(FS_MENU *menu,const FS_INVOKE *info)
{
    if (!info || info->size<sizeof(*info)) return (HRESULT)0x80070057u;
    if (info->verb) {
        if ((UINT_PTR)info->verb<=0xffff) return (HRESULT)0x80070057u;
        const char *open="open";
        unsigned i=0;
        while (open[i] && info->verb[i]==open[i]) ++i;
        if (open[i] || info->verb[i]) return SHELL_E_NOTIMPL;
    }
    if (info->parameters || info->directory) return SHELL_E_NOTIMPL;
    HINSTANCE instance=ShellExecuteW(info->owner,L"open",menu->path,NULL,NULL,info->show);
    return (UINT_PTR)instance>32 ? S_OK : (HRESULT)(0x80070000u | (GetLastError()&0xffff));
}

static HRESULT fs_menu_string(FS_MENU *menu,UINT_PTR id,UINT type,UINT *reserved,
                              void *text,UINT capacity)
{
    (void)menu; (void)reserved;
    if (id) return (HRESULT)0x80070057u;
    if (type==2 || type==6) return S_OK;
    if (type!=0 && type!=4) return SHELL_E_NOTIMPL;
    if (!text || capacity<5) return (HRESULT)0x8007007au;
    for (int i=0;i<5;++i) {
        if (type==4) ((WCHAR *)text)[i]=L"open"[i];
        else ((char *)text)[i]="open"[i];
    }
    return S_OK;
}

static HRESULT fs_folder_ui(FS_FOLDER *folder,HWND owner,UINT count,
    const FS_ITEM_ID *const *items,const SHELL_GUID *iid,UINT *reserved,void **out)
{
    static const void *const methods[]={fs_menu_query,fs_menu_add,fs_menu_release,
        fs_menu_populate,fs_menu_invoke,fs_menu_string};
    (void)owner; (void)reserved;
    if (!out) return SHELL_E_POINTER;
    *out=NULL;
    if (!iid || !equal_guid(iid,&iid_context_menu)) return SHELL_E_NOINTERFACE;
    if (!items || count!=1 || !items[0]) return (HRESULT)0x80070057u;
    FS_MENU *menu=CoTaskMemAlloc(sizeof(*menu));
    if (!menu) return (HRESULT)0x8007000eu;
    menu->methods=methods;
    menu->refs=1;
    copy_path(menu->path,folder->Path);
    if (!fs_append_path(menu->path,items[0],FALSE) ||
        GetFileAttributesW(menu->path)==(DWORD)-1) {
        fs_menu_release(menu);
        return (HRESULT)0x80070002u;
    }
    *out=menu;
    return S_OK;
}
