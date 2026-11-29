// Project Nuclidean Source File
#include <cvars.h>
#include <common.h>

#include <engine/core/engine.h>

#include <engine/input/game_input.h>
#include <engine/input/input_system.h>
#include <engine/network/network_system.h>
#include <engine/player/player.h>

#include <engine/map/map_system.h>
#include <engine/map/map_dynamics.h>
#include <engine/map/physics.h>
#include <engine/entity/sector_mapping.h>

#include <engine/game/game_system.h>
#include <engine/game/game_helpers.h>
#include <engine/entity/entity_system.h>
#include <engine/enemies/enemy.h>

#include <engine/graphics/graphics_system.h> // RenderGunProperties

#include <engine/ui/user_interface_system.h>
#include <engine/ui/ui_screen_effect.h>

// Sound
#include <engine/sound/sound_system.h>
#include <engine/sound/sound_resources.h>

// Game
#include <game/weapons.h>
#include <game/item.h>
#include <game/projectiles.h>
#include <game/particle.h>

#include <math/utils.h>
#include <math/lingebra.h>

#include <engine/entity/entity_type_definitions.h>

#include <profiling.h>

#include <algorithm> // std::clamp
#include <format>    // std::format

namespace nc
{

//==============================================================================
static constexpr cstr WEAPON_STATE_NAMES[] = 
{
  "idle",
  "attack",
};

//==============================================================================
constexpr WeaponFlags DEFAULT_WEAPONS = weapon_flag(WeaponTypes::wrench);;
constexpr f32 PLAYER_HEIGHT      = 1.8f;
constexpr f32 PLAYER_EYE_HEIGHT  = 1.65f;
constexpr f32 PLAYER_RADIUS      = 0.25f;
constexpr f32 MELEE_DAMAGE_RANGE = 2.25f;
constexpr f32 PLAYER_STEP_HEIGHT = 0.9f; // 90cm

constexpr u64   NUM_ANIM_FRAMES     = 16;
constexpr u64   NUM_DYING_FRAMES    = 12;
constexpr cstr  PLAYER_SPRITE       = "player_walk";
constexpr Token PLAYER_IDLE_SPRITE  = Token::Const("player_idle_0");
constexpr cstr  PLAYER_DYING_SPRITE = "player_dying";
constexpr f32   PLAYER_SOUND_RANGE  = 25.0f;
constexpr f32   REVIVE_HOLD_TIME    = 2.0f;
constexpr f32   REVIVE_DISTANCE     = 3.0f;

//==============================================================================
template<typename T, u8 StackSize>
bool ViewBobStack<T, StackSize>::push_one(T offset, f32 time, f32 time_in)
{
  for (u8 i = 0; i < StackSize; ++i)
  {
    if (bobs[i].time_left <= 0.0f)
    {
      bobs[i].offset    = offset;
      bobs[i].time_left = time;
      bobs[i].time_max  = time;
      bobs[i].time_in   = time_in;
      return true;
    }
  }

  return false;
}

//==============================================================================
template<typename T, u8 StackSize>
void ViewBobStack<T, StackSize>::update(f32 delta)
{
  for (u8 i = 0; i < StackSize; ++i)
  {
    bobs[i].time_left = max(0.0f, bobs[i].time_left-delta);
  }
}

//==============================================================================
template<typename T, u8 StackSize>
T ViewBobStack<T, StackSize>::get_sum() const
{
  T sum{};

  for (const Bob& bob : bobs)
  {
    nc_assert(bob.time_max > 0.0f);
    f32 coeff = 0.0f;
    if (bob.time_max - bob.time_left < bob.time_in)
    {
      coeff = (bob.time_max - bob.time_left) / bob.time_in;
    }
    else
    {
      coeff = max(0.0f, (bob.time_left - bob.time_in) / (bob.time_max - bob.time_in));
    }

    sum += bob.offset * coeff;
  }

  return sum;
}

//==============================================================================
static f32 get_weapon_fire_t(const WeaponAnims& anims)
{
  const WeaponAnim& anim = anims.anims[Player::WeaponStates::attack];
  f32 time_per_frame = anim.time / anim.frames_cnt;
  f32 trigger_t      = anim.action_frame * time_per_frame;

  return trigger_t;
}

//==============================================================================
void Player::init(vec3 position, vec3 in_forward)
{
  Entity::init(position, PLAYER_RADIUS, PLAYER_HEIGHT);
  this->angle_yaw      = atan2f(in_forward.z, -in_forward.x) + HALF_PI; // MR says: no idea if it's ok
  this->current_health = CVars::player_max_hp;
  this->owned_weapons  = DEFAULT_WEAPONS;
  this->current_weapon = WeaponTypes::wrench;

  for (u64 i = 0; i < WEAPON_CNT; ++i)
  {
    const WeaponAnims& anim_set = WEAPON_ANIMS[i];

    for (u8 state : {WeaponStates::idle, WeaponStates::attack})
    {
      const WeaponAnim& anim = anim_set.anims[state];
      f32 trigger_t = get_weapon_fire_t(anim_set);

      this->weapon_fsms[i].set_state_length(state, anim.time);
      this->weapon_fsms[i].set_trigger(state, trigger_t, 0);
    }
  }

  this->forward = in_forward;
  this->appear = Appearance
  {
    .sprite    = PLAYER_IDLE_SPRITE,
    .direction = this->get_facing_hor(),
    .scale     = 28.0f,
    .mode      = Appearance::SpriteMode::dir8,
    .pivot     = Appearance::PivotMode::bottom,
  };

  this->camera.update_transform(position, angle_yaw, angle_pitch, 0.0f, 0.0f);

  // -10 will make sure that these frames will never be considered for averaging
  std::fill(cam_smoothing.times.begin(), cam_smoothing.times.end(), -10.0);

  // Has to be called to set-up the FSM
  this->change_weapon(this->get_equipped_weapon());
}

//==============================================================================
void Player::post_init()
{
  get_engine().get_module<UserInterfaceSystem>().get_ui_screen_effect()->clear_effect();
  rng.seed(cast<u8>(this->get_id().idx));
}

//==============================================================================
static PlayerSpecificInputs pressed_inputs(const PlayerSpecificInputs& now, const PlayerSpecificInputs& prev)
{
  PlayerSpecificInputs output;
  output.keys = now.keys & ~prev.keys;
  return output;
}

//==============================================================================
void Player::calculate_wish_velocity(PlayerSpecificInputs input, f32 delta_seconds)
{
  // INPUT HANDLING
  vec3 input_vector = vec3(0, 0, 0);

  // movement keys
  if (input.keys & (1 << PlayerKeyInputs::forward))
  {
    input_vector += vec3(0, 0, 1);
  }
  if (input.keys & (1 << PlayerKeyInputs::backward))
  {
    input_vector += vec3(0, 0, -1);
  }
  if (input.keys & (1 << PlayerKeyInputs::left))
  {
    input_vector += vec3(-1, 0, 0);
  }
  if (input.keys & (1 << PlayerKeyInputs::right))
  {
    input_vector += vec3(1, 0, 0);
  }

  this->angle_pitch += input.analog[PlayerAnalogInputs::look_vertical];
  this->angle_yaw   += input.analog[PlayerAnalogInputs::look_horizontal];

  this->angle_yaw   = rem_euclid(this->angle_yaw, 2.0f * PI);
  this->angle_pitch = clamp(this->angle_pitch, -HALF_PI + 0.06f, HALF_PI - 0.06f);

  if (CVars::lock_camera_pitch)
  {
    // set the pitch permanently to 0 if the camera is locked
    angle_pitch = 0.0f;
  }

  quat y_transform = angleAxis(this->angle_yaw,   VEC3_Y);
  quat x_transform = angleAxis(this->angle_pitch, VEC3_X);
  this->forward = y_transform * x_transform * FRONT_DIR;

  // APLICATION OF VELOCITY
  const vec3 forward_dir = with_y(this->forward, 0);
  const vec3 right_dir   = cross(this->forward, VEC3_Y);
  const vec3 movement_direction = normalize_or_zero
  (
    input_vector.x * right_dir
    + input_vector.y * VEC3_Y
    + input_vector.z * forward_dir
  );

  this->apply_deceleration(movement_direction, delta_seconds);
  this->apply_acceleration(movement_direction, delta_seconds);

  // JUMPING
  bool wants_jump = input.keys & (1 << PlayerKeyInputs::jump);
  bool can_jump   = this->on_ground && this->velocity.y <= 0.0f;

  if (wants_jump && can_jump)
  {
    this->velocity.y = CVars::player_jump_force;
    this->rotation_offsets.push_one(vec2{0, deg2rad(1.0f)} * CVars::player_jump_offset_coeff, 0.3f, 0.05f);
    this->play_sound(Sounds::player_jump);
  }
}

//==============================================================================
void Player::calculate_gravity_velocity(f32 delta_seconds)
{
  this->velocity.y -= CVars::player_gravity * delta_seconds;
}

//==========================================================================
void Player::handle_weapon_change(PlayerSpecificInputs input, PlayerSpecificInputs prev_input)
{
  f32 swap_delay = 1.2f;

  // CREATE A SWAP WEAPON BUFFER
  bool in_attack = false;
  WeaponAnimFSM& fsm = this->get_current_weapon_fsm();
  if (fsm.get_state() != WeaponStates::idle)
  {
    if (fsm.get_time() <= get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) * swap_delay)
    {
      in_attack = true;
    }
  }

