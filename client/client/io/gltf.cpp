//
//  gltf.cpp
//  client
//
//  Created by Antony Searle on 2026-11-22.
//

#include "gltf.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>

#include "test.hpp"

// cgltf, compiled here and nowhere else.  It is C, written for other
// warning sets than ours
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#define CGLTF_IMPLEMENTATION
#include "cgltf.h"
#pragma clang diagnostic pop

namespace wry::gltf {

    // Well-formed UTF-8 as the Unicode standard's table 3-7 has it (no
    // overlong forms, no surrogates, nothing past U+10FFFF)
    std::string utf8_clean(std::string text) {
        auto in = [](unsigned char c, unsigned lo, unsigned hi) { return (c >= lo) && (c <= hi); };
        const std::size_t n = text.size();
        for (std::size_t i = 0; i < n;) {
            const unsigned char c = (unsigned char)text[i];
            auto at = [&](std::size_t k) { return (i + k < n) ? (unsigned char)text[i + k] : (unsigned char)0; };
            std::size_t length = 0;
            if (c < 0x80) {
                if ((c < 0x20) || (c == 0x7F))
                    text[i] = '?';
                ++i;
                continue;
            } else if (in(c, 0xC2, 0xDF)) {
                length = in(at(1), 0x80, 0xBF) ? 2 : 0;
            } else if (in(c, 0xE0, 0xEF)) {
                const unsigned lo = (c == 0xE0) ? 0xA0 : 0x80, hi = (c == 0xED) ? 0x9F : 0xBF;
                length = (in(at(1), lo, hi) && in(at(2), 0x80, 0xBF)) ? 3 : 0;
            } else if (in(c, 0xF0, 0xF4)) {
                const unsigned lo = (c == 0xF0) ? 0x90 : 0x80, hi = (c == 0xF4) ? 0x8F : 0xBF;
                length = (in(at(1), lo, hi) && in(at(2), 0x80, 0xBF) && in(at(3), 0x80, 0xBF)) ? 4 : 0;
            }
            if (length) {
                i += length;
            } else {
                text[i] = '?';
                ++i;
            }
        }
        return text;
    }

    namespace {

