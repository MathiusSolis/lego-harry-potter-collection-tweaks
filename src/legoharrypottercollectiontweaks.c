/*
 * LegoHarryPotterCollectionTweaks: fixes for LEGO Harry Potter Collection (Steam, harry1.exe / harry2.exe, DirectX 12).
 *
 * Pipeline stutter. The game ships its shaders compiled, but it creates each graphics pipeline while drawing, the first
 * time it needs it (harry1.exe 0x1405C7390: look up by hash; if missing, fill a description and call
 * ID3D12Device::CreateGraphicsPipelineState on the spot). The driver compiles it there and the frame waits.
 *
 * With AsyncPipelines = on, the description is copied and created on worker threads. Meanwhile the game's pipeline object
 * exists without a D3D12 pipeline (+0x20 = 0), a case the game already handles when it applies its state (0x1405C6830):
 * it leaves the context without a pipeline (+0xB0 = 0). It would still draw, so the draws of the context are skipped
 * until the pipeline is ready. Left for later: pipelines with depth test (objects) and those that blend over the picture
 * (effects, texts). The rest are opaque full-screen passes, whose absence would show as a black frame.
 *
 * Nothing in .text changes: only slots of two virtual tables, found by their RTTI names and checked.
 */
#define COBJMACROS
#include <initguid.h>
#include <windows.h>
#include <d3d12.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VERSION "0.0.1-dev"
#define NAME "LegoHarryPotterCollectionTweaks"
#define FIELD(p, off, type) (*(type volatile *)((char *)(p) + (off)))

static FILE *g_log;
static CRITICAL_SECTION g_log_cs;
static int g_async, g_log_pipelines, g_wait_ms;
static LARGE_INTEGER g_freq, g_start;
static volatile LONG g_skipped, g_pending, g_late;

static double Ms(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_start.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
}

/* the file is only flushed by the log thread: no disk work on the game's threads */
static void Log(const char *fmt, ...)
{
    va_list ap;
    if (!g_log)
        return;
    EnterCriticalSection(&g_log_cs);
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    LeaveCriticalSection(&g_log_cs);
}

static volatile LONG g_frames;

static DWORD WINAPI LogThread(void *arg)
{
    LONG last = 0, frames = 0;
    double t0 = Ms();
    (void)arg;
    for (;;) {
        LONG s = g_skipped;
        Sleep(500);
        if (g_log_pipelines && s != last)
            Log("%10.1f draws skipped so far: %ld, pending pipelines: %ld", Ms(), s, g_pending);
        last = s;
        if (g_log_pipelines && Ms() - t0 >= 5000.0) {
            LONG f = g_frames;
            Log("%10.1f fps %.1f, late pipelines %ld", Ms(), (f - frames) * 1000.0 / (Ms() - t0), g_late);
            frames = f;
            t0 = Ms();
        }
        EnterCriticalSection(&g_log_cs);
        fflush(g_log);
        LeaveCriticalSection(&g_log_cs);
    }
    return 0;
}

/* ---- background creation ---- */

typedef struct Job {
    struct Job *next;
    char *obj;                                    /* the game's d11::D3D12PipelineState_c, referenced */
    ID3D12Device *device;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;      /* deep copy */
    double queued;
    volatile LONG done;
    volatile LONG refs;                           /* worker + waiting game thread */
} Job;

typedef struct { char *obj; } Done;

static SRWLOCK g_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_work = CONDITION_VARIABLE_INIT, g_ready = CONDITION_VARIABLE_INIT;
static Job *g_head, *g_tail;
static char *g_done[4096];                        /* objects to release on a game thread */
static int g_ndone;

