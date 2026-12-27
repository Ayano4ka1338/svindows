#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint16_t WCHAR;
typedef uint32_t DWORD;
typedef int32_t RPC_STATUS;
static void *GetProcessHeap(void) { return NULL; }
static void *HeapAlloc(void *heap, DWORD flags, size_t size)
{ (void)heap; return flags & 8 ? calloc(1, size) : malloc(size); }
static void HeapFree(void *heap, DWORD flags, void *memory)
{ (void)heap; (void)flags; free(memory); }
#include "../../user/w/rpcrt4/Binding.inc"

int main(void)
{
    WCHAR *text = NULL;
    RPC_BINDING *b = NULL;
    const WCHAR object[] = L"01234567-89ab-cdef-0123-456789abcdef";
    assert(!RpcStringBindingComposeW(object, L"ncalrpc", NULL, L"a@b[c]:d\\e",
                                     L"Security=dynamic", &text));
    assert(!RpcBindingFromStringBindingW(text, &b));
    free(text);
    assert(b && rpc_equal(b->endpoint, L"a@b[c]:d\\e") && rpc_equal(b->object, object));
    assert(rpc_equal(b->options, L"Security=dynamic"));
    DWORD qos[] = {3,1,0,3};
    assert(!RpcBindingSetAuthInfoExW(b, NULL, 1, 0, NULL, 0, qos));
    assert(b->quality[3] == 3);
    assert(RpcBindingSetAuthInfoExW(b, NULL, 6, 10, NULL, 0, qos) == 1747);
    const unsigned char format[] = {0, 0, 0,0, 8,0, 0x32,0,0,0};
    const unsigned short offsets[] = {0};
    RPC_PROXY_INFO proxy = {format, format, offsets};
    assert(NdrClientCall3(&proxy, 0, NULL, b) == 1722);
    assert(!RpcBindingFree(&b) && !b);
    assert(RpcBindingFree(&b) == 1702);
    assert(!RpcBindingFromStringBindingW(L"ncalrpc:", &b));
    assert(NdrClientCall3(&proxy, 0, NULL, b) == 1753);
    assert(!RpcBindingFree(&b));
    assert(RpcBindingFromStringBindingW(L"ncalrpc:[broken", &b) == 1700);
    assert(RpcBindingFromStringBindingW(L"bad@ncalrpc:", &b) == 1705);
    assert(RpcBindingFromStringBindingW(L"ncalrpc:remote", &b) == 1707);
    assert(RpcBindingFromStringBindingW(L"ncalrpc:[x]trailing", &b) == 1700);
    assert(!I_RpcExceptionFilter(0xc0000005) && I_RpcExceptionFilter(1722));
    puts("PASS local RPC binding lifecycle, escaped components and failure statuses");
}