  if (in_attack)
  {
    for (WeaponType i = 0; i < WeaponTypes::count; ++i)
    {
      PlayerKeyFlags weapon_flag = 1 << (PlayerKeyInputs::weapon_0 + i);

      const bool owns_weapon = this->has_weapon(i);
      const bool wants_weapon = (input.keys & weapon_flag) && (!(prev_input.keys & weapon_flag));

      if (!wants_weapon || !owns_weapon || current_ammo[i] == 0)
      {
        continue;
      }

      weapon_buffer = i;
      return;
    }
    return;
  }

  //SWAP WEAPONS BASED ON CURRENT INPUT
  for (WeaponType i = 0; i < WeaponTypes::count; ++i)
  {
    PlayerKeyFlags weapon_flag = 1 << (PlayerKeyInputs::weapon_0 + i);

    const bool owns_weapon  = this->has_weapon(i);
    const bool wants_weapon = (input.keys & weapon_flag) && (!(prev_input.keys & weapon_flag));

    if (owns_weapon && wants_weapon && current_weapon != i)
    {
      // Accept only the first one if multiple keys are pressed
      if (current_ammo[i] == 0) {
        if (this->is_local())
        {
          SoundSystem::get().play_oneshot(Sounds::out_of_ammo);
        }
      }
      else {
        this->change_weapon(i);
        weapon_buffer = INVALID_WEAPON_TYPE;
      }
      break;
    }
  }
  
  //USE A SWAP WEAPON BUFFER
  if (weapon_buffer != INVALID_WEAPON_TYPE)
  {
    if (current_weapon != weapon_buffer)
    {
      this->change_weapon(weapon_buffer);
    }
    weapon_buffer = INVALID_WEAPON_TYPE;
    return;
  }
}

