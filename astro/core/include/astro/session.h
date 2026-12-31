#pragma once

#include <functional>
#include <string>
#include <vector>

#include "astro/raw_loader.h"

namespace astro {

enum class Role { Unknown, Lights, Darks, Flats, Bias };

const char* roleToString(Role r);
Role roleFromString(const std::string& s);

struct FrameEntry {
    std::string path;      // absolute (or relative to manifest dir after load; resolved on load)
    Role role = Role::Unknown;
    int panel = 0;
    int group = -1;        // exposure group for lights
    std::string camera, lens;
    float iso = 0;
    float exposure = 0;
    float aperture = 0;
    float focal = 0;
    long long timestamp = 0;
    bool hasStats = false;
    double median = 0;
    double p99 = 0;
};

struct ExposureGroup {
    int id = 0;
    int panel = 0;
    float exposure = 0;
    float iso = 0;
    std::string label;
    std::vector<int> frames; // indices into Session::frames
};

// Session hierarchy: Panel -> ExposureGroup -> Frames. v1 uses one panel;
// panorama sessions will use several panels sharing the same code paths.
struct Session {
    int version = 1;
    std::string name;
    std::vector<FrameEntry> frames;
    std::vector<std::string> panels{"main"};
    std::vector<ExposureGroup> groups;

    std::string manifestPath; // set by load/save
    std::string baseDir;      // directory used to resolve relative frame paths

    std::vector<int> framesByRole(Role r) const;
    std::vector<int> groupFrames(int groupId) const;
    const ExposureGroup* findGroup(int id) const;
    ExposureGroup* findGroup(int id);
};

struct ScanOptions {
    bool contentStats = false; // decode RAW and compute median/p99 (slower)
    bool recursive = true;
};

struct ScanInputFile {
    std::string path;        // readable file path (may be /proc/self/fd/N on Android)
    std::string displayName; // original file name used for role hints/UI
};

bool isSupportedRawExtension(const std::string& extLower);

// Scans a directory (or a single RAW file) and fills a session with suggested roles.
bool scanPath(const std::string& root, const ScanOptions& opts, Session& out, std::string& err);

// Scans an explicit list of files (e.g. Android SAF file descriptors) and fills
// a session with suggested roles. Paths stay as given; display names are used
// for role hints and UI.
bool scanFileList(const std::vector<ScanInputFile>& files, const ScanOptions& opts, Session& out,
                  std::string& err, const std::function<void(int, int)>& progress = {});

// Recomputes light exposure groups from frame settings (panel, exposure, iso).
void rebuildGroups(Session& s);

// Reassigns roles for frames whose path or filename matches any fnmatch pattern.
int assignRole(Session& s, Role role, const std::vector<std::string>& patterns);

bool saveSession(const Session& s, const std::string& path, std::string& err);
bool loadSession(const std::string& path, Session& out, std::string& err);

}  // namespace astro
