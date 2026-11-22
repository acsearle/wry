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
//  -encode:materials:encoder: then draws each mesh with instances as one
//  indexed, instanced draw over its range of the pool, in mesh order, in
//  as many passes as want it (the shadow map, the G-buffer).  The vertex,
//  instance and material buffers are bound once per pass and nothing
//  between draws: a draw's instances are selected by its base instance,
//  which the shaders' [[instance_id]] includes, and a fragment's maps by
//  its vertex's material (WryMaterialTable).
//

#ifndef WryMeshPool_h
#define WryMeshPool_h

#import <Metal/Metal.h>

#include <vector>

#include "ShaderTypes.h"
#include "mesh_pool.hpp"
#import "WryBufferArena.h"

// A material's maps (nil: the table's default for that map)
struct WryMeshTextures {
    id<MTLTexture> _Nullable albedo;
    id<MTLTexture> _Nullable normal;
    id<MTLTexture> _Nullable metallic;
    id<MTLTexture> _Nullable roughness;
    id<MTLTexture> _Nullable emissive;
    id<MTLTexture> _Nullable occlusion;
};

// A frame's instances in the arena, and each mesh's run of them
// (MeshDrawList::runs: meshes with instances and triangles, in mesh order)
struct WryMeshDraws {
    WryBufferSlice instances;
    std::vector<wry::MeshRun> runs;
};

NS_ASSUME_NONNULL_BEGIN

// The materials the pool's vertices name (ShaderTypes.h MeshMaterial): a
// buffer of the maps' handles, written once and only read after, so a
// table is shared like the pool.  The table keeps the textures alive.
// Shaders reach the textures through the buffer, not through a binding,
// so Metal must be told each encoder uses them: the two `use` methods
// bind the buffer and do that.  Needs argument buffers tier 2 (every
// Apple silicon GPU; the init aborts without it).
@interface WryMaterialTable : NSObject

// A nil map takes the table's default: albedo white, normal flat,
// metallic and emissive black, roughness and occlusion white
- (instancetype)initWithDevice:(id<MTLDevice>)device
                     materials:(const std::vector<WryMeshTextures>&)materials;

@property (nonatomic, readonly) NSUInteger count;

// At AAPLBufferIndexMaterials of the fragment stage
- (void)useWithRenderEncoder:(id<MTLRenderCommandEncoder>)encoder;
- (void)useWithComputeEncoder:(id<MTLComputeCommandEncoder>)encoder atIndex:(NSUInteger)index;

@end

@interface WryMeshPool : NSObject

- (instancetype)initWithDevice:(id<MTLDevice>)device data:(const wry::MeshPoolData&)data;

// MeshVertex, every mesh's
@property (nonatomic, readonly) id<MTLBuffer> vertexBuffer;
// uint, three per triangle, absolute into vertexBuffer
@property (nonatomic, readonly) id<MTLBuffer> indexBuffer;

- (const std::vector<wry::PoolMesh>&)meshes;

// MeshPoolData::material_count: a table the pool is drawn with needs at
// least this many materials
@property (nonatomic, readonly) NSUInteger materialCount;

// The bytes the two buffers hold on the GPU
- (NSUInteger)allocatedSize;

// The frame's instances, every one (a frame that fills the path tracer's
// margin is not drawn by the raster passes), copied into `arena` for this
// frame's command buffer
- (WryMeshDraws)prepare:(const wry::MeshDrawList&)list arena:(WryBufferArena*)arena;

// Draw them: the pool's vertices at AAPLBufferIndexVertices and the
// instances at AAPLBufferIndexInstanced (vertex stage), the material
// table for the fragment stage, then one draw per mesh with nothing bound
// in between.  Front faces are counter-clockwise, set for these draws;
// the encoder is left at Metal's default, clockwise.  A table with fewer
// materials than the pool's vertices name draws nothing (and says so).
- (void)encode:(const WryMeshDraws&)draws
     materials:(WryMaterialTable*)materials
       encoder:(id<MTLRenderCommandEncoder>)encoder;

@end

NS_ASSUME_NONNULL_END

#endif /* WryMeshPool_h */
