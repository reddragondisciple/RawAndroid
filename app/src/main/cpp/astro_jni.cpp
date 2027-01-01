// JNI bridge between the Android app and astro-core (M4).
// Handles scanning of SAF-selected RAW files (via /proc/self/fd paths),
// the full calibration -> registration -> stacking -> HDR pipeline with
// progress/cancellation, and low-memory develop to Bitmap.
#include <jni.h>
#include <android/bitmap.h>
#include <android/log.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "astro/calibration.h"
#include "astro/canvas.h"
#include "astro/develop.h"
#include "astro/drizzle.h"
#include "astro/image_io.h"
#include "astro/mmap_file.h"
#include "astro/registration.h"
#include "astro/session.h"
#include "astro/stack.h"
#include "astro/types.h"

using nlohmann::json;
namespace fs = std::filesystem;
using namespace astro;

namespace {

std::mutex g_errMutex;
std::string g_lastError;
std::atomic<bool> g_cancel{false};

void setError(const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_errMutex);
    g_lastError = msg;
    __android_log_print(ANDROID_LOG_ERROR, "AstroEngine", "%s", msg.c_str());
}

double secondsSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

std::string jstr(JNIEnv* env, jstring s) {
    if (!s) return std::string();
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
}

jstring toJstr(JNIEnv* env, const std::string& s) {
    return env->NewStringUTF(s.c_str());
}

