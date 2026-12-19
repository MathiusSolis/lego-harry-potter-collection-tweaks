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
 * PreparePipelines = on gets ahead of the game. It loads the shaders of an area well before drawing with them (26 s in
 * the median, measured in the first level), always as a vertex + pixel pair, and it uses very few combinations of states:
 * the two most common ones are learnt while playing, and every pair is compiled with them when nothing else is waiting.
 * The guess does not need to be exact: with the same shaders already compiled, another variant takes 1 ms (layout) or
 * about half the time (blend, depth) instead of 24 ms.
 *
 * The full-screen passes are in the exe, loaded at start-up, and share one recipe (no depth, no blending, the same
 * layout); only the formats of the picture change, so they are prepared with the ones the game uses.
 *
 * Upload memory stutter. For every texture it streams, the game creates an upload buffer, uses it once and releases it:
 * thousands of them, of a few sizes. The big ones (2 MB and more) get memory of their own from the driver, which takes
 * and frees it holding a lock that recording commands also needs: the frame waits 10 to 20 ms. With
 * ReuseUploadMemory = on they are kept and handed out again. A buffer is free when only the mod holds it: the game
 * releases it when the GPU has finished with it.
 *
 * Frame rate (Years 1-4). At start-up the game reads the constant 1/60 (harry1.exe 0x1404FE883) and stores it as the
 * shortest time a frame may last. With FrameRate the instruction reads another value, kept in memory near the exe.
 *
 * Nothing else in .text changes: only slots of two virtual tables, found by their RTTI names and checked.
 */
#define COBJMACROS
#define _WIN32_WINNT 0x0601                      /* QueryDisplayConfig */
#define WIDL_C_INLINE_WRAPPERS                   /* for the calls that return a structure (GetDesc) */
#include <initguid.h>
#include <windows.h>
#include <psapi.h>
#include <d3d12.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VERSION "0.1"
#define NAME "LegoHarryPotterCollectionTweaks"
#define FIELD(p, off, type) (*(type volatile *)((char *)(p) + (off)))

static unsigned char *g_base;                     /* the exe in memory */
static size_t g_size;
static FILE *g_log;
static int g_sample;
static CRITICAL_SECTION g_log_cs;
static int g_async, g_log_pipelines, g_wait_ms, g_prepare, g_reuse;
static volatile LONG g_upload_new, g_upload_reused;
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
static volatile LONG g_copies, g_copy_us;

static volatile LONG g_prepared, g_created;
static int PairCount(void), StateCount(void);

static unsigned MemoryMb(void)
{
    PROCESS_MEMORY_COUNTERS c = {.cb = sizeof c};
    return K32GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c) ? (unsigned)(c.WorkingSetSize >> 20) : 0;
}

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
            Log("%10.1f fps %.1f, late pipelines %ld, prepared %ld of %d pairs, states %d, upload buffers new %ld reused %ld, memory %u MB", Ms(),
                (f - frames) * 1000.0 / (Ms() - t0), g_late, g_prepared, PairCount(), StateCount(),
                g_upload_new, g_upload_reused, MemoryMb());
            frames = f;
            if (g_sample)
                Log("%10.1f copies %ld, %.1f ms in all", Ms(), g_copies, g_copy_us / 1000.0);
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
static int SetSlot(void **slot, void *fn);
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

/* ---- getting ahead: pairs of shaders the game has loaded, states it uses ---- */

typedef struct {
    D3D12_BLEND_DESC blend;
    D3D12_RASTERIZER_DESC raster;
    D3D12_DEPTH_STENCIL_DESC depth;
    D3D12_PRIMITIVE_TOPOLOGY_TYPE topology;
    D3D12_INDEX_BUFFER_STRIP_CUT_VALUE strip;
    DXGI_FORMAT formats[8], dsv;
    DXGI_SAMPLE_DESC sample;
    UINT mask, targets;
} State;

typedef struct {
    unsigned long long vsid, psid;
    void *vs, *ps;                                /* copies, kept */
    size_t vslen, pslen;
    uint64_t done;                                /* one bit per state */
    int screen;                                   /* loaded at start-up: full-screen passes; next recipe to prepare */
} Pair;

typedef struct { unsigned long long id; void *code; size_t len; } LastVs;

static Pair g_pairs[4096];
static int g_npairs;
static State g_states[64];
static int g_uses[64], g_nstates, g_top[2] = {-1, -1};
static int g_warm_left, g_warm_active, g_warm_max;    /* g_warm_left: there may be something to prepare */
static ID3D12Device *g_device;
static DWORD g_tls_vs;

static int PairCount(void)
{
    return g_npairs;
}

static int StateCount(void)
{
    return g_nstates;
}

/* DXBC container: "DXBC", 16-byte digest */
static unsigned long long Digest(const void *p, size_t n)
{
    unsigned long long d = 0;
    if (p && n > 32 && !memcmp(p, "DXBC", 4))
        memcpy(&d, (const char *)p + 4, 8);
    return d;
}