//==============================================================================
bool Player::get_attack_state(PlayerSpecificInputs curr_input, PlayerSpecificInputs prev_input, f32)
{
  PlayerKeyFlags flag = (1 << PlayerKeyInputs::primary);
  bool holding_now  = curr_input.keys & flag;
  bool holding_prev = prev_input.keys & flag;

  bool can_hold = WEAPON_STATS[this->get_equipped_weapon()].hold_to_fire;

  if (holding_now && (can_hold || !holding_prev))
  {
      return true;
  }
  else
  {
    return false;
  }
}

//==============================================================================
void Player::apply_velocity(f32 delta_seconds)
{
  // TODO: Do not collide with our own projectiles for now
  constexpr EntityTypeMask PLAYER_COLLIDERS
    = EntityTypeFlags::enemy
    | EntityTypeFlags::pickup;

  // Report only pickups
  constexpr EntityTypeMask PLAYER_REPORTING
    = EntityTypeFlags::pickup | EntityTypeFlags::projectile;

  PhysLevel       lvl = GameSystem::get().get_level();
  EntityRegistry& ecs = GameSystem::get().get_entities();

  // Store the position here, change it, and then set it again later
  vec3 position = this->get_position();

  // MR says: hotfix for the physics bug that caused player to float
  velocity.y = clamp(velocity.y, -30.0f, 30.0f);

  mat4 portal_transform = identity<mat4>();
  PhysLevel::CharacterCollisions collected_collisions;
  lvl.move_character
  (
    position, velocity, portal_transform, delta_seconds, PLAYER_RADIUS,
    PLAYER_HEIGHT, PLAYER_STEP_HEIGHT, PLAYER_COLLIDERS,
    PLAYER_REPORTING, &collected_collisions
  );

  // Change the position
  this->set_position(position);

  // Change the direction after portal transition
  this->forward = (portal_transform * vec4{this->forward, 0.0f}).xyz();

  // Recompute the angleYaw after moving through a portal
  const auto forward2 = normalize(with_y(forward, 0.0f));
  this->angle_yaw = rem_euclid
  (
    std::atan2(forward2.z, -forward2.x) + HALF_PI, PI * 2
  );

  // Spring - makes sure that the camera moves smoothly on the stairs
  f32 height_diff = portal_transform[3].y;
  for (u8 i = 0; i < CAM_SMOOTHING_FRAMES; ++i)
  {
    this->cam_smoothing.heights[i] += height_diff;
  }

  // Set on ground if touching floor
  this->on_ground = !collected_collisions.floors.empty();

  // Process report only collisions
  for (EntityID report_id : collected_collisions.report_entities)
  {
    if (report_id.type == EntityTypes::pickup && this->alive)
    {
      Pickup* pickup = ecs.get_entity<Pickup>(report_id);
      nc_assert(pickup);

      this->handle_pickup(*pickup);
    }
  }

  // Report moving through portals
  for (const PhysLevel::PortalSector& portal : collected_collisions.portals)
  {
    WallID   wid   = portal.wall_id;
    SectorID sid   = portal.sector_id;

    GameHelpers::get().on_player_traversed_nc_portal
    (
      this->get_id(), portal_transform, sid, wid
    );
  }
}

//==============================================================================
void Player::handle_attack(PlayerSpecificInputs curr_input, PlayerSpecificInputs prev_input, f32 dt)
{
  // Gun cannot fire while raising
  const f32 max_gun_change = CVars::gun_change_time;
  if (time_since_gun_change < max_gun_change)
  {
    return;
  }

  //Try do the actual attack
  bool did_attack = this->get_attack_state(curr_input, prev_input, dt);

  // RAILGUN LOGIC - TEMPORARY
  if (this->get_equipped_weapon() == WeaponTypes::rail_gun)
  {
    handle_railgun(curr_input, prev_input);
    return;
  }

  if (did_attack && this->get_current_weapon_fsm().get_state() == WeaponStates::idle)
  {
    bool is_melee = this->current_weapon == WeaponTypes::wrench;

    if (!is_melee && current_ammo[this->current_weapon] == 0)
    {
      return;
    }

    if (!is_melee)
    {
      this->current_ammo[this->current_weapon] -= 1;
    }

    this->get_current_weapon_fsm().set_state(WeaponStates::attack);
    if (current_weapon == WeaponTypes::rail_gun)
    {
      this->play_sound(WEAPON_STATS[current_weapon].shoot_snd, 0.5f);
    }
  }
}

