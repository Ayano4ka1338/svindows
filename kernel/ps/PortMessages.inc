/* Native x64 PORT_MESSAGE, followed by inline data. No user address is
 * retained in a queued message. DataInfoOffset requires mapped views, which
 * the inline transport does not implement. */
typedef struct {
    UINT16 DataLength, TotalLength, Type, DataInfoOffset;
    UINT64 Process, Thread;
    UINT32 Id, Padding;
    UINT64 ViewSize;
} LPC_HEADER;
_Static_assert(sizeof(LPC_HEADER) == 40, "PORT_MESSAGE");

#define LPC_CONNECTION_REQUEST 10
#define LPC_REFUSED ((NTSTATUS)0xc0000041)
#define LPC_REQUEST 1
#define LPC_REPLY 2
#define LPC_DATAGRAM 3
#define LPC_DISCONNECTED ((NTSTATUS)0xc0000037)
#define LPC_REPLY_MISMATCH ((NTSTATUS)0xc000021f)
#define LPC_TOO_LONG ((NTSTATUS)0xc000002f)

typedef struct _LPC_PACKET {
    struct _LPC_PACKET *Next;
    struct _LPC_PACKET *AcceptNext;
    PS_WAITABLE_PORT *Listener, *Client;
    ULONG ReceiverPid, ConnectionId;
    UINT64 Context;
    KEVENT Completion;
    NTSTATUS Status;
    UINT32 Charge;
    LPC_HEADER Header;
    BYTE Data[];
} LPC_PACKET;

static ULONG lpc_next_id;

/* NtAcceptConnectPort receives a captured message rather than a listener
 * handle. Only the process which received the request may accept it. */
static LPC_PACKET *lpc_accepts;

static void LpcUnlinkAccept(LPC_PACKET *packet)
{
    for (LPC_PACKET **it = &lpc_accepts; *it; it = &(*it)->AcceptNext) {
        if (*it != packet) continue;
        *it = packet->AcceptNext;
        break;
    }
}

static void LpcDeletePort(POBJECT object)
{
    PS_WAITABLE_PORT *port = object;
    if (port->Listener) ObDereferenceObject(port->Listener);
}

/* Both peer pointers are weak, protected by the same UP interrupt guard as
 * the queues. Endpoint references keep the listener alive, never vice versa. */
static void LpcDisconnectQueue(PS_WAITABLE_PORT *port, LPC_PACKET **head,
                               UINT32 id, BOOLEAN queued)
{
    LPC_PACKET *last = NULL;
    for (LPC_PACKET **it = head; *it;) {
        LPC_PACKET *p = *it;
        if (p->ConnectionId != id) {
            last = p;
            it = &p->Next;
            continue;
        }
        *it = p->Next;
        port->Used -= p->Charge;
        if (p->Header.Type == LPC_DATAGRAM) ExFreePool(p);
        else {
            p->Status = LPC_DISCONNECTED;
            KeSetEvent(&p->Completion);
        }
    }
    if (queued) {
        port->Tail = last;
        if (!last && !port->Closed) KeResetEvent(&port->Ready);
    }
}

/* Accepted connections stay pending until completion. Closing either
 * handle during the handshake must still wake the connecting thread. */
static void LpcRemoveHandshake(LPC_PACKET *packet)
{
    PS_WAITABLE_PORT *listener = packet->Listener;
    LPC_PACKET **it = &listener->Pending;
    while (*it != packet) it = &(*it)->Next;
    *it = packet->Next;
    listener->Used -= packet->Charge;
}

