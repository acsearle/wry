//
//  WryMeshPool.mm
//  client
//
//  Created by Antony Searle on 2026-11-22.
//

#import "WryMeshPool.h"

#include <algorithm>
#include <filesystem>
#include <utility>

#import "WryRenderContext.h"

@implementation WryMeshPool {
    std::vector<wry::PoolMesh> _meshes;
}

- (instancetype)initWithDevice:(id<MTLDevice>)device data:(const wry::MeshPoolData&)data {
    if ((self = [super init])) {
        _meshes = data.meshes;
        std::uint32_t most = 0;
        for (const PoolVertex& v : data.vertices)
            most = std::max(most, v.material + 1);
        _materialCount = most;
        // Metal refuses empty buffers
        static const PoolVertex no_vertex = {};
        static const unsigned int no_index[4] = {};
        auto buffer = [&](const void* bytes, NSUInteger length, const void* empty, NSUInteger empty_length) {
            return length
                ? [device newBufferWithBytes:bytes length:length options:MTLResourceStorageModeShared]
                : [device newBufferWithBytes:empty length:empty_length options:MTLResourceStorageModeShared];
        };
        _vertexBuffer = buffer(data.vertices.data(), data.vertices.size() * sizeof(PoolVertex),
                               &no_vertex, sizeof(no_vertex));
        _indexBuffer = buffer(data.indices.data(), data.indices.size() * sizeof(unsigned int),
                              no_index, sizeof(no_index));
        _vertexBuffer.label = @"Mesh pool vertices";
        _indexBuffer.label = @"Mesh pool indices";
    }
    return self;
}

- (const std::vector<wry::PoolMesh>&)meshes {
    return _meshes;
}

- (NSUInteger)allocatedSize {
    return _vertexBuffer.allocatedSize + _indexBuffer.allocatedSize;
}

- (WryMeshDraws)prepare:(const wry::MeshDrawList&)list arena:(WryBufferArena*)arena {
    WryMeshDraws draws = {};
    std::size_t total = 0;
    draws.runs = list.runs(_meshes, &total);
    if (!total) {
        draws.runs.clear();
        return draws;
    }
    // Every laid-out batch is copied, in the layout's order, so the runs'
    // bases index the slice
    draws.instances = [arena allocate:total * sizeof(MeshInstanced)];
    MeshInstanced* out = (MeshInstanced*)draws.instances.contents;
    const std::size_t n = std::min(list.batches.size(), _meshes.size());
    for (std::size_t k = 0; k != n; ++k) {
        const std::vector<MeshInstanced>& instances = list.batches[k].instances;
        if (instances.empty())
            continue;
        memcpy(out, instances.data(), instances.size() * sizeof(MeshInstanced));
        out += instances.size();
    }
    return draws;
}

- (void)encode:(const WryMeshDraws&)draws
     materials:(WryMaterialTable*)materials
      cullMode:(MTLCullMode)cullMode
       encoder:(id<MTLRenderCommandEncoder>)encoder
{
    if (draws.runs.empty())
        return;
    if (materials.count < _materialCount) {
        // A vertex would index past the table: garbage handles
        static bool said = false;
        if (!said)
            NSLog(@"mesh pool: the material table has %lu materials, the vertices name %lu; not drawn",
                  (unsigned long)materials.count, (unsigned long)_materialCount);
        said = true;
        return;
    }
    [encoder setVertexBuffer:_vertexBuffer offset:0 atIndex:AAPLBufferIndexVertices];
    [encoder setVertexBuffer:draws.instances.buffer
                      offset:draws.instances.offset
                     atIndex:AAPLBufferIndexInstanced];
    [materials useWithRenderEncoder:encoder];
    [encoder setFrontFacingWinding:MTLWindingCounterClockwise];
    MTLCullMode current = cullMode;
    for (const wry::MeshRun& run : draws.runs) {
        const wry::PoolMesh& mesh = _meshes[run.mesh];
        const MTLCullMode wanted = mesh.double_sided ? MTLCullModeNone : cullMode;
        if (wanted != current) {
            [encoder setCullMode:wanted];
            current = wanted;
        }
        [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                            indexCount:mesh.index_count
                             indexType:MTLIndexTypeUInt32
                           indexBuffer:_indexBuffer
                     indexBufferOffset:(NSUInteger)mesh.index_offset * sizeof(unsigned int)
                         instanceCount:run.count
                            baseVertex:0
                          baseInstance:run.base];
    }
    if (current != cullMode)
        [encoder setCullMode:cullMode];
    [encoder setFrontFacingWinding:MTLWindingClockwise];
}