/* an input layout that fits the vertex shader, from its input signature (ISG1). The game's real one depends on the mesh */
static int GuessLayout(const unsigned char *c, size_t len, D3D12_INPUT_ELEMENT_DESC *out, int max)
{
    static const DXGI_FORMAT f[3][4] = {
        {DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R32G32_UINT, DXGI_FORMAT_R32G32B32_UINT, DXGI_FORMAT_R32G32B32A32_UINT},
        {DXGI_FORMAT_R32_SINT, DXGI_FORMAT_R32G32_SINT, DXGI_FORMAT_R32G32B32_SINT, DXGI_FORMAT_R32G32B32A32_SINT},
        {DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT}};
    const uint32_t *h = (const uint32_t *)c;
    uint32_t parts = h[7];

    for (uint32_t i = 0; i < parts && 32 + 4 * (size_t)i + 4 <= len; i++) {
        uint32_t off = h[8 + i], size, count, first;
        const unsigned char *d;
        int n = 0;
        if ((size_t)off + 16 > len || memcmp(c + off, "ISG1", 4))
            continue;
        memcpy(&size, c + off + 4, 4);
        d = c + off + 8;
        if ((size_t)off + 8 + size > len)
            return -1;
        memcpy(&count, d, 4);
        memcpy(&first, d + 4, 4);
        if (count > 32 || (size_t)first + 32 * (size_t)count > size)
            return -1;
        for (uint32_t k = 0; k < count; k++) {
            uint32_t e[6];
            int comps = 0;
            memcpy(e, d + first + 32 * k, sizeof e);
            if (e[3])                             /* system value (vertex id...): not in the layout */
                continue;
            if (n >= max || e[1] >= size || e[4] < 1 || e[4] > 3)
                return -1;
            while (comps < 4 && (d[first + 32 * k + 24] >> comps & 1))
                comps++;
            if (!comps)
                return -1;
            memset(&out[n], 0, sizeof out[n]);
            out[n].SemanticName = (const char *)d + e[1];
            out[n].SemanticIndex = e[2];
            out[n].Format = f[e[4] - 1][comps - 1];
            out[n].AlignedByteOffset = D3D12_APPEND_ALIGNED_ELEMENT;
            n++;
        }
        return n;
    }
    return -1;
}

/* the states of the full-screen passes; formats: picture (HDR and final, with and without depth buffer) and the five
 * targets of the first pass */
#define SCREEN_STATES 5
static void ScreenState(int k, State *s)
{
    static const DXGI_FORMAT five[5] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                        DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R8_UNORM};
    static const D3D12_DEPTH_STENCILOP_DESC keep = {D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP,
                                                    D3D12_COMPARISON_FUNC_ALWAYS};
    memset(s, 0, sizeof *s);
    for (int i = 0; i < 8; i++) {
        D3D12_RENDER_TARGET_BLEND_DESC *b = &s->blend.RenderTarget[i];
        b->SrcBlend = b->SrcBlendAlpha = D3D12_BLEND_ONE;
        b->DestBlend = b->DestBlendAlpha = D3D12_BLEND_ZERO;
        b->BlendOp = b->BlendOpAlpha = D3D12_BLEND_OP_ADD;
        b->LogicOp = D3D12_LOGIC_OP_NOOP;
        b->RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    s->raster.FillMode = D3D12_FILL_MODE_SOLID;
    s->raster.CullMode = D3D12_CULL_MODE_NONE;
    s->raster.DepthClipEnable = TRUE;
    s->depth.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    s->depth.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    s->depth.StencilReadMask = s->depth.StencilWriteMask = 0xff;
    s->depth.FrontFace = s->depth.BackFace = keep;
    s->topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    s->mask = 0xffffffffu;
    s->sample.Count = 1;
    s->targets = k == 4 ? 5 : 1;
    if (k == 4)
        memcpy(s->formats, five, sizeof five);
    else
        s->formats[0] = k & 1 ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;
    s->dsv = k >= 2 ? DXGI_FORMAT_D24_UNORM_S8_UINT : DXGI_FORMAT_UNKNOWN;
}

/* number of outputs of a pixel shader, from its output signature (OSG1) */
static int Outputs(const unsigned char *c, size_t len)
{
    uint32_t parts = ((const uint32_t *)c)[7], off, count;
    for (uint32_t i = 0; i < parts && 36 + 4 * (size_t)i <= len; i++) {
        memcpy(&off, c + 32 + 4 * i, 4);
        if ((size_t)off + 12 <= len && !memcmp(c + off, "OSG1", 4)) {
            memcpy(&count, c + off + 8, 4);
            return (int)count;
        }
    }
    return 0;
}

/* g_lock held: the next pair to prepare, the last loaded ones first */
static int NextWarm(Pair *pair, State *state)
{
    if (!g_warm_left || !g_device || g_warm_active >= g_warm_max)
        return 0;
    for (int i = 0; i < g_npairs; i++)
        while (g_pairs[i].screen && g_pairs[i].screen <= SCREEN_STATES) {
            int k = g_pairs[i].screen++ - 1;
            if (k == 4 && Outputs(g_pairs[i].ps, g_pairs[i].pslen) < 2)
                continue;
            *pair = g_pairs[i];
            ScreenState(k, state);
            g_warm_active++;
            return 1;
        }
    for (int k = 0; k < 2; k++) {
        if (g_top[k] < 0)
            continue;
        for (int i = g_npairs - 1; i >= 0; i--)
            if (!g_pairs[i].screen && !(g_pairs[i].done >> g_top[k] & 1)) {
                g_pairs[i].done |= 1ull << g_top[k];
                *pair = g_pairs[i];
                *state = g_states[g_top[k]];
                g_warm_active++;
                return 1;
            }
    }
    g_warm_left = 0;
    return 0;
}

