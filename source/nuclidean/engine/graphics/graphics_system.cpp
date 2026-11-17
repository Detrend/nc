// Project Nuclidean Source File
#include <common.h>
#include <config.h>
#include <cvars.h>
#include <intersect.h>

#include <math/utils.h>
#include <math/lingebra.h>

#include <engine/core/engine.h>
#include <engine/core/engine_module_types.h>
#include <engine/core/module_event.h>

#include <engine/graphics/renderer.h>
#include <engine/graphics/camera.h>
#include <engine/graphics/debug/gizmo.h>
#include <engine/graphics/graphics_system.h>
#include <engine/graphics/entities/lights.h>
#include <engine/graphics/entities/sky_box.h>
#include <engine/graphics/resources/res_lifetime.h>
#include <engine/graphics/resources/texture.h>

#include <engine/map/map_system.h>
#include <engine/map/map_dynamics.h>

#include <engine/entity/entity_system.h>
#include <engine/entity/entity_type_definitions.h>

#include <engine/game/game_system.h>
#include <engine/game/game_helpers.h>
#include <engine/player/level_types.h>
#include <engine/player/player.h>

#include <engine/network/network_system.h>
#include <engine/ui/user_interface_system.h>

#include <memory.h>

#if NC_DEBUG_DRAW
// Only for turning off the input when the cvar tweaking window is displayed.
#include <engine/input/input_system.h>
#endif

#include <glad/glad.h>
#include <SDL2/include/SDL.h>

#if NC_IMGUI
#include <imgui/imgui.h>
#include <imgui/imgui_impl_opengl3.h>
#include <imgui/imgui_impl_sdl2.h>
#include <imgui/imgui_stdlib.h>
#include <imgui/implot.h>
#endif

#include <profiling.h>

#include <array>
#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <string>
#include <utility>
#include <format>
#include <numeric> // std::iota

#if NC_DEBUG_DRAW
#include <chrono>

// Only for "draw_export_menu"
#include <game/item_resources.h>
#include <fstream>

// Debug top-down renderer
#include <engine/graphics/debug/top_down_debug.h>

#endif
#include <stack_vector.h>

namespace nc::debug_helpers
{

//==============================================================================
#if NC_DEBUG_DRAW
static void display_fps_as_title(SDL_Window* window, const ivec2 render_res)
{
  const auto delta_time = get_engine().get_delta_time();
  const auto fps_number = 1.0f / delta_time;
  const auto title_str  = std::format
  (
    "Nuclidean Game. ({}x{}) FPS: {:.2f}, Dt: {:.2f}ms", render_res.x, render_res.y, fps_number, delta_time * 1000.0f
  );

  SDL_SetWindowTitle(window, title_str.c_str());
}
#endif

//==============================================================================
#if NC_DEBUG_DRAW
static void APIENTRY gl_debug_message(
  GLenum /*source*/, GLenum /*type*/, GLuint /*id*/, GLenum severity,
  GLsizei /*length*/, const GLchar* message, const void* /*userParam*/)
{
  s32 numeric_severity = 0;
  switch (severity)
  {
    case GL_DEBUG_SEVERITY_NOTIFICATION: numeric_severity = 0; break;
    case GL_DEBUG_SEVERITY_LOW:          numeric_severity = 1; break;
    case GL_DEBUG_SEVERITY_MEDIUM:       numeric_severity = 2; break;
    case GL_DEBUG_SEVERITY_HIGH:         numeric_severity = 3; break;
    default: nc_assert(false, "Unknown severity");             break;
  }

  if (numeric_severity < CVars::opengl_debug_severity)
  {
    return;
  }
    
  nc_log("GL Debug Message: '{0}'", message);
}

#endif

}

