#include <Ntseh.h>

/* A small first-chance vectored chain.  It is deliberately allocation-free so
 * exception delivery remains usable when the heap itself is damaged. */
#define RTL_MAX_VECTORED_HANDLERS 8
static NT_VECTORED_EXCEPTION_HANDLER g_vectored_handlers[RTL_MAX_VECTORED_HANDLERS];

__declspec(dllexport) void *RtlAddVectoredExceptionHandler(
    ULONG first, NT_VECTORED_EXCEPTION_HANDLER handler)
{
    if (!handler)
        return 0;
    if (first) {
        for (int i = RTL_MAX_VECTORED_HANDLERS - 1; i > 0; --i)
            g_vectored_handlers[i] = g_vectored_handlers[i - 1];
        g_vectored_handlers[0] = handler;
        return handler;
    }
    for (int i = 0; i < RTL_MAX_VECTORED_HANDLERS; ++i) {
        if (!g_vectored_handlers[i]) {
            g_vectored_handlers[i] = handler;
            return handler;
        }
    }
    return 0;
}

__declspec(dllexport) ULONG RtlRemoveVectoredExceptionHandler(void *handle)
{
    for (int i = 0; i < RTL_MAX_VECTORED_HANDLERS; ++i) {
        if ((void *)g_vectored_handlers[i] == handle) {
            for (; i + 1 < RTL_MAX_VECTORED_HANDLERS; ++i)
                g_vectored_handlers[i] = g_vectored_handlers[i + 1];
            g_vectored_handlers[RTL_MAX_VECTORED_HANDLERS - 1] = 0;
            return 1;
        }
    }
    return 0;
}

typedef struct _RUNTIME_FUNCTION64 {
    DWORD BeginAddress;
    DWORD EndAddress;
    DWORD UnwindData;
} RUNTIME_FUNCTION64;

typedef struct _DISPATCHER_CONTEXT64 {
    U64 ControlPc;
    U64 ImageBase;
    RUNTIME_FUNCTION64 *FunctionEntry;
    U64 EstablisherFrame;
    U64 TargetIp;
    NT_CONTEXT64 *ContextRecord;
    void *LanguageHandler;
    void *HandlerData;
    void *HistoryTable;
    DWORD ScopeIndex;
    DWORD Fill0;
    /* C++ unwind target override: when CxxTargetValid is set, the frame's
     * C++ personality unwinds down to CxxTargetState instead of deriving the
     * target from TargetIp. Used for the frame that is about to enter a catch,
     * so only its enclosing try block's locals are destroyed. */
    INT32  CxxTargetState;
    UINT32 CxxTargetValid;
} DISPATCHER_CONTEXT64;

typedef LONG (*LANGUAGE_HANDLER64)(NT_EXCEPTION_RECORD64 *, U64,
                                   NT_CONTEXT64 *, DISPATCHER_CONTEXT64 *);

/* A language handler's return value beyond 0/1: the C++ personality matched a
 * catch and has recorded a pending catch for RtlDispatchException to unwind to
 * and then enter. */
#define CXX_DISPOSITION_CATCH 2

/* Defined with the C++ personality below; consumed by RtlDispatchException to
 * defer entering a catch until after the unwinder has run. */
static int cxx_take_pending_catch(U64 frame, U64 *funclet, U64 *object,
                                  INT32 *try_low);

static BYTE *rtl_image_for_address(U64 address, DWORD *size_out)
{
    U64 peb;
    __asm__ volatile("movq %%gs:0x60, %0" : "=r"(peb));
    if (!peb)
        return 0;
    BYTE *ldr = *(BYTE **)(peb + 0x18);
    if (!ldr)
        return 0;
    void **head = (void **)(ldr + 0x10);
    for (void *link = *head; link && link != head; link = *(void **)link) {
        BYTE *entry = (BYTE *)link;
        BYTE *base = *(BYTE **)(entry + 0x30);
        DWORD size = *(DWORD *)(entry + 0x40);
        if (base && address >= (U64)base && address < (U64)base + size) {
            if (size_out) *size_out = size;
            return base;
        }
    }
    return 0;
}

static RUNTIME_FUNCTION64 *rtl_exception_table(BYTE *base, DWORD image_size,
                                                DWORD *count_out)
{
    if (!base || image_size < 0x100 || *(unsigned short *)base != 0x5a4d)
        return 0;
    DWORD peoff = *(DWORD *)(base + 0x3c);
    if (peoff > image_size - 0x108 || *(DWORD *)(base + peoff) != 0x4550)
        return 0;
    BYTE *optional = base + peoff + 24;
    if (*(unsigned short *)optional != 0x20b)
        return 0;
    /* PE32+ data directory 3 is the exception directory. */
    DWORD rva = *(DWORD *)(optional + 112 + 3 * 8);
    DWORD bytes = *(DWORD *)(optional + 116 + 3 * 8);
    if (!rva || bytes < sizeof(RUNTIME_FUNCTION64) ||
        rva > image_size || bytes > image_size - rva)
        return 0;
    *count_out = bytes / sizeof(RUNTIME_FUNCTION64);
    return (RUNTIME_FUNCTION64 *)(base + rva);
}

