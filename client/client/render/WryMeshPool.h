//
//  WryMeshPool.h
//  client
//
//  Created by Antony Searle on 2026-11-22.
//
//  The Metal side of render/mesh_pool.hpp (docs/meshes.md): every mesh's
//  vertices in one buffer and indices in another, and every material in
//  one table.  All of it is written once and only read after, and is kept
//  for the process (WryMeshLibrary, in WryRenderContext's assetCache), so
//  it is shared by every scene and by frames still in flight.  Main
//  thread only.
//
//  A frame's meshes are drawn in two steps.  -prepare:arena: copies the
//  frame's instances into the arena once, each mesh's in a run;
//  -encode:materials:cullMode:encoder: then draws each mesh with
//  instances as one indexed, instanced draw over its range of the pool,
//  in mesh order, in as many passes as want it (the shadow map, the
//  G-buffer).  The vertex, instance and material buffers are bound once
//  per pass and nothing between draws: a draw's instances are selected by
//  its base instance, which the shaders' [[instance_id]] includes, and a
//  fragment's maps by its vertex's material.
//

#ifndef WryMeshPool_h
#define WryMeshPool_h

#import <Metal/Metal.h>

#include <string>
#include <vector>

#include "ShaderTypes.h"
#include "mesh_pool.hpp"
#import "WryBufferArena.h"

@class WryRenderContext;

// A material for the table: its maps as textures (nil: the neutral map,
// so the factor alone stands) and its factors and flags (`values`; the
// handles in it are ignored)
struct WryMaterial {
    id<MTLTexture> _Nullable base_color;
    id<MTLTexture> _Nullable normal;
    id<MTLTexture> _Nullable metallic_roughness;
    id<MTLTexture> _Nullable occlusion;
    id<MTLTexture> _Nullable emissive;
    MeshMaterial values;
};

// A frame's instances in the arena, and each mesh's run of them
// (MeshDrawList::runs: meshes with instances and triangles, in mesh order)
struct WryMeshDraws {
    WryBufferSlice instances;
    std::vector<wry::MeshRun> runs;
};

NS_ASSUME_NONNULL_BEGIN

// The materials the pool's vertices name (ShaderTypes.h MeshMaterial): a
// buffer of them, their maps as handles.  Shaders reach the textures
// through the buffer, not through a binding, so Metal must be told each
// encoder uses them: the two `use` methods bind the buffer and do that.
//
// LIFETIME: declaring a texture to an encoder does not retain it for the
// command buffer, so the table (which holds the only reference to its
// neutral maps, and one to every other) must outlive every command
// buffer that used it.  The one table there is belongs to the
// WryMeshLibrary, which is never freed.
//
// Needs argument buffers tier 2 (every Apple silicon GPU; the init aborts
// without it).
@interface WryMaterialTable : NSObject

- (instancetype)initWithDevice:(id<MTLDevice>)device
                     materials:(const std::vector<WryMaterial>&)materials;

@property (nonatomic, readonly) NSUInteger count;

// Whether a material is double-sided, and whether it cuts out by
// coverage (an alpha cutoff above zero); false past the table
- (BOOL)isDoubleSided:(NSUInteger)material;
- (BOOL)isCutOut:(NSUInteger)material;

// At AAPLBufferIndexMaterials of the fragment stage
- (void)useWithRenderEncoder:(id<MTLRenderCommandEncoder>)encoder;
- (void)useWithComputeEncoder:(id<MTLComputeCommandEncoder>)encoder atIndex:(NSUInteger)index;

@end

@interface WryMeshPool : NSObject

- (instancetype)initWithDevice:(id<MTLDevice>)device data:(const wry::MeshPoolData&)data;

// PoolVertex, every mesh's
@property (nonatomic, readonly) id<MTLBuffer> vertexBuffer;
// uint, three per triangle, absolute into vertexBuffer
@property (nonatomic, readonly) id<MTLBuffer> indexBuffer;

- (const std::vector<wry::PoolMesh>&)meshes;

// One past the largest material a vertex names: a table the pool is
// drawn with needs at least this many materials
@property (nonatomic, readonly) NSUInteger materialCount;

// The bytes the two buffers hold on the GPU
- (NSUInteger)allocatedSize;

// The frame's instances, every one (a frame that fills the path tracer's
// margin is not drawn by the raster passes), copied into `arena` for this
// frame's command buffer
- (WryMeshDraws)prepare:(const wry::MeshDrawList&)list arena:(WryBufferArena*)arena;

// Draw them: the pool's vertices at AAPLBufferIndexVertices and the
// instances at AAPLBufferIndexInstanced (vertex stage), the material
// table for the fragment stage, then one draw per mesh with no buffer or
// texture bound in between.  Front faces are counter-clockwise, set for
// these draws; the encoder is left at Metal's default, clockwise.
// `cullMode` is the encoder's cull mode as it stands (back in the
// G-buffer pass, none in the shadow pass): a mesh with a double-sided
// material is drawn unculled whatever it is, and the encoder is left at
// `cullMode`.  A
// table with fewer materials than the pool's vertices name draws nothing
// (and says so, once).
- (void)encode:(const WryMeshDraws&)draws
     materials:(WryMaterialTable*)materials
      cullMode:(MTLCullMode)cullMode
       encoder:(id<MTLRenderCommandEncoder>)encoder;

@end

// The pool and its material table, made from a MeshPoolData: the
// textures come through the context's cache (one per image file and
// colour space, -materialTextureFromFile:: straight alpha, sRGB for base
// colour and emissive, linear for the rest).  An image that is missing
// or that libpng refuses is left out with a warning (the material gets
// the neutral map).
@interface WryMeshLibrary : NSObject

- (instancetype)initWithContext:(WryRenderContext*)context
                           data:(const wry::MeshPoolData&)data
                       warnings:(nullable std::vector<std::string>*)warnings;

@property (nonatomic, readonly) WryMeshPool* pool;
@property (nonatomic, readonly) WryMaterialTable* materials;

// The id of the mesh of that name (MeshPoolData::names), or -1
- (int)meshNamed:(const std::string&)name;

// Whether every image the materials name has the modification time it
// had when the library was made (a missing one: still missing)
- (BOOL)imagesUnchanged;

// The bytes the pool's buffers hold on the GPU (the textures are the
// context cache's own entries)
- (NSUInteger)allocatedSize;

@end

NS_ASSUME_NONNULL_END

#endif /* WryMeshPool_h */
