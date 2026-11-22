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

        // Append a mesh: its vertices, and its triangles as indices into
        // them (relative; made absolute here).  `index_count` is rounded
        // down to whole triangles, and a triangle with an index out of
        // range is dropped (a count comes back through `dropped`), so the
        // pool's indices are always in range.  Returns the mesh's id (its
        // position in `meshes`).
        int add(const MeshVertex* vertex_data, std::size_t vertex_count,
                const std::uint32_t* index_data, std::size_t index_count,
                std::size_t* dropped = nullptr);

        // A mesh of unshared vertices, three per triangle in order (what
        // io/Wavefront.cpp makes): the indices are 0, 1, 2, ...
        int add_unindexed(const MeshVertex* vertex_data, std::size_t vertex_count);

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

    };

} // namespace wry

#endif /* mesh_pool_hpp */
