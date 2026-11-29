// Project Nuclidean Source File
#pragma once

#include <types.h>
#include <config.h>
#include <math/vector.h>
#include <math/utils.h>

#include <engine/core/engine_module.h>
#include <engine/core/engine_module_id.h>
#include <engine/graphics/resources/model.h>
#include <engine/map/map_types.h>            // SectorID

#include <SDL_video.h> // SDL_GLprofile

#include <game/game_types.h>
#include <cvars.h>

#include <vector>
#include <string>

struct SDL_Window;

namespace nc
{

struct VisibilityTree;
struct ModuleEvent;
struct Portal;

struct CameraData
{
  const vec3& position;
  const mat4& view;
  const mat4& projection;
  const VisibilityTree& vis_tree;
};

struct RenderGunProperties
{
  vec2        sway   = VEC2_ZERO;
  std::string sprite = "";
};

enum class RenderBackend {
  None,
  OpenGL,
  OpenGLES
};

class GraphicsSystem : public IEngineModule
{
public:
  static constexpr f32 WINDOW_WIDTH  = 1024.0f;
  static constexpr f32 WINDOW_HEIGHT = 576.0f;
  // TODO: MacSectors::query_visible don't work correctly with other aspect ratios
  static constexpr f32 ASPECT_RATIO  = 800.0f / 600.0f;
  static constexpr f32 FOV = 70.0f * (1.0f / 180.0f) * PI; // 70 degrees

  static EngineModuleId  get_module_id();
  static GraphicsSystem& get();

  GraphicsSystem();
  ~GraphicsSystem() override;

  GraphicsSystem(const GraphicsSystem&)            = delete;
  GraphicsSystem& operator=(const GraphicsSystem&) = delete;

  struct InitArgs
  {
    bool force_gles         = false;
    bool force_gpu_api_dlls = false;
  };

  bool init(const InitArgs& args);
  void on_event(ModuleEvent& event) override;

  // This returns the mesh handle. If the sector is dirty (was changed)
  // then it is recomputed.
  const MeshHandle& get_and_update_sector_mesh(SectorID sector);
  void              mark_sector_dirty(SectorID sector);
  void              update_sector_heights(SectorID sector);

  const ShaderProgramHandle& get_solid_material() const;

  vec2 get_window_size();

  SDL_Window* get_window();
  void set_shadows(bool shadows);

  // Turns vsync on or off. Multiplayer keeps vsync always off.
  void set_vsync_enabled(bool enabled);
  // Determine if vsync if enabled
  bool is_vsync_enabled() const { return m_vsync_enabled; }

  RenderBackend get_backend() const { return m_backend; }

private:
  void update(f32 delta_seconds);
  void render();
  void terminate();

  void query_visibility(VisibilityTree& out) const;
  void create_sector_meshes();
  struct GlLoadingInstructions;
  std::optional<std::string> try_create_opengl_context(const GlLoadingInstructions& instructions);

#if NC_DEBUG_DRAW
  void render_map_top_down(const VisibilityTree& visible);
  void draw_debug_window();
  void handle_sector_height_debug();
#endif

private:
  // Because we do not want to include the whole renderer with this header
  using RendererPtr = std::unique_ptr<class Renderer>;

  SDL_Window* m_window     = nullptr;
  void*       m_gl_context = nullptr;

  RendererPtr             m_renderer;
  std::vector<MeshHandle> m_sector_meshes;
  std::vector<bool>       m_dirty_sectors;
  RenderBackend           m_backend;
  bool                    m_vsync_enabled = false;

#if NC_DEBUG_DRAW
  using DebugRendererPtr = std::unique_ptr<class TopDownDebugRenderer>;
  DebugRendererPtr m_debug_renderer;
#endif

  u32 m_window_width  = cast<u32>(WINDOW_WIDTH);
  u32 m_window_height = cast<u32>(WINDOW_HEIGHT);
  f32 m_last_resolution_scale = CVars::resolution_scale; // Resolution scale used on last frame, stored just so we can detect the cvar's change
};

}
