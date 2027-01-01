// astro-cli: host command line front-end for astro-core (Linux).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "astro/calibration.h"
#include "astro/canvas.h"
#include "astro/develop.h"
#include "astro/drizzle.h"
#include "astro/image_io.h"
#include "astro/mmap_file.h"
#include "astro/raw_loader.h"
#include "astro/registration.h"
#include "astro/session.h"
#include "astro/stack.h"
#include "astro/types.h"

namespace fs = std::filesystem;
using nlohmann::json;
using namespace astro;

namespace {

double secondsSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

void printUsage() {
    std::cout <<
        "astro-cli — astrophotography engine (M0-M3 prototype: CPU / Vulkan / GLES)\n"
        "\n"
        "Commands:\n"
        "  inspect <raw...>                       show metadata and raw statistics\n"
        "  scan <path> -o <manifest.json> [--content]\n"
        "                                         scan RAW files, suggest roles/groups\n"
        "  role <manifest.json> <role> <pattern...>\n"
        "                                         set role (lights|darks|flats|bias) by fnmatch pattern\n"
        "  stack <manifest.json> --out <dir> [options]\n"
        "         --group <id> (default first)   exposure group to stack\n"
        "         --groups <id1,id2,...>         HDR: stack and blend multiple exposure groups in one canvas\n"
        "         --profile fast|standard|max|ultra  processing profile (default standard)\n"
        "         --limit <N>                    use first N light frames (per group)\n"
        "         --method mean|median|sigma     stacking method (default sigma)\n"
        "         --kappa <K>                    sigma clipping threshold (default 2.5)\n"
        "         --iterations <N>               clipping iterations (default 1)\n"
        "         --register none|similarity|poly2|poly3   (default similarity)\n"
        "         --tol <px>                     star match tolerance (default 3.0)\n"
        "         --dark match|all|none          dark frames selection (default match)\n"
        "         --flat match|all|none          flat frames selection (default match)\n"
        "         --bias all|none                bias frames selection (default all)\n"
        "         --no-hotpixels                 disable hot pixel correction\n"
        "         --strip <rows> --threads <N>   tiling/threads tuning (CPU backend)\n"
        "         --backend auto|cpu|vulkan|gles compute backend (default auto: Vulkan -> GLES -> CPU)\n"
        "         --pause-ms <N>                 pause between frames/strips (thermal throttle, 0 = off)\n"
        "         --keep-cache                   keep calibrated frames in <out>/cache\n"
        "         --drizzle                      stack as Bayer drizzle RGB master (CPU pull drizzle, scale 1x)\n"
        "         --drizzle-pixfrac <0.1..0.95>  drizzle drop shrink (default 0.8)\n"
        "         --drizzle-sigma <k>            drizzle sigma-clipping kappa (default 2.5, 0 = off)\n"
        "         --drizzle-scale <1|2>          drizzle output scale (default 1; 2 = 2x super-resolution)\n"
        "         --drizzle-backend cpu|vulkan|gles  drizzle compute backend (default cpu; GPU supports sigma-clipping)\n"
        "  develop <master.json> --out <file.tif> [--preview <file.ppm>]\n"
        "         --wb camera|neutral|none       (default neutral)\n"
        "         --stretch auto|asinh|linear|mtf|ghs (default auto = Asinh)\n"
        "         --ghs-d <D>                    GHS stretch factor (default 1.5)\n"
        "         --ghs-b <b>                    GHS local intensity > 0 (default 2.0)\n"
        "         --ghs-sp <0..1>                GHS symmetry point (default 0.025)\n"
        "         --ghs-lp <0..1>                GHS shadow protection <= SP (default 0)\n"
        "         --ghs-hp <0..1>                GHS highlight protection >= SP (default 1)\n"
        "         --asinh <K>                    Asinh strength (default 15)\n"
        "         --mtf <m>                      MTF midtone balance for --stretch mtf (default 0.35)\n"
        "         --dbe                          subtract smooth background gradient (CFA polynomial + local grid model)\n"
        "         --sharpen <amount>             unsharp mask on luminance (0 = off, ~0.5-1.2 typical)\n"
        "         --chroma-denoise <0..1>        chroma denoise strength (0 = off, 1 = full Gaussian sigma 5)\n"
        "         --luma-denoise <0..1>          edge-preserving luma bilateral strength (0 = off)\n"
        "         --sharpen-wide <amount>        medium-scale (2.5 px) unsharp amount\n"
        "         --local-contrast <amount>      large-scale local contrast amount\n"
        "         --saturation <mult>            chroma multiplier on the finished image (default 1.15)\n"
        "         --star-sharpen <amount>        fine unsharp amount on the star mask (default 0.4)\n"
        "         --mask-sensitivity <0.5..2>    galaxy mask sensitivity (default 1.0)\n"
        "         --show-masks                   overlay detected masks (green galaxy, blue stars)\n"
        "         --black <x> --white <y>        manual levels (linear units; default auto)\n"
        "         --max-edge <N>                 downscale output to N px long edge (0 = full)\n"
        "  run <manifest.json> --out <dir> [stack/develop options]\n"
        "                                         stack + develop into <dir>/master.tif/.ppm\n";
}

bool parseDouble(const std::string& s, double& out) {
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return end && *end == '\0';
}

bool parseInt(const std::string& s, int& out) {
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    out = static_cast<int>(v);
    return true;
}

// ---------------------------------------------------------------- inspect

int cmdInspect(const std::vector<std::string>& args) {
    if (args.empty()) {
        printUsage();
        return 2;
    }
    for (const auto& path : args) {
        RawInfo fast;
        std::string err;
        if (!readRawInfoFast(path, fast, err)) {
            std::cout << path << ": " << err << "\n";
            continue;
        }
        std::cout << "=== " << path << "\n"
                  << "  camera: " << cameraName(fast.make, fast.model) << " | lens: " << fast.lens << "\n"
                  << "  ISO " << static_cast<int>(fast.iso) << " | " << formatDuration(fast.exposure)
                  << " | f/" << fast.aperture << " | " << fast.focal << " mm\n";
        CfaFrame frame;
        if (loadCfaFrame(path, frame, err)) {
            FrameStats st = computeFrameStats(frame);
            std::cout << "  frame: " << frame.width << "x" << frame.height << " | CFA " << frame.cfa.toString()
                      << " | white " << frame.white << " | flip " << frame.info.flip
                      << " | raw " << frame.info.rawWidth << "x" << frame.info.rawHeight << "\n"
                      << "  preMul: " << frame.info.preMul[0] << " " << frame.info.preMul[1] << " "
                      << frame.info.preMul[2] << " " << frame.info.preMul[3] << "\n"
                      << "  stats (normalized): median=" << st.median << " p90=" << st.p90
                      << " p99=" << st.p99 << " p99.9=" << st.p999 << " mean=" << st.mean << "\n";
        } else {
            std::cout << "  load error: " << err << "\n";
        }
    }
    return 0;
}

// ---------------------------------------------------------------- scan

int cmdScan(const std::vector<std::string>& args) {
    std::string outPath, root;
    bool content = false;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "-o" && i + 1 < args.size()) outPath = args[++i];
        else if (args[i] == "--content") content = true;
        else if (args[i].rfind("--", 0) != 0 && root.empty()) root = args[i];
        else {
            std::cerr << "unknown argument: " << args[i] << "\n";
            return 2;
        }
    }
    if (root.empty() || outPath.empty()) {
        std::cerr << "usage: astro-cli scan <path> -o <manifest.json> [--content]\n";
        return 2;
    }
    ScanOptions opts;
    opts.contentStats = content;
    Session session;
    std::string err;
    auto t0 = std::chrono::steady_clock::now();
    if (content) std::cerr << "scanning with content statistics (decodes every RAW, may take a while)...\n";
    if (!scanPath(root, opts, session, err)) {
        std::cerr << "scan failed: " << err << "\n";
        return 1;
    }
    if (!saveSession(session, outPath, err)) {
        std::cerr << "save failed: " << err << "\n";
        return 1;
    }
    int nLights = static_cast<int>(session.framesByRole(Role::Lights).size());
    int nDarks = static_cast<int>(session.framesByRole(Role::Darks).size());
    int nFlats = static_cast<int>(session.framesByRole(Role::Flats).size());
    int nBias = static_cast<int>(session.framesByRole(Role::Bias).size());
    int nUnknown = static_cast<int>(session.framesByRole(Role::Unknown).size());
    std::cout << "scanned " << session.frames.size() << " files in " << secondsSince(t0) << " s -> " << outPath << "\n"
              << "roles: lights=" << nLights << " darks=" << nDarks << " flats=" << nFlats
              << " bias=" << nBias << " unknown=" << nUnknown << "\n";
    for (const auto& g : session.groups) {
        std::cout << "  group " << g.id << ": " << g.label << " (" << g.frames.size() << " lights)\n";
    }
    if (nUnknown > 0) std::cout << "  note: assign unknown frames manually with: astro-cli role <manifest> <role> <pattern...>\n";
    return 0;
}

// ---------------------------------------------------------------- role

int cmdRole(const std::vector<std::string>& args) {
    if (args.size() < 3) {
        std::cerr << "usage: astro-cli role <manifest.json> <lights|darks|flats|bias> <pattern...>\n";
        return 2;
    }
    Session s;
    std::string err;
    if (!loadSession(args[0], s, err)) {
        std::cerr << err << "\n";
        return 1;
    }
    Role role = roleFromString(args[1]);
    if (role == Role::Unknown) {
        std::cerr << "unknown role: " << args[1] << "\n";
        return 2;
    }
    std::vector<std::string> patterns(args.begin() + 2, args.end());
    int changed = assignRole(s, role, patterns);
    if (!saveSession(s, args[0], err)) {
        std::cerr << err << "\n";
        return 1;
    }
    std::cout << "updated " << changed << " frame(s) to " << roleToString(role) << "\n";
    for (const auto& g : s.groups)
        std::cout << "  group " << g.id << ": " << g.label << " (" << g.frames.size() << " lights)\n";
    return 0;
}