namespace nc
{

//==============================================================================
#if NC_IMGUI
static void imgui_start_frame()
{
  ImGui_ImplOpenGL3_NewFrame();
  ImGui_ImplSDL2_NewFrame();
  ImGui::NewFrame();
}
#endif

//==============================================================================
// Default ctor and dtor in .cpp instead of the .h as we would get a compile
// time error because the Renderer is not included in .h (but is in .cpp)
GraphicsSystem::GraphicsSystem()  = default;
GraphicsSystem::~GraphicsSystem() = default;

//==============================================================================
EngineModuleId GraphicsSystem::get_module_id()
{
  return EngineModule::graphics_system;
}

//==============================================================================
GraphicsSystem& GraphicsSystem::get()
{
  return get_engine().get_module<GraphicsSystem>();
}
//==============================================================================

struct GraphicsSystem::GlLoadingInstructions {
	SDL_GLprofile profile;
    RenderBackend result_backend;
    int requested_major;
	int requested_minor;
    int expected_major;
    int least_expected_minor;
};

static std::optional<std::pair<int, int>> check_gl_version(GLADloadproc load) {
    // Parsing logic copypasted from glad's find_coreGL() (which was allegedly inspired by @elmindreda https://github.com/elmindreda/greg/blob/master/templates/greg.c.in#L176 and https://github.com/glfw/glfw/blob/master/src/context.c#L36 )
    PFNGLGETSTRINGPROC getStringProc = reinterpret_cast<PFNGLGETSTRINGPROC>(load("glGetString"));
    if (getStringProc == nullptr) return std::nullopt;
    const GLubyte* const version_raw = getStringProc(GL_VERSION);
    if (version_raw == nullptr) return std::nullopt;

    const char* prefixes[] = {
        "OpenGL ES-CM ",
        "OpenGL ES-CL ",
        "OpenGL ES ",
        NULL
    };

    const char* version = reinterpret_cast<const char*>(version_raw);
    if (!version) return std::nullopt;

    for (int i = 0; prefixes[i]; i++) {
        const size_t length = strlen(prefixes[i]);
        if (strncmp(version, prefixes[i], length) == 0) {
            version += length;
            break;
        }
    }

    int major, minor;
#ifdef _MSC_VER
    sscanf_s(version, "%d.%d", &major, &minor);
#else
    sscanf(version, "%d.%d", &major, &minor);
#endif

	return std::make_pair(major, minor);
}

//==============================================================================
std::optional<std::string> GraphicsSystem::try_create_opengl_context(const GlLoadingInstructions& instructions)
{
  SDL_GL_ResetAttributes();
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, instructions.profile);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, instructions.requested_major);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, instructions.requested_minor);
  SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
#if defined(NC_OS_ANDROID)
  // And Android, we have to explicitly ask for the default framebuffer to be RGBA8
  SDL_GL_SetAttribute(SDL_GL_RED_SIZE,   8);
  SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
  SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE,  8);
  SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
  // Also asking for Debug context on Android never succeeds and can crash
#else
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);
#endif

  constexpr u32 SDL_WIN_FLAGS = SDL_WINDOW_OPENGL | SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI
#if !defined(NC_OS_ANDROID)
    | SDL_WINDOW_MAXIMIZED   // doesn't have defined behavior on Android or something like that
#endif
    ;
  constexpr cstr WINDOW_NAME = "N U C L I D E A N";
  constexpr auto WIN_POS = SDL_WINDOWPOS_UNDEFINED;

  nc_log("Creating SDL window with size {}x{} for context {}.{}", m_window_width, m_window_height, instructions.requested_major, instructions.requested_minor);
  // create window
  m_window = SDL_CreateWindow(
    WINDOW_NAME, 
    WIN_POS, 
    WIN_POS, 
    m_window_width,
    m_window_height,
    SDL_WIN_FLAGS
  );
  if (!m_window)
  {
    [[maybe_unused]] cstr error = SDL_GetError();
    return std::optional<std::string>(std::format("Error when creating window: {}", error));
  }
  nc_log("Created SDL window with size {}x{} for context {}.{}", m_window_width, m_window_height, instructions.requested_major, instructions.requested_minor);
  SDL_SetWindowResizable(m_window, get_engine().is_editor_mode() ? SDL_TRUE : SDL_FALSE);

  // create opengl context
  m_gl_context = SDL_GL_CreateContext(m_window);
  if (!m_gl_context)
  {
    [[maybe_unused]] cstr error = SDL_GetError();
    SDL_DestroyWindow(m_window);
    m_window = nullptr;
    return std::optional<std::string>(std::format("Error when creating GL_Context: {}", error));
  }
  auto [major, minor] = check_gl_version(SDL_GL_GetProcAddress).value_or(std::make_pair(0, 0));
  nc_log("Created SDL context {}.{} (requested: {}.{}, expected: {}.{})", major, minor, instructions.requested_major, instructions.requested_minor, instructions.expected_major, instructions.least_expected_minor);
  if(major != instructions.expected_major || minor < instructions.least_expected_minor)
  {
    SDL_GL_DeleteContext(m_gl_context);
    m_gl_context = nullptr;
    SDL_DestroyWindow(m_window);
    m_window = nullptr;
    return std::optional<std::string>(std::format("Error when creating GL_Context: Expected at least {}.{}, got {}.{}", instructions.expected_major, instructions.least_expected_minor, major, minor));
  }
  return std::nullopt;
}

