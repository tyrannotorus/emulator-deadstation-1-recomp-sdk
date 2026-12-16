# Deadstation recomp SDK

The runtime and port layer for Deadstation's recomp modules. A recomp module is a recompiled build of one PlayStation game for the
TrimUI Brick and the Anbernic H700 handhelds (NextUI's tg5040 and h700; one build plays on both): the game's MIPS code translated to C at build time from the builder's own disc, and played under Deadstation in place of
its emulation. A module is its own repository, with this one as a submodule (`sdk/`), released as a tarball.

The translator and runtime are [PSXRecomp](https://github.com/RetroPortingToolKit/psxrecomp), a submodule here at an audited pin, brought to
this SDK's patches by `tools/prepare-psxrecomp.sh`.

**Noncommercial only.** PSXRecomp is PolyForm Noncommercial 1.0.0, so every module's binary is too. This SDK and its modules use the same licence (`LICENSE`).

## What every module follows

1. **A module, not a replacement.** Deadstation stays running and hosts the module as a child process. MENU, the menu, Options and
   the Recomp Store are Deadstation's. The module is the game: it draws, plays sound, and pauses, resumes and quits when told to,
   through the port layer (`brick/host_link.cpp`).
2. **No game data in git.** No disc images, nothing extracted from them, no translated code and no overlay captures.
3. **The disc is checked.** The manifest lists every disc the module plays, by the SHA-1 its CHD's header records. Deadstation offers the
   module only for those discs.
4. **Whatever a module lets the player choose is a setting declared in its manifest,** shown in Options.

## The standard: what every module gets

This SDK helps make a recomp and gives every recomp the same standard functionality. It holds nothing of any one game: no
game's addresses, data, lights, moods, menus or fixes, and no word for one game's things. A module may expect:

- **Making it:** `tools/new-module.sh` from a disc (below), one CMake call for its build (`deadstation_module`, `module.cmake`),
  `tools/build-module.sh` and `tools/pack-module.sh`, the toolchain, PSXRecomp at its pin with this SDK's patches, and the tools
  to develop it on a PC (below).
- **The port layer:** Deadstation's link (pause, resume, quit, settings, controls; `brick/host_link.cpp`), the handheld
  (`$PLATFORM`), the panel, the picture's size and place on every screen (4:3, the SDK's alone), the pace, sound, pads (a
  DualShock on sticks, rumble), logs, `DEADSTATION_PERF`'s line, profiles (`DEADSTATION_PROFILE`) and crash logs.
- **The PlayStation's libraries as host code** (`brick/psx_sdk.h`), for any game that links them, given that game's addresses:
  the library functions replaced at their entries, so they no longer drive the simulated hardware.

  | Library | What | Switch |
  |---|---|---|
  | LIBGPU | `DrawOTag`, `LoadImage`, `MoveImage`: straight to the GPU, no DMA | `drawotag`, `loadimage`, `moveimage` |
  | LIBETC | `VSync`'s wait taken straight to the blank; `VSync(-1)` from the counter | `vsync`, `vsyncquery` |
  | LIBPAD | PsyQ 4.x's `PadInitDirect` family: the pads written each blank, no serial port; a DualShock in analog mode (its sticks) while the runtime's pad is, as the player switches it | `pad` |
  | LIBCD, LIBDS, the stream | one host drive, every command complete as it's given, on a disc thread: file search, `CdRead`'s batch reads, XA audio into the SPU's CD input, a movie's sectors into `StSetRing`'s ring, a stream's data sectors to `CdReadyCallback` from LIBETC's vertical blank interrupt (`vsyncInterrupt`) | `disc` |
  | LIBGTE | `MulMatrix0`, `SquareRoot0`, `VectorNormal(S)`: the same integers without the GTE | `gtemath` |

  With them: batch reads from the disc image on the disc thread (`psx_disc_reads`), a pad's reply as the libraries leave it
  (`psx_pad_reply`), the module's own work each blank (`everyBlank`: PSXRecomp takes one blank callback a plugin, and the
  SDK's is it), and hooks round `DrawOTag` for a module that draws its frame itself.
- **Native drawing,** named for what it does (`brick/native_draw.h`): the PlayStation's GPU in Vulkan at the picture's size;
  triangles and glows with true depth, shadows, flat and depth-only polygons; a static mesh on the GPU in cells, drawn with a
  camera in a vertex shader, with animated texels and quads; a sky mesh; fog; a tint over the scene; a scene not in
  perspective; each triangle's packet address (`psx_gpu_triangle_source_hook`). A module's own shaders for the mesh
  (`deadstation_world_shaders`, `deadstation_world_numbers`) and its own layer over each frame (`deadstation_module_layer`,
  `brick/video.h`), built by `deadstation_module`'s `SHADERS` and `VULKAN_SOURCES`.
- **Frame-loop services for 60** (`brick/frame.h`): the game's frames counted at its frame end (`deadstation_game_frames`, what
  Show FPS and the perf line count: never presents), its waits taken straight to the next blank or interrupt
  (`deadstation_to_blank`, `deadstation_to_interrupt`), real time kept against the panel's period (`deadstation::RealTime`),
  and a logic-only step not presented (`deadstation_no_present`).