// ---------------------------------------------------------------- stack

struct StackCliOptions {
    std::string manifest;
    std::string outDir;
    int group = -1;
    std::vector<int> groups; // HDR: multiple exposure groups (e.g. --groups 16,19)
    int limit = 0;
    StackParams stack;
    std::string registerModel = "similarity";
    double tolPx = 3.0;
    CalibrationOptions calib;
    std::string profile = "standard"; // fast | standard | max | ultra
    int maxEdge = 0;                  // develop downscale for profile fast (run)
    bool keepCache = false;
    bool quiet = false;
    bool drizzle = false;
    bool drizzleSet = false;
    double drizzlePixfrac = 0.8;
    double drizzleSigma = 2.5;
    int drizzleScale = 1;
    bool drizzleScaleSet = false;
    std::string drizzleBackend = "cpu";
    // Explicit-option tracking so profiles only fill unspecified values.
    bool limitSet = false, methodSet = false, kappaSet = false, iterationsSet = false;
    bool registerSet = false, backendSet = false, maxEdgeSet = false;
    bool calibClipSet = false;
};

bool applyProfileDefaults(StackCliOptions& o, std::string& err) {
    if ((o.profile == "max" || o.profile == "ultra") && !o.drizzleSet) o.drizzle = true;
    if (o.profile == "fast") {
        if (!o.limitSet) o.limit = 15;
        if (!o.methodSet) o.stack.method = StackMethod::Mean;
        if (!o.registerSet) o.registerModel = "similarity";
        if (!o.backendSet) o.stack.backend = ComputeBackend::Auto;
        o.calib.downsample = 2;
        o.calib.maxCalibFrames = 8;
        if (!o.maxEdgeSet) o.maxEdge = 2560;
    } else if (o.profile == "standard") {
        o.calib.downsample = 1;
        o.calib.maxCalibFrames = 0;
        if (!o.maxEdgeSet) o.maxEdge = 0;
    } else if (o.profile == "max") {
        if (!o.iterationsSet) o.stack.iterations = 2;
        if (!o.registerSet) o.registerModel = "poly2";
        if (!o.methodSet) o.stack.method = StackMethod::SigmaClip;
        o.calib.downsample = 1;
        o.calib.maxCalibFrames = 0;
        if (!o.maxEdgeSet) o.maxEdge = 0;
    } else if (o.profile == "ultra") {
        if (!o.calibClipSet) o.calib.clippedMasters = true;
        if (!o.iterationsSet) o.stack.iterations = 3;
        if (!o.registerSet) o.registerModel = "poly3";
        if (!o.methodSet) o.stack.method = StackMethod::SigmaClip;
        if (!o.drizzleScaleSet) o.drizzleScale = 2;
        o.calib.downsample = 1;
        o.calib.maxCalibFrames = 0;
        if (!o.maxEdgeSet) o.maxEdge = 0;
    } else {
        err = "unknown profile: " + o.profile + " (use fast|standard|max|ultra)";
        return false;
    }
    return true;
}

bool parseGroupsList(const std::string& s, std::vector<int>& out) {
    out.clear();
    size_t start = 0;
    while (start <= s.size()) {
        size_t pos = s.find(',', start);
        if (pos == std::string::npos) pos = s.size();
        std::string part = s.substr(start, pos - start);
        if (part.empty()) return false;
        int v = 0;
        if (!parseInt(part, v)) return false;
        out.push_back(v);
        start = pos + 1;
    }
    return !out.empty();
}

int doStackHdr(const StackCliOptions& o);