typedef unsigned char (*CreateFn)(void *obj);
typedef void (*ApplyFn)(void *ctx, int mode);
typedef uint64_t (*DrawFn)(void *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static CreateFn g_create;
static ApplyFn g_apply;
static DrawFn g_draw[4];
static DWORD g_tls;                               /* 1: the last state applied on this thread has no pipeline */

static void *Dup(const void *p, size_t n)
{
    void *q = n ? malloc(n) : NULL;
    if (q)
        memcpy(q, p, n);
    return q;
}

static void FreeJob(Job *j)
{
    D3D12_INPUT_ELEMENT_DESC *e = (D3D12_INPUT_ELEMENT_DESC *)j->desc.InputLayout.pInputElementDescs;
    if (InterlockedDecrement(&j->refs))
        return;
    for (UINT i = 0; e && i < j->desc.InputLayout.NumElements; i++)
        free((void *)e[i].SemanticName);
    free(e);
    free((void *)j->desc.VS.pShaderBytecode);
    free((void *)j->desc.PS.pShaderBytecode);
    if (j->desc.pRootSignature)
        ID3D12RootSignature_Release(j->desc.pRootSignature);
    if (j->device)
        ID3D12Device_Release(j->device);
    free(j);
}

static Job *MakeJob(char *obj, const D3D12_GRAPHICS_PIPELINE_STATE_DESC *d)
{
    Job *j = calloc(1, sizeof *j);
    D3D12_INPUT_ELEMENT_DESC *e = NULL;

    if (!j)
        return NULL;
    j->refs = 1;
    j->desc = *d;
    j->desc.InputLayout.pInputElementDescs = NULL;
    j->desc.VS.pShaderBytecode = Dup(d->VS.pShaderBytecode, d->VS.BytecodeLength);
    j->desc.PS.pShaderBytecode = Dup(d->PS.pShaderBytecode, d->PS.BytecodeLength);
    ID3D12RootSignature_AddRef(d->pRootSignature);
    if (d->InputLayout.NumElements) {
        e = Dup(d->InputLayout.pInputElementDescs, d->InputLayout.NumElements * sizeof *e);
        for (UINT i = 0; e && i < d->InputLayout.NumElements; i++)
            e[i].SemanticName = _strdup(e[i].SemanticName);
        j->desc.InputLayout.pInputElementDescs = e;
    }
    if (!j->desc.VS.pShaderBytecode || (d->PS.BytecodeLength && !j->desc.PS.pShaderBytecode) ||
        (d->InputLayout.NumElements && !e) ||
        FAILED(ID3D12RootSignature_GetDevice(d->pRootSignature, &IID_ID3D12Device, (void **)&j->device))) {
        FreeJob(j);
        return NULL;
    }
    j->obj = obj;
    return j;
}

static DWORD WINAPI Worker(void *arg)
{
    (void)arg;
    for (;;) {
        ID3D12PipelineState *pso = NULL;
        double t;
        HRESULT hr;
        Job *j;

        AcquireSRWLockExclusive(&g_lock);
        while (!g_head)
            SleepConditionVariableSRW(&g_work, &g_lock, INFINITE, 0);
        j = g_head;
        g_head = j->next;
        if (!g_head)
            g_tail = NULL;
        ReleaseSRWLockExclusive(&g_lock);

        t = Ms();
        hr = ID3D12Device_CreateGraphicsPipelineState(j->device, &j->desc, &IID_ID3D12PipelineState, (void **)&pso);
        if (SUCCEEDED(hr))
            InterlockedExchangePointer((void *volatile *)(j->obj + 0x20), pso);
        InterlockedDecrement(&g_pending);
        if (g_log_pipelines || FAILED(hr))
            Log("%10.1f background %7.2f ms, ready after %7.2f ms, depth %d%s", t, Ms() - t, Ms() - j->queued,
                (int)j->desc.DepthStencilState.DepthEnable, FAILED(hr) ? " FAILED" : "");

        AcquireSRWLockExclusive(&g_lock);
        if (g_ndone < (int)(sizeof g_done / sizeof *g_done))
            g_done[g_ndone++] = j->obj;           /* if the list is full the object just stays alive */
        InterlockedExchange(&j->done, 1);
        ReleaseSRWLockExclusive(&g_lock);
        WakeAllConditionVariable(&g_ready);
        FreeJob(j);
    }
    return 0;
}

/* the game's reference count is at +8 and its deleting destructor is the second virtual function */
static void ReleaseDone(void)
{
    char *list[64];
    int n;
    do {
        AcquireSRWLockExclusive(&g_lock);
        for (n = 0; n < 64 && g_ndone; n++)
            list[n] = g_done[--g_ndone];
        ReleaseSRWLockExclusive(&g_lock);
        for (int i = 0; i < n; i++)
            if (!InterlockedDecrement((volatile LONG *)(list[i] + 8)))
                ((void (*)(void *, int))(*(void ***)list[i])[1])(list[i], 1);
    } while (n == 64);
}

static int Blends(const D3D12_GRAPHICS_PIPELINE_STATE_DESC *d)
{
    for (UINT i = 0; i < d->NumRenderTargets && i < 8; i++)
        if (d->BlendState.RenderTarget[i].BlendEnable)
            return 1;
    return 0;
}

static unsigned char HookCreate(char *obj)
{
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC *d = FIELD(obj, 0x30, D3D12_GRAPHICS_PIPELINE_STATE_DESC *);
    static double window;
    static int waits;
    double t = Ms();
    Job *j = NULL;

    if (g_async) {
        ReleaseDone();
        if (d && (d->DepthStencilState.DepthEnable || Blends(d)) && d->pRootSignature && !d->StreamOutput.NumEntries &&
            !d->StreamOutput.NumStrides && !d->CachedPSO.CachedBlobSizeInBytes && !d->GS.BytecodeLength &&
            !d->HS.BytecodeLength && !d->DS.BytecodeLength)
            j = MakeJob(obj, d);
    }
    if (!j) {
        unsigned char r = g_create(obj);
        if (g_log_pipelines)
            Log("%10.1f in frame   %7.2f ms, depth %d, blend %d, inputs %u, targets %u, format %d, VS %u, PS %u, thread %lu%s",
                t, Ms() - t, d ? (int)d->DepthStencilState.DepthEnable : -1, d ? Blends(d) : -1,
                d ? d->InputLayout.NumElements : 0, d ? d->NumRenderTargets : 0, d ? (int)d->RTVFormats[0] : 0,
                d ? (unsigned)d->VS.BytecodeLength : 0, d ? (unsigned)d->PS.BytecodeLength : 0, GetCurrentThreadId(),
                r ? "" : " FAILED");
        return r;
    }

    InterlockedIncrement((volatile LONG *)(obj + 8));
    InterlockedIncrement(&g_pending);
    j->refs = 2;
    j->queued = t;
    AcquireSRWLockExclusive(&g_lock);
    if (g_head && !d->DepthStencilState.DepthEnable) {     /* few and cheap, texts among them: first */
        j->next = g_head;
        g_head = j;
    } else {
        if (g_tail)
            g_tail->next = j;
        else
            g_head = j;
        g_tail = j;
    }
    WakeConditionVariable(&g_work);
    /* a pipeline that the driver already has is ready at once: give it a moment, without adding up */
    if (t - window > 8.0) {
        window = t;
        waits = 3;
    }
    if (g_wait_ms > 0 && waits > 0 && !j->done && !SleepConditionVariableSRW(&g_ready, &g_lock, (DWORD)g_wait_ms, 0))
        waits--;
    if (!j->done)
        InterlockedIncrement(&g_late);
    ReleaseSRWLockExclusive(&g_lock);
    FreeJob(j);
    return 1;
}

static void HookApply(void *ctx, int mode)
{
    g_apply(ctx, mode);
    TlsSetValue(g_tls, (void *)(uintptr_t)(FIELD(ctx, 0xb0, void *) == NULL));
}

#define DRAW(n) \
    static uint64_t HookDraw##n(void *c, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t f, uint64_t g, uint64_t h) \
    { \
        if (!FIELD(c, 0xb0, void *) && TlsGetValue(g_tls)) { \
            InterlockedIncrement(&g_skipped); \
            return 0; \
        } \
        return g_draw[n](c, a, b, d, e, f, g, h); \
    }
DRAW(0)
DRAW(1)
DRAW(2)
DRAW(3)

/* the context's end of frame (submits the command list): only used to measure */
typedef uint64_t (*EndFn)(void *, uint64_t, uint64_t, uint64_t);
static EndFn g_end;

static uint64_t HookEnd(void *c, uint64_t a, uint64_t b, uint64_t d)
{
    static double last;
    uint64_t r = g_end(c, a, b, d);
    double t = Ms();
    if (last > 0.0 && t - last > 12.0)
        Log("%10.1f frame      %7.2f ms", t, t - last);
    last = t;
    InterlockedIncrement(&g_frames);
    return r;
}

/* ---- finding the virtual tables ---- */

static unsigned char *g_base;
static size_t g_size;

static int Section(const char *name, unsigned char **lo, unsigned char **hi)
{
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(g_base + ((const IMAGE_DOS_HEADER *)g_base)->e_lfanew);
    const IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++)
        if (!strncmp((const char *)s->Name, name, 8)) {
            *lo = g_base + s->VirtualAddress;
            *hi = *lo + s->Misc.VirtualSize;
            return 1;
        }
    return 0;
}

