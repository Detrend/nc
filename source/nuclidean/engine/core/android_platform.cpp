// Project Nuclidean Source File
#include "engine/core/android_platform.h"

#ifdef NC_OS_ANDROID

#include <common.h>
#include <logging.h>

#include <SDL.h>

#include <android/asset_manager.h>
#include <android/asset_manager_jni.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace nc
{

// Timestamp of the current build so that we don't reextract assets on every launch
static constexpr cstr ANDROID_CONTENT_VERSION = __DATE__ "|" __TIME__;

// Asset root holds the *contents* of content/ (assetdirs emits the directory's
// contents, not the directory itself), so extraction recreates "content/".
static constexpr cstr CONTENT_DIR_NAME   = "content"; // TODO: put this in some global constant (needed in lots of places outside Android as well)
static constexpr cstr CONTENT_STAMP_NAME = ".content_version";

//==============================================================================

// Lists the children of the given asset path (maybe directory).
// Returns `true` if we successfully obtained non-zero amount of children, `false` otherwise.
// We assume an asset path with no children as a file or an empty directory.
static bool list_asset_children(JNIEnv* env, jobject asset_manager, jmethodID list_method /*.list(path)*/, const std::string& path, std::vector<std::string>& out_children)
{
  jstring jpath = env->NewStringUTF(path.c_str());
  auto children = reinterpret_cast<jobjectArray>(env->CallObjectMethod(asset_manager, list_method, jpath));
  env->DeleteLocalRef(jpath);

  if (env->ExceptionCheck())
  {
    env->ExceptionClear();
    nc_warn("AssetManager.list(\"{}\") threw", path);
    return false;
  }
  if (!children)
    return false;

  const jsize count = env->GetArrayLength(children);
  out_children.clear();
  out_children.reserve(static_cast<size_t>(count));
  for (jsize i = 0; i < count; ++i)
  {
    auto name = reinterpret_cast<jstring>(env->GetObjectArrayElement(children, i));
    const char* const chars = env->GetStringUTFChars(name, nullptr);
    if (chars)
    {
      out_children.emplace_back(chars);
      env->ReleaseStringUTFChars(name, chars);
    }
    env->DeleteLocalRef(name);
  }
  env->DeleteLocalRef(children);
  return true;
}

//==============================================================================

// Copy an asset from APK's asset pack into a normal filesystem location.
static bool copy_asset(AAssetManager* assets, const std::string& asset_path, const std::filesystem::path& destination, size_t& out_bytes)
{
  AAsset* asset = AAssetManager_open(assets, asset_path.c_str(), AASSET_MODE_BUFFER);
  if (!asset)
  {
    nc_warn("Could not open asset \"{}\"", asset_path);
    return false;
  }

  const void* const buffer = AAsset_getBuffer(asset); // BUFFER mode: full contents, contiguous
  const off_t length = AAsset_getLength64(asset);
  if (!buffer || length < 0)
  {
    nc_warn("Could not read asset \"{}\"", asset_path);
    AAsset_close(asset);
    return false;
  }

  std::error_code ec;
  std::filesystem::create_directories(destination.parent_path(), ec);
  if (ec)
  {
    nc_warn("Could not create \"{}\": {}", destination.parent_path().generic_string(), ec.message());
    AAsset_close(asset);
    return false;
  }

  std::ofstream out(destination, std::ios::binary | std::ios::trunc);
  if (!out)
  {
    nc_warn("Could not write \"{}\"", destination.generic_string());
    AAsset_close(asset);
    return false;
  }
  out.write(static_cast<const char*>(buffer), length);
  out.close();

  if (!out)
  {
    nc_warn("Truncated write of \"{}\"", destination.generic_string());
    AAsset_close(asset);
    return false;
  }

  AAsset_close(asset);
  out_bytes += static_cast<size_t>(length);
  return true;
}

//==============================================================================

// Recursively extract the asset tree from the APK into the given filesystem destination.
static bool extract_asset_tree(JNIEnv* env, jobject java_asset_manager, jmethodID list_method, AAssetManager* assets, const std::filesystem::path& destination_root, const std::string& asset_path, size_t& out_files, size_t& out_bytes)
{
  std::vector<std::string> children;
  if (!list_asset_children(env, java_asset_manager, list_method, asset_path, children))
    return false;

  if (children.empty()) // a file, not a directory
  {
    const std::filesystem::path destination = destination_root / asset_path;
    return copy_asset(assets, asset_path, destination, out_bytes) ? (out_files += 1, true) : false;
  }

  for (const std::string& child : children)
  {
    if (!extract_asset_tree(env, java_asset_manager, list_method, assets, destination_root, asset_path.empty() ? child : asset_path + "/" + child, out_files, out_bytes))
      return false;
  }
  return true;
}
//==============================================================================


// Our content directory exists packed inside the APK, but while it's there it has to be manipulated by ugly Android-specific functions.
// So instead of handling this properly and building a filesystem abstraction layer, we just extract the content from the APK into the game's internal storage and work with it there through normal `std::filesystem` API.
// This function handles the extraction and sets current directory to the internal storage, so that rest of the game can work the exact same way as it does on PC.
// The content is stamped with datetime of the game build so that we don't extract on every game launch.
bool prepare_android_workspace()
{
  const char* const internal_storage = SDL_AndroidGetInternalStoragePath();
  if (!internal_storage)
  {
    nc_crit("SDL_AndroidGetInternalStoragePath() failed: {}", SDL_GetError());
    return false;
  }

  std::error_code ec;
  std::filesystem::current_path(internal_storage, ec);
  nc_expect(!ec, "Failed to set current path to '{}': '{}'", internal_storage, ec.message());
  
  nc_log("Set the current path to Android internal storage \"{}\"", internal_storage);
  const std::filesystem::path content_dir = std::filesystem::path(internal_storage) / CONTENT_DIR_NAME;
  const std::filesystem::path stamp_path  = std::filesystem::path(internal_storage) / CONTENT_STAMP_NAME;

  std::string stamped_version;
  if (std::filesystem::exists(stamp_path, ec))
  {
    std::ifstream stamp(stamp_path);
    std::getline(stamp, stamped_version);
  }

  if ((stamped_version == ANDROID_CONTENT_VERSION) && std::filesystem::is_directory(content_dir, ec))
  {
    nc_log("Content already extracted (stamp \"{}\"), skipping.", ANDROID_CONTENT_VERSION);
    return true;
  }

  const auto start = std::chrono::steady_clock::now();
  nc_log("Extracting APK assets into \"{}\" (stamp \"{}\")...", content_dir.generic_string(), ANDROID_CONTENT_VERSION);

  auto jni_env    = reinterpret_cast<JNIEnv*>(SDL_AndroidGetJNIEnv());
  auto activity   = reinterpret_cast<jobject>(SDL_AndroidGetActivity());
  nc_expect(jni_env, "Failed to get JNI environment: '{}'", SDL_GetError());
  nc_expect(activity, "Failed to get JNI activity: '{}'", SDL_GetError());

  jclass activity_class = jni_env->GetObjectClass(activity);
  jmethodID get_assets  = jni_env->GetMethodID(activity_class, "getAssets", "()Landroid/content/res/AssetManager;");
  jobject java_asset_manager = get_assets ? jni_env->CallObjectMethod(activity, get_assets) : nullptr;
  jni_env->DeleteLocalRef(activity_class);
  if (jni_env->ExceptionCheck())
  {
    jni_env->ExceptionClear();
    nc_crit("activity.getAssets() threw");
    return false;
  }
  nc_expect(java_asset_manager, "Failed to get Java asset manager!");

  jclass asset_manager_class = jni_env->GetObjectClass(java_asset_manager);
  jmethodID list_method = jni_env->GetMethodID(asset_manager_class, "list", "(Ljava/lang/String;)[Ljava/lang/String;");
  jni_env->DeleteLocalRef(asset_manager_class);
  if (!list_method)
  {
    jni_env->ExceptionClear();
    nc_crit("AssetManager.list(String) not found");
    return false;
  }

  AAssetManager* assets = AAssetManager_fromJava(jni_env, java_asset_manager);
  nc_expect(assets, "Failed to get AAssetManager from Java asset manager");

  size_t file_count = 0;
  size_t byte_count = 0;
  const bool extracted = extract_asset_tree(jni_env, java_asset_manager, list_method, assets, content_dir, std::string{}, file_count, byte_count);

  const double seconds = std::chrono::duration<double>{std::chrono::steady_clock::now() - start}.count();
  nc_expect(extracted, "Asset extraction failed after {} files, {:.1f}s", file_count, seconds);

  nc_log("Extracted {} files ({:.1f} MB) into \"{}\" in {:.1f}s", file_count, static_cast<double>(byte_count) / (1024.0 * 1024.0), content_dir.generic_string(), seconds);

  std::ofstream stamp(stamp_path, std::ios::binary | std::ios::trunc);
  if (!stamp)
    nc_warn("Could not write the content stamp \"{}\" - the next launch will re-extract.", stamp_path.generic_string());
  else
    stamp << ANDROID_CONTENT_VERSION;

  return true;
}

} // namespace nc

#endif // NC_OS_ANDROID