//==============================================================================
static void log_gl_specs()
{
  GLint max_draw_buffers = 0, max_color_attachments = 0
      , max_fragment_shader_storage_blocks = 0
      , max_shader_storage_buffer_bindings = 0
      , max_texture_size = 0
      , max_combined_shader_output_resources = 0;
    ;
  glGetIntegerv(GL_MAX_DRAW_BUFFERS, &max_draw_buffers);
  glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS, &max_color_attachments);
  glGetIntegerv(GL_MAX_FRAGMENT_SHADER_STORAGE_BLOCKS, &max_fragment_shader_storage_blocks);
  glGetIntegerv(GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS, &max_shader_storage_buffer_bindings);
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_texture_size);
  // Fragment outputs + SSBOs + images used by one program must fit into this (ANGLE on D3D11 FL 11_0 reports only 7).
  glGetIntegerv(GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES, &max_combined_shader_output_resources);

  nc_log("OpenGL specs...\n\tMax draw buffers: {}\n\tMax color attachments: {}"
    "\n\tMax fragment shader storage blocks: {}\n\tMax shader storage buffer bindings: {}\n\tMax texture size: {}"
    "\n\tMax combined shader output resources: {}",
      max_draw_buffers, max_color_attachments, max_fragment_shader_storage_blocks, max_shader_storage_buffer_bindings,
      max_texture_size, max_combined_shader_output_resources
  );
  nc_log("GL_VERSION: {}", reinterpret_cast<const char*>(glGetString(GL_VERSION)));
  nc_log("GL_RENDERER: {}", reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
  nc_log("GLSL: {}", reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION)));
  GLint num_extensions;
  glGetIntegerv(GL_NUM_EXTENSIONS, &num_extensions);
  ScratchScoped<scratch_string> extensions;
  for (GLint t = 0; t < num_extensions; ++t) {
    const char* const extension = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, t));
    if(! extensions->empty())extensions->append(", ");
    extensions->append(extension);
  }
  nc_log("\nGL Extensions: [{}]\n\n", extensions.value);
}

//==============================================================================
bool GraphicsSystem::init(const InitArgs& args)
{
  if (args.force_gpu_api_dlls)
  {
    // Make SDL create OpenGL (ES) contexts through the .dlls next to the executable (e.g. libEGL.dll / libGLESv2.dll 
    // Used to force using ANGLE (which on Windows translates to Direct3D 11) instead of the native driver's GL.
    SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1");
  }

#if defined(NC_OS_ANDROID)
  // Fingers get synthesized into mouse events, which is how ImGui menus respond
  // to touch without patching imgui_impl_sdl2.cpp (its platform whitelist is
  // irrelevant here - it guards SDL_HAS_CAPTURE_AND_GLOBAL_MOUSE, off on Android).
  SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "1");
  // Pauses the app thread while the activity is backgrounded, instead of letting the frame loop run against a dead GL context.
  SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE, "1");
#endif

  NC_TODO("Log out an error when the graphics system initialization fails");
  NC_TODO("Terminate the already set-up SDL stuff on failed initialization.");

  // init SDL
  constexpr auto SDL_INIT_FLAGS = SDL_INIT_VIDEO | SDL_INIT_EVENTS
#if defined(NC_OS_ANDROID)
    | SDL_INIT_AUDIO   // SDL_mixer's Mix_OpenAudioDevice needs the audio subsystem
#endif
    ;

  if (SDL_Init(SDL_INIT_FLAGS) < 0)
  {
    // failed to init SDL, see what's the issue
    [[maybe_unused]] cstr error = SDL_GetError();
    nc_crit("Error when initializing SDL: {}", error);
    return false;
  }


  StackVector<GlLoadingInstructions, 4> configs;
#if defined(NC_OS_ANDROID)
  // Just ask outright for GL ES 3.1. Creating and destroying the window multiple times is problematic on Android.
  configs.emplace_back(GlLoadingInstructions{ .profile = SDL_GL_CONTEXT_PROFILE_ES, .result_backend = RenderBackend::OpenGLES, .requested_major = 3, .requested_minor = 1, .expected_major = 3, .least_expected_minor = 1 });
#else
  if(! args.force_gles) { // Skip if forcing OpenGL ES
      // Desktop OpenGL 4.3 - our main renderer backend
      configs.emplace_back(GlLoadingInstructions{ .profile = SDL_GL_CONTEXT_PROFILE_CORE, .result_backend = RenderBackend::OpenGL, .requested_major = 4, .requested_minor = 3, .expected_major = 4, .least_expected_minor = 3 });
  }
  // For some reason on RPi5, if we asked directly for 3.1, we would get segfault when creating the window, but we safely get 3.1 by asking for 3.0.
  configs.emplace_back(GlLoadingInstructions{ .profile = SDL_GL_CONTEXT_PROFILE_ES, .result_backend = RenderBackend::OpenGLES, .requested_major = 3, .requested_minor = 0, .expected_major = 3, .least_expected_minor = 1 });
  // When not on RPi, ask first for 3.2 because why not (usually I'm curious to learn if the HW being used supports it xD)
  configs.emplace_back(GlLoadingInstructions{ .profile = SDL_GL_CONTEXT_PROFILE_ES, .result_backend = RenderBackend::OpenGLES, .requested_major = 3, .requested_minor = 2, .expected_major = 3, .least_expected_minor = 1 });
  // Finally ask directly for GL ES 3.1
  configs.emplace_back(GlLoadingInstructions{ .profile = SDL_GL_CONTEXT_PROFILE_ES, .result_backend = RenderBackend::OpenGLES, .requested_major = 3, .requested_minor = 1, .expected_major = 3, .least_expected_minor = 1 });