int doStack(const StackCliOptions& o) {
    Session session;
    std::string err;
    if (!loadSession(o.manifest, session, err)) {
        std::cerr << "load manifest failed: " << err << "\n";
        return 1;
    }
    int groupId = o.group;
    if (groupId < 0) {
        if (session.groups.empty()) {
            std::cerr << "manifest has no lights groups; assign roles first\n";
            return 1;
        }
        groupId = session.groups.front().id;
    }
    const ExposureGroup* group = session.findGroup(groupId);
    if (!group) {
        std::cerr << "group " << groupId << " not found\n";
        return 1;
    }
    std::vector<int> lights = group->frames;
    if (o.limit > 0 && static_cast<int>(lights.size()) > o.limit) lights.resize(o.limit);
    if (lights.empty()) {
        std::cerr << "group has no frames\n";
        return 1;
    }
    std::error_code ec;
    fs::create_directories(o.outDir, ec);
    if (ec) {
        std::cerr << "cannot create output dir: " << o.outDir << ": " << ec.message() << "\n";
        return 1;
    }
    CalibrationOptions calib = o.calib;
    calib.cacheDir = o.outDir + "/cache";

    auto tTotal = std::chrono::steady_clock::now();
    std::cout << "session '" << session.name << "', group " << group->id << " (" << group->label << "), profile "
              << o.profile << ": " << lights.size() << " light frames\n";

    // 1. Calibration.
    auto t0 = std::chrono::steady_clock::now();
    CalibratedSet cset;
    int lastProgress = -1;
    if (!calibrateLights(session, lights, calib, cset, err, [&](int done, int total) {
            const int pct = total > 0 ? done * 100 / total : 100;
            if (pct / 10 != lastProgress / 10 && !o.quiet) {
                lastProgress = pct;
                std::cerr << "  calibrating: " << done << "/" << total << "\n";
            }
        })) {
        std::cerr << "calibration failed: " << err << "\n";
        return 1;
    }
    const double calibSec = secondsSince(t0);
    std::cout << "calibration: " << cset.summary << " (" << calibSec << " s)\n";
    const int W = cset.width, H = cset.height;

    // 2. Registration.
    t0 = std::chrono::steady_clock::now();
    int degree = 0;
    if (o.registerModel == "similarity") degree = 1;
    else if (o.registerModel == "poly2") degree = 2;
    else if (o.registerModel == "poly3") degree = 3;
    else if (o.registerModel == "none") degree = 0;
    else {
        std::cerr << "unknown register model: " << o.registerModel << "\n";
        return 2;
    }

    std::vector<StackFrame> framesToStack;
    json frameReports = json::array();
    if (degree == 0) {
        for (size_t i = 0; i < cset.files.size(); ++i) {
            StackFrame sf;
            sf.calibratedPath = cset.files[i];
            sf.frameWidth = W;
            sf.frameHeight = H;
            sf.warp = Warp::identity();
            framesToStack.push_back(sf);
        }
        std::cout << "registration: disabled (identity for all frames)\n";
    } else {
        // Detect stars once for every frame, then pick a reference frame that
        // matches the largest number of other frames (frames from a different
        // target are skipped automatically).
        std::vector<std::vector<Star>> allStars(cset.files.size());
        std::vector<MappedU16> starMaps(cset.files.size());
        for (size_t i = 0; i < cset.files.size(); ++i) {
            std::string e;
            if (!starMaps[i].open(cset.files[i], static_cast<size_t>(W) * H, e)) {
                std::cerr << "registration: cannot read calibrated frame " << i << ": " << e << "\n";
                continue;
            }
            allStars[i] = detectStars(starMaps[i].data(), W, H, cset.cfa);
        }
        const int nAll = static_cast<int>(cset.files.size());
        std::vector<int> candidates;
        candidates.push_back(0);
        // Add a couple of alternative references (frames with the most stars).
        for (int alt = 0; alt < 2; ++alt) {
            int bestIdx = -1;
            size_t bestCount = 0;
            for (int i = 0; i < nAll; ++i) {
                if (std::find(candidates.begin(), candidates.end(), i) != candidates.end()) continue;
                if (allStars[i].size() > bestCount) { bestCount = allStars[i].size(); bestIdx = i; }
            }
            if (bestIdx >= 0) candidates.push_back(bestIdx);
        }
        int bestRef = -1, bestOk = -1;
        std::vector<RegistrationResult> bestResults;
        for (int refIdx : candidates) {
            std::vector<RegistrationResult> results(nAll);
            int ok = 0;
            for (int i = 0; i < nAll; ++i) {
                if (i == refIdx) continue;
                if (allStars[refIdx].size() < 5 || allStars[i].size() < 5) continue;
                results[i] = registerStars(allStars[refIdx], allStars[i], W, H, degree, o.tolPx);
                if (results[i].ok) ++ok;
            }
            if (ok > bestOk) {
                bestOk = ok;
                bestRef = refIdx;
                bestResults = std::move(results);
            }
            if (ok >= std::max(1, (nAll - 1) / 2)) break;
        }
        (void)bestOk;
        if (bestRef < 0 || bestRef >= nAll) {
            std::cerr << "registration: reference selection failed\n";
            return 1;
        }
        struct QFrame {
            StackFrame sf;
            json report;
            bool ref = false;
            int inliers = 0;
            int checked = 0;
            double rms = 0.0;
            double rawWeight = 1.0;
        };
        std::vector<QFrame> qframes;
        {
            QFrame q;
            q.sf.calibratedPath = cset.files[bestRef];
            q.sf.frameWidth = W;
            q.sf.frameHeight = H;
            q.sf.warp = Warp::identity();
            q.report = {{"index", cset.lightFrameIndices[bestRef]}, {"method", "reference"},
                        {"stars", allStars[bestRef].size()}};
            q.ref = true;
            q.rawWeight = 1.0;
            qframes.push_back(q);
            std::cout << "  reference frame " << bestRef << " ("
                      << fs::path(session.frames[cset.lightFrameIndices[bestRef]].path).filename().string()
                      << "), stars: " << allStars[bestRef].size() << "\n";
        }
        for (int i = 0; i < nAll; ++i) {
            if (i == bestRef) continue;
            const RegistrationResult& rr = bestResults[i];
            const std::string fname = fs::path(session.frames[cset.lightFrameIndices[i]].path).filename().string();
            if (!rr.ok) {
                std::cout << "  frame " << i << " (" << fname << "): SKIPPED (" << rr.message << ")\n";
                continue;
            }
            QFrame q;
            q.sf.calibratedPath = cset.files[i];
            q.sf.frameWidth = W;
            q.sf.frameHeight = H;
            q.sf.warp = rr.warp;
            q.inliers = rr.inliers;
            q.checked = rr.checked;
            q.rms = rr.rms;
            q.rawWeight = frameQualityWeight(rr.inliers, rr.checked, rr.rms);
            q.report = {{"index", cset.lightFrameIndices[i]}, {"method", rr.method},
                        {"inliers", rr.inliers}, {"checked", rr.checked}, {"rms", rr.rms},
                        {"stars", allStars[i].size()},
                        {"warp", {{"degree", rr.warp.degree},
                                  {"ax", std::vector<double>(rr.warp.ax, rr.warp.ax + 10)},
                                  {"ay", std::vector<double>(rr.warp.ay, rr.warp.ay + 10)}}}};
            qframes.push_back(std::move(q));
            std::cout << "  frame " << i << " (" << fname << "): " << rr.method << ", inliers " << rr.inliers
                      << "/" << rr.checked << ", rms " << rr.rms << " px\n";
        }
        if (o.profile == "ultra" && qframes.size() >= 4) {
            auto medianOf = [](std::vector<double> v) {
                if (v.empty()) return 0.0;
                const size_t mid = v.size() / 2;
                std::nth_element(v.begin(), v.begin() + mid, v.end());
                return v[mid];
            };
            std::vector<double> inl, rmsv;
            for (const auto& q : qframes) {
                if (q.ref) continue;
                inl.push_back(q.inliers);
                rmsv.push_back(q.rms);
            }
            const double medInl = medianOf(inl);
            const double medRms = medianOf(rmsv);
            std::vector<QFrame> kept;
            kept.reserve(qframes.size());
            for (auto& q : qframes) {
                if (!q.ref && frameQualityOutlier(q.inliers, q.checked, q.rms, medInl, medRms)) {
                    const int f0 = q.report.value("index", -1);
                    std::cout << "  frame idx " << f0 << ": SKIPPED by Ultra quality gate (inliers "
                              << q.inliers << "/" << q.checked << ", rms " << q.rms << " px)\n";
                    continue;
                }
                kept.push_back(std::move(q));
            }
            if (kept.size() >= 3 && kept.size() < qframes.size()) {
                qframes.swap(kept);
            } else if (kept.size() >= 3) {
                qframes.swap(kept);
            }
            double meanW = 0.0;
            for (const auto& q : qframes) meanW += q.rawWeight;
            meanW /= static_cast<double>(qframes.size());
            if (meanW < 1e-6) meanW = 1.0;
            for (auto& q : qframes) {
                q.sf.weight = static_cast<float>(std::clamp(q.rawWeight / meanW, 0.1, 2.5));
                q.report["weight"] = q.sf.weight;
                q.report["quality_weight"] = q.rawWeight;
            }
        }
        for (auto& q : qframes) {
            framesToStack.push_back(std::move(q.sf));
            frameReports.push_back(std::move(q.report));
        }
        starMaps.clear();
        if (framesToStack.size() < 2) {
            std::cerr << "registration: fewer than 2 frames registered successfully\n";
            return 1;
        }
    }
    const double regSec = secondsSince(t0);
    std::cout << "registration: " << framesToStack.size() << "/" << cset.files.size() << " frames in " << regSec << " s\n";

    // 3. Stacking (standard CFA pull stack or Bayer drizzle RGB master).
    t0 = std::chrono::steady_clock::now();
    StackResult sr;
    DrizzleResult dr;
    bool useDrizzle = o.drizzle;
    int lastPct = -1;
    if (useDrizzle) {
        DrizzleParams dp;
        dp.pixfrac = o.drizzlePixfrac;
        dp.sigmaClip = o.drizzleSigma;
        dp.scale = o.drizzleScale;
        dp.threads = o.stack.threads;
        dp.cancel = o.stack.cancel;
        lastPct = -1;
        auto dzProg = [&](const DrizzleProgress& p) {
            const int pct = p.total > 0 ? p.done * 100 / p.total : 100;
            if (pct / 10 != lastPct / 10 && !o.quiet) {
                lastPct = pct;
                std::cerr << "  drizzling " << p.done << "/" << p.total << " (" << p.elapsedSec << " s)\n";
            }
        };
        bool dzOk = false;
        if (o.drizzleBackend == "gles") {
            dzOk = stackFramesDrizzleGles(framesToStack, W, H, cset.cfa, dp, dr, err, dzProg);
            if (!dzOk) {
                std::cerr << "drizzle GLES failed (" << err << "); falling back to CPU\n";
                err.clear();
                lastPct = -1;
                dzOk = stackFramesDrizzleCpu(framesToStack, W, H, cset.cfa, dp, dr, err, dzProg);
            }
        } else if (o.drizzleBackend == "vulkan") {
            dzOk = stackFramesDrizzleVulkan(framesToStack, W, H, cset.cfa, dp, dr, err, dzProg);
            if (!dzOk) {
                std::cerr << "drizzle Vulkan failed (" << err << "); falling back to CPU\n";
                err.clear();
                lastPct = -1;
                dzOk = stackFramesDrizzleCpu(framesToStack, W, H, cset.cfa, dp, dr, err, dzProg);
            }
        } else {
            dzOk = stackFramesDrizzleCpu(framesToStack, W, H, cset.cfa, dp, dr, err, dzProg);
        }
        if (!dzOk) {
            std::cerr << "drizzle failed: " << err << "\n";
            return 1;
        }
    } else if (!stackFrames(framesToStack, W, H, cset.cfa, o.stack, sr, err, [&](const StackProgress& p) {
            const int pct = p.strips > 0 ? p.strip * 100 / p.strips : 100;
            if (pct / 10 != lastPct / 10 && !o.quiet) {
                lastPct = pct;
                std::cerr << "  stacking " << p.strip << "/" << p.strips << " (" << p.elapsedSec << " s)\n";
            }
        })) {
        std::cerr << "stacking failed: " << err << "\n";
        return 1;
    }
    if (useDrizzle) {
        const double maxHole = std::max({dr.stats.holeFractionR, dr.stats.holeFractionG, dr.stats.holeFractionB});
        if (maxHole > 0.05) {
            std::cout << "drizzle: coverage too low (max holes " << (100.0 * maxHole)
                      << "%), falling back to bicubic CFA stack\n";
            useDrizzle = false;
            if (!stackFrames(framesToStack, W, H, cset.cfa, o.stack, sr, err, {})) {
                std::cerr << "stacking failed: " << err << "\n";
                return 1;
            }
        }
    }
    const double stackSec = secondsSince(t0);
    if (useDrizzle) {
        std::cout << "drizzle: " << dr.width << "x" << dr.height << ", pixfrac " << o.drizzlePixfrac << " kappa " << o.drizzleSigma
                  << ", backend=" << dr.backend
                  << ", holes R/G/B " << (100.0 * dr.stats.holeFractionR) << "%/"
                  << (100.0 * dr.stats.holeFractionG) << "%/" << (100.0 * dr.stats.holeFractionB)
                  << "%, mean weights " << dr.stats.meanWeightR << "/" << dr.stats.meanWeightG
                  << "/" << dr.stats.meanWeightB << ", " << stackSec << " s, backend=" << dr.backend << "\n";
    } else {
        size_t covered = 0;
        for (uint16_t c : sr.counts) if (c > 0) ++covered;
        std::cout << "stacking: " << W << "x" << H << ", coverage " << (100.0 * covered / (static_cast<double>(W) * H))
                  << "%, " << stackSec << " s, backend=" << sr.backendUsed << " [" << sr.backendInfo << "]\n";
    }

    // 4. Write master + metadata.
    const std::string masterFile = o.outDir + (useDrizzle ? "/master_rgb.f32" : "/master.f32");
    if (useDrizzle) {
        if (!writeFloat32(masterFile, dr.rgb.data(), dr.rgb.size(), err)) {
            std::cerr << err << "\n";
            return 1;
        }
    } else if (!writeFloat32(masterFile, sr.master.data(), sr.master.size(), err)) {
        std::cerr << err << "\n";
        return 1;
    }
    json meta;
    meta["version"] = 1;
    meta["width"] = useDrizzle ? dr.width : W;
    meta["height"] = useDrizzle ? dr.height : H;
    meta["cfa"] = cset.cfa.toString();
    meta["white"] = 1.0;
    meta["master_file"] = useDrizzle ? "master_rgb.f32" : "master.f32";
    meta["master_type"] = useDrizzle ? "rgb" : "cfa";
    if (useDrizzle) {
        meta["drizzle"] = {{"pixfrac", o.drizzlePixfrac}, {"sigma_clip", o.drizzleSigma}, {"scale", o.drizzleScale},
                           {"holes_r", dr.stats.holeFractionR}, {"holes_g", dr.stats.holeFractionG},
                           {"holes_b", dr.stats.holeFractionB},
                           {"mean_weight_r", dr.stats.meanWeightR},
                           {"mean_weight_g", dr.stats.meanWeightG},
                           {"mean_weight_b", dr.stats.meanWeightB},
                           {"holes_filled", dr.stats.holesFilled}};
    }
    meta["flip"] = cset.refInfo.flip;
    meta["camera"] = cameraName(cset.refInfo.make, cset.refInfo.model);
    meta["preMul"] = {cset.refInfo.preMul[0], cset.refInfo.preMul[1], cset.refInfo.preMul[2], cset.refInfo.preMul[3]};
    meta["rgbCam"] = {{cset.refInfo.rgbCam[0][0], cset.refInfo.rgbCam[0][1], cset.refInfo.rgbCam[0][2], cset.refInfo.rgbCam[0][3]},
                      {cset.refInfo.rgbCam[1][0], cset.refInfo.rgbCam[1][1], cset.refInfo.rgbCam[1][2], cset.refInfo.rgbCam[1][3]},
                      {cset.refInfo.rgbCam[2][0], cset.refInfo.rgbCam[2][1], cset.refInfo.rgbCam[2][2], cset.refInfo.rgbCam[2][3]}};
    meta["session"] = session.name;
    meta["group"] = {{"id", group->id}, {"label", group->label}, {"exposure", group->exposure}, {"iso", group->iso}};
    meta["calibration"] = {{"bias_frames", cset.nBias}, {"dark_frames", cset.nDark}, {"flat_frames", cset.nFlat},
                           {"hot_pixels", cset.nHotPixels}, {"downsample", o.calib.downsample},
                           {"max_calib_frames", o.calib.maxCalibFrames}};
    meta["profile"] = o.profile;
    meta["stack"] = {{"method", useDrizzle ? "drizzle" : (o.stack.method == StackMethod::Mean ? "mean" : o.stack.method == StackMethod::Median ? "median" : "sigma")},
                     {"kappa", o.stack.kappa}, {"iterations", o.stack.iterations},
                     {"frames_requested", lights.size()}, {"frames_used", framesToStack.size()},
                     {"pause_ms", o.stack.pauseMs},
                     {"backend_requested", useDrizzle ? o.drizzleBackend : backendToString(o.stack.backend)},
                     {"backend", useDrizzle ? dr.backend : sr.backendUsed},
                     {"backend_info", useDrizzle ? (dr.backend == "vulkan-drizzle" ? "Vulkan pull drizzle (mean only)" : (dr.backend == "gles-drizzle" ? "GLES pull drizzle (mean only)" : "CPU pull drizzle")) : sr.backendInfo}};
    meta["register"] = o.registerModel;
    meta["frames"] = frameReports;
    meta["timings"] = {{"calibration_s", calibSec}, {"registration_s", regSec}, {"stacking_s", stackSec}};
    {
        std::ofstream f(o.outDir + "/master.json");
        f << meta.dump(2) << "\n";
    }

    if (!o.keepCache) {
        std::error_code rec;
        fs::remove_all(calib.cacheDir, rec);
    }
    const size_t masterCount = useDrizzle ? dr.rgb.size() : sr.master.size();
    std::cout << "master: " << masterFile << " (" << masterCount * sizeof(float) / (1024.0 * 1024.0)
              << " MB), total " << secondsSince(tTotal) << " s\n";
    return 0;
}

