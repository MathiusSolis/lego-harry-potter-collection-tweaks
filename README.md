# lego-harry-potter-collection-tweaks

> **Made with AI.** All the technical work in this repository was done by Claude, Anthropic's AI assistant: the
> reverse engineering, the code and the documentation. We worked on the live game together: I tested every step and
> decided how it had to turn out, and the result is what I was after. I did not review the code in detail; I am a
> programmer, but not a specialist in low-level/x86 or game modding. That is why I left everything needed to check,
> rebuild or improve the work here, in case someone with that experience wants to review it or take it further. See
> [docs/RESEARCH.md](docs/RESEARCH.md).

**English** · [Español](README.es.md)

**lego-harry-potter-collection-tweaks** is a mod for **LEGO Harry Potter Collection** (PC, the DirectX 12 version). It removes the
**hitches** the game has the first time you go through each place and while it loads new areas, and lets you play above
60 fps.

> **Only tested with Years 1-4 for now.** The collection includes two games and the goal is to cover both, but
> **Years 5-7 has not been tested yet**. It comes next.

For the original 2011 game there is a separate mod:
[lego-harry-potter-years-5-7-tweaks](https://github.com/MathiusSolis/lego-harry-potter-years-5-7-tweaks).

## What it fixes

### Stuttering

> [!NOTE]
> **The hitches have nothing to do with the frame rate itself**, but with how the game works inside: it prepares the
> shaders right when it is about to draw, and asks the driver for memory while drawing. That is what the mod fixes.
> Whether you play at 60, 200 or 400 fps, they happen just the same; only that the higher the rate, the more you
> notice them.
>
> Tested between 60 and 144 fps. At higher rates it should work just the same, as long as the game supports them: we
> know of no documented limit, and if some very high rate causes problems, that will depend on the game and not on
> this fix.

> [!TIP]
> **Leave the game's vertical sync off.** In this game it is poorly done: when you turn it on, the frame rate still
> shows the same number, but the pace becomes uneven. Some frames last twice as long and the next one hardly anything,
> and that looks like hitches. The mod does not fix it.
>
> The vertical sync that games come with is often not well done, and it is usually better to let something external
> take care of it:
>
> - **Linux:** normally the desktop itself already syncs the picture, so turning the game's off is enough. That is how
>   it was tested (Proton, Hyprland): smooth and without tearing.
> - **Windows:** you can try the vertical sync in the control panel of your graphics card, or another external
>   program. The mod has not been tested on Windows yet.
>
> This is a recommendation, not a rule: it depends on the computer, the screen and the frame rate, and it may work
> fine for you or you may not notice it.

#### Hitches the first time you go through a place

The first time the game draws something, the graphics card needs its shaders compiled for that exact way of drawing.
The game asks for it right when it is about to draw, so **the picture stops until it is ready**, about 18 ms each time
on the test computer.

The higher the frame rate, the shorter each frame and the more you notice that wait. For example, at 60 fps a frame
lasts 16.7 ms; at 120 it lasts only 8.3, and the same wait costs more than two of them.

The mod does two things:
- **It gets ahead.** The game loads the shaders of an area several seconds before using them. The mod prepares them in
  the background at that moment, so they are nearly always ready when you get there.
- **It does not stop the picture.** If something is not ready yet, it is drawn as soon as it is. An object may show up a
  moment late, but there is no hitch.

It does not need anyone to have played before, and it does not download anything.

#### Hitches while the game loads an area

For every texture it loads, the game asks the driver for a block of memory, uses it once and gives it back. With the big
blocks the driver takes 10 to 20 ms, and drawing has to wait. This happens **every time** you go through the place, not
just the first one.

The mod keeps those blocks and uses them again.

#### Results

Measured at 120 fps on Linux (Proton, NVIDIA RTX 4050 Laptop), in the first level of Years 1-4:

| First time, with no shaders saved | Original game | With the mod |
|---|---|---|
| Preparing the shaders of an object (median) | 18 ms, stopping the picture | in the background |
| Wait until the object can be drawn (median) | 18 ms | 1.6 ms |

| With the shaders already saved | Without reusing memory | Reusing it |
|---|---|---|
| Frames over 15 ms, per minute | 2.2 | 0.7 |
| Longest frame | 31 ms | 17 ms |

There can still be the odd small hitch, mostly when entering a level.

### 60 fps limit

The game comes limited to 60 fps. The mod removes that limit in **Years 1-4**: by default it uses the refresh rate of
your screen, and you can also choose a number (see `FrameRate` in
[Settings](#settings-legoharrypottercollectiontweaksini)).

The game's vertical sync does not change this limit, but it is better to leave it off (see the notice in
[Stuttering](#stuttering)).

Tested at 120 and 144 fps.

## Tip: hitches with MangoHud

On Linux with an NVIDIA card, **MangoHud itself can cause hitches** in this game: it asks the driver for data several
times per second and drawing has to wait. On the test computer, frames over 15 ms went from 8 to 1 per minute just by not
using it. If you see hitches that always repeat in the same place, try without it first.

## Coming later

- **Years 5-7.**
- A fix for wide screens (16:9 up to 32:9): fitting the picture, the HUD and details such as the studs, which shrink when
  you collect them.
- Aiming with the keyboard, without needing a mouse.
- The video options in the pause menu, so you do not have to go back to the title screen every time you want to change
  something.
- A **camera field-of-view (FOV)** setting. On very wide screens the game can feel zoomed in; the FOV setting
  pulls the camera back a little so you see more around you.

## Store versions

It has been tested with the **Steam** version, which as far as we know is the only store that has the Collection on
PC. This is the exact executable:

| | |
|---|---|
| File | `Years 1-4/harry1.exe`, 21,693,008 bytes |
| Built | 30 September 2024 (PE timestamp `0x66FAA972`) |
| SHA-256 | `8463776bb720fe5ef3040a3dcd5fd23c5e8e1d04501f9975af9d20378ddabcf1` |

If it comes to another store later on, in theory the mod should work just the same, as long as the game has the same
code. The mod **does not use fixed positions in the executable**: at start-up it looks for the parts of the game it
needs by their internal names and checks that their code is the expected one. If something does not match, it does not
touch it and the log says so. The same goes for any future updates of the game.

## Installation

There are no releases to download yet, so for now you have to build it from source (see
[Building from source](#building-from-source)). Ready-to-use releases are planned.

Requirements:
- The **Steam** version of LEGO Harry Potter Collection.
- An ASI loader: [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader), **x64** build, renamed to
  **`xinput1_4.dll`**.

Steps:
1. Copy `xinput1_4.dll`, `LegoHarryPotterCollectionTweaks.asi` and `LegoHarryPotterCollectionTweaks.ini` into the `Years 1-4`
   folder of the game, next to `harry1.exe`.
2. **Linux / Steam Deck (Proton):** Wine only uses a native `xinput1_4.dll` if you tell it to. Add this to the game's
   launch options in Steam:
   ```
   WINEDLLOVERRIDES="xinput1_4=n,b" %command%
   ```
3. Start the game. `LegoHarryPotterCollectionTweaks.log` appears next to the `.asi` and should include:
   ```
   LegoHarryPotterCollectionTweaks 0.1
   Pipelines: also prepared when the shaders are loaded
   Pipelines: created in the background
   Frame rate: up to 144.000 fps (found at exe+0x4FE887)
   Upload memory: reused
   ```

To uninstall, delete `LegoHarryPotterCollectionTweaks.asi`.

## Settings (`LegoHarryPotterCollectionTweaks.ini`)

```ini
[LegoHarryPotterCollectionTweaks]
FrameRate = 0
AsyncPipelines = on
PreparePipelines = on
WaitMs = 1
ReuseUploadMemory = on

[Debug]
LogPipelines = off
```

| Key | Meaning |
|---|---|
| `FrameRate` | Frame rate limit, only in Years 1-4. `0` (default): the refresh rate of your screen. More than 0: that number, with decimals if you like (`60`, `100`, `119.95`). With `60`, as the original game. |
| `AsyncPipelines` | `on` (default): shaders are prepared in the background and the picture does not stop. `off`: as the original game. |
| `PreparePipelines` | `on` (default): they are also prepared in advance, when the game loads them. Needs `AsyncPipelines`. |
| `WaitMs` | Milliseconds the game waits for something that is almost ready before leaving it for a moment later. |
| `ReuseUploadMemory` | `on` (default): the memory used to load textures is reused. It takes up to 192 MB. `off`: as the original game. |
| `LogPipelines` | `on`: writes every step to the log, with the frame rate and the memory in use. Only to investigate problems. |

## Building from source

On Arch / CachyOS:

```sh
sudo pacman -S mingw-w64-gcc
make          # builds LegoHarryPotterCollectionTweaks.asi
```

Any x86_64 MinGW-w64 toolchain (`x86_64-w64-mingw32-gcc`) works on other systems.

## How it works (short version)

- `.asi` files are ordinary Windows DLLs with another extension. The game loads the ASI loader (`xinput1_4.dll`) as if
  it were the gamepad library, and the loader loads every `.asi` in the folder.
- The mod replaces some entries in the tables through which the game calls its own graphics classes and DirectX 12. In the
  game's code it only changes one instruction, the one that reads the limit of 1/60 of a second per frame.
- The game already knows how to notice that a pipeline (the shaders plus the way of drawing) is not ready; the mod takes
  advantage of that and skips what cannot be drawn yet.

The full story is in [docs/RESEARCH.md](docs/RESEARCH.md).

## Bugs and contributing

If you find a bug, something that does not work well or a new problem in the game, for example at high frame rates, open
an [issue](https://github.com/MathiusSolis/lego-harry-potter-collection-tweaks/issues) in this repository. It helps a lot to say:
- in which level it happens, and when;
- your frame rate, and whether you play on Windows or Linux;
- whether it also happens without the mod;
- the mod's log file (`LegoHarryPotterCollectionTweaks.log`).

If you want to fix it yourself, pull requests are welcome. The idea is to gather the improvements here, so that they
are useful to everyone.

## Related

The same kind of fixes for other LEGO games:
- LEGO Star Wars (2005): [lsw-tweaks](https://github.com/MathiusSolis/lsw-tweaks).
- LEGO Star Wars II: [trilogy-tweaks](https://github.com/MathiusSolis/trilogy-tweaks).
- LEGO Star Wars: The Complete Saga: [complete-tweaks](https://github.com/MathiusSolis/complete-tweaks).
- LEGO Pirates of the Caribbean: [pirates-tweaks](https://github.com/MathiusSolis/pirates-tweaks).
- LEGO Indiana Jones: The Original Adventures: [indy-tweaks](https://github.com/MathiusSolis/indy-tweaks).
- LEGO Indiana Jones 2: The Adventure Continues: [indy-adventures-tweaks](https://github.com/MathiusSolis/indy-adventures-tweaks).
- LEGO Batman 2: DC Super Heroes: [lego-batman2-tweaks](https://github.com/MathiusSolis/lego-batman2-tweaks).
- The LEGO Movie Videogame: [lego-movie-tweaks](https://github.com/MathiusSolis/lego-movie-tweaks).
- LEGO Jurassic World: [lego-jurassic-world-tweaks](https://github.com/MathiusSolis/lego-jurassic-world-tweaks).
- LEGO Marvel's Avengers: [lego-marvel-avengers-tweaks](https://github.com/MathiusSolis/lego-marvel-avengers-tweaks).
- LEGO Marvel Super Heroes: [lego-marvel-super-heroes-tweaks](https://github.com/MathiusSolis/lego-marvel-super-heroes-tweaks).
- LEGO Harry Potter: Years 5-7: [lego-harry-potter-years-5-7-tweaks](https://github.com/MathiusSolis/lego-harry-potter-years-5-7-tweaks).

## Credits

- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) by ThirteenAG.
- Tools: capstone, pefile, GNU binutils / MinGW-w64.

## License

GPL-3.0-only, see [LICENSE](LICENSE). LEGO, Harry Potter and the game belong to their respective owners. This
repository contains no game files.