__declspec(dllexport) RUNTIME_FUNCTION64 *RtlLookupFunctionEntry(
    U64 control_pc, U64 *image_base, void *history_table)
{
    (void)history_table;
    DWORD image_size = 0, count = 0;
    BYTE *base = rtl_image_for_address(control_pc, &image_size);
    RUNTIME_FUNCTION64 *table = rtl_exception_table(base, image_size, &count);
    if (image_base) *image_base = (U64)base;
    if (!table)
        return 0;
    DWORD rva = (DWORD)(control_pc - (U64)base);
    DWORD lo = 0, hi = count;
    while (lo < hi) {
        DWORD mid = lo + (hi - lo) / 2;
        if (rva < table[mid].BeginAddress)
            hi = mid;
        else if (rva >= table[mid].EndAddress)
            lo = mid + 1;
        else {
            /* The dispatcher and the language handler both need the primary
             * entry. In particular, GS handlers read its frame offset directly. */
            RUNTIME_FUNCTION64 *entry = &table[mid];
            for (DWORD links = 0; entry->UnwindData & 1u; ++links) {
                DWORD target = entry->UnwindData & ~1u;
                DWORD start = (DWORD)((BYTE *)table - base);
                if (links >= count || target < start ||
                    (target - start) % sizeof(*entry) ||
                    (target - start) / sizeof(*entry) >= count) return 0;
                entry = (RUNTIME_FUNCTION64 *)(base + target);
            }
            return entry;
        }
    }
    return 0;
}

static U64 *rtl_context_register(NT_CONTEXT64 *c, BYTE reg)
{
    switch (reg) {
    case 0: return &c->Rax; case 1: return &c->Rcx;
    case 2: return &c->Rdx; case 3: return &c->Rbx;
    case 4: return &c->Rsp; case 5: return &c->Rbp;
    case 6: return &c->Rsi; case 7: return &c->Rdi;
    case 8: return &c->R8;  case 9: return &c->R9;
    case 10: return &c->R10; case 11: return &c->R11;
    case 12: return &c->R12; case 13: return &c->R13;
    case 14: return &c->R14; case 15: return &c->R15;
    default: return 0;
    }
}

__declspec(dllexport) void *RtlVirtualUnwind(
    DWORD handler_type, U64 image_base, U64 control_pc,
    RUNTIME_FUNCTION64 *function, NT_CONTEXT64 *context,
    void **handler_data, U64 *establisher_frame, void *context_pointers)
{
    (void)handler_type; (void)context_pointers;
    /* A malformed function-table entry must not turn exception reporting into
     * a second fault. Verify the entry belongs to the image being unwound and
     * that its unwind record fits inside that image before reading it. */
    DWORD image_size = 0;
    BYTE *image = rtl_image_for_address(control_pc, &image_size);
    DWORD table_count = 0;
    RUNTIME_FUNCTION64 *table = rtl_exception_table(image, image_size,
                                                    &table_count);
    U64 table_start = (U64)table;
    U64 table_end = table_start + (U64)table_count * sizeof(*table);
    if (image && image_base == (U64)image && table && function) {
        /* Linker-split cold code can point to another RUNTIME_FUNCTION
           instead of directly referencing an UNWIND_INFO record. */
        for (unsigned links = 0; links < 16; ++links) {
            U64 entry = (U64)function;
            if (entry < table_start || entry >= table_end ||
                (entry - table_start) % sizeof(*function) ||
                !(function->UnwindData & 1u))
                break;
            DWORD target = function->UnwindData & ~1u;
            if (target >= image_size) break;
            function = (RUNTIME_FUNCTION64 *)(image + target);
        }
    }
    if (!image || image_base != (U64)image || !table || !function ||
        (U64)function < table_start || (U64)function >= table_end ||
        ((U64)function - table_start) % sizeof(*function) ||
        (function->UnwindData & 3u) ||
        function->UnwindData >= image_size || image_size - function->UnwindData < 4) {
        context->Rip = *(U64 *)context->Rsp;
        context->Rsp += 8;
        if (handler_data) *handler_data = 0;
        if (establisher_frame) *establisher_frame = context->Rsp - 8;
        return 0;
    }
    BYTE *info = image + function->UnwindData;
    BYTE flags = info[0] >> 3;
    BYTE count = info[2];
    DWORD aligned_count = ((DWORD)count + 1u) & ~1u;
    DWORD trailing = flags & 4 ? sizeof(RUNTIME_FUNCTION64) :
                     flags & 3 ? sizeof(DWORD) : 0;
    if ((DWORD)function->UnwindData + 4u + aligned_count * 2u + trailing > image_size) {
        context->Rip = *(U64 *)context->Rsp;
        context->Rsp += 8;
        if (handler_data) *handler_data = 0;
        if (establisher_frame) *establisher_frame = context->Rsp - 8;
        return 0;
    }
    BYTE frame = info[3] & 15;
    BYTE frame_offset = info[3] >> 4;
    U64 *frame_value = rtl_context_register(context, frame);
    if (establisher_frame)
        *establisher_frame = frame && frame_value ?
            *frame_value - (U64)frame_offset * 16 : context->Rsp;

    BYTE *codes = info + 4;
    for (DWORD i = 0; i < count; ++i) {
        BYTE op = codes[i * 2 + 1] & 15;
        BYTE opinfo = codes[i * 2 + 1] >> 4;
        U64 *reg;
        switch (op) {
        case 0: /* UWOP_PUSH_NONVOL */
            reg = rtl_context_register(context, opinfo);
            if (reg) *reg = *(U64 *)context->Rsp;
            context->Rsp += 8;
            break;
        case 1: /* UWOP_ALLOC_LARGE */
            if (opinfo == 0) {
                context->Rsp += (U64)*(unsigned short *)(codes + (i + 1) * 2) * 8;
                i += 1;
            } else {
                context->Rsp += *(DWORD *)(codes + (i + 1) * 2);
                i += 2;
            }
            break;
        case 2: /* UWOP_ALLOC_SMALL */
            context->Rsp += (U64)opinfo * 8 + 8;
            break;
        case 3: /* UWOP_SET_FPREG */
            if (frame_value)
                context->Rsp = *frame_value - (U64)frame_offset * 16;
            break;
        case 4: /* UWOP_SAVE_NONVOL */
            reg = rtl_context_register(context, opinfo);
            if (reg) *reg = *(U64 *)(context->Rsp +
                (U64)*(unsigned short *)(codes + (i + 1) * 2) * 8);
            i += 1;
            break;
        case 5: /* UWOP_SAVE_NONVOL_FAR */
            reg = rtl_context_register(context, opinfo);
            if (reg) *reg = *(U64 *)(context->Rsp +
                *(DWORD *)(codes + (i + 1) * 2));
            i += 2;
            break;
        case 8: i += 1; break; /* UWOP_SAVE_XMM128 */
        case 9: i += 2; break; /* UWOP_SAVE_XMM128_FAR */
        case 10: /* UWOP_PUSH_MACHFRAME */
            context->Rsp += opinfo ? 8 : 0;
            context->Rip = *(U64 *)context->Rsp;
            context->Rsp = *(U64 *)(context->Rsp + 24);
            return 0;
        default:
            break;
        }
    }

    DWORD aligned = (count + 1u) & ~1u;
    DWORD *language = (DWORD *)(info + 4 + aligned * 2);
    void *handler = 0;
    if (flags & 4) { /* UNW_FLAG_CHAININFO */
        RUNTIME_FUNCTION64 chained = *(RUNTIME_FUNCTION64 *)language;
        return RtlVirtualUnwind(handler_type, image_base, control_pc, &chained,
                                context, handler_data, 0, context_pointers);
    } else if ((flags & 3) && language[0] < image_size) {
        handler = (void *)(image_base + language[0]);
        if (handler_data) *handler_data = &language[1];
    } else if (handler_data) {
        *handler_data = 0;
    }
    context->Rip = *(U64 *)context->Rsp;
    context->Rsp += 8;
    return handler;
}

