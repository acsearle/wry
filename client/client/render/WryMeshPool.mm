//
//  WryMeshPool.mm
//  client
//
//  Created by Antony Searle on 2026-11-22.
//

#import "WryMeshPool.h"

#include <algorithm>

@implementation WryMeshPool {
    std::vector<wry::PoolMesh> _meshes;
}

- (instancetype)initWithDevice:(id<MTLDevice>)device data:(const wry::MeshPoolData&)data {
    if ((self = [super init])) {
        _meshes = data.meshes;
        _materialCount = data.material_count;
        // Metal refuses empty buffers
        static const MeshVertex no_vertex = {};
        static const unsigned int no_index[4] = {};
        auto buffer = [&](const void* bytes, NSUInteger length, const void* empty, NSUInteger empty_length) {
            return length
                ? [device newBufferWithBytes:bytes length:length options:MTLResourceStorageModeShared]
                : [device newBufferWithBytes:empty length:empty_length options:MTLResourceStorageModeShared];
        };
        _vertexBuffer = buffer(data.vertices.data(), data.vertices.size() * sizeof(MeshVertex),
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
    for (const wry::MeshRun& run : draws.runs) {
        const wry::PoolMesh& mesh = _meshes[run.mesh];
        [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                            indexCount:mesh.index_count
                             indexType:MTLIndexTypeUInt32
                           indexBuffer:_indexBuffer
                     indexBufferOffset:(NSUInteger)mesh.index_offset * sizeof(unsigned int)
                         instanceCount:run.count
                            baseVertex:0
                          baseInstance:run.base];
    }
    [encoder setFrontFacingWinding:MTLWindingClockwise];
}

@end

@implementation WryMaterialTable {
    id<MTLBuffer> _buffer;
    // Every texture a handle names, once each: kept alive, and declared
    // to the encoders
    std::vector<id<MTLTexture>> _textures;
}

- (instancetype)initWithDevice:(id<MTLDevice>)device
                     materials:(const std::vector<WryMeshTextures>&)materials
{
    if ((self = [super init])) {
        if (device.argumentBuffersSupport < MTLArgumentBuffersTier2) {
            NSLog(@"material table: this GPU lacks argument buffers tier 2");
            abort();
        }
        auto solid = [&](uint8_t r, uint8_t g, uint8_t b) {
            MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                         width:1
                                                                                        height:1
                                                                                     mipmapped:NO];
            id<MTLTexture> t = [device newTextureWithDescriptor:d];
            const uint8_t texel[4] = {r, g, b, 255};
            [t replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:texel bytesPerRow:4];
            return t;
        };
        id<MTLTexture> white = nil, black = nil, flat = nil;
        auto handle = [&](id<MTLTexture> texture) -> uint64_t {
            if (std::find(_textures.begin(), _textures.end(), texture) == _textures.end())
                _textures.push_back(texture);
            return texture.gpuResourceID._impl;
        };
        auto or_white = [&](id<MTLTexture> t) { return handle(t ? t : (white ? white : (white = solid(255, 255, 255)))); };
        auto or_black = [&](id<MTLTexture> t) { return handle(t ? t : (black ? black : (black = solid(0, 0, 0)))); };
        auto or_flat = [&](id<MTLTexture> t) { return handle(t ? t : (flat ? flat : (flat = solid(128, 128, 255)))); };
        _count = materials.size();
        // Metal refuses empty buffers: at least one entry's room
        std::vector<MeshMaterial> table(std::max<std::size_t>(materials.size(), 1), MeshMaterial{});
        for (std::size_t i = 0; i != materials.size(); ++i) {
            const WryMeshTextures& m = materials[i];
            table[i].albedo = or_white(m.albedo);
            table[i].normal = or_flat(m.normal);
            table[i].metallic = or_black(m.metallic);
            table[i].roughness = or_white(m.roughness);
            table[i].emissive = or_black(m.emissive);
            table[i].occlusion = or_white(m.occlusion);
        }
        _buffer = [device newBufferWithBytes:table.data()
                                      length:table.size() * sizeof(MeshMaterial)
                                     options:MTLResourceStorageModeShared];
        _buffer.label = @"Material table";
    }
    return self;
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