// ---------------------------------------------------------------- HDR stack

namespace {

double hdrHeadroomWeight(double v) {
    if (v >= 0.999) return 0.005;
    if (v <= 0.85) return 1.0;
    const double t = (v - 0.85) / (0.999 - 0.85);
    const double s = t * t * (3.0 - 2.0 * t);
    return std::max(0.005, 1.0 - 0.995 * s);
}

struct HdrGroupState {
    const ExposureGroup* group = nullptr;
    std::vector<int> lights;
    CalibratedSet cset;
    double calibSec = 0.0;
    double stackSec = 0.0;
    double scale = 1.0;
    std::vector<StackFrame> frames;
    StackResult stackResult;
    int framesRequested = 0;
    int framesUsed = 0;
    std::string backendUsed;
    std::string backendInfo;
    json calibration = json::object();
};

}  // namespace

int doStackHdr(const StackCliOptions& o) {
    Session session;
    std::string err;
    if (!loadSession(o.manifest, session, err)) {
        std::cerr << "load manifest failed: " << err << "\n";
        return 1;
    }
    if (o.groups.size() < 2) {
        std::cerr << "HDR requires at least two exposure groups (--groups id1,id2)\n";
        return 2;
    }
    const size_t nGroups = o.groups.size();
    std::vector<HdrGroupState> gs(nGroups);
    for (size_t gi = 0; gi < nGroups; ++gi) {
        const ExposureGroup* g = session.findGroup(o.groups[gi]);
        if (!g) {
            std::cerr << "group " << o.groups[gi] << " not found\n";
            return 1;
        }
        gs[gi].group = g;
        gs[gi].lights = g->frames;
        if (o.limit > 0 && static_cast<int>(gs[gi].lights.size()) > o.limit)
            gs[gi].lights.resize(o.limit);
        gs[gi].framesRequested = static_cast<int>(gs[gi].lights.size());
        if (gs[gi].lights.empty()) {
            std::cerr << "group " << g->id << " has no frames\n";
            return 1;
        }
    }
    std::error_code ec;
    fs::create_directories(o.outDir, ec);
    if (ec) {
        std::cerr << "cannot create output dir: " << o.outDir << ": " << ec.message() << "\n";
        return 1;
    }

    auto tTotal = std::chrono::steady_clock::now();
    std::cout << "HDR session '" << session.name << "', profile " << o.profile << ", groups:";
    for (const auto& g : gs) std::cout << " " << g.group->id << " (" << g.group->label << ", " << g.lights.size()
                                        << " lights)";
    std::cout << "\n";

    // 1. Calibrate every group independently (darks/flats match each group's settings).
    double calibTotalSec = 0.0;
    for (size_t gi = 0; gi < nGroups; ++gi) {
        HdrGroupState& g = gs[gi];
        CalibrationOptions calib = o.calib;
        calib.cacheDir = o.outDir + "/cache_g" + std::to_string(g.group->id);
        const auto t0 = std::chrono::steady_clock::now();
        int lastProgress = -1;
        if (!calibrateLights(session, g.lights, calib, g.cset, err, [&](int done, int total) {
                const int pct = total > 0 ? done * 100 / total : 100;
                if (pct / 10 != lastProgress / 10 && !o.quiet) {
                    lastProgress = pct;
                    std::cerr << "  calibrating group " << g.group->id << ": " << done << "/" << total << "\n";
                }
            })) {
            std::cerr << "calibration failed for group " << g.group->id << ": " << err << "\n";
            return 1;
        }
        g.calibSec = secondsSince(t0);
        calibTotalSec += g.calibSec;
        if (gi == 0) {
            g.calibration = {{"bias_frames", g.cset.nBias}, {"dark_frames", g.cset.nDark}, {"flat_frames", g.cset.nFlat},
                             {"hot_pixels", g.cset.nHotPixels}, {"downsample", calib.downsample}};
        } else {
            g.calibration = {{"bias_frames", g.cset.nBias}, {"dark_frames", g.cset.nDark}, {"flat_frames", g.cset.nFlat},
                             {"hot_pixels", g.cset.nHotPixels}, {"downsample", calib.downsample}};
            if (g.cset.width != gs[0].cset.width || g.cset.height != gs[0].cset.height ||
                g.cset.cfa.toString() != gs[0].cset.cfa.toString()) {
                std::cerr << "HDR: group " << g.group->id
                          << " has different frame geometry/CFA than the first group; HDR requires the same camera "
                             "and calibration settings\n";
                return 1;
            }
        }
        std::cout << "group " << g.group->id << " (" << g.group->label << "): calibration: " << g.cset.summary
                  << " (" << g.calibSec << " s)\n";
    }
    const int W = gs[0].cset.width, H = gs[0].cset.height;
    const CfaPattern cfa = gs[0].cset.cfa;

    // 2. Register all frames of all groups to one common reference frame.
    const auto tReg0 = std::chrono::steady_clock::now();
    int degree = 0;
    if (o.registerModel == "similarity") degree = 1;
    else if (o.registerModel == "poly2") degree = 2;
    else if (o.registerModel == "poly3") degree = 3;
    else if (o.registerModel == "none") degree = 0;
    else {
        std::cerr << "unknown register model: " << o.registerModel << "\n";
        return 2;
    }
    struct FlatRef { int gi; int li; int sessionIndex; };
    std::vector<FlatRef> flat;
    for (size_t gi = 0; gi < nGroups; ++gi) {
        for (size_t li = 0; li < gs[gi].cset.files.size(); ++li)
            flat.push_back({static_cast<int>(gi), static_cast<int>(li), gs[gi].cset.lightFrameIndices[li]});
    }
    const int nAll = static_cast<int>(flat.size());
    std::vector<std::vector<Star>> allStars(nAll);
    {
        std::vector<MappedU16> starMaps(nAll);
        for (int i = 0; i < nAll; ++i) {
            const FlatRef& fr = flat[i];
            std::string e;
            if (!starMaps[i].open(gs[fr.gi].cset.files[fr.li], static_cast<size_t>(W) * H, e)) {
                std::cerr << "registration: cannot read calibrated frame: " << e << "\n";
                continue;
            }
            allStars[i] = detectStars(starMaps[i].data(), W, H, cfa);
        }
    }
    std::vector<RegistrationResult> bestResults(nAll);
    int bestRefFlat = -1;
    int bestOk = -1;
    json frameReports = json::array();
    if (degree == 0) {
        bestRefFlat = 0;
        for (int i = 0; i < nAll; ++i) {
            const FlatRef& fr = flat[i];
            StackFrame sf;
            sf.calibratedPath = gs[fr.gi].cset.files[fr.li];
            sf.frameWidth = W; sf.frameHeight = H;
            sf.warp = Warp::identity();
            gs[fr.gi].frames.push_back(sf);
        }
        std::cout << "registration: disabled (identity for all frames)\n";
    } else {
        // Candidate reference frames: first frame of the largest group first
        // (it usually represents the majority framing and gives full canvas
        // coverage in HDR), then first frames of the other groups, then a
        // couple of frames with the most detected stars.
        std::vector<int> groupOrder(nGroups);
        for (size_t gi = 0; gi < nGroups; ++gi) groupOrder[gi] = static_cast<int>(gi);
        std::sort(groupOrder.begin(), groupOrder.end(), [&](int a, int b) {
            return gs[a].lights.size() > gs[b].lights.size();
        });
        std::vector<int> candidates;
        for (int gi : groupOrder) {
            for (int i = 0; i < nAll; ++i)
                if (flat[i].gi == gi) { candidates.push_back(i); break; }
        }
        for (int alt = 0; alt < 2; ++alt) {
            int bestIdx = -1;
            size_t bestCount = 0;
            for (int i = 0; i < nAll; ++i) {
                if (std::find(candidates.begin(), candidates.end(), i) != candidates.end()) continue;
                if (allStars[i].size() > bestCount) { bestCount = allStars[i].size(); bestIdx = i; }
            }
            if (bestIdx >= 0) candidates.push_back(bestIdx);
        }
        for (int refIdx : candidates) {
            if (refIdx < 0 || allStars[refIdx].size() < 5) continue;
            std::vector<RegistrationResult> results(nAll);
            int ok = 0;
            for (int i = 0; i < nAll; ++i) {
                if (i == refIdx) continue;
                if (allStars[i].size() < 5) continue;
                results[i] = registerStars(allStars[refIdx], allStars[i], W, H, degree, o.tolPx);
                if (results[i].ok) ++ok;
            }
            if (ok > bestOk) {
                bestOk = ok;
                bestRefFlat = refIdx;
                bestResults = std::move(results);
            }
            if (ok >= std::max(1, (nAll - 1) / 2)) break;
        }
        if (bestRefFlat < 0) {
            std::cerr << "registration: reference selection failed\n";
            return 1;
        }
        auto fname = [&](int flatIdx) {
            return fs::path(session.frames[flat[flatIdx].sessionIndex].path).filename().string();
        };
        {
            const FlatRef& fr = flat[bestRefFlat];
            StackFrame sf;
            sf.calibratedPath = gs[fr.gi].cset.files[fr.li];
            sf.frameWidth = W; sf.frameHeight = H;
            sf.warp = Warp::identity();
            gs[fr.gi].frames.push_back(sf);
            frameReports.push_back({{"group", gs[fr.gi].group->id}, {"index", fr.sessionIndex}, {"method", "reference"},
                                    {"stars", allStars[bestRefFlat].size()}});
            std::cout << "  reference frame: group " << gs[fr.gi].group->id << " " << fname(bestRefFlat)
                      << ", stars: " << allStars[bestRefFlat].size() << "\n";
        }
        for (int i = 0; i < nAll; ++i) {
            if (i == bestRefFlat) continue;
            const FlatRef& fr = flat[i];
            const RegistrationResult& rr = bestResults[i];
            if (!rr.ok) {
                std::cout << "  frame group " << gs[fr.gi].group->id << " (" << fname(i) << "): SKIPPED (" << rr.message
                          << ")\n";
                continue;
            }
            StackFrame sf;
            sf.calibratedPath = gs[fr.gi].cset.files[fr.li];
            sf.frameWidth = W; sf.frameHeight = H;
            sf.warp = rr.warp;
            gs[fr.gi].frames.push_back(sf);
            std::cout << "  frame group " << gs[fr.gi].group->id << " (" << fname(i) << "): " << rr.method
                      << ", inliers " << rr.inliers << "/" << rr.checked << ", rms " << rr.rms << " px\n";
            json frep;
            frep["group"] = gs[fr.gi].group->id;
            frep["index"] = fr.sessionIndex;
            frep["method"] = rr.method;
            frep["inliers"] = rr.inliers;
            frep["checked"] = rr.checked;
            frep["rms"] = rr.rms;
            frep["stars"] = allStars[i].size();
            frep["warp"] = {{"degree", rr.warp.degree}, {"ax", std::vector<double>(rr.warp.ax, rr.warp.ax + 10)},
                            {"ay", std::vector<double>(rr.warp.ay, rr.warp.ay + 10)}};
            frameReports.push_back(frep);
        }
    }
    const double regSec = secondsSince(tReg0);
    for (size_t gi = 0; gi < nGroups; ++gi) {
        gs[gi].framesUsed = static_cast<int>(gs[gi].frames.size());
        std::cout << "registration: group " << gs[gi].group->id << ": " << gs[gi].framesUsed << "/"
                  << gs[gi].framesRequested << " frames\n";
        if (gs[gi].frames.empty()) {
            std::cerr << "HDR: group " << gs[gi].group->id << " has no frames registered to the common canvas\n";
            return 1;
        }
    }
    std::cout << "registration: " << regSec << " s\n";

    // 3. Canvas-first stacking of every group separately on the same canvas.
    double stackTotalSec = 0.0;
    for (size_t gi = 0; gi < nGroups; ++gi) {
        HdrGroupState& g = gs[gi];
        const auto t0 = std::chrono::steady_clock::now();
        int lastPct = -1;
        if (!stackFrames(g.frames, W, H, cfa, o.stack, g.stackResult, err, [&](const StackProgress& p) {
                const int pct = p.strips > 0 ? p.strip * 100 / p.strips : 100;
                if (pct / 10 != lastPct / 10 && !o.quiet) {
                    lastPct = pct;
                    std::cerr << "  stacking group " << g.group->id << ": " << p.strip << "/" << p.strips << " ("
                              << p.elapsedSec << " s)\n";
                }
            })) {
            std::cerr << "stacking failed for group " << g.group->id << ": " << err << "\n";
            return 1;
        }
        g.stackSec = secondsSince(t0);
        stackTotalSec += g.stackSec;
        g.backendUsed = g.stackResult.backendUsed;
        g.backendInfo = g.stackResult.backendInfo;
        std::cout << "group " << g.group->id << " stacking: " << W << "x" << H << ", " << g.framesUsed
                  << " frames, " << g.stackSec << " s, backend=" << g.backendUsed << " [" << g.backendInfo << "]\n";
    }

    // 4. Linear HDR blend in the common canvas. Group values are scaled to the
    // sensitivity (exposure * ISO) of the first group; saturated pixels are
    // smoothly down-weighted so the lower-gain/longer group fills bright cores.
    const double refSens = static_cast<double>(gs[0].group->exposure) * static_cast<double>(gs[0].group->iso);
    for (size_t gi = 0; gi < nGroups; ++gi) {
        const double sens = static_cast<double>(gs[gi].group->exposure) * static_cast<double>(gs[gi].group->iso);
        if (refSens > 0 && sens > 0) gs[gi].scale = refSens / sens;
        else gs[gi].scale = 1.0;
        if (gi == 0) gs[gi].scale = 1.0;
    }
    const size_t N = static_cast<size_t>(W) * H;
    StackResult hdr;
    hdr.canvas.width = W;
    hdr.canvas.height = H;
    hdr.cfa = cfa;
    hdr.master.assign(N, std::numeric_limits<float>::quiet_NaN());
    hdr.counts.assign(N, 0);
    hdr.backendUsed = gs[0].backendUsed;
    hdr.backendInfo = "HDR blend; " + gs[0].backendInfo;
    for (size_t i = 0; i < N; ++i) {
        double sum = 0.0, wsum = 0.0;
        uint32_t cntTotal = 0;
        for (size_t gi = 0; gi < nGroups; ++gi) {
            const StackResult& sr = gs[gi].stackResult;
            const float v = sr.master[i];
            if (std::isnan(v)) continue;
            const uint32_t c = sr.counts[i];
            if (c == 0) continue;
            const double vd = static_cast<double>(v);
            const double w = hdrHeadroomWeight(vd) * static_cast<double>(c);
            sum += vd * gs[gi].scale * w;
            wsum += w;
            cntTotal += c;
        }
        if (wsum > 0.0) {
            hdr.master[i] = static_cast<float>(sum / wsum);
            hdr.counts[i] = static_cast<uint16_t>(std::min<uint32_t>(cntTotal, 65535u));
        }
    }

    // 5. Write master + metadata (same format as single-group stack).
    const std::string masterFile = o.outDir + "/master.f32";
    if (!writeFloat32(masterFile, hdr.master.data(), hdr.master.size(), err)) {
        std::cerr << err << "\n";
        return 1;
    }
    const CalibratedSet& c0 = gs[0].cset;
    json meta;
    meta["version"] = 1;
    meta["width"] = W;
    meta["height"] = H;
    meta["cfa"] = cfa.toString();
    meta["white"] = 1.0;
    meta["master_file"] = "master.f32";
    meta["flip"] = c0.refInfo.flip;
    meta["camera"] = cameraName(c0.refInfo.make, c0.refInfo.model);
    meta["preMul"] = {c0.refInfo.preMul[0], c0.refInfo.preMul[1], c0.refInfo.preMul[2], c0.refInfo.preMul[3]};
    meta["rgbCam"] = {{c0.refInfo.rgbCam[0][0], c0.refInfo.rgbCam[0][1], c0.refInfo.rgbCam[0][2], c0.refInfo.rgbCam[0][3]},
                      {c0.refInfo.rgbCam[1][0], c0.refInfo.rgbCam[1][1], c0.refInfo.rgbCam[1][2], c0.refInfo.rgbCam[1][3]},
                      {c0.refInfo.rgbCam[2][0], c0.refInfo.rgbCam[2][1], c0.refInfo.rgbCam[2][2], c0.refInfo.rgbCam[2][3]}};
    meta["session"] = session.name;
    meta["profile"] = o.profile;
    meta["hdr"] = true;
    meta["hdr_reference_group"] = gs[0].group->id;
    meta["calibration"] = gs[0].calibration;
    json groupsJson = json::array();
    for (const auto& g : gs) {
        groupsJson.push_back({{"id", g.group->id}, {"label", g.group->label}, {"exposure", g.group->exposure},
                              {"iso", g.group->iso}, {"scale_to_reference", g.scale},
                              {"frames_requested", g.framesRequested}, {"frames_used", g.framesUsed},
                              {"calibration", g.calibration}, {"stack_backend", g.backendUsed},
                              {"stack_backend_info", g.backendInfo}, {"calib_s", g.calibSec}, {"stack_s", g.stackSec}});
    }
    meta["groups"] = groupsJson;
    meta["stack"] = {{"method", o.stack.method == StackMethod::Mean ? "mean" : o.stack.method == StackMethod::Median ? "median" : "sigma"},
                     {"kappa", o.stack.kappa}, {"iterations", o.stack.iterations},
                     {"backend_requested", backendToString(o.stack.backend)},
                     {"backend", hdr.backendUsed}, {"backend_info", hdr.backendInfo}};
    meta["register"] = o.registerModel;
    meta["frames"] = frameReports;
    meta["timings"] = {{"calibration_s", calibTotalSec}, {"registration_s", regSec}, {"stacking_s", stackTotalSec},
                       {"total_s", secondsSince(tTotal)}};
    {
        std::ofstream f(o.outDir + "/master.json");
        f << meta.dump(2) << "\n";
    }

    if (!o.keepCache) {
        for (size_t gi = 0; gi < nGroups; ++gi) {
            std::error_code rec;
            fs::remove_all(o.outDir + "/cache_g" + std::to_string(gs[gi].group->id), rec);
        }
    }
    std::cout << "master: " << masterFile << " (" << hdr.master.size() * sizeof(float) / (1024.0 * 1024.0)
              << " MB), total " << secondsSince(tTotal) << " s\n";
    return 0;
}

