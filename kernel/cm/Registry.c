/*
 * cm/Registry.c - the Configuration Manager (Cm): an in-memory registry.
 *
 * Keys form a tree rooted at an anonymous super-root whose single child is
 * "Registry" (so absolute paths read "\Registry\Machine\..."). Each key holds a
 * list of named, typed values. Keys are handed to ring 3 as Key objects (Ob
 * handles): NtCreateKey/NtOpenKey return a handle, NtSetValueKey/NtQueryValueKey
 * operate through it, and NtClose (Ob) releases it. The key tree itself persists
 * independently of handles.
 *
 * Simplifications vs. real NT: names are ASCII, there is no on-disk hive (the
 * store is built at boot and lives in memory), and user pointers are trusted.
 */
#include <svindows/Cm.h>
#include <abi/DisplayIdentity.h>
#include <svindows/Ob.h>
#include <svindows/Ex.h>
#include <svindows/Ke.h>
#include <svindows/Mm.h>
#include <svindows/Rtl.h>
#include <nt/Ntobject.h>

typedef struct _CM_VALUE {
    LIST_ENTRY Link;
    char       Name[64];
    UINT32     Type;
    UINT32     Size;
    UINT8     *Data;
} CM_VALUE;

typedef struct _CM_KEY {
    char       Name[64];
    struct _CM_KEY *Parent;
    LIST_ENTRY SubkeyHead;  /* list of child CM_KEYs   */
    LIST_ENTRY SubkeyLink;  /* link in Parent->SubkeyHead */
    LIST_ENTRY ValueHead;   /* list of CM_VALUEs       */
    ULONG OpenObjects;
    BOOLEAN Deleted;
    UINT64 LastWriteTime;
} CM_KEY;

/* The Ob object handed to ring 3 just points at a persistent CM_KEY. */
typedef struct _CM_KEY_OBJECT {
    CM_KEY *Key;
} CM_KEY_OBJECT;

static POBJECT_TYPE g_key_type;
static CM_KEY      *g_cm_root; /* anonymous super-root */

/* ------------------------------------------------------------------ */
/* Tree primitives                                                    */
/* ------------------------------------------------------------------ */

static int ci_eq(const char *a, const char *b)
{
    for (;; a++, b++) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb)
            return 0;
        if (!ca)
            return 1;
    }
}

static CM_KEY *cm_alloc_key(const char *name, CM_KEY *parent)
{
    CM_KEY *k = ExAllocatePoolWithTag(NonPagedPool, sizeof(CM_KEY), 'yeKC');
    if (!k)
        return NULL;
    memset(k, 0, sizeof(*k));
    SIZE_T i = 0;
    for (; name[i] && i < sizeof(k->Name) - 1; i++)
        k->Name[i] = name[i];
    k->Name[i] = 0;
    k->Parent = parent;
    k->LastWriteTime = KeGetTickCount() * 100000ULL;
    InitializeListHead(&k->SubkeyHead);
    InitializeListHead(&k->ValueHead);
    if (parent)
        InsertTailList(&parent->SubkeyHead, &k->SubkeyLink);
    if (parent) parent->LastWriteTime = k->LastWriteTime;
    return k;
}

static CM_KEY *cm_find_subkey(CM_KEY *parent, const char *name)
{
    for (PLIST_ENTRY e = parent->SubkeyHead.Flink; e != &parent->SubkeyHead;
         e = e->Flink) {
        CM_KEY *k = CONTAINING_RECORD(e, CM_KEY, SubkeyLink);
        if (ci_eq(k->Name, name))
            return k;
    }
    return NULL;
}

/* Walk a (possibly multi-component, '\'-separated) path from `start`, creating
 * missing keys when `create` is set. Empty components are skipped, so a leading
 * '\' and the absolute "\Registry\..." form both work. */
static CM_KEY *cm_walk(CM_KEY *start, const char *path, BOOLEAN create,
                       BOOLEAN *was_created)
{
    CM_KEY *cur = start;
    const char *p = path;
    if (was_created)
        *was_created = FALSE;

    while (*p) {
        while (*p == '\\' || *p == '/')
            p++;
        if (!*p)
            break;

        char comp[64];
        int n = 0;
        while (*p && *p != '\\' && *p != '/' && n < (int)sizeof(comp) - 1)
            comp[n++] = *p++;
        comp[n] = 0;
        while (*p && *p != '\\' && *p != '/') /* skip an over-long component tail */
            p++;

        CM_KEY *child = cm_find_subkey(cur, comp);
        if (!child) {
            if (!create)
                return NULL;
            child = cm_alloc_key(comp, cur);
            if (!child)
                return NULL;
            if (was_created)
                *was_created = TRUE;
        }
        cur = child;
    }
    return cur;
}