static void LpcClosePort(POBJECT object)
{
    PS_WAITABLE_PORT *port = object;
    UINT64 irq = KiIrqSave();
    port->Closed = TRUE;
    if (port->Peer) {
        PS_WAITABLE_PORT *peer = port->Peer;
        peer->Peer = port->Peer = NULL;
        peer->Closed = TRUE;
        KeSetEvent(&peer->Ready);
        if (port->Handshake) {
            LPC_PACKET *p = port->Handshake;
            LpcRemoveHandshake(p);
            port->Handshake = peer->Handshake = NULL;
            p->Status = LPC_DISCONNECTED;
            KeSetEvent(&p->Completion);
        }
        PS_WAITABLE_PORT *listener = port->Listener;
        LpcDisconnectQueue(listener, &listener->Head, port->ConnectionId, TRUE);
        LpcDisconnectQueue(listener, &listener->Pending, port->ConnectionId, FALSE);
    }
    LPC_PACKET *packet = port->Head;
    if (port->Tail) port->Tail->Next = port->Pending;
    else packet = port->Pending;
    port->Head = port->Tail = port->Pending = NULL;
    port->Used = 0;
    KeSetEvent(&port->Ready);
    while (packet) {
        LPC_PACKET *next = packet->Next;
        if (packet->Header.Type == LPC_CONNECTION_REQUEST) {
            LpcUnlinkAccept(packet);
            PS_WAITABLE_PORT *client = packet->Client;
            if (client->Handshake) {
                client->Handshake = NULL;
                if (client->Peer) client->Peer->Handshake = NULL;
            }
        }
        if (packet->Header.Type == LPC_DATAGRAM) ExFreePool(packet);
        else {
            packet->Status = LPC_DISCONNECTED;
            KeSetEvent(&packet->Completion);
        }
        packet = next;
    }
    KiIrqRestore(irq);
}

static NTSTATUS LpcCapture(PS_WAITABLE_PORT *port, UINT64 address, UINT16 type,
                           LPC_PACKET **result)
{
    if (!MmProbeForRead(address, sizeof(LPC_HEADER))) return STATUS_ACCESS_VIOLATION;
    LPC_HEADER h = *(const LPC_HEADER *)address;
    if (h.TotalLength < sizeof(h) || h.DataLength > h.TotalLength - sizeof(h))
        return STATUS_INVALID_PARAMETER;
    if (h.TotalLength > port->MessageBytes) return LPC_TOO_LONG;
    if (h.DataInfoOffset) return STATUS_NOT_SUPPORTED;
    if (!MmProbeForRead(address, h.TotalLength)) return STATUS_ACCESS_VIOLATION;
    UINT32 charge = type == LPC_REQUEST ? port->MessageBytes : h.TotalLength;
    LPC_PACKET *p = ExAllocatePoolWithTag(NonPagedPool,
        sizeof(*p) + charge - sizeof(h), 'McpL');
    if (!p) return STATUS_NO_MEMORY;
    p->Next = NULL;
    p->Charge = charge;
    p->Status = STATUS_PENDING;
    KeInitializeEvent(&p->Completion, TRUE, FALSE);
    if (type != LPC_REPLY) {
        PKTHREAD thread = KeGetCurrentThread();
        h.Process = thread->Process->ProcessId;
        h.Thread = thread->ThreadId;
        do { h.Id = __sync_add_and_fetch(&lpc_next_id, 1); } while (!h.Id);
    }
    h.Type = type;
    h.Padding = 0;
    h.ViewSize = 0;
    p->Header = h;
    memcpy(p->Data, (const void *)(address + sizeof(h)), h.TotalLength - sizeof(h));
    *result = p;
    return STATUS_SUCCESS;
}

static NTSTATUS LpcEnqueue(PS_WAITABLE_PORT *endpoint, LPC_PACKET *p)
{
    PS_WAITABLE_PORT *port = endpoint->Listener ? endpoint->Listener : endpoint;
    NTSTATUS status = STATUS_SUCCESS;
    UINT64 irq = KiIrqSave();
    UINT32 quota = port->PoolBytes ? port->PoolBytes : 1024 * 1024;
    p->Context = endpoint->Context;
    p->ConnectionId = endpoint->ConnectionId;
    if (port->Closed || endpoint->Closed || endpoint->Handshake) status = LPC_DISCONNECTED;
    else if (p->Charge > quota - port->Used) status = STATUS_INSUFFICIENT_RESOURCES;
    else {
        port->Used += p->Charge;
        if (port->Tail) port->Tail->Next = p;
        else port->Head = p;
        port->Tail = p;
        KeSetEvent(&port->Ready);
    }
    KiIrqRestore(irq);
    return status;
}

