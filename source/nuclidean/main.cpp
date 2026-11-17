// Project Nuclidean Source File
#include <config.h>
#include <engine/core/engine.h>

#include <SDL2/include/SDL.h>

#include <vector>
#include <string>

// On Android this function gets renamed to `SDL_main()` (@see `#define SDL_MAIN_HANDLED` which we don't set on Android)
int main(int argc, char* args[])
{
#if !defined(NC_OS_ANDROID)
  SDL_SetMainReady(); // We shouldn't call this since we don't own SDL's entry point on Android
#endif

  std::vector<std::string> command_line_args(args, args+argc);
  return nc::init_engine_and_run_game(command_line_args);
}