static CM_VALUE *cm_find_value(CM_KEY *k, const char *name)
{
    for (PLIST_ENTRY e = k->ValueHead.Flink; e != &k->ValueHead; e = e->Flink) {
        CM_VALUE *v = CONTAINING_RECORD(e, CM_VALUE, Link);
        if (ci_eq(v->Name, name))
            return v;
    }
    return NULL;
}

static NTSTATUS cm_set_value(CM_KEY *k, const char *name, UINT32 type,
                             const void *data, UINT32 size)
{
    UINT8 *copy = NULL;
    if (size) {
        copy = ExAllocatePoolWithTag(NonPagedPool, size, 'laVC');
        if (!copy)
            return STATUS_NO_MEMORY;
        memcpy(copy, data, size);
    }

    CM_VALUE *v = cm_find_value(k, name);
    if (v) {
        if (v->Data)
            ExFreePool(v->Data);
    } else {
        v = ExAllocatePoolWithTag(NonPagedPool, sizeof(CM_VALUE), 'laVC');
        if (!v) {
            if (copy)
                ExFreePool(copy);
            return STATUS_NO_MEMORY;
        }
        memset(v, 0, sizeof(*v));
        SIZE_T i = 0;
        for (; name[i] && i < sizeof(v->Name) - 1; i++)
            v->Name[i] = name[i];
        v->Name[i] = 0;
        InsertTailList(&k->ValueHead, &v->Link);
    }
    v->Type = type;
    v->Size = size;
    v->Data = copy;
    k->LastWriteTime = KeGetTickCount() * 100000ULL;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* Key objects / handles                                              */
/* ------------------------------------------------------------------ */

static void CmpKeyDelete(POBJECT object)
{
    CM_KEY *key = ((CM_KEY_OBJECT *)object)->Key;
    if (--key->OpenObjects == 0 && key->Deleted) {
        while (!IsListEmpty(&key->ValueHead)) {
            CM_VALUE *value = CONTAINING_RECORD(RemoveHeadList(&key->ValueHead),
                                                CM_VALUE, Link);
            if (value->Data) ExFreePool(value->Data);
            ExFreePool(value);
        }
        ExFreePool(key);
    }
}

static UINT64 cm_make_handle(CM_KEY *k)
{
    POBJECT obj;
    if (!NT_SUCCESS(ObCreateObject(g_key_type, sizeof(CM_KEY_OBJECT), &obj)))
        return 0;
    ((CM_KEY_OBJECT *)obj)->Key = k;
    k->OpenObjects++;

    HANDLE h;
    NTSTATUS st = ObCreateHandle(obj, GENERIC_ALL, &h);
    ObDereferenceObject(obj); /* the handle keeps the object alive */
    if (!NT_SUCCESS(st))
        return 0;
    return (UINT64)(ULONG_PTR)h;
}

/* Resolve a key handle to its CM_KEY. Handle 0 means the root (so absolute
 * paths can be opened without first opening a root key). */
static CM_KEY *cm_key_from_handle(UINT64 handle)
{
    if (handle == 0)
        return g_cm_root;
    POBJECT obj;
    if (!NT_SUCCESS(ObReferenceObjectByHandle((HANDLE)(ULONG_PTR)handle, 0,
                                              g_key_type, &obj)))
        return NULL;
    CM_KEY *k = ((CM_KEY_OBJECT *)obj)->Key;
    if (k->Deleted) k = NULL;
    ObDereferenceObject(obj);
    return k;
}

/* ------------------------------------------------------------------ */
/* Nt* services                                                       */
/* ------------------------------------------------------------------ */

/* Resolve OBJECT_ATTRIBUTES (RootDirectory + captured name) to a target key.
 * Returns STATUS on failure; on success writes *out. */
static NTSTATUS cm_resolve_oa(POBJECT_ATTRIBUTES oa, BOOLEAN create,
                              CM_KEY **out, BOOLEAN *was_created)
{
    if (!MmProbeForRead((UINT64)oa, sizeof(OBJECT_ATTRIBUTES)))
        return STATUS_ACCESS_VIOLATION;

    /* RootDirectory (a key handle) anchors a relative name; NULL means the
     * name is absolute from the registry root. */
    CM_KEY *parent = cm_key_from_handle((UINT64)oa->RootDirectory);
    if (!parent)
        return STATUS_INVALID_HANDLE;

    /* ADVAPI supplies up to 255 UTF-16 units including the root path. */
    char name[3 * 255 + 1];
    if (!MmCaptureUnicodeName((UINT64)oa->ObjectName, name, sizeof(name)))
        return STATUS_ACCESS_VIOLATION;

    CM_KEY *k = cm_walk(parent, name, create, was_created);
    if (!k) {
        if (create) KeLog("[cm]   failed to create key %s\n", name);
        else KeTrace("[cm]   key (open) %s not found\n", name);
        return create ? STATUS_NO_MEMORY : STATUS_OBJECT_NAME_NOT_FOUND;
    }
    *out = k;
    return STATUS_SUCCESS;
}

/* NtCreateKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, TitleIndex, Class,
 *             CreateOptions, PULONG Disposition). */
UINT64 NtCreateKey(UINT64 *a)
{
    PHANDLE out_handle = (PHANDLE)a[0];
    UINT32 *disp = (UINT32 *)a[6];
    if (!MmProbeForWrite((UINT64)out_handle, sizeof(HANDLE)))
        return (UINT64)STATUS_ACCESS_VIOLATION;

    CM_KEY *k;
    BOOLEAN was_created = FALSE;
    NTSTATUS st = cm_resolve_oa((POBJECT_ATTRIBUTES)a[2], TRUE, &k,
                                &was_created);
    if (!NT_SUCCESS(st))
        return (UINT64)st;

    UINT64 h = cm_make_handle(k);
    *out_handle = (HANDLE)(ULONG_PTR)h;
    if (disp && MmProbeForWrite((UINT64)disp, sizeof(UINT32)))
        *disp = was_created ? 1 : 2; /* REG_CREATED_NEW_KEY / OPENED_EXISTING */
    return (UINT64)STATUS_SUCCESS;
}

/* NtOpenKey(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES). */
UINT64 NtOpenKey(UINT64 *a)
{
    PHANDLE out_handle = (PHANDLE)a[0];
    if (!MmProbeForWrite((UINT64)out_handle, sizeof(HANDLE)))
        return (UINT64)STATUS_ACCESS_VIOLATION;

    CM_KEY *k;
    NTSTATUS st = cm_resolve_oa((POBJECT_ATTRIBUTES)a[2], FALSE, &k, NULL);
    if (!NT_SUCCESS(st))
        return (UINT64)st;

    UINT64 h = cm_make_handle(k);
    *out_handle = (HANDLE)(ULONG_PTR)h;
    return (UINT64)STATUS_SUCCESS;
}

/* NtDeleteKey removes a leaf from the live tree. Existing handles hold its
 * storage until their final close, but cannot resolve the deleted key. */
UINT64 NtDeleteKey(UINT64 *a)
{
    POBJECT object;
    NTSTATUS st = ObReferenceObjectByHandle((HANDLE)a[0], 0, g_key_type,
                                            &object);
    if (!NT_SUCCESS(st)) return (UINT64)st;
    CM_KEY *key = ((CM_KEY_OBJECT *)object)->Key;
    if (key->Deleted || !key->Parent) {
        st = STATUS_INVALID_HANDLE;
    } else if (!IsListEmpty(&key->SubkeyHead)) {
        st = STATUS_CANNOT_DELETE;
    } else {
        RemoveEntryList(&key->SubkeyLink);
        key->Parent->LastWriteTime = KeGetTickCount() * 100000ULL;
        key->Deleted = TRUE;
        st = STATUS_SUCCESS;
    }
    ObDereferenceObject(object);
    return (UINT64)st;
}

UINT64 NtDeleteValueKey(UINT64 *a)
{
    CM_KEY *key = cm_key_from_handle(a[0]);
    if (!key) return (UINT64)STATUS_INVALID_HANDLE;
    char name[64];
    if (!MmCaptureUnicodeName(a[1], name, sizeof(name)))
        return (UINT64)STATUS_ACCESS_VIOLATION;
    CM_VALUE *value = cm_find_value(key, name);
    if (!value) return (UINT64)STATUS_OBJECT_NAME_NOT_FOUND;
    RemoveEntryList(&value->Link);
    key->LastWriteTime = KeGetTickCount() * 100000ULL;
    if (value->Data) ExFreePool(value->Data);
    ExFreePool(value);
    return (UINT64)STATUS_SUCCESS;
}

static NTSTATUS cm_prepare_query(UINT64 output, ULONG capacity,
                                 UINT64 length_address, ULONG required)
{
    ULONG *length = (ULONG *)length_address;
    if (!MmProbeForWrite(length_address, sizeof(*length)))
        return STATUS_ACCESS_VIOLATION;
    *length = required;
    if (capacity < required) return STATUS_BUFFER_TOO_SMALL;
    if (!MmProbeForWrite(output, required)) return STATUS_ACCESS_VIOLATION;
    return STATUS_SUCCESS;
}

/* Rename the node in place so handles and descendants stay attached. */
UINT64 NtRenameKey(UINT64 *a)
{
    char name[sizeof(((CM_KEY *)0)->Name)];
    if (!MmCaptureUnicodeName(a[1], name, sizeof(name)))
        return (UINT64)STATUS_OBJECT_NAME_INVALID;
    if (!name[0]) return (UINT64)STATUS_OBJECT_NAME_INVALID;
    for (const char *p = name; *p; ++p)
        if (*p == '\\' || *p == '/') return (UINT64)STATUS_OBJECT_NAME_INVALID;

    UINT64 flags = KiIrqSave();
    CM_KEY *key = a[0] ? cm_key_from_handle(a[0]) : NULL;
    NTSTATUS status = STATUS_SUCCESS;
    if (!key) {
        status = STATUS_INVALID_HANDLE;
    } else if (!key->Parent || !key->Parent->Parent ||
               key->Parent->Parent == g_cm_root) {
        status = STATUS_ACCESS_DENIED; /* The registry roots have fixed names. */
    } else {
        CM_KEY *existing = cm_find_subkey(key->Parent, name);
        if (existing && existing != key) {
            status = STATUS_OBJECT_NAME_COLLISION;
        } else {
            memcpy(key->Name, name, strlen(name) + 1);
            key->LastWriteTime = KeGetTickCount() * 100000ULL;
            key->Parent->LastWriteTime = key->LastWriteTime;
        }
    }
    KiIrqRestore(flags);
    return (UINT64)status;
}

/* KeyBasicInformation: LastWriteTime, TitleIndex, NameLength, Name. */
UINT64 NtEnumerateKey(UINT64 *a)
{
    CM_KEY *key = cm_key_from_handle(a[0]);
    if (!key) return (UINT64)STATUS_INVALID_HANDLE;
    if (a[2] != 0) return (UINT64)STATUS_INVALID_INFO_CLASS;
    PLIST_ENTRY link = key->SubkeyHead.Flink;
    for (ULONG i = 0; i < (ULONG)a[1] && link != &key->SubkeyHead; i++)
        link = link->Flink;
    if (link == &key->SubkeyHead) return (UINT64)STATUS_NO_MORE_ENTRIES;
    CM_KEY *child = CONTAINING_RECORD(link, CM_KEY, SubkeyLink);
    ULONG chars = (ULONG)strlen(child->Name);
    ULONG needed = 16 + chars * sizeof(UINT16);
    NTSTATUS st = cm_prepare_query(a[3], (ULONG)a[4], a[5], needed);
    if (!NT_SUCCESS(st)) return (UINT64)st;
    UINT8 *out = (UINT8 *)a[3];
    memset(out, 0, 16);
    *(ULONG *)(out + 12) = chars * sizeof(UINT16);
    UINT16 *name = (UINT16 *)(out + 16);
    for (ULONG i = 0; i < chars; i++) name[i] = (BYTE)child->Name[i];
    return (UINT64)STATUS_SUCCESS;
}

/* KeyValueFullInformation: title/type/data offset/data length/name length,
 * followed by UTF-16 name and four-byte-aligned value bytes. */
UINT64 NtEnumerateValueKey(UINT64 *a)
{
    CM_KEY *key = cm_key_from_handle(a[0]);
    if (!key) return (UINT64)STATUS_INVALID_HANDLE;
    if (a[2] != 1) return (UINT64)STATUS_INVALID_INFO_CLASS;
    PLIST_ENTRY link = key->ValueHead.Flink;
    for (ULONG i = 0; i < (ULONG)a[1] && link != &key->ValueHead; i++)
        link = link->Flink;
    if (link == &key->ValueHead) return (UINT64)STATUS_NO_MORE_ENTRIES;
    CM_VALUE *value = CONTAINING_RECORD(link, CM_VALUE, Link);
    ULONG chars = (ULONG)strlen(value->Name);
    ULONG data_offset = (20 + chars * sizeof(UINT16) + 3) & ~3u;
    if (value->Size > 0xffffffffu - data_offset)
        return (UINT64)STATUS_INTEGER_OVERFLOW;
    ULONG needed = data_offset + value->Size;
    NTSTATUS st = cm_prepare_query(a[3], (ULONG)a[4], a[5], needed);
    if (!NT_SUCCESS(st)) return (UINT64)st;
    UINT8 *out = (UINT8 *)a[3];
    memset(out, 0, data_offset);
    *(ULONG *)(out + 4) = value->Type;
    *(ULONG *)(out + 8) = data_offset;
    *(ULONG *)(out + 12) = value->Size;
    *(ULONG *)(out + 16) = chars * sizeof(UINT16);
    UINT16 *name = (UINT16 *)(out + 20);
    for (ULONG i = 0; i < chars; i++) name[i] = (BYTE)value->Name[i];
    if (value->Size) memcpy(out + data_offset, value->Data, value->Size);
    return (UINT64)STATUS_SUCCESS;
}

/* KeyFullInformation reports counts and maxima in bytes, as NtQueryKey does. */
UINT64 NtQueryKey(UINT64 *a)
{
    CM_KEY *key = cm_key_from_handle(a[0]);
    if (!key) return (UINT64)STATUS_INVALID_HANDLE;
    if (a[1] != 2) return (UINT64)STATUS_INVALID_INFO_CLASS;
    const ULONG needed = 44;
    NTSTATUS st = cm_prepare_query(a[2], (ULONG)a[3], a[4], needed);
    if (!NT_SUCCESS(st)) return (UINT64)st;
    UINT8 *out = (UINT8 *)a[2];
    memset(out, 0, needed);
    memcpy(out, &key->LastWriteTime, sizeof(key->LastWriteTime));
    *(ULONG *)(out + 12) = needed; /* empty class at end of fixed header */
    for (PLIST_ENTRY link = key->SubkeyHead.Flink;
         link != &key->SubkeyHead; link = link->Flink) {
        CM_KEY *child = CONTAINING_RECORD(link, CM_KEY, SubkeyLink);
        ULONG bytes = (ULONG)strlen(child->Name) * sizeof(UINT16);
        ++*(ULONG *)(out + 20);
        if (bytes > *(ULONG *)(out + 24)) *(ULONG *)(out + 24) = bytes;
    }
    for (PLIST_ENTRY link = key->ValueHead.Flink;
         link != &key->ValueHead; link = link->Flink) {
        CM_VALUE *value = CONTAINING_RECORD(link, CM_VALUE, Link);
        ULONG bytes = (ULONG)strlen(value->Name) * sizeof(UINT16);
        ++*(ULONG *)(out + 32);
        if (bytes > *(ULONG *)(out + 36)) *(ULONG *)(out + 36) = bytes;
        if (value->Size > *(ULONG *)(out + 40))
            *(ULONG *)(out + 40) = value->Size;
    }
    return (UINT64)STATUS_SUCCESS;
}

/* NtSetValueKey(HANDLE, PUNICODE_STRING ValueName, TitleIndex, Type, Data,
 *               DataSize). */
UINT64 NtSetValueKey(UINT64 *a)
{
    CM_KEY *k = cm_key_from_handle(a[0]);
    if (!k)
        return (UINT64)STATUS_INVALID_HANDLE;

    char vname[64];
    if (!MmCaptureUnicodeName(a[1], vname, sizeof(vname)))
        return (UINT64)STATUS_ACCESS_VIOLATION;

    UINT32 type = (UINT32)a[3];
    UINT64 data = a[4];
    UINT32 size = (UINT32)a[5];
    if (size && !MmProbeForRead(data, size))
        return (UINT64)STATUS_ACCESS_VIOLATION;

    NTSTATUS st = cm_set_value(k, vname, type, (const void *)data, size);
    KeLog("[cm]   NtSetValueKey('%s', type=%u, %u bytes) -> 0x%08x\n",
          vname, (unsigned)type, (unsigned)size, (unsigned)st);
    return (UINT64)st;
}

/* NtQueryValueKey(HANDLE, PUNICODE_STRING ValueName, InfoClass, Info, Length,
 *                 PULONG ResultLength) - returns KEY_VALUE_PARTIAL_INFORMATION. */
UINT64 NtQueryValueKey(UINT64 *a)
{
    CM_KEY *k = cm_key_from_handle(a[0]);
    if (!k)
        return (UINT64)STATUS_INVALID_HANDLE;

    char vname[64];
    if (!MmCaptureUnicodeName(a[1], vname, sizeof(vname)))
        return (UINT64)STATUS_ACCESS_VIOLATION;

    UINT64 info = a[3];
    UINT32 length = (UINT32)a[4];
    UINT32 *result_len = (UINT32 *)a[5];

    CM_VALUE *v = cm_find_value(k, vname);
    if (!v)
        return (UINT64)STATUS_OBJECT_NAME_NOT_FOUND;

    UINT32 needed = (UINT32)(sizeof(KEY_VALUE_PARTIAL_INFORMATION) - 1 + v->Size);
    if (result_len && MmProbeForWrite((UINT64)result_len, sizeof(UINT32)))
        *result_len = needed;

    if (info == 0 || length < needed) {
        if (!info || length < sizeof(KEY_VALUE_PARTIAL_INFORMATION) - 1)
            return (UINT64)STATUS_BUFFER_TOO_SMALL;
    }
    if (!MmProbeForWrite(info, length))
        return (UINT64)STATUS_ACCESS_VIOLATION;

    KEY_VALUE_PARTIAL_INFORMATION *kvpi = (KEY_VALUE_PARTIAL_INFORMATION *)info;
    kvpi->TitleIndex = 0;
    kvpi->Type = v->Type;
    kvpi->DataLength = v->Size;
    UINT32 avail = length - (UINT32)(sizeof(KEY_VALUE_PARTIAL_INFORMATION) - 1);
    UINT32 copy = (avail < v->Size) ? avail : v->Size;
    memcpy(kvpi->Data, v->Data, copy);

    return (UINT64)STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* Initialization                                                     */
/* ------------------------------------------------------------------ */

/* Publish the same display source and monitor keys that USER enumerates.
 * There is no installed user-mode graphics driver on the boot framebuffer. */
static void CmInitializeDisplay(void)
{
    static const UINT16 path[] = u"" SV_VIDEO_KEY;
    static const UINT16 description[] = u"" SV_FRAMEBUFFER_DESCRIPTION;
    static const UINT16 monitor_name[] = u"" SV_MONITOR_DESCRIPTION;
    CM_KEY *adapter = cm_walk(g_cm_root, SV_VIDEO_KEY, TRUE, NULL);
    CM_KEY *monitor = cm_walk(g_cm_root, SV_MONITOR_KEY, TRUE, NULL);
    CM_KEY *map = cm_walk(g_cm_root, "\\Registry\\Machine\\HARDWARE\\DEVICEMAP\\VIDEO", TRUE, NULL);
    if (adapter) {
        cm_set_value(adapter, "DriverDesc", REG_SZ, description, sizeof(description));
        if (map) cm_set_value(map, "\\Device\\Video0", REG_SZ, path, sizeof(path));
    }
    if (monitor) cm_set_value(monitor, "DriverDesc", REG_SZ, monitor_name, sizeof(monitor_name));
}

void CmInitialize(void)
{
    g_key_type = ObCreateObjectType("Key", CmpKeyDelete);

    /* Anonymous super-root whose child "Registry" anchors absolute paths. */
    g_cm_root = cm_alloc_key("", NULL);

    /* Build \Registry\Machine\Software\SVINDOWS with a couple of preset values. */
    CM_KEY *svindows = cm_walk(g_cm_root, "\\Registry\\Machine\\Software\\SVINDOWS", TRUE, NULL);
    if (svindows) {
        cm_set_value(svindows, "Version", REG_SZ, "0.6.0", 6);
        UINT32 build = 600;
        cm_set_value(svindows, "BuildNumber", REG_DWORD, &build, sizeof(build));
    }
    CmInitializeDisplay();
    CM_KEY *uxsms = cm_walk(g_cm_root,
        "\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\UxSms", TRUE, NULL);
    if (uxsms) {
        static const UINT16 image[] = u"C:\\WINDOWS7\\UXSMS.EXE";
        UINT32 type = 0x10, start = 3; /* Own process, demand start at desktop creation. */
        cm_set_value(uxsms, "Type", REG_DWORD, &type, sizeof(type));
        cm_set_value(uxsms, "Start", REG_DWORD, &start, sizeof(start));
        cm_set_value(uxsms, "ImagePath", REG_SZ, image, sizeof(image));
    }
    /* Seed the standard per-user Software branch. Win32 applications expect
     * HKCU\\Software to exist even when their own settings do not. */
    cm_walk(g_cm_root, "\\Registry\\User\\Software", TRUE, NULL);

    /* Windows 7 Paint persists Ribbon state as the QatItems REG_SZ value
     * under HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Applets\\Paint\\Ribbon.
     * Its first-run default is an expanded Ribbon. Seed the same framework
     * settings stream so the native UIRibbon implementation restores that
     * state on a clean Svindows registry, instead of starting minimized. */
    static const UINT16 paint_ribbon_qat[] =
        u"<siq:customUI xmlns:siq=\"http://schemas.microsoft.com/windows/2009/ribbon/qat\">"
        u"<siq:ribbon minimized=\"false\"><siq:qat position=\"0\"><siq:sharedControls>"
        u"<siq:control idQ=\"siq:20002\" visible=\"false\" argument=\"0\"/>"
        u"<siq:control idQ=\"siq:20003\" visible=\"false\" argument=\"0\"/>"
        u"<siq:control idQ=\"siq:20004\" visible=\"true\" argument=\"0\"/>"
        u"<siq:control idQ=\"siq:20014\" visible=\"false\" argument=\"0\"/>"
        u"<siq:control idQ=\"siq:20017\" visible=\"false\" argument=\"0\"/>"
        u"<siq:control idQ=\"siq:20019\" visible=\"false\" argument=\"0\"/>"
        u"<siq:control idQ=\"siq:31001\" visible=\"true\" argument=\"0\"/>"
        u"<siq:control idQ=\"siq:31002\" visible=\"true\" argument=\"0\"/>"
        u"</siq:sharedControls></siq:qat></siq:ribbon></siq:customUI>";
    CM_KEY *paint_ribbon = cm_walk(g_cm_root,
        "\\Registry\\User\\Software\\Microsoft\\Windows\\CurrentVersion\\Applets\\Paint\\Ribbon",
        TRUE, NULL);
    if (paint_ribbon)
        cm_set_value(paint_ribbon, "QatItems", REG_SZ, paint_ribbon_qat,
                     sizeof(paint_ribbon_qat));

    static const char *const ribbon_classes[] = {
        "{926749FA-2615-4987-8845-C33E65F2B957}",
        "{0F7434B6-59B6-4250-999E-D168D6AE4293}",
        "{32665929-D77E-4AB5-8C08-FBF409B8A233}",
    };
    static const UINT16 ribbon_server[] = u"C:\\Windows\\System32\\UIRibbon.dll";
    /* The Windows Ribbon framework queries Microsoft Active Accessibility
     * while constructing its host controls. Keep the system-provided class
     * registered so CoCreateInstance can reach the staged oleacc.dll. */
    static const char *const accessibility_classes[] = {
        "{B5F8350B-0548-48B1-A6EE-88BD00B4A5E7}",
    };
    static const UINT16 accessibility_server[] = u"C:\\Windows\\System32\\oleacc.dll";
    CM_KEY *classes = cm_walk(g_cm_root,
        "\\Registry\\Machine\\Software\\Classes\\CLSID", TRUE, NULL);
    if (classes) {
        /* ExplorerFrame supplies the rebar band site, menu and folder launcher. */
        static const char *const band_classes[] = {
            "{AE054212-3535-4430-83ED-D501AA6680E6}", /* NamespaceTreeControl */
            "{056440FD-8568-48E7-A632-72157243B55B}", /* Docking window frame */
            "{C4EC38BD-4E9E-4B5E-935A-D1BFF237D980}",
            "{6D8BB3D3-9D87-4A91-AB56-4F30CFFEFE9F}",
            "{1F849CCE-2546-4B9F-B03E-4004781BDC40}",
            "{93A56381-E0CD-485A-B60E-67819E12F81B}", /* Explorer host */
            "{AB0B37EC-56F6-4A0E-A8FD-7A8BF7C2DA96}", /* Explorer host factory */
            "{ECD4FC4D-521C-11D0-B792-00A0C90312E1}",
            "{ECD4FC4E-521C-11D0-B792-00A0C90312E1}",
        };
        static const char *const shell_classes[] = {
            "{A2A9545D-A0C2-42B4-9708-A0B2BADD77C8}", /* StartMenuPin */
            "{90AA3A4E-1CBA-4233-B8BB-535773D48449}", /* TaskbandPin */
            "{660B90C8-73A9-4B58-8CAE-355B7F55341B}", /* StartMenuCache */
            "{603D3800-BD81-11D0-A3A5-00C04FD706EC}", /* ShellTaskScheduler */
            "{104846AB-42B1-4E38-A80D-136F78C3F258}", /* BrowserProgressAggregator */
            "{BDE9EE7C-329F-4FCF-BA7A-F8C6E9B4579D}", /* Shell view frame */
            "{C206F324-BB45-4765-93FF-3BCA7306FF2E}", /* Common layout definition */
        };
        static const UINT16 shell_server[] = u"C:\\Windows\\System32\\shell32.dll";
        static const UINT16 band_server[] = u"C:\\Windows7\\ExplorerFrame.dll";
        static const UINT16 apartment[] = u"Apartment";
        for (SIZE_T i = 0; i < sizeof(shell_classes) / sizeof(*shell_classes); ++i) {
            CM_KEY *clsid = cm_walk(classes, shell_classes[i], TRUE, NULL);
            CM_KEY *server = clsid ? cm_walk(clsid, "InprocServer32", TRUE, NULL) : NULL;
            if (!server) continue;
            cm_set_value(server, "", REG_SZ, shell_server, sizeof(shell_server));
            cm_set_value(server, "ThreadingModel", REG_SZ, apartment, sizeof(apartment));
        }
        for (SIZE_T i = 0; i < sizeof(band_classes) / sizeof(band_classes[0]); ++i) {
            CM_KEY *clsid = cm_walk(classes, band_classes[i], TRUE, NULL);
            if (!clsid) continue;
            CM_KEY *band = cm_walk(clsid, "InprocServer32", TRUE, NULL);
            if (!band) continue;
            cm_set_value(band, "", REG_SZ, band_server, sizeof(band_server));
            cm_set_value(band, "ThreadingModel", REG_SZ, apartment, sizeof(apartment));
        }
        for (SIZE_T i = 0; i < sizeof(ribbon_classes) / sizeof(ribbon_classes[0]); ++i) {
            CM_KEY *clsid = cm_walk(classes, ribbon_classes[i], TRUE, NULL);
            if (!clsid)
                continue;
            CM_KEY *inproc = cm_walk(clsid, "InprocServer32", TRUE, NULL);
            if (inproc)
                cm_set_value(inproc, "", REG_SZ, ribbon_server, sizeof(ribbon_server));
        }
        for (SIZE_T i = 0; i < sizeof(accessibility_classes) /
                                sizeof(accessibility_classes[0]); ++i) {
            CM_KEY *clsid = cm_walk(classes, accessibility_classes[i], TRUE, NULL);
            if (!clsid)
                continue;
            CM_KEY *inproc = cm_walk(clsid, "InprocServer32", TRUE, NULL);
            if (inproc)
                cm_set_value(inproc, "", REG_SZ, accessibility_server,
                             sizeof(accessibility_server));
        }
    }

    KeLog("[cm]   registry ready: Key type + \\Registry hive\n");
}
