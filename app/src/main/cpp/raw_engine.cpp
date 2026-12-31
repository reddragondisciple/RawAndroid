// JNI bridge between the Android app and LibRaw + the post-processing pipeline.
#include <jni.h>
#include <android/bitmap.h>
#include <android/log.h>

#include <libraw/libraw.h>

#include "pipeline.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cerrno>
#include <mutex>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace {

constexpr int kParamCount = 14;
constexpr int kMetaCount = 12;

struct RawHandle {
    std::vector<uint8_t> data;
    std::vector<uint16_t> previewRgb;  // oriented, 16-bit RGB at preview size
    int previewW = 0;
    int previewH = 0;
    int fullW = 0;
    int fullH = 0;
    float autoWb[3] = {1.0f, 1.0f, 1.0f};
    float baseGain = 1.0f;
    float autoEv = 0.0f;
    std::vector<std::string> meta;
    std::mutex mutex;
};

std::mutex g_errorMutex;
std::string g_lastError;

void setLastError(const std::string& message) {
    {
        std::lock_guard<std::mutex> lock(g_errorMutex);
        g_lastError = message;
    }
    __android_log_print(ANDROID_LOG_ERROR, "RawEngine", "%s", message.c_str());
}

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

std::string trim(const char* s) {
    if (!s) return std::string();
    std::string str(s);
    const size_t a = str.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return std::string();
    const size_t b = str.find_last_not_of(" \t\r\n");
    return str.substr(a, b - a + 1);
}

std::string format(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return std::string(buf);
}

void configureParams(LibRaw& raw, bool halfSize) {
    auto& p = raw.imgdata.params;
    p.output_color = 1;   // sRGB primaries
    p.output_bps = 16;
    p.no_auto_bright = 1;
    p.use_camera_wb = 1;
    p.user_qual = 3;      // AHD for Bayer, best X-Trans interpolation
    p.highlight = 2;      // blend clipped highlights
    p.half_size = halfSize ? 1 : 0;
    p.use_fuji_rotate = 1;
    p.no_auto_scale = 0;
}

EditParams parseParams(JNIEnv* env, jfloatArray array) {
    EditParams p;
    if (!array) return p;
    jfloat buf[kParamCount] = {0};
    const jsize len = std::min<jsize>(env->GetArrayLength(array), kParamCount);
    env->GetFloatArrayRegion(array, 0, len, buf);
    p.exposure = buf[0];
    p.temperature = buf[1] > 1.0f ? buf[1] : 5500.0f;
    p.tint = buf[2];
    p.contrast = buf[3];
    p.highlights = buf[4];
    p.shadows = buf[5];
    p.whites = buf[6];
    p.blacks = buf[7];
    p.saturation = buf[8];
    p.vibrance = buf[9];
    p.sharpen = buf[10];
    p.nrLuma = buf[11];
    p.nrChroma = buf[12];
    p.wbMode = static_cast<int>(std::lround(buf[13]));
    if (p.wbMode < 0 || p.wbMode > 2) p.wbMode = 2;
    return p;
}

