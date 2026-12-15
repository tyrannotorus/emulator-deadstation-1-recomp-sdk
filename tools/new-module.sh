#!/bin/sh
# Make a recomp module in the current folder from a disc, with the SDK in sdk/ (a clone, or the module's submodule).
#   sdk/tools/new-module.sh DISC.chd [--id ID] [--name NAME] [--title TITLE] [--players N] [--publisher P] [--year Y]
# NAME: the game's (default: the CHD's file name, its (...) and [...] tags off); ID: Deadstation's (default: NAME's letters
# and digits, lower case); TITLE: the menu's (default: NAME Remastered); PLAYERS: the pads it takes (default 1).
# From the disc, never in git: disc/ (the disc staged, and its boot EXE). Made, to be edited:
#   game.toml          PSXRecomp's probe of the disc, in the modules' form; the SDK's library functions it hooks
#   seeds/             the boot EXE's call targets, where the translation starts
#   src/plugin.cpp     the plugin: the SDK's libraries at the addresses tools/find-psyq.py finds in the EXE
#   module.cfg, store.json, README.md, CMakeLists.txt, mods/preloaded (the plugin's package), .gitignore, LICENSE
# Then: sdk/tools/build-module.sh DISC.chd. Every step runs without network (tools/sbx).
set -e
SDK=$(cd "$(dirname "$0")/.." && pwd)
USAGE="usage: sdk/tools/new-module.sh DISC.chd [--id ID] [--name NAME] [--title TITLE] [--players N] [--publisher P] [--year Y]"
CHD=${1:?$USAGE}
shift
# Deadstation's version this SDK's port layer is made for (module.cfg's needs)
NEEDS=1.1.0
ID= NAME= TITLE= PLAYERS=1 PUBLISHER= YEAR=
while [ $# -gt 0 ]; do
    [ $# -ge 2 ] || { echo "$USAGE"; exit 2; }
    case "$1" in
        --id) ID=$2 ;;
        --name) NAME=$2 ;;
        --title) TITLE=$2 ;;
        --players) PLAYERS=$2 ;;
        --publisher) PUBLISHER=$2 ;;
        --year) YEAR=$2 ;;
        *) echo "$USAGE"; exit 2 ;;
    esac
    shift 2
done
[ -f "$CHD" ] || { echo "new-module: no disc at $CHD"; exit 2; }
for f in module.cfg game.toml src/plugin.cpp CMakeLists.txt; do
    [ ! -e "$f" ] || { echo "new-module: $f is here already: a module is made once"; exit 2; }
done
[ "$(head -c 8 "$CHD")" = MComprHD ] && [ "$(od -A n -t u1 -j 15 -N 1 "$CHD" | tr -d ' ')" = 5 ] ||
    { echo "new-module: $CHD is not a version 5 CHD"; exit 2; }
# the disc's SHA-1 as Deadstation knows it: the CHD header's (chdman info's SHA1)
SHA1=$(od -A n -t x1 -j 84 -N 20 "$CHD" | tr -d ' \n')
[ -n "$NAME" ] || NAME=$(basename "$CHD" .chd | sed 's/ *[([][^])]*[])]//g; s/^ *//; s/ *$//')
[ -n "$ID" ] || ID=$(printf %s "$NAME" | tr -cd 'A-Za-z0-9' | tr 'A-Z' 'a-z')
[ -n "$TITLE" ] || TITLE="$NAME Remastered"
printf %s "$ID" | grep -qx '[a-z0-9]\+' || { echo "new-module: --id is lower-case letters and digits"; exit 2; }

"$SDK/tools/translator.sh"
R="$PWD/build-brick/host/recompiler"
SBX="$SDK/tools/sbx"
mkdir -p disc
$SBX python3 "$SDK/psxrecomp/tools/psx_chd.py" "$CHD" --lib "$R/libchdr.so" --extract disc --cue-name "$ID.cue" > /dev/null
$SBX python3 "$SDK/psxrecomp/tools/new_project_layout/probe_disc.py" "disc/$ID.cue" --write-boot-exe disc --out-dir disc \
    --disc-rel "disc/$ID.cue" --write-game-toml game.toml --write-seeds seeds/ghidra_funcs.txt --players "$PLAYERS" \
    --display-name "$NAME" --json-out build-brick/probe.json 2> build-brick/probe.log
