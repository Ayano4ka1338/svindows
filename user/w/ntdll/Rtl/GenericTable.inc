/* RTL_GENERIC_TABLE uses self-parented roots. Each allocation contains
 * RTL_SPLAY_LINKS, the insertion-order LIST_ENTRY, then the caller's data. */
typedef struct GT_LIST { struct GT_LIST *next, *prev; } GT_LIST;
typedef struct GT_NODE {
    struct GT_NODE *parent, *left, *right;
    GT_LIST order;
    BYTE data[];
} GT_NODE;
typedef struct GT_TABLE {
    GT_NODE *root;
    GT_LIST order, *cursor;
    ULONG index, count;
    int (*compare)(struct GT_TABLE *, const void *, const void *);
    void *(*allocate)(struct GT_TABLE *, LONG);
    void (*release)(struct GT_TABLE *, void *);
    void *context;
} GT_TABLE;
_Static_assert(sizeof(GT_TABLE) == 72 && sizeof(GT_NODE) == 40, "x64 generic table");

void RtlInitializeGenericTable(GT_TABLE *t,
    int (*compare)(GT_TABLE *, const void *, const void *),
    void *(*allocate)(GT_TABLE *, LONG), void (*release)(GT_TABLE *, void *),
    void *context)
{
    t->root = 0;
    t->order.next = t->order.prev = t->cursor = &t->order;
    t->index = t->count = 0;
    t->compare = compare;
    t->allocate = allocate;
    t->release = release;
    t->context = context;
}

static void gt_rotate(GT_NODE *n)
{
    GT_NODE *p = n->parent, *g = p->parent;
    if (p->left == n) {
        p->left = n->right;
        if (p->left) p->left->parent = p;
        n->right = p;
    } else {
        p->right = n->left;
        if (p->right) p->right->parent = p;
        n->left = p;
    }
    p->parent = n;
    n->parent = p == g ? n : g;
    if (p != g) {
        if (g->left == p) g->left = n;
        else g->right = n;
    }
}

static void gt_splay(GT_TABLE *t, GT_NODE *n)
{
    while (n->parent != n) {
        GT_NODE *p = n->parent, *g = p->parent;
        if (g != p) gt_rotate((p->left == n) == (g->left == p) ? p : n);
        gt_rotate(n);
    }
    t->root = n;
}

/* Return the matching node or the vacant child link for insertion. */
static GT_NODE **gt_find(GT_TABLE *t, const void *key, GT_NODE **parent)
{
    GT_NODE **link = &t->root;
    *parent = 0;
    while (*link) {
        int cmp = t->compare(t, key, (*link)->data);
        if (cmp == 2) break; /* GenericEqual */
        *parent = *link;
        link = cmp == 0 ? &(*link)->left : &(*link)->right;
    }
    return link;
}

void *RtlInsertElementGenericTable(GT_TABLE *t, const void *key, LONG size, BYTE *created)
{
    if (created) *created = FALSE;
    if (size < 0 || (SIZE_T)size > 0x7fffffff - sizeof(GT_NODE)) return 0;
    GT_NODE *parent, **link = gt_find(t, key, &parent);
    GT_NODE *n = *link;
    if (!n) {
        n = t->allocate(t, (LONG)sizeof(*n) + size);
        if (!n) return 0;
        n->parent = parent ? parent : n;
        n->left = n->right = 0;
        n->order.prev = t->order.prev;
        n->order.next = &t->order;
        t->order.prev->next = &n->order;
        t->order.prev = &n->order;
        memcpy(n->data, key, size);
        *link = n;
        ++t->count;
        if (created) *created = TRUE;
    }
    gt_splay(t, n);
    return n->data;
}

static GT_NODE *gt_lookup(GT_TABLE *t, const void *key)
{
    GT_NODE *parent, *n = *gt_find(t, key, &parent);
    if (n) gt_splay(t, n);
    return n;
}

void *RtlLookupElementGenericTable(GT_TABLE *t, const void *key)
{
    GT_NODE *n = gt_lookup(t, key);
    return n ? n->data : 0;
}

BYTE RtlDeleteElementGenericTable(GT_TABLE *t, const void *key)
{
    GT_NODE *n = gt_lookup(t, key);
    if (!n) return FALSE;
    if (n->left) {
        GT_NODE *last = n->left;
        last->parent = last;
        while (last->right) last = last->right;
        gt_splay(t, last);
        last->right = n->right;
        if (n->right) n->right->parent = last;
    } else {
        t->root = n->right;
        if (t->root) t->root->parent = t->root;
    }
    n->order.prev->next = n->order.next;
    n->order.next->prev = n->order.prev;
    t->cursor = &t->order;
    t->index = 0;
    --t->count;
    t->release(t, n);
    return TRUE;
}

void *RtlEnumerateGenericTableWithoutSplaying(GT_TABLE *t, GT_NODE **restart)
{
    GT_NODE *n = *restart;
    if (!n || n->right) {
        n = n ? n->right : t->root;
        if (!n) return 0;
        while (n->left) n = n->left;
    } else {
        while (n != n->parent && n == n->parent->right) n = n->parent;
        if (n == n->parent) return 0;
        n = n->parent;
    }
    *restart = n;
    return n->data;
}

BYTE RtlIsGenericTableEmpty(GT_TABLE *t) { return !t->root; }
ULONG RtlNumberGenericTableElements(GT_TABLE *t) { return t->count; }
