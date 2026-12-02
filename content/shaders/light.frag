
#define TILE_SIZE_X 16
#define TILE_SIZE_Y 16

#define LIGHT_BANDS 48
// #define DO_SHADOWS
// #define PIXEL_DEBUG

struct DirLight
{
  vec3  color;
  float intensity;
  vec3  direction;
};

struct PointLight
{
    vec3  position;
    float intensity;
    vec3  stitched_position;
    float radius;
    vec3  color;
    float falloff;
    uint  sector_id;
};

struct TileData
{
  uint count;
  uint offset;
};

struct SectorData
{
  float floor_y;
  float ceil_y;
  uint  walls_offset;
  uint  walls_count;
};

struct WallData
{
  vec2 start;
  vec2 end;
  uint packed_normal;
  uint destination;
  uint portal_matrix_index;
};

in vec2 uv;

out vec4 out_color;

layout(binding = 0) uniform sampler2D  g_position;
layout(binding = 1) uniform sampler2D  g_stitched_position;
layout(binding = 2) uniform sampler2D  g_normal;
layout(binding = 3) uniform sampler2D  g_stitched_normal;
layout(binding = 4) uniform sampler2D  g_albedo;
layout(binding = 5) highp uniform usampler2D g_sector;

layout(location = 0) uniform vec3  view_position;
layout(location = 1) uniform uint  num_tiles_x;
layout(location = 2) uniform float ambient_strength;
layout(location = 3) uniform uint  num_sectors;
layout(location = 4) uniform uint  num_walls;
layout(location = 5) uniform bool  do_shadows;
layout(location = 6) uniform uint  sector_matrices_offset; // index of the first sector matrix in matrices_inv
layout(location = 7) uniform uint  light_index_word_offset;  // Must match the uniform of the same name in light_culling.comp 
layout(location = 8) uniform uint  wall_word_offset;        // first word of the wall region in sector_wall_raw


// Multiple logical buffers are merged into only 4 SSBOs so that we fit in these limits:
//  - max 7 combined output resources (SSBOs + output textures) - imposed by D3D11 feature level 11_0 via ANGLE
//  - max 4 SSBOs - minimum guaranteed by OpenGL ES and Adreno GPUs (even the really highend ones) on Android actually don't give us any more than that
//  - also Adreno has to be extra special and uses the same binding index namespace for both samplers and SSBOs, so we have to be careful to make sure their indices don't collide

layout(std430, binding = 8) readonly buffer point_light_buffer     { PointLight point_lights[];     };
// Raw buffer shared for tiles and light indices (both of these get written by the culling compute shader), light indices start at `light_index_word_offset`
layout(std430, binding = 9) readonly buffer tile_light_index_buffer { uint tile_light_raw[]; };        // [tile*2] count, offset ... then indices from light_index_word_offset
// Raw buffer shared for sector and wall structs (both of these get written from CPU), walls start at `wall_word_offset`
layout(std430, binding = 10) readonly buffer sector_wall_buffer      { uint sector_wall_raw[]; };       // [sector*4] ... then walls from wall_word_offset, 8 words per wall
// Portal matrices first, sector matrices from sector_matrices_offset (one buffer to stay within both the limit of 7 combined output resources on D3D11 FL 11_0 via ANGLE and limit of 4 SSBOs that's imposed on us by Android's OpenGL ES).
layout(std430, binding = 11) readonly buffer matrices_buffer        { mat4       matrices_inv[];     };

// ANGLE is dumb and doesn't let us load a whole struct from an SSBO directly, so we have to load field by field xD
PointLight load_point_light(uint i)
{
  PointLight l;
  l.position          = point_lights[i].position;
  l.intensity         = point_lights[i].intensity;
  l.stitched_position = point_lights[i].stitched_position;
  l.radius            = point_lights[i].radius;
  l.color             = point_lights[i].color;
  l.falloff           = point_lights[i].falloff;
  l.sector_id         = point_lights[i].sector_id;
  return l;
}

TileData load_tile_data(uint i)
{
  uint base = i * 2u;   // not `const`: GLES only allows constant-expression initializers
  TileData t;
  t.count  = tile_light_raw[base];
  t.offset = tile_light_raw[base + 1u];
  return t;
}

uint load_light_index(uint i)
{
  return tile_light_raw[light_index_word_offset + i];
}

SectorData load_sector(uint i)
{
  // SectorGPU is uploaded as 4 words: floor_y, ceil_y, walls_offset, walls_count.
  uint base = i * 4u;
  SectorData s;
  s.floor_y      = uintBitsToFloat(sector_wall_raw[base]);
  s.ceil_y       = uintBitsToFloat(sector_wall_raw[base + 1u]);
  s.walls_offset = sector_wall_raw[base + 2u];
  s.walls_count  = sector_wall_raw[base + 3u];
  return s;
}

