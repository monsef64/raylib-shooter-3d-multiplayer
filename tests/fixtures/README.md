# Test fixtures

FBX files used by `tests/core_tests.cpp` (headless loader tests):

- `sausage_skinned_anim.fbx` — skinned mesh (3-bone chain + skin deformer)
  with three animation stacks (`Skeleton|Base`, `Skeleton|Spin`,
  `Skeleton|Wiggle`). From the ufbx test-data set
  (`blender_279_sausage_7400_binary.fbx`).
- `cube_texture.fbx` — static textured cube with a Phong material
  (diffuse colour, external texture reference). From the ufbx test-data
  set (`max2009_cube_texture_5800_ascii.fbx`).

Source: https://github.com/ufbx/ufbx test data (MIT / public domain,
see `third_party/ufbx/LICENSE`).
