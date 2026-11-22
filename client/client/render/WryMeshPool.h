//
//  WryMeshPool.h
//  client
//
//  Created by Antony Searle on 2026-11-22.
//
//  The Metal side of render/mesh_pool.hpp: every mesh's vertices in one
//  buffer and indices in another, written once and only read after, so a
//  pool is shared by every scene (WryRenderContext assetCache) and by
//  frames still in flight.  Main thread only.
//
//  A frame's meshes are drawn in two steps.  -prepare:arena: copies the
//  frame's instances into the arena once, each mesh's in a run;
//  -encode:textures:encoder: then draws each mesh with instances as one
//  indexed, instanced draw over its range of the pool, in mesh order, in
//  as many passes as want it (the shadow map, the G-buffer).  The vertex
//  and instance buffers are bound once per pass; a draw's instances are
//  selected by its base instance, which the shaders' [[instance_id]]
//  includes.
//

#ifndef WryMeshPool_h
#define WryMeshPool_h

#import <Metal/Metal.h>

#include <vector>

#include "ShaderTypes.h"
#include "mesh_pool.hpp"
#import "WryBufferArena.h"

// A mesh's material maps
struct WryMeshTextures {
    id<MTLTexture> _Nullable albedo;
    id<MTLTexture> _Nullable normal;
    id<MTLTexture> _Nullable metallic;
    id<MTLTexture> _Nullable roughness;
    id<MTLTexture> _Nullable emissive;
    id<MTLTexture> _Nullable occlusion;
};

// A frame's instances in the arena, and each mesh's run of them
struct WryMeshDraws {
    WryBufferSlice instances;
    struct Run {
        unsigned int mesh;
        unsigned int base;      // its first instance in the slice
        unsigned int count;
    };
    std::vector<Run> runs;      // meshes with instances, in mesh order
};

NS_ASSUME_NONNULL_BEGIN

@interface WryMeshPool : NSObject

- (instancetype)initWithDevice:(id<MTLDevice>)device data:(const wry::MeshPoolData&)data;

// MeshVertex, every mesh's
@property (nonatomic, readonly) id<MTLBuffer> vertexBuffer;
// uint, three per triangle, absolute into vertexBuffer
@property (nonatomic, readonly) id<MTLBuffer> indexBuffer;

- (const std::vector<wry::PoolMesh>&)meshes;

// The bytes the two buffers hold on the GPU
- (NSUInteger)allocatedSize;

// The frame's instances, every one (a frame that fills the path tracer's
// margin is not drawn by the raster passes), copied into `arena` for this
// frame's command buffer
- (WryMeshDraws)prepare:(const wry::MeshDrawList&)list arena:(WryBufferArena*)arena;

// Draw them: the pool's vertices at AAPLBufferIndexVertices and the
// instances at AAPLBufferIndexInstanced (vertex stage), then per mesh its
// six maps (`textures` has an entry per mesh) and one draw.  Front faces
// are counter-clockwise, set for these draws; the encoder is left at
// Metal's default, clockwise.
- (void)encode:(const WryMeshDraws&)draws
      textures:(const WryMeshTextures*)textures
       encoder:(id<MTLRenderCommandEncoder>)encoder;

@end

NS_ASSUME_NONNULL_END

#endif /* WryMeshPool_h */