//=================================================================================================================
void Player::handle_railgun(nc::PlayerSpecificInputs& curr_input, nc::PlayerSpecificInputs& prev_input)
{
  PlayerKeyFlags flag = (1 << PlayerKeyInputs::primary);
  bool holding_now = curr_input.keys & flag;
  bool holding_prev = prev_input.keys & flag;
  // START ANIM
  if (holding_now && this->get_current_weapon_fsm().get_state() == WeaponStates::idle)
  {
    if (current_ammo[this->current_weapon] == 0)
    {
      return;
    }

    WeaponAnimFSM& fsm = this->get_current_weapon_fsm();
    if (fsm.get_time() >= get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) - 0.3f
      && fsm.get_time() <= get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) + 2.25f)
    {
      return;
    }
    this->get_current_weapon_fsm().set_state(WeaponStates::attack);
    auto& sound_system = SoundSystem::get();
    sound_system.play_oneshot(Sounds::railgun_trigger);
  }
  else if (holding_now && holding_prev && this->get_current_weapon_fsm().get_state() == WeaponStates::attack) //LOOP ANIM
  {
    WeaponAnimFSM& fsm = this->get_current_weapon_fsm();
    //first time playing the hum
    if (fsm.get_time() >= get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) - 0.31f &&
      fsm.get_time() <= get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) - 0.3f)
    {
      fsm.set_time(get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) - .3f);
      auto& sound_system = SoundSystem::get();
      sound_system.play_oneshot(Sounds::railgun_hum);
    }

    // loop
    if (fsm.get_time() >= get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) - 0.1f &&
      fsm.get_time() <= get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]))
    {
      fsm.set_time(get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) - .3f);
      auto& sound_system = SoundSystem::get();
      sound_system.play_oneshot(Sounds::railgun_hum);
    }
  }
  else if (holding_prev && !holding_now && this->get_current_weapon_fsm().get_state() == WeaponStates::attack) //FIRE ANIM
  {
    WeaponAnimFSM& fsm = this->get_current_weapon_fsm();
    if (fsm.get_time() >= get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) - 0.3f &&
      fsm.get_time() <= get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) - 0.1f)
    {
      fsm.set_time(get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) - 0.1f);
      this->current_ammo[this->current_weapon] -= 1;
      auto& sound_system = SoundSystem::get();
      sound_system.play_oneshot(Sounds::railgun_fire);
    }
  }
  else if(!holding_prev && !holding_now) // Release trigger
  {
    WeaponAnimFSM& fsm = this->get_current_weapon_fsm();
    if (this->get_current_weapon_fsm().get_state() == WeaponStates::attack && 
      fsm.get_time() >= get_weapon_fire_t(WEAPON_ANIMS[this->current_weapon]) - 0.1f)
    {
      return;
    }
    // cancel firnig if trigger is released too early
    this->get_current_weapon_fsm().set_state(WeaponStates::idle);
  }
}

//==============================================================================
void Player::handle_use(PlayerSpecificInputs curr_input, PlayerSpecificInputs prev_input, f32 /*dt*/)
{
  using Hit = CollisionHit;
  PlayerSpecificInputs pressed = pressed_inputs(curr_input, prev_input);
  GameSystem& game = GameSystem::get();

  if (pressed.keys & 1 << PlayerKeyInputs::use)
  {
    constexpr EntityTypeMask INPUT_BLOCKERS   = EntityTypeFlags::enemy;
    constexpr f32            INTERACTION_DIST = 3.0f;

    vec3 from = this->get_camera()->get_position();
    vec3 dir  = this->get_camera()->get_forward();

    Hit hit = game.get_level().ray_cast_3d
    (
      from, from + dir * INTERACTION_DIST, INPUT_BLOCKERS
    );

    if (hit.is_wall_hit())
    {
      bool turned_on = false;

      bool did_something = game.get_map_dynamics().switch_wall_segment_trigger
      (
        hit.hit.sector.sector_id,
        hit.hit.sector.wall_id,
        hit.hit.sector.wall_segment_id,
        turned_on
      );

      if (did_something)
      {
        this->play_sound(Sounds::button);
      }
    }
  }
}

//==============================================================================
void Player::apply_acceleration(vec3 movement_direction, f32 delta)
{
  f32 coeff = this->on_ground ? 1.0f : CVars::player_air_acc_coeff;
  velocity += movement_direction * CVars::player_acceleration * delta * coeff;

  // Speed cap
  if (length(vec2{velocity.x, velocity.z}) > CVars::player_max_speed)
  {
    f32 y = velocity.y;
    velocity.y = 0;
    velocity = normalize(velocity) * CVars::player_max_speed;
    velocity.y = y;
  }
}

//==============================================================================
void Player::apply_deceleration(vec3 /*movement_direction*/, f32 delta_seconds)
{
  // Apply general deceleration
  f32 coeff = this->on_ground ? 1.0f : CVars::player_air_dec_coeff;
  f32 reverse_len   = CVars::player_deceleration * delta_seconds * coeff;
  f32 velocity2_len = length(velocity.xz());

  f32  new_len = std::max(velocity2_len - reverse_len, 0.0f);
  vec3 new_hor = normalize_or_zero(with_y(velocity, 0.0f)) * new_len;
  velocity = with_y(new_hor, velocity.y);
}

//==============================================================================
void Player::update_gun_sway(f32 delta)
{
  const f32 move_fadein = CVars::gun_sway_move_fadein_time;
  const f32 air_fadein  = CVars::gun_sway_air_time;

  f32 velocity2_len    = length(this->velocity.xz());
  f32 max_velocity_len = CVars::player_max_speed;
  f32 velocity_amount  = velocity2_len / max_velocity_len;

  time_since_shoot      += delta;
  time_since_start      += std::sqrt(velocity_amount) * delta;
  time_since_gun_change += delta;

  const bool is_moving = length(this->velocity.xz()) > 0.01f;
  const bool in_air    = !on_ground;

  lerp_towards(this->moving_time, is_moving ? move_fadein : 0.0f, delta);
  lerp_towards(this->air_time,    in_air    ? air_fadein  : 0.0f, delta);
}