/* An ALPC caller supplies its capacity on entry and gets the actual size
 * back even if the buffer is short. LPC uses the negotiated port limit. */
typedef struct {
    UINT64 Address, Capacity;
} LPC_BUFFER_SIZE;

static NTSTATUS LpcCheckSize(const LPC_BUFFER_SIZE *size, UINT16 needed)
{
    if (!size) return STATUS_SUCCESS;
    if (!MmProbeForWrite(size->Address, sizeof(UINT64))) return STATUS_ACCESS_VIOLATION;
    *(UINT64 *)size->Address = needed;
    return needed <= size->Capacity ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
}

static NTSTATUS LpcSend(PS_WAITABLE_PORT *port, UINT64 address, UINT64 output,
                        const LPC_BUFFER_SIZE *size)
{
    if (port->Server) return STATUS_NOT_SUPPORTED;
    LPC_PACKET *p;
    NTSTATUS status = LpcCapture(port, address, output ? LPC_REQUEST : LPC_DATAGRAM, &p);
    if (!NT_SUCCESS(status)) return status;
    status = LpcEnqueue(port, p);
    if (NT_SUCCESS(status)) {
        if (!output) return STATUS_SUCCESS; /* receiver now owns the packet */
        KeWaitForSingleObject(&p->Completion.Header);
        status = p->Status;
        if (NT_SUCCESS(status)) status = LpcCheckSize(size, p->Header.TotalLength);
        if (NT_SUCCESS(status)) {
            if (!MmProbeForWrite(output, p->Header.TotalLength))
                status = STATUS_ACCESS_VIOLATION;
            else memcpy((void *)output, &p->Header, p->Header.TotalLength);
        }
    }
    ExFreePool(p);
    return status;
}

static NTSTATUS LpcReply(PS_WAITABLE_PORT *endpoint, UINT64 address)
{
    if (endpoint->Listener && !endpoint->Server) return STATUS_ACCESS_DENIED;
    PS_WAITABLE_PORT *port = endpoint->Listener ? endpoint->Listener : endpoint;
    LPC_PACKET *reply;
    NTSTATUS status = LpcCapture(port, address, LPC_REPLY, &reply);
    if (!NT_SUCCESS(status)) return status;
    status = LPC_REPLY_MISMATCH;
    UINT64 irq = KiIrqSave();
    for (LPC_PACKET **link = &port->Pending; *link; link = &(*link)->Next) {
        LPC_PACKET *p = *link;
        if (p->Header.Type != LPC_REQUEST ||
            (endpoint->Server && p->ConnectionId != endpoint->ConnectionId)) continue;
        if (p->Header.Id != reply->Header.Id || p->Header.Thread != reply->Header.Thread ||
            p->Header.Process != reply->Header.Process) continue;
        *link = p->Next;
        port->Used -= p->Charge;
        p->Header = reply->Header;
        memcpy(p->Data, reply->Data, reply->Header.TotalLength - sizeof(LPC_HEADER));
        p->Status = status = STATUS_SUCCESS;
        KeSetEvent(&p->Completion);
        break;
    }
    KiIrqRestore(irq);
    ExFreePool(reply);
    return status;
}