        struct Vec3 {
            float x = 0.0f, y = 0.0f, z = 0.0f;
        };

        Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
        Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
        Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
        float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
        Vec3 cross(Vec3 a, Vec3 b) {
            return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
        }
        float length(Vec3 a) { return std::sqrt(dot(a, a)); }
        bool finite(Vec3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

        // a / |a|, or `otherwise` when a has no direction
        Vec3 normalized(Vec3 a, Vec3 otherwise) {
            const float l = length(a);
            return (std::isfinite(l) && (l > 1e-20f)) ? a * (1.0f / l) : otherwise;
        }

        // A unit vector perpendicular to the unit vector n
        Vec3 perpendicular(Vec3 n) {
            const float ax = std::fabs(n.x), ay = std::fabs(n.y), az = std::fabs(n.z);
            const Vec3 axis = (ax <= ay && ax <= az) ? Vec3{1.0f, 0.0f, 0.0f}
                : (ay <= az) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{0.0f, 0.0f, 1.0f};
            return normalized(cross(axis, n), Vec3{1.0f, 0.0f, 0.0f});
        }

        // The file's +Y up to the game's +Z up
        Vec3 turned(Vec3 a) { return {a.x, -a.z, a.y}; }

        // The same warning is kept once, and no file gets to fill memory
        // with them.  A warning quotes names from the file, so it is
        // cleaned: whoever shows it needs text
        void warn(Model& model, std::string text) {
            constexpr std::size_t kMost = 64;
            text = utf8_clean(std::move(text));
            if (model.warnings.size() >= kMost)
                return;
            if (std::find(model.warnings.begin(), model.warnings.end(), text) != model.warnings.end())
                return;
            model.warnings.push_back(std::move(text));
        }

        struct Freer {
            cgltf_data* data;
            ~Freer() { cgltf_free(data); }
        };

        const char* result_text(cgltf_result r) {
            switch (r) {
                case cgltf_result_success: return "success";
                case cgltf_result_data_too_short: return "data too short";
                case cgltf_result_unknown_format: return "unknown format";
                case cgltf_result_invalid_json: return "invalid JSON";
                case cgltf_result_invalid_gltf: return "invalid glTF";
                case cgltf_result_invalid_options: return "invalid options";
                case cgltf_result_file_not_found: return "file not found";
                case cgltf_result_io_error: return "I/O error";
                case cgltf_result_out_of_memory: return "out of memory";
                default: return "unknown error";
            }
        }

        // The image a texture view names, as an index into model.images
        int image_of(Model& model, const cgltf_texture_view& view,
                     const std::filesystem::path& directory,
                     const std::string& material, const char* slot) {
            if (!view.texture)
                return -1;
            const std::string what = "material '" + material + "' " + slot;
            if (view.texcoord != 0)
                warn(model, what + ": texture coordinate set " + std::to_string(view.texcoord)
                     + " is not read; set 0 is used");
            if (view.has_transform)
                warn(model, what + ": KHR_texture_transform is not applied");
            const cgltf_image* image = view.texture->image;
            if (!image || !image->uri || (std::strncmp(image->uri, "data:", 5) == 0)) {
                warn(model, what + ": the image is not a file named by URI (embedded and "
                     "compressed images are not read); the texture is ignored");
                return -1;
            }
            std::string uri = image->uri;
            uri.resize(cgltf_decode_uri(uri.data()));
            std::filesystem::path path = (directory / uri).lexically_normal();
            auto it = std::find(model.images.begin(), model.images.end(), path);
            if (it == model.images.end()) {
                model.images.push_back(std::move(path));
                return (int)model.images.size() - 1;
            }
            return (int)(it - model.images.begin());
        }

        Material material_of(Model& model, const cgltf_material& m,
                             const std::filesystem::path& directory, std::size_t index) {
            Material out;
            out.name = m.name ? utf8_clean(m.name) : ("#" + std::to_string(index));
            if (m.has_pbr_metallic_roughness) {
                const cgltf_pbr_metallic_roughness& pbr = m.pbr_metallic_roughness;
                for (int i = 0; i != 4; ++i)
                    out.base_color_factor[i] = pbr.base_color_factor[i];
                out.metallic_factor = pbr.metallic_factor;
                out.roughness_factor = pbr.roughness_factor;
                out.base_color_image = image_of(model, pbr.base_color_texture, directory, out.name, "base colour");
                out.metallic_roughness_image = image_of(model, pbr.metallic_roughness_texture, directory,
                                                        out.name, "metallic-roughness");
            } else if (m.has_pbr_specular_glossiness) {
                warn(model, "material '" + out.name + "': specular-glossiness is not read; defaults are used");
            }
            out.normal_image = image_of(model, m.normal_texture, directory, out.name, "normal");
            if (m.normal_texture.texture)
                out.normal_scale = m.normal_texture.scale;
            out.occlusion_image = image_of(model, m.occlusion_texture, directory, out.name, "occlusion");
            if (m.occlusion_texture.texture)
                out.occlusion_strength = m.occlusion_texture.scale;
            out.emissive_image = image_of(model, m.emissive_texture, directory, out.name, "emissive");
            for (int i = 0; i != 3; ++i)
                out.emissive_factor[i] = m.emissive_factor[i];
            if (m.has_emissive_strength)
                out.emissive_strength = m.emissive_strength.emissive_strength;
            if (m.has_clearcoat) {
                out.clearcoat_factor = m.clearcoat.clearcoat_factor;
                if (m.clearcoat.clearcoat_texture.texture || m.clearcoat.clearcoat_roughness_texture.texture
                    || m.clearcoat.clearcoat_normal_texture.texture)
                    warn(model, "material '" + out.name + "': clear-coat textures are not read; the factor is used");
            }
            out.alpha_cutoff = m.alpha_cutoff;
            out.alpha_mode = (m.alpha_mode == cgltf_alpha_mode_mask) ? AlphaMode::mask
                : (m.alpha_mode == cgltf_alpha_mode_blend) ? AlphaMode::blend : AlphaMode::opaque;
            out.double_sided = m.double_sided;
            if (m.has_transmission || m.has_volume || m.has_sheen || m.has_iridescence
                || m.has_diffuse_transmission || m.has_anisotropy || m.has_specular || m.unlit)
                warn(model, "material '" + out.name + "': an extension beyond metallic-roughness, "
                     "emissive strength and clear-coat is not read");
            // Factors a renderer can trust: finite, in their ranges
            auto clamp01 = [](float& f, float otherwise) {
                f = std::isfinite(f) ? std::clamp(f, 0.0f, 1.0f) : otherwise;
            };
            for (float& f : out.base_color_factor)
                clamp01(f, 1.0f);
            clamp01(out.metallic_factor, 1.0f);
            clamp01(out.roughness_factor, 1.0f);
            clamp01(out.occlusion_strength, 1.0f);
            clamp01(out.clearcoat_factor, 0.0f);
            clamp01(out.alpha_cutoff, 0.5f);
            if (!std::isfinite(out.normal_scale))
                out.normal_scale = 1.0f;
            for (float& f : out.emissive_factor)
                clamp01(f, 0.0f);
            out.emissive_strength = std::isfinite(out.emissive_strength)
                ? std::max(out.emissive_strength, 0.0f) : 1.0f;
            return out;
        }

        // Per-vertex tangents from the UVs (v down, as the file has
        // them): xyz along +u, perpendicular to the normal; w so that
        // w * cross(normal, tangent) points up the image (v decreasing).
        // Each triangle's dP/du goes to its corners weighted by its area;
        // a vertex no triangle gives a direction gets any perpendicular
        // and w = +1.
        //
        // w is a triangle's property (whether its UVs are mirrored), and
        // the renderers take it per triangle, from its first vertex.  So
        // a vertex shared by triangles of both kinds is split: the
        // mirrored triangles get a copy of it (appended to every vertex
        // array, `colors` if not empty), and after this every triangle's
        // three corners carry one w.
        void tangents_from_uvs(std::vector<Vec3>& positions, std::vector<Vec3>& normals,
                               std::vector<float>& uvs, std::vector<float>& colors,
                               std::vector<std::uint32_t>& indices,
                               std::vector<float>& tangents) {
            const std::size_t n = positions.size();
            // [0]: triangles whose frame is right-handed (w = +1); [1]: mirrored
            std::vector<Vec3> T[2] = {std::vector<Vec3>(n), std::vector<Vec3>(n)};
            std::vector<char> used[2] = {std::vector<char>(n, 0), std::vector<char>(n, 0)};
            // per triangle: 0 or 1 as above, or 2 for one whose UVs give no frame
            std::vector<char> kind(indices.size() / 3, 2);
            for (std::size_t i = 0; i + 3 <= indices.size(); i += 3) {
                const std::uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
                bool framed = false;
                if (!uvs.empty()) {
                    const Vec3 e1 = positions[b] - positions[a], e2 = positions[c] - positions[a];
                    // v up the image
                    const float du1 = uvs[2 * b] - uvs[2 * a], dv1 = -(uvs[2 * b + 1] - uvs[2 * a + 1]);
                    const float du2 = uvs[2 * c] - uvs[2 * a], dv2 = -(uvs[2 * c + 1] - uvs[2 * a + 1]);
                    const float det = du1 * dv2 - du2 * dv1;
                    if (std::fabs(det) > 1e-20f) {
                        const Vec3 t = normalized((e1 * dv2 - e2 * dv1) * (1.0f / det), Vec3{});
                        const Vec3 s = normalized((e2 * du1 - e1 * du2) * (1.0f / det), Vec3{});
                        const Vec3 face = cross(e1, e2);
                        const float weight = length(face);
                        if (finite(t) && finite(s) && std::isfinite(weight) && (weight > 0.0f)
                            && (length(t) > 0.5f) && (length(s) > 0.5f)) {
                            // The triangle's own handedness, against its own face
                            const int k = (dot(cross(face, t), s) < 0.0f) ? 1 : 0;
                            kind[i / 3] = (char)k;
                            for (std::uint32_t v : {a, b, c}) {
                                T[k][v] = T[k][v] + t * weight;
                                used[k][v] = 1;
                            }
                            framed = true;
                        }
                    }
                }
                // A triangle whose UVs give no frame counts as
                // right-handed (and adds no direction), so that its
                // corners still agree on w
                if (!framed)
                    for (std::uint32_t v : {a, b, c})
                        used[0][v] = 1;
            }
            // A vertex both kinds use: the mirrored triangles get a copy
            std::vector<std::uint32_t> copy(n, 0xFFFFFFFFu);
            for (std::size_t i = 0; i + 3 <= indices.size(); i += 3) {
                if (kind[i / 3] != 1)
                    continue;
                for (std::size_t c = 0; c != 3; ++c) {
                    const std::uint32_t v = indices[i + c];
                    if (!used[0][v])
                        continue;
                    if (copy[v] == 0xFFFFFFFFu) {
                        copy[v] = (std::uint32_t)positions.size();
                        positions.push_back(positions[v]);
                        normals.push_back(normals[v]);
                        if (!uvs.empty())
                            for (std::size_t k = 0; k != 2; ++k)
                                uvs.push_back(uvs[2 * v + k]);
                        if (!colors.empty())
                            for (std::size_t k = 0; k != 4; ++k)
                                colors.push_back(colors[4 * v + k]);
                    }
                    indices[i + c] = copy[v];
                }
            }
            const std::size_t total = positions.size();
            // The copies are the mirrored kind's; an original is the
            // right-handed kind's if any such triangle uses it
            std::vector<std::uint32_t> source(total);
            std::vector<char> mirrored(total, 0);
            for (std::size_t v = 0; v != n; ++v) {
                source[v] = (std::uint32_t)v;
                mirrored[v] = (char)(!used[0][v] && used[1][v]);
                if (copy[v] != 0xFFFFFFFFu) {
                    source[copy[v]] = (std::uint32_t)v;
                    mirrored[copy[v]] = 1;
                }
            }
            tangents.resize(4 * total);
            for (std::size_t i = 0; i != total; ++i) {
                const Vec3 nn = normals[i];
                const Vec3 sum = T[mirrored[i] ? 1 : 0][source[i]];
                const Vec3 raw = sum - nn * dot(nn, sum);
                const bool have = length(raw) > 1e-12f;
                const Vec3 t = have ? normalized(raw, perpendicular(nn)) : perpendicular(nn);
                tangents[4 * i] = t.x;
                tangents[4 * i + 1] = t.y;
                tangents[4 * i + 2] = t.z;
                // w is the kind's alone: a mirrored corner whose direction
                // had to be made up is still a mirrored triangle's corner
                tangents[4 * i + 3] = mirrored[i] ? -1.0f : 1.0f;
            }
        }

        // The most vertices, and the most indices, one file may have
        constexpr std::size_t kMostElements = std::size_t{1} << 26;

        const cgltf_accessor* attribute_of(const cgltf_primitive& p, cgltf_attribute_type type) {
            for (cgltf_size i = 0; i != p.attributes_count; ++i)
                if ((p.attributes[i].type == type) && (p.attributes[i].index == 0))
                    return p.attributes[i].data;
            return nullptr;
        }

        // `count` elements of `components` floats each, or nothing if the
        // accessor is not that shape
        bool unpack(const cgltf_accessor* accessor, cgltf_type type, std::size_t count, std::size_t components,
                    std::vector<float>& out) {
            if (!accessor || (accessor->type != type) || (accessor->count != count))
                return false;
            out.resize(count * components);
            return cgltf_accessor_unpack_floats(accessor, out.data(), out.size()) == out.size();
        }

        // One primitive, placed by `matrix` (the node's world transform,
        // column-major as cgltf gives it), appended to the model, which
        // may hold `most` vertices and `most` indices
        void append_primitive(Model& model, const cgltf_primitive& primitive, const float* matrix,
                              std::uint32_t material, const std::string& where, std::size_t most) {
            if (primitive.type != cgltf_primitive_type_triangles) {
                warn(model, where + ": not a triangle list; skipped");
                return;
            }
            if (primitive.has_draco_mesh_compression) {
                warn(model, where + ": Draco-compressed; skipped");
                return;
            }
            if (primitive.targets_count)
                warn(model, where + ": morph targets are not read");
            const cgltf_accessor* position_accessor = attribute_of(primitive, cgltf_attribute_type_position);
            if (!position_accessor || !position_accessor->count)
                return;
            // The file's budget, before anything is read or allocated
            // for this primitive: an accessor with no buffer behind it
            // can claim any count, and a mesh many nodes place would
            // otherwise be unpacked in full for each of them only to be
            // turned away.  A primitive without NORMAL becomes a vertex
            // per index
            {
                const std::size_t vertices = position_accessor->count;
                const std::size_t index_count = primitive.indices ? primitive.indices->count : vertices;
                const std::size_t vertex_room = most - std::min(most, model.vertices.size());
                const std::size_t index_room = most - std::min(most, model.indices.size());
                const bool flat = attribute_of(primitive, cgltf_attribute_type_normal) == nullptr;
                if ((vertices > vertex_room) || (index_count > index_room) || (flat && (index_count > vertex_room))) {
                    warn(model, where + ": the file passes its limit of " + std::to_string(most)
                         + " vertices or indices; skipped");
                    return;
                }
            }
            const std::size_t n = position_accessor->count;
            std::vector<float> raw_positions;
            if (!unpack(position_accessor, cgltf_type_vec3, n, 3, raw_positions)) {
                warn(model, where + ": POSITION is not three floats per vertex; skipped");
                return;
            }

            // Triangles, in range
            std::vector<std::uint32_t> indices;
            if (primitive.indices) {
                indices.resize(primitive.indices->count);
                if (cgltf_accessor_unpack_indices(primitive.indices, indices.data(), sizeof(std::uint32_t),
                                                  indices.size()) != indices.size()) {
                    warn(model, where + ": the indices could not be read; skipped");
                    return;
                }
            } else {
                indices.resize(n);
                for (std::size_t i = 0; i != n; ++i)
                    indices[i] = (std::uint32_t)i;
            }
            {
                std::size_t kept = 0, dropped = 0;
                for (std::size_t i = 0; i + 3 <= indices.size(); i += 3) {
                    if ((indices[i] >= n) || (indices[i + 1] >= n) || (indices[i + 2] >= n)) {
                        ++dropped;
                        continue;
                    }
                    for (int k = 0; k != 3; ++k)
                        indices[kept + k] = indices[i + k];
                    kept += 3;
                }
                if (dropped || (indices.size() % 3))
                    warn(model, where + ": " + std::to_string(dropped)
                         + " triangles with an index out of range (or a partial triangle) dropped");
                indices.resize(kept);
            }
            if (indices.empty())
                return;

            // The node's linear part A, and what takes normals: the
            // inverse transpose, cof(A) / det(A), of which only the
            // direction matters
            const float a00 = matrix[0], a10 = matrix[1], a20 = matrix[2];
            const float a01 = matrix[4], a11 = matrix[5], a21 = matrix[6];
            const float a02 = matrix[8], a12 = matrix[9], a22 = matrix[10];
            const Vec3 offset{matrix[12], matrix[13], matrix[14]};
            auto linear = [&](Vec3 v) {
                return Vec3{a00 * v.x + a01 * v.y + a02 * v.z,
                            a10 * v.x + a11 * v.y + a12 * v.z,
                            a20 * v.x + a21 * v.y + a22 * v.z};
            };
            const Vec3 c0 = cross(Vec3{a01, a11, a21}, Vec3{a02, a12, a22});
            const Vec3 c1 = cross(Vec3{a02, a12, a22}, Vec3{a00, a10, a20});
            const Vec3 c2 = cross(Vec3{a00, a10, a20}, Vec3{a01, a11, a21});
            const float det = dot(Vec3{a00, a10, a20}, c0);
            if (!std::isfinite(det) || (det == 0.0f)) {
                warn(model, where + ": its node's transform is singular; skipped");
                return;
            }
            const float sign = (det < 0.0f) ? -1.0f : 1.0f;
            auto normal_transform = [&](Vec3 v) {
                // cof(A) v: the columns of cof(A) are c0, c1, c2
                return (c0 * v.x + c1 * v.y + c2 * v.z) * sign;
            };

            std::vector<Vec3> positions(n);
            for (std::size_t i = 0; i != n; ++i) {
                positions[i] = linear(Vec3{raw_positions[3 * i], raw_positions[3 * i + 1], raw_positions[3 * i + 2]}) + offset;
                if (!finite(positions[i])) {
                    warn(model, where + ": a position is not finite; skipped");
                    return;
                }
            }
            // A mirroring transform turns counter-clockwise clockwise
            if (sign < 0.0f)
                for (std::size_t i = 0; i + 3 <= indices.size(); i += 3)
                    std::swap(indices[i + 1], indices[i + 2]);

            std::vector<float> raw;
            std::vector<float> uvs;         // 2 per vertex, or empty
            std::vector<float> colors;      // 4 per vertex, or empty
            if (const cgltf_accessor* a = attribute_of(primitive, cgltf_attribute_type_texcoord))
                if (!unpack(a, cgltf_type_vec2, n, 2, uvs)) {
                    uvs.clear();
                    warn(model, where + ": TEXCOORD_0 is not two numbers per vertex; ignored");
                }
            if (const cgltf_accessor* a = attribute_of(primitive, cgltf_attribute_type_color)) {
                if (unpack(a, cgltf_type_vec4, n, 4, colors)) {
                } else if (unpack(a, cgltf_type_vec3, n, 3, raw)) {
                    colors.resize(4 * n);
                    for (std::size_t i = 0; i != n; ++i) {
                        for (int k = 0; k != 3; ++k)
                            colors[4 * i + k] = raw[3 * i + k];
                        colors[4 * i + 3] = 1.0f;
                    }
                } else {
                    colors.clear();
                    warn(model, where + ": COLOR_0 is not three or four numbers per vertex; ignored");
                }
            }

            // Normals: the file's, or flat ones (which need each triangle
            // to have its own three vertices)
            std::vector<Vec3> normals;
            bool have_normals = unpack(attribute_of(primitive, cgltf_attribute_type_normal), cgltf_type_vec3, n, 3, raw);
            std::vector<float> tangents;    // 4 per vertex, or empty
            if (have_normals) {
                normals.resize(n);
                for (std::size_t i = 0; i != n; ++i)
                    normals[i] = normalized(normal_transform(Vec3{raw[3 * i], raw[3 * i + 1], raw[3 * i + 2]}),
                                            Vec3{0.0f, 1.0f, 0.0f});
                if (unpack(attribute_of(primitive, cgltf_attribute_type_tangent), cgltf_type_vec4, n, 4, raw)) {
                    tangents.resize(4 * n);
                    for (std::size_t i = 0; i != n; ++i) {
                        // Along the surface, unit, perpendicular to the normal
                        Vec3 t = linear(Vec3{raw[4 * i], raw[4 * i + 1], raw[4 * i + 2]});
                        t = normalized(t - normals[i] * dot(normals[i], t), perpendicular(normals[i]));
                        tangents[4 * i] = t.x;
                        tangents[4 * i + 1] = t.y;
                        tangents[4 * i + 2] = t.z;
                        tangents[4 * i + 3] = ((raw[4 * i + 3] < 0.0f) ? -1.0f : 1.0f) * sign;
                    }
                }
            } else {
                warn(model, where + ": no NORMAL; flat face normals are used");
                std::vector<Vec3> flat_positions(indices.size());
                std::vector<float> flat_uvs, flat_colors;
                if (!uvs.empty())
                    flat_uvs.resize(2 * indices.size());
                if (!colors.empty())
                    flat_colors.resize(4 * indices.size());
                normals.resize(indices.size());
                for (std::size_t i = 0; i + 3 <= indices.size(); i += 3) {
                    const Vec3 pa = positions[indices[i]], pb = positions[indices[i + 1]], pc = positions[indices[i + 2]];
                    const Vec3 face = normalized(cross(pb - pa, pc - pa), Vec3{0.0f, 1.0f, 0.0f});
                    for (std::size_t k = 0; k != 3; ++k) {
                        const std::uint32_t source = indices[i + k];
                        flat_positions[i + k] = positions[source];
                        normals[i + k] = face;
                        if (!uvs.empty())
                            for (std::size_t c = 0; c != 2; ++c)
                                flat_uvs[2 * (i + k) + c] = uvs[2 * source + c];
                        if (!colors.empty())
                            for (std::size_t c = 0; c != 4; ++c)
                                flat_colors[4 * (i + k) + c] = colors[4 * source + c];
                        indices[i + k] = (std::uint32_t)(i + k);
                    }
                }
                positions = std::move(flat_positions);
                uvs = std::move(flat_uvs);
                colors = std::move(flat_colors);
            }
            if (tangents.empty()) {
                tangents_from_uvs(positions, normals, uvs, colors, indices, tangents);
            } else {
                // The file's: the renderers take w per triangle, so its
                // corners should agree (an exporter splits a vertex where
                // the UVs mirror)
                for (std::size_t i = 0; i + 3 <= indices.size(); i += 3) {
                    const float w = tangents[4 * indices[i] + 3];
                    if ((tangents[4 * indices[i + 1] + 3] != w) || (tangents[4 * indices[i + 2] + 3] != w)) {
                        warn(model, where + ": a triangle's corners disagree on the tangent's handedness; "
                             "its first vertex's is used");
                        break;
                    }
                }
            }

            // The budget again: splitting at mirrored seams can have
            // added vertices.  (The vectors grow geometrically: no
            // reserve to exact sizes here, which would copy the model so
            // far for every primitive)
            const std::size_t count = positions.size();
            if ((model.vertices.size() + count > most) || (model.indices.size() + indices.size() > most)) {
                warn(model, where + ": the file passes its limit of " + std::to_string(most)
                     + " vertices or indices; skipped");
                return;
            }
            const std::uint32_t base = (std::uint32_t)model.vertices.size();
            for (std::size_t i = 0; i != count; ++i) {
                Vertex v = {};
                const Vec3 p = turned(positions[i]);
                const Vec3 nn = turned(normals[i]);
                const Vec3 t = turned(Vec3{tangents[4 * i], tangents[4 * i + 1], tangents[4 * i + 2]});
                v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z;
                v.normal[0] = nn.x; v.normal[1] = nn.y; v.normal[2] = nn.z;
                v.tangent[0] = t.x; v.tangent[1] = t.y; v.tangent[2] = t.z;
                v.tangent[3] = tangents[4 * i + 3];
                if (!uvs.empty()) {
                    v.uv[0] = std::isfinite(uvs[2 * i]) ? uvs[2 * i] : 0.0f;
                    v.uv[1] = std::isfinite(uvs[2 * i + 1]) ? uvs[2 * i + 1] : 0.0f;
                }
                for (std::size_t c = 0; c != 4; ++c) {
                    const float f = colors.empty() ? 1.0f : colors[4 * i + c];
                    v.color[c] = std::isfinite(f) ? std::clamp(f, 0.0f, 1.0f) : 1.0f;
                }
                v.material = material;
                model.vertices.push_back(v);
            }
            for (std::uint32_t i : indices)
                model.indices.push_back(base + i);
        }

        // Extensions a file may require and still be read (what they
        // mean is either read or skipped with a warning above)
        bool extension_known(const char* name) {
            for (const char* known : {"KHR_materials_emissive_strength", "KHR_materials_clearcoat",
                                      "KHR_texture_transform", "KHR_mesh_quantization",
                                      "KHR_materials_ior", "KHR_materials_specular"})
                if (std::strcmp(name, known) == 0)
                    return true;
            return false;
        }

    // parse(), with the file's limit of vertices and of indices given
    // (the tests reach it with a small one)
    std::optional<Model> parse_within(std::span<const std::uint8_t> bytes,
                                      const std::filesystem::path& directory,
                                      std::string* error, std::size_t most) {
        auto fail = [&](std::string text) -> std::optional<Model> {
            if (error)
                *error = utf8_clean(std::move(text));
            return std::nullopt;
        };
        // cgltf reads a .glb's binary chunk in place, as 16- and 32-bit
        // values: the bytes must be aligned for that
        if ((reinterpret_cast<std::uintptr_t>(bytes.data()) % alignof(std::max_align_t)) != 0) {
            std::vector<std::uint8_t> aligned(bytes.begin(), bytes.end());
            return parse_within(aligned, directory, error, most);
        }
        cgltf_options options = {};
        cgltf_data* data = nullptr;
        cgltf_result result = cgltf_parse(&options, bytes.data(), bytes.size(), &data);
        if (result != cgltf_result_success)
            return fail(std::string("glTF: ") + result_text(result));
        Freer freer{data};
        // External buffers are found relative to this (the name is not
        // opened); a .glb's own chunk and data URIs need no file
        const std::string beside = (directory / "model.gltf").string();
        result = cgltf_load_buffers(&options, data, beside.c_str());
        if (result != cgltf_result_success)
            return fail(std::string("glTF buffers: ") + result_text(result));
        // cgltf reads accessor data through pointers of the component's
        // type and trusts sizes its own validation computes with
        // arithmetic that can wrap (and that never looks at a view's
        // stride, or a sparse accessor's count, before reading through
        // them).  So before cgltf_validate, which itself reads index
        // data: every view lies in its buffer, every accessor's elements
        // lie in its view (by division, not multiplication), strides are
        // sane, data is aligned for its component, and a file with a
        // sparse accessor is refused (nothing we make has one)
        {
            for (cgltf_size i = 0; i != data->buffer_views_count; ++i) {
                const cgltf_buffer_view& v = data->buffer_views[i];
                if (!v.buffer || (v.offset > v.buffer->size) || (v.size > v.buffer->size - v.offset))
                    return fail("glTF: a buffer view lies outside its buffer");
            }
            for (cgltf_size i = 0; i != data->accessors_count; ++i) {
                const cgltf_accessor& a = data->accessors[i];
                if (a.is_sparse)
                    return fail("glTF: sparse accessors are not read");
                const cgltf_buffer_view* v = a.buffer_view;
                if (!v)
                    continue;       // all zeros, by the format
                if (!v->buffer->data)
                    return fail("glTF: an accessor's buffer has no data");
                const cgltf_size component = cgltf_component_size(a.component_type);
                const cgltf_size element = cgltf_calc_size(a.type, a.component_type);
                const cgltf_size stride = a.stride;
                if (!component || !element || (stride < element) || (stride % component) || (stride > 4096))
                    return fail("glTF: an accessor's type or stride is not usable");
                if (a.offset > v->size)
                    return fail("glTF: an accessor lies outside its buffer view");
                const cgltf_size room = v->size - a.offset;
                if (a.count && ((room < element) || ((a.count - 1) > (room - element) / stride)))
                    return fail("glTF: an accessor lies outside its buffer view");
                const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(v->buffer->data) + v->offset + a.offset;
                if (address % component)
                    return fail("glTF: an accessor's data is misaligned");
            }
        }
        result = cgltf_validate(data);
        if (result != cgltf_result_success)
            return fail(std::string("glTF validation: ") + result_text(result));
        for (cgltf_size i = 0; i != data->extensions_required_count; ++i)
            if (!extension_known(data->extensions_required[i]))
                return fail(std::string("glTF: requires the extension ") + data->extensions_required[i]);

        Model model;
        model.materials.reserve(data->materials_count + 1);
        for (cgltf_size i = 0; i != data->materials_count; ++i)
            model.materials.push_back(material_of(model, data->materials[i], directory, i));
        // The material of primitives that name none: glTF's default,
        // added on first use
        std::uint32_t default_material = 0xFFFFFFFFu;

        // The default scene's nodes (every node, in a file without
        // scenes), in file order.  A node is in the scene if its root is
        // one of the scene's; the walk up is bounded, so a parent cycle
        // (which validation should have refused) cannot hang it
        const cgltf_scene* scene = data->scene ? data->scene : (data->scenes_count ? &data->scenes[0] : nullptr);
        for (cgltf_size i = 0; i != data->nodes_count; ++i) {
            const cgltf_node& node = data->nodes[i];
            if (!node.mesh)
                continue;
            const cgltf_node* root = &node;
            cgltf_size steps = 0;
            while (root->parent && (steps <= data->nodes_count)) {
                root = root->parent;
                ++steps;
            }
            if (root->parent)
                return fail("glTF: a node is its own ancestor");
            if (scene) {
                bool in_scene = false;
                for (cgltf_size k = 0; k != scene->nodes_count; ++k)
                    in_scene = in_scene || (scene->nodes[k] == root);
                if (!in_scene)
                    continue;
            }
            if (node.skin)
                warn(model, "a skinned mesh is read in its bind pose");
            float matrix[16];
            cgltf_node_transform_world(&node, matrix);
            const std::string mesh_name = node.mesh->name ? utf8_clean(node.mesh->name)
                : ("#" + std::to_string(cgltf_mesh_index(data, node.mesh)));
            for (cgltf_size k = 0; k != node.mesh->primitives_count; ++k) {
                const cgltf_primitive& primitive = node.mesh->primitives[k];
                std::uint32_t material;
                if (primitive.material) {
                    material = (std::uint32_t)cgltf_material_index(data, primitive.material);
                } else {
                    if (default_material == 0xFFFFFFFFu) {
                        default_material = (std::uint32_t)model.materials.size();
                        Material plain;
                        plain.name = "(default)";
                        model.materials.push_back(plain);
                    }
                    material = default_material;
                }
                append_primitive(model, primitive, matrix, material,
                                 "mesh '" + mesh_name + "' primitive " + std::to_string(k), most);
            }
        }
        if (model.indices.empty())
            return fail("glTF: no triangles");
        return model;
    }

    } // namespace

