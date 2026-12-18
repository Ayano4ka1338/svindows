typedef long HRESULT;

/* Minimal loadable RichEdit provider. Paint only needs the module presence
 * during startup; creating the full RichEdit text service is unsupported. */
__declspec(dllexport) HRESULT CreateTextServices(void *outer,void *text_host,
                                                 void **text_services)
{
    (void)outer;(void)text_host;
    if(text_services)*text_services=0;
    return (HRESULT)0x80004001u;
}

__declspec(dllexport) HRESULT DllGetClassObject(const void *class_id,
                                                 const void *interface_id,
                                                 void **factory)
{
    (void)class_id;(void)interface_id;
    if(factory)*factory=0;
    return (HRESULT)0x80040111u;
}
