# Reverse-engineering notes

Addresses are for the **Steam** `harry1.exe` (Years 1-4, PE timestamp `0x66FAA972`, image base `0x140000000`, not
encrypted, SHA-256 `8463776bb720fe5ef3040a3dcd5fd23c5e8e1d04501f9975af9d20378ddabcf1`) unless noted. `harry2.exe`
(Years 5-7, timestamp `0x66FA9E3B`) was only compared by reading it: its classes and the checked code match, but the mod
has **not been run** there. Class names come from the RTTI left in the exe.

Worked on Linux (CachyOS, Proton Experimental, vkd3d-proton, NVIDIA driver 620.85.02, RTX 4050 Laptop) at 120 fps, with
the frame rate set by a separate mod. Nothing was measured on Windows.

## 1. Pipelines created while drawing

The shaders ship compiled (DXIL, with the root signature inside the vertex shader): `shaderblob_pc.blob` holds 2,239
vertex + pixel pairs and the exe about 800 more shaders, most of them for full-screen passes.

`D3D12Context_c` applies its state before drawing (`0x1405C6830`, virtual slot `0x88`). It looks the pipeline up by hash
in a table (`0x1405C7390`); if it is missing it builds a `D3D12PipelineState_c` (device slot `0xC8`), fills a
`D3D12_GRAPHICS_PIPELINE_STATE_DESC` (kept at `+0x30`) and calls its create function (slot `0x48`, `0x1405D1F80`), which
calls `CreateGraphicsPipelineState` on the spot and leaves the result at `+0x20`. Same in `harry2.exe` (`0x1407BB530`,
`0x1407BC090`, `0x1407C6C20`).

With empty shader caches, 184 s of the first level: 291 pipelines with depth test, all on the drawing thread, median 18 ms,
104 over 20 ms, 4,455 ms in all.

**Useful detail:** when applying the state the game checks `[pipeline+0x20]`; if it is 0 it leaves the context without a
pipeline (`[context+0xB0] = 0`). The four draw functions (slots `0x110`, `0x120`, `0x128`, `0x130`) do not check it and
would draw with the previous one.

**Fix:** the create slot copies the description, queues it for worker threads and returns success; the worker writes
`+0x20`. The draws are skipped while the context has no pipeline. The object is referenced meanwhile (count at `+8`) and
released on a game thread. Opaque pipelines without depth test are still created on the spot: they are full-screen passes
and skipping them would show a black frame.

## 2. Getting ahead

Measured in a 6.4 minute session with empty caches, 387 pipelines:
- The shader classes call slot `0x50` once their code (`+0xC8`, size `+0xD0`) is loaded. From there to the first use: median
  26 s, 10th percentile 2.7 s; 14 under 0.3 s.
- They are loaded as a vertex shader followed by its pixel shader(s) on the same thread.
- 35 combinations of states (without the input layout); the two most common cover 61 %.
- Cost by what was already compiled:

| | Median |
|---|---|
| Nothing compiled before | 24.4 ms |
| Same shaders, another input layout | 1.1 ms |
| Same shaders, another blend or depth state | 11 ms |

So an approximate guess is enough. The mod keeps each pair when it is loaded, learns the two most used states while
playing and compiles every pair with them, with an input layout made up from the vertex shader's input signature
(`ISG1`). Real requests go first, and one worker is always free for them. These pipelines are kept.

The full-screen passes share one recipe (no depth, no blending, the same states); only the target formats change, so they
are prepared at start-up with the five combinations in use.

| Empty caches | Background only | Getting ahead |
|---|---|---|
| Creating the real pipeline, median | 21.4 ms | 1.2 ms |
| Ready after, median | 28.6 ms | 1.6 ms |
| Full-screen passes in the frame, in all | 195 ms | 52 ms |

Some guesses are rejected by the driver (the pair does not match the state); they are ignored.

## 3. Hitches while textures load

These repeated every time, with all the shaders saved and no pipeline involved. The drawing thread was waiting inside
unrelated Vulkan calls (`vkBeginCommandBuffer`, `vkCmdCopyImage2`, `vkFreeMemory`...). Sampling every thread's system call
at 2.2 kHz (`tools/research/ioc.py`) showed another thread inside the NVIDIA driver's memory calls: they share a lock.