//==============================================================================
void Player::update_camera(f32 delta)
{
  this->rotation_offsets.update(delta);
  this->position_offsets.update(delta);

  f64 this_t = GameHelpers::get().get_time_since_start();
  f32 pos_y  = this->get_position().y;
  this->cam_smoothing.heights[this->cam_smoothing.current_idx] = pos_y;
  this->cam_smoothing.times  [this->cam_smoothing.current_idx] = this_t;
  this->cam_smoothing.current_idx = (this->cam_smoothing.current_idx + 1) % CAM_SMOOTHING_FRAMES;

  f32 avg_height  = 0.0f;
  f32 num_heights = 0.0f;
  for (u8 i = 0; i < CAM_SMOOTHING_FRAMES; ++i)
  {
    f64 t = this->cam_smoothing.times[i];
    f32 y = this->cam_smoothing.heights[i];
    if (abs(t - this_t) <= CVars::camera_smoothing_interval)
    {
      num_heights += 1.0f; // maybe do a weighted average?
      avg_height  += y;
    }
  }

  nc_assert(num_heights > 0.0f);
  f32 offset_from_base = (avg_height / num_heights) - pos_y;

  if (!alive)
  {
    dead_camera_offset -= delta * 1.0f;

    if (dead_camera_offset < 0.3f)
    {
      dead_camera_offset = 0.3f;
    }

    camera.update_transform
    (
      this->get_position(), this->angle_yaw, this->angle_pitch, 0.0f,
      dead_camera_offset + offset_from_base
    );

    return;
  }

  vec2 sway = this->calc_sway_amount() * this->calc_camera_sway_coeff();

  f32 roll_coeff = dot(this->velocity.xz(), flipped(normalize_or_zero(this->forward.xz())));

  vec2 camera_rot_offset = this->rotation_offsets.get_sum();
  f32  camera_y_offset   = this->position_offsets.get_sum();
  vec3 pos   = this->get_position();
  f32  yaw   = this->angle_yaw   + camera_rot_offset.x;
  f32  pitch = this->angle_pitch + camera_rot_offset.y;
  f32  roll  = deg2rad(roll_coeff * CVars::player_head_side_coeff_during_strafe);
  f32  y_off = PLAYER_EYE_HEIGHT + offset_from_base + sway.y * CVars::player_head_bob_y_coeff + camera_y_offset * CVars::player_head_move_y_coeff;

  camera.update_transform(pos, yaw, pitch, roll, y_off);
}

//==============================================================================
void Player::update_gun_anim(f32 delta)
{
  if (this->current_weapon == INVALID_WEAPON_TYPE)
  {
    return;
  }

  using Trigger = WeaponAnimFSM::Trigger;
  using State   = WeaponAnimFSM::State;

  for (u64 i = 0; i < WEAPON_CNT; ++i)
  {
    this->weapon_fsms[i].update(delta, [&](AnimFSMEvent event, Trigger, State)
    {
      if (event == AnimFSMEvents::trigger && this->weapon_fsms[i].get_state() == WeaponStates::attack)
      {
        // Shoot
        this->do_attack();
      }
    });
  }

  if (current_ammo[this->current_weapon] == 0 && this->get_current_weapon_fsm().get_state() == WeaponStates::idle)
  {
    if (this->is_local())
    {
      SoundSystem::get().play_oneshot(Sounds::out_of_ammo);
    }
    if (current_ammo[2] > 0 && has_weapon(2)) // Plasma gun
    {
      change_weapon(2);
    }
    else if (current_ammo[1] > 0 && has_weapon(1)) // Shotgun
    {
      change_weapon(1);
    }
    else if (current_ammo[3] > 0 && has_weapon(3)) // Nailgun?
    {
      change_weapon(3);
    }
    else
    {
      change_weapon(0);
    }
    return;
  }
}

//==============================================================================
void Player::update_appearance([[maybe_unused]]f32 delta)
{
  this->appear.direction = this->get_facing_hor();

  // dying animation stops on its last frame
  if (!this->alive)
  {
    u64 dying_idx = cast<u64>(this->time_since_death * CVars::player_dying_anim_spd);
    this->appear.sprite = std::format("{}_{}", PLAYER_DYING_SPRITE, min(dying_idx, NUM_DYING_FRAMES-1));
    return;
  }

  bool is_moving = length(this->velocity.xz()) > 0.01f;
  if (!is_moving)
  {
    this->appear.sprite = PLAYER_IDLE_SPRITE;
    return;
  }

  f64 anim_spd    = CVars::player_walk_anim_spd;
  f64 since_start = GameHelpers::get().get_time_since_start();
  f64 since_start_mod = std::fmod(since_start * anim_spd, cast<f64>(NUM_ANIM_FRAMES));

  u64 frame_idx = clamp<u64>(cast<u64>(since_start_mod), 0, NUM_ANIM_FRAMES-1);
  this->appear.sprite = std::format("{}_{}", PLAYER_SPRITE, frame_idx);
}