@end

@implementation WryMaterialTable {
    id<MTLBuffer> _buffer;
    // Every texture a handle names, once each: kept alive, and declared
    // to the encoders
    std::vector<id<MTLTexture>> _textures;
    std::vector<bool> _doubleSided;
    std::vector<bool> _cutOut;
}

- (instancetype)initWithDevice:(id<MTLDevice>)device
                     materials:(const std::vector<WryMaterial>&)materials
{
    if ((self = [super init])) {
        if (device.argumentBuffersSupport < MTLArgumentBuffersTier2) {
            NSLog(@"material table: this GPU lacks argument buffers tier 2");
            abort();
        }
        // The neutral maps: white (a factor times one), and a normal of
        // exactly (0, 0, 1) to within 2^-15 (8 bits cannot hold a half)
        auto solid = [&](MTLPixelFormat format, const void* texel, NSUInteger bytes) {
            MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                                         width:1
                                                                                        height:1
                                                                                     mipmapped:NO];
            id<MTLTexture> t = [device newTextureWithDescriptor:d];
            [t replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:texel bytesPerRow:bytes];
            return t;
        };
        id<MTLTexture> white = nil, flat = nil;
        auto handle = [&](id<MTLTexture> texture) -> uint64_t {
            if (std::find(_textures.begin(), _textures.end(), texture) == _textures.end())
                _textures.push_back(texture);
            return texture.gpuResourceID._impl;
        };
        auto or_white = [&](id<MTLTexture> t) {
            if (!t && !white) {
                const uint8_t texel[4] = {255, 255, 255, 255};
                white = solid(MTLPixelFormatRGBA8Unorm, texel, 4);
                white.label = @"Material neutral white";
            }
            return handle(t ? t : white);
        };
        auto or_flat = [&](id<MTLTexture> t) {
            if (!t && !flat) {
                const uint16_t texel[4] = {32768, 32768, 65535, 65535};
                flat = solid(MTLPixelFormatRGBA16Unorm, texel, 8);
                flat.label = @"Material neutral normal";
            }
            return handle(t ? t : flat);
        };
        _count = materials.size();
        _doubleSided.resize(materials.size());
        _cutOut.resize(materials.size());
        // Metal refuses empty buffers: at least one entry's room
        std::vector<MeshMaterial> table(std::max<std::size_t>(materials.size(), 1), MeshMaterial{});
        for (std::size_t i = 0; i != materials.size(); ++i) {
            const WryMaterial& m = materials[i];
            table[i] = m.values;
            table[i].base_color = or_white(m.base_color);
            table[i].normal = or_flat(m.normal);
            table[i].metallic_roughness = or_white(m.metallic_roughness);
            table[i].occlusion = or_white(m.occlusion);
            table[i].emissive = or_white(m.emissive);
            table[i]._reserved = 0;
            _doubleSided[i] = (m.values.flags & WRY_MATERIAL_DOUBLE_SIDED) != 0;
            _cutOut[i] = m.values.alpha_cutoff > 0.0f;
        }
        _buffer = [device newBufferWithBytes:table.data()
                                      length:table.size() * sizeof(MeshMaterial)
                                     options:MTLResourceStorageModeShared];
        _buffer.label = @"Material table";
    }
    return self;
}

- (BOOL)isDoubleSided:(NSUInteger)material {
    return (material < _doubleSided.size()) && _doubleSided[material];
}

- (BOOL)isCutOut:(NSUInteger)material {
    return (material < _cutOut.size()) && _cutOut[material];
}

- (void)useWithRenderEncoder:(id<MTLRenderCommandEncoder>)encoder {
    [encoder setFragmentBuffer:_buffer offset:0 atIndex:AAPLBufferIndexMaterials];
    if (!_textures.empty())
        [encoder useResources:_textures.data()
                        count:_textures.size()
                        usage:MTLResourceUsageRead
                       stages:MTLRenderStageFragment];
}