struct ProgressBridge {
    JNIEnv* env = nullptr;
    jobject obj = nullptr;
    jmethodID mid = nullptr;
    int lastStage = -1;
    bool valid() const { return env && obj && mid; }
    void send(int stage, int done, int total, const std::string& msg = std::string()) const {
        if (!valid()) return;
        jstring jm = env->NewStringUTF(msg.c_str());
        env->CallVoidMethod(obj, mid, stage, done, total, jm);
        env->DeleteLocalRef(jm);
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
};

bool parseBackend(const std::string& s, ComputeBackend& out) {
    if (s == "cpu") { out = ComputeBackend::CPU; return true; }
    if (s == "vulkan") { out = ComputeBackend::Vulkan; return true; }
    if (s == "gles") { out = ComputeBackend::OpenGLES; return true; }
    if (s == "auto" || s.empty()) { out = ComputeBackend::Auto; return true; }
    return false;
}

std::string roleString(Role r) { return roleToString(r); }

json frameReportFor(const Session& session, int sessionIndex, const RegistrationResult* rr, int stars) {
    json fr;
    fr["index"] = sessionIndex;
    if (rr) {
        fr["method"] = rr->method;
        fr["inliers"] = rr->inliers;
        fr["checked"] = rr->checked;
        fr["rms"] = rr->rms;
        fr["stars"] = stars;
        fr["warp"] = {{"degree", rr->warp.degree},
                      {"ax", std::vector<double>(rr->warp.ax, rr->warp.ax + 10)},
                      {"ay", std::vector<double>(rr->warp.ay, rr->warp.ay + 10)}};
    } else {
        fr["method"] = "reference";
        fr["stars"] = stars;
    }
    return fr;
}

double hdrHeadroomWeight(double v) {
    if (v >= 0.999) return 0.005;
    if (v <= 0.85) return 1.0;
    const double t = (v - 0.85) / (0.999 - 0.85);
    const double s = t * t * (3.0 - 2.0 * t);
    return std::max(0.005, 1.0 - 0.995 * s);
}

struct GroupWork {
    const ExposureGroup* group = nullptr;
    std::vector<int> lights;
    CalibratedSet cset;
    double calibSec = 0.0;
    double stackSec = 0.0;
    double scale = 1.0;
    std::vector<StackFrame> frames;
    StackResult sresult;
    int requested = 0;
    int used = 0;
    json calibration = json::object();
};

std::string buildMasterJson(const Session& session, const std::vector<GroupWork>& gs, bool hdr,
                            const std::string& profile, int exportMaxEdge, const std::string& registerModel,
                            const std::string& methodName, double kappa, int iterations, int pauseMs,
                            const std::string& backendRequested, const std::string& backendUsed,
                            const std::string& backendInfo, double calibSec, double regSec,
                            double stackSec, double totalSec, const json& frameReports, int W, int H,
                            const CfaPattern& cfa, const std::string& masterFile, json& outMeta,
                            const std::string& masterFileName = "master.f32",
                            const std::string& masterType = "cfa",
                            const json& drizzleJson = json()) {
    const CalibratedSet& c0 = gs[0].cset;
    json meta;
    meta["version"] = 1;
    meta["width"] = W;
    meta["height"] = H;
    meta["cfa"] = cfa.toString();
    meta["white"] = 1.0;
    meta["master_file"] = masterFileName;
    meta["master_type"] = masterType;
    if (!drizzleJson.is_null()) meta["drizzle"] = drizzleJson;
    meta["flip"] = c0.refInfo.flip;
    meta["camera"] = cameraName(c0.refInfo.make, c0.refInfo.model);
    meta["preMul"] = {c0.refInfo.preMul[0], c0.refInfo.preMul[1], c0.refInfo.preMul[2], c0.refInfo.preMul[3]};
    meta["rgbCam"] = {{c0.refInfo.rgbCam[0][0], c0.refInfo.rgbCam[0][1], c0.refInfo.rgbCam[0][2], c0.refInfo.rgbCam[0][3]},
                      {c0.refInfo.rgbCam[1][0], c0.refInfo.rgbCam[1][1], c0.refInfo.rgbCam[1][2], c0.refInfo.rgbCam[1][3]},
                      {c0.refInfo.rgbCam[2][0], c0.refInfo.rgbCam[2][1], c0.refInfo.rgbCam[2][2], c0.refInfo.rgbCam[2][3]}};
    meta["session"] = session.name;
    meta["profile"] = profile;
    meta["export_max_edge"] = exportMaxEdge;
    meta["hdr"] = hdr;
    meta["calibration"] = gs[0].calibration;
    json groupsJson = json::array();
    for (const auto& g : gs) {
        groupsJson.push_back({{"id", g.group->id}, {"label", g.group->label}, {"exposure", g.group->exposure},
                              {"iso", g.group->iso}, {"scale_to_reference", g.scale},
                              {"frames_requested", g.requested}, {"frames_used", g.used},
                              {"calibration", g.calibration}, {"stack_backend", g.sresult.backendUsed},
                              {"stack_backend_info", g.sresult.backendInfo}, {"calib_s", g.calibSec},
                              {"stack_s", g.stackSec}});
    }
    meta["groups"] = groupsJson;
    if (!hdr) {
        meta["group"] = {{"id", gs[0].group->id}, {"label", gs[0].group->label},
                         {"exposure", gs[0].group->exposure}, {"iso", gs[0].group->iso}};
    } else {
        meta["hdr_reference_group"] = gs[0].group->id;
    }
    meta["stack"] = {{"method", methodName}, {"kappa", kappa}, {"iterations", iterations},
                     {"pause_ms", pauseMs},
                     {"backend_requested", backendRequested}, {"backend", backendUsed},
                     {"backend_info", backendInfo}};
    meta["register"] = registerModel;
    meta["frames"] = frameReports;
    meta["timings"] = {{"calibration_s", calibSec}, {"registration_s", regSec}, {"stacking_s", stackSec},
                       {"total_s", totalSec}};
    outMeta = meta;
    std::ofstream f(masterFile.empty() ? "" : (fs::path(masterFile).parent_path() / "master.json").string());
    if (!f) return "cannot write master.json";
    f << meta.dump(2) << "\n";
    if (!f) return "write master.json failed";
    return std::string();
}

bool runPipeline(const Session& session, const json& opts, const std::string& outDir,
                 const ProgressBridge& cb, json& resultJson) {
    g_cancel.store(false);
    const auto tTotal = std::chrono::steady_clock::now();
    std::string err;

    const std::string profile = opts.value("profile", std::string("standard"));
    const bool fast = profile == "fast";
    const bool ultra = profile == "ultra";
    const bool maximum = profile == "max" || ultra;
    const std::string backendStr = opts.value("backend", std::string("auto"));
    ComputeBackend backend = ComputeBackend::Auto;
    if (!parseBackend(backendStr, backend)) {
        setError("unknown backend: " + backendStr);
        return false;
    }
    std::string methodStr = opts.value("method", std::string("auto"));
    StackMethod method = StackMethod::SigmaClip;
    if (methodStr == "auto") method = fast ? StackMethod::Mean : StackMethod::SigmaClip;
    else if (methodStr == "mean") method = StackMethod::Mean;
    else if (methodStr == "median") method = StackMethod::Median;
    else if (methodStr == "sigma") method = StackMethod::SigmaClip;
    else {
        setError("unknown method: " + methodStr);
        return false;
    }
    const std::string methodName = method == StackMethod::Mean ? "mean" : (method == StackMethod::Median ? "median" : "sigma");
    std::string registerModel = opts.value(
        "register", ultra ? std::string("poly3") : (maximum ? std::string("poly2") : std::string("similarity")));
    int degree = 1;
    if (registerModel == "similarity") degree = 1;
    else if (registerModel == "poly2") degree = 2;
    else if (registerModel == "poly3") degree = 3;
    else if (registerModel == "none") degree = 0;
    else {
        setError("unknown register model: " + registerModel);
        return false;
    }
    const int limit = opts.value("limit", fast ? 15 : 0);
    const int downsample = opts.value("downsample", fast ? 2 : 1);
    const int maxCalibFrames = opts.value("maxCalibFrames", fast ? 8 : 0);
    const int exportMaxEdge = opts.value("exportMaxEdge", fast ? 2560 : 0);
    const double kappa = opts.value("kappa", 2.5);
    const int iterations = opts.value("iterations", ultra ? 3 : (maximum ? 2 : 1));
    const double tolPx = opts.value("tol", 3.0);
    const int pauseMs = opts.value("pauseMs", 0);

    if (session.groups.empty()) {
        setError("no light frames (assign roles first)");
        return false;
    }

    // Select exposure groups (largest group by default; multiple -> HDR).
    std::vector<int> selectedGroupIds;
    if (opts.contains("groups") && opts["groups"].is_array() && !opts["groups"].empty()) {
        for (const auto& g : opts["groups"]) selectedGroupIds.push_back(g.get<int>());
    } else {
        const ExposureGroup* best = nullptr;
        for (const auto& g : session.groups)
            if (!best || g.frames.size() > best->frames.size()) best = &g;
        if (best) selectedGroupIds.push_back(best->id);
    }
    if (selectedGroupIds.empty()) {
        setError("no groups selected");
        return false;
    }
    std::vector<GroupWork> gs(selectedGroupIds.size());
    for (size_t gi = 0; gi < selectedGroupIds.size(); ++gi) {
        const ExposureGroup* g = session.findGroup(selectedGroupIds[gi]);
        if (!g) {
            setError("group " + std::to_string(selectedGroupIds[gi]) + " not found");
            return false;
        }
        gs[gi].group = g;
        gs[gi].lights = g->frames;
        if (limit > 0 && static_cast<int>(gs[gi].lights.size()) > limit)
            gs[gi].lights.resize(static_cast<size_t>(limit));
        gs[gi].requested = static_cast<int>(gs[gi].lights.size());
        if (gs[gi].lights.empty()) {
            setError("group " + std::to_string(g->id) + " has no frames");
            return false;
        }
    }
    const bool hdr = gs.size() > 1;
    bool useDrizzle = maximum && !hdr && gs.size() == 1;
    std::error_code ec;
    fs::create_directories(outDir, ec);
    if (ec) {
        setError("cannot create output dir: " + ec.message());
        return false;
    }

    // 1. Calibration.
    double calibTotalSec = 0.0;
    for (size_t gi = 0; gi < gs.size(); ++gi) {
        GroupWork& g = gs[gi];
        if (g_cancel.load()) {
            setError("cancelled");
            return false;
        }
        CalibrationOptions calib;
        calib.darkMode = opts.value("dark", std::string("match"));
        calib.flatMode = opts.value("flat", std::string("match"));
        calib.biasMode = opts.value("bias", std::string("all"));
        calib.hotPixels = opts.value("hotPixels", true);
        calib.downsample = downsample;
        calib.maxCalibFrames = maxCalibFrames;
        calib.clippedMasters = opts.value("calibClip", ultra);
        calib.cancel = &g_cancel;
        calib.cacheDir = (fs::path(outDir) / ("cache_g" + std::to_string(g.group->id))).string();
        cb.send(0, 0, g.lights.size(), "group " + std::to_string(g.group->id) + ": building calibration");
        const auto t0 = std::chrono::steady_clock::now();
        if (!calibrateLights(session, g.lights, calib, g.cset, err, [&](int done, int total) {
                cb.send(0, done, total, "group " + std::to_string(g.group->id) + ": calibration");
            })) {
            setError(err);
            return false;
        }
        g.calibSec = secondsSince(t0);
        calibTotalSec += g.calibSec;
        g.calibration = {{"bias_frames", g.cset.nBias}, {"dark_frames", g.cset.nDark}, {"flat_frames", g.cset.nFlat},
                         {"hot_pixels", g.cset.nHotPixels}, {"downsample", downsample},
                         {"summary", g.cset.summary}};
        if (gi > 0 && (g.cset.width != gs[0].cset.width || g.cset.height != gs[0].cset.height ||
                       g.cset.cfa.toString() != gs[0].cset.cfa.toString())) {
            setError("HDR groups have different geometry/CFA");
            return false;
        }
    }
    const int W = gs[0].cset.width, H = gs[0].cset.height;
    const CfaPattern cfa = gs[0].cset.cfa;

    // 2. Registration to a common canvas.
    const auto tReg0 = std::chrono::steady_clock::now();
    if (g_cancel.load()) {
        setError("cancelled");
        return false;
    }
    struct FlatRef { int gi; int li; int sessionIndex; };
    std::vector<FlatRef> flat;
    for (size_t gi = 0; gi < gs.size(); ++gi)
        for (size_t li = 0; li < gs[gi].cset.files.size(); ++li)
            flat.push_back({static_cast<int>(gi), static_cast<int>(li), gs[gi].cset.lightFrameIndices[li]});
    const int nAll = static_cast<int>(flat.size());
    json frameReports = json::array();
    if (degree == 0) {
        for (int i = 0; i < nAll; ++i) {
            const FlatRef& fr = flat[i];
            StackFrame sf;
            sf.calibratedPath = gs[fr.gi].cset.files[fr.li];
            sf.frameWidth = W;
            sf.frameHeight = H;
            sf.warp = Warp::identity();
            gs[fr.gi].frames.push_back(sf);
            frameReports.push_back(frameReportFor(session, fr.sessionIndex, nullptr, 0));
        }
    } else {
        std::vector<std::vector<Star>> allStars(nAll);
        {
            std::vector<MappedU16> starMaps(nAll);
            for (int i = 0; i < nAll; ++i) {
                if (g_cancel.load()) {
                    setError("cancelled");
                    return false;
                }
                const FlatRef& fr = flat[i];
                std::string e;
                if (!starMaps[i].open(gs[fr.gi].cset.files[fr.li], static_cast<size_t>(W) * H, e)) {
                    setError("cannot read calibrated frame: " + e);
                    return false;
                }
                allStars[i] = detectStars(starMaps[i].data(), W, H, cfa);
                cb.send(1, i + 1, 2 * nAll, "detecting stars");
            }
        }
        // Candidate references: first frame of the largest group first, then
        // other groups, then the two frames with the most stars.
        std::vector<int> groupOrder(gs.size());
        for (size_t gi = 0; gi < gs.size(); ++gi) groupOrder[gi] = static_cast<int>(gi);
        std::sort(groupOrder.begin(), groupOrder.end(), [&](int a, int b) {
            return gs[a].lights.size() > gs[b].lights.size();
        });
        std::vector<int> candidates;
        for (int gi : groupOrder)
            for (int i = 0; i < nAll; ++i)
                if (flat[i].gi == gi) { candidates.push_back(i); break; }
        for (int alt = 0; alt < 2; ++alt) {
            int bestIdx = -1;
            size_t bestCount = 0;
            for (int i = 0; i < nAll; ++i) {
                if (std::find(candidates.begin(), candidates.end(), i) != candidates.end()) continue;
                if (allStars[i].size() > bestCount) { bestCount = allStars[i].size(); bestIdx = i; }
            }
            if (bestIdx >= 0) candidates.push_back(bestIdx);
        }
        std::vector<RegistrationResult> bestResults(nAll);
        int bestRefFlat = -1;
        int bestOk = -1;
        int done = nAll;
        for (int refIdx : candidates) {
            if (refIdx < 0 || allStars[refIdx].size() < 5) continue;
            std::vector<RegistrationResult> results(nAll);
            int ok = 0;
            for (int i = 0; i < nAll; ++i) {
                if (g_cancel.load()) {
                    setError("cancelled");
                    return false;
                }
                if (i == refIdx) continue;
                if (allStars[i].size() < 5) continue;
                results[i] = registerStars(allStars[refIdx], allStars[i], W, H, degree, tolPx);
                if (results[i].ok) ++ok;
                cb.send(1, std::min(2 * nAll, ++done), 2 * nAll, "registering stars");
            }
            if (ok > bestOk) {
                bestOk = ok;
                bestRefFlat = refIdx;
                bestResults = std::move(results);
            }
            if (ok >= std::max(1, (nAll - 1) / 2)) break;
        }
        if (bestRefFlat < 0) {
            setError("registration: reference selection failed");
            return false;
        }
        struct JQFrame {
            StackFrame sf;
            json report;
            bool ref = false;
            int inliers = 0;
            int checked = 0;
            double rms = 0.0;
            double rawWeight = 1.0;
        };
        std::vector<JQFrame> qframes;
        {
            const FlatRef& fr = flat[bestRefFlat];
            JQFrame q;
            q.sf.calibratedPath = gs[fr.gi].cset.files[fr.li];
            q.sf.frameWidth = W;
            q.sf.frameHeight = H;
            q.sf.warp = Warp::identity();
            q.report = frameReportFor(session, fr.sessionIndex, nullptr, allStars[bestRefFlat].size());
            q.ref = true;
            q.rawWeight = 1.0;
            qframes.push_back(std::move(q));
        }
        for (int i = 0; i < nAll; ++i) {
            if (i == bestRefFlat) continue;
            const FlatRef& fr = flat[i];
            const RegistrationResult& rr = bestResults[i];
            if (!rr.ok) continue;
            JQFrame q;
            q.sf.calibratedPath = gs[fr.gi].cset.files[fr.li];
            q.sf.frameWidth = W;
            q.sf.frameHeight = H;
            q.sf.warp = rr.warp;
            q.inliers = rr.inliers;
            q.checked = rr.checked;
            q.rms = rr.rms;
            q.rawWeight = frameQualityWeight(rr.inliers, rr.checked, rr.rms);
            q.report = frameReportFor(session, fr.sessionIndex, &rr, allStars[i].size());
            qframes.push_back(std::move(q));
        }
        if (ultra && !hdr && qframes.size() >= 4) {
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
            std::vector<JQFrame> kept;
            kept.reserve(qframes.size());
            int rejected = 0;
            for (auto& q : qframes) {
                if (!q.ref && frameQualityOutlier(q.inliers, q.checked, q.rms, medInl, medRms)) {
                    ++rejected;
                    __android_log_print(ANDROID_LOG_INFO, "AstroEngine",
                                        "Ultra quality gate: rejecting frame idx %d (inliers %d/%d, rms %.3f px)",
                                        q.report.value("index", -1), q.inliers, q.checked, q.rms);
                    continue;
                }
                kept.push_back(std::move(q));
            }
            if (kept.size() >= 3) qframes.swap(kept);
            double meanW = 0.0;
            for (const auto& q : qframes) meanW += q.rawWeight;
            meanW /= static_cast<double>(qframes.size());
            if (meanW < 1e-6) meanW = 1.0;
            for (auto& q : qframes) {
                q.sf.weight = static_cast<float>(std::clamp(q.rawWeight / meanW, 0.1, 2.5));
                q.report["weight"] = q.sf.weight;
                q.report["quality_weight"] = q.rawWeight;
            }
            __android_log_print(ANDROID_LOG_INFO, "AstroEngine",
                                "Ultra quality: %zu frames, %d rejected; median inliers %.0f, median rms %.3f px",
                                qframes.size(), rejected, medInl, medRms);
        }
        for (auto& q : qframes) {
            // Find the group via calibrated path prefix (single group for non-HDR;
            // HDR frames retain default weight 1.0).
            int gi = bestRefFlat >= 0 ? flat[bestRefFlat].gi : 0;
            if (hdr) {
                for (size_t k = 0; k < flat.size(); ++k) {
                    if (gs[flat[k].gi].cset.files[flat[k].li] == q.sf.calibratedPath) { gi = flat[k].gi; break; }
                }
            }
            gs[gi].frames.push_back(std::move(q.sf));
            frameReports.push_back(std::move(q.report));
        }
        cb.send(1, 2 * nAll, 2 * nAll, "registration complete");
    }
    const double regSec = secondsSince(tReg0);
    for (auto& g : gs) {
        g.used = static_cast<int>(g.frames.size());
        if (g.used == 0) {
            setError("no frames registered for group " + std::to_string(g.group->id));
            return false;
        }
    }

    // 3. Stacking (each group in the shared canvas).
    StackParams sp;
    sp.method = method;
    sp.kappa = kappa;
    sp.iterations = std::max(1, iterations);
    sp.pauseMs = pauseMs;
    sp.backend = backend;
    sp.cancel = &g_cancel;
    double stackTotalSec = 0.0;
    DrizzleResult drizzleOut;
    for (size_t gi = 0; gi < gs.size(); ++gi) {
        GroupWork& g = gs[gi];
        if (g_cancel.load()) {
            setError("cancelled");
            return false;
        }
        const auto t0 = std::chrono::steady_clock::now();
        std::string se;
        if (useDrizzle) {
            DrizzleParams dp;
            dp.pixfrac = opts.value("drizzlePixfrac", 0.8);
            dp.sigmaClip = opts.value("drizzleSigma", 2.5);
            dp.scale = opts.value("drizzleScale", ultra ? 2 : 1);
            dp.cancel = &g_cancel;
            const std::string dzBackend = opts.value("drizzleBackend", std::string("cpu"));
            bool dzOk = false;
            if (dzBackend == "vulkan" || dzBackend == "gles") {
                if (dzBackend == "vulkan") dzOk = stackFramesDrizzleVulkan(g.frames, W, H, cfa, dp, drizzleOut, se);
                else dzOk = stackFramesDrizzleGles(g.frames, W, H, cfa, dp, drizzleOut, se);
                if (!dzOk) {
                    __android_log_print(ANDROID_LOG_WARN, "AstroEngine",
                                        "drizzle %s scale %d failed (%s); falling back to CPU",
                                        dzBackend.c_str(), dp.scale, se.c_str());
                    se.clear();
                    dzOk = stackFramesDrizzleCpu(g.frames, W, H, cfa, dp, drizzleOut, se);
                }
            } else {
                dzOk = stackFramesDrizzleCpu(g.frames, W, H, cfa, dp, drizzleOut, se);
            }
            if (!dzOk) {
                setError(se);
                return false;
            }
            const double maxHole = std::max({drizzleOut.stats.holeFractionR, drizzleOut.stats.holeFractionG,
                                              drizzleOut.stats.holeFractionB});
            __android_log_print(ANDROID_LOG_INFO, "AstroEngine",
                                "drizzle %s scale %d pixfrac %.2f: holes R/G/B %.4f/%.4f/%.4f%% (max %.2f%%)",
                                drizzleOut.backend.c_str(), dp.scale, dp.pixfrac,
                                100.0 * drizzleOut.stats.holeFractionR, 100.0 * drizzleOut.stats.holeFractionG,
                                100.0 * drizzleOut.stats.holeFractionB, 100.0 * maxHole);
            if (maxHole > 0.05) { // insufficient dithering (e.g. few lights): fallback to CFA bicubic stack
                useDrizzle = false;
                if (!stackFrames(g.frames, W, H, cfa, sp, g.sresult, se, [&](const StackProgress& p) {
                        cb.send(2, p.strip, p.strips, "stacking group " + std::to_string(g.group->id));
                    })) {
                    setError(se);
                    return false;
                }
            }
        } else if (!stackFrames(g.frames, W, H, cfa, sp, g.sresult, se, [&](const StackProgress& p) {
                cb.send(2, p.strip, p.strips, "stacking group " + std::to_string(g.group->id));
            })) {
            setError(se);
            return false;
        }
        g.stackSec = secondsSince(t0);
        stackTotalSec += g.stackSec;
    }

    // 4. Single-group master or linear HDR blend.
    StackResult masterOut;
    masterOut.canvas.width = W;
    masterOut.canvas.height = H;
    masterOut.cfa = cfa;
    const size_t N = static_cast<size_t>(W) * H;
    const std::string scaleStr = hdr ? "HDR blend; " : "";
    if (!hdr) {
        masterOut.master = std::move(gs[0].sresult.master);
        masterOut.counts = std::move(gs[0].sresult.counts);
        masterOut.backendUsed = gs[0].sresult.backendUsed;
        masterOut.backendInfo = gs[0].sresult.backendInfo;
    } else {
        const double refSens = static_cast<double>(gs[0].group->exposure) * static_cast<double>(gs[0].group->iso);
        for (size_t gi = 0; gi < gs.size(); ++gi) {
            const double sens = static_cast<double>(gs[gi].group->exposure) * static_cast<double>(gs[gi].group->iso);
            gs[gi].scale = (gi == 0) ? 1.0 : ((refSens > 0 && sens > 0) ? refSens / sens : 1.0);
        }
        masterOut.master.assign(N, std::numeric_limits<float>::quiet_NaN());
        masterOut.counts.assign(N, 0);
        masterOut.backendUsed = gs[0].sresult.backendUsed;
        masterOut.backendInfo = "HDR blend; " + gs[0].sresult.backendInfo;
        for (size_t i = 0; i < N; ++i) {
            if ((i & 0xFFFFF) == 0) {
                if (g_cancel.load()) {
                    setError("cancelled");
                    return false;
                }
                cb.send(3, static_cast<int>(i >> 10), static_cast<int>(N >> 10), "blending HDR groups");
            }
            double sum = 0.0, wsum = 0.0;
            uint32_t cntTotal = 0;
            for (auto& g : gs) {
                const float v = g.sresult.master[i];
                if (std::isnan(v)) continue;
                const uint32_t c = g.sresult.counts[i];
                if (c == 0) continue;
                const double vd = static_cast<double>(v);
                const double w = hdrHeadroomWeight(vd) * static_cast<double>(c);
                sum += vd * g.scale * w;
                wsum += w;
                cntTotal += c;
            }
            if (wsum > 0.0) {
                masterOut.master[i] = static_cast<float>(sum / wsum);
                masterOut.counts[i] = static_cast<uint16_t>(std::min<uint32_t>(cntTotal, 65535u));
            }
        }
    }
    cb.send(4, 0, 1, "writing master");

    std::string masterFileName = "master.f32";
    std::string masterType = "cfa";
    json drizzleJson = json();
    std::string backendUsedOut = masterOut.backendUsed;
    std::string backendInfoOut = masterOut.backendInfo;
    std::string methodOut = methodName;
    const std::string masterF32 = (fs::path(outDir) / "master.f32").string();
    if (useDrizzle) {
        masterFileName = "master_rgb.f32";
        masterType = "rgb";
        drizzleJson = {{"pixfrac", opts.value("drizzlePixfrac", 0.8)},
                       {"sigma_clip", opts.value("drizzleSigma", 2.5)},
                       {"scale", opts.value("drizzleScale", ultra ? 2 : 1)},
                       {"holes_r", drizzleOut.stats.holeFractionR}, {"holes_g", drizzleOut.stats.holeFractionG},
                       {"holes_b", drizzleOut.stats.holeFractionB},
                       {"mean_weight_r", drizzleOut.stats.meanWeightR},
                       {"mean_weight_g", drizzleOut.stats.meanWeightG},
                       {"mean_weight_b", drizzleOut.stats.meanWeightB},
                       {"holes_filled", drizzleOut.stats.holesFilled}};
        backendUsedOut = drizzleOut.backend;
        backendInfoOut = drizzleOut.backend == "vulkan-drizzle" ? "Vulkan pull drizzle" : (drizzleOut.backend == "gles-drizzle" ? "GLES pull drizzle" : "CPU pull drizzle");
        methodOut = "drizzle";
        const std::string masterRgb = (fs::path(outDir) / "master_rgb.f32").string();
        if (!writeFloat32(masterRgb, drizzleOut.rgb.data(), drizzleOut.rgb.size(), err)) {
            setError(err);
            return false;
        }
    } else if (!writeFloat32(masterF32, masterOut.master.data(), masterOut.master.size(), err)) {
        setError(err);
        return false;
    }
    const double totalSec = secondsSince(tTotal);
    json meta;
    const int metaW = useDrizzle ? drizzleOut.width : W;
    const int metaH = useDrizzle ? drizzleOut.height : H;
    std::string writeErr = buildMasterJson(session, gs, hdr, profile, exportMaxEdge, registerModel, methodOut,
                                           kappa, sp.iterations, pauseMs,
                                           useDrizzle ? opts.value("drizzleBackend", std::string("cpu")) : backendToString(backend),
                                           backendUsedOut, backendInfoOut, calibTotalSec, regSec,
                                           stackTotalSec, totalSec, frameReports, metaW, metaH, cfa,
                                           (fs::path(outDir) / (useDrizzle ? "master_rgb.f32" : "master.f32")).string(), meta,
                                           masterFileName, masterType, drizzleJson);
    if (!writeErr.empty()) {
        setError(writeErr);
        return false;
    }

    // Clean temporary calibrated frame caches; keep master + master.json.
    for (const auto& g : gs) {
        std::error_code rec;
        fs::remove_all(fs::path(outDir) / ("cache_g" + std::to_string(g.group->id)), rec);
    }

    json groupsSummary = json::array();
    for (const auto& g : gs) {
        groupsSummary.push_back({{"id", g.group->id}, {"label", g.group->label}, {"iso", g.group->iso},
                                 {"exposure", g.group->exposure}, {"frames_used", g.used},
                                 {"frames_requested", g.requested}, {"calib_s", g.calibSec},
                                 {"stack_s", g.stackSec}, {"calibration", g.calibration}});
    }
    resultJson = {{"ok", true},
                  {"masterJson", (fs::path(outDir) / "master.json").string()},
                  {"masterDir", outDir},
                  {"exportMaxEdge", exportMaxEdge},
                  {"hdr", hdr},
                  {"profile", profile},
                  {"method", methodName},
                  {"backend", backendUsedOut},
                  {"backendInfo", backendInfoOut},
                  {"groups", groupsSummary},
                  {"timings", {{"calibration_s", calibTotalSec}, {"registration_s", regSec},
                               {"stacking_s", stackTotalSec}, {"total_s", totalSec}}},
                  {"elapsedSec", totalSec}};
    return true;
}

bool loadMasterMeta(const std::string& masterJsonPath, int& W, int& H, CfaPattern& cfa, float preMul[4],
                    float rgbCam[3][4], int& flip, std::string& masterPath, bool& rgbMaster, std::string& err,
                    int* drizzleScaleOut = nullptr, int* calibDownOut = nullptr) {
    std::ifstream f(masterJsonPath);
    if (!f) {
        err = "cannot open " + masterJsonPath;
        return false;
    }
    json meta;
    try {
        f >> meta;
    } catch (const std::exception& e) {
        err = std::string("master.json parse error: ") + e.what();
        return false;
    }
    W = meta.value("width", 0);
    H = meta.value("height", 0);
    if (W <= 0 || H <= 0 || !CfaPattern::fromString(meta.value("cfa", std::string()), cfa)) {
        err = "invalid master metadata";
        return false;
    }
    for (int i = 0; i < 4; ++i) preMul[i] = 1.0f;
    if (meta.contains("preMul") && meta["preMul"].is_array())
        for (int i = 0; i < 4 && i < static_cast<int>(meta["preMul"].size()); ++i)
            preMul[i] = meta["preMul"][i].get<float>();
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 4; ++x) rgbCam[y][x] = (x == y) ? 1.0f : 0.0f;
    if (meta.contains("rgbCam") && meta["rgbCam"].is_array()) {
        for (int y = 0; y < 3 && y < static_cast<int>(meta["rgbCam"].size()); ++y)
            for (int x = 0; x < 4 && x < static_cast<int>(meta["rgbCam"][y].size()); ++x)
                rgbCam[y][x] = meta["rgbCam"][y][x].get<float>();
    }
    flip = meta.value("flip", 0);
    rgbMaster = meta.value("master_type", std::string("cfa")) == "rgb";
    if (drizzleScaleOut) {
        *drizzleScaleOut = 1;
        if (meta.contains("drizzle") && meta["drizzle"].is_object())
            *drizzleScaleOut = std::max(1, meta["drizzle"].value("scale", 1));
    }
    if (calibDownOut) {
        *calibDownOut = 1;
        if (meta.contains("calibration") && meta["calibration"].is_object())
            *calibDownOut = std::max(1, meta["calibration"].value("downsample", 1));
    }
    std::string mf = meta.value("master_file", std::string("master.f32"));
    fs::path mp = mf;
    if (mp.is_relative()) mp = fs::path(masterJsonPath).parent_path() / mp;
    masterPath = mp.string();
    return true;
}