//==============================================================================
void Player::do_attack()
{
  auto world = GameSystem::get().get_level();

  vec3 dir  = this->get_look_direction();

  WeaponType weapon = this->get_equipped_weapon();
  bool is_melee = WEAPON_STATS[weapon].ammo == AmmoTypes::melee;

  if (is_melee)
  {
    vec3 from = this->get_position() + UP_DIR * PLAYER_EYE_HEIGHT;
    CollisionHit hit = world.cylinder_cast_3d
    (
      from, from + dir * MELEE_DAMAGE_RANGE, 0.1f, 0.1f, EntityTypeFlags::enemy
    );

    if (hit.is_entity_hit())
    {
      Entity* target = GameSystem::get().get_entities().get_entity
      (
        hit.hit.entity.entity_id
      );
      nc_assert(target);

      vec3 hit_pos = from + dir * MELEE_DAMAGE_RANGE * hit.coeff;

      if (Enemy* enemy = target->as<Enemy>())
      {
        s32 dmg = PROJECTILE_STATS[WEAPON_STATS[weapon].projectile].damage;
        enemy->damage(dmg, this->get_id());
        this->play_sound(Sounds::melee_hit);

        // Spawn blood particles
        GameSystem::get().get_entities().create_entity<Particle>
        (
          hit_pos, "blood_splatter2",
          4, 0.3f, colors::BLACK, 0.0f, 24.0f
        );
      }
    }
  }
  else
  {
    vec3 ahead_dir = dir * 0.20f;
    vec3 from_pos  = this->get_position() + UP_DIR * PLAYER_EYE_HEIGHT;
    vec3 from = GameHelpers::get().calc_shoot_from_pos(from_pos, ahead_dir, dir);

    for (s32 idx = 0; idx < WEAPON_STATS[weapon].projectile_cnt; ++idx)
    {
      vec3 front_dir = dir;
      vec3 side_dir  = normalize_or(cross(front_dir, UP_DIR), VEC3_X);
      vec3 up_dir    = -cross(front_dir, side_dir);

      mat3 dir_base = {side_dir, up_dir, front_dir};

      f32 angle  = rng.next(0.0f, PI2);
      f32 amount = rng.next(0.0f, WEAPON_STATS[weapon].spread_amount);
      f32 rx     = sin(angle) * amount;
      f32 ry     = cos(angle) * amount;

      vec3 spreaded_dir = normalize(vec3{rx, ry, 1.0f});
      vec3 adjusted_dir = dir_base * spreaded_dir;

      GameHelpers::get().spawn_projectile
      (
        WEAPON_STATS[weapon].projectile, from, adjusted_dir, this->get_id()
      );
    }

    // Do a weapon flash
    if (WEAPON_STATS[weapon].flash_color != VEC3_ZERO)
    {
      vec3 cpos = this->get_camera()->get_position();
      GameSystem::get().get_entities().create_entity<Particle>
      (
        cpos, 0.1f, WEAPON_STATS[weapon].flash_color, 8.0f
      );
    }
  }

  // Do a camera recoil
  constexpr f32 IN_TIME_COEFF = 0.1f;
  f32  recoil_amount = WEAPON_STATS[weapon].recoil_coeff      * CVars::player_recoil_degree;
  f32  recoil_time   = WEAPON_STATS[weapon].recoil_time_coeff * CVars::player_recoil_time;
  this->rotation_offsets.push_one(vec2{0, deg2rad(recoil_amount)}, recoil_time, recoil_time * IN_TIME_COEFF);

  if (WEAPON_STATS[weapon].loudness_dist > 0.0f)
  {
    this->alert_nearby_enemies(WEAPON_STATS[weapon].loudness_dist);
  }

  if (WEAPON_STATS[weapon].shoot_snd != Sounds::railgun)
  {
    this->play_sound(WEAPON_STATS[weapon].shoot_snd, 0.5f);
  }
  time_since_shoot = 0.0f;
}

//==============================================================================
void Player::change_weapon(WeaponType new_weapon)
{
  this->current_weapon        = new_weapon;
  this->time_since_gun_change = 0.0f;

  this->play_sound(WEAPON_STATS[new_weapon].equip_sound);
}

//==============================================================================
void Player::handle_pickup(Pickup& pickup)
{
  if (pickup.pick_up(*this))
  {
    EntityRegistry&      ecs = GameSystem::get().get_entities();
    UserInterfaceSystem& ui  = get_engine().get_module<UserInterfaceSystem>();

    this->play_sound(pickup.get_pickup_sound());

    // Destroy if picked up sucessfully.
    ecs.destroy_entity(pickup.get_id());

    // Notify UI to show a overlay effect
    if (this->is_local())
    {
      ui.get_ui_screen_effect()->did_pickup();
    }
  }
}

//==============================================================================
void Player::alert_nearby_enemies(f32 distance)
{
  // Do not distribute sound through closed doors
  constexpr f32 SECTOR_HEIGHT_THRESHOLD = 0.05f;

  GameSystem& game_system = GameSystem::get();

  StackVector<SectorID, 32> sectors_to_alert;
  game_system.get_level().floodfill_nearby_sectors
  (
    this->get_position(), distance, SECTOR_HEIGHT_THRESHOLD, sectors_to_alert
  );

  const SectorMapping& mapping = game_system.get_sector_mapping();
  EntityRegistry& registry = game_system.get_entities();

  for (SectorID sid : sectors_to_alert)
  {
    mapping.for_each_in_sector<Enemy>(sid, [&](EntityID eid, mat4)
    {
      Enemy* enemy = registry.get_entity<Enemy>(eid);
      nc_assert(enemy);
      enemy->damage(0, this->get_id());
    });
  }
}

//==============================================================================
f32 Player::calc_camera_sway_coeff() const
{
  const f32 fadein_time = max(CVars::gun_sway_move_fadein_time, 0.001f);
  const f32 fadein_air  = max(CVars::gun_sway_air_time, 0.001f);

  // Movement
  f32 movement_coeff = moving_time / fadein_time;

  // Air
  f32 air_coeff = 1.0f - air_time / fadein_air;

  return movement_coeff * air_coeff;
}

//==============================================================================
void Player::handle_floor_damage(f32 delta)
{
  time += delta;
  const f32 INTERVAL = 0.25f;

  if (time >= INTERVAL)
  {
    time -= INTERVAL;
    SectorID sid = get_engine().get_map().get_sector_from_point(this->get_position().xz());
    //nc_assert(get_engine().get_map().is_valid_sector_id(sid));
    // in case of being outside of map for some reason
    if (!get_engine().get_map().is_valid_sector_id(sid))
    {
      nc_warn("Handle floor damage: invalid sector at pos {} : {}", this->get_position().x, this->get_position().z);
      return;
    }

    const SectorDynData& sdd = get_engine().get_map().sectors_dynamic[sid];
    const SectorData& sd = get_engine().get_map().sectors[sid];
    if (sd.damage > 0 && this->get_position().y < sdd.floor_height + 0.1f)
    {
      this->damage(cast<s32>(sd.damage * INTERVAL));
    }
  }
}

//==============================================================================
vec2 Player::calc_sway_amount() const
{
  const f32 sway_speed = CVars::gun_sway_speed;

  f32 max_x = sin(sway_speed * time_since_start);
  f32 max_y = sin(sway_speed * time_since_start * 2.0f);

  return vec2{max_x, max_y};
}