static NTSTATUS LpcReceive(PS_WAITABLE_PORT *port, UINT64 context, UINT64 output,
                           const LPC_BUFFER_SIZE *size, UINT64 ticks)
{
    if (port->Listener) return STATUS_NOT_SUPPORTED;
    if ((context && !MmProbeForWrite(context, sizeof(UINT64))) ||
        !MmProbeForWrite(output, sizeof(LPC_HEADER))) return STATUS_ACCESS_VIOLATION;
    UINT64 start = KeGetTickCount();
    for (;;) {
        UINT64 elapsed = KeGetTickCount() - start;
        UINT64 left = ticks == ~(UINT64)0 ? ticks : elapsed < ticks ? ticks - elapsed : 0;
        NTSTATUS status = KeWaitForSingleObjectTimeout(&port->Ready.Header, left);
        if (status != STATUS_SUCCESS) return status;
        UINT64 irq = KiIrqSave();
        if (port->Closed) { KiIrqRestore(irq); return LPC_DISCONNECTED; }
        LPC_PACKET *p = port->Head;
        if (!p) { KiIrqRestore(irq); continue; }
        status = LpcCheckSize(size, p->Header.TotalLength);
        if (!NT_SUCCESS(status)) { KiIrqRestore(irq); return status; }
        if (!MmProbeForWrite(output, p->Header.TotalLength) ||
            (context && !MmProbeForWrite(context, sizeof(UINT64)))) {
            KiIrqRestore(irq);
            return STATUS_ACCESS_VIOLATION;
        }
        if (context) *(UINT64 *)context = p->Context;
        memcpy((void *)output, &p->Header, p->Header.TotalLength);
        port->Head = p->Next;
        if (!port->Head) {
            port->Tail = NULL;
            KeResetEvent(&port->Ready);
        }
        if (p->Header.Type == LPC_DATAGRAM) {
            port->Used -= p->Charge;
            ExFreePool(p);
        } else {
            if (p->Header.Type == LPC_CONNECTION_REQUEST) {
                p->ReceiverPid = KeGetCurrentThread()->Process->ProcessId;
                p->AcceptNext = lpc_accepts;
                lpc_accepts = p;
            }
            p->Next = port->Pending;
            port->Pending = p;
        }
        KiIrqRestore(irq);
        return STATUS_SUCCESS;
    }
}

static UINT64 LpcCall(UINT64 *a, UINT16 type)
{
    POBJECT object;
    NTSTATUS status = ObReferenceObjectByHandle((HANDLE)a[0], 0, g_port_type, &object);
    if (!NT_SUCCESS(status)) return (UINT64)status;
    PS_WAITABLE_PORT *port = object;
    if (type == LPC_REQUEST && !a[2]) status = STATUS_INVALID_PARAMETER;
    else if (type == LPC_REQUEST || type == LPC_DATAGRAM)
        status = LpcSend(port, a[1], type == LPC_REQUEST ? a[2] : 0, NULL);
    else if (type == LPC_REPLY) status = LpcReply(port, a[1]);
    else {
        if (a[2]) status = LpcReply(port, a[2]);
        if (NT_SUCCESS(status)) status = LpcReceive(port, a[1], a[3], NULL, ~(UINT64)0);
    }
    ObDereferenceObject(object);
    return (UINT64)status;
}

UINT64 NtRequestPort(UINT64 *a) { return LpcCall(a, LPC_DATAGRAM); }
UINT64 NtRequestWaitReplyPort(UINT64 *a) { return LpcCall(a, LPC_REQUEST); }
UINT64 NtReplyPort(UINT64 *a) { return LpcCall(a, LPC_REPLY); }
UINT64 NtReplyWaitReceivePort(UINT64 *a) { return LpcCall(a, 0); }

static NTSTATUS LpcEndpoint(PS_WAITABLE_PORT *listener, ULONG id,
                            PS_WAITABLE_PORT **out)
{
    POBJECT obj;
    NTSTATUS status = ObCreateObject(g_port_type, sizeof(PS_WAITABLE_PORT), &obj);
    if (!NT_SUCCESS(status)) return status;
    PS_WAITABLE_PORT *port = obj;
    KeInitializeEvent(&port->Ready, TRUE, FALSE);
    ObReferenceObject(listener);
    port->Listener = listener;
    port->ConnectionId = id;
    port->MessageBytes = listener->MessageBytes;
    *out = port;
    return STATUS_SUCCESS;
}

/* Inline connection data. Section-backed views require a separate mapping
 * contract and must not be interpreted as inline payloads. */