typedef struct _SCOPE_RECORD64 {
    DWORD BeginAddress, EndAddress, HandlerAddress, JumpTarget;
} SCOPE_RECORD64;
typedef struct _SCOPE_TABLE64 {
    DWORD Count;
    SCOPE_RECORD64 ScopeRecord[1];
} SCOPE_TABLE64;

/* MSVC/Clang's x64 C language personality: first-pass except filters and
 * second-pass termination handlers share the same scope table. */
__declspec(dllexport) LONG __C_specific_handler(
    NT_EXCEPTION_RECORD64 *record, U64 frame, NT_CONTEXT64 *context,
    DISPATCHER_CONTEXT64 *dispatch)
{
    SCOPE_TABLE64 *table = (SCOPE_TABLE64 *)dispatch->HandlerData;
    DWORD control_rva = (DWORD)(dispatch->ControlPc - dispatch->ImageBase);
    NT_EXCEPTION_POINTERS64 pointers = { record, context };
    for (DWORD i = dispatch->ScopeIndex; table && i < table->Count; ++i) {
        SCOPE_RECORD64 *scope = &table->ScopeRecord[i];
        if (control_rva < scope->BeginAddress || control_rva >= scope->EndAddress)
            continue;
        if (record->ExceptionFlags & 6) { /* UNWINDING | EXIT_UNWIND */
            if (!scope->JumpTarget && scope->HandlerAddress) {
                ((void (*)(BOOL, U64))
                 (dispatch->ImageBase + scope->HandlerAddress))(TRUE, frame);
            }
            continue;
        }
        if (!scope->JumpTarget)
            continue;
        LONG accept;
        if (scope->HandlerAddress == 1)
            accept = 1;
        else if (!scope->HandlerAddress)
            accept = 0;
        else
            accept = ((LONG (*)(NT_EXCEPTION_POINTERS64 *, U64))
                      (dispatch->ImageBase + scope->HandlerAddress))(&pointers,
                                                                    frame);
        if (accept < 0)
            return 0; /* continue at the faulting context */
        if (accept > 0) {
            context->Rip = dispatch->ImageBase + scope->JumpTarget;
            return 0; /* ExceptionContinueExecution */
        }
    }
    return 1; /* ExceptionContinueSearch */
}

/* A catch funclet runs on the dispatcher's stack, but its logical caller
 * is the parent of the frame that caught the exception. Keep that context
 * alive for both passes of a nested exception and for MSVC's bare throw. */
typedef struct _RTL_ACTIVE_FRAME {
    DWORD flags;
    struct _RTL_ACTIVE_FRAME *previous;
    const void *context;
} RTL_ACTIVE_FRAME;

typedef struct {
    RTL_ACTIVE_FRAME frame;
    NT_EXCEPTION_RECORD64 *record;
    const NT_CONTEXT64 *caller;
} CXX_ACTIVE_CATCH;

static const struct { DWORD flags; const char *name; } catch_tag = {0, "C++ catch"};

static RTL_ACTIVE_FRAME **rtl_active_frame_slot(void)
{
    BYTE *teb;
    __asm__ volatile("movq %%gs:0x30, %0" : "=r"(teb));
    return (RTL_ACTIVE_FRAME **)(teb + 0x17c0); /* x64 TEB.ActiveFrame */
}

static CXX_ACTIVE_CATCH *cxx_current_catch(void)
{
    for (RTL_ACTIVE_FRAME *f = *rtl_active_frame_slot(); f; f = f->previous)
        if (f->context == &catch_tag) return (CXX_ACTIVE_CATCH *)f;
    return 0;
}

/* Once the physical unwind crosses a dispatch frame, skip the original
 * raise and the already-unwound try block. Pop only on the second pass. */
static int cxx_leave_dispatch(U64 sp, NT_CONTEXT64 *caller, int unwind)
{
    for (RTL_ACTIVE_FRAME *f = *rtl_active_frame_slot(); f; f = f->previous) {
        if (f->context != &catch_tag || (U64)f < sp || (U64)f >= caller->Rsp) continue;
        *caller = *((CXX_ACTIVE_CATCH *)f)->caller;
        if (unwind) *rtl_active_frame_slot() = f->previous;
        return 1;
    }
    return 0;
}