//==============================================================================
Player::WeaponAnimFSM& Player::get_current_weapon_fsm()
{
  return this->weapon_fsms[this->current_weapon];
}

//==============================================================================
const Player::WeaponAnimFSM& Player::get_current_weapon_fsm() const
{
  return this->weapon_fsms[this->current_weapon];
}

//==============================================================================
void Player::damage(int damage)
{
  if (!alive)
  {
    return;
  }

  const bool local = this->is_local();
  this->current_health -= damage;
  if (local)
  {
    get_engine().get_module<UserInterfaceSystem>().get_ui_screen_effect()->did_damage(damage);
  }

  if (this->current_health <= 0)
  {
    this->die();
    if (local)
    {
      get_engine().get_module<UserInterfaceSystem>().get_ui_screen_effect()->did_damage(200);
    }
  }
  else
  {
    f32  coeff  = clamp(damage / 100.0f, 0.0f, 1.0f);
    f32  angle  = rng.next(0.0f, PI2);
    vec2 offset = vec2{deg2rad(cos(angle)), deg2rad(sin(angle))} * coeff * CVars::player_hurt_shake_coeff;
    this->rotation_offsets.push_one(offset, 0.2f, 0.1f);

    this->play_sound(Sounds::player_hurt);
  }
}

//==============================================================================
void Player::heal(u32 how_much)
{
  if (!alive)
  {
    // Can't heal while dead, too late!
    return;
  }

  u32 max_hp = static_cast<u32>(max(this->get_max_health(), 0));
  this->current_health = min(this->current_health + how_much, max_hp);
}

//==============================================================================
void Player::die()
{
  if (!alive)
  {
    return;
  }

  this->velocity.x = this->velocity.z = 0.0f; // Stop on the place
  dead_camera_offset = PLAYER_EYE_HEIGHT;
  alive = false;

  this->set_height(PLAYER_HEIGHT * 0.25f);
  this->appear.mode = Appearance::SpriteMode::mono;
  this->update_appearance(0.0f);
  this->play_sound(Sounds::death);
}

//==============================================================================
void Player::revive()
{
  this->alive              = true;
  this->current_health     = CVars::player_revive_health;
  this->time_since_death   = 0.0f;
  this->time_being_revived = 0.0f;
  this->appear.mode        = Appearance::SpriteMode::dir8;
  this->set_height(PLAYER_HEIGHT);
  this->update_appearance(0.0f);
}

//==============================================================================
void Player::respawn(vec3 position, vec3 in_forward)
{
  this->set_position(position);
  this->angle_yaw   = atan2f(in_forward.z, -in_forward.x) + HALF_PI;
  this->angle_pitch = 0.0f;
  this->forward     = in_forward;
  this->revive();
}

//==============================================================================
bool Player::can_revive(const Player& dead) const
{
  if (!this->alive)
  {
    return false;
  }

  const vec3 from = this->get_position() + UP_DIR * PLAYER_EYE_HEIGHT;
  const vec3 to   = from + this->get_look_direction() * REVIVE_DISTANCE;

  const CollisionHit hit = GameSystem::get().get_level().cylinder_cast_3d
  (
    from, to, 0.1f, 0.1f, EntityTypeFlags::player
  );

  return hit.is_entity_hit() && hit.hit.entity.entity_id == dead.get_id();
}

//==============================================================================
void Player::update_revive(bool being_revived, f32 delta)
{
  this->time_being_revived = being_revived ? this->time_being_revived + delta : 0.0f;
  if (this->time_being_revived >= REVIVE_HOLD_TIME)
  {
    this->revive();
    this->play_sound(Sounds::pickup);
  }
}

//==============================================================================
bool Player::is_alive() const
{
  return this->alive;
}

//==============================================================================
f32 Player::get_time_since_death() const
{
  return this->time_since_death;
}

//==============================================================================
bool Player::is_local() const
{
  return GameHelpers::get().get_player() == this;
}

//==============================================================================
void Player::play_sound(SoundID sound, f32 volume) const
{
  if (this->is_local())
  {
    SoundSystem::get().play_oneshot(sound, volume);
  }
  else
  {
    GameHelpers::get().play_3d_sound(this->get_position(), sound, PLAYER_SOUND_RANGE, volume);
  }
}

//==============================================================================
int Player::get_health() const
{
  return this->current_health;
}

//==============================================================================
int Player::get_max_health() const
{
  return CVars::player_max_hp;
}

void Player::set_health(s32 health)
{
  this->current_health = health;
}

//==============================================================================
Camera* Player::get_camera()
{
  return &this->camera;
}

//==============================================================================
const Camera* Player::get_camera() const
{
  return const_cast<Player*>(this)->get_camera();
}

//==============================================================================
void Player::update
(
  PlayerSpecificInputs curr_input,
  PlayerSpecificInputs prev_input,
  f32                  delta
)
{
  NC_SCOPE_PROFILER(PlayerUpdate)

  if (this->alive)
  {
    this->update_gun_sway(delta);
    this->handle_weapon_change(curr_input, prev_input);
    this->update_gun_anim(delta);
    this->update_appearance(delta);
    this->handle_attack(curr_input, prev_input, delta);
    this->handle_use(curr_input, prev_input, delta);
    this->calculate_wish_velocity(curr_input, delta);
    this->handle_floor_damage(delta);
  }
  else
  {
    time_since_death += delta;
    this->update_appearance(delta);
    if (!NetworkSystem::get().is_multiplayer() && (curr_input.keys & 1 << PlayerKeyInputs::use))
    {
      GameSystem::get().request_level_restart();
    }
  }

  // Has to happen even if dead because it calculates gravity
  this->calculate_gravity_velocity(delta);
  this->apply_velocity(delta);
  this->update_camera(delta); // Has to be called after "apply_velocity"
}

