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
                          std::size_t* dropped) {
        PoolMesh m;
        m.vertex_offset = (std::uint32_t)vertices.size();
        m.vertex_count = (std::uint32_t)vertex_count;
        m.index_offset = (std::uint32_t)indices.size();
        vertices.insert(vertices.end(), vertex_data, vertex_data + vertex_count);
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

    int MeshPoolData::add_unindexed(const MeshVertex* vertex_data, std::size_t vertex_count) {
        std::vector<std::uint32_t> sequence(vertex_count - vertex_count % 3);
        for (std::size_t i = 0; i != sequence.size(); ++i)
            sequence[i] = (std::uint32_t)i;
        return add(vertex_data, vertex_count, sequence.data(), sequence.size());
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

    // Two meshes share the arrays: the second's indices are offset past
    // the first's vertices, bounds cover the used vertices only, and a
    // triangle with an index out of range is dropped whole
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
        require(pool.add(a, 4, ai, 8, &dropped) == 0);
        require(dropped == 1);
        const MeshVertex b[] = {vertex(-1, -2, -3), vertex(1, 2, 3), vertex(0, 0, 5)};
        require(pool.add_unindexed(b, 3) == 1);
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
        co_return;
    };

} // namespace wry
