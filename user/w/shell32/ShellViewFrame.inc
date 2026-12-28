/* Windows 7 ExplorerFrame creates this container after IShellView has
 * produced its child window. Keep ownership of the view with the browser. */
static const SHELL_GUID view_frame_iid = {
    0x12e418eb,0x5c72,0x4b3e,{0xbf,0x6b,0x7c,0xf6,0xae,0xe4,0xa1,0xe5}
};
typedef struct {
    SHELL_COMPONENT base;
    HWND window, child;
    void *model;
} VIEW_FRAME;
__declspec(dllimport) HWND SetParent(HWND, HWND);

static LRESULT view_frame_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    HWND child = GetWindow(window,5);
    if (msg == WM_SIZE && child)
        SetWindowPos(child,NULL,0,0,(WORD)lp,(WORD)(lp>>16),SWP_NOZORDER|SWP_NOACTIVATE);
    if (msg == WM_SETFOCUS && child) SetFocus(child);
    return DefWindowProcW(window,msg,wp,lp);
}

static HRESULT view_frame_model(VIEW_FRAME *frame, void *model)
{
    void *old = frame->model;
    if (model) ((DWORD (*)(void *))(*(void ***)model)[1])(model);
    frame->model = model;
    if (old) ((DWORD (*)(void *))(*(void ***)old)[2])(old);
    return S_OK;
}

static HRESULT view_frame_close(VIEW_FRAME *frame)
{
    HWND window = frame->window;
    frame->window = frame->child = NULL;
    if (window && IsWindow(window)) DestroyWindow(window);
    return view_frame_model(frame,NULL);
}

static DWORD view_frame_release(VIEW_FRAME *frame)
{
    DWORD refs = __atomic_sub_fetch(&frame->base.refs,1,__ATOMIC_ACQ_REL);
    if (!refs) {
        view_frame_close(frame);
        CoTaskMemFree(frame);
    }
    return refs;
}

static HRESULT view_frame_init(VIEW_FRAME *frame, void *site, const RECT *rect, HWND *out)
{
    static const SHELL_GUID ole_window = {0x114,0,0,{0xc0,0,0,0,0,0,0,0x46}};
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!site || !rect || frame->window) return PIN_INVALID;
    void *owner = NULL;
    void **vt = *(void ***)site;
    HRESULT hr = ((HRESULT (*)(void *,const SHELL_GUID *,void **))vt[0])(site,&ole_window,&owner);
    if (hr < 0) return hr;
    vt = *(void ***)owner;
    HWND parent = NULL;
    hr = ((HRESULT (*)(void *,HWND *))vt[3])(owner,&parent);
    ((DWORD (*)(void *))vt[2])(owner);
    if (hr < 0 || !parent) return hr < 0 ? hr : E_FAIL;
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.hInstance = GetModuleHandleW(L"shell32.dll");
    wc.lpszClassName = L"ShellViewFrame";
    wc.lpfnWndProc = view_frame_proc;
    WNDCLASSEXW existing;
    existing.cbSize = sizeof(existing);
    if (!GetClassInfoExW(wc.hInstance,wc.lpszClassName,&existing) &&
        !RegisterClassExW(&wc) && GetLastError()!=1410) return E_FAIL;
    frame->window = CreateWindowExW(0,wc.lpszClassName,NULL,
        WS_CHILD|WS_CLIPCHILDREN|WS_CLIPSIBLINGS,rect->left,rect->top,
        rect->right-rect->left,rect->bottom-rect->top,parent,NULL,wc.hInstance,NULL);
    *out = frame->window;
    return *out ? S_OK : E_FAIL;
}

static HRESULT view_frame_set_view(VIEW_FRAME *frame, void *view, HWND child,
                                   void *context, BOOL initial)
{
    (void)context; (void)initial;
    if (!view || !frame->window) return PIN_INVALID;
    void **vt = *(void ***)view;
    HWND window = NULL;
    HRESULT hr = ((HRESULT (*)(void *,HWND *))vt[3])(view,&window);
    if (hr < 0 || !window) return hr < 0 ? hr : E_FAIL;
    if (child && child != window) return PIN_INVALID;
    RECT rect;
    if (!GetClientRect(frame->window,&rect)) return E_FAIL;
    if (GetParent(window)!=frame->window && !SetParent(window,frame->window)) return E_FAIL;
    if (frame->child && frame->child!=window) ShowWindow(frame->child,0);
    frame->child = window;
    return SetWindowPos(window,NULL,0,0,rect.right,rect.bottom,SWP_NOACTIVATE|SWP_SHOWWINDOW)
           ? S_OK : E_FAIL;
}

