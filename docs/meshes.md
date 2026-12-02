# Meshes: one pool, glTF, bindless materials

Status: BUILT 2026-11-22, stages 0 to 5 (branch `meshes`); MERGED into
main 2026-12-03 (fast-forward to fea356c).  What is left is under "Open".  This file is the plan, the decisions and
the log; docs/todo.md and docs/done.md point here.

## Why

Symbol slabs (2D signed-distance fields extruded with filleted edges) carry
most game pieces, but they are not general enough for buildings and
vehicles, so meshes stay and more are coming.  Before this work the mesh
path was eight hard-coded Wavefront OBJs, each a `WryMesh` ivar of the world
scene with its own vertex buffer, six hand-assigned textures and one draw
per pass, and the path tracer kept a fixed-size copy of all of it (eight
slots, 48 texture bindings, its own vertex buffer).

The plan follows constref's Vulkan lessons
(https://github.com/nickenchev/modern-vulkan, lesson_04) where they fit
Metal and this game:

- glTF 2.0 instead of Wavefront;
- every mesh's vertices and indices in one pool;
- materials in one table that holds the textures' handles ("bindless"), so
  no draw rebinds a texture;
- the deferred renderer's inputs follow glTF's material conventions;
- assets decode on the pool under the splash and the menu, as they already
  do (docs/async_loading.md: disk is not the cost, PNG decode is).

## Decisions

Antony's, 2026-11-22, unless marked.

1. **Parser: cgltf**, vendored (one MIT C header), for the JSON, the
   buffers and the accessors.  Images stay with libpng (`from_png`), which
   the preload and the texture cache already use; no stb_image.
2. **Material id per vertex.**  A multi-material mesh stays one draw, and
   the path tracer finds a hit's material where it finds its normal.
3. **Axes: files are conformant glTF (+Y up); the loader rotates to the
   game's +Z up.**  Units are metres (1 unit = 1 m).
4. **Packaging: `.gltf` + `.bin` + external PNGs.**  An image used by
   several meshes is one file, one decode and one texture (the cache is
   keyed by path, modification time and recipe).
5. **The old OBJ meshes may be replaced by new placeholders** rather than
   converted.
6. **One draw per mesh with instances, not one draw in all** (Claude,
   agreed).  The reference issues one multi-draw-indirect command per node
   with one instance each; Metal has no multi-draw-indirect, and this
   world is few kinds with many copies.  A pass binds the pool once and
   issues `drawIndexedPrimitives` per mesh with a base instance, with no
   binds between draws once the materials are bindless.  An indirect
   command buffer would only pay off with GPU culling.
7. **One vertex layout; missing attributes are made at load** (Claude,
   agreed): face normals, tangents from the UVs, uv 0, colour white, with
   a warning.  The shaders pull vertices from a raw buffer by index (there
   is no MTLVertexDescriptor), so a second layout would mean a second pool
   and a second set of pipelines; nothing needs one (no skinning).
8. **Front faces are counter-clockwise** (Claude, 2026-11-22), glTF's
   rule and what the OBJs already were.  The old path drew each triangle
   as its own degenerate-joined strip, whose odd position flipped the
   winding to Metal's default clockwise front; the pool draws triangle
   lists and sets the winding for its draws instead.
9. **Pool indices are absolute** (Claude, 2026-11-22): into the pool's
   vertex buffer, not relative to the mesh's first vertex.  The draws need
   no base vertex and the path tracer reads `vertices[indices[i]]` with no
   per-mesh offset.  32-bit indices throughout.
10. **The pool is rebuilt whole when the set of meshes changes** (Claude,
    2026-11-22).  All geometry is a few megabytes; an allocator for
    growing it in place is not worth having.

## Stages

Each stage lands as commits on `meshes`, with the check named.  The
reference frames are a save with every mesh kind on screen (piles,
containers, a mine, a furnace, the ship), loaded and stepped to a fixed
step offscreen, then screenshotted in four raster views and four
path-traced views (8 samples), plus map mode, wireframe and a second scene
in one process; the raster frames and the path-traced frames are each
identical run to run, so "identical" below means every pixel of every
frame.

0. **`--saves DIR`** so driven runs leave the player's saves alone.
   DONE 2026-11-22 (aa98b4c).
1. **The pool, on the existing OBJs.**  DONE 2026-11-22.
   `render/mesh_pool.{hpp,cpp}` (MeshPoolData: vertices, indices, mesh
   ranges and bounds; MeshDrawList: a frame's instances by mesh) and
   `render/WryMeshPool.{h,mm}` (the two Metal buffers; `prepare` copies
   the frame's instances into the arena once, `encode` draws each mesh
   with instances in each pass).  The world scene's meshes are ids into
   the pool; the pool is cached for the process.  The path tracer builds
   its BVHs from the pool and reads the pool's vertex and index buffers
   in place (its own vertex copy is gone).  `WryMesh` is deleted.
   Check: all reference frames identical to main's.  Reviewed (four
   lenses, each finding re-verified); see "Review log" below.
   Still as before after this stage: six textures bound per mesh per
   pass, the path tracer's eight texture slots, OBJ loading.
2. **Bindless material table.**  DONE 2026-11-22.  `MeshMaterial`
   (ShaderTypes.h) is six texture handles; `WryMaterialTable`
   (WryMeshPool.h) writes each texture's `gpuResourceID` into a plain
   buffer of them, keeps the textures alive, and declares them to each
   encoder that reads the table (`useResources`; shaders reach them
   through the buffer, so Metal cannot see the use otherwise).  A shader
   takes the table as `const device MeshMaterial* materials
   [[buffer(n)]]` and samples `materials[i].albedo` directly: no texture
   array, no index indirection.  A vertex names its material in
   `MeshVertex::coordinate.z` (set by `MeshPoolData::add`; one material
   per mesh for now), passed flat to the fragment; the path tracer reads
   it from a hit triangle's first vertex.  The mesh G-buffer and shadow
   fragment functions take the table; a pass binds the vertex, instance
   and material buffers once and nothing between draws.  The path
   tracer's eight slots and 48 texture bindings (`WRY_PT_MAX_MESHES`) are
   gone.  A table shorter than the pool's vertices name is refused by
   both renderers (nothing drawn, logged once) rather than read past its
   end.
   Check: all reference frames identical to main's; a run under Metal's
   API and shader validation (MTL_DEBUG_LAYER=1, MTL_SHADER_VALIDATION=1,
   error mode nslog) reports only redundant-binding warnings, fewer than
   main (the per-mesh texture binds are gone).
   Still as before: OBJ loading, unshared 80-byte vertices, six separate
   maps per material, the world-map quad's classic texture bindings.
3. **glTF.**  DONE 2026-11-22.  Wavefront is gone.
   - `io/gltf.{hpp,cpp}` on vendored cgltf 1.15 (`io/cgltf.h`): a file
     becomes one triangle list in the game's conventions (the header
     says which), every primitive of its default scene placed by its
     node; materials carry glTF's factors and name their images as
     files.  What a file lacks is made; what is not read is skipped with
     a warning (shown in the floating log when the library is built).
     Tested with a quad through the whole path, missing attributes, a
     mirrored node, garbage, every truncation of a good file and
     bit-flipped copies.
   - `PoolVertex` (ShaderTypes.h, 64 bytes): position, material index,
     normal, tangent with handedness, uv, 16-bit linear colour.
     `MeshVertex` remains for the world-map quad and the debug pipelines
     only.
   - `MeshMaterial` (112 bytes): five maps (base colour, normal,
     metallic-roughness, occlusion, emissive) and glTF's factors, alpha
     cutoff, clear-coat strength and a double-sided flag.  A material
     without a map gets the table's neutral one (white; a normal exact to
     2^-15), so the factor alone stands.
   - `MeshPoolData::add(name, model)` puts a model's vertices and indices
     in the pool, its materials at the end of the table and its images
     in one list (a file used by several meshes once).  `WryMeshLibrary`
     makes the Metal objects: the textures through the context's cache,
     sRGB for base colour and emissive, linear for the rest.  The library
     is cached for the process and never freed, which is what keeps the
     textures the table's handles name alive for frames in flight
     (`useResources` does not retain).
   - Shaders: `deferred::pool_vertex_function` / `pool_fragment_function`
     / `pool_shadow_*` (Shaders.metal) and the path tracer's mesh hit
     share `pool_surface_values` and `pool_shading_normal`
     (ShaderSurfaces.h): the tangent frame is MikkTSpace's convention
     (unit normal and tangent interpolated without renormalizing,
     bitangent w cross(N, T) per fragment).  The shadow pass reads a
     texture only for a cut-out material.
   - Assets, in `~/Desktop/assets` (outside git): `tools/gltf_write.py`
     (arrays to .gltf + .bin: turns the generators' +Z up and v-up to
     glTF's, computes tangents) and `tools/obj2gltf.py` (a one-off
     converter).  `ship_gen.py`, `sandbox_gen.py`, `sandbox_photo.py` and
     `stockpile_gen.py` write `meshes/*.gltf` directly; `furnace`, `mine`
     and `container20` were converted from their OBJs (their sources are
     old .blend files).  Materials reproduce the old hand-assigned looks
     (the grey-187 roughness the scene used to bind is the factor
     0.4969).  The truck mesh, which nothing instanced, is not carried
     over.  The old .obj / .mtl files and scripts are backed up in
     `backup_2026-11-22/` and still in place (stage 5 removes them).
   - The preload reads models on the pool (`AssetPreload::model`): the
     whole set in about 20 ms in Debug.
   Check: against main's frames, the raster views differ by at most one
   8-bit level in 97 to 99% of the pixels that differ at all (0.5 to 2.8%
   of each frame, all on meshes), by 2 in most of the rest, and by 3 to
   11 at about 140 pixels on the fully metallic mine and furnace, whose
   default normal is now exactly flat where the old blue.png was (127,
   127, 255); map mode is identical; the path-traced albedo view is
   identical and its normal view within one level.  Frames from the
   generators' own output match frames from the converted OBJs to a
   handful of single-level pixels.  Clean under Metal API and shader
   validation; Debug and Release suites pass.
   Left for stage 4: a double-sided material is not yet seen from behind
   by the path tracer's primary rays, nor a cut-out's holes by any of its
   rays; nothing ships with a cut-out, emissive or clear-coat material to
   exercise those paths.  (Material images were premultiplied as first
   built; the review's fixes load them straight.)
4. **Material features.**  DONE 2026-11-22.  The data and the raster
   shaders came with stage 3; this stage made the path tracer agree and
   exercised every path.
   - `meshes/material_test.gltf` (assets `tools/material_test_gen.py`;
     in the catalog as `material_test`): one mesh, eight materials, a
     sample a cell apart for each feature: vertex colour; a
     metallic-roughness map; a normal map with occlusion at scale 1 and
     at scale 0.25 / strength 0.5; a cut-out grating (alpha MASK),
     double-sided and single-sided; an emissive map with a factor and
     strength 4; clear-coat.  Its grating's transparent texels are
     magenta, so a premultiplied or uncut read would show.
   - The path tracer's triangles carry two flags from their material
     (PathTraceTypes.h): primary rays now meet the back of a
     double-sided material, and every ray tests a cut-out material's
     coverage at the hit (the raster's test, at the map's finest level)
     and passes through its holes.  The BVH triangles are rebuilt when
     the material table changes as well as the pool.
   - A mesh with a double-sided material is drawn unculled, and its
     single-sided materials' back faces are discarded per fragment.
   Check: `mesh-preview "material_test"` in the raster and path-traced
   (64 samples), and again turned 180 degrees: the two renderers agree on
   every sample, including the holes and their shadows, the bump scale,
   the emission and the varnish; from behind, the double-sided grating
   shows and the single-sided one does not (its shadow still falls); no
   magenta fringe.  The picture is assets `mesh_material_test.png`
   (raster, path-traced, path-traced normals; then both from behind).
   Clean under Metal API and shader validation; the reference frames are
   unchanged; Debug and Release suites pass.
   Differences that remain between the renderers here are lighting, not
   materials: the path tracer shows the emissive sample lighting the
   ground, which the raster cannot.
5. **A mesh catalog.**  DONE 2026-11-22 (ahead of stage 4, whose test
   asset needs a way onto the board).  `assets/meshes.json` (in the repo;
   copied into the bundle with the other text assets) lists the meshes
   the renderer loads, each a name, a glTF file relative to the binary
   assets folder, a scale (board cells per file unit) and an offset; and
   maps the game's roles (SINK, SOURCE, CONTAINER, PILE, SHIP_PROW,
   SHIP_HOLD, SHIP_STERN) to mesh names.  It is a presentation table
   (`presentation().mesh`, game/presentation.{hpp,cpp}): read once at
   startup, with the shipped catalog compiled in as the fallback (a test
   holds the two equal).  The world scene preloads and builds its library
   from the catalog, in name order, and draws roles; its seven mesh ivars
   and the container, pile, mine and furnace scale constants are gone
   (the pile's 1/12 nudge north and the hold's floor height stay in the
   scene: they belong to the tile art and the ship's shape, not to a
   mesh).  A mesh no role names is still loaded.
   `mesh-preview NAME [Coordinate] [YAW]` (console; local) stands any
   catalog mesh on a tile to look at it in either renderer;
   `mesh-preview "off"` clears them.
   Check: all reference frames identical to stage 3's.
   Clean-up: the generators' old outputs (ship_*.obj, ship.mtl,
   sandbox.obj / .mtl, stockpile.obj / .mtl) are deleted from the assets
   folder (copies in `backup_2026-11-22/`).  Kept there: furnace.obj,
   mine.obj and Container20_Proxy.obj, which `obj2gltf.py` converts
   (their commands are in the script's header and below), and antony's
   other .obj files, which the game never loaded.

       obj2gltf.py furnace.obj meshes/furnace.gltf --name Furnace --metallic 1 --roughness 0.4969329950608704
       obj2gltf.py mine.obj meshes/mine.gltf --name Mine --metallic 1 --roughness 0.4969329950608704
       obj2gltf.py Container20_Proxy.obj meshes/container20.gltf --name Container20 --metallic 1 \
           --roughness 0.4969329950608704 --base-color-texture ../testpattern.png \
           --normal-texture ../Container20_Normal.png --occlusion-texture ../Container20_AO.png

## Open

- Nothing was run in a window; every check was offscreen (Debug with
  ASan + UBSan, Release, and the suite under TSan with no reports).
  After the merge, main's Debug and Release suites and both smoke
  scripts pass, and a new game with a container and the material test
  mesh previewed draws as it did on the branch.
- The last commit (the final review's fixes) has not itself been
  reviewed by a second agent.
- Adding a mesh: export glTF (.gltf + .bin + PNGs, +Y up, tangents on if
  it has a normal map) or write one with `tools/gltf_write.py`, put it in
  `~/Desktop/assets/meshes/`, add it to `assets/meshes.json`, and look at
  it with `mesh-preview`.  A new ROLE needs a line in presentation.hpp
  and a place in the scene that draws it.
- An instance's transform must not mirror (see Notes).
- The path tracer tests a cut-out's coverage at the map's finest level;
  the raster filters by distance.  Far away the holes of a fine grating
  differ between them.
- Non-power-of-two material images get box-filtered mips (the kernel
  filter needs powers of two), which for a cut-out bleeds the transparent
  texels' colour into the smaller levels.
- Texture memory is unmeasured for real art: see the first note below.
- The furnace, mine and container are still conversions of old OBJs;
  the truck mesh is gone from the game (truck2.obj is still in assets).
- The mesh generators and converters live outside git.

## Notes

- Texture memory is the scaling limit, not draws: a unique 1024^2 albedo +
  normal + ORM set is about 16 MiB with mips, on top of the 237 MiB the
  asset cache already holds.  Shared tiling materials, vertex colour and
  palettes (as the ship uses) before unique bakes; compressed formats
  later.
- The world-map quad is not a pool mesh: it has its own pipeline
  (`deferred::vertex_function` over MeshVertex with
  `map_fragment_function`, nearest sampling), its own per-frame vertices
  and six classically bound maps.
- `MeshInstanced.metallic`, `.roughness` and `.emissive` are read by no
  shader.
- An instance's transform must not mirror: the winding and the tangent's
  handedness assume it is right-handed (a mirrored NODE in a file is
  handled at load).
- A mesh file names images by relative URI; the texture cache is keyed
  by the path as written from the working directory, so two files
  reaching one image through different spellings would make two
  textures.  The loader normalizes `..`, which covers what the tools
  write.
- `render/mesh.{hpp,cpp}` (procedural mesh experiments, 1080 lines) is
  no longer used by anything that draws.
- The generators and converters live with the assets, outside git
  (todo.md's LATER item would move them into the repo).
- Requires argument buffers tier 2 (`WryMaterialTable` aborts without):
  every Apple silicon GPU has it.  On another backend the same shape is
  a descriptor-indexed texture array plus an index per material.
- Metal's validation layer in assert mode stops at a fault that predates
  this work (`mip::downsample_kernel` uses 59904 bytes of threadgroup
  memory; the limit is 32768), so validated runs here use
  `MTL_DEBUG_LAYER_ERROR_MODE=nslog`.  Recorded in todo.md.

## Review log

Each stage is reviewed from a frozen worktree by four critics (correctness;
Metal state and lifetime; the path tracer; build variants, tests and docs),
and each finding is then re-traced by a second agent told to refute it.
Only what survives is acted on.

- **Stages 4 and 5 and the stage 3 fixes** (02adbbc, 302f8be, 5c3f7e5),
  2026-11-22, on Opus (the earlier reviews ran on the session's model),
  with lenses: do the previous fixes hold; the catalog and the preview
  command; the path tracer's material flags and its agreement with the
  raster; threads, lifetime and docs.  The path tracer lens found
  nothing.  Kept and fixed:
  - Two of the previous fixes were incomplete.  The tangent builders gave
    a mirrored corner w = +1 when its tangent had to be made up (a normal
    along +u), so a triangle's corners could still disagree: w is now the
    triangle kind's alone, in gltf.cpp and gltf_write.py.  And the file's
    element limit was checked only after a primitive had been unpacked,
    so a mesh placed by many nodes (or an accessor with no buffer behind
    it) repeated that work each time: the budget is now checked before
    anything is read.
  - The bounds test did not test the hole: its "wrapping" stride did not
    wrap, so cgltf's own validation refused it anyway.  It now uses a
    count that makes the multiplication wrap, and the file limit has a
    test (through `parse_within`, with a limit of a few vertices).
  - Preloaded images still went through `from_png`, which aborts on a
    damaged file, and carried no time, so an image edited between launch
    and the first scene was cached as the new file.  The image preload
    uses `try_from_png` and is stamped as models are.
  - A material image or mesh file with no extension got a cache key that
    never changed (the key stat'ed "name."): keys now come from the path
    as written (`-assetKeyForFile:recipe:`).
  - A `mesh-preview` far from the view dragged the path tracer's grid
    (which covers every item given to it, capped and centred between
    them) off what was in view: previews beyond 64 cells of the focus
    are not emitted.
  - A catalog scale or offset that is finite as a double but not as a
    float was accepted; they are checked as floats.
  - The Source's value label kept a hard-coded place while its mesh
    followed the catalog: the label now hangs off the mesh's place.
- **Stage 3** (460c0a2, b652d86), 2026-11-22, with lenses of its own
  (the loader as a parser of untrusted input; conventions and maths end
  to end from the Python writer to both renderers; Metal layout and
  lifetime; build, tests and docs).  The layouts of PoolVertex and
  MeshMaterial, the axis turn, the normal transform under mirrored and
  non-uniform nodes, the tangent frame against the old OBJ path's, and
  the raster / path tracer agreement on the front face all traced sound.
  Kept and fixed (in the commit after the catalog's):
  - cgltf's validation is not a bounds check: its size arithmetic wraps,
    it never looks at a view's stride or a sparse accessor's count, and
    it reads sparse index data before checking the view lies in its
    buffer.  A crafted file could pass it and read far outside the
    buffer.  `gltf::parse` now checks, by division, that every view lies
    in its buffer and every accessor in its view, refuses unusable
    strides and misaligned data, and refuses sparse accessors outright,
    all before cgltf_validate runs.  Tested with a stride that wraps
    (corrected by the next review: the first version's did not), an odd
    stride, a legitimate stride, an accessor past its view, a view past
    its buffer and a sparse accessor.
  - The "every truncation" test did not test what it said: the GLB
    header's length refused every cut first.  It now also patches the
    container to agree with each cut.
  - A back face's shading normal was the front frame turned about the
    tangent, not the front's normal reversed (glTF's rule).  Latent: no
    double-sided material shipped.
  - Tangent handedness is taken per triangle (from its first vertex),
    but the tangent builders gave one w per welded vertex, so a vertex
    shared across a mirrored UV seam gave some triangle the wrong
    bitangent sign.  Both builders (gltf.cpp and tools/gltf_write.py)
    now split such vertices, and the loader warns about a file whose own
    tangents disagree within a triangle.  That warning then found real
    seams in the converted furnace and mine, re-converted since.
  - A warning quoting a name with bytes that are not UTF-8 would have
    thrown where the scene posts it to the floating log.  Names, warnings
    and errors are cleaned in the loader (`gltf::utf8_clean`) and again
    where the scene shows them.
  - The library's cache key lacked the material images' modification
    times (an edited PNG was not picked up by the next scene) and
    trusted a preloaded model read before the file's time was taken.
    A cache hit is now checked against the images' times, and a
    preloaded model carries the times its files had when read
    (`AssetPreload::take_model` gives nothing if they have moved).
  - Material images were loaded premultiplied, and a damaged .png
    aborted where the header promised a warning.  They load straight
    through `-materialTextureFromFile:` (kernel mips; `try_from_png`
    reports instead of aborting).  Mips of the container's maps changed
    slightly with the filter.
  - The model's vectors were reserved to exact sizes per primitive
    (quadratic copying) and only a primitive, not a file, was capped.
  - Docs and comments that still named the old path; an unused texture
    load; gaps in the tests (two primitives under a mirroring parent
    with TANGENT and COLOR_0, a second scene, a double-sided mesh
    through `add(name, model)`), now covered.
  Not done: a mirrored instance transform is still assumed absent
  (noted under "Notes"); `gltf.hpp` now says plainly that cameras,
  lights, animations and samplers are ignored without a warning.
- **Stage 2** (3070fd4), 2026-11-22: no defect in the bindless path
  (argument-buffer layout, `useResources` in both render passes and the
  compute pass, the float round trip of the material id, the restart key,
  the buffer index shift).  Kept, fixed with stage 3: the path tracer
  refused a short material table silently where this file said both
  renderers log (it logs now); todo.md still listed stage 2 as open; the
  mesh_pool test did not pin the material clamp (that code is gone: a
  vertex's material is an integer now, and one past the table is given
  the mesh's first material, tested); and a latent lifetime hazard: the
  table's own neutral textures were owned by the table alone, and
  declaring a texture to an encoder does not retain it, so a scene
  replaced while its last frame was in flight could have freed them.
  Unreachable then (no material lacked a map); stage 3 makes it routine,
  so the table now belongs to a library that is never freed, and
  WryMeshPool.h states the rule.  Refuted: "path_tracing.md's restart-key
  sentence is stale" (it lists the textures bound, which is still true).
- **Stage 1** (3717b42), 2026-11-22: no correctness, lifetime or
  Release-only defect found.  Kept, all minor, fixed with stage 2:
  docs/async_loading.md and render/docs/metal4_migration.md still
  described per-file mesh buffers and WryMesh; the "mesh pool" load timer
  also covered the material texture loads; a dead lambda
  (newBufferWithArray) in the scene's init; the mesh_pool test did not
  cover a mesh without triangles, vertices that are not whole triangles,
  or the base-instance arithmetic (now `MeshDrawList::runs`, a plain
  function, tested).  Refuted: "a changed mesh file strands the old pool
  in the cache and re-parses all eight" (true, and decision 10; the cache
  never evicts by design, decisions_2026-11-08.md item 15).
