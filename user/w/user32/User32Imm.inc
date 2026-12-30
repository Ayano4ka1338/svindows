/* One implicit input context per GUI thread. A window can disassociate
 * explicitly, or use an application-owned ImmCreateContext handle. */
typedef struct {
    DWORD index, style;
    POINT point;
    RECT area;
} SV_CANDIDATE_FORM;

typedef struct {
    DWORD thread;
    BOOL implicit;
    HWND window;
    HANDLE handle;
    BYTE *composition, *reading, *result, *result_reading;
    DWORD bytes, reading_bytes, result_bytes, result_reading_bytes;
    SV_CANDIDATE_FORM forms[4];
    UINT candidates;
} SV_INPUT_CONTEXT;

static SV_INPUT_CONTEXT input_contexts[SV_USER_WINDOWS];
static UINT_PTR input_generation;

static SV_INPUT_CONTEXT *input_lookup(HANDLE handle)
{
    unsigned index = (UINT_PTR)handle & 255;
    if (!handle || index >= SV_USER_WINDOWS) return NULL;
    SV_INPUT_CONTEXT *ctx = &input_contexts[index];
    return ctx->handle == handle && ctx->thread == GetCurrentThreadId() ? ctx : NULL;
}

static SV_INPUT_CONTEXT *input_create(BOOL implicit)
{
    DWORD thread = GetCurrentThreadId();
    for (UINT i = 0; i < SV_USER_WINDOWS; ++i) {
        SV_INPUT_CONTEXT *ctx = &input_contexts[i];
        if (!__sync_bool_compare_and_swap(&ctx->thread, 0, thread)) continue;
        ctx->implicit = implicit;
        ctx->handle = (HANDLE)((__sync_add_and_fetch(&input_generation, 1) << 8) | i);
        return ctx;
    }
    SetLastError(8);
    return NULL;
}

USER32_API HANDLE ImmCreateContext(void)
{
    SV_INPUT_CONTEXT *ctx = input_create(FALSE);
    return ctx ? ctx->handle : NULL;
}

static void input_free(void *data)
{
    if (data) HeapFree(GetProcessHeap(), 0, data);
}

USER32_API BOOL ImmDestroyContext(HANDLE handle)
{
    SV_INPUT_CONTEXT *ctx = input_lookup(handle);
    if (!ctx || ctx->implicit) return FALSE;
    for (unsigned i = 0; i < SV_USER_WINDOWS; ++i) {
        SV_USER_WINDOW_STATE *s = &g_sv_windows[i];
        if (s->Used && s->InputContext == handle) {
            s->InputContext = NULL;
            s->InputAssigned = FALSE;
        }
    }
    input_free(ctx->composition);
    input_free(ctx->reading);
    input_free(ctx->result);
    input_free(ctx->result_reading);
    *ctx = (SV_INPUT_CONTEXT){0};
    return TRUE;
}

__declspec(dllimport) BOOL SvNtUserImeDisabled(DWORD thread, BOOL disable);

USER32_API BOOL ImmDisableIME(DWORD thread)
{
    return SvNtUserImeDisabled(thread, TRUE);
}

USER32_API HANDLE ImmGetContext(HWND window)
{
    DWORD thread = GetCurrentThreadId();
    if (!window || GetWindowThreadProcessId(window, NULL) != thread) return NULL;
    SV_USER_WINDOW_STATE *state = sv_user_state(window);
    if (!state) return NULL;
    if (!state->InputAssigned) {
        if (SvNtUserImeDisabled(0, FALSE)) return NULL;
        SV_INPUT_CONTEXT *ctx = NULL;
        for (unsigned i = 0; i < SV_USER_WINDOWS; ++i)
            if (input_contexts[i].thread == thread && input_contexts[i].implicit) {
                ctx = &input_contexts[i];
                break;
            }
        if (!ctx) ctx = input_create(TRUE);
        if (!ctx) return NULL;
        state->InputContext = ctx->handle;
        state->InputAssigned = TRUE;
    }
    SV_INPUT_CONTEXT *ctx = input_lookup(state->InputContext);
    if (ctx) ctx->window = window;
    return state->InputContext;
}

USER32_API HANDLE ImmAssociateContext(HWND window, HANDLE handle)
{
    SV_INPUT_CONTEXT *next = input_lookup(handle);
    if ((handle && !next) || !window || GetWindowThreadProcessId(window, NULL) != GetCurrentThreadId())
        return NULL;
    HANDLE old = ImmGetContext(window);
    SV_USER_WINDOW_STATE *state = sv_user_state(window);
    if (!state) return NULL;
    SV_INPUT_CONTEXT *prev = input_lookup(old);
    if (prev && prev->window == window) prev->window = NULL;
    state->InputContext = handle;
    state->InputAssigned = TRUE;
    if (next) next->window = window;
    return old;
}

USER32_API BOOL ImmReleaseContext(HWND window, HANDLE handle)
{
    (void)window;
    return input_lookup(handle) != NULL;
}