int cmdStack(const std::vector<std::string>& args) {
    StackCliOptions o;
    o.calib.darkMode = "match";
    o.calib.flatMode = "match";
    o.calib.biasMode = "all";
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto need = [&](const char* name) -> std::string {
            if (i + 1 >= args.size()) {
                std::cerr << "missing value for " << name << "\n";
                std::exit(2);
            }
            return args[++i];
        };
        if (a == "--out") o.outDir = need("--out");
        else if (a == "--group") { int v; if (!parseInt(need("--group"), v)) return 2; o.group = v; }
        else if (a == "--groups") {
            if (!parseGroupsList(need("--groups"), o.groups)) { std::cerr << "invalid --groups list\n"; return 2; }
        }
        else if (a == "--profile") o.profile = need("--profile");
        else if (a == "--limit") { int v; if (!parseInt(need("--limit"), v)) return 2; o.limit = v; o.limitSet = true; }
        else if (a == "--method") {
            std::string m = need("--method");
            if (m == "mean") o.stack.method = StackMethod::Mean;
            else if (m == "median") o.stack.method = StackMethod::Median;
            else if (m == "sigma") o.stack.method = StackMethod::SigmaClip;
            else { std::cerr << "unknown method: " << m << "\n"; return 2; }
            o.methodSet = true;
        }
        else if (a == "--kappa") { double v; if (!parseDouble(need("--kappa"), v)) return 2; o.stack.kappa = v; o.kappaSet = true; }
        else if (a == "--iterations") { int v; if (!parseInt(need("--iterations"), v)) return 2; o.stack.iterations = v; o.iterationsSet = true; }
        else if (a == "--register") { o.registerModel = need("--register"); o.registerSet = true; }
        else if (a == "--tol") { double v; if (!parseDouble(need("--tol"), v)) return 2; o.tolPx = v; }
        else if (a == "--dark") o.calib.darkMode = need("--dark");
        else if (a == "--flat") o.calib.flatMode = need("--flat");
        else if (a == "--bias") o.calib.biasMode = need("--bias");
        else if (a == "--calib-clip") { const std::string v = need("--calib-clip"); o.calib.clippedMasters = (v == "1" || v == "true" || v == "on"); o.calibClipSet = true; }
        else if (a == "--no-hotpixels") o.calib.hotPixels = false;
        else if (a == "--strip") { int v; if (!parseInt(need("--strip"), v)) return 2; o.stack.stripHeight = v; }
        else if (a == "--threads") { int v; if (!parseInt(need("--threads"), v)) return 2; o.stack.threads = v; }
        else if (a == "--pause-ms") { int v; if (!parseInt(need("--pause-ms"), v)) return 2; o.stack.pauseMs = v; }
        else if (a == "--backend") {
            const std::string b = need("--backend");
            if (b == "auto") o.stack.backend = ComputeBackend::Auto;
            else if (b == "cpu") o.stack.backend = ComputeBackend::CPU;
            else if (b == "vulkan") o.stack.backend = ComputeBackend::Vulkan;
            else if (b == "gles") o.stack.backend = ComputeBackend::OpenGLES;
            else { std::cerr << "unknown backend: " << b << "\n"; return 2; }
            o.backendSet = true;
        }
        else if (a == "--keep-cache") o.keepCache = true;
        else if (a == "--drizzle") { o.drizzle = true; o.drizzleSet = true; }
        else if (a == "--drizzle-pixfrac") { double v; if (!parseDouble(need("--drizzle-pixfrac"), v)) return 2; o.drizzlePixfrac = v; }
        else if (a == "--drizzle-sigma") { double v; if (!parseDouble(need("--drizzle-sigma"), v)) return 2; o.drizzleSigma = v; }
        else if (a == "--drizzle-scale") { int v; if (!parseInt(need("--drizzle-scale"), v)) return 2; o.drizzleScale = v; o.drizzleScaleSet = true; }
        else if (a == "--drizzle-backend") o.drizzleBackend = need("--drizzle-backend");
        else if (a == "--quiet") o.quiet = true;
        else if (a.rfind("--", 0) != 0 && o.manifest.empty()) o.manifest = a;
        else { std::cerr << "unknown argument: " << a << "\n"; return 2; }
    }
    if (o.manifest.empty() || o.outDir.empty()) {
        std::cerr << "usage: astro-cli stack <manifest.json> --out <dir> [options]\n";
        return 2;
    }
    std::string perr;
    if (!applyProfileDefaults(o, perr)) { std::cerr << perr << "\n"; return 2; }
    if (!o.groups.empty()) {
        if (o.groups.size() == 1) o.group = o.groups[0];
        else return doStackHdr(o);
    }
    return doStack(o);
}

