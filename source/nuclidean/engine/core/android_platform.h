// Project Nuclidean Source File
#pragma once
// Helper module that makes sure our file structure ("content" folder etc.) behaves the way we are used to even on Android.
//  Somewhat hacky, temporary solution, that should ideally be refactored away in the future.


#include "common.h"
#ifdef NC_OS_ANDROID


namespace nc
{

bool prepare_android_workspace();

}

#endif