USER32_API BOOL ImmIsIME(HANDLE layout)
{
    /* The only installed layout (US) has no IME driver. */
    return layout && layout == GetKeyboardLayout(0) && (((UINT_PTR)layout >> 28) & 15) == 14;
}

USER32_API HWND ImmGetDefaultIMEWnd(HWND window)
{
    if (!ImmIsIME(GetKeyboardLayout(GetWindowThreadProcessId(window, NULL)))) return NULL;
    return FindWindowW(L"IME", NULL);
}

USER32_API UINT ImmGetVirtualKey(HWND window)
{
    return ImmIsIME(GetKeyboardLayout(GetWindowThreadProcessId(window, NULL))) ? 0xe5 : 0;
}

USER32_API BOOL ImmSetCandidateWindow(HANDLE handle, const SV_CANDIDATE_FORM *form)
{
    SV_INPUT_CONTEXT *ctx = input_lookup(handle);
    if (!ctx || !form || form->index >= 4) return FALSE;
    ctx->forms[form->index] = *form;
    ctx->candidates |= 1u << form->index;
    if (ctx->window) SendMessageW(ctx->window, 0x282, 9, 1u << form->index);
    return TRUE;
}

USER32_API BOOL ImmGetCandidateWindow(HANDLE handle, DWORD index, SV_CANDIDATE_FORM *out)
{
    SV_INPUT_CONTEXT *ctx = input_lookup(handle);
    if (!ctx || !out || index >= 4 || !(ctx->candidates & (1u << index))) return FALSE;
    *out = ctx->forms[index];
    return TRUE;
}

static BYTE *input_copy(const void *source, DWORD bytes)
{
    BYTE *copy = HeapAlloc(GetProcessHeap(), 0, bytes);
    if (copy) for (DWORD i = 0; i < bytes; ++i) copy[i] = ((const BYTE *)source)[i];
    return copy;
}

USER32_API BOOL ImmSetCompositionStringW(HANDLE handle, DWORD operation, const void *text,
                                        DWORD bytes, const void *reading, DWORD reading_bytes)
{
    SV_INPUT_CONTEXT *ctx = input_lookup(handle);
    if (!ctx || operation != 9 || ((bytes | reading_bytes) & 1) ||
        (bytes && !text) || (reading_bytes && !reading)) return FALSE;
    BYTE *a = bytes ? input_copy(text, bytes) : NULL;
    BYTE *b = reading_bytes ? input_copy(reading, reading_bytes) : NULL;
    if ((bytes && !a) || (reading_bytes && !b)) {
        input_free(a); input_free(b); return FALSE;
    }
    BOOL start = !ctx->bytes && bytes;
    input_free(ctx->composition); input_free(ctx->reading);
    ctx->composition = a; ctx->reading = b;
    ctx->bytes = bytes; ctx->reading_bytes = reading_bytes;
    HWND window = ctx->window;
    if (window && start) SendMessageW(window, 0x10d, 0, 0);
    if (window && input_lookup(handle)) SendMessageW(window, 0x10f, 0, 8 | (reading_bytes ? 1 : 0));
    return TRUE;
}

USER32_API LONG ImmGetCompositionStringW(HANDLE handle, DWORD index, void *buffer, DWORD capacity)
{
    SV_INPUT_CONTEXT *ctx = input_lookup(handle);
    if (!ctx) return -2;
    BYTE *source;
    DWORD bytes;
    switch (index) {
    case 1: source = ctx->reading; bytes = ctx->reading_bytes; break;
    case 8: source = ctx->composition; bytes = ctx->bytes; break;
    case 0x80: return ctx->bytes / 2;
    case 0x200: source = ctx->result_reading; bytes = ctx->result_reading_bytes; break;
    case 0x800: source = ctx->result; bytes = ctx->result_bytes; break;
    default: return -1;
    }
    if (!buffer || !capacity) return bytes;
    if (bytes > capacity) bytes = capacity & ~1u;
    for (DWORD i = 0; i < bytes; ++i) ((BYTE *)buffer)[i] = source[i];
    return bytes;
}

USER32_API BOOL ImmNotifyIME(HANDLE handle, DWORD action, DWORD index, DWORD value)
{
    (void)value;
    SV_INPUT_CONTEXT *ctx = input_lookup(handle);
    if (!ctx || action != 0x15 || (index != 1 && index != 4)) return FALSE;
    HWND window = ctx->window;
    if (index == 1) {
        input_free(ctx->result); input_free(ctx->result_reading);
        ctx->result = ctx->composition; ctx->result_bytes = ctx->bytes;
        ctx->result_reading = ctx->reading; ctx->result_reading_bytes = ctx->reading_bytes;
    } else {
        input_free(ctx->composition); input_free(ctx->reading);
    }
    ctx->composition = ctx->reading = NULL;
    ctx->bytes = ctx->reading_bytes = 0;
    if (window) {
        SendMessageW(window, 0x10f, 0, index == 1 ? 0x800 : 0);
        if (input_lookup(handle)) SendMessageW(window, 0x10e, 0, 0);
    }
    return TRUE;
}