static void **FindVtable(const char *rtti)
{
    unsigned char *dlo, *dhi, *rlo, *rhi;
    size_t n = strlen(rtti) + 1;

    if (!Section(".data", &dlo, &dhi) || !Section(".rdata", &rlo, &rhi))
        return NULL;
    for (unsigned char *p = dlo; p + n < dhi; p += 8) {              /* type descriptor: vtable, spare, name */
        uint32_t td;
        if (memcmp(p, rtti, n))
            continue;
        td = (uint32_t)(p - 16 - g_base);
        for (unsigned char *c = rlo; c + 24 < rhi; c += 4) {         /* complete object locator */
            const uint32_t *w = (const uint32_t *)c;
            if (w[0] != 1 || w[1] != 0 || w[3] != td || w[5] != (uint32_t)(c - g_base))
                continue;
            for (unsigned char *v = rlo; v + 8 < rhi; v += 8)
                if (*(unsigned char **)v == c)
                    return (void **)(v + 8);
        }
    }
    return NULL;
}

static int Has(const void *fn, size_t within, const void *bytes, size_t n)
{
    const unsigned char *p = fn;
    if (p < g_base || p + within + n > g_base + g_size)
        return 0;
    for (size_t i = 0; i < within; i++)
        if (!memcmp(p + i, bytes, n))
            return 1;
    return 0;
}

