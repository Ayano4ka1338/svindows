/* IShellTaskScheduler owns one reference to each queued IRunnableTask.
 * Workers hold a scheduler reference while draining the priority queue.
 * No calls into a task are made while the queue is locked. */
__declspec(dllimport) BOOL QueueUserWorkItem(DWORD (*)(void *),void *,DWORD);
__declspec(dllimport) HRESULT CoInitializeEx(void *,DWORD);
__declspec(dllimport) void CoUninitialize(void);
static const SHELL_GUID scheduler_iid={0x6ccb7be0,0x6807,0x11d0,{0xb8,0x10,0,0xc0,0x4f,0xd7,6,0xec}};
static const SHELL_GUID scheduler_options_iid={0x4bc6ce0a,0x2b39,0x4f63,{0x89,0xc1,0x3b,0xea,0xa7,0xbd,0xe0,0x2a}};

/* ExplorerFrame requests this extended scheduler for folder navigation. */
static const SHELL_GUID scheduler2_iid={0x3e24a11c,0x15b2,0x4f71,{0xb8,0x1e,0,0x8f,0x77,0x99,0x8e,0x9f}};

typedef struct shell_runnable RUNNABLE;
struct shell_runnable {
    const struct {
        void *query;
        DWORD (*add)(RUNNABLE *);
        DWORD (*release)(RUNNABLE *);
        HRESULT (*run)(RUNNABLE *);
        HRESULT (*kill)(RUNNABLE *,BOOL);
    } *vt;
};
typedef struct shell_job {
    struct shell_job *next;
    SHELL_GUID owner;
    ULONG_PTR param;
    DWORD priority;
    RUNNABLE *task;
    UINT refs;
} SHELL_JOB;
typedef struct {
    SHELL_COMPONENT base;
    const void *options;
    unsigned lock;
    UINT workers, limit;
    DWORD flags;
    SHELL_JOB *pending,*running;
} SHELL_SCHEDULER;

static void scheduler_lock(SHELL_SCHEDULER *s)
{ while (__atomic_exchange_n(&s->lock,1,__ATOMIC_ACQUIRE)) {} }
static void scheduler_unlock(SHELL_SCHEDULER *s)
{ __atomic_store_n(&s->lock,0,__ATOMIC_RELEASE); }

static HRESULT scheduler_query(SHELL_SCHEDULER *s,const SHELL_GUID *iid,void **out)
{
    if (!out) return SHELL_E_POINTER;
    if (iid && equal_guid(iid,&scheduler2_iid)) {
        component_add(&s->base);
        *out=s;
        return S_OK;
    }
    if (!iid || !equal_guid(iid,&scheduler_options_iid))
        return component_query(&s->base,iid,out);
    component_add(&s->base);
    *out=&s->options;
    return S_OK;
}

static void job_release(SHELL_JOB *j)
{
    if (!__atomic_sub_fetch(&j->refs,1,__ATOMIC_ACQ_REL)) {
        j->task->vt->release(j->task);
        CoTaskMemFree(j);
    }
}

static DWORD scheduler_worker(void *arg)
{
    SHELL_SCHEDULER *s=arg;
    HRESULT initialized=CoInitializeEx(NULL,0);
    for (;;) {
        scheduler_lock(s);
        SHELL_JOB *j=s->pending;
        if (!j || s->workers>s->limit) {
            --s->workers;
            scheduler_unlock(s);
            break;
        }
        s->pending=j->next;
        j->next=s->running;
        s->running=j;
        scheduler_unlock(s);
        j->task->vt->run(j->task);
        scheduler_lock(s);
        SHELL_JOB **link=&s->running;
        while (*link!=j) link=&(*link)->next;
        *link=j->next;
        scheduler_unlock(s);
        job_release(j);
    }
    if (initialized>=0) CoUninitialize();
    component_release(&s->base);
    return 0;
}

static HRESULT scheduler_add(SHELL_SCHEDULER *s,RUNNABLE *task,
    const SHELL_GUID *owner,ULONG_PTR param,DWORD priority)
{
    if (!task || priority>0x7fffffffu) return PIN_INVALID;
    SHELL_JOB *job=CoTaskMemAlloc(sizeof(*job));
    if (!job) return PIN_NOMEM;
    *job=(SHELL_JOB){.param=param,.priority=priority,.task=task,.refs=1};
    if (owner) job->owner=*owner;
    task->vt->add(task);
    scheduler_lock(s);
    SHELL_JOB **p=&s->pending;
    while (*p && (*p)->priority>=priority) p=&(*p)->next;
    job->next=*p;
    *p=job;
    if (s->workers<s->limit) {
        ++s->workers;
        component_add(&s->base);
        if (!QueueUserWorkItem(scheduler_worker,s,0)) {
            component_release(&s->base);
            if (!--s->workers) {
                *p=job->next;
                scheduler_unlock(s);
                job_release(job);
                return PIN_NOMEM;
            }
        }
    }
    scheduler_unlock(s);
    return S_OK;
}

