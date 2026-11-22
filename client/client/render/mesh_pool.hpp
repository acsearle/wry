//
//  mesh_pool.hpp
//  client
//
//  Created by Antony Searle on 2026-11-22.
//
//  Every mesh's geometry in one vertex array and one index array
//  (docs/meshes.md).  The raster passes draw a mesh as a range of the
//  index array, instanced; the path tracer reads the same two arrays.
//
//  MeshPoolData is the CPU side: plain arrays, built once (off the main
//  thread if wanted: nothing here touches Metal) and then only read.
//  WryMeshPool (WryMeshPool.h) holds the Metal buffers made from it.
//
//  MeshDrawList is one frame's instances, by mesh.
//

#ifndef mesh_pool_hpp
#define mesh_pool_hpp

#include <cstddef>
#include <cstdint>
#include <vector>

#include "ShaderTypes.h"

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
    };

    struct MeshPoolData {

        std::vector<MeshVertex> vertices;
        std::vector<std::uint32_t> indices;
        std::vector<PoolMesh> meshes;
        // One past the largest material any vertex names: the material
        // table the pool is drawn with needs at least this many entries
        std::uint32_t material_count = 0;

        // The largest material a vertex can name (coordinate.z is a
        // float: every integer up to here is exact in it)
        static constexpr std::uint32_t MATERIAL_MAX = (1u << 24) - 1;

        // Append a mesh: its vertices, and its triangles as indices into
        // them (relative; made absolute here).  `index_count` is rounded
        // down to whole triangles, and a triangle with an index out of
        // range is dropped (a count comes back through `dropped`), so the
        // pool's indices are always in range.  Every vertex is given
        // `material` (written to its coordinate.z, where the shaders read
        // it; clamped to MATERIAL_MAX).  Returns the mesh's id (its
        // position in `meshes`).
        int add(const MeshVertex* vertex_data, std::size_t vertex_count,
                const std::uint32_t* index_data, std::size_t index_count,
                std::uint32_t material,
                std::size_t* dropped = nullptr);

        // A mesh of unshared vertices, three per triangle in order (what
        // io/Wavefront.cpp makes): the indices are 0, 1, 2, ...
        int add_unindexed(const MeshVertex* vertex_data, std::size_t vertex_count,
                          std::uint32_t material);

    };

    // A mesh's run of a frame's instances, laid end to end by mesh
    struct MeshRun {
        std::uint32_t mesh;
        std::uint32_t base;     // its first instance
        std::uint32_t count;
    };

    // One frame's mesh instances.  Each mesh's are kept in the order they
    // were added (the path tracer's image depends on the order); the
    // onscreen flag marks what the raster passes draw (the rest lies in
    // the path tracer's margin: it casts and reflects only).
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