static void Warm(const Pair *p, const State *s)
{
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d;
    D3D12_INPUT_ELEMENT_DESC e[32];
    ID3D12PipelineState *pso = NULL;
    ID3D12RootSignature *root = NULL;
    double t = Ms();
    int n = GuessLayout(p->vs, p->vslen, e, 32);
    HRESULT hr = E_FAIL;

    if (n >= 0 && SUCCEEDED(ID3D12Device_CreateRootSignature(g_device, 0, p->vs, p->vslen, &IID_ID3D12RootSignature,
                                                             (void **)&root))) {
        memset(&d, 0, sizeof d);
        d.pRootSignature = root;
        d.VS.pShaderBytecode = p->vs;
        d.VS.BytecodeLength = p->vslen;
        d.PS.pShaderBytecode = p->ps;
        d.PS.BytecodeLength = p->pslen;
        d.BlendState = s->blend;
        d.SampleMask = s->mask;
        d.RasterizerState = s->raster;
        d.DepthStencilState = s->depth;
        d.InputLayout.pInputElementDescs = n ? e : NULL;
        d.InputLayout.NumElements = (UINT)n;
        d.IBStripCutValue = s->strip;
        d.PrimitiveTopologyType = s->topology;
        d.NumRenderTargets = s->targets;
        memcpy(d.RTVFormats, s->formats, sizeof d.RTVFormats);
        d.DSVFormat = s->dsv;
        d.SampleDesc = s->sample;
        hr = ID3D12Device_CreateGraphicsPipelineState(g_device, &d, &IID_ID3D12PipelineState, (void **)&pso);
        ID3D12RootSignature_Release(root);
    }
    /* the pipeline is kept: the driver shares its compiled shaders with the real ones */
    if (SUCCEEDED(hr))
        InterlockedIncrement(&g_prepared);
    if (g_log_pipelines)
        Log("%10.1f prepared   %7.2f ms, vs %016llx ps %016llx, inputs %d%s", t, Ms() - t, p->vsid, p->psid, n,
            FAILED(hr) ? " FAILED" : "");
}

