/* IShellView for filesystem folders. The browser supplies the parent HWND
 * and layout. The desktop and folder windows share SHELLDLL_DefView. */
typedef struct {
    const void *methods;
    DWORD refs;
    FS_FOLDER *folder;
    HWND window;
    void *browser;
    UINT flags, activation;
} FS_VIEW;

static const SHELL_GUID iid_shell_view = {0x214e3,0,0,{0xc0,0,0,0,0,0,0,0x46}};
static DWORD fs_view_add(FS_VIEW *view)
{ return __atomic_add_fetch(&view->refs,1,__ATOMIC_RELAXED); }

static HRESULT fs_view_query(FS_VIEW *view, const SHELL_GUID *iid, void **out)
{
    static const SHELL_GUID ole_window = {0x114,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!iid || (!equal_guid(iid,&iid_unknown) && !equal_guid(iid,&iid_shell_view) &&
                 !equal_guid(iid,&ole_window))) return SHELL_E_NOINTERFACE;
    fs_view_add(view);
    *out = view;
    return S_OK;
}

static HRESULT fs_view_destroy(FS_VIEW *view)
{
    HWND window = view->window;
    void *browser = view->browser;
    view->window = NULL;
    view->browser = NULL;
    view->activation = 0;
    if (window && IsWindow(window)) DestroyWindow(window);
    if (browser) {
        void **vt = *(void ***)browser;
        ((DWORD (*)(void *))vt[2])(browser);
    }
    return S_OK;
}

static DWORD fs_view_release(FS_VIEW *view)
{
    DWORD refs = __atomic_sub_fetch(&view->refs,1,__ATOMIC_ACQ_REL);
    if (!refs) {
        fs_view_destroy(view);
        fs_folder_release(view->folder);
        CoTaskMemFree(view);
    }
    return refs;
}

static HRESULT fs_view_window(FS_VIEW *view, HWND *out)
{
    if (!out) return SHELL_E_POINTER;
    *out = IsWindow(view->window) ? view->window : NULL;
    return *out ? S_OK : E_FAIL;
}

static HRESULT fs_view_create_window(FS_VIEW *view, void *previous, const UINT *settings,
                                      void *browser, const RECT *rect, HWND *out)
{
    (void)previous;
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!browser || !rect || view->window) return (HRESULT)0x80070057u;
    void **vt = *(void ***)browser;
    HWND parent = NULL;
    HRESULT hr = ((HRESULT (*)(void *,HWND *))vt[3])(browser,&parent);
    if (hr < 0 || !parent) return hr < 0 ? hr : E_FAIL;
    HWND window = folder_create_window(parent,rect,view->folder->Path);
    if (!window) return E_FAIL;
    ((DWORD (*)(void *))vt[1])(browser);
    view->browser = browser;
    view->flags = settings ? settings[1] : 0;
    view->window = *out = window;
    return S_OK;
}

static HRESULT fs_view_info(FS_VIEW *view, UINT *settings)
{
    if (!settings) return SHELL_E_POINTER;
    settings[0] = 1; /* FVM_ICON */
    settings[1] = view->flags;
    return S_OK;
}

static HRESULT fs_view_activate(FS_VIEW *view, UINT state)
{
    if (state > 3) return (HRESULT)0x80070057u;
    if (state == 2 && view->window) SetFocus((HWND)GetWindowLongPtrW(view->window,0));
    view->activation = state;
    return S_OK;
}

static HRESULT fs_view_refresh(FS_VIEW *view)
{
    if (!view->window) return E_FAIL;
    HWND list = (HWND)GetWindowLongPtrW(view->window,0);
    if (!list) return E_FAIL;
    HANDLE images = (HANDLE)SendMessageW(list,LVM_FIRST+2,0,0);
    folder_clear_list(list);
    if (images) ImageList_Remove(images,-1);
    desktop_add_folder(list,images,view->folder->Path);
    return S_OK;
}

static HRESULT fs_view_translate(FS_VIEW *view, MSG *msg)
{
    if (msg && msg->message == WM_KEYDOWN && msg->wParam == 0x74) return fs_view_refresh(view);
    return 1;
}

static HRESULT fs_view_unavailable(FS_VIEW *view, ...)
{ (void)view; return SHELL_E_NOTIMPL; }
static HRESULT fs_view_object(FS_VIEW *view, UINT which, const SHELL_GUID *iid, void **out)
{
    (void)which; (void)iid; (void)view;
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    return SHELL_E_NOINTERFACE;
}

static HRESULT fs_create_view(FS_FOLDER *folder, HWND owner, const SHELL_GUID *iid, void **out)
{
    static const void *const methods[] = {
        fs_view_query, fs_view_add, fs_view_release, fs_view_window,
        fs_view_unavailable, fs_view_translate, fs_view_unavailable, fs_view_activate,
        fs_view_refresh, fs_view_create_window, fs_view_destroy, fs_view_info,
        fs_view_unavailable, fs_view_unavailable, fs_view_unavailable, fs_view_object
    };
    (void)owner;
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    FS_VIEW *view = CoTaskMemAlloc(sizeof(*view));
    if (!view) return (HRESULT)0x8007000eu;
    *view = (FS_VIEW){methods,1,folder,NULL,NULL,0,0};
    fs_folder_retain(folder);
    HRESULT hr = fs_view_query(view,iid,out);
    fs_view_release(view);
    return hr;
}