#endif

  m_backend = RenderBackend::None;
  std::optional<std::string> last_error;
  for (const auto& config : configs) {
	  auto err = try_create_opengl_context(config);
      last_error = err;
      if (err) {
          continue;
      }
      else {
          m_backend = config.result_backend;
		  break;
      }
  }
  if(m_backend == RenderBackend::None)
  {
    nc_crit("Failed to create OpenGL context: {}", last_error.value_or("Unknown error"));
    return false;
  }

  

  // init opengl bindings
  int glad_result = 0;
  switch(m_backend)
  {
    case RenderBackend::OpenGLES: 
      glad_result = gladLoadGLES2Loader(SDL_GL_GetProcAddress);
      // add fallback implementation for an OpenGL-only function that we rely on to ease the burden on users
      glDepthRange = [](GLdouble n, GLdouble f) -> void { return glDepthRangef(static_cast<GLfloat>(n), static_cast<GLfloat>(f)); };
      break;
    case RenderBackend::OpenGL:   
      glad_result = gladLoadGLLoader(SDL_GL_GetProcAddress);
      break;
    default:
      nc_assert(false, "GLAD - Unknown render backend"); break;
  }
  if (!glad_result)
  {
    nc_crit("GL loader failed!");
    return false;
  }

  log_gl_specs();

#if NC_DEBUG_DRAW
  if(m_backend == RenderBackend::OpenGL)
  {
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    glDebugMessageCallback(&debug_helpers::gl_debug_message, nullptr);
  }
#endif

  glEnable(GL_DEPTH_TEST);
  glEnable(GL_CULL_FACE);

#if defined(NC_OS_ANDROID)
  // Use VSync on Android to not drain the battery.
  SDL_GL_SetSwapInterval(1);
#else
  // disable vsync and unlock fps
  SDL_GL_SetSwapInterval(0);
#endif

  MeshManager::get().init();
  TextureManager::get().load_directory(ResLifetime::Game, "content/textures");

  // init imgui
#if NC_IMGUI
  ImGui::CreateContext();
  ImPlot::CreateContext();

  ImGui_ImplSDL2_InitForOpenGL(m_window, m_gl_context);
  ImGui_ImplOpenGL3_Init(
    (m_backend == RenderBackend::OpenGLES)
      ? "#version 300 es"
      : "#version 430 core"
  );

  imgui_start_frame();
#endif

  return true;
}

//==============================================================================
void GraphicsSystem::on_event(ModuleEvent& event)
{
  switch (event.type)
  {
    case ModuleEventType::post_init:
    {
      m_renderer = std::make_unique<Renderer>(m_window_width, m_window_height);

#if NC_DEBUG_DRAW
      m_debug_renderer = std::make_unique<TopDownDebugRenderer>(m_window_width, m_window_height);
#endif
    }
    break;

    case ModuleEventType::game_update:
    {
      this->update(event.update.dt);
    }
    break;

    case ModuleEventType::after_map_rebuild:
    {
      create_sector_meshes();
    }
    break;

    case ModuleEventType::render:
    {
      this->render();
    }
    break;

    case ModuleEventType::terminate:
    {
      this->terminate();
    }
    break;
  }
}

//==============================================================================
void GraphicsSystem::terminate()
{
#if NC_IMGUI
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplSDL2_Shutdown();
  ImPlot::DestroyContext();
  ImGui::DestroyContext();
#endif

  MeshManager::get().unload(ResLifetime::Game);

  m_renderer.reset();
#if NC_DEBUG_DRAW
  m_debug_renderer.reset();
#endif

  SDL_GL_DeleteContext(m_gl_context);
  m_gl_context = nullptr;

  SDL_DestroyWindow(m_window);
  m_window = nullptr;
}

