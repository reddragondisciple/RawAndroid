#include "astro/session.h"

#include <fnmatch.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include <nlohmann/json.hpp>

#include "astro/image_io.h"

namespace fs = std::filesystem;
using nlohmann::json;

namespace astro {

const char* roleToString(Role r) {
    switch (r) {
        case Role::Lights: return "lights";
        case Role::Darks: return "darks";
        case Role::Flats: return "flats";
        case Role::Bias: return "bias";
        default: return "unknown";
    }
}

Role roleFromString(const std::string& s) {
    if (s == "lights" || s == "light") return Role::Lights;
    if (s == "darks" || s == "dark") return Role::Darks;
    if (s == "flats" || s == "flat") return Role::Flats;
    if (s == "bias" || s == "biases" || s == "offset") return Role::Bias;
    return Role::Unknown;
}

std::vector<int> Session::framesByRole(Role r) const {
    std::vector<int> out;
    for (int i = 0; i < static_cast<int>(frames.size()); ++i)
        if (frames[i].role == r) out.push_back(i);
    return out;
}

const ExposureGroup* Session::findGroup(int id) const {
    for (const auto& g : groups)
        if (g.id == id) return &g;
    return nullptr;
}

ExposureGroup* Session::findGroup(int id) {
    for (auto& g : groups)
        if (g.id == id) return &g;
    return nullptr;
}

std::vector<int> Session::groupFrames(int groupId) const {
    const auto* g = findGroup(groupId);
    return g ? g->frames : std::vector<int>{};
}

bool isSupportedRawExtension(const std::string& extLower) {
    static const char* kExts[] = {".arw", ".cr2", ".cr3", ".nef", ".dng", ".raf", ".orf",
                                  ".rw2", ".pef", ".srw", ".3fr", ".iiq", ".mos", ".mrw", ".x3f", ".rwl"};
    for (const char* e : kExts)
        if (extLower == e) return true;
    return false;
}

namespace {

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::vector<std::string> tokens(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (unsigned char c : s) {
        if (std::isalnum(c)) {
            cur.push_back(static_cast<char>(std::tolower(c)));
        } else if (!cur.empty()) {
            out.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

Role roleFromPathHint(const std::string& relativePath) {
    for (const auto& t : tokens(toLower(relativePath))) {
        if (t == "dark" || t == "darks" || t == "darkframe" || t == "darkframes") return Role::Darks;
        if (t == "flat" || t == "flats" || t == "flatfield" || t == "flatfields") return Role::Flats;
        if (t == "bias" || t == "biases" || t == "offset" || t == "offsets") return Role::Bias;
        if (t == "light" || t == "lights" || t == "lightframe" || t == "lightframes") return Role::Lights;
    }
    return Role::Unknown;
}

Role suggestRole(const std::string& relativePath, const FrameEntry& f) {
    Role r = roleFromPathHint(relativePath);
    if (r != Role::Unknown) return r;
    if (f.hasStats) {
        if (f.exposure > 0 && f.exposure <= 0.5f && f.median > 0.08) return Role::Flats;
        if (f.exposure > 0 && f.exposure <= 0.002f && f.median < 0.05) return Role::Bias;
        // Very dark short exposures are likely darks/bias tests.
        if (f.exposure > 0 && f.exposure <= 0.5f && f.p99 < 0.005) return Role::Darks;
        // Long exposures with almost no signal are dark frames (lens cap on).
        if (f.exposure >= 1.0f && f.p99 < 0.02f && f.median < 0.005f) return Role::Darks;
    }
    if (f.exposure >= 0.5f) return Role::Lights;
    if (f.exposure > 0.01f) return Role::Lights;
    return Role::Unknown;
}

std::string makeGroupLabel(float exposure, float iso) {
    std::ostringstream os;
    os << formatDuration(exposure) << " ISO " << static_cast<int>(std::lround(iso));
    return os.str();
}

std::string groupKey(float exposure, float iso, int panel) {
    // Round exposure to 3 significant-ish decimals and ISO to nearest 10.
    std::ostringstream os;
    os.precision(4);
    os << panel << "|" << exposure << "|" << static_cast<int>(std::lround(iso / 10.0f) * 10);
    return os.str();
}

}  // namespace

void rebuildGroups(Session& s) {
    for (auto& f : s.frames) {
        if (f.role != Role::Lights) f.group = -1;
    }
    std::vector<ExposureGroup> groups;
    std::map<std::string, int> keyToId;
    for (int i = 0; i < static_cast<int>(s.frames.size()); ++i) {
        FrameEntry& f = s.frames[i];
        if (f.role != Role::Lights) continue;
        std::string key = groupKey(f.exposure, f.iso, f.panel);
        auto it = keyToId.find(key);
        if (it == keyToId.end()) {
            ExposureGroup g;
            g.id = static_cast<int>(groups.size());
            g.panel = f.panel;
            g.exposure = f.exposure;
            g.iso = f.iso;
            g.label = makeGroupLabel(f.exposure, f.iso);
            groups.push_back(g);
            keyToId[key] = g.id;
            it = keyToId.find(key);
        }
        f.group = it->second;
        groups[it->second].frames.push_back(i);
    }
    s.groups = std::move(groups);
}

bool scanPath(const std::string& root, const ScanOptions& opts, Session& out, std::string& err) {
    out = Session{};
    std::error_code ec;
    fs::path rootPath(root);
    if (!fs::exists(rootPath, ec)) {
        err = "path does not exist: " + root;
        return false;
    }
    std::vector<fs::path> files;
    if (fs::is_regular_file(rootPath, ec)) {
        files.push_back(rootPath);
    } else {
        if (opts.recursive) {
            for (auto it = fs::recursive_directory_iterator(rootPath, fs::directory_options::skip_permission_denied, ec);
                 it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (ec) { ec.clear(); continue; }
                if (it->is_regular_file(ec)) {
                    std::string ext = toLower(it->path().extension().string());
                    if (isSupportedRawExtension(ext)) files.push_back(it->path());
                }
            }
        } else {
            for (auto it = fs::directory_iterator(rootPath, fs::directory_options::skip_permission_denied, ec);
                 it != fs::directory_iterator(); it.increment(ec)) {
                if (ec) { ec.clear(); continue; }
                if (it->is_regular_file(ec)) {
                    std::string ext = toLower(it->path().extension().string());
                    if (isSupportedRawExtension(ext)) files.push_back(it->path());
                }
            }
        }
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) {
        err = "no RAW files found in " + root;
        return false;
    }
    fs::path base = fs::is_directory(rootPath, ec) ? rootPath : rootPath.parent_path();
    out.baseDir = fs::absolute(base, ec).lexically_normal().string();
    out.name = fs::is_directory(rootPath, ec) ? fs::absolute(rootPath, ec).filename().string()
                                             : fs::absolute(rootPath, ec).stem().string();
    out.panels = {"main"};

    int failed = 0;
    for (const auto& p : files) {
        RawInfo info;
        std::string e;
        if (!readRawInfoFast(p.string(), info, e)) {
            ++failed;
            continue;
        }
        FrameEntry f;
        f.path = fs::absolute(p, ec).lexically_normal().string();
        f.camera = cameraName(info.make, info.model);
        f.lens = info.lens;
        f.iso = info.iso;
        f.exposure = info.exposure;
        f.aperture = info.aperture;
        f.focal = info.focal;
        f.timestamp = info.timestamp;
        std::string rel = fs::relative(p, base, ec).generic_string();
        if (ec) rel = p.filename().string();

        if (opts.contentStats) {
            CfaFrame frame;
            std::string e2;
            if (loadCfaFrame(p.string(), frame, e2)) {
                FrameStats st = computeFrameStats(frame);
                f.hasStats = true;
                f.median = st.median;
                f.p99 = st.p99;
                if (f.camera.empty()) {
                    f.camera = cameraName(frame.info.make, frame.info.model);
                    f.lens = frame.info.lens;
                    f.iso = frame.info.iso;
                    f.exposure = frame.info.exposure;
                }
            }
        }
        f.role = suggestRole(rel, f);
        out.frames.push_back(std::move(f));
    }
    if (out.frames.empty()) {
        err = "no readable RAW files (failed: " + std::to_string(failed) + ")";
        return false;
    }
    rebuildGroups(out);
    return true;
}

bool scanFileList(const std::vector<ScanInputFile>& files, const ScanOptions& opts, Session& out,
                  std::string& err, const std::function<void(int, int)>& progress) {
    out = Session{};
    out.name = "astro";
    out.panels = {"main"};
    int failed = 0;
    std::string firstFail;
    const int total = static_cast<int>(files.size());
    for (int i = 0; i < total; ++i) {
        const ScanInputFile& in = files[i];
        RawInfo info;
        std::string e;
        if (!readRawInfoFast(in.path, info, e)) {
            if (firstFail.empty()) firstFail = in.displayName + ": " + e;
            ++failed;
            if (progress) progress(i + 1, total);
            continue;
        }
        FrameEntry f;
        f.path = in.path;
        f.camera = cameraName(info.make, info.model);
        f.lens = info.lens;
        f.iso = info.iso;
        f.exposure = info.exposure;
        f.aperture = info.aperture;
        f.focal = info.focal;
        f.timestamp = info.timestamp;
        if (opts.contentStats) {
            CfaFrame frame;
            std::string e2;
            if (loadCfaFrame(in.path, frame, e2)) {
                FrameStats st = computeFrameStats(frame);
                f.hasStats = true;
                f.median = st.median;
                f.p99 = st.p99;
                if (f.camera.empty()) {
                    f.camera = cameraName(frame.info.make, frame.info.model);
                    f.lens = frame.info.lens;
                    f.iso = frame.info.iso;
                    f.exposure = frame.info.exposure;
                }
            }
        }
        f.role = suggestRole(in.displayName, f);
        out.frames.push_back(std::move(f));
        if (progress) progress(i + 1, total);
    }
    if (out.frames.empty()) {
        err = "no readable RAW files (failed: " + std::to_string(failed) + ")" +
              (firstFail.empty() ? std::string() : " — " + firstFail);
        return false;
    }
    rebuildGroups(out);
    return true;
}

int assignRole(Session& s, Role role, const std::vector<std::string>& patterns) {
    int changed = 0;
    for (auto& f : s.frames) {
        std::string base = fs::path(f.path).filename().string();
        bool match = false;
        for (const auto& pat : patterns) {
            if (fnmatch(pat.c_str(), base.c_str(), 0) == 0 || fnmatch(pat.c_str(), f.path.c_str(), 0) == 0) {
                match = true;
                break;
            }
        }
        if (match) {
            f.role = role;
            if (role != Role::Lights) f.group = -1;
            ++changed;
        }
    }
    rebuildGroups(s);
    return changed;
}

bool saveSession(const Session& s, const std::string& path, std::string& err) {
    std::error_code ec;
    fs::path outPath = fs::absolute(fs::path(path), ec).lexically_normal();
    fs::path manifestDir = outPath.parent_path();
    json j;
    j["version"] = s.version;
    j["name"] = s.name;
    j["panels"] = s.panels;
    json frames = json::array();
    for (const auto& f : s.frames) {
        fs::path fp(f.path);
        std::string stored = fp.string();
        std::error_code rec;
        fs::path rel = fs::relative(fp, manifestDir, rec);
        if (!rec && !rel.empty()) stored = rel.generic_string();
        json jf;
        jf["path"] = stored;
        jf["role"] = roleToString(f.role);
        jf["panel"] = f.panel;
        jf["group"] = f.group;
        jf["camera"] = f.camera;
        jf["lens"] = f.lens;
        jf["iso"] = f.iso;
        jf["exposure"] = f.exposure;
        jf["aperture"] = f.aperture;
        jf["focal"] = f.focal;
        jf["timestamp"] = f.timestamp;
        if (f.hasStats) {
            jf["stats"] = {{"median", f.median}, {"p99", f.p99}};
        }
        frames.push_back(jf);
    }
    j["frames"] = frames;
    json groups = json::array();
    for (const auto& g : s.groups) {
        groups.push_back({{"id", g.id}, {"panel", g.panel}, {"exposure", g.exposure},
                          {"iso", g.iso}, {"label", g.label}, {"frames", g.frames}});
    }
    j["groups"] = groups;

    std::ofstream f(outPath, std::ios::binary);
    if (!f) {
        err = "cannot write manifest: " + outPath.string();
        return false;
    }
    f << j.dump(2) << "\n";
    if (!f) {
        err = "write failed: " + outPath.string();
        return false;
    }
    return true;
}

bool loadSession(const std::string& path, Session& out, std::string& err) {
    std::ifstream f(path);
    if (!f) {
        err = "cannot open manifest: " + path;
        return false;
    }
    json j;
    try {
        f >> j;
    } catch (const std::exception& e) {
        err = std::string("manifest parse error: ") + e.what();
        return false;
    }
    out = Session{};
    std::error_code ec;
    fs::path manifestPath = fs::absolute(fs::path(path), ec).lexically_normal();
    out.manifestPath = manifestPath.string();
    out.baseDir = manifestPath.parent_path().string();
    out.version = j.value("version", 1);
    out.name = j.value("name", std::string("session"));
    if (j.contains("panels") && j["panels"].is_array() && !j["panels"].empty()) {
        out.panels = j["panels"].get<std::vector<std::string>>();
    }
    out.frames.clear();
    for (const auto& jf : j.value("frames", json::array())) {
        FrameEntry fr;
        std::string p = jf.value("path", std::string());
        if (p.empty()) continue;
        fs::path fp(p);
        if (fp.is_relative()) fp = fs::path(out.baseDir) / fp;
        fr.path = fp.lexically_normal().string();
        fr.role = roleFromString(jf.value("role", std::string("unknown")));
        fr.panel = jf.value("panel", 0);
        fr.group = jf.value("group", -1);
        fr.camera = jf.value("camera", std::string());
        fr.lens = jf.value("lens", std::string());
        fr.iso = jf.value("iso", 0.0f);
        fr.exposure = jf.value("exposure", 0.0f);
        fr.aperture = jf.value("aperture", 0.0f);
        fr.focal = jf.value("focal", 0.0f);
        fr.timestamp = jf.value("timestamp", 0LL);
        if (jf.contains("stats") && jf["stats"].is_object()) {
            fr.hasStats = true;
            fr.median = jf["stats"].value("median", 0.0);
            fr.p99 = jf["stats"].value("p99", 0.0);
        }
        out.frames.push_back(std::move(fr));
    }
    if (out.frames.empty()) {
        err = "manifest has no frames";
        return false;
    }
    rebuildGroups(out);
    return true;
}

}  // namespace astro