static int rtl_unwind_termination(NT_EXCEPTION_RECORD64 *record,
                                   const NT_CONTEXT64 *start,
                                   U64 target_frame, U64 target_ip,
                                   INT32 catch_state, NT_CONTEXT64 *target)
{
    NT_EXCEPTION_RECORD64 unwind_record = *record;
    unwind_record.ExceptionFlags |= 2; /* EXCEPTION_UNWINDING */
    NT_CONTEXT64 walk = *start;
    for (DWORD depth = 0; depth < 64 && walk.Rip && walk.Rsp; ++depth) {
        U64 image_base = 0;
        U64 lookup_pc = depth ? walk.Rip - 1 : walk.Rip;
        RUNTIME_FUNCTION64 *function =
            RtlLookupFunctionEntry(lookup_pc, &image_base, 0);
        if (!function) {
            walk.Rip = *(U64 *)walk.Rsp;
            walk.Rsp += 8;
            continue;
        }

        NT_CONTEXT64 caller = walk;
        void *handler_data = 0;
        U64 establisher = 0;
        void *language = RtlVirtualUnwind(2, image_base, lookup_pc, function,
                                          &caller, &handler_data, &establisher,
                                          0);
        if (cxx_leave_dispatch(walk.Rsp, &caller, 1)) {
            walk = caller;
            continue;
        }
        if (language) {
            DISPATCHER_CONTEXT64 dispatch;
            memset(&dispatch, 0, sizeof(dispatch));
            dispatch.ControlPc = lookup_pc;
            dispatch.ImageBase = image_base;
            dispatch.FunctionEntry = function;
            dispatch.EstablisherFrame = establisher;
            dispatch.TargetIp = target_ip;
            dispatch.ContextRecord = &walk;
            dispatch.LanguageHandler = language;
            dispatch.HandlerData = handler_data;
            /* The frame that is about to enter a catch unwinds only its
             * enclosing try block, not its whole state chain. */
            if (catch_state >= 0 && establisher == target_frame) {
                dispatch.CxxTargetState = catch_state;
                dispatch.CxxTargetValid = 1;
            }
            ((LANGUAGE_HANDLER64)language)(&unwind_record, establisher, &walk,
                                           &dispatch);
        }
        /* The frame that owns the target runs its own inner termination
         * handlers (up to the catch state) but is not unwound past. */
        if (establisher == target_frame) {
            if (target) *target = walk;
            return 1;
        }
        walk = caller;
    }
    return 0;
}

/* Called only by the assembly KiUserExceptionDispatcher. */
/* Diagnostic ranges are process-local. Do not follow potentially stale
 * pointers or wait on a lock held by a faulting thread during reporting. */
typedef struct { void *base; DWORD size; } REPORT_RANGE;
static REPORT_RANGE report_ranges[64];
static unsigned report_lock;