//==============================================================================
void GraphicsSystem::query_visibility(VisibilityTree& tree) const
{
  constexpr u8 DEFAULT_RECURSION_DEPTH = 64;

  nc_assert(tree.sectors.empty());

  const auto& map = get_engine().get_map();

  const Camera* camera = Camera::get();
  if (!camera)
    return;

  const vec3 pos = camera->get_position();
  const vec3 dir = camera->get_forward();

  f32 aspect = cast<f32>(m_window_width) / m_window_height;

  const f32 horizontal_fov = 2.0f * atan(tan(FOV / 2.0f) * aspect);
  const f32 vertical_fov   = FOV;
  map.query_visible
  (
    pos, dir, horizontal_fov, vertical_fov, tree, DEFAULT_RECURSION_DEPTH
  );
}

//==============================================================================
const MeshHandle& GraphicsSystem::get_and_update_sector_mesh(SectorID sid)
{
  nc_assert(sid < m_sector_meshes.size());

  if (m_dirty_sectors[sid])
  {
    std::vector<f32> vertices;
    GameSystem::get().get_map().sector_to_vertices(sid, vertices);

    MeshManager::get().recreate_sector
    (
      m_sector_meshes[sid], vertices.data(), cast<u32>(vertices.size())
    );

    m_dirty_sectors[sid] = false;
  }

  return m_sector_meshes[sid];
}

//==============================================================================
void GraphicsSystem::mark_sector_dirty(SectorID sid)
{
  nc_assert(sid < m_dirty_sectors.size());
  m_dirty_sectors[sid] = true;
}

//==============================================================================
void GraphicsSystem::update_sector_heights(SectorID sector)
{
  m_renderer->update_sector_heights(sector);
}

//==============================================================================
const ShaderProgramHandle& GraphicsSystem::get_solid_material() const
{
  return m_renderer->get_solid_material();
}

//==============================================================================
void GraphicsSystem::update([[maybe_unused]]f32 delta_seconds)
{
#if NC_DEBUG_DRAW
  GizmoManager::get().update_ttls(delta_seconds);
#endif
}

//==============================================================================
static void grab_render_gun_props(RenderGunProperties& props)
{
  const Player* player = GameHelpers::get().get_player();

  if (player)
  {
    player->get_gun_props(props);
  }
  else
  {
    props.sprite = "";
    props.sway   = VEC2_ZERO;
  }
}

//==============================================================================
void GraphicsSystem::render()
{
  NC_SCOPE_PROFILER(Render)
  NC_SCOPE_COUNTER(render)

  int width = 0, height = 0;
  SDL_GL_GetDrawableSize(m_window, &width, &height);

  nc_assert(width >= 0 && height >= 0, "WTF?");

  u32 u_width  = cast<u32>(width);
  u32 u_height = cast<u32>(height);

  if (u_width != m_window_width || u_height != m_window_height || m_last_resolution_scale != CVars::resolution_scale)
  {
    m_window_width  = u_width;
    m_window_height = u_height;
    m_last_resolution_scale = CVars::resolution_scale;
    m_renderer->on_window_resized(m_window_width, m_window_height);
#if NC_DEBUG_DRAW
    m_debug_renderer->on_window_resized(m_window_width, m_window_height);
#endif
  }

#if NC_DEBUG_DRAW
  // Note that this call can take up to 200 microseconds
  debug_helpers::display_fps_as_title(m_window, m_renderer->get_render_size());
#endif

  glViewport(0, 0, width, height);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);

#if NC_DEBUG_DRAW
  // Do not forward inputs to the player if the cvar window is visible.
  InputSystem::get().lock_player_input
  (
    InputLockLayers::cvars, CVars::display_debug_window
  );

  if (CVars::display_debug_window)
  {
    draw_debug_window();
  }

  handle_sector_height_debug();
#endif

  VisibilityTree visible_sectors;
  query_visibility(visible_sectors);

  RenderGunProperties gun_props;
  grab_render_gun_props(gun_props);

#if NC_DEBUG_DRAW
  if (CVars::enable_top_down_debug)
  {
    // Top down rendering for easier debugging
    m_debug_renderer->render(visible_sectors);
  }
  else
#endif
  {
    m_renderer->render(visible_sectors, gun_props);

    get_engine().get_module<UserInterfaceSystem>().draw();
  }

#if NC_IMGUI
  ImGui::Render();
  ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
  imgui_start_frame(); // start a new frame just after rendering the old one
#endif

#if NC_DEBUG_DRAW
  m_debug_renderer->post_render();
#endif

  SDL_GL_SwapWindow(m_window);
}

//==============================================================================
#if NC_DEBUG_DRAW
static void draw_cvar_type_and_input(f32* flt, const CVarRange& range)
{
  ImGui::TableNextColumn();
  ImGui::Text("f32");

  ImGui::TableNextColumn();
  ImGui::PushID(flt);
  ImGui::SliderFloat("", flt, range.min, range.max);
  ImGui::PopID();
}