static BOOL job_matches(SHELL_JOB *job,const SHELL_GUID *owner,ULONG_PTR param)
{
    static const SHELL_GUID any={0};
    return (!owner || equal_guid(owner,&any) || equal_guid(owner,&job->owner)) &&
           (param==0xffffffffu || param==(ULONG_PTR)-1 || job->param==param);
}

static HRESULT scheduler_remove(SHELL_SCHEDULER *s,const SHELL_GUID *owner,ULONG_PTR param,BOOL wait)
{
    SHELL_JOB *removed=NULL,*active[16];
    UINT count=0;
    scheduler_lock(s);
    SHELL_JOB **p=&s->pending;
    while (*p) {
        SHELL_JOB *j=*p;
        if (!job_matches(j,owner,param)) { p=&j->next; continue; }
        *p=j->next;
        j->next=removed;
        removed=j;
    }
    if (s->flags&1) {
        for (SHELL_JOB *j=s->running;j;j=j->next) {
            if (!job_matches(j,owner,param)) continue;
            __atomic_add_fetch(&j->refs,1,__ATOMIC_RELAXED);
            active[count++]=j;
        }
    }
    scheduler_unlock(s);
    while (removed) {
        SHELL_JOB *j=removed;
        removed=j->next;
        job_release(j);
    }
    for (UINT i=0;i<count;++i) {
        active[i]->task->vt->kill(active[i]->task,wait);
        job_release(active[i]);
    }
    return S_OK;
}
static UINT scheduler_count(SHELL_SCHEDULER *s,const SHELL_GUID *owner)
{
    UINT n=0;
    scheduler_lock(s);
    for (SHELL_JOB *j=s->pending;j;j=j->next) n+=job_matches(j,owner,0xffffffffu);
    for (SHELL_JOB *j=s->running;j;j=j->next) n+=job_matches(j,owner,0xffffffffu);
    scheduler_unlock(s);
    return n;
}
static HRESULT scheduler_status(SHELL_SCHEDULER *s,DWORD flags,DWORD timeout)
{
    (void)timeout;
    if (flags&~3u) return (HRESULT)0x80004001u;
    scheduler_lock(s);
    s->flags=flags;
    scheduler_unlock(s);
    return S_OK;
}
static SHELL_SCHEDULER *options_parent(void *p)
{ return (SHELL_SCHEDULER *)((BYTE *)p-__builtin_offsetof(SHELL_SCHEDULER,options)); }
static HRESULT options_query(void *p,const SHELL_GUID *iid,void **out)
{ return scheduler_query(options_parent(p),iid,out); }
static DWORD options_add(void *p) { return component_add(&options_parent(p)->base); }
static DWORD options_release(void *p) { return component_release(&options_parent(p)->base); }
static HRESULT options_max_workers(void *p, DWORD limit)
{
    if (!limit) return PIN_INVALID;
    SHELL_SCHEDULER *s=options_parent(p);
    scheduler_lock(s);
    /* Match the bounded pool and the running-task snapshot in RemoveTasks. */
    s->limit=limit > 16 ? 16 : limit;
    scheduler_unlock(s);
    return S_OK;
}
static HRESULT options_unsupported(void *p,...)
{ (void)p; return (HRESULT)0x80004001u; }
static HRESULT options_workers(void *p,UINT minimum,UINT maximum)
{
    if (!maximum || maximum>16 || minimum>maximum) return PIN_INVALID;
    SHELL_SCHEDULER *s=options_parent(p);
    scheduler_lock(s);
    s->limit=maximum;
    scheduler_unlock(s);
    return S_OK;
}
static HRESULT scheduler_add2(SHELL_SCHEDULER *s, RUNNABLE *task,
    const SHELL_GUID *owner, ULONG_PTR param, DWORD priority, DWORD flags)
{
    if (flags & ~1u) return SHELL_E_NOTIMPL;
    return scheduler_add(s,task,owner,param,priority);
}

static HRESULT scheduler_create(const SHELL_GUID *iid,void **out)
{
    static const void *const methods[]={scheduler_query,component_add,component_release,
        scheduler_add,scheduler_remove,scheduler_count,scheduler_status,scheduler_add2};
    static const void *const options[]={options_query,options_add,options_release,
        options_max_workers,options_unsupported,options_workers,options_unsupported,options_unsupported};
    SHELL_SCHEDULER *s=CoTaskMemAlloc(sizeof(*s));
    if (!s) return PIN_NOMEM;
    *s=(SHELL_SCHEDULER){.base={methods,1,&scheduler_iid,3},.options=options,.limit=1};
    HRESULT hr=scheduler_query(s,iid,out);
    component_release(&s->base);
    return hr;
}