// ---------------------------------------------------------------- develop

struct DevelopCliOptions {
    std::string masterJson, outTif, previewPpm;
    DevelopOptions dev;
};

int doDevelop(const DevelopCliOptions& o) {
    std::ifstream f(o.masterJson);
    if (!f) {
        std::cerr << "cannot open " << o.masterJson << "\n";
        return 1;
    }
    json meta;
    try {
        f >> meta;
    } catch (const std::exception& e) {
        std::cerr << "master.json parse error: " << e.what() << "\n";
        return 1;
    }
    const int W = meta.value("width", 0), H = meta.value("height", 0);
    CfaPattern cfa;
    if (W <= 0 || H <= 0 || !CfaPattern::fromString(meta.value("cfa", std::string()), cfa)) {
        std::cerr << "invalid master metadata (width/height/cfa)\n";
        return 1;
    }
    float preMul[4] = {1, 1, 1, 1};
    if (meta.contains("preMul") && meta["preMul"].is_array() && meta["preMul"].size() >= 4)
        for (int i = 0; i < 4; ++i) preMul[i] = meta["preMul"][i].get<float>();
    float rgbCam[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    if (meta.contains("rgbCam") && meta["rgbCam"].is_array()) {
        for (int y = 0; y < 3 && y < static_cast<int>(meta["rgbCam"].size()); ++y)
            for (int x = 0; x < 4 && x < static_cast<int>(meta["rgbCam"][y].size()); ++x)
                rgbCam[y][x] = meta["rgbCam"][y][x].get<float>();
    }
    const int flip = meta.value("flip", 0);
    const std::string masterFile = meta.value("master_file", std::string("master.f32"));
    fs::path masterPath = masterFile;
    if (masterPath.is_relative()) masterPath = fs::path(o.masterJson).parent_path() / masterPath;

    const bool rgbMaster = meta.value("master_type", std::string("cfa")) == "rgb";
    std::vector<float> master;
    std::string err;
    const size_t masterFloats = static_cast<size_t>(W) * H * (rgbMaster ? 3u : 1u);
    if (!readFloat32(masterPath.string(), master, masterFloats, err)) {
        std::cerr << err << "\n";
        return 1;
    }
    int mW = W, mH = H;
    DevelopOptions devOpts = o.dev;
    bool rgbDownsampled = false;
    const int dzScaleMeta = (meta.contains("drizzle") && meta["drizzle"].is_object())
                                ? meta["drizzle"].value("scale", 1) : 1;
    int calibDown = 1;
    if (meta.contains("calibration") && meta["calibration"].is_object())
        calibDown = std::max(1, meta["calibration"].value("downsample", 1));
    const double logicalOrigLong =
        static_cast<double>(std::max(W, H)) / static_cast<double>(std::max(1, dzScaleMeta)) *
        static_cast<double>(calibDown);
    if (rgbMaster && devOpts.maxEdge > 0 && std::max(mW, mH) > devOpts.maxEdge) {
        int oriW = mW, oriH = mH;
        if (flip & 4) std::swap(oriW, oriH);
        const double sc = static_cast<double>(devOpts.maxEdge) / static_cast<double>(std::max(oriW, oriH));
        const int toW = std::max(1, static_cast<int>(std::lround(oriW * sc)));
        const int toH = std::max(1, static_cast<int>(std::lround(oriH * sc)));
        const int rw = (flip & 4) ? toH : toW;
        const int rh = (flip & 4) ? toW : toH;
        if (rw != mW || rh != mH) {
            std::vector<float> small(static_cast<size_t>(rw) * rh * 3);
            for (int y = 0; y < rh; ++y) {
                const int sy0 = static_cast<int>(static_cast<long long>(y) * mH / rh);
                const int sy1 = std::max(sy0 + 1, static_cast<int>(static_cast<long long>(y + 1) * mH / rh));
                for (int x = 0; x < rw; ++x) {
                    const int sx0 = static_cast<int>(static_cast<long long>(x) * mW / rw);
                    const int sx1 = std::max(sx0 + 1, static_cast<int>(static_cast<long long>(x + 1) * mW / rw));
                    double sr = 0.0, sg = 0.0, sb = 0.0; int cnt = 0;
                    for (int yy = sy0; yy < std::min(sy1, mH); ++yy) {
                        const size_t row = static_cast<size_t>(yy) * mW;
                        for (int xx = sx0; xx < std::min(sx1, mW); ++xx) {
                            const size_t si = (row + xx) * 3;
                            sr += master[si]; sg += master[si + 1]; sb += master[si + 2]; ++cnt;
                        }
                    }
                    const size_t di = (static_cast<size_t>(y) * rw + x) * 3;
                    if (cnt > 0) { small[di] = static_cast<float>(sr / cnt); small[di + 1] = static_cast<float>(sg / cnt); small[di + 2] = static_cast<float>(sb / cnt); }
                }
            }
            master.swap(small);
            mW = rw; mH = rh;
            rgbDownsampled = true;
        }
    }
    if (rgbMaster) {
        devOpts.maxEdge = 0; // RGB preview/export uses streaming develop at W x H
        if (!rgbDownsampled && dzScaleMeta >= 2) devOpts.kernelScale = 2;
        devOpts.finishScale = std::clamp(
            static_cast<double>(std::max(mW, mH)) / logicalOrigLong, 0.05, 4.0);
    } else {
        int oriW = W, oriH = H;
        if (flip & 4) std::swap(oriW, oriH);
        int outLong = std::max(oriW, oriH);
        if (devOpts.maxEdge > 0 && outLong > devOpts.maxEdge) {
            const double sc = static_cast<double>(devOpts.maxEdge) / static_cast<double>(outLong);
            outLong = std::max(std::max(1, static_cast<int>(std::lround(oriW * sc))),
                               std::max(1, static_cast<int>(std::lround(oriH * sc))));
        }
        devOpts.finishScale = std::clamp(static_cast<double>(outLong) / logicalOrigLong, 0.05, 4.0);
    }
    auto t0 = std::chrono::steady_clock::now();
    DevelopResult res;
    bool devOk = false;
    if (rgbMaster) {
        const bool need16 = !o.outTif.empty();
        const bool need8 = !o.previewPpm.empty();
        if (need16 || need8) devOk = true;
        if (need16) {
            std::vector<uint16_t> r16;
            int w = 0, h = 0;
            DevelopResult info;
            devOk = developMasterRgbToRgb16(master, mW, mH, preMul, rgbCam, flip, devOpts, r16, w, h, info, err);
            if (devOk) {
                res = std::move(info);
                res.width = w;
                res.height = h;
                res.rgb16 = std::move(r16);
            }
        }
        if (devOk && need8) {
            std::vector<uint8_t> rgba;
            int w = 0, h = 0;
            DevelopResult info;
            devOk = developMasterRgbToRgba8(master, mW, mH, preMul, rgbCam, flip, devOpts, rgba, w, h, info, err);
            if (devOk) {
                if (res.width == 0) {
                    res = std::move(info);
                    res.width = w;
                    res.height = h;
                }
                res.rgb8.resize(static_cast<size_t>(w) * h * 3);
                for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
                    res.rgb8[i * 3 + 0] = rgba[i * 4 + 0];
                    res.rgb8[i * 3 + 1] = rgba[i * 4 + 1];
                    res.rgb8[i * 3 + 2] = rgba[i * 4 + 2];
                }
            }
        }
        if (!need16 && !need8) {
            devOk = developMasterRgb(master, mW, mH, preMul, rgbCam, flip, devOpts, res, err);
        }
    } else {
        devOk = developMaster(master, mW, mH, cfa, preMul, rgbCam, flip, devOpts, res, err);
    }
    if (!devOk) {
        std::cerr << "develop failed: " << err << "\n";
        return 1;
    }
    const double sec = secondsSince(t0);
    if (!o.outTif.empty() && !writeTiff16(o.outTif, res.rgb16.data(), res.width, res.height, err)) {
        std::cerr << err << "\n";
        return 1;
    }
    if (!o.previewPpm.empty() && !writePpm8(o.previewPpm, res.rgb8.data(), res.width, res.height, err)) {
        std::cerr << err << "\n";
        return 1;
    }
    std::cout << "developed " << res.width << "x" << res.height << " in " << sec << " s"
              << " | wb=" << o.dev.wb << " gains R=" << res.wbGains[0] << " B=" << res.wbGains[2]
              << " | black=" << res.blackPoint << " white=" << res.whitePoint;
    if (o.dev.stretch == "ghs")
        std::cout << " ghs D=" << o.dev.ghsD << " SP=" << o.dev.ghsSp << " b=" << o.dev.ghsB;
    else if (o.dev.stretch == "mtf")
        std::cout << " mtf=" << o.dev.mtfMidtone;
    else
        std::cout << " asinh=" << res.asinhK;
    std::cout << " (" << o.dev.stretch << " auto med=" << res.autoMedian << " sigma=" << res.autoSigma << ")\n";
    if (!o.outTif.empty()) std::cout << "  TIFF16: " << o.outTif << "\n";
    if (!o.previewPpm.empty()) std::cout << "  preview: " << o.previewPpm << "\n";
    return 0;
}

