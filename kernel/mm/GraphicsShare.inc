/* Non-secure KMT resources may export a complete, writable section view.
 * Keep a section reference independent of the creator's mapping. Never
 * expose adjacent pages of partial views, private VADs or file mappings. */
typedef struct {
    MM_SECTION *Section;
    UINT32 Share, Bytes;
    UINT8 Runtime[];
} MM_GRAPHICS_SHARE;
typedef struct {
    HANDLE Lease, Section;
    UINT32 Share, Bytes;
} MM_GRAPHICS_RESULT;
static MM_GRAPHICS_SHARE *graphics_shares[256];
static KSPIN_LOCK graphics_share_lock;
static UINT32 graphics_serial;
static POBJECT_TYPE graphics_share_type;

static void MiDeleteGraphicsShare(POBJECT object)
{
    MM_GRAPHICS_SHARE *share = object;
    if (share->Section) ObDereferenceObject(share->Section);
}

static void MiCloseGraphicsShare(POBJECT object)
{
    MM_GRAPHICS_SHARE *share = object;
    KIRQL irql;
    KeAcquireSpinLock(&graphics_share_lock,&irql);
    if (!ObHeaderFromObject(object)->HandleCount &&
        graphics_shares[share->Share & 255] == share)
        graphics_shares[share->Share & 255] = NULL;
    KeReleaseSpinLock(&graphics_share_lock,irql);
}

/* Publish, query, or open. Querying metadata does not create any handles. */
static UINT64 SvNtGdiShareSection(UINT64 *a)
{
    UINT32 op = (UINT32)a[0], id = (UINT32)a[1], bytes = (UINT32)a[3];
    MM_GRAPHICS_RESULT *out = (void *)a[4];
    if (op > 2) return STATUS_INVALID_PARAMETER;
    if (!MmProbeForWrite((UINT64)out,sizeof(*out))) return STATUS_ACCESS_VIOLATION;
    MM_GRAPHICS_RESULT result = {0};
    MM_GRAPHICS_SHARE *share = NULL;
    NTSTATUS status;
    KIRQL irql;
    if (!op) {
        if (bytes > 65536) return STATUS_INVALID_PARAMETER;
        if (bytes && !MmProbeForRead(a[2],bytes)) return STATUS_ACCESS_VIOLATION;
        PKPROCESS process = KeGetCurrentThread()->Process;
        PMM_PROCESS_REGION region = MiFindRegion(process,a[1],1);
        if (!region || !region->Section || region->Base != a[1] ||
            region->SectionOffset || region->Protect != PAGE_READWRITE)
            return STATUS_NOT_SUPPORTED;
        MM_SECTION *section = region->Section;
        if (section->Size != region->ReserveSize || section->Protection != PAGE_READWRITE)
            return STATUS_NOT_SUPPORTED;
        ObReferenceObject(section);
        POBJECT object;
        status = ObCreateObject(graphics_share_type,sizeof(*share)+bytes,&object);
        if (!NT_SUCCESS(status)) { ObDereferenceObject(section); return status; }
        share = object;
        share->Section = section;
        share->Bytes = bytes;
        if (bytes) memcpy(share->Runtime,(void *)a[2],bytes);
        status = ObCreateHandle(share,GENERIC_ALL,&result.Lease);
        if (!NT_SUCCESS(status)) goto done;
        KeAcquireSpinLock(&graphics_share_lock,&irql);
        for (UINT32 i=0; i<256; ++i) {
            if (graphics_shares[i]) continue;
            share->Share = 0x40000000u | ((++graphics_serial << 8) & 0x0fffff00u) | i;
            graphics_shares[i] = share;
            break;
        }
        KeReleaseSpinLock(&graphics_share_lock,irql);
        if (!share->Share) { status = STATUS_INSUFFICIENT_RESOURCES; goto done; }
    } else {
        KeAcquireSpinLock(&graphics_share_lock,&irql);
        share = graphics_shares[id & 255];
        if (share && share->Share == id && ObHeaderFromObject(share)->HandleCount) {
            ObReferenceObject(share);
            status = op == 2 ? ObCreateHandle(share,GENERIC_ALL,&result.Lease) : STATUS_SUCCESS;
        } else {
            share = NULL;
            status = STATUS_INVALID_HANDLE;
        }
        KeReleaseSpinLock(&graphics_share_lock,irql);
        if (!share) return status;
        if (!NT_SUCCESS(status)) goto done;
        if ((op == 2 || a[2]) && bytes < share->Bytes) {
            status = STATUS_BUFFER_TOO_SMALL;
            goto done;
        }
        if (share->Bytes && (op == 2 || a[2])) {
            if (!MmProbeForWrite(a[2],share->Bytes)) { status = STATUS_ACCESS_VIOLATION; goto done; }
            memcpy((void *)a[2],share->Runtime,share->Bytes);
        }
        if (op == 2)
            status = ObCreateHandle(share->Section,SECTION_MAP_READ_LOCAL|SECTION_MAP_WRITE_LOCAL,
                                    &result.Section);
    }
done:
    if (NT_SUCCESS(status)) {
        result.Bytes = share->Bytes;
        result.Share = share->Share;
        *out = result;
    } else if (result.Lease) ObCloseHandle(result.Lease);
    ObDereferenceObject(share);
    return status;
}

void MmInitializeGraphicsShares(void)
{
    graphics_share_type = ObCreateObjectType("GraphicsResource", MiDeleteGraphicsShare);
    if (!graphics_share_type) KeBugCheck(KE_PHASE0_INITIALIZATION_FAILED,"graphics resource type");
    graphics_share_type->LastHandleClosed = MiCloseGraphicsShare;
}