EXE=$(sed -n 's/^ *"boot_exe": "\(.*\)",$/\1/p' build-brick/probe.json)
python3 -I "$SDK/tools/find-psyq.py" "disc/$EXE" > build-brick/psyq.txt
python3 -I "$SDK/tools/find-psyq.py" "disc/$EXE" --entries > build-brick/psyq-entries.txt
# its repository beside the SDK's on GitHub (through the SDK's origin, and that one's if it's a local clone)
ORIGIN=$SDK
for _ in 1 2 3; do
    ORIGIN=$(git -C "$ORIGIN" remote get-url origin 2>/dev/null) || break
    [ -d "$ORIGIN" ] || break
done
REPO=$(printf %s "$ORIGIN" | sed -n 's#.*github.com[:/]\([^/]*\)/.*#https://github.com/\1#p')
[ -z "$REPO" ] || REPO="$REPO/$(basename "$PWD")"

ID=$ID NAME=$NAME TITLE=$TITLE PLAYERS=$PLAYERS PUBLISHER=$PUBLISHER YEAR=$YEAR SHA1=$SHA1 NEEDS=$NEEDS REPO=$REPO \
CHD_NAME=$(basename "$CHD") SDK=$SDK python3 -I - <<'EOF'
import json, os, re, shutil
from pathlib import Path

e = os.environ
probe = json.loads(Path("build-brick/probe.json").read_text())
exe, serial = probe["boot_exe"], probe["serial"]
name, ident, players = e["NAME"], e["ID"], int(e["PLAYERS"])
window = f"{name} recomp module"
# what the build names the executable (PSXRecomp: CMake's MAKE_C_IDENTIFIER of the window's title)
executable = re.sub(r"[^A-Za-z0-9_]", "_", window)
executable = "_" + executable if executable[0].isdigit() else executable
region = {"US": "USA", "ES": "Europe", "PS": "Japan", "PM": "Japan"}.get(serial[2:4], "")
made_by = ", ".join(x for x in (e["PUBLISHER"], e["YEAR"]) if x)
about = f"{name} ({made_by})" if made_by else name
handhelds = "the TrimUI Brick and the Anbernic H700 handhelds"

# game.toml: the probe's, in the modules' form (no renderer or netplay keys: Deadstation asks for the SDK's GPU, and
# netplay is off in these builds; the first gamepad for player 1; the SDK's library functions hooked)
toml = Path("game.toml").read_text()
entries = Path("build-brick/psyq-entries.txt").read_text().strip()
hooks = ("# the module's plugin (src/plugin.cpp) hooks these functions' entries\n" + entries + "\n") if "0x" in entries else ""
toml = toml.replace('seeds = "seeds/ghidra_funcs.txt"\n',
                    'seeds = "seeds/ghidra_funcs.txt"\nbios_config = "sdk/psxrecomp/bios/SCPH1001.toml"\n' + hooks)
toml = re.sub(r'window_title = ".*"', f'window_title = "{window}"', toml)
toml = toml.replace('renderer = "opengl"\n', "# (drawn by the SDK's Vulkan GPU, which Deadstation asks for: --renderer vulkan)\n")
toml = toml.replace('default_mode = "digital"\n', 'default_mode = "digital"\n# the first gamepad (the handheld\'s): a build '
                    'without PSXRecomp\'s debug tools defaults player 1 to the keyboard\np1_device = "auto"\n')
toml = re.sub(r"\n# Online mount gate.*", "\n", toml, flags=re.S)
Path("game.toml").write_text(toml.rstrip("\n") + "\n")

controls = [("dpad_up", "Up", "UP"), ("dpad_down", "Down", "DOWN"), ("dpad_left", "Left", "LEFT"), ("dpad_right", "Right", "RIGHT"),
            ("cross", "Cross", "B"), ("circle", "Circle", "A"), ("square", "Square", "Y"), ("triangle", "Triangle", "X"),
            ("l1", "L1", "L1"), ("r1", "R1", "R1"), ("l2", "L2", "L2"), ("r2", "R2", "R2"), ("select", "Select", "SELECT"),
            ("start", "Start", "START")]
Path("module.cfg").write_text(
    f"id = {ident}\nname = {name}\ntitle = {e['TITLE']}\nversion = 0.1.0\nexec = {executable}\nneeds = {e['NEEDS']}\n"
    f"platform = tg5040, h700\ndisc = {e['SHA1']}\n" + "".join(f"control = {k} | {label} | {b}\n" for k, label, b in controls))

store = {"description": f"{about}, recompiled for {handhelds}.",
         "formats": [{"format": "CHD", "region": region, "sha1": e["SHA1"]}],
         "features": ["The largest 4:3 picture the screen holds", "Remappable controls"],
         "changelog": ["First release"],
         "repo": e["REPO"]}
Path("store.json").write_text(json.dumps(store, indent=2) + "\n")