int cmdDevelop(const std::vector<std::string>& args, bool printHelp = true) {
    DevelopCliOptions o;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto need = [&](const char* name) -> std::string {
            if (i + 1 >= args.size()) {
                std::cerr << "missing value for " << name << "\n";
                std::exit(2);
            }
            return args[++i];
        };
        if (a == "--out") o.outTif = need("--out");
        else if (a == "--preview") o.previewPpm = need("--preview");
        else if (a == "--wb") o.dev.wb = need("--wb");
        else if (a == "--demosaic") o.dev.demosaic = need("--demosaic");
        else if (a == "--stretch") o.dev.stretch = need("--stretch");
        else if (a == "--asinh") { double v; if (!parseDouble(need("--asinh"), v)) return 2; o.dev.asinhK = v; }
        else if (a == "--mtf") { double v; if (!parseDouble(need("--mtf"), v)) return 2; o.dev.mtfMidtone = v; }
        else if (a == "--ghs-d") { double v; if (!parseDouble(need("--ghs-d"), v)) return 2; o.dev.ghsD = v; }
        else if (a == "--ghs-b") { double v; if (!parseDouble(need("--ghs-b"), v)) return 2; o.dev.ghsB = v; }
        else if (a == "--ghs-sp") { double v; if (!parseDouble(need("--ghs-sp"), v)) return 2; o.dev.ghsSp = v; }
        else if (a == "--ghs-lp") { double v; if (!parseDouble(need("--ghs-lp"), v)) return 2; o.dev.ghsLp = v; }
        else if (a == "--ghs-hp") { double v; if (!parseDouble(need("--ghs-hp"), v)) return 2; o.dev.ghsHp = v; }
        else if (a == "--dbe") o.dev.removeGradient = true;
        else if (a == "--sharpen") { double v; if (!parseDouble(need("--sharpen"), v)) return 2; o.dev.sharpen = v; }
        else if (a == "--chroma-denoise") { double v; if (!parseDouble(need("--chroma-denoise"), v)) return 2; o.dev.chromaDenoise = v; }
        else if (a == "--luma-denoise") { double v; if (!parseDouble(need("--luma-denoise"), v)) return 2; o.dev.lumaDenoise = v; }
        else if (a == "--sharpen-wide") { double v; if (!parseDouble(need("--sharpen-wide"), v)) return 2; o.dev.sharpenWide = v; }
        else if (a == "--local-contrast") { double v; if (!parseDouble(need("--local-contrast"), v)) return 2; o.dev.localContrast = v; }
        else if (a == "--saturation") { double v; if (!parseDouble(need("--saturation"), v)) return 2; o.dev.saturation = v; }
        else if (a == "--star-sharpen") { double v; if (!parseDouble(need("--star-sharpen"), v)) return 2; o.dev.starSharpen = v; }
        else if (a == "--mask-sensitivity") { double v; if (!parseDouble(need("--mask-sensitivity"), v)) return 2; o.dev.maskSensitivity = v; }
        else if (a == "--show-masks") o.dev.showMasks = true;
        else if (a == "--black") { double v; if (!parseDouble(need("--black"), v)) return 2; o.dev.blackPoint = v; }
        else if (a == "--white") { double v; if (!parseDouble(need("--white"), v)) return 2; o.dev.whitePoint = v; }
        else if (a == "--max-edge") { int v; if (!parseInt(need("--max-edge"), v)) return 2; o.dev.maxEdge = v; }
        else if (a == "--finish-threads") { int v; if (!parseInt(need("--finish-threads"), v)) return 2; o.dev.finishThreads = v; }
        else if (a.rfind("--", 0) != 0 && o.masterJson.empty()) o.masterJson = a;
        else { std::cerr << "unknown argument: " << a << "\n"; return 2; }
    }
    if (o.masterJson.empty() || (o.outTif.empty() && o.previewPpm.empty())) {
        if (printHelp) std::cerr << "usage: astro-cli develop <master.json> --out <file.tif> [--preview <file.ppm>] [options]\n";
        return 2;
    }
    return doDevelop(o);
}