LONG SvRtlReportMemoryBlock(void *base, DWORD size, BOOL remove)
{
    if (!base || (!remove && (!size || size > 65536)) ||
        (ULONGLONG)base >= 0x800000000000ULL - size)
        return (LONG)0x80070057;
    while (__atomic_exchange_n(&report_lock,1,__ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    REPORT_RANGE *slot = 0;
    LONG result = remove ? (LONG)0x80070490 : (LONG)0x80070008;
    for (unsigned i=0;i<64;i++) {
        if (report_ranges[i].base == base) {
            slot = &report_ranges[i];
            break;
        }
        if (!remove && !slot && !report_ranges[i].base) slot = &report_ranges[i];
    }
    if (slot) {
        slot->base = remove ? 0 : base;
        slot->size = remove ? 0 : size;
        result = 0;
    }
    __atomic_store_n(&report_lock,0,__ATOMIC_RELEASE);
    return result;
}

static void report_memory_ranges(void)
{
    if (__atomic_exchange_n(&report_lock,1,__ATOMIC_ACQUIRE)) return;
    for (unsigned i=0;i<64;i++) {
        if (!report_ranges[i].base) continue;
        char line[] = "[wer] registered range 0x0000000000000000 size=0x00000000";
        ULONGLONG address = (ULONGLONG)report_ranges[i].base;
        DWORD bytes = report_ranges[i].size;
        for (unsigned j=0;j<16;j++) {
            line[40-j] = "0123456789abcdef"[address & 15];
            address >>= 4;
        }
        for (unsigned j=0;j<8;j++) {
            line[sizeof(line)-2-j] = "0123456789abcdef"[bytes & 15];
            bytes >>= 4;
        }
        NtDisplayString(line);
    }
    __atomic_store_n(&report_lock,0,__ATOMIC_RELEASE);
}

static LONG (*g_top_level_filter)(NT_EXCEPTION_POINTERS64 *);

__declspec(dllexport) void *RtlSetUnhandledExceptionFilter(void *filter)
{
    void *previous = (void *)g_top_level_filter;
    g_top_level_filter = (LONG (*)(NT_EXCEPTION_POINTERS64 *))filter;
    return previous;
}

__declspec(dllexport) LONG RtlCallUnhandledExceptionFilter(
    NT_EXCEPTION_POINTERS64 *pointers)
{
    if (!pointers || !pointers->ExceptionRecord || !pointers->ContextRecord)
        return 1; /* EXCEPTION_EXECUTE_HANDLER */
    return g_top_level_filter ? g_top_level_filter(pointers) : 1;
}

BOOL RtlDispatchException(NT_EXCEPTION_POINTERS64 *pointers)
{
    for (int i = 0; i < RTL_MAX_VECTORED_HANDLERS; ++i) {
        NT_VECTORED_EXCEPTION_HANDLER handler = g_vectored_handlers[i];
        if (handler && handler(pointers) == EXCEPTION_CONTINUE_EXECUTION)
            return TRUE;
    }

    NT_CONTEXT64 original = *pointers->ContextRecord;
    NT_CONTEXT64 walk = original;
    for (DWORD depth = 0; depth < 64 && walk.Rip && walk.Rsp; ++depth) {
        U64 image_base = 0;
        U64 lookup_pc = depth ? walk.Rip - 1 : walk.Rip;
        RUNTIME_FUNCTION64 *function =
            RtlLookupFunctionEntry(lookup_pc, &image_base, 0);
        if (!function) {
            walk.Rip = *(U64 *)walk.Rsp;
            walk.Rsp += 8;
            continue;
        }

        NT_CONTEXT64 caller = walk;
        void *handler_data = 0;
        U64 establisher = 0;
        void *language = RtlVirtualUnwind(1, image_base, lookup_pc, function,
                                          &caller, &handler_data, &establisher,
                                          0);
        if (cxx_leave_dispatch(walk.Rsp, &caller, 0)) {
            walk = caller;
            continue;
        }
        if (language) {
            DISPATCHER_CONTEXT64 dispatch;
            memset(&dispatch, 0, sizeof(dispatch));
            dispatch.ControlPc = lookup_pc;
            dispatch.ImageBase = image_base;
            dispatch.FunctionEntry = function;
            dispatch.EstablisherFrame = establisher;
            dispatch.ContextRecord = &walk;
            dispatch.LanguageHandler = language;
            dispatch.HandlerData = handler_data;
            U64 control_before_handler = walk.Rip;
            LONG disposition = ((LANGUAGE_HANDLER64)language)(
                pointers->ExceptionRecord, establisher, &walk, &dispatch);
            if (disposition == CXX_DISPOSITION_CATCH) {
                /* The C++ personality matched a catch but did not enter it.
                 * Unwind (intermediate frames and this frame's try block) and
                 * only then call the catch funclet, so local destructors run
                 * before the catch body as MSVC guarantees. */
                U64 funclet = 0, object = 0;
                INT32 try_low = -1;
                if (cxx_take_pending_catch(establisher, &funclet, &object,
                                           &try_low)) {
                    rtl_unwind_termination(pointers->ExceptionRecord, &original,
                                           establisher, funclet, try_low, 0);
                    RTL_ACTIVE_FRAME **top = rtl_active_frame_slot();
                    CXX_ACTIVE_CATCH active = {{0, *top, &catch_tag},
                                               pointers->ExceptionRecord, &caller};
                    *top = &active.frame;
                    walk.Rip = ((U64 (*)(void *, U64))funclet)((void *)object,
                                                               establisher);
                    *top = active.frame.previous;
                    walk.Rsp = establisher;
                    *pointers->ContextRecord = walk;
                    return TRUE;
                }
            }
            if (disposition == 0) {
                if (walk.Rip != control_before_handler)
                    rtl_unwind_termination(pointers->ExceptionRecord, &original,
                                           establisher, walk.Rip, -1, 0);
                *pointers->ContextRecord = walk;
                return TRUE;
            }
        }
        walk = caller;
    }
    if (RtlCallUnhandledExceptionFilter(pointers) == -1) return TRUE;
    report_memory_ranges();
    return FALSE;
}

/* ==================================================================== */
/* C++ exceptions (MSVC x64 personality and throw support)              */
/*                                                                      */
/* A `throw` raises exception 0xE06D7363 whose third information word   */
/* points at the module's _ThrowInfo (RTTI descriptors for the thrown    */
/* object). The C++ personality below is installed as the language       */
/* handler of every function that has try/catch or local destructors;    */
/* its handler data is the module's FuncInfo (unwind map, try/catch map  */
/* and IP-to-state map). The unwinder in RtlDispatchException already    */
/* invokes language handlers for first-pass dispatch and second-pass     */
/* unwinding, so catch matching and destructor execution live here.      */
/* ==================================================================== */

#define CXX_EXCEPTION_CODE 0xE06D7363u
#define CXX_ADJECTIVE_CATCH_ALL 0x40u

typedef struct _CXX_TYPE_DESCRIPTOR {
    void   *Vtable;
    void   *Spare;
    char    Name[1];
} CXX_TYPE_DESCRIPTOR;

/* MSVC x64 CatchableType contains a three-component PMD and a
 * copy constructor RVA relative to the image that threw the exception. */
#define CXX_CATCH_REFERENCE 8u
#define CXX_SIMPLE_TYPE 1u
#define CXX_HAS_VIRTUAL_BASES 4u
typedef struct _CXX_CATCHABLE_TYPE {
    UINT32 Properties;
    UINT32 Type;
    INT32  Offset;
    INT32  VbTableOffset;
    INT32  VbEntryOffset;
    UINT32 Size;
    UINT32 CopyCtor;
} CXX_CATCHABLE_TYPE;

typedef struct _CXX_CATCHABLE_TYPE_ARRAY {
    UINT32 Count;
    UINT32 Types[1];    /* RVA -> CXX_CATCHABLE_TYPE */
} CXX_CATCHABLE_TYPE_ARRAY;

typedef struct _CXX_THROW_INFO {
    UINT32 Attributes;
    UINT32 Unwind;              /* RVA */
    UINT32 ForwardCompat;
    UINT32 CatchableTypeArray;  /* RVA -> CXX_CATCHABLE_TYPE_ARRAY */
} CXX_THROW_INFO;

typedef struct _CXX_UNWIND_MAP_ENTRY {
    INT32  ToState;
    UINT32 Action;              /* RVA -> destructor funclet */
} CXX_UNWIND_MAP_ENTRY;

typedef struct _CXX_TRY_BLOCK_MAP_ENTRY {
    INT32  TryLow, TryHigh, CatchHigh;
    UINT32 NumCatches;
    UINT32 HandlerArray;        /* RVA -> CXX_HANDLER_TYPE[] */
} CXX_TRY_BLOCK_MAP_ENTRY;

/* x64 HandlerType entries are 20 bytes: the fifth word is emitted by the
 * compiler even though only the first four are consumed here. */
typedef struct _CXX_HANDLER_TYPE {
    UINT32 Adjectives;
    UINT32 Type;                /* RVA -> CXX_TYPE_DESCRIPTOR */
    INT32  DispCatchObj;
    UINT32 AddressOfHandler;    /* RVA -> catch funclet */
    UINT32 Reserved;
} CXX_HANDLER_TYPE;

typedef struct _CXX_IP_TO_STATE {
    UINT32 Ip;
    INT32  State;
} CXX_IP_TO_STATE;

typedef struct _CXX_FUNC_INFO {
    UINT32 MagicNumber;
    UINT32 MaxState;
    UINT32 UnwindMap;           /* RVA -> CXX_UNWIND_MAP_ENTRY[MaxState] */
    UINT32 NumTryBlocks;
    UINT32 TryBlockMap;         /* RVA -> CXX_TRY_BLOCK_MAP_ENTRY[] */
    UINT32 NumIPMapEntries;
    UINT32 IPToStateMap;        /* RVA -> CXX_IP_TO_STATE[] */
    UINT32 ESTypeList;          /* RVA */
    UINT32 EHFlags;
} CXX_FUNC_INFO;

/* Funclets are entered with the establisher frame in RDX (the second ms_abi
 * argument); the first argument is the thrown object for catches and unused
 * for destructors. A catch funclet returns the continuation address. */
typedef void *(*CXX_CATCH_FUNCLET)(void *, U64);
typedef void  (*CXX_UNWIND_FUNCLET)(void *, U64);

static int cxx_name_eq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static const char *cxx_type_name(U64 image_base, UINT32 rva)
{
    if (!rva)
        return 0;
    return ((CXX_TYPE_DESCRIPTOR *)(image_base + rva))->Name;
}

static INT32 cxx_ip_to_state(CXX_FUNC_INFO *info, U64 image_base, UINT32 rva)
{
    if (!info->IPToStateMap || !info->NumIPMapEntries)
        return -1;
    CXX_IP_TO_STATE *map = (CXX_IP_TO_STATE *)(image_base + info->IPToStateMap);
    INT32 state = -1;
    for (UINT32 i = 0; i < info->NumIPMapEntries; ++i) {
        if (map[i].Ip > rva)
            break;
        state = map[i].State;
    }
    return state;
}

/* The object pointer a software C++ raise carries. */
static U64 cxx_thrown_object(NT_EXCEPTION_RECORD64 *record)
{
    if (record->ExceptionCode != (NTSTATUS)CXX_EXCEPTION_CODE ||
        record->NumberParameters < 3)
        return 0;
    return record->ExceptionInformation[1];
}

static U64 cxx_subobject(U64 object, const CXX_CATCHABLE_TYPE *type)
{
    if (!object) return 0;
    if (type->VbTableOffset >= 0) {
        object += type->VbTableOffset;
        U64 table = *(U64 *)object;
        object += *(INT32 *)(table + type->VbEntryOffset);
    }
    return object + type->Offset;
}

static int cxx_match_thrown(NT_EXCEPTION_RECORD64 *record, const char *catch_name,
                            U64 *adjusted, void *dest, UINT32 adjectives)
{
    if (!catch_name ||
        record->ExceptionCode != (NTSTATUS)CXX_EXCEPTION_CODE ||
        record->NumberParameters < 3)
        return 0;

    U64 info_va = record->ExceptionInformation[2];
    DWORD size = 0;
    BYTE *base = rtl_image_for_address(info_va, &size);
    if (!base)
        return 0;
    CXX_THROW_INFO *info = (CXX_THROW_INFO *)info_va;
    if (!info->CatchableTypeArray)
        return 0;
    CXX_CATCHABLE_TYPE_ARRAY *array =
        (CXX_CATCHABLE_TYPE_ARRAY *)(base + info->CatchableTypeArray);
    for (UINT32 i = 0; i < array->Count; ++i) {
        CXX_CATCHABLE_TYPE *type =
            (CXX_CATCHABLE_TYPE *)(base + array->Types[i]);
        if (cxx_name_eq(cxx_type_name((U64)base, type->Type), catch_name)) {
            U64 source = record->ExceptionInformation[1];
            if (!source) return 0;
            *adjusted = cxx_subobject(source, type);
            if (!dest) return 1;
            if (adjectives & CXX_CATCH_REFERENCE) {
                *(U64 *)dest = *adjusted;
            } else if (type->Properties & CXX_SIMPLE_TYPE) {
                memcpy(dest, (void *)source, type->Size);
                if (type->Size == sizeof(U64))
                    *(U64 *)dest = cxx_subobject(*(U64 *)dest, type);
            } else if (type->CopyCtor) {
                void *ctor = base + type->CopyCtor;
                if (type->Properties & CXX_HAS_VIRTUAL_BASES)
                    ((void (*)(void *, void *, int))ctor)(dest, (void *)*adjusted, 1);
                else
                    ((void (*)(void *, void *))ctor)(dest, (void *)*adjusted);
            } else {
                memcpy(dest, (void *)*adjusted, type->Size);
            }
            return 1;
        }
    }
    return 0;
}

static CXX_FUNC_INFO *cxx_func_info(DISPATCHER_CONTEXT64 *dispatch)
{
    /* The unwind-info handler-data field is an RVA to FuncInfo. */
    UINT32 rva = *(UINT32 *)dispatch->HandlerData;
    if (!rva)
        return 0;
    return (CXX_FUNC_INFO *)(dispatch->ImageBase + rva);
}

static void cxx_run_unwind_map(CXX_FUNC_INFO *info, U64 image_base,
                               U64 frame, INT32 state, INT32 target_state)
{
    if (!info->UnwindMap || info->MaxState == 0)
        return;
    CXX_UNWIND_MAP_ENTRY *map =
        (CXX_UNWIND_MAP_ENTRY *)(image_base + info->UnwindMap);
    while (state > target_state && state >= 0 &&
           state < (INT32)info->MaxState) {
        CXX_UNWIND_MAP_ENTRY *entry = &map[state];
        if (entry->Action) {
            CXX_UNWIND_FUNCLET action =
                (CXX_UNWIND_FUNCLET)(image_base + entry->Action);
            action(0, frame);
        }
        if (entry->ToState == state)
            break;
        state = entry->ToState;
    }
}

/* The catch a first-pass match selects, held until RtlDispatchException has
 * unwound the stack and is ready to enter it. One slot per thread, since an
 * exception is dispatched synchronously on the thread that raised it. */
#define CXX_MAX_PENDING 16
typedef struct _CXX_PENDING_CATCH {
    UINT32 Active;
    UINT32 ThreadId;
    U64    Frame;
    U64    Funclet;
    U64    Object;
    INT32  TryLow;
    UINT32 Pad;
} CXX_PENDING_CATCH;

static CXX_PENDING_CATCH g_cxx_pending[CXX_MAX_PENDING];

static UINT32 cxx_thread_id(void)
{
    UINT32 id;
    __asm__ volatile("movl %%gs:0x48, %0" : "=r"(id)); /* TEB ClientId.UniqueThread */
    return id;
}

static CXX_PENDING_CATCH *cxx_pending_slot(void)
{
    UINT32 id = cxx_thread_id();
    CXX_PENDING_CATCH *free_slot = 0;
    for (int i = 0; i < CXX_MAX_PENDING; ++i) {
        if (g_cxx_pending[i].Active && g_cxx_pending[i].ThreadId == id)
            return &g_cxx_pending[i];
        if (!g_cxx_pending[i].Active && !free_slot)
            free_slot = &g_cxx_pending[i];
    }
    if (!free_slot)
        free_slot = &g_cxx_pending[0];
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->Active = 1;
    free_slot->ThreadId = id;
    return free_slot;
}

static int cxx_take_pending_catch(U64 frame, U64 *funclet, U64 *object,
                                  INT32 *try_low)
{
    UINT32 id = cxx_thread_id();
    for (int i = 0; i < CXX_MAX_PENDING; ++i) {
        CXX_PENDING_CATCH *p = &g_cxx_pending[i];
        if (p->Active && p->ThreadId == id && p->Frame == frame) {
            *funclet = p->Funclet;
            *object = p->Object;
            *try_low = p->TryLow;
            p->Active = 0;
            return 1;
        }
    }
    return 0;
}

__declspec(dllexport) LONG __CxxFrameHandler3(
    NT_EXCEPTION_RECORD64 *record, U64 frame, NT_CONTEXT64 *context,
    DISPATCHER_CONTEXT64 *dispatch)
{
    CXX_FUNC_INFO *info = cxx_func_info(dispatch);
    if (!info)
        return 1; /* ExceptionContinueSearch */
    U64 image_base = dispatch->ImageBase;
    UINT32 control_rva = (UINT32)(dispatch->ControlPc - image_base);
    INT32 state = cxx_ip_to_state(info, image_base, control_rva);

    if (record->ExceptionFlags & 6) { /* UNWINDING | EXIT_UNWIND */
        /* The frame about to enter a catch unwinds only its enclosing try
         * block (CxxTargetState); every intermediate frame unwinds fully. */
        INT32 target_state = -1;
        if (dispatch->CxxTargetValid) {
            target_state = dispatch->CxxTargetState;
        } else {
            RUNTIME_FUNCTION64 *fn = dispatch->FunctionEntry;
            if (fn && dispatch->TargetIp >= image_base + fn->BeginAddress &&
                dispatch->TargetIp < image_base + fn->EndAddress &&
                info->TryBlockMap) {
                CXX_TRY_BLOCK_MAP_ENTRY *blocks =
                    (CXX_TRY_BLOCK_MAP_ENTRY *)(image_base + info->TryBlockMap);
                for (UINT32 t = 0; t < info->NumTryBlocks; ++t) {
                    if (state >= blocks[t].TryLow &&
                        state <= blocks[t].TryHigh) {
                        target_state = blocks[t].TryLow;
                        break;
                    }
                }
            }
        }
        cxx_run_unwind_map(info, image_base, frame, state, target_state);
        return 1;
    }

    if (state < 0 || !info->TryBlockMap || !info->NumTryBlocks)
        return 1;
    CXX_TRY_BLOCK_MAP_ENTRY *blocks =
        (CXX_TRY_BLOCK_MAP_ENTRY *)(image_base + info->TryBlockMap);

    for (UINT32 t = 0; t < info->NumTryBlocks; ++t) {
        if (state < blocks[t].TryLow || state > blocks[t].TryHigh)
            continue;
        CXX_HANDLER_TYPE *handlers =
            (CXX_HANDLER_TYPE *)(image_base + blocks[t].HandlerArray);
        for (UINT32 h = 0; h < blocks[t].NumCatches; ++h) {
            CXX_HANDLER_TYPE *handler = &handlers[h];
            /* catch (...) has no type descriptor; some encodings also set the
             * catch-all adjective bit. */
            int catch_all = handler->Type == 0 ||
                            (handler->Adjectives & CXX_ADJECTIVE_CATCH_ALL) != 0;
            U64 adjusted = cxx_thrown_object(record);
            if (!catch_all &&
                !cxx_match_thrown(record,
                                  cxx_type_name(image_base, handler->Type),
                                  &adjusted, handler->DispCatchObj ?
                                      (void *)(frame + handler->DispCatchObj) : 0,
                                  handler->Adjectives))
                continue;


            /* Record the catch and return to RtlDispatchException, which runs
             * the unwind (destroying try-block locals) and then calls the
             * funclet. Entering it here would run the catch body before the
             * destructors, which MSVC does not. */
            CXX_PENDING_CATCH *pending = cxx_pending_slot();
            pending->Frame = frame;
            pending->Funclet = image_base + handler->AddressOfHandler;
            pending->Object = adjusted;
            pending->TryLow = blocks[t].TryLow;
            context->Rip = pending->Funclet; /* signal a catch was chosen */
            context->Rsp = frame;
            return CXX_DISPOSITION_CATCH;
        }
    }
    return 1; /* ExceptionContinueSearch */
}

/* Raise a software exception and dispatch it from this call site. */
extern void     RtlCaptureContext(NT_CONTEXT64 *context);
extern NTSTATUS NtContinue(NT_CONTEXT64 *context, BOOLEAN test_alert);
extern NTSTATUS NtTerminateThread(HANDLE thread, NTSTATUS status);

__declspec(dllexport) void RtlRaiseException(NT_EXCEPTION_RECORD64 *record)
{
    NtDisplayString("[exc] RtlRaiseException entered\n");
    NT_CONTEXT64 context;
    memset(&context, 0, sizeof(context));
    RtlCaptureContext(&context);
    NtDisplayString("[exc] context captured; dispatching\n");
    record->ExceptionAddress = context.Rip;

    NT_EXCEPTION_POINTERS64 pointers;
    pointers.ExceptionRecord = record;
    pointers.ContextRecord = &context;
    if (RtlDispatchException(&pointers)) {
        NtDisplayString("[exc] exception handled; continue\n");
        NtContinue(&context, 0);
    }

    NtDisplayString("[exc] exception unhandled; terminate\n");
    NtTerminateThread(0, record->ExceptionCode);
}

/* vcruntime's throw entry point; the compiler emits a call here for `throw`. */
__declspec(dllexport) void _CxxThrowException(void *object, void *throw_info)
{
    extern void NtDisplayString(const char *text);
    NtDisplayString("[exc] C++ throw entered\n");
    NT_EXCEPTION_RECORD64 record;
    memset(&record, 0, sizeof(record));
    record.ExceptionCode = (NTSTATUS)CXX_EXCEPTION_CODE;
    record.ExceptionFlags = 1; /* EXCEPTION_NONCONTINUABLE */
    if (!object && !throw_info) {
        CXX_ACTIVE_CATCH *active = cxx_current_catch();
        if (active && active->record->ExceptionCode == (NTSTATUS)CXX_EXCEPTION_CODE) {
            record = *active->record;
            RtlRaiseException(&record);
            return;
        }
    }
    record.NumberParameters = 4;
    record.ExceptionInformation[3] = (U64)rtl_image_for_address((U64)throw_info, 0);
    record.ExceptionInformation[0] = 0x19930520; /* MSVC EH magic */
    record.ExceptionInformation[1] = (U64)object;
    record.ExceptionInformation[2] = (U64)throw_info;
    RtlRaiseException(&record);
    NtDisplayString("[exc] C++ throw dispatch returned\n");
}

__declspec(dllexport) unsigned short RtlCaptureStackBackTrace(DWORD skip, DWORD requested,
                                                              void **frames, DWORD *hash)
{
    if (hash) *hash = 0;
    if (!frames || !requested) return 0;
    if (requested > 65535) requested = 65535;
    U64 low, high;
    __asm__ volatile("movq %%gs:0x10, %0" : "=r"(low));
    __asm__ volatile("movq %%gs:0x08, %0" : "=r"(high));
    NT_CONTEXT64 walk;
    memset(&walk, 0, sizeof(walk));
    RtlCaptureContext(&walk);
    DWORD count = 0, sum = 0;
    while (count < requested && walk.Rip && walk.Rsp >= low &&
           walk.Rsp < high && high - walk.Rsp >= 8) {
        U64 old_rsp = walk.Rsp, base = 0;
        U64 pc = walk.Rip - 1;
        RUNTIME_FUNCTION64 *function = RtlLookupFunctionEntry(pc, &base, 0);
        if (function) {
            void *data = 0;
            U64 establisher = 0;
            RtlVirtualUnwind(0, base, pc, function, &walk, &data, &establisher, 0);
        } else {
            walk.Rip = *(const U64 *)walk.Rsp;
            walk.Rsp += 8;
        }
        if (!walk.Rip || walk.Rsp <= old_rsp || walk.Rsp > high) break;
        if (skip) { --skip; continue; }
        frames[count++] = (void *)walk.Rip;
        sum += (DWORD)walk.Rip;
    }
    if (hash) *hash = sum;
    return (unsigned short)count;
}


/* Unwind to the target frame, retaining its nonvolatile registers. The
 * target IP resumes within that frame, never at the caller's return site. */
__declspec(dllexport) void RtlUnwind(void *frame, void *ip,
    NT_EXCEPTION_RECORD64 *record, void *value)
{
    NT_CONTEXT64 start = {0}, target;
    RtlCaptureContext(&start);
    NT_EXCEPTION_RECORD64 local = {0};
    if (!record) {
        local.ExceptionCode = (NTSTATUS)0xc0000027;
        local.ExceptionAddress = start.Rip;
        record = &local;
    }
    if (rtl_unwind_termination(record, &start, (U64)frame, (U64)ip, -1, &target)) {
        target.Rip = (U64)ip;
        target.Rax = (U64)value;
        NtContinue(&target, 0);
    }
    NT_EXCEPTION_RECORD64 failure = {0};
    failure.ExceptionCode = (NTSTATUS)0xc0000029;
    failure.ExceptionFlags = 1;
    RtlRaiseException(&failure);
}

__declspec(dllexport) signed char RtlFindLeastSignificantBit(U64 bits)
{
    return bits ? (signed char)__builtin_ctzll(bits) : -1;
}