static UINT64 LpcConnect(UINT64 *a, UINT64 message, UINT64 length_ptr)
{
    if (a[3] || a[4]) return (UINT64)STATUS_NOT_SUPPORTED;
    if (!MmProbeForWrite(a[0], sizeof(HANDLE)) ||
        !MmProbeForRead(a[1], sizeof(UNICODE_STRING)) ||
        (a[5] && !MmProbeForWrite(a[5], sizeof(ULONG))) ||
        (a[7] && (!MmProbeForRead(a[7], sizeof(ULONG)) ||
                  !MmProbeForWrite(a[7], sizeof(ULONG)))))
        return (UINT64)STATUS_ACCESS_VIOLATION;
    UNICODE_STRING name = *(PUNICODE_STRING)a[1];
    char path[260];
    SIZE_T length = name.Length / 2;
    if (!length || length >= sizeof(path) || name.Length % 2 ||
        name.Length > name.MaximumLength) return (UINT64)STATUS_OBJECT_NAME_INVALID;
    if (!MmProbeForRead((UINT64)name.Buffer, name.Length))
        return (UINT64)STATUS_ACCESS_VIOLATION;
    for (SIZE_T i = 0; i < length; ++i) {
        UINT16 ch = name.Buffer[i];
        if (ch < 32 || ch > 127) return (UINT64)STATUS_OBJECT_NAME_INVALID;
        path[i] = (char)ch;
    }
    path[length] = 0;
    ULONG bytes = a[7] ? *(ULONG *)a[7] : 0;
    if (message) {
        if (!MmProbeForRead(message, sizeof(LPC_HEADER)) ||
            !MmProbeForRead(length_ptr, sizeof(UINT64)) ||
            !MmProbeForWrite(length_ptr, sizeof(UINT64)))
            return (UINT64)STATUS_ACCESS_VIOLATION;
        LPC_HEADER h = *(LPC_HEADER *)message;
        if (h.DataInfoOffset || h.TotalLength != sizeof(h) + h.DataLength ||
            h.TotalLength > *(UINT64 *)length_ptr) return (UINT64)STATUS_INVALID_PARAMETER;
        bytes = h.DataLength;
        a[6] = message + sizeof(h);
    }
    if (bytes > 65535 - sizeof(LPC_HEADER)) return (UINT64)LPC_TOO_LONG;
    if (bytes && (!MmProbeForRead(a[6], bytes) || !MmProbeForWrite(a[6], bytes)))
        return (UINT64)STATUS_ACCESS_VIOLATION;
    POBJECT obj;
    NTSTATUS status = ObLookupObjectByName(path, &obj);
    if (!NT_SUCCESS(status)) KeLog("[ps]   connect port %s failed 0x%08x\n", path, (unsigned)status);
    if (!NT_SUCCESS(status)) return (UINT64)status;
    if (ObHeaderFromObject(obj)->Type != g_port_type) {
        ObDereferenceObject(obj);
        return (UINT64)STATUS_OBJECT_TYPE_MISMATCH;
    }
    PS_WAITABLE_PORT *port = obj;
    if (bytes > port->ConnectionBytes) {
        ObDereferenceObject(obj);
        return (UINT64)LPC_TOO_LONG;
    }
    LPC_PACKET *p = ExAllocatePoolWithTag(NonPagedPool, sizeof(*p) + bytes, 'McpL');
    if (!p) { ObDereferenceObject(obj); return (UINT64)STATUS_NO_MEMORY; }
    memset(p, 0, sizeof(*p));
    p->Charge = sizeof(LPC_HEADER) + bytes;
    p->Header.Type = LPC_CONNECTION_REQUEST;
    p->Header.TotalLength = (UINT16)p->Charge;
    p->Header.DataLength = (UINT16)bytes;
    p->Header.Process = KeGetCurrentThread()->Process->ProcessId;
    p->Header.Thread = KeGetCurrentThread()->ThreadId;
    do { p->Header.Id = __sync_add_and_fetch(&lpc_next_id, 1); } while (!p->Header.Id);
    if (bytes) memcpy(p->Data, (void *)a[6], bytes);
    p->Listener = port;
    KeInitializeEvent(&p->Completion, TRUE, FALSE);
    p->Status = STATUS_PENDING;
    status = LpcEndpoint(port, p->Header.Id, &p->Client);
    if (!NT_SUCCESS(status)) goto done;
    status = LpcEnqueue(port, p);
    if (!NT_SUCCESS(status)) goto drop;
    KeWaitForSingleObject(&p->Completion.Header);
    status = p->Status;
    if (!NT_SUCCESS(status)) goto drop;
    if (!MmProbeForWrite(a[0], sizeof(HANDLE)) ||
        (a[5] && !MmProbeForWrite(a[5], sizeof(ULONG))) ||
        (a[7] && !MmProbeForWrite(a[7], sizeof(ULONG))) ||
        (message && (!MmProbeForWrite(message, sizeof(LPC_HEADER)) ||
                     !MmProbeForWrite(length_ptr, sizeof(UINT64)))) ||
        (p->Header.DataLength && !MmProbeForWrite(a[6], p->Header.DataLength))) {
        status = STATUS_ACCESS_VIOLATION;
        goto drop;
    }
    HANDLE handle;
    status = ObCreateHandle(p->Client, GENERIC_ALL, &handle);
    if (NT_SUCCESS(status)) {
        if (message) {
            p->Header.TotalLength = sizeof(LPC_HEADER) + p->Header.DataLength;
            memcpy((void *)message, &p->Header, sizeof(LPC_HEADER));
            *(UINT64 *)length_ptr = p->Header.TotalLength;
        }
        if (a[5]) *(ULONG *)a[5] = port->MessageBytes;
        if (a[7]) *(ULONG *)a[7] = p->Header.DataLength;
        if (p->Header.DataLength) memcpy((void *)a[6], p->Data, p->Header.DataLength);
        *(HANDLE *)a[0] = handle;
    }
drop:
    if (!NT_SUCCESS(status)) LpcClosePort(p->Client);
    ObDereferenceObject(p->Client);
done:
    ExFreePool(p);
    ObDereferenceObject(obj);
    return (UINT64)status;
}

