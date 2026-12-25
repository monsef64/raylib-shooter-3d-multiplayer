# FBX first-person viewmodels (optional)

Drop FPS arms/weapon FBX files here and the game uses them in place of the
built-in box viewmodel for that weapon:

- `m4.fbx`      — M4 viewmodel (arms + rifle)
- `pistol.fbx`  — pistol viewmodel
- `katana.fbx`  — katana viewmodel
- `rpg.fbx`     — RPG viewmodel

Each file is one rigged scene (mesh(es) + skeleton + animation stacks).
Animation stacks are matched by name: `idle`, `shoot`/`fire`, `reload`,
`equip`/`draw`, and `swing`/`slash` (katana). Textures next to the FBX file
(or embedded in it) are picked up automatically.

Any path works too: press `` ` `` in game and run e.g.
`loadviewmodel m4 C:\packs\fps\rifle.fbx` — the path is saved to `save.cfg`
and reloaded on startup. `viewmodel` lists what is loaded,
`unloadviewmodel <weapon>` goes back to the box model, and
`vm_offset` / `vm_rotate` / `vm_scale` tune the placement (saved too).

See the "FBX viewmodel weapons" section in the top-level README.
