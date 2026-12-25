# FBX weapon models (optional)

Drop FPS arms/weapon FBX files in `assets/models/` (this folder works too)
and the game uses them in place of the built-in box viewmodels:

- `m4.fbx`      — M4 viewmodel (arms + rifle)
- `pistol.fbx`  — pistol viewmodel
- `knife.fbx`   — knife viewmodel (a `katana.fbx` in this folder also works)
- `sniper.fbx`  — sniper viewmodel (a legacy `rpg.fbx` also works)
- `throwable_grenade.fbx` or `grenade.fbx` — grenade throw viewmodel

Each file is one rigged scene (mesh(es) + skeleton + animation stacks).
Animation stacks are matched by name (case-insensitive substrings):
`idle`, `shoot`/`fire`, `ads`/`aim` (+ ADS fire), `reload`, `draw`/`equip`,
`holster`, `melee`/`swing`/`slash`, `throw`/`grenade`, `walk`, `run`, `jump`.
Actual stack names may differ from that list — anything containing those
words works. Textures next to the FBX file (or embedded in it) are picked
up automatically.

These FBX models are for the first-person view. Remote players/bots are
generated articulated characters holding generated weapon meshes.

Any path works too: press `` ` `` in game and run e.g.
`loadviewmodel m4 C:\packs\fps\rifle.fbx` — the path is saved to `save.cfg`
and reloaded on startup. `viewmodel` lists what is loaded,
`unloadviewmodel <weapon>` goes back to the box model, and
`vm_offset` / `vm_rotate` / `vm_scale` tune the placement (saved too).

See the "FBX viewmodel weapons" section in the top-level README.
