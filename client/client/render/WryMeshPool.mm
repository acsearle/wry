//
//  WryMeshPool.mm
//  client
//
//  Created by Antony Searle on 2026-11-22.
//

#import "WryMeshPool.h"

@implementation WryMeshPool {
    std::vector<wry::PoolMesh> _meshes;
}

- (instancetype)initWithDevice:(id<MTLDevice>)device data:(const wry::MeshPoolData&)data {
    if ((self = [super init])) {
        _meshes = data.meshes;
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
    const std::size_t total = list.instance_count();
    if (!total)
        return draws;
    draws.instances = [arena allocate:total * sizeof(MeshInstanced)];
    MeshInstanced* out = (MeshInstanced*)draws.instances.contents;
    unsigned int base = 0;
    const std::size_t n = std::min(list.batches.size(), _meshes.size());
    for (std::size_t k = 0; k != n; ++k) {
        const std::vector<MeshInstanced>& instances = list.batches[k].instances;
        if (instances.empty())
            continue;
        memcpy(out + base, instances.data(), instances.size() * sizeof(MeshInstanced));
        // A mesh with no triangles has nothing to draw, but its instances
        // keep their place so the runs' bases stay simple
        if (_meshes[k].index_count)
            draws.runs.push_back({(unsigned int)k, base, (unsigned int)instances.size()});
        base += (unsigned int)instances.size();
    }
    return draws;
}

- (void)encode:(const WryMeshDraws&)draws
      textures:(const WryMeshTextures*)textures
       encoder:(id<MTLRenderCommandEncoder>)encoder
{
    if (draws.runs.empty())
        return;
    [encoder setVertexBuffer:_vertexBuffer offset:0 atIndex:AAPLBufferIndexVertices];
    [encoder setVertexBuffer:draws.instances.buffer
                      offset:draws.instances.offset
                     atIndex:AAPLBufferIndexInstanced];
    [encoder setFrontFacingWinding:MTLWindingCounterClockwise];
    for (const WryMeshDraws::Run& run : draws.runs) {
        const wry::PoolMesh& mesh = _meshes[run.mesh];
        const WryMeshTextures& t = textures[run.mesh];
        [encoder setFragmentTexture:t.emissive atIndex:AAPLTextureIndexEmissive];
        [encoder setFragmentTexture:t.albedo atIndex:AAPLTextureIndexAlbedo];
        [encoder setFragmentTexture:t.metallic atIndex:AAPLTextureIndexMetallic];
        [encoder setFragmentTexture:t.normal atIndex:AAPLTextureIndexNormal];
        [encoder setFragmentTexture:t.roughness atIndex:AAPLTextureIndexRoughness];
        [encoder setFragmentTexture:t.occlusion atIndex:AAPLTextureIndexOcclusion];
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