UINT64 NtAcceptConnectPort(UINT64 *a)
{
    if (a[4] || a[5]) return (UINT64)STATUS_NOT_SUPPORTED;
    if (!MmProbeForRead(a[2], sizeof(LPC_HEADER)) ||
        (a[3] && !MmProbeForWrite(a[0], sizeof(HANDLE))))
        return (UINT64)STATUS_ACCESS_VIOLATION;
    LPC_HEADER h = *(LPC_HEADER *)a[2];
    if (h.DataInfoOffset || h.TotalLength < sizeof(h) + h.DataLength ||
        !MmProbeForRead(a[2], h.TotalLength)) return (UINT64)STATUS_INVALID_PARAMETER;
    UINT64 irq = KiIrqSave();
    NTSTATUS status = LPC_REPLY_MISMATCH;
    LPC_PACKET *p = lpc_accepts;
    while (p && (p->ReceiverPid != KeGetCurrentThread()->Process->ProcessId ||
                 p->Header.Id != h.Id || p->Header.Process != h.Process ||
                 p->Header.Thread != h.Thread)) p = p->AcceptNext;
    if (!p) goto done;
    PS_WAITABLE_PORT *listener = p->Listener;
    if (h.DataLength > p->Header.DataLength) { status = LPC_TOO_LONG; goto done; }
    if (a[3]) {
        PS_WAITABLE_PORT *server;
        status = LpcEndpoint(listener, h.Id, &server);
        if (!NT_SUCCESS(status)) goto done;
        HANDLE handle;
        status = ObCreateHandle(server, GENERIC_ALL, &handle);
        if (!NT_SUCCESS(status)) { ObDereferenceObject(server); goto done; }
        server->Server = TRUE;
        server->Peer = p->Client;
        p->Client->Peer = server;
        server->Handshake = p->Client->Handshake = p;
        server->Context = p->Client->Context = a[1] ? a[1] : (UINT64)handle;
        p->Header.DataLength = h.DataLength;
        memcpy(p->Data, (void *)(a[2] + sizeof(h)), h.DataLength);
        *(HANDLE *)a[0] = handle;
        ObDereferenceObject(server);
    }
    LpcUnlinkAccept(p);
    if (!a[3]) {
        LpcRemoveHandshake(p);
        p->Status = LPC_REFUSED;
        KeSetEvent(&p->Completion);
    }
    status = STATUS_SUCCESS;
done:
    KiIrqRestore(irq);
    return (UINT64)status;
}

