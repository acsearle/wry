//
//  mesh_pool.cpp
//  client
//
//  Created by Antony Searle on 2026-11-22.
//

#include "mesh_pool.hpp"

#include <algorithm>

#include "test.hpp"

namespace wry {

    int MeshPoolData::add(const MeshVertex* vertex_data, std::size_t vertex_count,
                          const std::uint32_t* index_data, std::size_t index_count,
                          std::uint32_t material,
                          std::size_t* dropped) {
        PoolMesh m;
        m.vertex_offset = (std::uint32_t)vertices.size();
        m.vertex_count = (std::uint32_t)vertex_count;
        m.index_offset = (std::uint32_t)indices.size();
        vertices.insert(vertices.end(), vertex_data, vertex_data + vertex_count);
        material = std::min(material, MATERIAL_MAX);
        for (std::size_t i = m.vertex_offset; i != vertices.size(); ++i)
            vertices[i].coordinate.z = (float)material;
        if (vertex_count)
            material_count = std::max(material_count, material + 1);
        std::size_t bad = 0;
        bool any = false;
        for (std::size_t i = 0; i + 3 <= index_count; i += 3) {
            const std::uint32_t a = index_data[i], b = index_data[i + 1], c = index_data[i + 2];
            if ((a >= vertex_count) || (b >= vertex_count) || (c >= vertex_count)) {
                ++bad;
                continue;
            }
            for (std::uint32_t j : {a, b, c}) {
                indices.push_back(m.vertex_offset + j);
                const simd_float3 p = vertex_data[j].position.xyz;
                m.lo = any ? simd_min(m.lo, p) : p;
                m.hi = any ? simd_max(m.hi, p) : p;
                any = true;
            }
        }
        m.index_count = (std::uint32_t)indices.size() - m.index_offset;
        if (dropped)
            *dropped = bad;
        meshes.push_back(m);
        return (int)meshes.size() - 1;
    }

    int MeshPoolData::add_unindexed(const MeshVertex* vertex_data, std::size_t vertex_count,
                                    std::uint32_t material) {
        std::vector<std::uint32_t> sequence(vertex_count - vertex_count % 3);
        for (std::size_t i = 0; i != sequence.size(); ++i)
            sequence[i] = (std::uint32_t)i;
        return add(vertex_data, vertex_count, sequence.data(), sequence.size(), material);
    }

    void MeshDrawList::reset(std::size_t mesh_count) {
        batches.resize(mesh_count);
        for (Batch& b : batches) {
            b.instances.clear();
            b.onscreen.clear();
        }
    }

    void MeshDrawList::add(int mesh, const MeshInstanced& instance, bool onscreen) {
        if ((mesh < 0) || ((std::size_t)mesh >= batches.size()))
            return;
        batches[(std::size_t)mesh].instances.push_back(instance);
        batches[(std::size_t)mesh].onscreen.push_back(onscreen);
    }

    std::size_t MeshDrawList::instance_count() const {
        std::size_t n = 0;
        for (const Batch& b : batches)
            n += b.instances.size();
        return n;
    }

    std::vector<MeshRun> MeshDrawList::runs(const std::vector<PoolMesh>& meshes, std::size_t* total) const {
        std::vector<MeshRun> result;
        std::uint32_t base = 0;
        const std::size_t n = std::min(batches.size(), meshes.size());
        for (std::size_t k = 0; k != n; ++k) {
            const std::uint32_t count = (std::uint32_t)batches[k].instances.size();
            if (count && meshes[k].index_count)
                result.push_back({(std::uint32_t)k, base, count});
            base += count;
        }
        if (total)
            *total = base;
        return result;
    }