WallData load_wall(uint i)
{
  // WallGPU is uploaded as 8 words: start.xy, end.xy, packed_normal,
  // destination, portal_matrix_index, plus a trailing word that exists because
  // the struct rounds up to vec2's 8-byte alignment. The stride has to match
  // sizeof(WallGPU) / 4, which is what the engine uploads at (WALL_WORDS).
  uint base = wall_word_offset + i * 8u;
  WallData w;
  w.start               = vec2(uintBitsToFloat(sector_wall_raw[base]),     uintBitsToFloat(sector_wall_raw[base + 1u]));
  w.end                 = vec2(uintBitsToFloat(sector_wall_raw[base + 2u]), uintBitsToFloat(sector_wall_raw[base + 3u]));
  w.packed_normal       = sector_wall_raw[base + 4u];
  w.destination         = sector_wall_raw[base + 5u];
  w.portal_matrix_index = sector_wall_raw[base + 6u];
  return w;
}


bool out_of_range_sectors = false;
bool out_of_range_walls = false;
bool invalid_wall_id = false;
bool max_hops_reached = false;
bool debug_pixel = false;

float cross2(vec2 a, vec2 b)
{
  return a.x * b.y - a.y * b.x;
}

// check intersection between top-down shadow ray and "wall ray"
// return t which tells at which point intersersection occurs
// if no intersection, returns -1.0f
float get_intersection_t(vec2 ray_origin, vec2 ray_direction, vec2 wall_p0, vec2 wall_p1)
{
  vec2 wall_origin = wall_p0;
  float wall_length = distance(wall_p1, wall_p0);
  vec2 wall_direction = normalize(wall_p1 - wall_p0);

  float denominator = cross2(ray_direction, wall_direction);

  // rays are parallel
  if (abs(denominator) < 0.001f)
    return -1.0f;

  vec2 diff = wall_origin - ray_origin;
  float inv_denominator = 1.0f / denominator;

  float ray_t  = cross2(diff, wall_direction) * inv_denominator;
  float wall_t = cross2(diff, ray_direction ) * inv_denominator;

  // intersection occurs outside of this wall segment
  if (wall_t < 0.0f || wall_t > wall_length + 0.0f)
    return -1.0f;

  return ray_t;
}

bool is_in_shadow(vec3 position, vec3 stitched_position, uint start_sector_id, uint start_matrix_id, PointLight light)
{
  const uint INVALID_WALL_ID = 65535u;
  const uint MAX_LIGHT_TRAVERSE_SECTORS = 32u;

  vec3 ray_stitched_origin = stitched_position;
  vec3 ray_origin = position;
  vec3 ray_stitched_direction = normalize(light.stitched_position - stitched_position);
  mat4 stitched_to_local = matrices_inv[sector_matrices_offset + start_matrix_id];
  vec3 ray_direction = mat3(stitched_to_local) * ray_stitched_direction;
  
  uint current_sector_id = start_sector_id;
  float ray_t = -0.001f;

  for (uint hop = 0u; hop < MAX_LIGHT_TRAVERSE_SECTORS; ++hop)
  {
    SectorData sector = load_sector(current_sector_id);
    uint wall_index = INVALID_WALL_ID;

    if (current_sector_id == light.sector_id)
    {
      vec3 light_local = (stitched_to_local * vec4(light.stitched_position, 1.0)).xyz;
      vec3 diff = light_local - light.position;
      if (dot(diff, diff) > 0.01)
        return true;

      //float ray_hit_y = ray_origin.y + ray_t * ray_direction.y;
      //if (ray_hit_y < sector.floor_y - 0.001f || ray_hit_y > sector.ceil_y + 0.001f)
      //  return true;

      return false;
    }

    if (current_sector_id >= num_sectors)
    {
      out_of_range_sectors = true;
      return false;
    }

    for (uint i = 0u; i < sector.walls_count; ++i)
    {
      if (sector.walls_offset + i >= num_walls)
      {
        out_of_range_walls = true;
        return false;
      }
      WallData wall = load_wall(sector.walls_offset + i);

      vec2 wall_normal = unpackSnorm2x16(wall.packed_normal);
      // wall is facing opposite direction, we can skip it
      if (dot(wall_normal, ray_direction.xz) > 0.001f)
        continue;

      float t = get_intersection_t(ray_origin.xz, ray_direction.xz, wall.start, wall.end);
      if (t > ray_t)
      {
        wall_index = i;
        ray_t = t;
        break;
      }
    }

    if (wall_index == INVALID_WALL_ID)
    {
      invalid_wall_id = true;
      return false;
    }

    // check if ray collides with floor or ceiling
    float ray_hit_y = ray_origin.y + ray_t * ray_direction.y;
    if (ray_hit_y < sector.floor_y - 0.001f || ray_hit_y > sector.ceil_y + 0.001f)
      return true;
   
    WallData wall = load_wall(sector.walls_offset + wall_index);

    // wall is solid wall (not a portal)
    if (wall.destination == INVALID_WALL_ID)
      return true;

    current_sector_id = wall.destination;

    // check if ray can pass through the portal opening
    SectorData dest_sector = load_sector(current_sector_id);
    if (ray_hit_y < dest_sector.floor_y - 0.001f || ray_hit_y > dest_sector.ceil_y + 0.001f)
      return true;

    mat4 portal_matrix = matrices_inv[wall.portal_matrix_index];
    ray_origin = (portal_matrix * vec4(ray_origin, 1.0f)).xyz;
    ray_direction = normalize(mat3(portal_matrix) * ray_direction);
    stitched_to_local = portal_matrix * stitched_to_local;
  }

  max_hops_reached = true;
  return false;
}