static void PairLoaded(unsigned long long vsid, const void *vs, size_t vslen, const void *ps, size_t pslen)
{
    int added = 0;
    unsigned long long psid = Digest(ps, pslen);
    int known = !psid;

    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < g_npairs && !known; i++)
        known = g_pairs[i].vsid == vsid && g_pairs[i].psid == psid;
    if (!known && g_npairs < (int)(sizeof g_pairs / sizeof *g_pairs)) {
        Pair *p = &g_pairs[g_npairs];
        p->ps = Dup(ps, pslen);
        p->vs = Dup(vs, vslen);
        if (p->ps && p->vs) {
            p->vsid = vsid;
            p->psid = psid;
            p->screen = !g_created;
            p->vslen = vslen;
            p->pslen = pslen;
            g_npairs++;
            g_warm_left = added = 1;
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
    if (added)
        WakeAllConditionVariable(&g_work);
}

/* the game creates a pipeline: learn its states */
static void Learn(const D3D12_GRAPHICS_PIPELINE_STATE_DESC *d)
{
    unsigned long long vsid = Digest(d->VS.pShaderBytecode, d->VS.BytecodeLength);
    unsigned long long psid = Digest(d->PS.pShaderBytecode, d->PS.BytecodeLength);
    int i, top[2] = {-1, -1};
    State s;

    memset(&s, 0, sizeof s);
    s.blend = d->BlendState;
    s.raster = d->RasterizerState;
    s.depth = d->DepthStencilState;
    s.topology = d->PrimitiveTopologyType;
    s.strip = d->IBStripCutValue;
    memcpy(s.formats, d->RTVFormats, sizeof s.formats);
    s.dsv = d->DSVFormat;
    s.sample = d->SampleDesc;
    s.mask = d->SampleMask;
    s.targets = d->NumRenderTargets;
    AcquireSRWLockExclusive(&g_lock);
    if (!g_device)
        ID3D12RootSignature_GetDevice(d->pRootSignature, &IID_ID3D12Device, (void **)&g_device);
    for (i = 0; i < g_nstates && memcmp(&g_states[i], &s, sizeof s); i++)
        ;
    if (i < (int)(sizeof g_states / sizeof *g_states)) {
        if (i == g_nstates)
            g_states[g_nstates++] = s;
        g_uses[i]++;
        for (int k = 0; k < g_npairs; k++)
            if (g_pairs[k].vsid == vsid && g_pairs[k].psid == psid) {
                g_pairs[k].done |= 1ull << i;
                break;
            }
        for (int k = 0; k < g_nstates; k++) {
            if (g_uses[k] < 3)
                continue;
            if (top[0] < 0 || g_uses[k] > g_uses[top[0]]) {
                top[1] = top[0];
                top[0] = k;
            } else if (top[1] < 0 || g_uses[k] > g_uses[top[1]])
                top[1] = k;
        }
        if (top[0] != g_top[0] || top[1] != g_top[1]) {
            g_top[0] = top[0];
            g_top[1] = top[1];
            g_warm_left = 1;
        }
    }
    i = g_warm_left;
    ReleaseSRWLockExclusive(&g_lock);
    if (i)
        WakeAllConditionVariable(&g_work);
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
        while (!g_head) {
            Pair pair;
            State state;
            if (NextWarm(&pair, &state)) {
                ReleaseSRWLockExclusive(&g_lock);
                Warm(&pair, &state);
                AcquireSRWLockExclusive(&g_lock);
                g_warm_active--;
                continue;
            }
            SleepConditionVariableSRW(&g_work, &g_lock, INFINITE, 0);
        }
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

/* ---- upload buffers: kept and handed out again ---- */

typedef HRESULT (STDMETHODCALLTYPE *CommittedFn)(void *, const D3D12_HEAP_PROPERTIES *, D3D12_HEAP_FLAGS,
    const D3D12_RESOURCE_DESC *, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE *, REFIID, void **);

#define UPLOAD_MIN   (1024 * 1024)                /* smaller ones share memory blocks and cost nothing */
#define UPLOAD_TOTAL (192ull * 1024 * 1024)

typedef struct { ID3D12Resource *res; uint64_t size, align; D3D12_RESOURCE_FLAGS rflags; D3D12_HEAP_FLAGS hflags; } Upload;

static CommittedFn g_create_committed;
static SRWLOCK g_upload_lock = SRWLOCK_INIT;
static Upload g_uploads[128];
static int g_nuploads;
static uint64_t g_upload_bytes;

static HRESULT STDMETHODCALLTYPE HookCreateCommitted(void *d, const D3D12_HEAP_PROPERTIES *h, D3D12_HEAP_FLAGS f,
    const D3D12_RESOURCE_DESC *r, D3D12_RESOURCE_STATES st, const D3D12_CLEAR_VALUE *c, REFIID iid, void **out)
{
    HRESULT hr;
    int ours = out && h && r && h->Type == D3D12_HEAP_TYPE_UPLOAD && r->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
               r->Width >= UPLOAD_MIN && st == D3D12_RESOURCE_STATE_GENERIC_READ && d == (void *)g_device &&
               IsEqualGUID(iid, &IID_ID3D12Resource);

    if (ours) {
        AcquireSRWLockExclusive(&g_upload_lock);
        for (int i = 0; i < g_nuploads; i++) {
            Upload *u = &g_uploads[i];
            if (u->size != r->Width || u->align != r->Alignment || u->rflags != r->Flags || u->hflags != f)
                continue;
            if (ID3D12Resource_AddRef(u->res) == 2) {  /* the mod's reference and this new one: nobody else has it */
                *out = u->res;
                ReleaseSRWLockExclusive(&g_upload_lock);
                InterlockedIncrement(&g_upload_reused);
                return S_OK;
            }
            ID3D12Resource_Release(u->res);
        }
        ReleaseSRWLockExclusive(&g_upload_lock);
    }
    hr = g_create_committed(d, h, f, r, st, c, iid, out);
    if (ours && SUCCEEDED(hr) && *out) {
        InterlockedIncrement(&g_upload_new);
        AcquireSRWLockExclusive(&g_upload_lock);
        if (g_nuploads < (int)(sizeof g_uploads / sizeof *g_uploads) && g_upload_bytes + r->Width <= UPLOAD_TOTAL) {
            Upload *u = &g_uploads[g_nuploads++];
            u->res = *out;
            u->size = r->Width;
            u->align = r->Alignment;
            u->rflags = r->Flags;
            u->hflags = f;
            g_upload_bytes += r->Width;
            ID3D12Resource_AddRef(u->res);
        }
        ReleaseSRWLockExclusive(&g_upload_lock);
    }
    return hr;
}

static void ReuseUploads(void)
{
    void **v = *(void ***)g_device;
    g_create_committed = (CommittedFn)v[27];      /* ID3D12Device::CreateCommittedResource */
    if (SetSlot(&v[27], (void *)HookCreateCommitted))
        Log("Upload memory: reused");
    else
        Log("Upload memory: NOT reused (VirtualProtect failed)");
}

static int Blends(const D3D12_GRAPHICS_PIPELINE_STATE_DESC *d)
{
    for (UINT i = 0; i < d->NumRenderTargets && i < 8; i++)
        if (d->BlendState.RenderTarget[i].BlendEnable)
            return 1;
    return 0;
}

/* [Debug] LogShaders: when each shader is loaded and with which states it is used, to know if pipelines can be guessed */
static int g_log_shaders;

static uint32_t Fnv(uint32_t h, const void *p, size_t n)
{
    const unsigned char *b = p;
    while (n--)
        h = (h ^ *b++) * 0x01000193u;
    return h;
}

static void LogUse(double t, const D3D12_GRAPHICS_PIPELINE_STATE_DESC *d)
{
    uint32_t il = 0x811c9dc5u, fm = 0x811c9dc5u, bl, ra, de;
    for (UINT i = 0; i < d->InputLayout.NumElements; i++) {
        const D3D12_INPUT_ELEMENT_DESC *e = &d->InputLayout.pInputElementDescs[i];
        il = Fnv(il, e->SemanticName, strlen(e->SemanticName));
        il = Fnv(il, &e->SemanticIndex, sizeof *e - offsetof(D3D12_INPUT_ELEMENT_DESC, SemanticIndex));
    }
    bl = Fnv(Fnv(0x811c9dc5u, &d->BlendState, sizeof d->BlendState), &d->SampleMask, sizeof d->SampleMask);
    ra = Fnv(0x811c9dc5u, &d->RasterizerState, sizeof d->RasterizerState);
    de = Fnv(0x811c9dc5u, &d->DepthStencilState, sizeof d->DepthStencilState);
    fm = Fnv(Fnv(fm, &d->NumRenderTargets, sizeof d->NumRenderTargets), d->RTVFormats, sizeof d->RTVFormats);
    fm = Fnv(Fnv(fm, &d->DSVFormat, sizeof d->DSVFormat), &d->SampleDesc, sizeof d->SampleDesc);
    fm = Fnv(fm, &d->IBStripCutValue, sizeof d->IBStripCutValue);
    Log("%10.1f use vs %016llx ps %016llx layout %08x blend %08x raster %08x depth %08x formats %08x topology %d "
        "(targets %u, depth %d, blended %d, inputs %u)", t, Digest(d->VS.pShaderBytecode, d->VS.BytecodeLength),
        Digest(d->PS.pShaderBytecode, d->PS.BytecodeLength), il, bl, ra, de, fm, (int)d->PrimitiveTopologyType,
        d->NumRenderTargets, (int)d->DepthStencilState.DepthEnable, Blends(d), d->InputLayout.NumElements);
}

typedef uint64_t (*LoadedFn)(void *, uint64_t, uint64_t, uint64_t);
static LoadedFn g_loaded[2];

static void ShaderLoaded(int pixel, char *shader)
{
    const char *kind = pixel ? "ps" : "vs";
    const void *p = FIELD(shader, 0xc8, void *);
    int n = FIELD(shader, 0xd0, int);

    if (g_prepare && p && n > 32) {
        LastVs *v = TlsGetValue(g_tls_vs);
        if (!v) {
            v = calloc(1, sizeof *v);
            TlsSetValue(g_tls_vs, v);
        }
        if (v && pixel && v->code)
            PairLoaded(v->id, v->code, v->len, p, (size_t)n);
        else if (v && !pixel) {
            free(v->code);
            v->id = Digest(p, (size_t)n);
            v->len = (size_t)n;
            v->code = v->id ? Dup(p, v->len) : NULL;
        }
    }
    if (!g_log_shaders)
        return;
    Log("%10.1f load %s %016llx %d bytes, thread %lu", Ms(), kind, Digest(p, n > 0 ? (size_t)n : 0), n,
        GetCurrentThreadId());
}

static uint64_t HookLoadedVs(void *o, uint64_t a, uint64_t b, uint64_t c)
{
    ShaderLoaded(0, o);
    return g_loaded[0](o, a, b, c);
}

static uint64_t HookLoadedPs(void *o, uint64_t a, uint64_t b, uint64_t c)
{
    ShaderLoaded(1, o);
    return g_loaded[1](o, a, b, c);
}

static unsigned char HookCreate(char *obj)
{
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC *d = FIELD(obj, 0x30, D3D12_GRAPHICS_PIPELINE_STATE_DESC *);
    static double window;
    static int waits;
    double t = Ms();
    Job *j = NULL;

    if (g_log_shaders && d)
        LogUse(t, d);
    if (!g_created && d && d->pRootSignature) {
        AcquireSRWLockExclusive(&g_lock);
        if (!g_device)
            ID3D12RootSignature_GetDevice(d->pRootSignature, &IID_ID3D12Device, (void **)&g_device);
        ReleaseSRWLockExclusive(&g_lock);
        if (!InterlockedExchange(&g_created, 1) && g_reuse && g_device)
            ReuseUploads();
        WakeAllConditionVariable(&g_work);
    }
    if (g_async) {
        ReleaseDone();
        if (d && (d->DepthStencilState.DepthEnable || Blends(d)) && d->pRootSignature && !d->StreamOutput.NumEntries &&
            !d->StreamOutput.NumStrides && !d->CachedPSO.CachedBlobSizeInBytes && !d->GS.BytecodeLength &&
            !d->HS.BytecodeLength && !d->DS.BytecodeLength)
            j = MakeJob(obj, d);
        if (j && g_prepare && d->DepthStencilState.DepthEnable)
            Learn(d);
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

/* [Debug] SampleSlowFrames: also which image copies are slow to record, and what they copy */
typedef void (STDMETHODCALLTYPE *CopyRegionFn)(void *, const D3D12_TEXTURE_COPY_LOCATION *, UINT, UINT, UINT,
                                               const D3D12_TEXTURE_COPY_LOCATION *, const D3D12_BOX *);
typedef void (STDMETHODCALLTYPE *CopyResourceFn)(void *, ID3D12Resource *, ID3D12Resource *);
static CopyRegionFn g_copy_region;
static CopyResourceFn g_copy_resource;

static int Describe(char *out, size_t n, ID3D12Resource *r)
{
    D3D12_RESOURCE_DESC d = ID3D12Resource_GetDesc(r);
    D3D12_HEAP_PROPERTIES h = {0};
    D3D12_HEAP_FLAGS f = 0;
    ID3D12Resource_GetHeapProperties(r, &h, &f);
    return snprintf(out, n, "%p dim %d %llux%ux%u mips %u format %d samples %u flags %x layout %d heap %d", (void *)r,
                    (int)d.Dimension, (unsigned long long)d.Width, d.Height, d.DepthOrArraySize, d.MipLevels, (int)d.Format,
                    d.SampleDesc.Count, (unsigned)d.Flags, (int)d.Layout, (int)h.Type);
}

static void CopyDone(double t, const char *kind, ID3D12Resource *dst, UINT di, ID3D12Resource *src, UINT si,
                     const D3D12_BOX *box, void *caller)
{
    double ms = Ms() - t;
    char a[160], b[160], c[80] = "";
    InterlockedIncrement(&g_copies);
    InterlockedExchangeAdd(&g_copy_us, (LONG)(ms * 1000.0));
    if (ms < 2.0)
        return;
    Describe(a, sizeof a, dst);
    Describe(b, sizeof b, src);
    if (box)
        snprintf(c, sizeof c, " box %u,%u,%u-%u,%u,%u", box->left, box->top, box->front, box->right, box->bottom, box->back);
    Log("%10.1f copy %s %7.2f ms to [%s] #%u from [%s] #%u%s, caller exe+%llX", t, kind, ms, a, di, b, si, c,
        (unsigned long long)((char *)caller - (char *)g_base));
}

static void STDMETHODCALLTYPE HookCopyRegion(void *l, const D3D12_TEXTURE_COPY_LOCATION *dst, UINT x, UINT y, UINT z,
                                             const D3D12_TEXTURE_COPY_LOCATION *src, const D3D12_BOX *box)
{
    double t = Ms();
    g_copy_region(l, dst, x, y, z, src, box);
    CopyDone(t, "region", dst->pResource, dst->SubresourceIndex, src->pResource, src->SubresourceIndex, box,
             __builtin_return_address(0));
}

static void STDMETHODCALLTYPE HookCopyResource(void *l, ID3D12Resource *dst, ID3D12Resource *src)
{
    double t = Ms();
    g_copy_resource(l, dst, src);
    CopyDone(t, "all", dst, 0, src, 0, NULL, __builtin_return_address(0));
}

/* ... and the video memory the game asks for and gives back: the driver does it holding a lock the drawing needs */
typedef HRESULT (STDMETHODCALLTYPE *HeapFn)(void *, const D3D12_HEAP_DESC *, REFIID, void **);
typedef ULONG (STDMETHODCALLTYPE *ReleaseFn)(void *);
static CommittedFn g_committed;
static HeapFn g_heap;
static ReleaseFn g_release_res, g_release_heap;

static ULONG STDMETHODCALLTYPE HookReleaseRes(void *o)
{
    double t = Ms(), ms;
    ULONG n = g_release_res(o);
    ms = Ms() - t;
    if (!n && ms > 0.3)
        Log("%10.1f memory free resource %p %7.2f ms, thread %lu", t, o, ms, GetCurrentThreadId());
    return n;
}

static ULONG STDMETHODCALLTYPE HookReleaseHeap(void *o)
{
    double t = Ms();
    ULONG n = g_release_heap(o);
    if (!n)
        Log("%10.1f memory free heap %p %7.2f ms, thread %lu", t, o, Ms() - t, GetCurrentThreadId());
    return n;
}

static HRESULT STDMETHODCALLTYPE HookCommitted(void *d, const D3D12_HEAP_PROPERTIES *h, D3D12_HEAP_FLAGS f,
    const D3D12_RESOURCE_DESC *r, D3D12_RESOURCE_STATES st, const D3D12_CLEAR_VALUE *c, REFIID iid, void **out)
{
    double t = Ms(), ms;
    HRESULT hr = g_committed(d, h, f, r, st, c, iid, out);
    ms = Ms() - t;
    Log("%10.1f memory new resource %p %7.2f ms, heap type %d flags %x, dim %d %llux%ux%u mips %u format %d flags %x, "
        "thread %lu, caller exe+%llX", t, out ? *out : NULL, ms, (int)h->Type, (unsigned)f, (int)r->Dimension,
        (unsigned long long)r->Width, r->Height, r->DepthOrArraySize, r->MipLevels, (int)r->Format, (unsigned)r->Flags,
        GetCurrentThreadId(), (unsigned long long)((char *)__builtin_return_address(0) - (char *)g_base));
    if (SUCCEEDED(hr) && out && *out && !g_release_res) {
        void **v = *(void ***)*out;
        g_release_res = (ReleaseFn)v[2];
        SetSlot(&v[2], (void *)HookReleaseRes);
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE HookHeap(void *d, const D3D12_HEAP_DESC *h, REFIID iid, void **out)
{
    double t = Ms(), ms;
    HRESULT hr = g_heap(d, h, iid, out);
    ms = Ms() - t;
    Log("%10.1f memory new heap %p %7.2f ms, %.1f MB, heap type %d flags %x align %llu, thread %lu, caller exe+%llX", t,
        out ? *out : NULL, ms, h->SizeInBytes / 1048576.0, (int)h->Properties.Type, (unsigned)h->Flags,
        (unsigned long long)h->Alignment, GetCurrentThreadId(),
        (unsigned long long)((char *)__builtin_return_address(0) - (char *)g_base));
    if (SUCCEEDED(hr) && out && *out && !g_release_heap) {
        void **v = *(void ***)*out;
        g_release_heap = (ReleaseFn)v[2];
        SetSlot(&v[2], (void *)HookReleaseHeap);
    }
    return hr;
}

static void WatchMemory(void)
{
    void **v = *(void ***)g_device;
    g_committed = (CommittedFn)v[27];
    g_heap = (HeapFn)v[28];
    SetSlot(&v[27], (void *)HookCommitted);
    SetSlot(&v[28], (void *)HookHeap);
    Log("video memory: watched");
}

static void WatchCopies(void *ctx)
{
    void **v, *l = FIELD(ctx, 0xc8, void *);
    if (!l || g_copy_region)
        return;
    v = *(void ***)l;
    g_copy_resource = (CopyResourceFn)v[17];
    g_copy_region = (CopyRegionFn)v[16];
    SetSlot(&v[16], (void *)HookCopyRegion);
    SetSlot(&v[17], (void *)HookCopyResource);
    Log("image copies: watched");
}

static void HookApply(void *ctx, int mode)
{
    if (g_sample && !g_copy_region)
        WatchCopies(ctx);
    if (g_sample && !g_committed && g_device)
        WatchMemory();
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
static volatile LONG64 g_frame_start;             /* QueryPerformanceCounter at the last end of frame */
static volatile DWORD g_game_thread;

/* [Debug] SampleSlowFrames: while a frame takes longer than 10 ms, look every 1-2 ms at what its thread is doing */
static DWORD WINAPI SampleThread(void *arg)
{
    static DWORD64 stack[8][4096];
    static DWORD64 rip[8];
    static SIZE_T got[8];
    HANDLE h = NULL;
    DWORD tid = 0;
    (void)arg;
    for (;;) {
        LONG64 start = g_frame_start;
        int n = 0;
        Sleep(1);
        if (!start)
            continue;
        if (tid != g_game_thread) {
            if (h)
                CloseHandle(h);
            tid = g_game_thread;
            h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
        }
        while (h && n < 8 && g_frame_start == start) {
            LARGE_INTEGER now;
            CONTEXT c;
            double age;
            QueryPerformanceCounter(&now);
            age = (double)(now.QuadPart - start) * 1000.0 / (double)g_freq.QuadPart;
            if (age > 500.0)
                break;
            if (age > 10.0 && SuspendThread(h) != (DWORD)-1) {
                /* nothing here may take a lock the stopped thread could hold */
                c.ContextFlags = CONTEXT_CONTROL;
                got[n] = 0;
                if (GetThreadContext(h, &c)) {
                    rip[n] = c.Rip;
                    MEMORY_BASIC_INFORMATION mi;
                    if (VirtualQuery((void *)c.Rsp, &mi, sizeof mi)) {
                        SIZE_T len = (char *)mi.BaseAddress + mi.RegionSize - (char *)c.Rsp;
                        len = len < sizeof stack[n] ? len : sizeof stack[n];
                        memcpy(stack[n], (void *)c.Rsp, len & ~(SIZE_T)7);
                        got[n] = len & ~(SIZE_T)7;
                    }
                }
                ResumeThread(h);
                n += got[n] != 0;
            }
            Sleep(1);
        }
        for (int i = 0; i < n; i++) {
            char line[700], mod[MAX_PATH];
            HMODULE m = NULL, last = NULL;
            int len = 0, k = 0;
            for (SIZE_T j = 0; j <= got[i] / 8 && k < 22 && len < 600; j++) {
                DWORD64 a = j ? stack[i][j - 1] : rip[i];
                const char *b;
                if (a < 0x10000 || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &m))
                    continue;
                if ((unsigned char *)m != g_base && m == last)
                    continue;                     /* one entry per run of the same DLL; every address of the exe */
                last = m;
                if (!GetModuleFileNameA(m, mod, sizeof mod))
                    continue;
                b = strrchr(mod, '\\');
                len += snprintf(line + len, sizeof line - (size_t)len, " %.14s+%llX", b ? b + 1 : mod,
                                (unsigned long long)(a - (DWORD64)m));
                k++;
            }
            Log("%10.1f sample %d/%d%s", (double)(start - g_start.QuadPart) * 1000.0 / (double)g_freq.QuadPart, i + 1, n,
                len ? line : " ?");
        }
    }
    return 0;
}

static uint64_t HookEnd(void *c, uint64_t a, uint64_t b, uint64_t d)
{
    static double last;
    uint64_t r = g_end(c, a, b, d);
    double t = Ms();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    g_game_thread = GetCurrentThreadId();
    InterlockedExchange64(&g_frame_start, now.QuadPart);
    if (last > 0.0 && t - last > 12.0)
        Log("%10.1f frame      %7.2f ms", t, t - last);
    last = t;
    InterlockedIncrement(&g_frames);
    return r;
}

/* ---- finding the virtual tables ---- */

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
        g_warm_max = n > 1 ? n - 1 : 1;           /* one is always free for what the game is waiting for */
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
        if (g_sample)
            CloseHandle(CreateThread(NULL, 0, SampleThread, NULL, 0, NULL));
    }
    SetSlot(&pso[9], (void *)HookCreate);
    if (g_log_shaders || g_prepare) {
        /* mov rax,[rcx+C8] */
        static const unsigned char s_code[] = {0x48, 0x8b, 0x81, 0xc8, 0x00, 0x00, 0x00};
        void **vs = FindVtable(".?AVD3D12VertexShader_c@d11@@"), **ps = FindVtable(".?AVD3D12PixelShader_c@d11@@");
        if (vs && ps && Has(vs[0x50 / 8], 0x10, s_code, sizeof s_code) && Has(ps[0x50 / 8], 0x10, s_code, sizeof s_code)) {
            g_tls_vs = TlsAlloc();
            g_loaded[0] = (LoadedFn)vs[0x50 / 8];
            g_loaded[1] = (LoadedFn)ps[0x50 / 8];
            SetSlot(&vs[0x50 / 8], (void *)HookLoadedVs);
            SetSlot(&ps[0x50 / 8], (void *)HookLoadedPs);
            Log("Pipelines: %s", g_prepare ? "also prepared when the shaders are loaded" : "shader loads logged");
        } else
            Log("Pipelines: NOT prepared in advance (shader classes not found)");
    }
    Log("Pipelines: %s", g_async ? "created in the background" : "as the original game, only measured");
}

/* ---- frame rate ---- */

/* memory within reach (2 GB) of the instruction that has to read it */
static void *AllocNear(const unsigned char *at, SIZE_T size)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    for (uintptr_t k = 1; k < 0x70000000u / si.dwAllocationGranularity; k++) {
        uintptr_t a = ((uintptr_t)at & ~((uintptr_t)si.dwAllocationGranularity - 1)) + k * si.dwAllocationGranularity;
        void *m = VirtualAlloc((void *)a, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (m)
            return m;
    }
    return NULL;
}

/* the refresh rate of the main screen, exact when the system gives it as a fraction (119.97...) */
static double ScreenRate(void)
{
    static DISPLAYCONFIG_PATH_INFO path[32];
    static DISPLAYCONFIG_MODE_INFO mode[64];
    UINT32 np = 32, nm = 64;
    double exact = 0.0;
    DEVMODEA dm;

    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, path, &nm, mode, NULL) == ERROR_SUCCESS)
        for (UINT32 i = 0; i < np; i++) {
            UINT32 k = path[i].sourceInfo.modeInfoIdx;
            DISPLAYCONFIG_RATIONAL r = path[i].targetInfo.refreshRate;
            if (r.Denominator && k < nm && mode[k].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE &&
                !mode[k].sourceMode.position.x && !mode[k].sourceMode.position.y)
                exact = (double)r.Numerator / r.Denominator;
        }
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    if (!EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dm))
        dm.dmDisplayFrequency = 0;
    Log("Screen: %.3f Hz exact, %lu Hz nominal", exact, dm.dmDisplayFrequency);
    if (exact >= 20.0 && exact < 1000.0)
        return exact;
    return dm.dmDisplayFrequency >= 20 ? (double)dm.dmDisplayFrequency : 60.0;
}

/* 0: the refresh rate of the screen; more than 0: that one, decimals allowed */
static double WantedRate(const char *ini)
{
    char buf[32];
    double v;

    GetPrivateProfileStringA(NAME, "FrameRate", "0", buf, sizeof buf, ini);
    for (char *c = buf; *c; c++)
        if (*c == ',')
            *c = '.';
    v = atof(buf);
    return v > 0.0 ? (v < 10.0 ? 10.0 : v) : ScreenRate();
}

/* call [rax+28] / movss xmm1,[1/60] / mov rcx,rbx / call <store the shortest frame time> */
static void SetFrameRate(const char *ini)
{
    unsigned char *lo, *hi, *found = NULL;
    double fps = WantedRate(ini);
    float *value;
    int count = 0, other = 0;
    int32_t rel;
    DWORD old;

    if (!Section(".text", &lo, &hi))
        return;
    for (unsigned char *p = lo; p + 20 < hi; p++) {
        const unsigned char *c;
        if (p[0] != 0xff || p[1] != 0x50 || p[2] != 0x28 || p[3] != 0xf3 || p[4] != 0x0f || p[5] != 0x10 || p[6] != 0x0d ||
            p[11] != 0x48 || p[12] != 0x8b || p[13] != 0xcb || p[14] != 0xe8)
            continue;
        memcpy(&rel, p + 7, 4);
        c = p + 11 + rel;
        if (c < g_base || c + 4 > g_base + g_size) {
            other++;                              /* it already reads from outside the exe: another mod */
            continue;
        }
        if (*(const float *)c < 1.0f / 60.5f || *(const float *)c > 1.0f / 59.5f)
            continue;
        found = p + 7;
        count++;
    }
    if (count != 1) {
        Log(other && !count ? "Frame rate: NOT changed (another mod already does)" :
                              "Frame rate: NOT changed (the code was not found)");
        return;
    }
    value = AllocNear(g_base + g_size, 4096);
    if (!value || !VirtualProtect(found, 4, PAGE_EXECUTE_READWRITE, &old)) {
        Log("Frame rate: NOT changed (no memory near the exe)");
        return;
    }
    *value = (float)(1.0 / fps);
    rel = (int32_t)((unsigned char *)value - (found + 4));
    memcpy(found, &rel, 4);
    VirtualProtect(found, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), found, 4);
    Log("Frame rate: up to %.3f fps (found at exe+0x%llX)", fps, (unsigned long long)(found - g_base));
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
    g_reuse = IniOn(ini, NAME, "ReuseUploadMemory", "on");
    g_prepare = g_async && IniOn(ini, NAME, "PreparePipelines", "on");
    g_wait_ms = (int)GetPrivateProfileIntA(NAME, "WaitMs", 1, ini);
    g_log_pipelines = IniOn(ini, "Debug", "LogPipelines", "off");
    g_log_shaders = IniOn(ini, "Debug", "LogShaders", "off");
    g_sample = IniOn(ini, "Debug", "SampleSlowFrames", "off");
    Log(NAME " " VERSION);
    Install();
    SetFrameRate(ini);
    if (g_log) {
        fflush(g_log);
        CloseHandle(CreateThread(NULL, 0, LogThread, NULL, 0, NULL));
    }
    return TRUE;
}