bool openHandle(RawHandle* h, int previewMax, std::string& err) {
    const auto tStart = std::chrono::steady_clock::now();
    try {
        LibRaw raw;
        int ret = raw.open_buffer(h->data.data(), h->data.size());
        if (ret != LIBRAW_SUCCESS) {
            err = std::string("Cannot open RAW file: ") + libraw_strerror(ret);
            return false;
        }
        ret = raw.unpack();
        if (ret != LIBRAW_SUCCESS) {
            err = std::string("Cannot unpack RAW data: ") + libraw_strerror(ret);
            return false;
        }

        auto& idata = raw.imgdata.idata;
        auto& other = raw.imgdata.other;
        auto& lens = raw.imgdata.lens;
        auto& S = raw.imgdata.sizes;

        const std::string make = trim(idata.make);
        const std::string model = trim(idata.model);
        std::string camera;
        if (!make.empty() && !model.empty()) {
            camera = (model.rfind(make, 0) == 0) ? model : make + " " + model;
        } else {
            camera = make.empty() ? model : make;
        }
        std::string lensStr = trim(lens.Lens);
        if (lensStr.empty()) lensStr = trim(lens.makernotes.Lens);

        const std::string iso = other.iso_speed > 0.5f ? format("ISO %.0f", other.iso_speed) : std::string();
        std::string shutter;
        if (other.shutter > 0.0f) {
            shutter = other.shutter < 1.0f ? format("1/%.0f s", 1.0f / other.shutter)
                                           : format("%.1f s", other.shutter);
        }
        const std::string aperture = other.aperture > 0.05f ? format("f/%.1f", other.aperture) : std::string();
        const std::string focal = other.focal_len > 0.05f ? format("%.0f mm", other.focal_len) : std::string();
        std::string date;
        if (other.timestamp > 0) {
            struct tm tmv;
            localtime_r(&other.timestamp, &tmv);
            char buf[32];
            strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmv);
            date = buf;
        }

        const bool bayer = idata.filters > 1000;
        const bool useHalf = bayer && std::max<int>(S.iwidth, S.iheight) > previewMax * 2;

        // Determine the full-resolution output dimensions (already oriented)
        // without paying for a full decode: LibRaw can compute them from the
        // identified frame geometry.
        {
            auto& P = raw.imgdata.params;
            P.use_fuji_rotate = 1;
            P.half_size = 0;
            raw.adjust_sizes_info_only();
            h->fullW = static_cast<int>(S.iwidth);
            h->fullH = static_cast<int>(S.iheight);
        }

        configureParams(raw, useHalf);
        ret = raw.dcraw_process();
        if (ret != LIBRAW_SUCCESS) {
            err = std::string("Cannot process RAW data: ") + libraw_strerror(ret);
            return false;
        }

        LinearSource src;
        src.data = reinterpret_cast<const uint16_t*>(raw.imgdata.image);
        src.w = S.width;
        src.h = S.height;
        src.channels = 4;
        src.flip = S.flip;
        int fw = 0, fh = 0;
        orientedSize(src, fw, fh);
        if (fw <= 0 || fh <= 0) {
            err = "Decoded image has invalid dimensions";
            return false;
        }
        if (h->fullW <= 0 || h->fullH <= 0) {
            h->fullW = fw;
            h->fullH = fh;
        }

        const float scale = std::min(1.0f, static_cast<float>(previewMax) / static_cast<float>(std::max(h->fullW, h->fullH)));
        h->previewW = std::max(1, static_cast<int>(std::lround(h->fullW * scale)));
        h->previewH = std::max(1, static_cast<int>(std::lround(h->fullH * scale)));
        h->previewRgb.resize(static_cast<size_t>(h->previewW) * h->previewH * 3);
        extractOrientedRgb(src, h->previewW, h->previewH, h->previewRgb.data());
        computeAutoWb(h->previewRgb.data(), h->previewW, h->previewH, h->autoWb);
        h->baseGain = computeBaseGain(h->previewRgb.data(), h->previewW, h->previewH);
        h->autoEv = computeAutoExposure(h->previewRgb.data(), h->previewW, h->previewH) - std::log2(h->baseGain);
        h->autoEv = clampf(h->autoEv, -2.5f, 3.5f);

        h->meta = {
            camera,
            lensStr,
            iso,
            shutter,
            aperture,
            focal,
            date,
            format("%d × %d", h->fullW, h->fullH),
            format("%.1f MP", static_cast<double>(h->fullW) * h->fullH / 1e6),
            format("%d × %d", static_cast<int>(S.raw_width), static_cast<int>(S.raw_height)),
            make,
            model,
        };
        const auto openMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - tStart).count();
        __android_log_print(ANDROID_LOG_INFO, "RawEngine", "opened %s %s: full %dx%d, preview %dx%d (half=%d), baseGain=%.2f, autoEv=%.2f in %lld ms",
                            make.c_str(), model.c_str(), h->fullW, h->fullH, h->previewW, h->previewH,
                            useHalf ? 1 : 0, h->baseGain, h->autoEv, static_cast<long long>(openMs));
        return true;
    } catch (const std::exception& e) {
        err = std::string("Exception while decoding: ") + e.what();
        return false;
    } catch (...) {
        err = "Unknown error while decoding";
        return false;
    }
}