    std::optional<Model> parse(std::span<const std::uint8_t> bytes,
                               const std::filesystem::path& directory,
                               std::string* error) {
        return parse_within(bytes, directory, error, kMostElements);
    }

    std::optional<Model> load(const std::filesystem::path& path, std::string* error) {
        std::ifstream file(path, std::ios::binary);
        if (!file) {
            if (error)
                *error = "glTF: cannot open " + path.string();
            return std::nullopt;
        }
        std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        std::optional<Model> model = parse(bytes, path.parent_path(), error);
        if (!model && error)
            *error = path.string() + ": " + *error;
        return model;
    }

    // ---- Tests

    namespace {

        // A .glb: the JSON, then one binary chunk (buffer 0)
        std::vector<std::uint8_t> glb_of(std::string json, std::vector<std::uint8_t> bin) {
            while (json.size() % 4)
                json.push_back(' ');
            while (bin.size() % 4)
                bin.push_back(0);
            std::vector<std::uint8_t> out;
            auto u32 = [&](std::uint32_t v) {
                for (int i = 0; i != 4; ++i)
                    out.push_back((std::uint8_t)(v >> (8 * i)));
            };
            u32(0x46546C67u);   // "glTF"
            u32(2);
            u32((std::uint32_t)(12 + 8 + json.size() + 8 + bin.size()));
            u32((std::uint32_t)json.size());
            u32(0x4E4F534Au);   // "JSON"
            out.insert(out.end(), json.begin(), json.end());
            u32((std::uint32_t)bin.size());
            u32(0x004E4942u);   // "BIN"
            out.insert(out.end(), bin.begin(), bin.end());
            return out;
        }