project = "".join(w[:1].upper() + w[1:] for w in re.split(r"[^A-Za-z0-9]+", name) if w) + "Recomp"
project = "_" + project if project[0].isdigit() else project
Path("CMakeLists.txt").write_text(f"""cmake_minimum_required(VERSION 3.20)
# The {name} recomp module: {name} ({region}, {serial}) statically recompiled with PSXRecomp (sdk/psxrecomp, PolyForm
# Noncommercial 1.0.0), from the builder's own disc. Its game C (generated/), disc staging (disc/) and overlay captures
# (overlays/) come from that disc and never go in git.
project({project} LANGUAGES C CXX)
include(sdk/module.cmake)
deadstation_module(EXE {exe} TITLE "{window}" PLAYERS {players} SOURCES src/plugin.cpp)
""")

psyq = Path("build-brick/psyq.txt").read_text().rstrip("\n")
Path("src").mkdir(exist_ok=True)
Path("src/plugin.cpp").write_text(f"""// The {name} recomp module's plugin: what is this game's own, inside the game (sdk/README.md says what a module brings).
// Each function it hooks is in game.toml's mod_function_entry_funcs.
#include "mod_plugins.h"
#include "../sdk/brick/psx_sdk.h"

namespace
{{
constexpr const char *Id = "deadstation.{ident}";

struct Registration
{{
	Registration()
	{{
{psyq}
		psx_sdk_install(Id, sdk);
	}}
}} registration;
}}
""")

package = Path(f"mods/preloaded/packages/deadstation.{ident}/0.1.0")
package.mkdir(parents=True, exist_ok=True)
(package / "manifest.toml").write_text(f"""format_version = 7
id = "deadstation.{ident}"
version = "0.1.0"
name = "Deadstation for {name}"
author = "Deadstation"
description = "Deadstation's additions to the {name} recomp module."
license = "PolyForm-Noncommercial-1.0.0"
resolver = "declarative"

[[target]]
game_id = "{serial}"

[[feature]]
id = "enhancements"
name = "Deadstation enhancements"
description = "Deadstation's hooks in the game (its enhancements build on them)."
default_enabled = true

[[plugin]]
feature = "enhancements"
id = "deadstation.{ident}"
""")

Path("README.md").write_text(f"""# {name} recomp module

{about}, statically recompiled for {handhelds} (NextUI's tg5040 and h700).
Deadstation {e['NEEDS']} or newer hosts it when the game's Core is set to it: Deadstation's menu, Options and Recomp Store stay Deadstation's, and this module is the game.

## Supported Formats

| Region | Format | SHA-1 |
|---|---|---|
| {region} | CHD | `{e['SHA1']}` |

The SHA-1 is the CHD header's, shown by `chdman info` as **SHA1**. Other images are currently not supported.

## Features

- **Resolution:** always the largest 4:3 picture the screen holds: all of the Brick's 1024x768 and the RG40XXH's 640x480,
  640x480 in the middle of the RG SP's 720x480.
- **Controls:** every button can be remapped, set in Options. `module.cfg` declares them; the SDK's README explains how.

## Files

```
module.cfg          the manifest
store.json          what its page in the Recomp Store says
game.toml           the game: its disc, boot file and runtime settings (PSXRecomp)
seeds/              the functions the translation starts from
CMakeLists.txt      the module's build
src/plugin.cpp      the module's additions, a plugin inside the game (its hooks: game.toml)
mods/               the plugin's package, which turns it on
sdk/                the runtime and port layer
```

## Building

From your own disc (and its overlay captures in `overlays/`, if the game loads code: they hold the game's code, never in
git; the SDK's README says how):

```
git submodule update --init sdk
git -C sdk submodule update --init psxrecomp
sdk/tools/toolchain/toolchain.sh
sdk/tools/build-module.sh "/path/to/{e['CHD_NAME']}"
sdk/tools/pack-module.sh
```

## Credits

Built with [PSXRecomp](https://github.com/RetroPortingToolKit/psxrecomp).

## Licence

PolyForm Noncommercial 1.0.0 (`LICENSE`).
""")

Path(".gitignore").write_text("""build-brick/
__pycache__/
# discs and anything made from them
*.chd
*.cue
*.bin
*.iso
*.img
*.pbp
*.ecm
*.ccd
*.sub
*.m3u
disc/
generated/
overlays/
decomp/
extracted/
saves/
""")
shutil.copyfile(Path(e["SDK"]) / "LICENSE", "LICENSE")
print(f"new-module: {name} ({serial}, {exe}) as {ident}: build with sdk/tools/build-module.sh")
EOF
