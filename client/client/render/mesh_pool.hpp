//
//  mesh_pool.hpp
//  client
//
//  Created by Antony Searle on 2026-11-22.
//
//  Every mesh's geometry in one vertex array and one index array, and
//  every mesh's materials in one table (docs/meshes.md).  The raster
//  passes draw a mesh as a range of the index array, instanced; the path
//  tracer reads the same arrays.  A vertex names its material, so a mesh
//  of several materials is still one range and one draw.
//
//  MeshPoolData is the CPU side: plain arrays, built once (off the main
//  thread if wanted: nothing here touches Metal or decodes an image) and
//  then only read.  WryMeshPool and WryMaterialTable (WryMeshPool.h) hold
//  the Metal objects made from it.
//
//  MeshDrawList is one frame's instances, by mesh.
//

#ifndef mesh_pool_hpp
#define mesh_pool_hpp

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "ShaderTypes.h"
#include "gltf.hpp"

namespace wry {

    // A mesh's place in the pool.  Its triangles are indices
    // [index_offset, index_offset + index_count), three per triangle,
    // counter-clockwise seen from the front; the indices are absolute
    // (into the pool's vertex array, not relative to vertex_offset).
    struct PoolMesh {
        std::uint32_t vertex_offset = 0;
        std::uint32_t vertex_count = 0;
        std::uint32_t index_offset = 0;
        std::uint32_t index_count = 0;
        // Object-space bounds of the vertices its triangles use (both
        // zero for a mesh with no triangles)
        simd_float3 lo = {};
        simd_float3 hi = {};
        // Some triangle's material is double-sided: the mesh is drawn
        // without back-face culling (its other materials' back faces are
        // discarded per fragment)
        bool double_sided = false;
    };

    struct MeshPoolData {

        std::vector<PoolVertex> vertices;
        std::vector<std::uint32_t> indices;
        std::vector<PoolMesh> meshes;
        std::vector<std::string> names;             // by mesh: what find() looks for
        // The table every vertex's material indexes, and the image files
        // its materials name (an image index is into `images`; an image
        // used by several meshes is here once)
        std::vector<gltf::Material> materials;
        std::vector<std::filesystem::path> images;

        // Append a mesh: its vertices, and its triangles as indices into
        // them (relative; made absolute here).  `index_count` is rounded
        // down to whole triangles, and a triangle with an index out of
        // range is dropped (a count comes back through `dropped`), so the
        // pool's indices are always in range.  Each vertex's material is
        // relative to `material_base` (an index into `materials`, which
        // must already hold the mesh's materials); one that lands past
        // the table is given `material_base`, so a vertex's material is
        // in range whenever the table has an entry there.  Returns the
        // mesh's id (its position in `meshes`).
        int add(std::string name,
                const PoolVertex* vertex_data, std::size_t vertex_count,
                const std::uint32_t* index_data, std::size_t index_count,
                std::uint32_t material_base,
                std::size_t* dropped = nullptr);

        // Append a model as one mesh: its materials at the end of the
        // table, its images merged into `images` (by path), then its
        // vertices and indices.  Returns the mesh's id.
        int add(std::string name, const gltf::Model& model);

        // The id of the first mesh of that name, or -1
        int find(const std::string& name) const;

    };

    // A mesh's run of a frame's instances, laid end to end by mesh
    struct MeshRun {
        std::uint32_t mesh;
        std::uint32_t base;     // its first instance
        std::uint32_t count;
    };

    // One frame's mesh instances.  Each mesh's are kept in the order they
    // were added (the path tracer's image depends on the order); the
    // onscreen flag marks what the raster passes would draw (the rest
    // lies in the path tracer's margin: it casts and reflects only).
    struct MeshDrawList {

        struct Batch {
            std::vector<MeshInstanced> instances;
            std::vector<bool> onscreen;
        };

        std::vector<Batch> batches;     // by mesh id

        // Empty, for a pool of `mesh_count` meshes (the vectors keep
        // their capacity from frame to frame)
        void reset(std::size_t mesh_count);

        // An id outside the pool is ignored
        void add(int mesh, const MeshInstanced& instance, bool onscreen);

        std::size_t instance_count() const;

        // Where each mesh's instances go when every batch is laid end to
        // end in mesh order (batches past `meshes` are left out, of the
        // layout too): a run per mesh that has instances and triangles.
        // A mesh with instances but no triangles gets no run, but its
        // instances keep their place, so every run's base is the count of
        // instances in the batches before it.  `total` receives the
        // number of instances laid out.
        std::vector<MeshRun> runs(const std::vector<PoolMesh>& meshes, std::size_t* total = nullptr) const;

    };

} // namespace wry

#endif /* mesh_pool_hpp */
