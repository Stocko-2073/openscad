#include "platform/PlatformUtils.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <stdexcept>
#include <string>
#include <vector>

#include "utils/printutils.h"

#ifdef __APPLE__
#include <unistd.h>

// Exported by libSystem without an SDK header; WebKit and Chromium ask it the same question.
extern "C" int sandbox_check(pid_t pid, const char *operation, int type, ...);
#endif

#ifdef OPENSCAD_SUFFIX
#define RESOURCE_FOLDER(path) path OPENSCAD_SUFFIX
#else
#define RESOURCE_FOLDER(path) path
#endif

extern std::vector<std::string> librarypath;
extern std::vector<std::string> fontpath;

namespace {
bool path_initialized = false;
std::string applicationpath;
std::string resourcespath;
}  // namespace

const char *PlatformUtils::OPENSCAD_FOLDER_NAME = "OpenSCAD";

static std::string lookupResourcesPath()
{
  fs::path resourcedir(applicationpath);
  PRINTDB("Looking up resource folder with application path '%s'", resourcedir.generic_string().c_str());

#ifdef __APPLE__
  const char *searchpath[] = {"../Resources",                        // Resources can be bundled on Mac.
                              "../../..",                            // Dev location
                              "../../../..",                         // Test location (cmake)
                              "..",                                  // Test location
                              RESOURCE_FOLDER("../share/openscad"),  // Unix mode
                              nullptr};
#else
#ifdef _WIN32
  const char *searchpath[] = {".",                                   // Release location
                              RESOURCE_FOLDER("../share/openscad"),  // MSYS2 location
                              "..",                                  // Dev location
                              nullptr};
#else
  const char *searchpath[] = {RESOURCE_FOLDER("../share/openscad"),
                              RESOURCE_FOLDER("../../share/openscad"),
                              ".",
                              "..",
                              "../..",
                              nullptr};
#endif  // ifdef _WIN32
#endif  // ifdef __APPLE__

  fs::path tmpdir;
  for (int a = 0; searchpath[a] != nullptr; ++a) {
    tmpdir = resourcedir / searchpath[a];

    // The resource folder is the folder which contains "color-schemes" (as well as
    // "examples" and "locale", and optionally "libraries" and "fonts")
    const fs::path checkdir = tmpdir / "color-schemes";
    PRINTDB("Checking '%s'", checkdir.generic_string().c_str());

    if (is_directory(checkdir)) {
      resourcedir = tmpdir;
      PRINTDB("Found resource folder '%s'", tmpdir.generic_string().c_str());
      break;
    }
  }

  // resourcedir defaults to applicationPath
#ifndef __EMSCRIPTEN__
  resourcedir = fs::canonical(resourcedir);
#endif
  std::string result = resourcedir.generic_string();
  PRINTDB("Using resource folder '%s'", result);
  return result;
}

void PlatformUtils::registerApplicationPath(const std::string& apppath)
{
  applicationpath = apppath;
  resourcespath = lookupResourcesPath();
  path_initialized = true;
}

std::string PlatformUtils::applicationPath()
{
  if (!path_initialized) {
    throw std::runtime_error("PlatformUtils::applicationPath(): application path not initialized!");
  }
  return applicationpath;
}

bool PlatformUtils::createUserLibraryPath()
{
  std::string path = PlatformUtils::userLibraryPath();
  bool OK = false;
  try {
    if (!fs::exists(fs::path(path))) {
      LOG("Creating library folder %1$s", path);
      OK = fs::create_directories(path);
    }
    if (!OK) {
      LOG(message_group::Error, "Cannot create %1$s", path);
    }
  } catch (const fs::filesystem_error& ex) {
    LOG(message_group::Error, "%1$s", ex.what());
  }
  return OK;
}

std::string PlatformUtils::userPath(const std::string& name)
{
  const std::string documents = PlatformUtils::documentsPath();
  if (documents.empty()) return "";
  fs::path path(documents);
  std::error_code ec;
  // A folder a sandbox won't let us check is kept, so reads from it report why they fail.
  if (!fs::exists(path, ec) && !ec) return "";
#ifndef __EMSCRIPTEN__
  if (auto canonical = fs::canonical(path, ec); !ec) path = std::move(canonical);
#endif
  return (path / OPENSCAD_FOLDER_NAME / name).generic_string();
}

std::string PlatformUtils::userLibraryPath()
{
  return userPath("libraries");
}

std::string PlatformUtils::userExamplesPath()
{
  return userPath("examples");
}

std::string PlatformUtils::backupPath()
{
  return userPath("backups");
}

bool PlatformUtils::createBackupPath()
{
  std::string path = PlatformUtils::backupPath();
  bool OK = false;
  try {
    if (!fs::exists(fs::path(path))) {
      OK = fs::create_directories(path);
    }
    if (!OK) {
      LOG(message_group::Error, "Cannot create %1$s", path);
    }
  } catch (const fs::filesystem_error& ex) {
    LOG(message_group::Error, "%1$s", ex.what());
  }
  return OK;
}

std::string PlatformUtils::describeAccessError(const std::error_code& error)
{
  const std::string reason = error.message() + ".";
#ifdef __APPLE__
  // Sandboxes and privacy protection refuse with EPERM; a file's own permissions give EACCES.
  if (error != std::errc::operation_not_permitted) return reason;
  if (sandbox_check(getpid(), nullptr, 0) == 1) {
    return reason +
           " OpenSCAD is running in a sandbox (an AI agent's, perhaps) that doesn't allow access to this "
           "path: run OpenSCAD outside the sandbox, or add the path to what the sandbox allows.";
  }
  return reason +
         " macOS privacy protection (TCC) refused access: allow OpenSCAD, or the terminal it was started "
         "from, in System Settings > Privacy & Security > Files and Folders, or give it Full Disk Access.";
#else
  if (error != std::errc::operation_not_permitted && error != std::errc::permission_denied) return reason;
  return reason +
         " If OpenSCAD is running in a sandbox (an AI agent's, perhaps), it may not allow access to this "
         "path.";
#endif
}

// This is the built-in read-only resources path
std::string PlatformUtils::resourceBasePath()
{
  if (!path_initialized) {
    throw std::runtime_error("PlatformUtils::resourcesPath(): application path not initialized!");
  }
  return resourcespath;
}

fs::path PlatformUtils::resourcePath(const std::string& resource)
{
  fs::path base(resourceBasePath());
  if (!fs::is_directory(base)) {
    return {};
  }

  fs::path resource_dir = base / resource;
  if (!fs::is_directory(resource_dir)) {
    return {};
  }

  return resource_dir;
}

int PlatformUtils::setenv(const char *name, const char *value, int overwrite)
{
#if defined(_WIN32)
  const char *ptr = getenv(name);
  if ((overwrite == 0) && (ptr != nullptr)) {
    return 0;
  }

  char buf[4096];
  snprintf(buf, sizeof(buf), "%s=%s", name, value);
  return _putenv(buf);
#else
  return ::setenv(name, value, overwrite);
#endif
}

std::string PlatformUtils::toMemorySizeString(uint64_t bytes, int digits)
{
  static const char *units[] = {"B", "kB", "MB", "GB", "TB", nullptr};

  int idx = 0;
  double val = bytes;
  while (true) {
    if (val < 1024.0) {
      break;
    }
    if (units[idx + 1] == nullptr) {
      break;
    }
    idx++;
    val /= 1024.0;
  }

  boost::format fmt("%f %s");
  fmt % boost::io::group(std::setprecision(digits), val) % units[idx];
  return fmt.str();
}