jbyteArray extractThumbFromData(const std::vector<uint8_t>& data, JNIEnv* env) {
    try {
        LibRaw raw;
        int ret = raw.open_buffer(const_cast<uint8_t*>(data.data()), data.size());
        if (ret != LIBRAW_SUCCESS) return nullptr;
        ret = raw.unpack_thumb();
        if (ret != LIBRAW_SUCCESS) return nullptr;
        const auto& t = raw.imgdata.thumbnail;
        if (!t.thumb || t.tlength == 0 || t.tformat != LIBRAW_THUMBNAIL_JPEG) return nullptr;
        const jsize len = static_cast<jsize>(std::min<unsigned>(t.tlength, 32u * 1024u * 1024u));
        jbyteArray arr = env->NewByteArray(len);
        if (!arr) return nullptr;
        env->SetByteArrayRegion(arr, 0, len, reinterpret_cast<const jbyte*>(t.thumb));
        return arr;
    } catch (...) {
        return nullptr;
    }
}

RawHandle* handleFrom(jlong handle) {
    return reinterpret_cast<RawHandle*>(static_cast<uintptr_t>(handle));
}

bool readAllFromFd(int fd, std::vector<uint8_t>& out) {
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return false;
    const size_t size = static_cast<size_t>(st.st_size);
    out.resize(size);
    size_t done = 0;
    while (done < size) {
        const ssize_t n = pread(fd, out.data() + done, size - done, static_cast<off_t>(done));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) break;
        done += static_cast<size_t>(n);
    }
    return done == size;
}

}  // namespace

