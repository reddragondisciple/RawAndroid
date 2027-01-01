#include "astro/stack.h"
#include "astro/drizzle.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "astro/mmap_file.h"
#include "gpu_params.h"

#ifdef ASTRO_HAVE_GLES
#include <EGL/egl.h>
#include <GLES3/gl31.h>
#include "astro/stack_gles_src.h"
#include "astro/drizzle_gles_src.h"

#include <cstdio>
#endif

namespace astro {

#ifdef ASTRO_HAVE_GLES
#ifndef GL_MAX_SHADER_STORAGE_BLOCK_SIZE
#define GL_MAX_SHADER_STORAGE_BLOCK_SIZE 0x90DE
#endif

namespace {

struct EglState {
    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLSurface surf = EGL_NO_SURFACE;
    EGLContext ctx = EGL_NO_CONTEXT;
    bool ownsDisplay = false;

    bool init(std::string& err) {
        dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (dpy == EGL_NO_DISPLAY) {
            err = "eglGetDisplay failed";
            return false;
        }
        EGLint maj = 0, min = 0;
        if (!eglInitialize(dpy, &maj, &min)) {
            err = "eglInitialize failed";
            dpy = EGL_NO_DISPLAY;
            return false;
        }
        ownsDisplay = true;
        if (!eglBindAPI(EGL_OPENGL_ES_API)) {
            err = "eglBindAPI(EGL_OPENGL_ES_API) failed";
            return false;
        }
        const EGLint cfgAttrFull[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                      EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
                                      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                      EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
        const EGLint cfgAttrMin[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                     EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
        EGLConfig cfg = nullptr;
        EGLint n = 0;
        if (!eglChooseConfig(dpy, cfgAttrFull, &cfg, 1, &n) || n < 1) {
            if (!eglChooseConfig(dpy, cfgAttrMin, &cfg, 1, &n) || n < 1) {
                err = "no EGL config with OpenGL ES 3 support";
                return false;
            }
        }
        const EGLint pbAttr[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        surf = eglCreatePbufferSurface(dpy, cfg, pbAttr);
        const EGLint ctxAttr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctxAttr);
        if (ctx == EGL_NO_CONTEXT) {
            err = "eglCreateContext (ES3) failed";
            return false;
        }
        if (surf != EGL_NO_SURFACE) {
            if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
                err = "eglMakeCurrent failed";
                return false;
            }
        } else {
            if (!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
                err = "eglMakeCurrent (surfaceless) failed";
                return false;
            }
        }
        return true;
    }

    void shutdown() {
        if (dpy != EGL_NO_DISPLAY) {
            eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (ctx != EGL_NO_CONTEXT) eglDestroyContext(dpy, ctx);
            if (surf != EGL_NO_SURFACE) eglDestroySurface(dpy, surf);
            if (ownsDisplay) eglTerminate(dpy);
        }
        dpy = EGL_NO_DISPLAY;
        surf = EGL_NO_SURFACE;
        ctx = EGL_NO_CONTEXT;
        ownsDisplay = false;
    }

    ~EglState() { shutdown(); }
};

bool checkGl(const char* where, std::string& err) {
    const GLenum e = glGetError();
    if (e == GL_NO_ERROR) return true;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "GL error 0x%04x at %s", static_cast<unsigned>(e), where);
    err = buf;
    return false;
}

// Creates an offscreen ES 3.1+ context, verifies compute support and returns
// human-readable info. Used both for probing and for stacking.
bool createGlesContext(EglState& egl, std::string& info, std::string& err) {
    if (!egl.init(err)) return false;
    const char* ver = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    const char* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    if (!ver) {
        err = "glGetString(GL_VERSION) returned null";
        return false;
    }
    int major = 0, minor = 0;
    const char* p = std::strstr(ver, "OpenGL ES ");
    if (p) std::sscanf(p + 10, "%d.%d", &major, &minor);
    if (major < 3 || (major == 3 && minor < 1)) {
        err = std::string("OpenGL ES 3.1+ required, got: ") + ver;
        return false;
    }
    GLint maxInv = 0;
    glGetIntegerv(GL_MAX_COMPUTE_WORK_GROUP_INVOCATIONS, &maxInv);
    if (maxInv <= 0) {
        err = "compute shaders are not supported";
        return false;
    }
    info = std::string(ver) + " | " + (renderer ? renderer : "unknown renderer");
    return true;
}

struct GlBuffer {
    GLuint id = 0;
    GLsizeiptr size = 0;
    bool create(GLsizeiptr bytes, const void* data, std::string& err) {
        glGenBuffers(1, &id);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, id);
        glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, data, GL_DYNAMIC_DRAW);
        size = bytes;
        return checkGl("glBufferData", err);
    }
    void destroy() {
        if (id) glDeleteBuffers(1, &id);
        id = 0;
    }
    bool upload(const void* data, GLsizeiptr bytes, std::string& err) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, id);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, bytes, data);
        return checkGl("glBufferSubData", err);
    }
    bool clear(std::string& err) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, id);
        void* p = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, size,
                                   GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT);
        if (!p) {
            err = "GLES glMapBufferRange(clear) failed";
            return false;
        }
        std::memset(p, 0, static_cast<size_t>(size));
        glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
        return checkGl("glUnmapBuffer(clear)", err);
    }
};

}  // namespace