        void put_floats(std::vector<std::uint8_t>& bin, std::initializer_list<float> values) {
            for (float f : values) {
                std::uint8_t b[4];
                std::memcpy(b, &f, 4);
                bin.insert(bin.end(), b, b + 4);
            }
        }

        void put_u16s(std::vector<std::uint8_t>& bin, std::initializer_list<std::uint16_t> values) {
            for (std::uint16_t v : values) {
                bin.push_back((std::uint8_t)v);
                bin.push_back((std::uint8_t)(v >> 8));
            }
        }

        // A unit quad lying on the file's ground (the XZ plane, +Y up),
        // seen from above with u to the right and the image upright:
        // positions at byte 0 (4 x vec3), normals at 48, uvs at 96
        // (4 x vec2), indices at 128 (two triangles as 6 x u16, then a
        // third with an index out of range, for a file that counts 9)
        std::vector<std::uint8_t> quad_bin() {
            std::vector<std::uint8_t> bin;
            put_floats(bin, {0, 0, 0,  1, 0, 0,  1, 0, -1,  0, 0, -1});
            put_floats(bin, {0, 1, 0,  0, 1, 0,  0, 1, 0,  0, 1, 0});
            put_floats(bin, {0, 1,  1, 1,  1, 0,  0, 0});
            put_u16s(bin, {0, 1, 2,  0, 2, 3,  0, 1, 9});
            return bin;
        }

