// Project Nuclidean Source File
#pragma once

#include <common.h>
#include <types.h>
#include <metaprogramming.h>
#include <token.h>

#include <array>
#include <format>
#include <string>
#include <filesystem>

#include<token.h>

namespace nc
{

constexpr u64 CHAPTER_ID_LENGTH = 24;
constexpr u64 LEVEL_NAME_LENGTH = 24;

using ChapterID = Token;
using LevelName = Token;

inline const LevelName   INVALID_LEVEL_NAME    {"_no_lvl"};
inline const ChapterID   INVALID_CHAPTER_ID    {"_no_chapter"};
inline const std::filesystem::path LEVELS_DIRECTORY_PATH = std::filesystem::path {"."} / "content" / "levels" ;

inline std::filesystem::path get_full_level_path(const LevelName& level_name)
{
  return LEVELS_DIRECTORY_PATH / level_name.to_cstring_enclosed("", ".json").data();
}

namespace Levels
{
inline constexpr LevelName EMPTY_LEVEL("empty_level");
inline constexpr LevelName TEST_LEVEL("level_test1");
inline constexpr LevelName LEVEL_1("level_final1");
inline constexpr LevelName LEVEL_2("level_final2");
inline constexpr LevelName LEVEL_3("level_final3");
inline constexpr LevelName DEBUG_LEVEL("debug_level");
inline constexpr LevelName MATUS_DEBUG("matus_debug");
inline constexpr LevelName DM("dm_level");
}

static auto LevelsDB = std::to_array
({
  Levels::TEST_LEVEL,
  Levels::LEVEL_1,
  Levels::LEVEL_2,
  Levels::LEVEL_3,
  Levels::DEBUG_LEVEL,
  Levels::MATUS_DEBUG,
  Levels::DM
});


}

