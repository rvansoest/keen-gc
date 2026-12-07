# Commander Keen 4, 5 and 6 for the GameCube

A GameCube port of [Omnispeak](https://github.com/sulix/omnispeak), the open source reimplementation of
Commander Keen in "Goodbye, Galaxy!" and "Aliens Ate My Babysitter!". One program per episode.

**No game files are included. You need your own copy of the game.**

## What the GameCube version adds
- Native video, sound and controller code for libogc2, 60 fps by default.
- Display options in the game's own menu: **smooth scaling, scanlines, soft palette, CRT look**,
  **60 fps mode** and **1-pixel scrolling**.
- Playing and saving without a keyboard: named save slots, an overwrite question and L/R for yes/no.

## Install
Put the folder of your episode from the release zip on the root of the SD card (`apps/keen4/`, `apps/keen5/` or
`apps/keen6/`) and copy three files from your own game into it: `AUDIO.CKx`, `EGAGRAPH.CKx` and `GAMEMAPS.CKx`
(`x` = 4, 5 or 6). Then start `default.dol` from Swiss or your loader.

The other `.CKx` files in the zip are the helper files that Omnispeak itself ships.
Keen 6: those are for version 1.4. For version 1.5 copy the files from `apps/keen6/v1.5/` over them
(version 1.5 has not been tested on the console).

## Controls (any controller port)
| Input | Action |
|---|---|
| Control Stick / D-pad | move |
| A | jump |
| B | pogo |
| X | fire |
| Y | enter |
| L / R | yes / no |
| START | menu |
| Z | help |

The copy protection question of Keen 6 is skipped, because there is no keyboard to answer it.

## Building
Docker or podman with the `ghcr.io/extremscorner/libogc2` image:

    ./build.sh            # keen4.dol, keen5.dol, keen6.dol
    ./deploy.sh /path/to/sd

Own code is in `src/`, the engine in `omnispeak/`.

## Licence
GPL-2 or later, like Omnispeak (`omnispeak/LICENSE`). Sound: DBOPL from DOSBox.

Not affiliated with Nintendo or id Software. Commander Keen is a trademark of its owner.