        std::string quad_json(const char* node, const char* attributes, int index_count, const char* extra) {
            std::string s = R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],)";
            s += R"("nodes":[{"mesh":0)";
            s += node;
            s += R"(}],"meshes":[{"name":"quad","primitives":[{"attributes":{)";
            s += attributes;
            s += R"(},"indices":3)";
            s += extra;
            s += R"(}]}],)";
            s += R"("buffers":[{"byteLength":146}],)";
            s += R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":48},{"buffer":0,"byteOffset":48,"byteLength":48},)";
            s += R"({"buffer":0,"byteOffset":96,"byteLength":32},{"buffer":0,"byteOffset":128,"byteLength":18}],)";
            s += R"("accessors":[{"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[0,0,-1],"max":[1,0,0]},)";
            s += R"({"bufferView":1,"componentType":5126,"count":4,"type":"VEC3"},)";
            s += R"({"bufferView":2,"componentType":5126,"count":4,"type":"VEC2"},)";
            s += R"({"bufferView":3,"componentType":5123,"count":)" + std::to_string(index_count) + R"(,"type":"SCALAR"}],)";
            s += R"("materials":[{"name":"paint","pbrMetallicRoughness":{"baseColorFactor":[0.5,0.25,1,1],)";
            s += R"("metallicFactor":0,"roughnessFactor":0.75,"baseColorTexture":{"index":0}},)";
            s += R"("normalTexture":{"index":1,"scale":0.5},"emissiveFactor":[1,0,0],"alphaMode":"MASK","alphaCutoff":0.25,"doubleSided":true}],)";
            s += R"("images":[{"uri":"tex/a%20b.png"},{"uri":"../n.png"}],"textures":[{"source":0},{"source":1}]})";
            return s;
        }

        bool near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

    } // namespace

    // The whole path on a small file: axes turned, the node's transform
    // applied, the material and its images' paths read, tangents made
    // from the UVs, indices kept
    define_test("gltf_quad") {
        std::string error;
        auto bytes = glb_of(quad_json(R"(,"translation":[10,0,0])",
                                      R"("POSITION":0,"NORMAL":1,"TEXCOORD_0":2)", 6,
                                      R"(,"material":0)"), quad_bin());
        std::optional<Model> model = parse(bytes, "/models/kit", &error);
        require(model.has_value());
        const Model& m = *model;
        require(m.vertices.size() == 4);
        require(m.indices.size() == 6);
        for (std::uint32_t i : m.indices)
            require(i < m.vertices.size());
        // The file's (x, y, z) is the game's (x, -z, y): the quad lies
        // on z = 0, x 10..11 (the node), y 0..1; its normal is +z
        const float expect[4][2] = {{10, 0}, {11, 0}, {11, 1}, {10, 1}};
        for (int i = 0; i != 4; ++i) {
            const Vertex& v = m.vertices[i];
            require(near(v.position[0], expect[i][0]) && near(v.position[1], expect[i][1]) && near(v.position[2], 0));
            require(near(v.normal[0], 0) && near(v.normal[1], 0) && near(v.normal[2], 1));
            // +u is +x; the image's up is +y, so the frame is right-handed
            require(near(v.tangent[0], 1) && near(v.tangent[1], 0) && near(v.tangent[2], 0) && near(v.tangent[3], 1));
            require(near(v.color[0], 1) && near(v.color[3], 1));
            require(v.material == 0);
        }
        require(near(m.vertices[0].uv[0], 0) && near(m.vertices[0].uv[1], 1));
        require(near(m.vertices[2].uv[0], 1) && near(m.vertices[2].uv[1], 0));
        // Counter-clockwise seen from +z
        {
            const Vertex& a = m.vertices[m.indices[0]];
            const Vertex& b = m.vertices[m.indices[1]];
            const Vertex& c = m.vertices[m.indices[2]];
            const float z = (b.position[0] - a.position[0]) * (c.position[1] - a.position[1])
                - (b.position[1] - a.position[1]) * (c.position[0] - a.position[0]);
            require(z > 0);
        }
        require(m.materials.size() == 1);
        const Material& paint = m.materials[0];
        require(paint.name == "paint");
        require(near(paint.base_color_factor[0], 0.5f) && near(paint.base_color_factor[1], 0.25f));
        require(near(paint.metallic_factor, 0) && near(paint.roughness_factor, 0.75f));
        require(near(paint.normal_scale, 0.5f) && near(paint.emissive_factor[0], 1));
        require(paint.alpha_mode == AlphaMode::mask && near(paint.alpha_cutoff, 0.25f) && paint.double_sided);
        require(paint.base_color_image == 0 && paint.normal_image == 1);
        require(paint.metallic_roughness_image == -1 && paint.occlusion_image == -1 && paint.emissive_image == -1);
        require(m.images.size() == 2);
        require(m.images[0] == std::filesystem::path("/models/kit/tex/a b.png"));
        require(m.images[1] == std::filesystem::path("/models/n.png"));
        require(m.warnings.empty());
        co_return;
    };

    // What a file lacks is made: flat normals (each triangle its own
    // vertices), the default material; a file with an index out of range
    // is refused; a mirroring node keeps faces counter-clockwise and the
    // normal on the front
    define_test("gltf_missing_and_mirrored") {
        std::string error;
        // the third triangle's index 9 is past the four vertices
        auto bytes = glb_of(quad_json("", R"("POSITION":0,"TEXCOORD_0":2)", 9, ""), quad_bin());
        require(!parse(bytes, "/x", &error).has_value());
        require(error.find("validation") != std::string::npos);
        // no NORMAL, no material
        bytes = glb_of(quad_json("", R"("POSITION":0,"TEXCOORD_0":2)", 6, ""), quad_bin());
        std::optional<Model> model = parse(bytes, "/x", &error);
        require(model.has_value());
        require(model->vertices.size() == 6);
        require(model->indices.size() == 6);
        for (const Vertex& v : model->vertices) {
            require(near(v.normal[2], 1));
            require(near(v.tangent[0], 1) && near(v.tangent[3], 1));
        }
        require(model->materials.size() == 2);
        require(model->materials[1].name == "(default)");
        for (const Vertex& v : model->vertices)
            require(v.material == 1);
        require(model->warnings.size() == 1);     // the flat normals

        // mirrored in x: positions x 0..-1, still counter-clockwise from
        // +z, normal still +z; +u now runs along -x, the image's up is
        // still +y, so the frame is left-handed
        bytes = glb_of(quad_json(R"(,"scale":[-1,1,1])", R"("POSITION":0,"NORMAL":1,"TEXCOORD_0":2)", 6,
                                 R"(,"material":0)"), quad_bin());
        model = parse(bytes, "/x", &error);
        require(model.has_value());
        require(model->vertices.size() == 4);
        for (const Vertex& v : model->vertices) {
            require(v.position[0] <= 1e-6f);
            require(near(v.normal[2], 1));
            require(near(v.tangent[0], -1) && near(v.tangent[3], -1));
        }
        for (std::size_t i = 0; i != 6; i += 3) {
            const Vertex& a = model->vertices[model->indices[i]];
            const Vertex& b = model->vertices[model->indices[i + 1]];
            const Vertex& c = model->vertices[model->indices[i + 2]];
            const float z = (b.position[0] - a.position[0]) * (c.position[1] - a.position[1])
                - (b.position[1] - a.position[1]) * (c.position[0] - a.position[0]);
            require(z > 0);
        }
        co_return;
    };

    // A broken file is refused, never a crash or a read past its bytes:
    // garbage, an empty file, every truncation of a good one, and a good
    // one with each of a spread of bytes flipped (those may still parse;
    // what parses must be self-consistent)
    define_test("gltf_refuses_bad_files") {
        std::string error;
        const std::uint8_t garbage[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
        require(!parse(garbage, "/x", &error).has_value());
        require(!error.empty());
        require(!parse(std::span<const std::uint8_t>(), "/x", &error).has_value());
        require(!load("/no/such/file.gltf", &error).has_value());
        const std::vector<std::uint8_t> good = glb_of(quad_json("", R"("POSITION":0,"NORMAL":1,"TEXCOORD_0":2)", 6,
                                                                R"(,"material":0)"), quad_bin());
        require(parse(good, "/x", &error).has_value());
        auto consistent = [](const Model& m) {
            for (std::uint32_t i : m.indices)
                if (i >= m.vertices.size())
                    return false;
            for (const Vertex& v : m.vertices)
                if (v.material >= m.materials.size())
                    return false;
            for (const Material& material : m.materials)
                for (int image : {material.base_color_image, material.metallic_roughness_image,
                                  material.normal_image, material.occlusion_image, material.emissive_image})
                    if ((image < -1) || (image >= (int)m.images.size()))
                        return false;
            return (m.indices.size() % 3) == 0;
        };
        auto put_u32 = [](std::vector<std::uint8_t>& bytes, std::size_t at, std::size_t value) {
            for (std::size_t i = 0; i != 4; ++i)
                bytes[at + i] = (std::uint8_t)(value >> (8 * i));
        };
        std::size_t json_length = 0;
        for (std::size_t i = 0; i != 4; ++i)
            json_length |= (std::size_t)good[12 + i] << (8 * i);
        const std::size_t bin_data = 12 + 8 + json_length + 8;
        for (std::size_t length = 0; length < good.size(); ++length) {
            // a copy, so a read past the truncation is past the allocation
            std::vector<std::uint8_t> cut(good.begin(), good.begin() + (std::ptrdiff_t)length);
            std::optional<Model> m = parse(cut, "/x", nullptr);
            require(!m.has_value());        // the header's length says more than there is
            // The same cut, but with the container made to agree with
            // it (the file's length, and the binary chunk's if the cut
            // is inside it), so that what refuses it is the check that a
            // view lies in its buffer, or that the JSON is whole
            if (length >= 12) {
                put_u32(cut, 8, length);
                if (length >= bin_data)
                    put_u32(cut, bin_data - 8, length - bin_data);
                m = parse(cut, "/x", nullptr);
                require(!m.has_value() || consistent(*m));
                // the binary chunk is 148 bytes whole and the buffer 146:
                // only a cut that leaves all of the buffer may parse
                require(!m.has_value() || (length >= bin_data + 146));
            }
        }
        for (std::size_t at = 0; at < good.size(); at += 3) {
            std::vector<std::uint8_t> bent = good;
            bent[at] ^= 0x55;
            std::optional<Model> m = parse(bent, "/x", nullptr);
            require(!m.has_value() || consistent(*m));
        }
        co_return;
    };

    namespace {

        // A binary chunk built a view at a time, with the JSON for its
        // views and accessors
        struct Bin {
            std::vector<std::uint8_t> bytes;
            std::string views, accessors;
            int count = 0;

            // One view and one accessor over `data`; `fields` is the
            // accessor's (component type, count, type...), `view_fields`
            // extra fields of the view, each starting with a comma
            int add(std::vector<std::uint8_t> data, const std::string& fields, const std::string& view_fields = "") {
                while (bytes.size() % 4)
                    bytes.push_back(0);
                views += (count ? "," : "") + std::string("{\"buffer\":0,\"byteOffset\":") + std::to_string(bytes.size())
                    + ",\"byteLength\":" + std::to_string(data.size()) + view_fields + "}";
                accessors += (count ? "," : "") + std::string("{\"bufferView\":") + std::to_string(count) + "," + fields + "}";
                bytes.insert(bytes.end(), data.begin(), data.end());
                return count++;
            }

            // The file: `scene` is everything but the buffers, views and
            // accessors (and ends with a comma)
            std::vector<std::uint8_t> glb(const std::string& scene) const {
                return glb_of("{\"asset\":{\"version\":\"2.0\"}," + scene + "\"buffers\":[{\"byteLength\":"
                              + std::to_string(bytes.size()) + "}],\"bufferViews\":[" + views + "],\"accessors\":["
                              + accessors + "]}", bytes);
            }
        };

        std::vector<std::uint8_t> floats(std::initializer_list<float> values) {
            std::vector<std::uint8_t> out;
            put_floats(out, values);
            return out;
        }

        const char* const kVec3x3 = "\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"";

    } // namespace

    // Two primitives of one mesh under a mirroring parent node, in the
    // default scene (a second scene's node is left out): the second
    // primitive's indices follow the first's vertices, each names its own
    // material, the file's TANGENT is transformed and its w flipped by
    // the mirror, COLOR_0 is read as normalized bytes with alpha and as
    // float rgb, and a primitive without TEXCOORD_0 or TANGENT gets uv 0
    // and any perpendicular
    define_test("gltf_two_primitives") {
        Bin bin;
        const int position_a = bin.add(floats({0, 0, 0,  1, 0, 0,  0, 0, -1}), kVec3x3);
        const int normal = bin.add(floats({0, 1, 0,  0, 1, 0,  0, 1, 0}), kVec3x3);
        const int tangent = bin.add(floats({1, 0, 0, 1,  1, 0, 0, 1,  1, 0, 0, 1}),
                                    "\"componentType\":5126,\"count\":3,\"type\":\"VEC4\"");
        const int uv_a = bin.add(floats({0, 1,  1, 1,  0, 0}), "\"componentType\":5126,\"count\":3,\"type\":\"VEC2\"");
        const int color_a = bin.add({255, 0, 0, 255,  0, 255, 0, 255,  0, 0, 255, 128},
                                    "\"componentType\":5121,\"normalized\":true,\"count\":3,\"type\":\"VEC4\"");
        const int position_b = bin.add(floats({2, 0, 0,  3, 0, 0,  2, 0, -1}), kVec3x3);
        const int color_b = bin.add(floats({0.5f, 0.25f, 1,  0.5f, 0.25f, 1,  0.5f, 0.25f, 1}), kVec3x3);
        std::vector<std::uint8_t> index_bytes;
        put_u16s(index_bytes, {0, 1, 2});
        const int index_b = bin.add(index_bytes, "\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"");
        auto n = [](int i) { return std::to_string(i); };
        const std::string scene =
            "\"scene\":0,\"scenes\":[{\"nodes\":[0]},{\"nodes\":[2]}],"
            "\"nodes\":[{\"scale\":[-1,1,1],\"children\":[1]},{\"mesh\":0,\"translation\":[0,0,-5]},"
            "{\"mesh\":0,\"translation\":[100,0,0]}],"
            "\"meshes\":[{\"primitives\":["
            "{\"attributes\":{\"POSITION\":" + n(position_a) + ",\"NORMAL\":" + n(normal) + ",\"TANGENT\":" + n(tangent)
            + ",\"TEXCOORD_0\":" + n(uv_a) + ",\"COLOR_0\":" + n(color_a) + "},\"material\":0},"
            "{\"attributes\":{\"POSITION\":" + n(position_b) + ",\"NORMAL\":" + n(normal) + ",\"COLOR_0\":" + n(color_b)
            + "},\"indices\":" + n(index_b) + ",\"material\":1}]}],"
            "\"materials\":[{\"name\":\"one\"},{\"name\":\"two\",\"doubleSided\":true}],";
        std::string error;
        std::optional<Model> model = parse(bin.glb(scene), "/x", &error);
        require(model.has_value());
        const Model& m = *model;
        require(m.vertices.size() == 6 && m.indices.size() == 6);
        require(m.warnings.empty());
        // file (x, y, z) -> mirrored, moved: (-x, y, z - 5) -> game (-x, 5 - z, y)
        const float expect[6][2] = {{0, 5}, {-1, 5}, {0, 6}, {-2, 5}, {-3, 5}, {-2, 6}};
        for (int i = 0; i != 6; ++i) {
            const Vertex& v = m.vertices[i];
            require(near(v.position[0], expect[i][0]) && near(v.position[1], expect[i][1]) && near(v.position[2], 0));
            require(near(v.normal[2], 1));
            require(v.material == (i < 3 ? 0u : 1u));
        }
        // the mirror re-winds each triangle and the second's indices are rebased
        require(m.indices[0] == 0 && m.indices[1] == 2 && m.indices[2] == 1);
        require(m.indices[3] == 3 && m.indices[4] == 5 && m.indices[5] == 4);
        // the file's tangent +x is the game's -x after the mirror, and its w flips
        for (int i = 0; i != 3; ++i)
            require(near(m.vertices[i].tangent[0], -1) && near(m.vertices[i].tangent[3], -1));
        require(near(m.vertices[0].color[0], 1) && near(m.vertices[0].color[1], 0) && near(m.vertices[0].color[3], 1));
        require(near(m.vertices[2].color[2], 1) && std::fabs(m.vertices[2].color[3] - 128.0f / 255.0f) < 1e-4f);
        require(near(m.vertices[0].uv[1], 1) && near(m.vertices[1].uv[0], 1));
        // the second primitive: float rgb, no uv, a tangent made up, perpendicular to the normal
        for (int i = 3; i != 6; ++i) {
            const Vertex& v = m.vertices[i];
            require(near(v.color[0], 0.5f) && near(v.color[1], 0.25f) && near(v.color[2], 1) && near(v.color[3], 1));
            require(near(v.uv[0], 0) && near(v.uv[1], 0));
            require(near(v.tangent[2], 0) && near(v.tangent[3], 1));
            require(near(v.tangent[0] * v.tangent[0] + v.tangent[1] * v.tangent[1], 1));
        }
        require(m.materials.size() == 2 && m.materials[1].double_sided && !m.materials[0].double_sided);
        co_return;
    };

    // A vertex shared by a triangle and its mirror image in UV space is
    // split, so that each triangle's corners agree on the handedness the
    // renderers take from its first vertex
    define_test("gltf_mirrored_uvs_split") {
        Bin bin;
        const int position = bin.add(floats({0, 0, 0,  1, 0, 0,  1, 0, -1,  0, 0, -1}),
                                     "\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"");
        const int normal = bin.add(floats({0, 1, 0,  0, 1, 0,  0, 1, 0,  0, 1, 0}),
                                   "\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"");
        // triangle (0, 1, 2) maps upright; (0, 2, 3) is folded back over it
        const int uv = bin.add(floats({0, 1,  1, 1,  1, 0,  1, 1}), "\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"");
        std::vector<std::uint8_t> index_bytes;
        put_u16s(index_bytes, {0, 1, 2,  0, 2, 3});
        const int index = bin.add(index_bytes, "\"componentType\":5123,\"count\":6,\"type\":\"SCALAR\"");
        auto n = [](int i) { return std::to_string(i); };
        const std::string scene = "\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{"
            "\"POSITION\":" + n(position) + ",\"NORMAL\":" + n(normal) + ",\"TEXCOORD_0\":" + n(uv) + "},\"indices\":" + n(index) + "}]}],";
        std::string error;
        std::optional<Model> model = parse(bin.glb(scene), "/x", &error);
        require(model.has_value());
        const Model& m = *model;
        // vertices 0 and 2 are used by both triangles: two copies
        require(m.vertices.size() == 6 && m.indices.size() == 6);
        float w[2];
        for (std::size_t t = 0; t != 2; ++t) {
            w[t] = m.vertices[m.indices[3 * t]].tangent[3];
            for (std::size_t c = 0; c != 3; ++c) {
                const Vertex& v = m.vertices[m.indices[3 * t + c]];
                require(v.tangent[3] == w[t]);
                require(near(v.normal[2], 1));
                require(near(v.tangent[0] * v.normal[0] + v.tangent[1] * v.normal[1] + v.tangent[2] * v.normal[2], 0));
            }
        }
        require(w[0] == 1.0f && w[1] == -1.0f);
        {
            // A mirrored triangle whose normals lie along its +u (so the
            // tangent, projected off the normal, is nothing and has to
            // be made up): its corners are still a mirrored triangle's
            Bin folded;
            const int fp = folded.add(floats({0, 0, 0,  1, 0, 0,  0, 0, -1}), kVec3x3);
            const int fn = folded.add(floats({1, 0, 0,  1, 0, 0,  1, 0, 0}), kVec3x3);
            // u runs along +x; the image's up runs the wrong way for a
            // right-handed frame with the face's normal (+y)
            const int fuv = folded.add(floats({0, 0,  1, 0,  0, 1}), "\"componentType\":5126,\"count\":3,\"type\":\"VEC2\"");
            const std::string one = "\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{"
                "\"POSITION\":" + n(fp) + ",\"NORMAL\":" + n(fn) + ",\"TEXCOORD_0\":" + n(fuv) + "}}]}],";
            std::optional<Model> made = parse(folded.glb(one), "/x", &error);
            require(made.has_value() && made->vertices.size() == 3);
            for (const Vertex& v : made->vertices) {
                require(v.tangent[3] == -1.0f);
                // and the made-up direction is unit and off the normal
                require(near(v.tangent[0] * v.normal[0] + v.tangent[1] * v.normal[1] + v.tangent[2] * v.normal[2], 0));
            }
        }
        // a copy is its original's twin
        for (std::size_t c = 0; c != 3; ++c) {
            const std::uint32_t i = m.indices[3 + c];
            if (i >= 4) {
                bool twin = false;
                for (std::size_t k = 0; k != 4; ++k)
                    twin = twin || (std::memcmp(m.vertices[i].position, m.vertices[k].position, sizeof(float) * 3) == 0
                                    && std::memcmp(m.vertices[i].uv, m.vertices[k].uv, sizeof(float) * 2) == 0);
                require(twin);
            }
        }
        co_return;
    };

    // Sizes the parser's own validation would let through: a stride that
    // wraps its arithmetic, a view past its buffer, an accessor past its
    // view, and a sparse accessor are each refused before anything reads
    // through them; names that are not UTF-8 come back clean
    define_test("gltf_refuses_what_validation_misses") {
        const std::string scene_head = "\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],";
        auto mesh = [](int position) {
            return "\"meshes\":[{\"name\":\"m\\u0041\",\"primitives\":[{\"attributes\":{\"POSITION\":" + std::to_string(position) + "}}]}],";
        };
        std::string error;
        {
            // five positions at a stride of 2^62: (5 - 1) * 2^62 is 2^64,
            // which wraps to nothing in the parser's own size check, so
            // its validation takes the 36-byte view as big enough
            Bin bin;
            const int p = bin.add(floats({0, 0, 0,  1, 0, 0,  0, 0, -1}),
                                  "\"componentType\":5126,\"count\":5,\"type\":\"VEC3\"",
                                  ",\"byteStride\":4611686018427387904");
            require(!parse(bin.glb(scene_head + mesh(p)), "/x", &error).has_value());
            require(error.find("stride") != std::string::npos);
        }
        {
            Bin bin;
            const int p = bin.add(floats({0, 0, 0,  1, 0, 0,  0, 0, -1}), kVec3x3, ",\"byteStride\":13");
            require(!parse(bin.glb(scene_head + mesh(p)), "/x", &error).has_value());
        }
        {
            // a legitimate stride: three positions in 16-byte slots
            Bin bin;
            const int p = bin.add(floats({0, 0, 0, 9,  1, 0, 0, 9,  0, 0, -1, 9}), kVec3x3, ",\"byteStride\":16");
            std::optional<Model> m = parse(bin.glb(scene_head + mesh(p)), "/x", &error);
            require(m.has_value());
            require(m->vertices.size() == 3 && near(m->vertices[1].position[0], 1) && near(m->vertices[2].position[1], 1));
        }
        {
            // four positions claimed of a view that holds three
            Bin bin;
            const int p = bin.add(floats({0, 0, 0,  1, 0, 0,  0, 0, -1}), "\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"");
            require(!parse(bin.glb(scene_head + mesh(p)), "/x", &error).has_value());
        }
        {
            // the view claims more than the buffer has
            Bin bin;
            const int p = bin.add(floats({0, 0, 0,  1, 0, 0,  0, 0, -1}), kVec3x3);
            std::vector<std::uint8_t> file = bin.glb(scene_head + mesh(p));
            std::string text(file.begin(), file.end());
            const std::size_t at = text.find("\"byteLength\":36}");
            require(at != std::string::npos);
            file[at + 13] = '9';    // 96
            require(!parse(file, "/x", &error).has_value());
        }
        {
            Bin bin;
            const int p = bin.add(floats({0, 0, 0,  1, 0, 0,  0, 0, -1}),
                                  std::string(kVec3x3) + ",\"sparse\":{\"count\":1,\"indices\":{\"bufferView\":0,\"componentType\":5125},"
                                  "\"values\":{\"bufferView\":0}}");
            require(!parse(bin.glb(scene_head + mesh(p)), "/x", &error).has_value());
            require(error.find("sparse") != std::string::npos);
        }
        {
            // The file's limit: one triangle fits a limit of three; the
            // same mesh placed by two nodes passes it, and the second is
            // turned away (before it is read) with a warning
            Bin bin;
            const int p = bin.add(floats({0, 0, 0,  1, 0, 0,  0, 0, -1}), kVec3x3);
            const int nn = bin.add(floats({0, 1, 0,  0, 1, 0,  0, 1, 0}), kVec3x3);
            const std::string triangle = "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":" + std::to_string(p)
                + ",\"NORMAL\":" + std::to_string(nn) + "}}]}],";
            std::optional<Model> m = parse_within(bin.glb(scene_head + triangle), "/x", &error, 3);
            require(m.has_value() && m->vertices.size() == 3 && m->warnings.empty());
            require(!parse_within(bin.glb(scene_head + triangle), "/x", &error, 2).has_value());
            const std::string twice = "\"scenes\":[{\"nodes\":[0,1]}],\"nodes\":[{\"mesh\":0},{\"mesh\":0,\"translation\":[5,0,0]}],";
            m = parse_within(bin.glb(twice + triangle), "/x", &error, 5);
            require(m.has_value() && m->vertices.size() == 3 && m->indices.size() == 3);
            require(m->warnings.size() == 1 && m->warnings[0].find("limit of 5") != std::string::npos);
            m = parse_within(bin.glb(twice + triangle), "/x", &error, 6);
            require(m.has_value() && m->vertices.size() == 6 && m->warnings.empty());
        }
        require(utf8_clean("plain") == "plain");
        require(utf8_clean("caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x9A\x80") == "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x9A\x80");
        require(utf8_clean("a\x80" "b\xC3" "c\xED\xA0\x80" "d\xC0\xAF" "e\x01" "f\xF4\x90\x80\x80") == "a?b?c???d??e?f????");
        {
            // a material name with a stray byte comes back clean, as do the warnings that quote it
            Bin bin;
            const int p = bin.add(floats({0, 0, 0,  1, 0, 0,  0, 0, -1}), kVec3x3);
            std::string scene = scene_head + "\"meshes\":[{\"name\":\"hull\xFF\",\"primitives\":[{\"attributes\":{\"POSITION\":"
                + std::to_string(p) + "},\"material\":0}]}],\"materials\":[{\"name\":\"paint\x80\"}],";
            std::optional<Model> m = parse(bin.glb(scene), "/x", &error);
            require(m.has_value());
            require(m->materials[0].name == "paint?");
            require(!m->warnings.empty());      // no NORMAL
            for (const std::string& w : m->warnings)
                require(utf8_clean(w) == w);
            require(m->warnings[0].find("hull?") != std::string::npos);
        }
        co_return;
    };

} // namespace wry::gltf
