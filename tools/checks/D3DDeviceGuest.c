/* Exercise the native Windows 7 graphics runtime independently of the shell.
 * Install beside DXGI so its private imports use the same search path as DWM. */
typedef unsigned int UINT;
typedef int HRESULT;
typedef struct { UINT a; unsigned short b,c; unsigned char d[8]; } GUID;
typedef struct Object { void **vt; } Object;
typedef HRESULT (*CREATE_FACTORY)(const GUID *, Object **);
typedef HRESULT (*ENUM_ADAPTERS)(Object *, UINT, Object **);
typedef HRESULT (*CREATE_DEVICE)(Object *, UINT, void *, UINT, UINT, UINT, Object **);
__declspec(dllimport) void *LoadLibraryA(const char *);
__declspec(dllimport) void *GetProcAddress(void *, const char *);
__declspec(dllimport) void NtDisplayString(const char *);
__declspec(dllimport) void ExitProcess(UINT);

static void report(const char *api, UINT hr)
{
    char line[96];
    UINT i = 0;
    while (*api && i < sizeof(line)-13) line[i++] = *api++;
    line[i++] = ' ';
    line[i++] = '0';
    line[i++] = 'x';
    for (int j = 28; j >= 0; j -= 4) line[i++] = "0123456789abcdef"[(hr >> j) & 15];
    line[i++] = '\n';
    line[i] = 0;
    NtDisplayString(line);
}

static void release(Object *object)
{
    if (object) ((UINT (*)(Object *))object->vt[2])(object);
}

static int check_device(void)
{
    static const GUID factory_id = {0x7b7166ec,0x21c7,0x44ae,{0xb2,0x1a,0xc9,0xae,0x32,0x1a,0xe3,0x69}};
    void *dxgi = LoadLibraryA("dxgi.dll");
    void *d3d = LoadLibraryA("d3d10_1.dll");
    if (!dxgi || !d3d) return 1;
    CREATE_FACTORY create_factory = GetProcAddress(dxgi,"CreateDXGIFactory");
    CREATE_DEVICE create_device = GetProcAddress(d3d,"D3D10CreateDevice1");
    if (!create_factory || !create_device) return 2;

    Object *factory = 0, *adapter = 0;
    HRESULT hr = create_factory(&factory_id,&factory);
    report("CreateDXGIFactory",hr);
    if (hr < 0 || !factory) return 3;
    hr = ((ENUM_ADAPTERS)factory->vt[7])(factory,0,&adapter);
    report("EnumAdapters",hr);
    if (hr < 0 || !adapter) {
        release(factory);
        return 4;
    }

    /* Match the flags, SDK version and feature-level order observed in
     * Windows 7 dwmcore!CD3DDeviceTable::CreateD3DDevice. */
    const UINT flags = 0x99;
    static const UINT levels[] = {0xa100,0xa000,0x9300,0x9200,0x9100};
    int status = 5;
    for (UINT i = 0; i < sizeof(levels)/sizeof(levels[0]); ++i) {
        Object *device = 0;
        report("Feature level",levels[i]);
        hr = create_device(adapter,0,0,flags,levels[i],32,&device);
        report("D3D10CreateDevice1",hr);
        if (hr >= 0 && device) {
            release(device);
            status = 0;
            break;
        }
    }
    release(adapter);
    release(factory);
    return status;
}

void start(void)
{
    int status = check_device();
    NtDisplayString(status ? "FAIL D3D10 device\n" : "PASS D3D10 device\n");
    ExitProcess(status);
}