//==============================================================================
static void draw_cvar_type_and_input(s32* num, const CVarRange& rn)
{
  ImGui::TableNextColumn();
  ImGui::Text("s32");

  ImGui::TableNextColumn();
  ImGui::PushID(num);
  ImGui::SliderInt("", num, cast<s32>(rn.min), cast<s32>(rn.max));
  ImGui::PopID();
}

//==============================================================================
static void draw_cvar_type_and_input(std::string* str, const CVarRange&)
{
  ImGui::TableNextColumn();
  ImGui::Text("string");

  ImGui::TableNextColumn();
  ImGui::PushID(str);
  ImGui::InputText("", str);
  ImGui::PopID();
}

//==============================================================================
static void draw_cvar_type_and_input(bool* bl, const CVarRange&)
{
  ImGui::TableNextColumn();
  ImGui::Text("bool");

  ImGui::TableNextColumn();
  ImGui::PushID(bl);
  ImGui::Checkbox("", bl);
  ImGui::PopID();
}

//==============================================================================
static void draw_cvar_row(const std::string& name, const CVar& cvar)
{
  ImGui::TableNextColumn();
  ImGui::Text("%s", name.c_str());
  ImGui::SetItemTooltip("%s", cvar.desc);

  auto& range_list = CVars::get_cvar_ranges();
  auto  it = range_list.find(CVarName(name));

  const auto& range = it != range_list.end() ? it->second : CVars::DEFAULT_RANGE;

  std::visit([&](auto&& t) { draw_cvar_type_and_input(t, range); }, cvar.ptr);
}

//==============================================================================
static void draw_cvar_bar()
{
  auto& cvar_list = CVars::get_cvar_list();

  // First build up the categories
  using CVarPair    = std::pair<std::string, CVar>;
  using CategoryMap = std::map<std::string, std::vector<CVarPair>>;

  CategoryMap cvar_categories;
  for (const auto& [name_token, cvar] : cvar_list)
  {
    auto name = name_token.to_string();
    // find the first "." in the name and decide it's category based on that
    if (u64 idx = name.find('.'); idx != std::string::npos && idx >= 1)
    {
      std::string category_name = std::string{name.begin(), name.begin() + idx - 1};
      std::string stripped_name = std::string{name.begin() + idx + 1, name.end()};
      cvar_categories[category_name].push_back({stripped_name, cvar});
    }
    else
    {
      // "default" category for cvars without one
      cvar_categories["default"].push_back({name, cvar});
    }
  }

  // And now render all the categories as items in the list..
  // Only one of them will actually render all of the cvars inside
  if (ImGui::BeginTabBar("CVar Types"))
  {
    for (const auto& [category, list] : cvar_categories)
    {
      if (ImGui::BeginTabItem(category.c_str()))
      {
        if (ImGui::BeginTable("Cvar List", 3, ImGuiTableFlags_Borders))
        {
          ImGui::TableSetupColumn("Name");
          ImGui::TableSetupColumn("Type");
          ImGui::TableSetupColumn("Value");
          ImGui::TableHeadersRow();

          for (const auto& [name, cvar] : list)
          {
            ImGui::TableNextRow();
            draw_cvar_row(name, cvar);
          }

          ImGui::EndTable();
        }

        ImGui::EndTabItem();
      }
    }

    ImGui::EndTabBar();
  }

}

//==============================================================================
static void draw_keybinds_bar()
{
  constexpr auto KEYBINDS = std::array
  {
    std::pair{"~",   "Show/Hide Debug Window"},
    std::pair{"ESC", "Enable/Disable Cursor And Player Inputs"},
    std::pair{"F1",  "Cycle Between Time Speed 0 and 1"},
    std::pair{"F4",  "Top Down Debug"},
  };

  if (ImGui::BeginTable("Keybindings", 2, ImGuiTableFlags_Borders))
  {
    ImGui::TableSetupColumn("Keybind");
    ImGui::TableSetupColumn("Action");

    ImGui::TableHeadersRow();

    for (const auto& [key, action] : KEYBINDS)
    {
      ImGui::TableNextRow();

      ImGui::TableNextColumn();
      ImGui::TextUnformatted(key);

      ImGui::TableNextColumn();
      ImGui::TextUnformatted(action);
    }

    ImGui::EndTable();
  }
}

//==============================================================================
static void draw_level_selection()
{
  auto& game = GameSystem::get();

  const auto  curr_lvl = game.get_level_name();

  bool already_selected = false;

  ImGui::Text("Current Level: %s", curr_lvl.to_cstring().data());
  ImGui::Separator();

  if (ImGui::Button("Next Level"))
  {
    game.request_play_level(Levels::LEVEL_2);
    already_selected = true;
  }

  ImGui::Separator();

  for(const auto &id : LevelsDB)
  {
    if (ImGui::Button(id.to_cstring().data()) && !already_selected)
    {
      game.request_play_level(id);
      already_selected = true;
    }
  }
}