    // Two meshes share the arrays: the second's indices are offset past
    // the first's vertices, bounds cover the used vertices only, a
    // triangle with an index out of range is dropped whole, and each
    // mesh's vertices name its material
    define_test("mesh_pool") {
        auto vertex = [](float x, float y, float z) {
            MeshVertex v = {};
            v.position = simd_make_float4(x, y, z, 1.0f);
            return v;
        };
        MeshPoolData pool;
        const MeshVertex a[] = {vertex(0, 0, 0), vertex(1, 0, 0), vertex(0, 1, 0), vertex(9, 9, 9)};
        const std::uint32_t ai[] = {0, 1, 2, /* out of range: */ 0, 1, 4, /* a partial triangle: */ 2, 1};
        std::size_t dropped = 0;
        require(pool.add(a, 4, ai, 8, 5, &dropped) == 0);
        require(dropped == 1);
        const MeshVertex b[] = {vertex(-1, -2, -3), vertex(1, 2, 3), vertex(0, 0, 5)};
        require(pool.material_count == 6);
        require(pool.add_unindexed(b, 3, 2) == 1);
        // every vertex names its mesh's material, the unused one too
        require(pool.material_count == 6);
        for (std::size_t i = 0; i != 4; ++i)
            require(pool.vertices[i].coordinate.z == 5.0f);
        for (std::size_t i = 4; i != 7; ++i)
            require(pool.vertices[i].coordinate.z == 2.0f);
        require(pool.vertices.size() == 7);
        require(pool.indices.size() == 6);
        require(pool.meshes[0].index_offset == 0 && pool.meshes[0].index_count == 3);
        require(pool.meshes[1].vertex_offset == 4 && pool.meshes[1].index_offset == 3);
        require(pool.indices[3] == 4 && pool.indices[4] == 5 && pool.indices[5] == 6);
        // the unused vertex (9, 9, 9) is outside mesh 0's bounds
        require(simd_equal(pool.meshes[0].lo, simd_make_float3(0, 0, 0)));
        require(simd_equal(pool.meshes[0].hi, simd_make_float3(1, 1, 0)));
        require(simd_equal(pool.meshes[1].lo, simd_make_float3(-1, -2, -3)));
        require(simd_equal(pool.meshes[1].hi, simd_make_float3(1, 2, 5)));
        for (std::uint32_t i : pool.indices)
            require(i < pool.vertices.size());
        require(pool.meshes[1].vertex_count == 3 && pool.meshes[1].index_count == 3);

        // A mesh with no vertices takes no room, and one whose vertices
        // are not whole triangles keeps the vertices but indexes only the
        // whole ones; the mesh after them starts where they end
        require(pool.add_unindexed(nullptr, 0, 0) == 2);
        require(pool.meshes[2].vertex_count == 0 && pool.meshes[2].index_count == 0);
        require(pool.meshes[2].vertex_offset == 7 && pool.meshes[2].index_offset == 6);
        require(simd_equal(pool.meshes[2].lo, simd_make_float3(0, 0, 0)));
        require(simd_equal(pool.meshes[2].hi, simd_make_float3(0, 0, 0)));
        const MeshVertex c[] = {vertex(0, 0, 0), vertex(2, 0, 0), vertex(0, 2, 0), vertex(5, 5, 5), vertex(6, 6, 6)};
        require(pool.add_unindexed(c, 5, 1) == 3);
        require(pool.meshes[3].vertex_offset == 7 && pool.meshes[3].vertex_count == 5);
        require(pool.meshes[3].index_offset == 6 && pool.meshes[3].index_count == 3);
        require(simd_equal(pool.meshes[3].hi, simd_make_float3(2, 2, 0)));
        require(pool.vertices.size() == 12 && pool.indices.size() == 9);
        require(pool.material_count == 6);

        MeshDrawList list;
        list.reset(pool.meshes.size());
        MeshInstanced instance = {};
        list.add(1, instance, true);
        list.add(1, instance, false);
        list.add(7, instance, true);    // ignored
        list.add(-1, instance, true);   // ignored
        require(list.instance_count() == 2);
        require(list.batches[0].instances.empty());
        require(list.batches[1].onscreen[0] && !list.batches[1].onscreen[1]);
        list.reset(pool.meshes.size());
        require(list.instance_count() == 0);

        // The runs: meshes 0, 1 and 3 have triangles, 2 has none.  Mesh
        // 2's instance takes a place but gets no run, so mesh 3's base
        // counts it; a mesh without instances gets no run
        list.add(1, instance, true);
        list.add(1, instance, true);
        list.add(2, instance, true);
        list.add(3, instance, true);
        std::size_t total = 0;
        std::vector<MeshRun> runs = list.runs(pool.meshes, &total);
        require(total == 4);
        require(runs.size() == 2);
        require(runs[0].mesh == 1 && runs[0].base == 0 && runs[0].count == 2);
        require(runs[1].mesh == 3 && runs[1].base == 3 && runs[1].count == 1);
        // A list for more meshes than the pool has leaves the extra out
        std::vector<PoolMesh> fewer(pool.meshes.begin(), pool.meshes.begin() + 2);
        runs = list.runs(fewer, &total);
        require(total == 2 && runs.size() == 1 && runs[0].mesh == 1);
        co_return;
    };

} // namespace wry