static int SetSlot(void **slot, void *fn)
{
    DWORD old;
    if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old))
        return 0;
    InterlockedExchangePointer(slot, fn);
    VirtualProtect(slot, sizeof *slot, old, &old);
    return 1;
}

static void Install(void)
{
    /* mov rdi,[rcx+30] / mov rbx,rcx */
    static const unsigned char s_create[] = {0x48, 0x8b, 0x79, 0x30, 0x48, 0x8b, 0xd9};
    /* cmp qword [rax+20],rdi */
    static const unsigned char s_ready[] = {0x48, 0x39, 0x78, 0x20};
    /* mov rcx,[rsi+B0] */
    static const unsigned char s_current[] = {0x48, 0x8b, 0x8e, 0xb0, 0x00, 0x00, 0x00};
    static void *const hooks[4] = {(void *)HookDraw0, (void *)HookDraw1, (void *)HookDraw2, (void *)HookDraw3};
    static const int slots[4] = {0x110 / 8, 0x120 / 8, 0x128 / 8, 0x130 / 8};
    const IMAGE_NT_HEADERS *nt;
    void **pso, **ctx;
    SYSTEM_INFO si;
    int n;

    g_base = (unsigned char *)GetModuleHandleA(NULL);
    nt = (const IMAGE_NT_HEADERS *)(g_base + ((const IMAGE_DOS_HEADER *)g_base)->e_lfanew);
    g_size = nt->OptionalHeader.SizeOfImage;
    Log("exe time stamp 0x%08lX", nt->FileHeader.TimeDateStamp);
    pso = FindVtable(".?AVD3D12PipelineState_c@d11@@");
    ctx = FindVtable(".?AVD3D12Context_c@d11@@");
    if (!pso || !ctx) {
        Log("Pipelines: NOT installed (classes not found: different game code?)");
        return;
    }
    Log("pipeline class at exe+0x%llX, context class at exe+0x%llX", (unsigned long long)((char *)pso - (char *)g_base),
        (unsigned long long)((char *)ctx - (char *)g_base));
    if (!Has(pso[9], 0x20, s_create, sizeof s_create) || !Has(ctx[0x88 / 8], 0x80, s_ready, sizeof s_ready) ||
        !Has(ctx[0x88 / 8], 0x80, s_current, sizeof s_current)) {
        Log("Pipelines: NOT installed (the code is not the expected one)");
        return;
    }
    g_create = (CreateFn)pso[9];
    if (g_async) {
        g_apply = (ApplyFn)ctx[0x88 / 8];
        g_tls = TlsAlloc();
        for (int i = 0; i < 4; i++) {
            g_draw[i] = (DrawFn)ctx[slots[i]];
            SetSlot(&ctx[slots[i]], hooks[i]);
        }
        SetSlot(&ctx[0x88 / 8], (void *)HookApply);
        GetSystemInfo(&si);
        n = (int)si.dwNumberOfProcessors / 4;
        n = n < 1 ? 1 : n > 4 ? 4 : n;
        for (int i = 0; i < n; i++) {
            HANDLE h = CreateThread(NULL, 0, Worker, NULL, 0, NULL);
            SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);
            CloseHandle(h);
        }
        Log("%d worker threads, wait %d ms", n, g_wait_ms);
    }
    if (g_log_pipelines) {
        g_end = (EndFn)ctx[0x18 / 8];
        SetSlot(&ctx[0x18 / 8], (void *)HookEnd);
    }
    SetSlot(&pso[9], (void *)HookCreate);
    Log("Pipelines: %s", g_async ? "created in the background" : "as the original game, only measured");
}

