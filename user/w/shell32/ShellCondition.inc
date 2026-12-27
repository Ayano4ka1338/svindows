/* ICondition2 extends ICondition and IPersistStream. Leaf nodes own their
 * comparison value and have no children or parser-generated input terms. */
__declspec(dllimport) HRESULT PropVariantCopy(WINDOW_VALUE *, const WINDOW_VALUE *);
__declspec(dllimport) HRESULT PropVariantClear(WINDOW_VALUE *);
__declspec(dllimport) HRESULT PropVariantToStringAlloc(const WINDOW_VALUE *, WCHAR **);

typedef struct LEAF LEAF;
typedef struct {
    HRESULT (*query)(LEAF *, const SHELL_GUID *, void **);
    DWORD (*add)(LEAF *);
    DWORD (*release)(LEAF *);
    HRESULT (*classId)(LEAF *, SHELL_GUID *);
    HRESULT (*dirty)(LEAF *);
    HRESULT (*load)(LEAF *, void *);
    HRESULT (*save)(LEAF *, void *, BOOL);
    HRESULT (*size)(LEAF *, unsigned long long *);
    HRESULT (*type)(LEAF *, DWORD *);
    HRESULT (*children)(LEAF *, const SHELL_GUID *, void **);
    HRESULT (*comparison)(LEAF *, WCHAR **, DWORD *, WINDOW_VALUE *);
    HRESULT (*valueType)(LEAF *, WCHAR **);
    HRESULT (*normalized)(LEAF *, WCHAR **);
    HRESULT (*terms)(LEAF *, void **, void **, void **);
    HRESULT (*clone)(LEAF *, LEAF **);
    HRESULT (*locale)(LEAF *, WCHAR **);
    HRESULT (*info)(LEAF *, WINDOW_KEY *, DWORD *, WINDOW_VALUE *);
} LEAF_METHODS;

struct LEAF {
    const LEAF_METHODS *vt;
    DWORD refs, operation;
    WINDOW_KEY key;
    WINDOW_VALUE value;
    WCHAR *semantic, *locale;
    SHELL_ITEM *terms[3]; /* IUnknown prefix of IRichChunk */
};

static const SHELL_GUID conditionId = {0x0fc988d4,0xc935,0x4b97,
    {0xa9,0x73,0x46,0x28,0x2e,0xa1,0x75,0xc8}};
static const SHELL_GUID condition2Id = {0x0db8851d,0x2e5b,0x47eb,
    {0x92,8,0xd2,0x8c,0x32,0x5a,1,0xd7}};

static DWORD leaf_add(LEAF *node)
{
    return __atomic_add_fetch(&node->refs, 1, __ATOMIC_RELAXED);
}

static DWORD leaf_release(LEAF *node)
{
    DWORD count = __atomic_sub_fetch(&node->refs, 1, __ATOMIC_ACQ_REL);
    if (!count) {
        PropVariantClear(&node->value);
        CoTaskMemFree(node->semantic);
        CoTaskMemFree(node->locale);
        for (int i = 0; i < 3; ++i)
            if (node->terms[i]) node->terms[i]->Vtable->Release(node->terms[i]);
        CoTaskMemFree(node);
    }
    return count;
}

static HRESULT leaf_query(LEAF *node, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!equal_guid(iid, &iid_unknown) && !equal_guid(iid, &conditionId)
        && !equal_guid(iid, &condition2Id)) return SHELL_E_NOINTERFACE;
    leaf_add(node);
    *out = node;
    return S_OK;
}

/* This provider creates in-memory conditions only. */
static HRESULT leaf_class(LEAF *node, SHELL_GUID *id)
{
    if (!id) return SHELL_E_POINTER;
    *id = (SHELL_GUID){0};
    return SHELL_E_NOTIMPL;
}
static HRESULT leaf_dirty(LEAF *node) { return 1; }
static HRESULT leaf_load(LEAF *node, void *stream) { return SHELL_E_NOTIMPL; }
static HRESULT leaf_save(LEAF *node, void *stream, BOOL clear) { return SHELL_E_NOTIMPL; }
static HRESULT leaf_size(LEAF *node, unsigned long long *size)
{
    if (!size) return SHELL_E_POINTER;
    *size = 0;
    return SHELL_E_NOTIMPL;
}

static HRESULT leaf_type(LEAF *node, DWORD *type)
{
    if (!type) return SHELL_E_POINTER;
    *type = 3; /* CT_LEAF_CONDITION */
    return S_OK;
}

static HRESULT leaf_children(LEAF *node, const SHELL_GUID *iid, void **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    return E_FAIL;
}

static HRESULT leaf_info(LEAF *node, WINDOW_KEY *key, DWORD *operation, WINDOW_VALUE *value)
{
    if (key) *key = node->key;
    if (operation) *operation = node->operation;
    return value ? PropVariantCopy(value, &node->value) : S_OK;
}