//==============================================================================
static void export_pickups(cstr file_path)
{
  // open the file
  std::ofstream output(file_path);
  if (!output.is_open())
  {
    nc_warn("Could not export pickups to file \"{}\"", file_path);
    return;
  }

  for (u64 i = 0; i < PickupTypes::count; ++i)
  {
    output << PICKUP_NAMES[i] << '\n';
  }

  output.close();
}

//==============================================================================
static void draw_export_menu()
{
  if (ImGui::Button("Export Pickups"))
  {
    export_pickups("nc_pickups_export.txt");
  }
}

//==============================================================================
#if NC_PROFILING
enum class MainPlotType
{
  delta_time = 0,
  num_calls,
};

//==============================================================================
template<MainPlotType TYPE>
static void draw_main_plot()
{
  constexpr ImPlotFlags PLOT_FLAGS
    = ImPlotFlags_NoMouseText
    | ImPlotFlags_NoBoxSelect
    | ImPlotFlags_NoInputs;

  constexpr ImPlotAxisFlags FLAGS_X
    = ImPlotAxisFlags_NoTickLabels
    | ImPlotAxisFlags_NoTickMarks
    | ImPlotAxisFlags_NoGridLines
    | ImPlotAxisFlags_AutoFit;

  constexpr ImPlotAxisFlags FLAGS_Y
    = ImPlotAxisFlags_AutoFit;

  static std::array<f32, Profiler::MAX_SAMPLES> XS_F32 = []()
  {
    std::array<f32, Profiler::MAX_SAMPLES> data;
    std::iota(data.begin(), data.end(), 0.0f);
    return data;
  }();

  static std::array<u32, Profiler::MAX_SAMPLES> XS_U32 = []()
  {
    std::array<u32, Profiler::MAX_SAMPLES> data;
    std::iota(data.begin(), data.end(), 0_u32);
    return data;
  }();

  constexpr cstr NAMES[2] = {"Delta Time Plot", "Number Of Calls Plot"};

  const auto& samples = Profiler::get().get_profiling_data_for_all_scopes();

  if (ImPlot::BeginPlot(NAMES[cast<int>(TYPE)], ImVec2(-1,300), PLOT_FLAGS))
  {
    ImPlot::SetupAxes(nullptr, nullptr, FLAGS_X, FLAGS_Y);

    // Makes the shaded part of the plot transparent
    ImPlot::PushStyleVar(ImPlotStyleVar_FillAlpha, 0.25f);

    // Then render them
    for (const auto&[name, data] : samples)
    {
      // Shaded part
      if constexpr (TYPE == MainPlotType::delta_time)
      {
        ImPlot::PlotShaded
        (
          name.c_str(), XS_F32.data(), data.delta_time.data(),
          cast<int>(XS_F32.size()), -INFINITY, 0
        );
      }
      else
      {
        ImPlot::PlotShaded
        (
          name.c_str(), XS_U32.data(), data.num_calls.data(),
          cast<int>(XS_U32.size()), -INFINITY, 0
        );
      }
    }

    // Plot the current position in the frame
    u64 idx = get_engine().get_frame_idx() & (Profiler::MAX_SAMPLES - 1);

    if constexpr (TYPE == MainPlotType::delta_time)
    {
      f32 ver_line_x = cast<f32>(idx);
      ImPlot::PlotInfLines("##InfLine", &ver_line_x, 1);
    }
    else
    {
      ImU64 plot_idx = static_cast<ImU64>(idx);
      ImPlot::PlotInfLines("##InfLine", &plot_idx, 1);
    }

    ImPlot::EndPlot();
  }
}

//==============================================================================
static void draw_profiling()
{
  NC_SCOPE_PROFILER(DrawProfiler)

  static bool draw_delta_time = false;
  static bool draw_num_calls  = false;
  
  ImGui::Checkbox("Plot Delta Time", &draw_delta_time);
  ImGui::SameLine();
  ImGui::Checkbox("Plot Num Calls", &draw_num_calls);
  ImGui::Separator();

  if (draw_delta_time)
  {
    draw_main_plot<MainPlotType::delta_time>();
  }

  if (draw_num_calls)
  {
    draw_main_plot<MainPlotType::num_calls>();
  }
}
#endif