bool glesBackendProbe(std::string* info) {
    EglState egl;
    std::string e, i;
    if (!createGlesContext(egl, i, e)) {
        if (info) *info = e;
        return false;
    }
    if (info) *info = i;
    return true;
}

bool stackFramesGles(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                     const CfaPattern& cfa, const StackParams& params, StackResult& out,
                     std::string& err, const std::function<void(const StackProgress&)>& progress) {
    if (frames.empty()) {
        err = "no frames to stack";
        return false;
    }
    if (canvasW <= 0 || canvasH <= 0) {
        err = "invalid canvas size";
        return false;
    }
    if (params.method == StackMethod::Median) {
        err = "median stacking is not supported by the GLES backend";
        return false;
    }
    const int nFrames = static_cast<int>(frames.size());
    std::vector<MappedU16> maps(nFrames);
    size_t maxFrameBytes = 0;
    for (int i = 0; i < nFrames; ++i) {
        const StackFrame& sf = frames[i];
        if (sf.frameWidth <= 0 || sf.frameHeight <= 0) {
            err = "invalid frame dimensions";
            return false;
        }
        if (!maps[i].open(sf.calibratedPath, static_cast<size_t>(sf.frameWidth) * sf.frameHeight, err))
            return false;
        maxFrameBytes = std::max(maxFrameBytes, gpu::frameByteSize(sf.frameWidth, sf.frameHeight));
    }

    EglState egl;
    std::string info;
    if (!createGlesContext(egl, info, err)) return false;

    // Compile compute program.
    GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(shader, 1, &kStackGlesSrc, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        glDeleteShader(shader);
        err = std::string("GLES compute shader compile failed: ") + log;
        return false;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, shader);
    glLinkProgram(program);
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    glDeleteShader(shader);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(program, sizeof(log), nullptr, log);
        glDeleteProgram(program);
        err = std::string("GLES compute program link failed: ") + log;
        return false;
    }
    glUseProgram(program);

    const size_t N = static_cast<size_t>(canvasW) * canvasH;
    const GLsizeiptr bytesN = static_cast<GLsizeiptr>(N * sizeof(float));
    // Zero-initialized accumulators (and output buffers; overwritten later).
    std::vector<unsigned char> zeros(N * sizeof(float), 0);

    GLuint frameBuf = 0;
    GlBuffer sum, sumSq, count, mean, sd, gparams;
    bool bufOk = true;
    glGenBuffers(1, &frameBuf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, frameBuf);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(maxFrameBytes), nullptr, GL_DYNAMIC_DRAW);
    bufOk = bufOk && checkGl("frame buffer", err);
    bufOk = bufOk && sum.create(bytesN, zeros.data(), err);
    bufOk = bufOk && sumSq.create(bytesN, zeros.data(), err);
    bufOk = bufOk && count.create(bytesN, zeros.data(), err);
    bufOk = bufOk && mean.create(bytesN, zeros.data(), err);
    bufOk = bufOk && sd.create(bytesN, zeros.data(), err);
    bufOk = bufOk && gparams.create(static_cast<GLsizeiptr>(sizeof(gpu::StackParamsGpu)), nullptr, err);
    if (!bufOk) {
        if (frameBuf) glDeleteBuffers(1, &frameBuf);
        sum.destroy(); sumSq.destroy(); count.destroy(); mean.destroy(); sd.destroy(); gparams.destroy();
        glDeleteProgram(program);
        return false;
    }

    auto bindAll = [&]() {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, frameBuf);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, sum.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, sumSq.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, count.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, mean.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, sd.id);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, gparams.id);
    };
    bindAll();

    const GLuint gx = static_cast<GLuint>((canvasW + gpu::kLocalSizeX - 1) / gpu::kLocalSizeX);
    const GLuint gy = static_cast<GLuint>((canvasH + gpu::kLocalSizeY - 1) / gpu::kLocalSizeY);
    const bool sigma = params.method == StackMethod::SigmaClip;
    const int iterations = sigma ? std::max(1, params.iterations) : 0;
    const int totalPasses = nFrames * (1 + iterations);
    int donePasses = 0;
    const auto t0 = std::chrono::steady_clock::now();

    auto dispatch = [&](const gpu::StackParamsGpu& p, const uint16_t* frameData, size_t frameBytes) -> bool {
        if (!gparams.upload(&p, sizeof(p), err)) return false;
        if (frameData) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, frameBuf);
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(frameBytes), frameData);
            if (!checkGl("frame upload", err)) return false;
        }
        bindAll();
        glDispatchCompute(gx, gy, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
        glFinish();
        return checkGl("glDispatchCompute", err);
    };

    auto accumulate = [&](int mode) -> bool {
        for (int i = 0; i < nFrames; ++i) {
            if (params.cancel && params.cancel->load()) {
                err = "cancelled";
                return false;
            }
            gpu::StackParamsGpu p;
            gpu::fillParams(p, canvasW, canvasH, frames[i], cfa, mode, 0, params.kappa);
            const size_t bytes = static_cast<size_t>(frames[i].frameWidth) * frames[i].frameHeight * 2u;
            if (!dispatch(p, maps[i].data(), bytes)) return false;
            ++donePasses;
            if (progress) {
                StackProgress pr;
                pr.strip = donePasses;
                pr.strips = totalPasses;
                pr.elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                progress(pr);
            }
            if (params.pauseMs > 0 && i + 1 < nFrames)
                std::this_thread::sleep_for(std::chrono::milliseconds(params.pauseMs));
        }
        return true;
    };

    auto finalize = [&](int mode, int doReset) -> bool {
        gpu::StackParamsGpu p;
        const StackFrame& sf = frames[0];
        gpu::fillParams(p, canvasW, canvasH, sf, cfa, mode, doReset, params.kappa);
        p.frameW = sf.frameWidth;
        p.frameH = sf.frameHeight;
        return dispatch(p, nullptr, 0);
    };

    bool runOk = false;
    do {
        if (!sigma) {
            if (!accumulate(gpu::kModeAccumulateRaw)) break;
            if (!finalize(gpu::kModeFinalizeMean, 0)) break;
            runOk = true;
            break;
        }
        if (!accumulate(gpu::kModeAccumulateRaw)) break;
        if (!finalize(gpu::kModeFinalizeRaw, 0)) break;
        bool ok = true;
        for (int it = 0; it < iterations; ++it) {
            if (!accumulate(gpu::kModeAccumulateClipped)) { ok = false; break; }
            const int doReset = (it + 1 < iterations) ? 1 : 0;
            if (!finalize(gpu::kModeFinalizeClipped, doReset)) { ok = false; break; }
        }
        runOk = ok;
    } while (false);
    if (!runOk) {
        if (frameBuf) glDeleteBuffers(1, &frameBuf);
        sum.destroy(); sumSq.destroy(); count.destroy(); mean.destroy(); sd.destroy(); gparams.destroy();
        glDeleteProgram(program);
        return false;
    }

    // Read back master and counts.
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    out.canvas.width = canvasW;
    out.canvas.height = canvasH;
    out.cfa = cfa;
    out.master.resize(N);
    out.counts.resize(N);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, mean.id);
    const void* mp = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, bytesN, GL_MAP_READ_BIT);
    if (!mp) {
        err = "glMapBufferRange(mean) failed";
        glDeleteProgram(program);
        return false;
    }
    std::memcpy(out.master.data(), mp, static_cast<size_t>(bytesN));
    glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, count.id);
    const void* cp = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, bytesN, GL_MAP_READ_BIT);
    if (!cp) {
        err = "glMapBufferRange(count) failed";
        glDeleteProgram(program);
        return false;
    }
    {
        const uint32_t* cnt = static_cast<const uint32_t*>(cp);
        for (size_t i = 0; i < N; ++i)
            out.counts[i] = static_cast<uint16_t>(std::min<uint32_t>(cnt[i], 65535u));
    }
    glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);

    glDeleteBuffers(1, &frameBuf);
    sum.destroy(); sumSq.destroy(); count.destroy(); mean.destroy(); sd.destroy(); gparams.destroy();
    glDeleteProgram(program);
    out.backendUsed = "gles";
    out.backendInfo = info;
    return true;
}

