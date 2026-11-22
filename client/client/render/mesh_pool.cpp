//
//  mesh_pool.cpp
//  client
//
//  Created by Antony Searle on 2026-11-22.
//

#include "mesh_pool.hpp"

#include <algorithm>
#include <cmath>

#include "test.hpp"

namespace wry {

    static_assert(sizeof(PoolVertex) == 64, "PoolVertex is read by the shaders as 64 bytes");
    static_assert(alignof(PoolVertex) == 4);
    static_assert(sizeof(MeshMaterial) == 112, "MeshMaterial is read by the shaders as 112 bytes");
    static_assert(alignof(MeshMaterial) == 16);
    static_assert(offsetof(MeshMaterial, base_color_factor) == 48);
    static_assert(offsetof(MeshMaterial, metallic_factor) == 80);

    int MeshPoolData::add(std::string name,
                          const PoolVertex* vertex_data, std::size_t vertex_count,
                          const std::uint32_t* index_data, std::size_t index_count,
                          std::uint32_t material_base,
                          std::size_t* dropped) {
        PoolMesh m;
        m.vertex_offset = (std::uint32_t)vertices.size();
        m.vertex_count = (std::uint32_t)vertex_count;
        m.index_offset = (std::uint32_t)indices.size();
        vertices.insert(vertices.end(), vertex_data, vertex_data + vertex_count);
        for (std::size_t i = m.vertex_offset; i != vertices.size(); ++i) {
            const std::uint64_t material = (std::uint64_t)material_base + vertices[i].material;
            vertices[i].material = (material < materials.size()) ? (std::uint32_t)material : material_base;
        }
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
                const PoolVertex& v = vertices[m.vertex_offset + j];
                const simd_float3 p = simd_make_float3(v.position[0], v.position[1], v.position[2]);
                m.lo = any ? simd_min(m.lo, p) : p;
                m.hi = any ? simd_max(m.hi, p) : p;
                any = true;
                if ((v.material < materials.size()) && materials[v.material].double_sided)
                    m.double_sided = true;
            }
        }
        m.index_count = (std::uint32_t)indices.size() - m.index_offset;
        if (dropped)
            *dropped = bad;
        meshes.push_back(m);
        names.push_back(std::move(name));
        return (int)meshes.size() - 1;
    }

    int MeshPoolData::add(std::string name, const gltf::Model& model) {
        const std::uint32_t material_base = (std::uint32_t)materials.size();
        // The model's images' places in the pool's list
        std::vector<int> image_map(model.images.size());
        for (std::size_t i = 0; i != model.images.size(); ++i) {
            auto it = std::find(images.begin(), images.end(), model.images[i]);
            if (it == images.end()) {
                images.push_back(model.images[i]);
                image_map[i] = (int)images.size() - 1;
            } else {
                image_map[i] = (int)(it - images.begin());
            }
        }
        for (gltf::Material material : model.materials) {
            for (int* image : {&material.base_color_image, &material.metallic_roughness_image,
                               &material.normal_image, &material.occlusion_image, &material.emissive_image})
                *image = ((*image >= 0) && ((std::size_t)*image < image_map.size())) ? image_map[(std::size_t)*image] : -1;
            materials.push_back(std::move(material));
        }
        // A model with vertices has at least one material (io/gltf.hpp);
        // one made by hand without any still gets a table entry
        if (materials.size() == material_base)
            materials.push_back(gltf::Material{});
        std::vector<PoolVertex> converted(model.vertices.size());
        for (std::size_t i = 0; i != converted.size(); ++i) {
            const gltf::Vertex& in = model.vertices[i];
            PoolVertex& out = converted[i];
            out = PoolVertex{};
            for (int k = 0; k != 3; ++k) {
                out.position[k] = in.position[k];
                out.normal[k] = in.normal[k];
            }
            for (int k = 0; k != 4; ++k) {
                out.tangent[k] = in.tangent[k];
                const float c = std::isfinite(in.color[k]) ? std::clamp(in.color[k], 0.0f, 1.0f) : 1.0f;
                out.color[k] = (unsigned short)std::lround(c * 65535.0f);
            }
            out.coordinate[0] = in.uv[0];
            out.coordinate[1] = in.uv[1];
            out.material = in.material;
        }
        return add(std::move(name), converted.data(), converted.size(),
                   model.indices.data(), model.indices.size(), material_base);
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

    // Meshes share the arrays: a later mesh's indices are offset past the
    // earlier ones' vertices, bounds cover the used vertices only, a
    // triangle with an index out of range is dropped whole, materials are
    // rebased onto the table (and never left out of its range), and a
    // mesh is double-sided if a triangle's material is
    define_test("mesh_pool") {
        auto vertex = [](float x, float y, float z, std::uint32_t material = 0) {
            PoolVertex v = {};
            v.position[0] = x;
            v.position[1] = y;
            v.position[2] = z;
            v.material = material;
            return v;
        };
        MeshPoolData pool;
        pool.materials.resize(3);
        pool.materials[2].double_sided = true;
        // material 1 relative to base 1 is 2 (double-sided); 9 is past the table
        const PoolVertex a[] = {vertex(0, 0, 0, 1), vertex(1, 0, 0, 1), vertex(0, 1, 0, 1), vertex(9, 9, 9, 9)};
        const std::uint32_t ai[] = {0, 1, 2, /* out of range: */ 0, 1, 4, /* a partial triangle: */ 2, 1};
        std::size_t dropped = 0;
        require(pool.add("a", a, 4, ai, 8, 1, &dropped) == 0);
        require(dropped == 1);
        require(pool.vertices[0].material == 2 && pool.vertices[3].material == 1);
        require(pool.meshes[0].double_sided);
        const PoolVertex b[] = {vertex(-1, -2, -3), vertex(1, 2, 3), vertex(0, 0, 5)};
        const std::uint32_t sequence[] = {0, 1, 2, 3, 4};
        require(pool.add("b", b, 3, sequence, 3, 0) == 1);
        require(!pool.meshes[1].double_sided);
        require(pool.vertices.size() == 7);
        require(pool.indices.size() == 6);
        require(pool.meshes[0].index_offset == 0 && pool.meshes[0].index_count == 3);
        require(pool.meshes[1].vertex_offset == 4 && pool.meshes[1].index_offset == 3);
        require(pool.meshes[1].vertex_count == 3 && pool.meshes[1].index_count == 3);
        require(pool.indices[3] == 4 && pool.indices[4] == 5 && pool.indices[5] == 6);
        // the unused vertex (9, 9, 9) is outside mesh 0's bounds
        require(simd_equal(pool.meshes[0].lo, simd_make_float3(0, 0, 0)));
        require(simd_equal(pool.meshes[0].hi, simd_make_float3(1, 1, 0)));
        require(simd_equal(pool.meshes[1].lo, simd_make_float3(-1, -2, -3)));
        require(simd_equal(pool.meshes[1].hi, simd_make_float3(1, 2, 5)));

        // A mesh with no vertices takes no room, and one whose indices
        // are not whole triangles keeps its vertices but only the whole
        // triangles; the mesh after them starts where they end
        require(pool.add("none", nullptr, 0, nullptr, 0, 0) == 2);
        require(pool.meshes[2].vertex_count == 0 && pool.meshes[2].index_count == 0);
        require(pool.meshes[2].vertex_offset == 7 && pool.meshes[2].index_offset == 6);
        require(simd_equal(pool.meshes[2].lo, simd_make_float3(0, 0, 0)));
        require(simd_equal(pool.meshes[2].hi, simd_make_float3(0, 0, 0)));
        const PoolVertex c[] = {vertex(0, 0, 0), vertex(2, 0, 0), vertex(0, 2, 0), vertex(5, 5, 5), vertex(6, 6, 6)};
        require(pool.add("c", c, 5, sequence, 5, 0) == 3);
        require(pool.meshes[3].vertex_offset == 7 && pool.meshes[3].vertex_count == 5);
        require(pool.meshes[3].index_offset == 6 && pool.meshes[3].index_count == 3);
        require(simd_equal(pool.meshes[3].hi, simd_make_float3(2, 2, 0)));
        require(pool.vertices.size() == 12 && pool.indices.size() == 9);
        for (std::uint32_t i : pool.indices)
            require(i < pool.vertices.size());
        for (const PoolVertex& v : pool.vertices)
            require(v.material < pool.materials.size());
        require(pool.names.size() == 4 && pool.names[1] == "b" && pool.names[3] == "c");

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

    // Two models into one pool: the second's materials follow the
    // first's and its vertices name them there; an image both use is
    // listed once; colours become 16-bit; a model without materials
    // still gets a table entry; a mesh is double-sided exactly when a
    // material its triangles use is
    define_test("mesh_pool_models") {
        auto model_with = [](std::size_t materials, std::initializer_list<const char*> images) {
            gltf::Model m;
            m.materials.resize(materials);
            for (const char* image : images)
                m.images.push_back(image);
            for (std::uint32_t i = 0; i != 3; ++i) {
                gltf::Vertex v = {};
                v.position[0] = (float)i;
                v.normal[2] = 1.0f;
                v.tangent[0] = 1.0f;
                v.tangent[3] = -1.0f;
                v.uv[0] = 0.25f;
                v.color[0] = 1.0f;
                v.color[1] = 0.5f;
                v.color[2] = 2.0f;      // clamped
                v.color[3] = 1.0f;
                v.material = materials ? (std::uint32_t)(materials - 1) : 0;
                m.vertices.push_back(v);
            }
            m.indices = {0, 1, 2};
            return m;
        };
        MeshPoolData pool;
        gltf::Model first = model_with(2, {"a.png", "shared.png"});
        first.materials[0].base_color_image = 0;
        first.materials[1].normal_image = 1;
        gltf::Model second = model_with(1, {"shared.png", "b.png"});
        second.materials[0].base_color_image = 0;
        second.materials[0].occlusion_image = 1;
        second.materials[0].emissive_image = 7;     // out of the model's range: none
        require(pool.add("first", first) == 0);
        require(pool.add("second", second) == 1);
        require(pool.add("bare", model_with(0, {})) == 2);
        require(pool.materials.size() == 4);
        require(pool.images.size() == 3);
        require(pool.images[0] == "a.png" && pool.images[1] == "shared.png" && pool.images[2] == "b.png");
        require(pool.materials[0].base_color_image == 0 && pool.materials[1].normal_image == 1);
        require(pool.materials[2].base_color_image == 1 && pool.materials[2].occlusion_image == 2);
        require(pool.materials[2].emissive_image == -1);
        require(pool.vertices[0].material == 1);    // first's last material
        require(pool.vertices[3].material == 2);    // second's only
        require(pool.vertices[6].material == 3);    // the entry made for the bare model
        const PoolVertex& v = pool.vertices[4];
        require(v.position[0] == 1.0f && v.normal[2] == 1.0f && v.tangent[3] == -1.0f && v.coordinate[0] == 0.25f);
        require(v.color[0] == 65535 && v.color[1] == 32768 && v.color[2] == 65535 && v.color[3] == 65535);
        require(pool.indices[3] == 3 && pool.indices[8] == 8);
        require(pool.names[1] == "second");
        // a mesh is double-sided if a material one of its triangles uses is
        require(!pool.meshes[0].double_sided && !pool.meshes[1].double_sided);
        gltf::Model fence = model_with(2, {});
        fence.materials[1].double_sided = true;     // the one its vertices name
        require(pool.add("fence", fence) == 3);
        require(pool.meshes[3].double_sided);
        gltf::Model wall = model_with(2, {});
        wall.materials[0].double_sided = true;      // not the one its vertices name
        require(pool.add("wall", wall) == 4);
        require(!pool.meshes[4].double_sided);
        co_return;
    };

} // namespace wry