int cmdRun(const std::vector<std::string>& args) {
    StackCliOptions so;
    DevelopCliOptions dopt;
    so.calib.darkMode = "match";
    so.calib.flatMode = "match";
    so.calib.biasMode = "all";
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto need = [&](const char* name) -> std::string {
            if (i + 1 >= args.size()) {
                std::cerr << "missing value for " << name << "\n";
                std::exit(2);
            }
            return args[++i];
        };
        if (a == "--out") so.outDir = need("--out");
        else if (a == "--group") { int v; if (!parseInt(need("--group"), v)) return 2; so.group = v; }
        else if (a == "--groups") {
            if (!parseGroupsList(need("--groups"), so.groups)) { std::cerr << "invalid --groups list\n"; return 2; }
        }
        else if (a == "--profile") so.profile = need("--profile");
        else if (a == "--limit") { int v; if (!parseInt(need("--limit"), v)) return 2; so.limit = v; so.limitSet = true; }
        else if (a == "--method") {
            std::string m = need("--method");
            if (m == "mean") so.stack.method = StackMethod::Mean;
            else if (m == "median") so.stack.method = StackMethod::Median;
            else if (m == "sigma") so.stack.method = StackMethod::SigmaClip;
            else return 2;
            so.methodSet = true;
        }
        else if (a == "--kappa") { double v; if (!parseDouble(need("--kappa"), v)) return 2; so.stack.kappa = v; so.kappaSet = true; }
        else if (a == "--iterations") { int v; if (!parseInt(need("--iterations"), v)) return 2; so.stack.iterations = v; so.iterationsSet = true; }
        else if (a == "--register") { so.registerModel = need("--register"); so.registerSet = true; }
        else if (a == "--tol") { double v; if (!parseDouble(need("--tol"), v)) return 2; so.tolPx = v; }
        else if (a == "--dark") so.calib.darkMode = need("--dark");
        else if (a == "--flat") so.calib.flatMode = need("--flat");
        else if (a == "--bias") so.calib.biasMode = need("--bias");
        else if (a == "--calib-clip") { const std::string v = need("--calib-clip"); so.calib.clippedMasters = (v == "1" || v == "true" || v == "on"); so.calibClipSet = true; }
        else if (a == "--no-hotpixels") so.calib.hotPixels = false;
        else if (a == "--strip") { int v; if (!parseInt(need("--strip"), v)) return 2; so.stack.stripHeight = v; }
        else if (a == "--threads") { int v; if (!parseInt(need("--threads"), v)) return 2; so.stack.threads = v; }
        else if (a == "--pause-ms") { int v; if (!parseInt(need("--pause-ms"), v)) return 2; so.stack.pauseMs = v; }
        else if (a == "--backend") {
            const std::string b = need("--backend");
            if (b == "auto") so.stack.backend = ComputeBackend::Auto;
            else if (b == "cpu") so.stack.backend = ComputeBackend::CPU;
            else if (b == "vulkan") so.stack.backend = ComputeBackend::Vulkan;
            else if (b == "gles") so.stack.backend = ComputeBackend::OpenGLES;
            else { std::cerr << "unknown backend: " << b << "\n"; return 2; }
            so.backendSet = true;
        }
        else if (a == "--keep-cache") so.keepCache = true;
        else if (a == "--drizzle") { so.drizzle = true; so.drizzleSet = true; }
        else if (a == "--drizzle-pixfrac") { double v; if (!parseDouble(need("--drizzle-pixfrac"), v)) return 2; so.drizzlePixfrac = v; }
        else if (a == "--drizzle-sigma") { double v; if (!parseDouble(need("--drizzle-sigma"), v)) return 2; so.drizzleSigma = v; }
        else if (a == "--drizzle-scale") { int v; if (!parseInt(need("--drizzle-scale"), v)) return 2; so.drizzleScale = v; so.drizzleScaleSet = true; }
        else if (a == "--drizzle-backend") so.drizzleBackend = need("--drizzle-backend");
        else if (a == "--wb") dopt.dev.wb = need("--wb");
        else if (a == "--stretch") dopt.dev.stretch = need("--stretch");
        else if (a == "--asinh") { double v; if (!parseDouble(need("--asinh"), v)) return 2; dopt.dev.asinhK = v; }
        else if (a == "--mtf") { double v; if (!parseDouble(need("--mtf"), v)) return 2; dopt.dev.mtfMidtone = v; }
        else if (a == "--ghs-d") { double v; if (!parseDouble(need("--ghs-d"), v)) return 2; dopt.dev.ghsD = v; }
        else if (a == "--ghs-b") { double v; if (!parseDouble(need("--ghs-b"), v)) return 2; dopt.dev.ghsB = v; }
        else if (a == "--ghs-sp") { double v; if (!parseDouble(need("--ghs-sp"), v)) return 2; dopt.dev.ghsSp = v; }
        else if (a == "--ghs-lp") { double v; if (!parseDouble(need("--ghs-lp"), v)) return 2; dopt.dev.ghsLp = v; }
        else if (a == "--ghs-hp") { double v; if (!parseDouble(need("--ghs-hp"), v)) return 2; dopt.dev.ghsHp = v; }
        else if (a == "--dbe") dopt.dev.removeGradient = true;
        else if (a == "--sharpen") { double v; if (!parseDouble(need("--sharpen"), v)) return 2; dopt.dev.sharpen = v; }
        else if (a == "--chroma-denoise") { double v; if (!parseDouble(need("--chroma-denoise"), v)) return 2; dopt.dev.chromaDenoise = v; }
        else if (a == "--luma-denoise") { double v; if (!parseDouble(need("--luma-denoise"), v)) return 2; dopt.dev.lumaDenoise = v; }
        else if (a == "--sharpen-wide") { double v; if (!parseDouble(need("--sharpen-wide"), v)) return 2; dopt.dev.sharpenWide = v; }
        else if (a == "--local-contrast") { double v; if (!parseDouble(need("--local-contrast"), v)) return 2; dopt.dev.localContrast = v; }
        else if (a == "--saturation") { double v; if (!parseDouble(need("--saturation"), v)) return 2; dopt.dev.saturation = v; }
        else if (a == "--star-sharpen") { double v; if (!parseDouble(need("--star-sharpen"), v)) return 2; dopt.dev.starSharpen = v; }
        else if (a == "--mask-sensitivity") { double v; if (!parseDouble(need("--mask-sensitivity"), v)) return 2; dopt.dev.maskSensitivity = v; }
        else if (a == "--show-masks") dopt.dev.showMasks = true;
        else if (a == "--black") { double v; if (!parseDouble(need("--black"), v)) return 2; dopt.dev.blackPoint = v; }
        else if (a == "--white") { double v; if (!parseDouble(need("--white"), v)) return 2; dopt.dev.whitePoint = v; }
        else if (a == "--max-edge") { int v; if (!parseInt(need("--max-edge"), v)) return 2; so.maxEdge = v; so.maxEdgeSet = true; }
        else if (a == "--finish-threads") { int v; if (!parseInt(need("--finish-threads"), v)) return 2; dopt.dev.finishThreads = v; }
        else if (a.rfind("--", 0) != 0 && so.manifest.empty()) so.manifest = a;
        else { std::cerr << "unknown argument: " << a << "\n"; return 2; }
    }
    if (so.manifest.empty() || so.outDir.empty()) {
        std::cerr << "usage: astro-cli run <manifest.json> --out <dir> [options]\n";
        return 2;
    }
    std::string perr;
    if (!applyProfileDefaults(so, perr)) { std::cerr << perr << "\n"; return 2; }
    dopt.dev.maxEdge = so.maxEdge;
    int rc;
    if (!so.groups.empty() && so.groups.size() > 1) rc = doStackHdr(so);
    else {
        if (!so.groups.empty()) so.group = so.groups[0];
        rc = doStack(so);
    }
    if (rc != 0) return rc;
    dopt.masterJson = so.outDir + "/master.json";
    dopt.outTif = so.outDir + "/master.tif";
    dopt.previewPpm = so.outDir + "/master.ppm";
    return doDevelop(dopt);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage();
        return 2;
    }
    std::string cmd = argv[1];
    std::vector<std::string> args;
    for (int i = 2; i < argc; ++i) args.emplace_back(argv[i]);
    try {
        if (cmd == "inspect") return cmdInspect(args);
        if (cmd == "scan") return cmdScan(args);
        if (cmd == "role") return cmdRole(args);
        if (cmd == "stack") return cmdStack(args);
        if (cmd == "develop") return cmdDevelop(args);
        if (cmd == "run") return cmdRun(args);
        if (cmd == "help" || cmd == "--help" || cmd == "-h") {
            printUsage();
            return 0;
        }
        std::cerr << "unknown command: " << cmd << "\n";
        printUsage();
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "fatal: " << e.what() << "\n";
        return 1;
    }
}