// Box-downsamples an RGB drizzle master in sensor orientation so its longer
// oriented edge is at most maxEdge. Returns true if the buffer was replaced.
bool downsampleRgbMasterBox(std::vector<float>& master, int& W, int& H, int flip, int maxEdge) {
    if (maxEdge <= 0) return false;
    int oriW = W, oriH = H;
    if (flip & 4) std::swap(oriW, oriH);
    if (std::max(oriW, oriH) <= maxEdge) return false;
    const double sc = static_cast<double>(maxEdge) / static_cast<double>(std::max(oriW, oriH));
    const int toW = std::max(1, static_cast<int>(std::lround(oriW * sc)));
    const int toH = std::max(1, static_cast<int>(std::lround(oriH * sc)));
    const int rw = (flip & 4) ? toH : toW;
    const int rh = (flip & 4) ? toW : toH;
    if (rw == W && rh == H) return false;
    std::vector<float> small(static_cast<size_t>(rw) * rh * 3);
    for (int y = 0; y < rh; ++y) {
        const int sy0 = static_cast<int>(static_cast<long long>(y) * H / rh);
        const int sy1 = std::max(sy0 + 1, static_cast<int>(static_cast<long long>(y + 1) * H / rh));
        for (int x = 0; x < rw; ++x) {
            const int sx0 = static_cast<int>(static_cast<long long>(x) * W / rw);
            const int sx1 = std::max(sx0 + 1, static_cast<int>(static_cast<long long>(x + 1) * W / rw));
            double sr = 0.0, sg = 0.0, sb = 0.0;
            int cnt = 0;
            for (int yy = sy0; yy < std::min(sy1, H); ++yy) {
                const size_t row = static_cast<size_t>(yy) * W;
                for (int xx = sx0; xx < std::min(sx1, W); ++xx) {
                    const size_t si = (row + xx) * 3;
                    sr += master[si + 0];
                    sg += master[si + 1];
                    sb += master[si + 2];
                    ++cnt;
                }
            }
            const size_t di = (static_cast<size_t>(y) * rw + x) * 3;
            if (cnt > 0) {
                small[di + 0] = static_cast<float>(sr / cnt);
                small[di + 1] = static_cast<float>(sg / cnt);
                small[di + 2] = static_cast<float>(sb / cnt);
            }
        }
    }
    master.swap(small);
    W = rw;
    H = rh;
    return true;
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL
Java_ru_rawandroid_nativebridge_AstroNative_nativeVersion(JNIEnv* env, jobject) {
    return toJstr(env, "astro-core M4");
}

JNIEXPORT jstring JNICALL
Java_ru_rawandroid_nativebridge_AstroNative_nativeBackendInfo(JNIEnv* env, jobject, jstring backendStr) {
    const std::string b = jstr(env, backendStr);
    ComputeBackend backend = ComputeBackend::Auto;
    if (!parseBackend(b, backend)) return toJstr(env, "unknown backend");
    std::string info;
    if (backend == ComputeBackend::Auto) {
        backendAvailable(ComputeBackend::Auto, &info);
        return toJstr(env, info);
    }
    if (backendAvailable(backend, &info)) return toJstr(env, info);
    return toJstr(env, "unavailable: " + info);
}

JNIEXPORT void JNICALL
Java_ru_rawandroid_nativebridge_AstroNative_nativeCancel(JNIEnv*, jobject) {
    g_cancel.store(true);
}

JNIEXPORT jstring JNICALL
Java_ru_rawandroid_nativebridge_AstroNative_nativeScan(JNIEnv* env, jobject, jstring inputsJson) {
    json result;
    try {
        json in = json::parse(jstr(env, inputsJson));
        std::vector<ScanInputFile> files;
        for (const auto& jf : in.value("files", json::array())) {
            ScanInputFile f;
            f.path = jf.value("path", std::string());
            f.displayName = jf.value("name", std::string());
            if (!f.path.empty()) files.push_back(std::move(f));
        }
        if (files.empty()) {
            result = {{"ok", false}, {"error", "no files selected"}};
            return toJstr(env, result.dump());
        }
        Session session;
        std::string err;
        ScanOptions opt;
        opt.contentStats = true;
        if (!scanFileList(files, opt, session, err)) {
            result = {{"ok", false}, {"error", err}};
            return toJstr(env, result.dump());
        }
        // Map input path -> input index (for URI association on the Kotlin side).
        json framesJson = json::array();
        for (size_t i = 0; i < session.frames.size(); ++i) {
            const FrameEntry& f = session.frames[i];
            int inputIndex = static_cast<int>(i);
            for (size_t k = 0; k < files.size(); ++k) {
                if (files[k].path == f.path) {
                    inputIndex = static_cast<int>(k);
                    break;
                }
            }
            std::string name = files[inputIndex].displayName;
            json jf = {{"index", static_cast<int>(i)},
                       {"inputIndex", inputIndex},
                       {"name", name},
                       {"camera", f.camera},
                       {"lens", f.lens},
                       {"iso", f.iso},
                       {"exposure", f.exposure},
                       {"aperture", f.aperture},
                       {"focal", f.focal},
                       {"timestamp", f.timestamp},
                       {"role", roleString(f.role)},
                       {"hasStats", f.hasStats},
                       {"median", f.median},
                       {"p99", f.p99}};
            framesJson.push_back(jf);
        }
        json groupsJson = json::array();
        for (const auto& g : session.groups) {
            groupsJson.push_back({{"id", g.id}, {"panel", g.panel}, {"label", g.label},
                                  {"exposure", g.exposure}, {"iso", g.iso}, {"frames", g.frames}});
        }
        result = {{"ok", true}, {"frames", framesJson}, {"groups", groupsJson}};
    } catch (const std::exception& e) {
        result = {{"ok", false}, {"error", std::string("scan exception: ") + e.what()}};
    }
    return toJstr(env, result.dump());
}

JNIEXPORT jstring JNICALL
Java_ru_rawandroid_nativebridge_AstroNative_nativeRun(JNIEnv* env, jobject, jstring inputsJson,
                                                      jstring optionsJson, jstring outDirStr,
                                                      jobject callback) {
    json result;
    ProgressBridge cb;
    cb.env = env;
    cb.obj = callback;
    if (callback) {
        jclass cls = env->GetObjectClass(callback);
        cb.mid = env->GetMethodID(cls, "onProgress", "(IIILjava/lang/String;)V");
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    try {
        json in = json::parse(jstr(env, inputsJson));
        json opts = json::parse(jstr(env, optionsJson));
        const std::string outDir = jstr(env, outDirStr);
        Session session;
        session.name = in.value("name", std::string("astro"));
        session.panels = {"main"};
        for (const auto& jf : in.value("frames", json::array())) {
            FrameEntry f;
            f.path = jf.value("path", std::string());
            f.role = roleFromString(jf.value("role", std::string("unknown")));
            f.panel = jf.value("panel", 0);
            f.group = -1;
            f.camera = jf.value("camera", std::string());
            f.lens = jf.value("lens", std::string());
            f.iso = jf.value("iso", 0.0f);
            f.exposure = jf.value("exposure", 0.0f);
            f.aperture = jf.value("aperture", 0.0f);
            f.focal = jf.value("focal", 0.0f);
            f.timestamp = jf.value("timestamp", 0LL);
            if (jf.contains("stats") && jf["stats"].is_object()) {
                f.hasStats = true;
                f.median = jf["stats"].value("median", 0.0);
                f.p99 = jf["stats"].value("p99", 0.0);
            }
            if (f.path.empty()) continue;
            session.frames.push_back(std::move(f));
        }
        if (session.frames.empty()) {
            result = {{"ok", false}, {"error", "no frames"}, {"cancelled", false}};
            return toJstr(env, result.dump());
        }
        rebuildGroups(session);
        json res;
        if (!runPipeline(session, opts, outDir, cb, res)) {
            std::string e;
            {
                std::lock_guard<std::mutex> lock(g_errMutex);
                e = g_lastError;
            }
            bool cancelled = e == "cancelled" || g_cancel.load();
            result = {{"ok", false}, {"error", e}, {"cancelled", cancelled}};
        } else {
            result = res;
        }
    } catch (const std::exception& e) {
        result = {{"ok", false}, {"error", std::string("run exception: ") + e.what()}, {"cancelled", false}};
    }
    return toJstr(env, result.dump());
}

JNIEXPORT jintArray JNICALL
Java_ru_rawandroid_nativebridge_AstroNative_nativeDevelopInfo(JNIEnv* env, jobject, jstring masterJsonStr,
                                                              jint maxEdge) {
    jintArray out = env->NewIntArray(2);
    int W = 0, H = 0, flip = 0;
    CfaPattern cfa;
    float preMul[4], rgbCam[3][4];
    std::string masterPath, err;
    bool rgbMaster = false;
    if (!loadMasterMeta(jstr(env, masterJsonStr), W, H, cfa, preMul, rgbCam, flip, masterPath, rgbMaster, err)) {
        setError(err);
        jint wh[2] = {0, 0};
        env->SetIntArrayRegion(out, 0, 2, wh);
        return out;
    }
    int ow = W, oh = H;
    if (flip & 4) std::swap(ow, oh);
    if (maxEdge > 0 && std::max(ow, oh) > maxEdge) {
        const double sc = static_cast<double>(maxEdge) / static_cast<double>(std::max(ow, oh));
        ow = std::max(1, static_cast<int>(std::lround(ow * sc)));
        oh = std::max(1, static_cast<int>(std::lround(oh * sc)));
    }
    jint wh[2] = {ow, oh};
    env->SetIntArrayRegion(out, 0, 2, wh);
    return out;
}

JNIEXPORT jint JNICALL
Java_ru_rawandroid_nativebridge_AstroNative_nativeDevelopToBitmap(JNIEnv* env, jobject, jstring masterJsonStr,
                                                                  jstring optionsJson, jint maxEdge, jobject bitmap,
                                                                  jintArray histogram) {
    try {
        const std::string masterJson = jstr(env, masterJsonStr);
        json opts = json::parse(jstr(env, optionsJson));
        int W = 0, H = 0, flip = 0;
        CfaPattern cfa;
        float preMul[4], rgbCam[3][4];
        std::string masterPath, err;
        bool rgbMaster = false;
        int dzScale = 1, calibDown = 1;
        if (!loadMasterMeta(masterJson, W, H, cfa, preMul, rgbCam, flip, masterPath, rgbMaster, err, &dzScale,
                            &calibDown)) {
            setError(err);
            return 1;
        }
        std::vector<float> master;
        if (!readFloat32(masterPath, master, static_cast<size_t>(W) * H * (rgbMaster ? 3u : 1u), err)) {
            setError(err);
            return 1;
        }
        DevelopOptions dev;
        dev.wb = opts.value("wb", std::string("neutral"));
        dev.stretch = opts.value("stretch", std::string("auto"));
        dev.asinhK = opts.value("asinhK", 15.0);
        dev.mtfMidtone = opts.value("mtf", 0.35);
        dev.removeGradient = opts.value("dbe", false);
        dev.sharpen = opts.value("sharpen", 2.0);
        dev.chromaDenoise = opts.value("chroma", 1.0);
        dev.lumaDenoise = opts.value("luma", 1.0);
        dev.sharpenWide = opts.value("sharpen_wide", 0.35);
        dev.localContrast = opts.value("local_contrast", 0.28);
        dev.saturation = opts.value("saturation", 1.15);
        dev.starSharpen = opts.value("star_sharpen", 0.4);
        dev.maskSensitivity = opts.value("mask_sensitivity", 1.0);
        dev.showMasks = opts.value("show_masks", false);
        dev.ghsD = opts.value("ghs_d", 1.5);
        dev.ghsB = opts.value("ghs_b", 2.0);
        dev.ghsSp = opts.value("ghs_sp", 0.025);
        dev.ghsLp = opts.value("ghs_lp", 0.0);
        dev.ghsHp = opts.value("ghs_hp", 1.0);
        dev.blackPoint = opts.value("black", -1.0);
        dev.whitePoint = opts.value("white", -1.0);
        dev.maxEdge = maxEdge;
        dev.finishThreads = opts.value("finish_threads", 0);
        const double logicalOrigLong =
            static_cast<double>(std::max(W, H)) / static_cast<double>(std::max(1, dzScale)) *
            static_cast<double>(std::max(1, calibDown));
        std::vector<uint8_t> rgba;
        int ow = 0, oh = 0;
        DevelopResult info;
        if (rgbMaster) {
            // RGB drizzle master: for previews, downsample the raw RGB master
            // first (box filter) and use the row-streaming RGB develop, which
            // avoids full-frame linear planes and second full-size buffers.
            const bool ds = downsampleRgbMasterBox(master, W, H, flip, maxEdge);
            dev.maxEdge = 0; // downscaling is done on the raw master above
            if (!ds && dzScale >= 2) dev.kernelScale = 2;
            dev.finishScale = std::clamp(
                static_cast<double>(std::max(W, H)) / logicalOrigLong, 0.05, 4.0);
            if (!developMasterRgbToRgba8(master, W, H, preMul, rgbCam, flip, dev, rgba, ow, oh, info, err)) {
                setError(err);
                return 1;
            }
        } else {
            int oriW = W, oriH = H;
            if (flip & 4) std::swap(oriW, oriH);
            int outLong = std::max(oriW, oriH);
            if (maxEdge > 0 && outLong > maxEdge) {
                const double sc = static_cast<double>(maxEdge) / static_cast<double>(outLong);
                outLong = std::max(std::max(1, static_cast<int>(std::lround(oriW * sc))),
                                   std::max(1, static_cast<int>(std::lround(oriH * sc))));
            }
            dev.finishScale = std::clamp(static_cast<double>(outLong) / logicalOrigLong, 0.05, 4.0);
            if (!developMasterToRgba8(master, W, H, cfa, preMul, rgbCam, flip, dev, rgba, ow, oh, info, err)) {
                setError(err);
                return 1;
            }
        }
        AndroidBitmapInfo bi{};
        if (AndroidBitmap_getInfo(env, bitmap, &bi) != ANDROID_BITMAP_RESULT_SUCCESS) {
            setError("AndroidBitmap_getInfo failed");
            return 1;
        }
        if (bi.format != ANDROID_BITMAP_FORMAT_RGBA_8888 || static_cast<int>(bi.width) != ow ||
            static_cast<int>(bi.height) != oh) {
            setError("bitmap size/format mismatch");
            return 1;
        }
        void* pixels = nullptr;
        if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS) {
            setError("AndroidBitmap_lockPixels failed");
            return 1;
        }
        for (int y = 0; y < oh; ++y) {
            std::memcpy(static_cast<uint8_t*>(pixels) + static_cast<size_t>(y) * bi.stride,
                        rgba.data() + static_cast<size_t>(y) * ow * 4, static_cast<size_t>(ow) * 4);
        }
        AndroidBitmap_unlockPixels(env, bitmap);
        if (histogram) {
            const jsize hlen = env->GetArrayLength(histogram);
            if (hlen >= 1024) {
                std::vector<int> hist(1024, 0);
                const size_t n = static_cast<size_t>(ow) * oh;
                for (size_t i = 0; i < n; ++i) {
                    const uint8_t r = rgba[i * 4], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2];
                    hist[r]++;
                    hist[256 + g]++;
                    hist[512 + b]++;
                    const int l = std::min(255, static_cast<int>(0.2126 * r + 0.7152 * g + 0.0722 * b + 0.5));
                    hist[768 + l]++;
                }
                env->SetIntArrayRegion(histogram, 0, 1024, hist.data());
            }
        }
        return 0;
    } catch (const std::exception& e) {
        setError(std::string("develop exception: ") + e.what());
        return 1;
    }
}