//==============================================================================
vec3 Player::get_look_direction() const
{
  //looking direction
  return angleAxis(angle_yaw, VEC3_Y) * angleAxis(angle_pitch, VEC3_X) * -VEC3_Z;
}

//==============================================================================
vec3 Player::get_eye_pos() const
{
  return this->get_camera()->get_position();
}

//==============================================================================
WeaponType Player::get_equipped_weapon() const
{
  return this->current_weapon;
}

//==============================================================================
const Appearance* Player::get_appearance() const
{
  return const_cast<Player*>(this)->get_appearance();
}

//==============================================================================
Appearance* Player::get_appearance()
{
  return &this->appear;
}

//==============================================================================
void Player::init_with_level_transition_data(const LevelTransitionData& data_in)
{
  this->set_health(data_in.health);

  for (u8 i = 1; i < WEAPON_CNT; i++)
  {
    WeaponType weapon = cast<WeaponType>(i);

    this->give_ammo(weapon, data_in.ammo[i]);
    if (data_in.owned_weapons & weapon_flag(weapon))
    {
      this->give_weapon(weapon);
    }
  }

  this->change_weapon(data_in.current_weapon);
}

//==============================================================================
void Player::store_level_transition_data(LevelTransitionData& data_out) const
{
  // save inventory
  data_out.owned_weapons = 0;
  data_out.health = this->alive ? this->get_health() : CVars::player_revive_health;

  for (u32 i = 0; i < WEAPON_CNT; i++)
  {
    data_out.ammo[i] = this->get_ammo(cast<WeaponType>(i));
    if (this->has_weapon(cast<WeaponType>(i)))
    {
      data_out.owned_weapons |= weapon_flag(cast<WeaponType>(i));
    }
  }

  data_out.current_weapon = this->get_equipped_weapon();
}

//==============================================================================
void Player::get_gun_props(RenderGunProperties& props_out) const
{
  const f32 death_limit    = 2.0f;
  const f32 max_gun_change = CVars::gun_change_time;
  const f32 sway_amount    = CVars::gun_sway_amount;

  // Normal sway
  vec2 default_sway = this->calc_sway_amount();

  // Gun change
  f32 gun_change_bounded = std::min(max_gun_change, time_since_gun_change);

  f32 gun_change_coeff = max_gun_change
    ? (gun_change_bounded / max_gun_change)
    : 0.0f;

  vec2 gun_change_offset = vec2{0.0f, min(death_limit, (1.0f - gun_change_coeff + time_since_death))};

  f32 total_coeff = this->calc_camera_sway_coeff();

  vec2 sway = default_sway * total_coeff * sway_amount + gun_change_offset;

  props_out.sway = sway;

  if (this->current_weapon != INVALID_WEAPON_TYPE)
  {
    const WeaponAnims& anims = WEAPON_ANIMS[this->current_weapon];
    const WeaponStates state = cast<WeaponStates>(this->get_current_weapon_fsm().get_state());

    f32 anim_time  = this->get_current_weapon_fsm().get_time_relative();

    cstr set_name   = anims.set_name;
    cstr state_name = WEAPON_STATE_NAMES[state];
    u64  anim_frame = cast<u64>(anim_time * (anims.anims[state].frames_cnt));

    props_out.sprite = std::format("{}_{}_{}", set_name, state_name, anim_frame);
  }
}

//==============================================================================
#if NC_HOT_RELOAD
void Player::hot_reload_set_pos_rot(vec3 pos, f32 yaw, f32 pitch)
{
  this->set_position(pos);
  this->angle_pitch = pitch;
  this->angle_yaw   = yaw;
}

//==============================================================================
void Player::hot_reload_get_pos_rot(vec3& pos, f32& yaw, f32& pitch)
{
  pos   = this->get_position();
  yaw   = this->angle_yaw;
  pitch = this->angle_pitch;
}
#endif

//==============================================================================
bool Player::has_weapon(WeaponType weapon) const
{
  return owned_weapons & weapon_flag(weapon);
}

//==============================================================================
void Player::give_weapon(WeaponType weapon)
{
  if (!has_weapon(weapon))
  {
    // Award the weapon
    this->owned_weapons |= weapon_flag(weapon);

    // And change to it
    this->change_weapon(weapon);
  }
}

//==============================================================================
void Player::give_ammo(WeaponType weapon, u32 amount)
{
  nc_assert(weapon >= 0 && weapon < ARRAY_LENGTH(MAX_AMMO));
  u32 max_ammo = MAX_AMMO[weapon];
  this->current_ammo[weapon] = min(this->current_ammo[weapon] + amount, max_ammo);
}

//==============================================================================
vec3 Player::get_facing_hor() const
{
  return normalize_or_zero(with_y(this->forward, 0.0f));
}

//==============================================================================
EntityType Player::get_type_static()
{
  return EntityTypes::player;
}

//==============================================================================
/*static*/ EntityStatFlags Player::get_static_flags()
{
  return EntityStaticFlags::save_load;
}

//==============================================================================
s32 Player::get_current_weapon_ammo()
{
  return this->get_ammo(this->get_equipped_weapon());
}

//==============================================================================
s32 Player::get_ammo(WeaponType weapon) const
{
  nc_assert(weapon >= 0 && weapon < ARRAY_LENGTH(current_ammo));
  return this->current_ammo[weapon];
}

//==============================================================================
s32 Player::get_max_ammo(WeaponType weapon) const
{
  nc_assert(weapon >= 0 && weapon < ARRAY_LENGTH(MAX_AMMO));
  return MAX_AMMO[weapon];
}

}
