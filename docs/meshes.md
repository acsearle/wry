# Meshes: one pool, glTF, bindless materials

Status: IN PROGRESS on branch `meshes` (started 2026-11-22).  Stages 0 to
2 are built; 3 to 5 are planned.  This file is the plan, the decisions and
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
3. **glTF loader**, new assets, the Python generators writing glTF,
   `io/Wavefront.*` deleted.  Check: path-trace comparison (tangent frames
   and welded vertices change the frames slightly).
4. **Material features**: the factors, one occlusion-roughness-metallic
   map, alpha mask and cutoff, double-sided, emissive, clear-coat.
5. **A mesh catalog** in `assets/` (entity kind to file, scale, offset)
   replacing the scene's ivars and constants.

## Notes for later stages

- Texture memory is the scaling limit, not draws: a unique 1024^2 albedo +
  normal + ORM set is about 16 MiB with mips, on top of the 237 MiB the
  asset cache already holds.  Shared tiling materials, vertex colour and
  palettes (as the ship uses) before unique bakes; compressed formats
  later.
- The world-map quad draws through the mesh G-buffer pipeline with its own
  per-frame vertices and its own fragment function (nearest sampling); it
  is not a pool mesh.
- `MeshInstanced.metallic`, `.roughness` and `.emissive` are read by no
  shader.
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
