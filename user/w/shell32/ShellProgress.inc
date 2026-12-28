/* ExplorerFrame binds one browser progress sink per ShellTabWindowClass.
 * The window owns the aggregator and disconnects the site before teardown. */
static const SHELL_GUID browser_progress_iid = {
    0x5ea8eec4,0xc34b,0x4de0,{0x9b,0x56,0x0e,0x15,0xfd,0x8c,0x8f,0x80}
};
typedef struct {
    SHELL_COMPONENT base;
    HWND window;
    UINT message;
    void *site;
} BROWSER_PROGRESS;

static HRESULT progress_connect(BROWSER_PROGRESS *progress, HWND window, UINT message, void *site)
{
    if (!window || !IsWindow(window) || !message || !site) return PIN_INVALID;
    if (progress->site) return (HRESULT)0x800704dfu; /* ERROR_ALREADY_INITIALIZED */
    void **vt = *(void ***)site;
    ((DWORD (*)(void *))vt[1])(site);
    progress->window = window;
    progress->message = message;
    progress->site = site;
    return S_OK;
}

static HRESULT progress_disconnect(BROWSER_PROGRESS *progress)
{
    void *site = progress->site;
    if (!site) return 1; /* S_FALSE */
    progress->site = NULL;
    progress->window = NULL;
    progress->message = 0;
    void **vt = *(void ***)site;
    ((DWORD (*)(void *))vt[2])(site);
    return S_OK;
}

static DWORD progress_release(BROWSER_PROGRESS *progress)
{
    DWORD refs = __atomic_sub_fetch(&progress->base.refs,1,__ATOMIC_ACQ_REL);
    if (!refs) {
        progress_disconnect(progress);
        CoTaskMemFree(progress);
    }
    return refs;
}

static HRESULT progress_create(const SHELL_GUID *iid, void **out)
{
    static const void *const methods[] = {
        component_query, component_add, progress_release, progress_connect, progress_disconnect
    };
    if (!iid || (!equal_guid(iid,&iid_unknown) && !equal_guid(iid,&browser_progress_iid)))
        return SHELL_E_NOINTERFACE;
    BROWSER_PROGRESS *progress = CoTaskMemAlloc(sizeof(*progress));
    if (!progress) return PIN_NOMEM;
    *progress = (BROWSER_PROGRESS){{methods,1,&browser_progress_iid,4},NULL,0,NULL};
    *out = progress;
    return S_OK;
}
