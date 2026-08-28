Duke3D Vamped
=============
Amiga 68080 (Apollo Vampire) improvements by ZyBeR

Duke3D Vamped is a hardware-accelerated Amiga port of Duke Nukem 3D, built for the Apollo
68080 architecture. It renders at 640x360 using the Vampire's SAGA display and Maggie
texture-mapping coprocessor, reaching a stable 30+ fps.

It's built on top of [Jonathon Fowler's JFDuke3D](https://github.com/jonof/jfduke3d) and his
[jfbuild](https://github.com/jonof/jfbuild) port of [Ken Silverman's BUILD
engine](http://advsys.net/ken/build.htm), with a from-scratch Maggie/SAGA rendering path layered
on top of the engine's span/portal renderer.

Architecture
------------

![Vamped engine architecture: how one frame moves from controller input to SAGA scanout, and where Maggie's custom silicon takes over from the 68080.](docs/engine-architecture.png)

![Vamped frame budget: a ranked breakdown of where a 640x360 gameplay frame spends its 30.5 ms, with the Maggie hardware drain as the single largest phase.](docs/frame-time-budget.png)

Requirements
------------

* An Apollo Vampire 68080 (Apollo A6000/1200/500, etc.) running AmigaOS 3.x, with the
  accelerator's SAGA display and Maggie coprocessor.
* Your own legally-owned copy of Duke Nukem 3D's game data (`DUKE3D.GRP`, `DUKE.RTS`,
  `TABLES.DAT`). Game data is **not included** — see the original project's documentation on
  [what releases are suitable](https://www.jonof.id.au/jfduke3d/readme.html).
* The ApolloCrossDev cross-compilation toolchain (`m68k-amigaos-gcc`, `vasmm68k_mot`) for
  building on a Linux/macOS host.

Building
--------

The Amiga build is cross-compiled from a Linux/macOS host using ApolloCrossDev.

1. Install ApolloCrossDev and point `APOLLOROOT` at it (defaults to `~/ApolloCrossDevLocal`).
2. `./build.sh` — builds `duke3d.080` (`-m68080 -O3`) and copies it to `duke3d`. This project
   builds only for the Apollo Vampire 68080; there is no other CPU target.
3. `./build_prof.sh` builds the profiling pair (`duke3d.080p`/`.080n`/`.080x`) used for
   performance work — see the comment at the top of the script for what each is for.
4. Copy the resulting binary to the Amiga alongside your game data and a `duke3d.cfg`.

The `engine/`/`audiolib/`/`mact/` tree underneath is the standard cross-platform BUILD engine
codebase this project forked from. This repo's actively built and tested target is the Amiga
port above; the original Linux/macOS/Windows/SDL desktop build path is not currently maintained
or verified here.

Project layout
--------------

* `src/` — Duke Nukem 3D game code
* `engine/` — the BUILD engine (rendering, input, the generic game framework)
* `audiolib/` — audio/music playback
* `mact/` — shared actor/control code
* `include/`, `lib/` — Amiga-specific headers and the Maggie LVO stub library
* `docs/` — hardware and engine technical notes
* `tools/` — host-side build/test/packaging helper scripts

Credits
-------

* [Ken Silverman](http://advsys.net/ken/build.htm) — the original BUILD engine.
* [Jonathon Fowler](https://www.jonof.id.au/jfduke3d) — JFDuke3D, the cross-platform port this
  project is built on.
* 3D Realms — Duke Nukem 3D.
* BSzili — the original Amiga port of JFDuke3D this project started from.

License
-------

GPL v2 — see [`LICENSE`](LICENSE). The BUILD engine itself carries its own
separate license terms from Ken Silverman, historically distributed as `BUILDLIC.TXT` alongside
the GPL'd game code; that file is not present in this repository. Refer to the upstream
[jfbuild](https://github.com/jonof/jfbuild) project for the authoritative BUILD engine license
text if you need it.

Warnings
--------

1. You should exercise caution if you choose to use multiplayer features over untrustworthy
   networks with untrustworthy players.
2. 3D Realms and Apogee do not support this port.
