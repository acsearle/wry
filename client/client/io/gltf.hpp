//
//  gltf.hpp
//  client
//
//  Created by Antony Searle on 2026-11-22.
//
//  Reading a glTF 2.0 file into one mesh (docs/meshes.md).
//
//  A file becomes one triangle list in the game's conventions, whatever
//  its scene graph was: every mesh primitive of the default scene, placed
//  by its node, concatenated.  Each vertex names its material, so a
//  multi-material file is still one run of indices.
//
//  Conventions of the result:
//
//    axes      +Z up, right-handed (the file's +Y up is turned: a file
//              point (x, y, z) becomes (x, -z, y)); metres
//    winding   counter-clockwise seen from the front
//    uv        v runs down the image (the file's, and Metal's)
//    tangent   xyz unit, along +u, perpendicular to the normal; w = +-1;
//              the bitangent is w * cross(normal, tangent) and points up
//              the image, which is what a +Y-up tangent-space normal map
//              was baked against
//    colour    COLOR_0, linear, multiplying the base colour (white if
//              the file has none)
//
//  What a file lacks is made (with a warning where that can change how it
//  looks): no NORMAL gives flat face normals; no TANGENT gives tangents
//  from the UVs (or any perpendicular when there are none); no TEXCOORD_0
//  gives (0, 0); a primitive without a material gets the default one.
//
//  What is not read.  Ignored without a word: cameras, lights,
//  animations, and texture samplers (the renderer has its own:
//  trilinear, repeating).  Skipped with a warning: skins and morph
//  targets (a skinned mesh is taken in its bind pose), texture
//  transforms, texture coordinate sets past the first, embedded images
//  (an image must be a file beside the glTF, named by URI), Draco
//  geometry, primitives that are not triangle lists, and material
//  extensions past emissive strength and clear-coat.  Refused: a file
//  that requires an extension this does not know, a file with a sparse
//  accessor, and a file whose buffers, views or accessors do not fit
//  inside one another (checked here, before the parser's own validation,
//  which trusts sizes it should not).
//
//  A file is untrusted input: whatever its bytes, the result is nothing
//  or a Model that keeps the promises on its members below, and no read
//  leaves the file's buffers.
//
//  The parser is cgltf (io/cgltf.h, MIT).  Nothing here touches Metal or
//  decodes an image, so a file can be read on any thread.
//

#ifndef gltf_hpp
#define gltf_hpp

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace wry::gltf {

    enum class AlphaMode { opaque, mask, blend };

    // A material, as the file gives it (glTF's defaults where it does
    // not).  An image is an index into Model::images, or -1 for none.
    struct Material {
        std::string name;
        float base_color_factor[4] = {1.0f, 1.0f, 1.0f, 1.0f};      // linear rgb, alpha
        float metallic_factor = 1.0f;
        float roughness_factor = 1.0f;
        float normal_scale = 1.0f;
        float occlusion_strength = 1.0f;
        float emissive_factor[3] = {0.0f, 0.0f, 0.0f};              // linear
        float emissive_strength = 1.0f;                             // KHR_materials_emissive_strength
        float clearcoat_factor = 0.0f;                              // KHR_materials_clearcoat
        float alpha_cutoff = 0.5f;                                  // AlphaMode::mask
        AlphaMode alpha_mode = AlphaMode::opaque;
        bool double_sided = false;
        int base_color_image = -1;          // sRGB; rgb x factor, a x factor's a
        int metallic_roughness_image = -1;  // linear; g roughness, b metallic, each x its factor
        int normal_image = -1;              // linear; tangent space, +Y up
        int occlusion_image = -1;           // linear; r
        int emissive_image = -1;            // sRGB; rgb x factor
    };

    struct Vertex {
        float position[3];
        float normal[3];
        float tangent[4];
        float uv[2];
        float color[4];
        std::uint32_t material;     // an index into Model::materials
    };

    struct Model {
        std::vector<Vertex> vertices;
        std::vector<std::uint32_t> indices;     // three per triangle, each < vertices.size()
        std::vector<Material> materials;        // every vertex's material is in range
        // The image files the materials name: the URI resolved against
        // the glTF's directory, lexically normal (not checked to exist)
        std::vector<std::filesystem::path> images;
        std::vector<std::string> warnings;
    };

    // `text` with every byte that is not part of well-formed UTF-8, and
    // every control character, replaced by '?': names and paths from a
    // file, made fit to show (Material::name, the warnings and the errors
    // already are)
    std::string utf8_clean(std::string text);

    // Read `path` (.gltf with its .bin beside it, or .glb).  Nothing on
    // failure, with the reason in `error` if given.
    std::optional<Model> load(const std::filesystem::path& path, std::string* error = nullptr);

    // The same from memory: a .gltf's JSON whose buffers are data URIs,
    // or a .glb's bytes.  `directory` is where the file would have been,
    // for the images' paths and any external buffer.
    std::optional<Model> parse(std::span<const std::uint8_t> bytes,
                               const std::filesystem::path& directory,
                               std::string* error = nullptr);

} // namespace wry::gltf

#endif /* gltf_hpp */
