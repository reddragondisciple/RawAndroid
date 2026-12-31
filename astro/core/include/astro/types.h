#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace astro {

// Calibrated frames are stored as uint16 with nominal white (1.0) mapped to
// kNormScale; kInvalidU16 marks pixels without data.
constexpr float kNormScale = 65534.0f;
constexpr uint16_t kInvalidU16 = 65535;

// CFA channel codes used everywhere in astro-core.
// 0 = R, 1 = G1, 2 = B, 3 = G2 (G1/G2 correspond to LibRaw's cdesc indices).
enum CfaChannel { kRed = 0, kGreen1 = 1, kBlue = 2, kGreen2 = 3 };

struct CfaPattern {
    // p[y][x] for x,y in {0,1}; default is Sony RGGB:
    //   (0,0)=R, (1,0)=G2, (0,1)=G1, (1,1)=B
    int p[2][2] = {{kRed, kGreen2}, {kGreen1, kBlue}};

    int channel(int x, int y) const { return p[y & 1][x & 1]; }

    bool parityForChannel(int ch, int& px, int& py) const {
        for (int y = 0; y < 2; ++y) {
            for (int x = 0; x < 2; ++x) {
                if (p[y][x] == ch) {
                    px = x;
                    py = y;
                    return true;
                }
            }
        }
        return false;
    }

    // Standard RGGB as produced by LibRaw for Sony cameras (cdesc "RGBG").
    bool isStandardRggb() const {
        return p[0][0] == kRed && p[0][1] == kGreen2 && p[1][0] == kGreen1 && p[1][1] == kBlue;
    }

    static const char* channelName(int ch) {
        switch (ch) {
            case kRed: return "R";
            case kGreen1: return "G1";
            case kBlue: return "B";
            case kGreen2: return "G2";
        }
        return "?";
    }

    // Row-major "R,G2,G1,B" (top row, then bottom row).
    std::string toString() const {
        return std::string(channelName(p[0][0])) + "," + channelName(p[0][1]) + "," +
               channelName(p[1][0]) + "," + channelName(p[1][1]);
    }

    static bool channelFromName(const std::string& s, int& ch) {
        if (s == "R") { ch = kRed; return true; }
        if (s == "G1") { ch = kGreen1; return true; }
        if (s == "G2") { ch = kGreen2; return true; }
        if (s == "B") { ch = kBlue; return true; }
        if (s == "G") { ch = kGreen1; return true; }
        return false;
    }

    static bool fromString(const std::string& s, CfaPattern& out) {
        std::vector<std::string> parts;
        size_t start = 0;
        while (start <= s.size()) {
            size_t pos = s.find(',', start);
            if (pos == std::string::npos) pos = s.size();
            parts.push_back(s.substr(start, pos - start));
            start = pos + 1;
        }
        if (parts.size() != 4) return false;
        int c[4];
        for (int i = 0; i < 4; ++i) {
            if (!channelFromName(parts[i], c[i])) return false;
        }
        out.p[0][0] = c[0];
        out.p[0][1] = c[1];
        out.p[1][0] = c[2];
        out.p[1][1] = c[3];
        return true;
    }
};

inline std::string formatDuration(double seconds) {
    char buf[64];
    if (seconds <= 0) {
        std::snprintf(buf, sizeof(buf), "0s");
    } else if (seconds < 0.5) {
        std::snprintf(buf, sizeof(buf), "1/%.0fs", 1.0 / seconds);
    } else if (seconds < 10.0) {
        std::snprintf(buf, sizeof(buf), "%.1fs", seconds);
    } else {
        std::snprintf(buf, sizeof(buf), "%.0fs", seconds);
    }
    return buf;
}

}  // namespace astro