- **Guest memory and the GTE's helpers** (`brick/guest.h`, `brick/gte.h`).

Every replacement has its switch, for comparisons: `DEADSTATION_SDK_OFF=name,...` leaves those as the game's (a module's own
replacements go by `psx_sdk_off` too), and `DEADSTATION_SDK=emulated` leaves all of them. `DEADSTATION_CAPTURE=FILE` writes the
code the game loads, every 5 s, for its overlays; `DEADSTATION_RAM_DUMP=FILE` the RAM; `DEADSTATION_VRAM_DUMP=FILE`
VRAM as the GPU has it, with each picture SIGUSR2 takes; `PSX_AUDIO_CAPTURE=FILE` the speaker's
blocks as it plays them (16-bit stereo at the rate the log gives as the sound opens).

## What a module brings

What one game is, and nothing else: its addresses (`PsxSdkAddresses`, from `tools/find-psyq.py` or found by hand, and said
which), its data formats, how its world and models become meshes, its lights, moods, weather and effects, its logic-rate
changes, its settings and its shaders; its overlays captured, if it loads code. Anything a second game could use is the
SDK's. The line, tested by reading and by grep:

- no game or genre words in the SDK;
- no SDK API that no module calls;
- no PlayStation library code in a module (it gives addresses);
- no near-duplicate helper in two modules (it moves here).

## Handhelds

The module finds the handheld from NextUI's `$PLATFORM` (`brick/device.h`): `tg5040` (the Brick) or `h700` (the RG40XXH, the RG SP); any other
ends it with the reason in its log. What differs is the SDK's, not the module's:

- **Resolution:** always the handheld's largest and always the PlayStation's 4:3, decided here: the largest 4:3 picture the screen holds
  (all of the Brick's 1024x768 and the RG40XXH's 640x480; 640x480 in the middle of the RG SP's 720x480, black either side), from VRAM at
  twice the PlayStation's. A module draws that picture, its layer too (`VideoLayer::Target`'s extent is the picture's); where it goes on
  the screen is the SDK's. A module has no Resolution setting; one an earlier version kept is ignored.
- **Vulkan:** the Brick's system loader; on an H700, whose system driver is OpenGL ES only, the driver Deadstation names in
  `DEADSTATION_VULKAN_DRIVER` (malisx2, in its pak: Deadstation 1.1.0 or newer, so such a module `needs = 1.1.0`).
- **The screen:** frames in fb0's last pages, never NextUI's two, and Deadstation's menu over the module in the two before them (the shared
  UI counts them the same way): the Brick's 16-19 and 14-15; an RG40XXH's 2-5, its mode's height raised to reach them and put back after,
  and NextUI's own 0-1, the menu's page left up when the module ends under it.
- **The pad:** PSXRecomp's SDL game controller, the H700's `ANBERNIC-keys` by SDL's own mapping, by position as the Brick's. A handheld
  with sticks plays PSXRecomp's DualShock with them; L3 and R3 are its stick clicks. An H700's motor is on or off with the game's rumble.

## Pace and sound

A module runs at the emulator's pace, about 59.85 Hz, close to a real PlayStation: the panel brought to it while it runs (`Panel::matchRate`:
the Brick's at 789 lines a frame, an H700's by its LCD controller's dots a line). Sound isn't tied to that. It's mixed on the audio device's thread, exactly what the speaker asks for, with nothing resampled or stretched (PSXRecomp patch 0033); the game's thread only sets the sound chip's state. An audio track is read a second ahead of the drive's head as the game sees it. A module with its own CD feed steers by `spu_cd_pace()` and holds about 400 ms.

## A module's repository