void main()
{
  vec4 g_position_sample = texture(g_position, uv);
  vec3 position = g_position_sample.xyz;
  // 4-th component of position is used for specular strength
  float specular_strength = g_position_sample.w;

  vec4 g_stitched_position_sample = texture(g_stitched_position, uv);
  vec3 stitched_position = g_stitched_position_sample.xyz;
  uint matrix_id = uint(g_stitched_position_sample.w);

  vec4 g_normal_sample = texture(g_normal, uv);
  vec3 normal = g_normal_sample.xyz;
  // 4-th component of normal is used to determine if pixel should is a billboard
  bool  billboard   = g_normal_sample.w == 0.0f;
  float billboard_f = float(billboard);

  vec4 g_stitched_normal_sample = texture(g_stitched_normal, uv);
  // zero for billboards
  vec3 stitched_normal = g_stitched_normal_sample.xyz;
  // 4-th component of stitched_normal is used to determine if shadows are enabled
  bool enable_shadows = g_stitched_normal_sample.w == 1.0f;

  vec3 albedo = texture(g_albedo, uv).rgb;
  uint sector_id = texture(g_sector, uv).x;

  const int shininess = 128;

  vec3 view_direction = normalize(view_position - stitched_position);
  vec3 final_color = ambient_strength * albedo;

  // point lights
  uvec2 tile_coords = uvec2(gl_FragCoord.xy) / uvec2(TILE_SIZE_X, TILE_SIZE_Y);
  uint tile_index = tile_coords.y * num_tiles_x + tile_coords.x;

  TileData data = load_tile_data(tile_index);

  // For billboards we store shading position in "normal" and shading stitched position in "stitched normal"
  vec3 shading_position          = mix(position,          normal,          billboard_f); // Storing shading position here for billboards
  vec3 shading_stitched_position = mix(stitched_position, stitched_normal, billboard_f); // Storing stitched shading position here for billboards

  for (uint i = 0u; i < data.count; i++)
  {
    uint light_index = load_light_index(data.offset + i);

    PointLight light = load_point_light(light_index);

    vec3 light_direction = light.stitched_position - stitched_position;
    float distance_squared = dot(light_direction, light_direction);

    if (distance_squared >= light.radius * light.radius)
      continue;

    float distance = sqrt(distance_squared);
    light_direction /= distance;
    float angle = min(max(dot(stitched_normal, light_direction), 0.0f) + billboard_f, 1.0f); // For billboards this is 1
    if (angle <= 0.0f)
      continue;

    if (do_shadows && is_in_shadow(shading_position, shading_stitched_position, sector_id, matrix_id, light)) 
    continue;

    vec3 diffuse = max(angle, 0.0f) * albedo;

    vec3 half_direction = normalize(light_direction + view_direction);
    vec3 specular = specular_strength * pow(clamp(dot(stitched_normal, half_direction), 0.0f, 1.0f), float(shininess)) * vec3(1.0f);

    float attenuation = pow(max(light.radius - distance, 0.0f) / light.radius, light.falloff);
    final_color += (diffuse + specular) * light.color * light.intensity * attenuation;
  }

#ifdef PIXEL_DEBUG
  if (debug_pixel)
    out_color = vec4(1.0, 1.0, 0.0, 1.0);
  else if (out_of_range_sectors)
    out_color = vec4(1.0, 0.0, 0.0, 1.0);
  else if (out_of_range_walls)
    out_color = vec4(0.0, 1.0, 0.0, 1.0);
  else if (invalid_wall_id)
    out_color = vec4(0.0, 0.0, 1.0, 1.0);
  else if (max_hops_reached)
    out_color = vec4(1.0, 0.0, 1.0, 1.0);
  else
    out_color = vec4(final_color, 1.0f);
#else
  out_color = vec4(final_color, 1.0f);
#endif
}