JNIEXPORT jint JNICALL
Java_ru_rawandroid_nativebridge_AstroNative_nativeAstroExportTiff(JNIEnv* env, jobject,
                                                                   jstring masterJsonStr, jstring optionsJson,
                                                                   jint maxEdge, jstring outPathStr) {
    try {
        const std::string masterJson = jstr(env, masterJsonStr);
        json opts = json::parse(jstr(env, optionsJson));
        const std::string outPath = jstr(env, outPathStr);
        int W = 0, H = 0, flip = 0;
        CfaPattern cfa;
        float preMul[4], rgbCam[3][4];
        std::string masterPath, err;
        bool rgbMaster = false;
        int dzScale = 1, calibDown = 1;
        if (!loadMasterMeta(masterJson, W, H, cfa, preMul, rgbCam, flip, masterPath, rgbMaster, err, &dzScale,
                            &calibDown)) {
            setError(err);
            return 1;
        }
        std::vector<float> master;
        if (!readFloat32(masterPath, master, static_cast<size_t>(W) * H * (rgbMaster ? 3u : 1u), err)) {
            setError(err);
            return 1;
        }
        DevelopOptions dev;
        dev.wb = opts.value("wb", std::string("neutral"));
        dev.stretch = opts.value("stretch", std::string("auto"));
        dev.asinhK = opts.value("asinhK", 15.0);
        dev.mtfMidtone = opts.value("mtf", 0.35);
        dev.removeGradient = opts.value("dbe", false);
        dev.sharpen = opts.value("sharpen", 2.0);
        dev.chromaDenoise = opts.value("chroma", 1.0);
        dev.lumaDenoise = opts.value("luma", 1.0);
        dev.sharpenWide = opts.value("sharpen_wide", 0.35);
        dev.localContrast = opts.value("local_contrast", 0.28);
        dev.saturation = opts.value("saturation", 1.15);
        dev.starSharpen = opts.value("star_sharpen", 0.4);
        dev.maskSensitivity = opts.value("mask_sensitivity", 1.0);
        dev.showMasks = opts.value("show_masks", false);
        dev.ghsD = opts.value("ghs_d", 1.5);
        dev.ghsB = opts.value("ghs_b", 2.0);
        dev.ghsSp = opts.value("ghs_sp", 0.025);
        dev.ghsLp = opts.value("ghs_lp", 0.0);
        dev.ghsHp = opts.value("ghs_hp", 1.0);
        dev.blackPoint = opts.value("black", -1.0);
        dev.whitePoint = opts.value("white", -1.0);
        dev.maxEdge = maxEdge;
        dev.finishThreads = opts.value("finish_threads", 0);
        const double logicalOrigLong =
            static_cast<double>(std::max(W, H)) / static_cast<double>(std::max(1, dzScale)) *
            static_cast<double>(std::max(1, calibDown));
        std::vector<uint16_t> rgb16;
        int ow = 0, oh = 0;
        DevelopResult info;
        if (rgbMaster) {
            const bool ds = downsampleRgbMasterBox(master, W, H, flip, maxEdge);
            dev.maxEdge = 0;
            if (!ds && dzScale >= 2) dev.kernelScale = 2;
            dev.finishScale = std::clamp(
                static_cast<double>(std::max(W, H)) / logicalOrigLong, 0.05, 4.0);
            if (!developMasterRgbToRgb16(master, W, H, preMul, rgbCam, flip, dev, rgb16, ow, oh, info, err)) {
                setError(err);
                return 1;
            }
        } else {
            int oriW = W, oriH = H;
            if (flip & 4) std::swap(oriW, oriH);
            int outLong = std::max(oriW, oriH);
            if (maxEdge > 0 && outLong > maxEdge) {
                const double sc = static_cast<double>(maxEdge) / static_cast<double>(outLong);
                outLong = std::max(std::max(1, static_cast<int>(std::lround(oriW * sc))),
                                   std::max(1, static_cast<int>(std::lround(oriH * sc))));
            }
            dev.finishScale = std::clamp(static_cast<double>(outLong) / logicalOrigLong, 0.05, 4.0);
            if (!developMasterToRgb16(master, W, H, cfa, preMul, rgbCam, flip, dev, rgb16, ow, oh, info, err)) {
                setError(err);
                return 1;
            }
        }
        if (!writeTiff16(outPath, rgb16.data(), ow, oh, err)) {
            setError(err);
            return 1;
        }
        return 0;
    } catch (const std::exception& e) {
        setError(std::string("tiff export exception: ") + e.what());
        return 1;
    }
}

JNIEXPORT jstring JNICALL
Java_ru_rawandroid_nativebridge_AstroNative_nativeLastError(JNIEnv* env, jobject) {
    std::lock_guard<std::mutex> lock(g_errMutex);
    return toJstr(env, g_lastError);
}

}  // extern "C"