extern "C" {

JNIEXPORT jstring JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeVersion(JNIEnv* env, jobject /*thiz*/) {
    const std::string v = std::string("RawEngine 0.1 / LibRaw ") + LibRaw::version();
    return env->NewStringUTF(v.c_str());
}

JNIEXPORT jstring JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeLastError(JNIEnv* env, jobject /*thiz*/) {
    std::lock_guard<std::mutex> lock(g_errorMutex);
    return env->NewStringUTF(g_lastError.c_str());
}

JNIEXPORT jbyteArray JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeExtractThumb(JNIEnv* env, jobject /*thiz*/, jbyteArray data) {
    if (!data) return nullptr;
    const jsize len = env->GetArrayLength(data);
    if (len <= 0) return nullptr;
    try {
        std::vector<uint8_t> buf(static_cast<size_t>(len));
        env->GetByteArrayRegion(data, 0, len, reinterpret_cast<jbyte*>(buf.data()));
        return extractThumbFromData(buf, env);
    } catch (...) {
        return nullptr;
    }
}

JNIEXPORT jbyteArray JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeExtractThumbFd(JNIEnv* env, jobject /*thiz*/, jint fd) {
    try {
        std::vector<uint8_t> buf;
        if (!readAllFromFd(fd, buf)) return nullptr;
        return extractThumbFromData(buf, env);
    } catch (...) {
        return nullptr;
    }
}

JNIEXPORT jlong JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeOpen(JNIEnv* env, jobject /*thiz*/,
                                                     jbyteArray data, jint previewMax) {
    if (!data) {
        setLastError("No file data");
        return 0;
    }
    const jsize len = env->GetArrayLength(data);
    if (len <= 0) {
        setLastError("File is empty");
        return 0;
    }
    auto* h = new RawHandle();
    try {
        h->data.resize(static_cast<size_t>(len));
        env->GetByteArrayRegion(data, 0, len, reinterpret_cast<jbyte*>(h->data.data()));
    } catch (const std::bad_alloc&) {
        delete h;
        setLastError("Not enough memory to load the file");
        return 0;
    }
    std::string err;
    if (!openHandle(h, previewMax > 0 ? previewMax : 1600, err)) {
        setLastError(err);
        delete h;
        return 0;
    }
    return static_cast<jlong>(reinterpret_cast<uintptr_t>(h));
}

JNIEXPORT jlong JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeOpenFd(JNIEnv* /*env*/, jobject /*thiz*/,
                                                       jint fd, jint previewMax) {
    if (fd < 0) {
        setLastError("Invalid file descriptor");
        return 0;
    }
    auto* h = new RawHandle();
    try {
        if (!readAllFromFd(fd, h->data)) {
            delete h;
            setLastError("fd: cannot read file descriptor");
            return 0;
        }
    } catch (const std::bad_alloc&) {
        delete h;
        setLastError("Not enough memory to load the file");
        return 0;
    }
    std::string err;
    if (!openHandle(h, previewMax > 0 ? previewMax : 1600, err)) {
        setLastError(err);
        delete h;
        return 0;
    }
    return static_cast<jlong>(reinterpret_cast<uintptr_t>(h));
}

JNIEXPORT void JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeClose(JNIEnv* /*env*/, jobject /*thiz*/, jlong handle) {
    RawHandle* h = handleFrom(handle);
    if (!h) return;
    {
        std::lock_guard<std::mutex> lock(h->mutex);
        h->data.clear();
        h->data.shrink_to_fit();
        h->previewRgb.clear();
        h->previewRgb.shrink_to_fit();
    }
    delete h;
}

JNIEXPORT jobjectArray JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeGetMetadata(JNIEnv* env, jobject /*thiz*/, jlong handle) {
    RawHandle* h = handleFrom(handle);
    if (!h) return nullptr;
    std::lock_guard<std::mutex> lock(h->mutex);
    jclass stringClass = env->FindClass("java/lang/String");
    jobjectArray result = env->NewObjectArray(kMetaCount, stringClass, nullptr);
    for (int i = 0; i < kMetaCount && i < static_cast<int>(h->meta.size()); ++i) {
        jstring s = env->NewStringUTF(h->meta[i].c_str());
        env->SetObjectArrayElement(result, i, s);
        env->DeleteLocalRef(s);
    }
    return result;
}

JNIEXPORT jintArray JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeGetPreviewSize(JNIEnv* env, jobject /*thiz*/, jlong handle) {
    RawHandle* h = handleFrom(handle);
    jintArray arr = env->NewIntArray(2);
    if (!h) return arr;
    std::lock_guard<std::mutex> lock(h->mutex);
    const jint v[2] = {h->previewW, h->previewH};
    env->SetIntArrayRegion(arr, 0, 2, v);
    return arr;
}

JNIEXPORT jintArray JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeGetFullSize(JNIEnv* env, jobject /*thiz*/, jlong handle) {
    RawHandle* h = handleFrom(handle);
    jintArray arr = env->NewIntArray(2);
    if (!h) return arr;
    std::lock_guard<std::mutex> lock(h->mutex);
    const jint v[2] = {h->fullW, h->fullH};
    env->SetIntArrayRegion(arr, 0, 2, v);
    return arr;
}

JNIEXPORT jfloatArray JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeGetAutoInfo(JNIEnv* env, jobject /*thiz*/, jlong handle) {
    RawHandle* h = handleFrom(handle);
    jfloatArray arr = env->NewFloatArray(4);
    if (!h) return arr;
    std::lock_guard<std::mutex> lock(h->mutex);
    const jfloat v[4] = {h->autoWb[0], h->autoWb[1], h->autoWb[2], h->autoEv};
    env->SetFloatArrayRegion(arr, 0, 4, v);
    return arr;
}

JNIEXPORT jint JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeRenderPreview(JNIEnv* env, jobject /*thiz*/,
                                                              jlong handle, jfloatArray params,
                                                              jobject bitmap, jint maxSize,
                                                              jintArray histogram) {
    RawHandle* h = handleFrom(handle);
    if (!h) {
        setLastError("Invalid handle");
        return -1;
    }
    std::lock_guard<std::mutex> lock(h->mutex);
    int outW = h->previewW;
    int outH = h->previewH;
    if (maxSize > 0 && std::max(outW, outH) > maxSize) {
        const float scale = static_cast<float>(maxSize) / static_cast<float>(std::max(outW, outH));
        outW = std::max(1, static_cast<int>(std::lround(outW * scale)));
        outH = std::max(1, static_cast<int>(std::lround(outH * scale)));
    }
    AndroidBitmapInfo info;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS) {
        setLastError("Cannot get bitmap info");
        return -1;
    }
    if (info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) {
        setLastError("Bitmap must be ARGB_8888");
        return -1;
    }
    if (static_cast<int>(info.width) != outW || static_cast<int>(info.height) != outH) {
        setLastError(format("Bitmap size %ux%u does not match preview %dx%d",
                            info.width, info.height, outW, outH));
        return -1;
    }
    void* pixels = nullptr;
    if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS) {
        setLastError("Cannot lock bitmap pixels");
        return -1;
    }
    int* histPtr = nullptr;
    if (histogram) histPtr = env->GetIntArrayElements(histogram, nullptr);
    const EditParams p = parseParams(env, params);
    LinearSource src;
    src.data = h->previewRgb.data();
    src.w = h->previewW;
    src.h = h->previewH;
    src.channels = 3;
    src.flip = 0;
    const auto t0 = std::chrono::steady_clock::now();
    renderImage(src, outW, outH, p, h->autoWb, h->baseGain,
                static_cast<uint8_t*>(pixels), static_cast<int>(info.stride), 4, histPtr);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    AndroidBitmap_unlockPixels(env, bitmap);
    if (histogram && histPtr) env->ReleaseIntArrayElements(histogram, histPtr, 0);
    __android_log_print(ANDROID_LOG_DEBUG, "RawEngine", "preview %dx%d (max=%d) rendered in %lld ms",
                        outW, outH, maxSize, static_cast<long long>(ms));
    return 0;
}