- (void)useWithComputeEncoder:(id<MTLComputeCommandEncoder>)encoder atIndex:(NSUInteger)index {
    [encoder setBuffer:_buffer offset:0 atIndex:index];
    if (!_textures.empty())
        [encoder useResources:_textures.data() count:_textures.size() usage:MTLResourceUsageRead];
}

@end

@implementation WryMeshLibrary {
    std::vector<std::string> _names;
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> _imageStamps;
}

static std::filesystem::file_time_type WryStampOf(const std::filesystem::path& path) {
    std::error_code ec;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    return ec ? std::filesystem::file_time_type::min() : stamp;
}

- (instancetype)initWithContext:(WryRenderContext*)context
                           data:(const wry::MeshPoolData&)data
                       warnings:(std::vector<std::string>*)warnings
{
    if ((self = [super init])) {
        _names = data.names;
        // Before the textures are made: an image rewritten while they
        // are being made then shows as changed
        for (const std::filesystem::path& image : data.images)
            _imageStamps.emplace_back(image, WryStampOf(image));
        _pool = [[WryMeshPool alloc] initWithDevice:context.device data:data];
        auto warn = [&](std::string text) {
            if (warnings)
                warnings->push_back(std::move(text));
        };
        // An image's texture, in the colour space its use wants (a file
        // used both ways is two textures)
        auto texture = [&](int image, bool srgb) -> id<MTLTexture> {
            if ((image < 0) || ((std::size_t)image >= data.images.size()))
                return nil;
            const std::filesystem::path& path = data.images[(std::size_t)image];
            std::string why;
            id<MTLTexture> made = [context materialTextureFromFile:path
                                                       pixelFormat:(srgb ? MTLPixelFormatRGBA8Unorm_sRGB
                                                                         : MTLPixelFormatRGBA8Unorm)
                                                             error:&why];
            if (!made)
                warn(path.string() + ": " + why + "; the material goes without the image");
            return made;
        };
        std::vector<WryMaterial> materials(data.materials.size());
        for (std::size_t i = 0; i != materials.size(); ++i) {
            const wry::gltf::Material& in = data.materials[i];
            WryMaterial& out = materials[i];
            out.base_color = texture(in.base_color_image, true);
            out.normal = texture(in.normal_image, false);
            out.metallic_roughness = texture(in.metallic_roughness_image, false);
            out.occlusion = texture(in.occlusion_image, false);
            out.emissive = texture(in.emissive_image, true);
            MeshMaterial& v = out.values;
            v = MeshMaterial{};
            v.base_color_factor = simd_make_float4(in.base_color_factor[0], in.base_color_factor[1],
                                                   in.base_color_factor[2], in.base_color_factor[3]);
            v.emissive_factor = simd_make_float4(in.emissive_factor[0] * in.emissive_strength,
                                                 in.emissive_factor[1] * in.emissive_strength,
                                                 in.emissive_factor[2] * in.emissive_strength, 0.0f);
            v.metallic_factor = in.metallic_factor;
            v.roughness_factor = in.roughness_factor;
            v.normal_scale = in.normal_scale;
            v.occlusion_strength = in.occlusion_strength;
            v.clear_coat = in.clearcoat_factor;
            // The G-buffer holds no transparency: a blended material is
            // cut out at half coverage
            switch (in.alpha_mode) {
                case wry::gltf::AlphaMode::opaque:
                    v.alpha_cutoff = 0.0f;
                    break;
                case wry::gltf::AlphaMode::mask:
                    v.alpha_cutoff = in.alpha_cutoff;
                    break;
                case wry::gltf::AlphaMode::blend:
                    v.alpha_cutoff = 0.5f;
                    warn("material '" + in.name + "': alphaMode BLEND is drawn as a cut-out at 0.5");
                    break;
            }
            v.flags = in.double_sided ? WRY_MATERIAL_DOUBLE_SIDED : 0u;
        }
        _materials = [[WryMaterialTable alloc] initWithDevice:context.device materials:materials];
    }
    return self;
}

- (int)meshNamed:(const std::string&)name {
    for (std::size_t i = 0; i != _names.size(); ++i)
        if (_names[i] == name)
            return (int)i;
    return -1;
}

- (BOOL)imagesUnchanged {
    for (const auto& [path, stamp] : _imageStamps)
        if (WryStampOf(path) != stamp)
            return NO;
    return YES;
}

- (NSUInteger)allocatedSize {
    return [_pool allocatedSize];
}

@end