static HRESULT view_frame_activate(VIEW_FRAME *frame, UINT state, BOOL focus)
{
    if (!frame->window) return E_FAIL;
    if (state && frame->child) {
        ShowWindow(frame->window,SW_SHOWNOACTIVATE);
        if (focus) SetFocus(frame->child);
    }
    return S_OK;
}

static HRESULT view_frame_unsupported(VIEW_FRAME *frame, ...)
{ (void)frame; return SHELL_E_NOTIMPL; }

static HRESULT view_frame_create(const SHELL_GUID *iid, void **out)
{
    static const void *const methods[] = {
        component_query, component_add, view_frame_release, view_frame_unsupported,
        view_frame_model, view_frame_init, view_frame_close, view_frame_set_view,
        view_frame_activate, view_frame_unsupported, view_frame_unsupported, view_frame_unsupported
    };
    if (!iid || (!equal_guid(iid,&iid_unknown) && !equal_guid(iid,&view_frame_iid)))
        return SHELL_E_NOINTERFACE;
    VIEW_FRAME *frame = CoTaskMemAlloc(sizeof(*frame));
    if (!frame) return PIN_NOMEM;
    *frame = (VIEW_FRAME){{methods,1,&view_frame_iid,5},NULL,NULL,NULL};
    *out = frame;
    return S_OK;
}

/* The common layout object exposes ICommonLayoutDefinition for choosing
 * a layout and IFrameLayoutDefinition for passing it to a view frame. */
static const SHELL_GUID common_layout_iid = {
    0xd72ff553,0xae8f,0x4dae,{0x9e,0xe8,0x83,0x3a,0x9e,0x02,0x5c,0xb0}
};
static const SHELL_GUID frame_layout_iid = {
    0x176c11b1,0x4302,0x4164,{0x84,0x30,0xd5,0xa9,0xf0,0xee,0xac,0xdb}
};
typedef struct {
    SHELL_COMPONENT base;
    const void *definition;
    int type;
} COMMON_LAYOUT;

static COMMON_LAYOUT *layout_parent(void *definition)
{ return (COMMON_LAYOUT *)((BYTE *)definition - __builtin_offsetof(COMMON_LAYOUT,definition)); }

static HRESULT layout_query(COMMON_LAYOUT *layout, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    if (iid && equal_guid(iid,&frame_layout_iid)) {
        component_add(&layout->base);
        *out = &layout->definition;
        return S_OK;
    }
    return component_query(&layout->base,iid,out);
}
static HRESULT layout_choose(COMMON_LAYOUT *layout, int type)
{
    if (type < 0) return PIN_INVALID;
    layout->type = type;
    return S_OK;
}
static HRESULT definition_query(void *self, const SHELL_GUID *iid, void **out)
{ return layout_query(layout_parent(self),iid,out); }
static DWORD definition_add(void *self)
{ return component_add(&layout_parent(self)->base); }
static DWORD definition_release(void *self)
{ return component_release(&layout_parent(self)->base); }
static HRESULT definition_get(void *self, void **out)
{
    COMMON_LAYOUT *layout = layout_parent(self);
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (layout->type < 0) return E_FAIL;
    return layout_query(layout,&iid_unknown,out);
}
static HRESULT definition_redirect(void *self, const SHELL_GUID *clsid, int *redirect, void **pidl)
{
    (void)self; (void)clsid;
    if (!redirect || !pidl) return SHELL_E_POINTER;
    *redirect = 0;
    *pidl = NULL;
    return 1; /* No redirect for the standard filesystem layout. */
}
static HRESULT layout_create(const SHELL_GUID *iid, void **out)
{
    static const void *const common[] = {
        layout_query, component_add, component_release, layout_choose
    };
    static const void *const definition[] = {
        definition_query, definition_add, definition_release, definition_get, definition_redirect
    };
    COMMON_LAYOUT *layout = CoTaskMemAlloc(sizeof(*layout));
    if (!layout) return PIN_NOMEM;
    *layout = (COMMON_LAYOUT){{common,1,&common_layout_iid,6},definition,-1};
    HRESULT hr = layout_query(layout,iid,out);
    component_release(&layout->base);
    return hr;
}