For each texture the game creates a committed buffer in the upload heap (caller `0x1405C92A6`), uses it once and releases
it: 14,233 in 3 minutes, of 60 different kinds. The ones of 2.0 and 2.8 MB do not fit in vkd3d-proton's shared blocks and
get their own memory: 1.5 s creating and 0.6 s releasing, in 10 of the 12 frames over 13 ms.

**Fix:** `CreateCommittedResource` (device slot 27) keeps upload buffers of 1 MB or more, up to 192 MB, and hands them out
again when only the mod holds a reference. The game releases them when the GPU is done.

| Saved shaders, after the first 25 s | Before | After |
|---|---|---|
| Frames over 12 ms per minute | 3.7 | 1.1 |
| Frames over 15 ms per minute | 2.2 | 0.7 |
| Longest | 31 ms | 17 ms |

18 buffers were created and 1,176 requests served with them. The game used 1.8 GB of memory in all at the end of that
session; how much of it is due to the mod has not been measured.

**Everything together**, empty caches, no MangoHud, 2.7 minutes of the first level: every 5 s average between 119.7 and
120.1 fps after the first 10 s; 8 frames over 15 ms, 2 over 20 ms, the longest 31 ms, nearly all while entering the level
or in places visited for the first time. Real pipelines ready after 1.8 ms (median), 304 ms at most. 1,410 pipelines
prepared, 17.6 s of work spread over the worker threads. The game used 1.8 GB of memory, flat from the first minute on.

## 4. MangoHud

MangoHud's NVIDIA thread queries the driver several times per second, also with the GPU data hidden, and takes the same
lock. Same place, saved shaders: 8.2 frames over 15 ms per minute with it, 1.1 without. The table in section 2 was
measured with MangoHud for "background only" and without it for "getting ahead"; it does not affect the creation times in
a visible way, but frame times with and without it cannot be compared.

## 5. Frame rate limit (Years 1-4)

At start-up `0x1404FE5C0` loads the constant 1/60 (`0x1404FE883`, `movss xmm1, [0x14062FBE0]`) and stores it in the display
object at `+0x40`: the shortest time a frame may last. The end of frame (`D3D12Display_c`, slot `0x18`, `0x1405CD960`) waits
for it and then calls `Present` with the sync interval at `+0x18` (0 or 1, the vertical sync option).

The two do not fight: with vertical sync on, the game compares the limit with the period of the screen (`+0xA4`, asked to
the system with `QueryDisplayConfig`), and if they differ by 1 ms or less it skips its own wait and lets `Present` set the
pace. So a limit of 110 on a 120 Hz screen is ignored with vertical sync on; 100 is not.

**Fix:** the instruction reads the chosen value from memory allocated near the exe. Pattern
`FF 50 28 F3 0F 10 0D <1/60> 48 8B CB E8`, one match; it does not exist in `harry2.exe`, which is left alone. Tested on a
144.149 Hz screen with a limit of 144.000: 144 fps on average in both cases, vertical sync on and off.

The average hides a problem with vertical sync on: frames of two refreshes (about 17 ms at 120 Hz) followed by very short
ones (1.5 ms). Measured in the game on a 119.974 Hz screen, 12 s each, changing the display object in memory:

| Vertical sync | Own wait | Frames over 12 ms per minute |
|---|---|---|
| Off | 120 | 0 and 0 |
| On, as the game does it | skipped | 600 and 785 |
| On | 120 | 500 |
| On | 119.9 | 150 |
| On | 119 | 0 |

The limit (120.000, what the system reports) is slightly faster than the screen, so the queue of three images fills up and
`Present` blocks unevenly. A plain Vulkan program with vertical sync on the same screen had 0 to 21 per minute, so it is not
the desktop. With it off the compositor (Hyprland, no tearing allowed) still shows whole images. Not changed by the mod; not
tested on Windows.

## 6. Open

- Years 5-7: run and measure.
- Memory used by the prepared pipelines.
- Aiming with the keyboard: not investigated yet.

## 7. Debug options and tools

In `[Debug]`: `LogPipelines`, `LogShaders` (every shader load and the states of every pipeline) and `SampleSlowFrames` (what
the drawing thread is doing in frames over 10 ms, slow copies and memory requests; it adds some overhead).

| File | Purpose |
|---|---|
| `tools/research/ioc.py PID SECS OUT [foco]` | System call of every thread, about 2,000 times per second, from outside (Linux). |