//==============================================================================
void GraphicsSystem::handle_sector_height_debug()
{
  if (CVars::sector_height_debug)
  {
    MapSectors& map = const_cast<MapSectors&>(GameSystem::get().get_map());

    if (ImGui::Begin("Runtime map changes debug"))
    {
      static int modify = -1;
      ImGui::DragInt("Sector to modify", &modify, 1.0f, -1, cast<int>(map.sectors.size()) - 1);

      if (modify != -1)
      {
        ImGui::Text("Selected sector %d", modify);
        SectorDynData& sdd = map.sectors_dynamic[modify];

        bool changed = false;

        changed |= ImGui::DragFloat("Floor height", &sdd.floor_height, 0.01f, 0.0f, 100.0f);
        changed |= ImGui::DragFloat("Ceil height",  &sdd.ceil_height,  0.01f, 0.0f, 100.0f);
        sdd.ceil_height = max(sdd.floor_height + 0.1f, sdd.ceil_height);

        if (changed)
        {
          SectorID sid = cast<SectorID>(modify);
          GraphicsSystem::get().mark_sector_dirty(sid);

          map.for_each_portal_of_sector(sid, [&](WallID wall)
          {
            SectorID neighbor = map.walls[wall].portal_sector_id;
            nc_assert(map.is_valid_sector_id(neighbor));
            GraphicsSystem::get().mark_sector_dirty(neighbor);
          });
        }
      }
    }

    ImGui::End();

    MapDynamics& dynamics = GameSystem::get().get_map_dynamics();
    std::vector<s16> activator_values(dynamics.activators.size());
    dynamics.evaluate_activators(activator_values);

    for (u64 idx = 0; idx < activator_values.size(); ++idx)
    {
      int value  = cast<int>(activator_values[idx]);
      int thresh = cast<int>(dynamics.activators[idx].threshold);
      int scount = cast<int>(dynamics.activators[idx].affected_sectors.size());

      ImGui::PushID(cast<int>(idx));
      ImGui::Text("Value/Threshold/SectorCNT: %d/%d/%d", value, thresh, scount);
      ImGui::PopID();
    }
  }
}

//==============================================================================
void GraphicsSystem::draw_debug_window()
{
  if (CVars::display_imgui_demo)
  {
    ImGui::ShowDemoWindow(&CVars::display_imgui_demo);
    ImPlot::ShowDemoWindow(&CVars::display_imgui_demo);
  }

  if (ImGui::Begin("Debug Window", &CVars::display_debug_window))
  {
    if (ImGui::BeginTabBar("Tab Bar"))
    {
      if (ImGui::BeginTabItem("CVars"))
      {
        draw_cvar_bar();
        ImGui::EndTabItem();
      }

      if (ImGui::BeginTabItem("Keybinds"))
      {
        draw_keybinds_bar();
        ImGui::EndTabItem();
      }

      if (ImGui::BeginTabItem("Levels"))
      {
        draw_level_selection();
        ImGui::EndTabItem();
      }

      if (ImGui::BeginTabItem("Saves"))
      {
        //draw_saves_menu();
        ImGui::EndTabItem();
      }

      if (ImGui::BeginTabItem("Export"))
      {
        draw_export_menu();
        ImGui::EndTabItem();
      }

#if NC_PROFILING
      if (ImGui::BeginTabItem("Profiling"))
      {
        draw_profiling();
        ImGui::EndTabItem();
      }
#endif

      ImGui::EndTabBar();
    }
  }
  ImGui::End();
}
#endif

//==============================================================================
void GraphicsSystem::create_sector_meshes()
{
  const MapSectors& map          = GameSystem::get().get_map();
  MeshManager&      mesh_manager = MeshManager::get();
  std::vector<f32>  vertices;

  m_sector_meshes.clear();
  m_dirty_sectors.clear();
  m_sector_meshes.reserve(map.sectors.size());
  m_dirty_sectors.resize(map.sectors.size(), false);

  for (SectorID sector_id = 0; sector_id < map.sectors.size(); ++sector_id)
  {
    vertices.clear();
    map.sector_to_vertices(sector_id, vertices);

    const auto mesh = mesh_manager.create_sector
    (
      ResLifetime::Level,
      vertices.data(),
      cast<u32>(vertices.size())
    );
    m_sector_meshes.push_back(mesh);
  }

  m_renderer->update_sector_ssbos();
}

//==============================================================================
vec2 GraphicsSystem::get_window_size()
{
  return vec2(m_window_width, m_window_height);
}

//==============================================================================
SDL_Window* GraphicsSystem::get_window()
{
  return m_window;
}
//==============================================================================
void GraphicsSystem::set_shadows(bool shadows)
{
  m_renderer->set_shadows(shadows);
}

//==============================================================================
void GraphicsSystem::set_vsync_enabled(bool enabled)
{
  const bool enable = enabled && !NetworkSystem::get().is_multiplayer();
  if (SDL_GL_SetSwapInterval(enable ? 1 : 0) != 0)
  {
    nc_warn("Failed to {} vsync: {}", enable ? "enable" : "disable", SDL_GetError());
    return;
  }
  m_vsync_enabled = enable;
}

}