JNIEXPORT jint JNICALL
Java_ru_rawandroid_nativebridge_RawNative_nativeRenderFull(JNIEnv* env, jobject /*thiz*/,
                                                           jlong handle, jfloatArray params,
                                                           jobject bitmap, jint maxSize) {
    RawHandle* h = handleFrom(handle);
    if (!h) {
        setLastError("Invalid handle");
        return -1;
    }
    std::lock_guard<std::mutex> lock(h->mutex);
    const auto tDecodeStart = std::chrono::steady_clock::now();
    try {
        LibRaw raw;
        int ret = raw.open_buffer(h->data.data(), h->data.size());
        if (ret != LIBRAW_SUCCESS) {
            setLastError(std::string("Cannot open RAW file: ") + libraw_strerror(ret));
            return -1;
        }
        ret = raw.unpack();
        if (ret != LIBRAW_SUCCESS) {
            setLastError(std::string("Cannot unpack RAW data: ") + libraw_strerror(ret));
            return -1;
        }
        configureParams(raw, false);
        ret = raw.dcraw_process();
        if (ret != LIBRAW_SUCCESS) {
            setLastError(std::string("Cannot process RAW data: ") + libraw_strerror(ret));
            return -1;
        }
        const auto tDecodeEnd = std::chrono::steady_clock::now();
        auto& S = raw.imgdata.sizes;
        LinearSource src;
        src.data = reinterpret_cast<const uint16_t*>(raw.imgdata.image);
        src.w = S.width;
        src.h = S.height;
        src.channels = 4;
        src.flip = S.flip;
        int fw = 0, fh = 0;
        orientedSize(src, fw, fh);
        int outW = fw, outH = fh;
        if (maxSize > 0 && std::max(fw, fh) > maxSize) {
            const float scale = static_cast<float>(maxSize) / static_cast<float>(std::max(fw, fh));
            outW = std::max(1, static_cast<int>(std::lround(fw * scale)));
            outH = std::max(1, static_cast<int>(std::lround(fh * scale)));
        }
        AndroidBitmapInfo info;
        if (AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS) {
            setLastError("Cannot get bitmap info");
            return -1;
        }
        if (info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) {
            setLastError("Bitmap must be ARGB_8888");
            return -1;
        }
        if (static_cast<int>(info.width) != outW || static_cast<int>(info.height) != outH) {
            setLastError(format("Bitmap size %ux%u does not match output %dx%d",
                                info.width, info.height, outW, outH));
            return -1;
        }
        void* pixels = nullptr;
        if (AndroidBitmap_lockPixels(env, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS) {
            setLastError("Cannot lock bitmap pixels");
            return -1;
        }
        const EditParams p = parseParams(env, params);
        renderImage(src, outW, outH, p, h->autoWb, h->baseGain, static_cast<uint8_t*>(pixels),
                    static_cast<int>(info.stride), 4, nullptr);
        AndroidBitmap_unlockPixels(env, bitmap);
        const auto tDone = std::chrono::steady_clock::now();
        __android_log_print(ANDROID_LOG_INFO, "RawEngine", "full %dx%d: decode %lld ms, render %lld ms",
                            outW, outH,
                            static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(tDecodeEnd - tDecodeStart).count()),
                            static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(tDone - tDecodeEnd).count()));
        return 0;
    } catch (const std::bad_alloc&) {
        setLastError("Not enough memory for full-size export");
        return -1;
    } catch (const std::exception& e) {
        setLastError(std::string("Export failed: ") + e.what());
        return -1;
    } catch (...) {
        setLastError("Unknown error during export");
        return -1;
    }
}

}  // extern "C"