UINT64 NtCompleteConnectPort(UINT64 *a)
{
    POBJECT object;
    NTSTATUS status = ObReferenceObjectByHandle((HANDLE)a[0], 0, g_port_type, &object);
    if (!NT_SUCCESS(status)) return (UINT64)status;
    PS_WAITABLE_PORT *server = object;
    UINT64 irq = KiIrqSave();
    if (!server->Server || !server->Handshake || !server->Peer)
        status = STATUS_INVALID_PARAMETER;
    else {
        LPC_PACKET *p = server->Handshake;
        LpcRemoveHandshake(p);
        server->Handshake = server->Peer->Handshake = NULL;
        p->Status = status = server->Listener->Closed ? LPC_DISCONNECTED : STATUS_SUCCESS;
        KeSetEvent(&p->Completion);
    }
    KiIrqRestore(irq);
    ObDereferenceObject(object);
    return (UINT64)status;
}

UINT64 NtConnectPort(UINT64 *a) { return LpcConnect(a, 0, 0); }

#define ALPC_REPLY_MESSAGE 0x0001u
#define ALPC_SYNC_REQUEST  0x20000u

UINT64 NtAlpcConnectPort(UINT64 *a)
{
    /* Inline connections only. Never ignore a required server identity,
     * attribute transfer, or a deadline we cannot enforce. */
    if (a[2] || a[3] || ((ULONG)a[4] & ~ALPC_SYNC_REQUEST) ||
        a[5] || a[8] || a[9] || a[10]) return (UINT64)STATUS_NOT_SUPPORTED;
    if (!!a[6] != !!a[7]) return (UINT64)STATUS_INVALID_PARAMETER;
    UINT64 args[8] = {a[0], a[1]};
    return LpcConnect(args, a[6], a[7]);
}

UINT64 NtAlpcSendWaitReceivePort(UINT64 *a)
{
    ULONG flags = (ULONG)a[1];
    BOOLEAN sync = (flags & ALPC_SYNC_REQUEST) != 0;
    BOOLEAN reply = (flags & ALPC_REPLY_MESSAGE) != 0;
    if ((flags & ~(ALPC_SYNC_REQUEST | ALPC_REPLY_MESSAGE)) ||
        a[3] || a[6] || (sync && a[7])) return (UINT64)STATUS_NOT_SUPPORTED;
    if ((!a[2] && !a[4]) || (sync && (!a[2] || !a[4] || reply)) ||
        (reply && !a[2]) || (a[4] && !a[5])) return (UINT64)STATUS_INVALID_PARAMETER;
    LPC_BUFFER_SIZE size = {a[5], 0};
    if (a[4]) {
        if (!MmProbeForRead(a[5], sizeof(UINT64)) ||
            !MmProbeForWrite(a[5], sizeof(UINT64))) return (UINT64)STATUS_ACCESS_VIOLATION;
        size.Capacity = *(UINT64 *)a[5];
    }
    if (a[7] && !MmProbeForRead(a[7], sizeof(INT64))) return (UINT64)STATUS_ACCESS_VIOLATION;
    POBJECT object;
    NTSTATUS status = ObReferenceObjectByHandle((HANDLE)a[0], 0, g_port_type, &object);
    if (!NT_SUCCESS(status)) return (UINT64)status;
    if (reply) status = LpcReply(object, a[2]);
    else if (a[2]) status = LpcSend(object, a[2], sync ? a[4] : 0, sync ? &size : NULL);
    if (NT_SUCCESS(status) && !sync && a[4])
        status = LpcReceive(object, 0, a[4], &size, timeout_to_ticks((const INT64 *)a[7]));
    ObDereferenceObject(object);
    return (UINT64)status;
}