#else  // !ASTRO_HAVE_GLES

bool glesBackendProbe(std::string* info) {
    if (info) *info = "GLES backend is not compiled in";
    return false;
}

bool stackFramesGles(const std::vector<StackFrame>&, int, int, const CfaPattern&, const StackParams&,
                     StackResult&, std::string& err, const std::function<void(const StackProgress&)>&) {
    err = "GLES backend is not compiled in";
    return false;
}

#endif


#ifdef ASTRO_HAVE_GLES
bool stackFramesDrizzleGles(const std::vector<StackFrame>& frames, int canvasW, int canvasH,
                            const CfaPattern& cfa, const DrizzleParams& params,
                            DrizzleResult& out, std::string& err,
                            const std::function<void(const DrizzleProgress&)>& progress) {
    out = DrizzleResult{};
    if (frames.empty()) { err = "no frames to drizzle"; return false; }
    const int scale = (params.scale >= 2) ? 2 : 1;
    const int outW = canvasW * scale, outH = canvasH * scale;
    const int nFrames = static_cast<int>(frames.size());
    const bool clip = params.sigmaClip > 1e-6;
    std::vector<MappedU16> maps(nFrames);
    size_t maxFrameBytes = 0;
    for (int i = 0; i < nFrames; ++i) {
        if (!maps[i].open(frames[i].calibratedPath,
                          static_cast<size_t>(frames[i].frameWidth) * frames[i].frameHeight, err))
            return false;
        maxFrameBytes = std::max(maxFrameBytes, gpu::frameByteSize(frames[i].frameWidth, frames[i].frameHeight));
    }
    EglState egl;
    std::string info;
    if (!createGlesContext(egl, info, err)) return false;
    GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(shader, 1, &kDrizzleGlesSrc, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        glDeleteShader(shader);
        err = std::string("GLES drizzle shader compile failed: ") + log;
        return false;
    }
    GLuint program = glCreateProgram();
    glAttachShader(program, shader);
    glLinkProgram(program);
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    glDeleteShader(shader);
    if (!ok) {
        char log[2048];
        glGetProgramInfoLog(program, sizeof(log), nullptr, log);
        glDeleteProgram(program);
        err = std::string("GLES drizzle program link failed: ") + log;
        return false;
    }
    glUseProgram(program);
    // Storage blocks must fit GL_MAX_SHADER_STORAGE_BLOCK_SIZE (often 128 MiB
    // on mobile GLES drivers); use horizontal strips in a 64 MiB per-plane
    // budget and 12 planes for weighted mean / two-pass sigma clipping.
    GLint64 maxBlock = 0;
    glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &maxBlock);
    while (glGetError() != GL_NO_ERROR) {}
    if (maxBlock < 16) maxBlock = 128ll * 1024 * 1024;
    maxBlock = std::min<GLint64>(maxBlock, 64ll * 1024 * 1024);
    const size_t rowsFit = std::max<size_t>(
        1, static_cast<size_t>((maxBlock / static_cast<GLint64>(sizeof(float))) /
                                static_cast<GLint64>(outW)));
    const int stripRows = static_cast<int>(std::min<size_t>(static_cast<size_t>(outH), rowsFit));
    const size_t stripPixels = static_cast<size_t>(outW) * static_cast<size_t>(stripRows);
    const GLsizeiptr stripBytes = static_cast<GLsizeiptr>(stripPixels * sizeof(float));
    const int nStrips = (outH + stripRows - 1) / stripRows;
    const int kPlaneBinding[12] = {1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 12, 13};
    GLuint frameBuf = 0;
    GlBuffer planeBuf[12];
    GlBuffer gparams;
    bool bufOk = true;
    glGenBuffers(1, &frameBuf);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, frameBuf);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(maxFrameBytes), nullptr, GL_DYNAMIC_DRAW);
    bufOk = bufOk && checkGl("drizzle frame buffer", err);
    for (int p = 0; p < 12; ++p) bufOk = bufOk && planeBuf[p].create(stripBytes, nullptr, err);
    bufOk = bufOk && gparams.create(static_cast<GLsizeiptr>(sizeof(gpu::StackParamsGpu)), nullptr, err);
    auto cleanup = [&]() {
        if (frameBuf) glDeleteBuffers(1, &frameBuf);
        for (int p = 0; p < 12; ++p) planeBuf[p].destroy();
        gparams.destroy();
        if (program) glDeleteProgram(program);
    };
    if (!bufOk) { cleanup(); return false; }
    auto bindAll = [&]() {
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, frameBuf);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, gparams.id);
        for (int p = 0; p < 12; ++p)
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, kPlaneBinding[p], planeBuf[p].id);
    };
    const GLuint gx = static_cast<GLuint>((outW + gpu::kLocalSizeX - 1) / gpu::kLocalSizeX);
    const auto t0 = std::chrono::steady_clock::now();
    long long hR = 0, hG = 0, hB = 0;
    double wsR = 0.0, wsG = 0.0, wsB = 0.0;
    const int totalOps = nStrips * nFrames * (clip ? 2 : 1);
    int doneOps = 0;
    for (int st = 0; st < nStrips; ++st) {
        const int y0 = st * stripRows;
        const int stripH = std::min(stripRows, outH - y0);
        if (params.cancel && params.cancel->load()) { err = "cancelled"; cleanup(); return false; }
        for (int p = 0; p < 12; ++p) {
            if (!planeBuf[p].clear(err)) { cleanup(); return false; }
        }
        const GLuint gy = static_cast<GLuint>((stripH + gpu::kLocalSizeY - 1) / gpu::kLocalSizeY);
        auto runFrame = [&](int frameIdx, int mode) -> bool {
            gpu::StackParamsGpu p;
            gpu::fillParams(p, outW, outH, frames[frameIdx], cfa, mode, 0, 0.0);
            p.pixfrac = static_cast<float>(std::clamp(params.pixfrac, 0.1, 0.95));
            p.drizzleScale = scale;
            p.rowOffset = y0;
            p.stripRows = stripH;
            p.frameWeight = frames[frameIdx].weight;
            if (!gparams.upload(&p, sizeof(p), err)) return false;
            const size_t bytes = static_cast<size_t>(frames[frameIdx].frameWidth) *
                                 frames[frameIdx].frameHeight * 2u;
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, frameBuf);
            glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(bytes),
                            maps[frameIdx].data());
            if (!checkGl("drizzle frame upload", err)) return false;
            bindAll();
            glDispatchCompute(gx, gy, 1);
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            glFinish();
            if (!checkGl("drizzle glDispatchCompute", err)) return false;
            ++doneOps;
            if (progress) {
                DrizzleProgress dp;
                dp.done = doneOps;
                dp.total = totalOps;
                dp.elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                progress(dp);
            }
            return true;
        };
        for (int i = 0; i < nFrames; ++i) {
            if (params.cancel && params.cancel->load()) { err = "cancelled"; cleanup(); return false; }
            if (!runFrame(i, 0)) { cleanup(); return false; }
        }
        if (clip) {
            float* ptr[12]{};
            for (int p = 0; p < 12; ++p) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, planeBuf[p].id);
                ptr[p] = static_cast<float*>(glMapBufferRange(
                    GL_SHADER_STORAGE_BUFFER, 0, stripBytes,
                    GL_MAP_READ_BIT | GL_MAP_WRITE_BIT));
                if (!ptr[p]) {
                    err = "GLES drizzle glMapBufferRange(clip prep) failed";
                    for (int q = 0; q < p; ++q) {
                        glBindBuffer(GL_SHADER_STORAGE_BUFFER, planeBuf[q].id);
                        glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
                    }
                    cleanup();
                    return false;
                }
            }
            prepareDrizzleClipStrip(static_cast<size_t>(outW) * static_cast<size_t>(stripH),
                                    params.sigmaClip,
                                    ptr[0], ptr[1], ptr[2], ptr[3], ptr[4], ptr[5],
                                    ptr[6], ptr[7], ptr[8], ptr[9], ptr[10], ptr[11],
                                    hR, hG, hB, wsR, wsG, wsB);
            for (int p = 0; p < 12; ++p) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, planeBuf[p].id);
                glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
            }
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            for (int i = 0; i < nFrames; ++i) {
                if (params.cancel && params.cancel->load()) { err = "cancelled"; cleanup(); return false; }
                if (!runFrame(i, 1)) { cleanup(); return false; }
            }
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            const float* rptr[12]{};
            for (int p = 0; p < 12; ++p) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, planeBuf[p].id);
                rptr[p] = static_cast<const float*>(glMapBufferRange(
                    GL_SHADER_STORAGE_BUFFER, 0, stripBytes, GL_MAP_READ_BIT));
                if (!rptr[p]) {
                    err = "GLES drizzle glMapBufferRange(clip final) failed";
                    for (int q = 0; q < p; ++q) {
                        glBindBuffer(GL_SHADER_STORAGE_BUFFER, planeBuf[q].id);
                        glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
                    }
                    cleanup();
                    return false;
                }
            }
            finalizeDrizzleClipStrip(outW, outH, y0, stripH,
                                     rptr[0], rptr[1], rptr[2], rptr[3], rptr[4], rptr[5],
                                     rptr[6], rptr[7], rptr[8], rptr[9], rptr[10], rptr[11], out);
            for (int p = 0; p < 12; ++p) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, planeBuf[p].id);
                glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
            }
        } else {
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
            const float* rptr[6]{};
            bool mapOk = true;
            for (int p = 0; p < 6; ++p) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, planeBuf[p].id);
                rptr[p] = static_cast<const float*>(glMapBufferRange(
                    GL_SHADER_STORAGE_BUFFER, 0, stripBytes, GL_MAP_READ_BIT));
                if (!rptr[p]) { err = "GLES drizzle glMapBufferRange failed"; mapOk = false; break; }
            }
            if (mapOk) {
                normalizeDrizzleStrip(outW, outH, y0, stripH,
                                      rptr[0], rptr[1], rptr[2], rptr[3], rptr[4], rptr[5],
                                      out, hR, hG, hB, wsR, wsG, wsB);
            }
            for (int p = 0; p < 6; ++p) {
                if (!rptr[p]) continue;
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, planeBuf[p].id);
                glUnmapBuffer(GL_SHADER_STORAGE_BUFFER);
            }
            if (!mapOk) { cleanup(); return false; }
        }
    }
    finalizeDrizzleOutput(outW, outH, out, hR, hG, hB, wsR, wsG, wsB);
    out.stats.frames = nFrames;
    out.backend = "gles-drizzle";
    cleanup();
    (void)info;
    return true;
}
#else
bool stackFramesDrizzleGles(const std::vector<StackFrame>&, int, int, const CfaPattern&, const DrizzleParams&,
                            DrizzleResult&, std::string& err, const std::function<void(const DrizzleProgress&)>&) {
    err = "GLES backend is not compiled in";
    return false;
}
#endif

}  // namespace astro
