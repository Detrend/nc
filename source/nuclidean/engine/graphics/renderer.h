// Project Nuclidean Source File
#pragma once

#include <types.h>

#include <engine/graphics/gl_types.h>
#include <engine/graphics/ssbo_buffer.h>
#include <engine/graphics/entities/lights.h>
#include <engine/graphics/resources/texture.h>
#include <engine/graphics/resources/shader_program.h>
#include <engine/map/map_types.h>

#include <math/vector.h>
#include <math/matrix.h>
#include <cvars.h>

#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace nc
{

struct Portal;
struct VisibilityTree;
struct RenderGunProperties;
struct PointLightGPU;

class Renderer
{
public:
  static constexpr size_t MAX_DIR_LIGHTS = 8;
  static constexpr size_t MAX_VISIBLE_POINT_LIGHTS = 1024;

  // WARNING: Keep value of this constant same as MAX_LIGHTS_PER_TILE in light_culling.comp.
  static constexpr size_t MAX_LIGHTS_PER_TILE = 64;
  static constexpr size_t LIGHT_CULLING_TILE_SIZE_X = 16;
  static constexpr size_t LIGHT_CULLING_TILE_SIZE_Y = 16;

  static constexpr size_t MAX_SECTORS = 1<<13;
  static constexpr size_t MAX_WALLS = MAX_SECTORS * 8;
  static constexpr size_t MAX_PORTALS = MAX_SECTORS * 4;

  struct CameraData
  {
    const vec3 position;
    const mat4 view;
    const VisibilityTree& vis_tree;
    const mat4 portal_dest_to_src;
    WallID portal_id = INVALID_WALL_ID;
  };

  // The near value has to be very tiny, because otherwise the camera clips into
  // the portals when traversing through them. On the other hand, making it too
  // small will result in losing a lot of depth buffer precision in the long
  // distance, which causes a flicering.
  static constexpr f32 NEAR = 0.001f;
  static constexpr f32 FAR  = 128.0f;

  Renderer(u32 window_w, u32 window_h);

  void on_window_resized(u32 new_width, u32 new_height);
  void render
  (
    const VisibilityTree& visibility_tree,
    const RenderGunProperties& gun
  ) const;

  const ShaderProgramHandle& get_solid_material() const;

  void update_sector_ssbos() const;
  void update_sector_heights(SectorID sector_id) const;

  void set_shadows(bool shadows);

private:
  // One entity can be present in multiple sectors, but we want to render it
  // only once. However, it is not sufficient to store only its ID as it can be
  // visible in one sector more times at more places from non euclidean portals.
  // Therefore, we first have to check for the ID and then for its
  // transformation matrix to remove all duplicate entries.
  // If this takes too much processing time then the 4x4 matrix can be replaced
  // by its hash, which could speed it up a little bit (4x4 floats = 64 bytes).
  struct EntityRedundancyChecker
  {
    static constexpr f32 DIST_THRESHOLD = 0.25f; // 25cm
    std::pair<bool, size_t> check_redundant(u64 id, vec3 camera_space_pos);
    std::unordered_map<u64, std::vector<vec3>> registry;
  };

  struct SectorGPU
  {
    f32  floor_y;
    f32  ceil_y;
    u32  walls_offset;
    u32  walls_count;
  };

  struct WallGPU
  {
    vec2 start;
    vec2 end;
    u32  packed_normal;
    u32  destination;
    u32  portal_matrix_index;
    u32  _padding;
  };

  // Tracks one shader program together with the source files it was built from,
  // so that the hot-reload loop can detect changes and recompile.
  struct ShaderEntry
  {
    ShaderProgramHandle*                      handle;
    std::vector<std::string>                  file_paths;
    std::filesystem::file_time_type           last_write_time;
  };

  mat4  m_default_projection;
  ivec2 m_window_size;
public:
  // Resolution in which the game will be rendered, is affected by `CVars::resolution_scale`
  ivec2 get_render_size() const { return ivec2{ m_window_size.x * CVars::resolution_scale, m_window_size.y * CVars::resolution_scale }; }
private:

  // Shader members are mutable so the hot-reload helper (called from the
  // const render() method) can swap their underlying OpenGL handles.
  mutable ShaderProgramHandle m_solid_material;
  mutable ShaderProgramHandle m_billboard_material;
  mutable ShaderProgramHandle m_gun_material;
  mutable ShaderProgramHandle m_light_material;
  mutable ShaderProgramHandle m_sector_material;
  mutable ShaderProgramHandle m_light_culling_shader;
  mutable ShaderProgramHandle m_sky_box_material;

  // Registry used by the hot-reload loop.
  mutable std::vector<ShaderEntry> m_shader_entries;

  mutable EntityRedundancyChecker m_light_checker;
  mutable EntityRedundancyChecker m_entity_checker;


  // Multiple logical buffers are merged into only 4 SSBOs so that we fit in these limits:
  //  - max 7 combined output resources (SSBOs + output textures) - imposed by D3D11 feature level 11_0 via ANGLE
  //  - max 4 SSBOs - minimum guaranteed by OpenGL ES and Adreno GPUs (even the really highend ones) on Android actually don't give us any more than that
  //  - also Adreno has to be extra special and uses the same binding index namespace for both samplers and SSBOs, so we have to be careful to make sure their indices don't collide
  
  // Sizes of structs in 4B words
  static constexpr size_t SECTOR_GPU_SIZE_WORDS = sizeof(SectorGPU) / sizeof(u32);   // floor_y, ceil_y, walls_offset, walls_count
  static constexpr size_t WALL_GPU_SIZE_WORDS   = sizeof(WallGPU)   / sizeof(u32);   // start.xy, end.xy, packed_normal, destination, matrix index, CPU padding
  static_assert(SECTOR_GPU_SIZE_WORDS == 4, "light.frag decodes sectors at stride 4 - remember to update the shader before changing this struct's size");
  static_assert(WALL_GPU_SIZE_WORDS   == 8, "light.frag decodes walls at stride 8 - remember to update the shader before changing this struct's size");

  static constexpr size_t TILE_WORDS   = 2;                                 // count, offset

  static constexpr u32    WALL_WORD_OFFSET = cast<u32>(MAX_SECTORS * SECTOR_GPU_SIZE_WORDS); // For simplicity don't try to save few kB and just put the wall structs at the pessimistic constant offset

  mutable SSBOBuffer<TextureGPU> m_textures_ssbo;
  // Tile data (`TILE_WORDS` per tile), then light indices from word `num_tiles * TILE_WORDS` (uniform shaders::light::LIGHT_INDEX_WORD_OFFSET).
  mutable SSBOBuffer<u32>        m_tile_light_ssbo;
  mutable SSBOBuffer<u32>        m_light_counter_ssbo;

  mutable SSBOBuffer<PointLightGPU> m_point_light_ssbo          { MAX_VISIBLE_POINT_LIGHTS  };
  mutable SSBOBuffer<u32>       m_sector_wall_ssbo              { (MAX_SECTORS * SECTOR_GPU_SIZE_WORDS) + (MAX_WALLS * WALL_GPU_SIZE_WORDS) };
  mutable SSBOBuffer<mat4>      m_matrices_inv_ssbo             { MAX_PORTALS + MAX_SECTORS };

  // CPU-side staging for the merged sector+wall SSBO; uploaded as whole words.
  mutable std::vector<SectorGPU> m_sector_staging;
  mutable std::vector<WallGPU>   m_wall_staging;

  // Inverse portal matrices live in m_matrices_inv_ssbo[0, MAX_PORTALS), inverse sector matrices (rebuilt every frame) in m_matrices_inv_ssbo[SECTOR_MATRICES_OFFSET, SECTOR_MATRICES_OFFSET + MAX_SECTORS).
  // note: They share one SSBO so that the lighting shader fits into GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES = 7 (1 color output + 6 SSBOs), which is what ANGLE reports on Direct3D feature level 11_0.
  static constexpr size_t SECTOR_MATRICES_OFFSET = MAX_PORTALS;

  mutable std::vector<mat4> m_sector_matrices_inv;
  mutable std::unordered_map<u64, size_t> m_light_gpu_data_indices;

  GLuint m_g_buffer            = 0;
  GLuint m_g_position          = 0;
  GLuint m_g_stitched_position = 0;
  GLuint m_g_normal            = 0;
  GLuint m_g_stitched_normal   = 0;
  GLuint m_g_albedo            = 0;
  GLuint m_g_sector            = 0;
  GLuint m_g_depth_stencil     = 0;

  GLuint m_lowres_framebuff    = 0;
  GLuint m_lowres_color        = 0;
  GLuint m_lowres_z_stencil    = 0;

  bool m_shadows = true;

  void destroy_renderbuffers(); // Destroys g-buffers and lowres renderbuffer
  void create_renderbuffers(ivec2 dims); // Creates g-buffers (always) and lowres renderbuffer (if resolution_scale != 1.0f)
  void recompute_projection(u32 width, u32 height, f32 fov);

  // Register a shader for hot-reload monitoring.
  void register_shader(ShaderProgramHandle& handle,
                       std::initializer_list<const char*> paths);

  // Check each registered shader's source files for modifications and
  // recompile any that have changed.  Called at the top of render().
  void check_shader_hot_reload() const;

  void do_geometry_pass(const CameraData& camera, const RenderGunProperties& gun) const;
  void do_light_culling_pass(const CameraData& camera) const;
  void do_lighting_pass(const vec3& view_position) const;

  void update_ssbos() const;

  void render_sectors(const CameraData& camera)  const;
  void render_entities(const CameraData& camera) const;
  void render_portals(const CameraData& camera) const;
  void render_gun(const CameraData& cam, const RenderGunProperties& gun) const;
  void render_sky_box(const CameraData& camera) const;

  #pragma region portals rendering
  void render_portal_to_stencil(const CameraData& camera, const Portal& portal, u8 recursion) const;
  void render_portal_to_color(const CameraData& camera, u8 recursion) const;
  void render_portal_to_depth(const CameraData& camera, const Portal& portal, bool depth_write, u8 recursion) const;

  void render_portal(const CameraData& camera, const Portal& portal, u8 recursion) const;
  #pragma endregion
};

}