```
module.cfg          the manifest
store.json          what its page in the Recomp Store says
README.md           short: the game, Supported Formats, Features, Files, Building, Credits
game.toml           the game: its disc, boot file, runtime settings (PSXRecomp)
seeds/              the functions the translation starts from
CMakeLists.txt      the module's build: deadstation_module (module.cmake)
src/plugin.cpp      the game's own: its library addresses for the SDK, and its hooks (game.toml's mod_function_entry_funcs)
mods/preloaded/     the plugin's package, which turns it on
pipelines.keys      optional: the GPU pipelines it draws, built ahead of use
sdk/                this repository, a submodule
```

Ignore `build-brick/`, `disc/`, `generated/`, `overlays/` and every disc format.

### module.cfg

```
id = mygame               unique; the folder it installs in
name = My Game
title = My Game           what the menu calls it
version = 1.0.0
exec = My_Game_recomp_module      the executable, beside the manifest
needs = 1.1.0             the oldest Deadstation it runs under: the store offers it to no older one (1.1.0 for an H700)
platform = tg5040, h700   the handhelds it plays on, by NextUI's $PLATFORM (none: tg5040 only)
disc = 0123abcd...        each disc it plays: the SHA-1 its CHD's header records (one line each)
setting = hud | HUD | show=Show, hide=Hide | show | What its row says when selected
                          each setting: key | name | value=label, ... | default | description, if any
setting.h700 = ...        a setting on that handheld only, in place of a plain one with its key (control.<platform> the same)
```

Deadstation shows settings in Options, with Core on the module, keeps the values in the module's own `recomp-data/<id>/settings.cfg`, and
hands every value to the module as it starts, as `--set <key>=<value>`. **Show FPS** is always the first row there, undeclared.

A module turns its settings into what its plugin reads with two optional functions (`brick/host_link.h`), as its process starts:
`deadstation_module_start()` and `deadstation_module_setting(key, value)`. One the plugin can apply while playing is registered with
`deadstation_live_settings` (`brick/psx_sdk.h`). Say in the description of any other that it takes effect the next time the game starts.

### Buttons

The port layer plays the game on this layout, with nothing declared:

| Control | Key | Default |
|---|---|---|
| D-pad | `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right` | `UP`, `DOWN`, `LEFT`, `RIGHT` |
| Cross, Circle, Square, Triangle | `cross`, `circle`, `square`, `triangle` | `B`, `A`, `Y`, `X` |
| L1, R1, L2, R2 | `l1`, `r1`, `l2`, `r2` | `L1`, `R1`, `L2`, `R2` |
| Select, Start | `select`, `start` | `SELECT`, `START` |
| L3, R3 (a DualShock's stick clicks) | `l3`, `r3` | none on the Brick; `L3`, `R3` on an H700 |

To let the player remap them, declare each control they may change in `module.cfg`, with its default:

```
control = cross | Cross | B      key | name | the pad's inputs, comma separated, or NONE
```

Options then has a **Controls** page for the module, drawn by Deadstation: A waits for a press, X clears, and a press taken leaves any other
declared control that had it. The inputs are `A B X Y L1 R1 L2 R2 SELECT START FN1 FN2 L3 R3 UP DOWN LEFT RIGHT`, by the labels on the device
(`L3` and `R3`, an H700's stick clicks, are the Brick's `FN1` and `FN2`). MENU
is Deadstation's and cannot be bound. A control not declared stays on its default, and a module that declares none has no page. The values reach
the module as `control.<key>`, and apply when the game goes on. They are the module's alone: nothing comes from the emulator's Controls.

### store.json

Every key is optional. The changelog is for the version in `module.cfg`, and `formats` lists the same discs:

```json
{
  "description": "The game in a line or two.",
  "formats": [{ "format": "CHD", "region": "USA", "sha1": "0123abcd..." }],
  "features": ["One line for each thing it adds."],
  "changelog": ["One line for each change in this version."],
  "repo": "https://github.com/..."
}
```

## How Deadstation runs a module

Installed modules are in `<DEADSTATION_HOME>/recomp/<id>/`. When a game's core is a module, Deadstation starts it as `<exec> <disc>` and sleeps
while it plays, so the emulator never starts. The port layer makes PSXRecomp's arguments, and runs it with `<DEADSTATION_HOME>/recomp-data/<id>/` as its
folder: memory cards, caches and everything else it writes go there, and nothing outside those two folders. Deleting a module removes both.

Any error of a module's ends its run: it cannot start, it crashes, it exits with anything but 0, or it does not answer `pause`. Deadstation shows the
error with one button, `A TRY EMULATOR CORE`. The game's core becomes the emulator and the game starts again in it. The player can switch back in Options,
and update or delete the module in the Recomp Store.

## Making a module

In a new folder with this SDK in `sdk/` (a clone, or the module's submodule), from your own disc:

```
sdk/tools/new-module.sh "/path/to/My Game (USA).chd" --name "My Game" --players 2 --publisher "Its maker" --year 1998
```

It stages the disc (`disc/`), and makes what the module starts from, to be edited: `game.toml` from PSXRecomp's probe of the
disc, `seeds/` from the boot EXE's calls, `module.cfg` (the disc's SHA-1 from the CHD header), `store.json`, a README, the
plugin's package (`mods/preloaded`), `CMakeLists.txt`, and `src/plugin.cpp` calling the SDK's library install at the
addresses `tools/find-psyq.py` finds in the EXE (and `game.toml` hooking them). The finder matches masked signatures of
the library versions it has learned (`tools/psyq/signatures.json`); where the game's libraries are another version it says
what it didn't find, and those are listed by hand, as the plugin should say. `find-psyq.py learn` adds a game's known
addresses to it.

## Building a module

From the module's repository, with your own disc. Fetch PSXRecomp's submodule, never recursively: everything a build needs is at its pin, and its nested
submodules are not used. Every step runs without network (`tools/sbx`).

```
git submodule update --init sdk
git -C sdk submodule update --init psxrecomp
sdk/tools/toolchain/toolchain.sh
sdk/tools/build-module.sh /path/to/your/disc.chd
sdk/tools/pack-module.sh
```

`build-module.sh` makes `build-brick/<id>/`, what Deadstation installs: one build for both handhelds (NextUI's toolchain is theirs alike). `pack-module.sh` makes the tarball for its release. The toolchain needs
`docker pull ghcr.io/loveretro/tg5040-toolchain:latest` first. On the host: clang, lld, gcc, CMake, Ninja, Python 3, bubblewrap, SDL3, `vulkan-headers` and `glslang`.
PSXRecomp's build warns that its BIOS's generated C is stale against the translator: the SDK's patches change the
translator, not that C, and a build uses the C as it is, so the warning stays.

A game that loads code from its disc as it plays needs its overlays captured: run it with `DEADSTATION_CAPTURE=FILE` (on the
handheld or the PC build) through everything it loads, then `sdk/tools/merge_captures.py FILE overlays/overlay_captures.json`,
which `build-module.sh` bakes in. That file holds the game's code: never in git.

Code the disc holds as files can be read from it instead of captured: `aot/overlays.json` (PSXRecomp's
`tools/aot_overlay_pipeline.py` profile, "psxrecomp AOT methods v1": a `psx_exe` image per executable, `fixed_address_extents`
for code at a known offset in a data file) is extracted from the disc by `build-module.sh`, merged with any captures, and
baked the same way, again whenever it or `game.toml`'s hooks change. A game of several executables loaded at the same
addresses gives `psx_sdk_install` a set of library addresses for each (`residentAt`, `residentWord`: a word only that
executable holds there).

## Developing on a PC

After `build-module.sh` has made the game's C, from the module's folder:

```
sdk/tools/build-pc.sh               the PC build (build-brick/host/module): the port layer's calls do nothing, the runtime draws
sdk/tools/run-pc.sh                 run it headless in the network sandbox, PSXRecomp's debug server on its 127.0.0.1:4370
sdk/tools/dbg ping                  a debug command (psxdbg.py), in that sandbox; sdk/tools/ns runs anything there
sdk/tools/ns python3 sdk/tools/route.py ...    input routes and shots; frames.py frame-exact shots, gp0.py a frame's GPU commands
sdk/tools/mips.py 80010000 80010100            disassembly from game.toml's EXE (or --ram a dump), names from symbols/*.tsv
sdk/tools/find-psyq.py disc/SLUS_123.45        the SDK's library functions in an EXE
```

## Getting listed

1. Open a pull request adding your repository to Deadstation's `store/registry.txt`.
2. Publish a GitHub release with the tarball attached. Tag it with the version in `module.cfg`, and raise that version for every release.

The store's list picks up your latest release the next time it is rebuilt: on a schedule of an hour, which GitHub does not guarantee, so it can take longer.

## Licences

PolyForm Noncommercial 1.0.0 (`LICENSE`); `THIRD_PARTY_NOTICES.md` lists what it builds on.