static int IniOn(const char *ini, const char *section, const char *key, const char *def)
{
    char buf[32];
    GetPrivateProfileStringA(section, key, def, buf, sizeof buf, ini);
    return !_strnicmp(buf, "on", 2) || buf[0] == '1' || !_strnicmp(buf, "yes", 3) || !_strnicmp(buf, "true", 4);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    char path[MAX_PATH], ini[MAX_PATH + 48], logp[MAX_PATH + 48], *slash;
    (void)reserved;

    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;
    DisableThreadLibraryCalls(inst);
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_start);
    InitializeCriticalSection(&g_log_cs);
    GetModuleFileNameA(inst, path, MAX_PATH);
    slash = strrchr(path, '\\');
    if (slash)
        *slash = '\0';
    snprintf(ini, sizeof ini, "%s\\" NAME ".ini", path);
    snprintf(logp, sizeof logp, "%s\\" NAME ".log", path);
    g_log = fopen(logp, "w");
    g_async = IniOn(ini, NAME, "AsyncPipelines", "on");
    g_wait_ms = (int)GetPrivateProfileIntA(NAME, "WaitMs", 1, ini);
    g_log_pipelines = IniOn(ini, "Debug", "LogPipelines", "off");
    Log(NAME " " VERSION);
    Install();
    if (g_log) {
        fflush(g_log);
        CloseHandle(CreateThread(NULL, 0, LogThread, NULL, 0, NULL));
    }
    return TRUE;
}