static HRESULT leaf_string(const WCHAR *text, WCHAR **out)
{
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!text || !*text) return S_OK;
    WINDOW_VALUE string = {31};
    string.value.text = text;
    return PropVariantToStringAlloc(&string, out);
}

static HRESULT leaf_comparison(LEAF *node, WCHAR **name, DWORD *operation, WINDOW_VALUE *value)
{
    static const SHELL_GUID media = {0x64440492,0x4c8b,0x11d1,
        {0x8b,0x70,8,0,0x36,0xb1,0x1a,3}};
    static const SHELL_GUID summary = {0xf29f85e0,0x4ff9,0x1068,
        {0xab,0x91,8,0,0x2b,0x27,0xb3,0xd9}};
    if (name) {
        *name = NULL;
        const WCHAR *canonical = NULL;
        if (equal_guid(&node->key.format, &media) && node->key.id == 9)
            canonical = L"System.Rating";
        if (equal_guid(&node->key.format, &summary)) {
            switch (node->key.id) {
            case 2: canonical = L"System.Title"; break;
            case 3: canonical = L"System.Subject"; break;
            case 4: canonical = L"System.Author"; break;
            case 5: canonical = L"System.Keywords"; break;
            case 6: canonical = L"System.Comment"; break;
            }
        }
        if (!canonical && node->key.id) return (HRESULT)0x80070490u;
        HRESULT hr = leaf_string(canonical, name);
        if (hr < 0) return hr;
    }
    HRESULT hr = leaf_info(node, NULL, operation, value);
    if (hr < 0 && name) { CoTaskMemFree(*name); *name = NULL; }
    return hr;
}

static HRESULT leaf_semantic(LEAF *node, WCHAR **text) { return leaf_string(node->semantic, text); }
static HRESULT leaf_normalized(LEAF *node, WCHAR **text)
{
    return PropVariantToStringAlloc(&node->value, text);
}
static HRESULT leaf_terms(LEAF *node, void **property, void **operation, void **value)
{
    void **terms[] = {property, operation, value};
    for (int i = 0; i < 3; ++i) {
        if (!terms[i]) continue;
        *terms[i] = node->terms[i];
        if (node->terms[i]) node->terms[i]->Vtable->AddRef(node->terms[i]);
    }
    return S_OK;
}
static HRESULT leaf_locale(LEAF *node, WCHAR **text) { return leaf_string(node->locale, text); }

static HRESULT leaf_clone(LEAF *node, LEAF **out);

HRESULT SHCreateLeafConditionEx(const WINDOW_KEY *key, DWORD operation,
    const WINDOW_VALUE *value, const WCHAR *semantic, const WCHAR *locale,
    SHELL_ITEM *propertyTerm, SHELL_ITEM *operationTerm, SHELL_ITEM *valueTerm,
    void *factory, const SHELL_GUID *iid, void **out)
{
    (void)factory;
    static const LEAF_METHODS vt = {
        leaf_query, leaf_add, leaf_release, leaf_class, leaf_dirty, leaf_load,
        leaf_save, leaf_size, leaf_type, leaf_children, leaf_comparison,
        leaf_semantic, leaf_normalized, leaf_terms, leaf_clone, leaf_locale, leaf_info
    };
    if (!out) return SHELL_E_POINTER;
    *out = NULL;
    if (!key || !value || !iid || operation > 14 || (value->type & 0x4000))
        return (HRESULT)0x80070057u;
    LEAF *node = CoTaskMemAlloc(sizeof(*node));
    if (!node) return (HRESULT)0x8007000eu;
    *node = (LEAF){&vt, 1, operation, *key};
    HRESULT hr = leaf_string(semantic, &node->semantic);
    if (hr >= 0) hr = leaf_string(locale, &node->locale);
    SHELL_ITEM *terms[] = {propertyTerm, operationTerm, valueTerm};
    for (int i = 0; i < 3; ++i) {
        node->terms[i] = terms[i];
        if (terms[i]) terms[i]->Vtable->AddRef(terms[i]);
    }
    if (hr >= 0) hr = PropVariantCopy(&node->value, value);
    if (hr >= 0) hr = leaf_query(node, iid, out);
    leaf_release(node);
    return hr;
}

static HRESULT leaf_clone(LEAF *node, LEAF **out)
{
    return SHCreateLeafConditionEx(&node->key, node->operation, &node->value,
        node->semantic, node->locale, node->terms[0], node->terms[1], node->terms[2],
        NULL, &conditionId, (void **)out);
}

HRESULT SHCreateLeafCondition(const WINDOW_KEY *key, DWORD operation,
    const WINDOW_VALUE *value, const WCHAR *semantic, const SHELL_GUID *iid, void **out)
{
    return SHCreateLeafConditionEx(key, operation, value, semantic, NULL,
                                 NULL, NULL, NULL, NULL, iid, out);
}
