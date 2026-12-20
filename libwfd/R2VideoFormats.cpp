/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

// #define LOG_NDEBUG 0
#define LOG_TAG "R2VideoFormats"
#include <utils/Log.h>

#include "R2VideoFormats.h"

#include "VideoFormats.h"

#include <media/IMediaCodecList.h>
#include <media/MediaCodecInfo.h>
#include <media/stagefright/MediaCodecList.h>
#include <media/stagefright/foundation/AMessage.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace android {

namespace {

// Number of fields of a <codec, profile, level, misc-params> tuple.
constexpr size_t kNumTupleFields = 10;

// Index of the first CEA mode that only exists in R2 (3840x2160p24).
constexpr size_t kFirstR2CeaIndex = 17;
constexpr size_t kNumR2CeaModes = 27;

// H.265 levels of Table 78, with MaxLumaPs and MaxLumaSr of ITU-T H.265 Table A.8.
struct HEVCLevelLimits {
    uint64_t maxLumaPs;
    uint64_t maxLumaSr;
};
constexpr HEVCLevelLimits kHEVCLevels[] = {
        {983040, 33177600},    // 3.1
        {2228224, 66846720},   // 4
        {2228224, 133693440},  // 4.1
        {8912896, 267386880},  // 5
        {8912896, 534773760},  // 5.1
};
constexpr size_t kNumHEVCLevels = sizeof(kHEVCLevels) / sizeof(kHEVCLevels[0]);

int HighestBit(uint64_t bitmap) {
    return bitmap == 0 ? -1 : 63 - __builtin_clzll(bitmap);
}

bool ParseHex(const AString& token, size_t digits, uint64_t* value) {
    if (token.size() != digits) {
        return false;
    }

    char* end;
    *value = strtoull(token.c_str(), &end, 16);
    return *end == '\0';
}

bool ParseRange(const AString& range, char separator, uint64_t* min, uint64_t* max) {
    char* end;
    *min = strtoull(range.c_str(), &end, 10);
    if (*end != separator) {
        return false;
    }

    *max = strtoull(end + 1, &end, 10);
    return *end == '\0';
}

bool ParseSize(const char* size, uint64_t* width, uint64_t* height) {
    char* end;
    *width = strtoull(size, &end, 10);
    if (*end != 'x') {
        return false;
    }

    *height = strtoull(end + 1, &end, 10);
    return true;
}

}  // namespace

AString R2VideoCodec::toM4Spec() const {
    // native, the tuple, non-transcoding-support; native and non-transcoding-support should
    // be set to zero by a source in M4.
    return AStringPrintf("00 %02x %02x %04x %012llx %012llx %012llx 00 %04x %04x %02x 00", codec,
                         profile, level, (unsigned long long)cea, (unsigned long long)vesa,
                         (unsigned long long)hh, minSliceSize, sliceEncParams, frameRateControl);
}

bool ParseR2VideoFormats(const char* spec, Vector<R2VideoCodec>* codecs) {
    codecs->clear();

    // Tuples are separated by ", ", so split on both.
    Vector<AString> tokens;
    for (const char* p = spec; *p != '\0';) {
        while (*p == ' ' || *p == ',') {
            ++p;
        }

        const char* start = p;
        while (*p != '\0' && *p != ' ' && *p != ',') {
            ++p;
        }

        if (p > start) {
            tokens.push_back(AString(start, p - start));
        }
    }

    // native, the tuples and non-transcoding-support.
    if (tokens.size() < 1 + kNumTupleFields) {
        return false;
    }

    for (size_t i = 1; i + kNumTupleFields <= tokens.size(); i += kNumTupleFields) {
        uint64_t fields[kNumTupleFields];
        static const size_t kDigits[kNumTupleFields] = {2, 2, 4, 12, 12, 12, 2, 4, 4, 2};

        for (size_t j = 0; j < kNumTupleFields; ++j) {
            if (!ParseHex(tokens[i + j], kDigits[j], &fields[j])) {
                ALOGE("Malformed field '%s' in wfd2_video_formats", tokens[i + j].c_str());
                return false;
            }
        }

        R2VideoCodec codec;
        codec.codec = fields[0];
        codec.profile = fields[1];
        codec.level = fields[2];
        codec.cea = fields[3];
        codec.vesa = fields[4];
        codec.hh = fields[5];
        codec.latency = fields[6];
        codec.minSliceSize = fields[7];
        codec.sliceEncParams = fields[8];
        codec.frameRateControl = fields[9];
        codecs->push_back(codec);

        ALOGV("codec %02x profile %02x level %04x cea %012llx vesa %012llx hh %012llx", codec.codec,
              codec.profile, codec.level, (unsigned long long)codec.cea,
              (unsigned long long)codec.vesa, (unsigned long long)codec.hh);
    }

    return !codecs->empty();
}

bool R2H264ToVideoFormats(const Vector<R2VideoCodec>& codecs, VideoFormats* formats) {
    // H.264 tuples use the same profile and level bits as R1, so they can be expressed as R1
    // wfd_video_formats. R2 only CEA modes are left out, our H.264 encoding stops at 1080p.
    AString spec = "00 00 ";
    bool first = true;

    for (const R2VideoCodec& codec : codecs) {
        uint32_t profile =
                codec.profile & (R2VideoCodec::H264_PROFILE_CBP | R2VideoCodec::H264_PROFILE_RHP);
        // Only one bit is set in a tuple, prefer the restricted high profile.
        if (!(codec.codec & R2VideoCodec::CODEC_H264) || profile == 0) {
            continue;
        }
        profile = 1u << HighestBit(profile);

        int level = HighestBit(codec.level & 0x1f);
        if (level < 0) {
            continue;
        }

        if (!first) {
            spec.append(", ");
        }
        first = false;

        spec.append(AStringPrintf(
                "%02x %02x %08llx %08llx %08llx %02x %04x %04x %02x none none", profile,
                1u << level, (unsigned long long)(codec.cea & ((1ull << kFirstR2CeaIndex) - 1)),
                (unsigned long long)(codec.vesa & 0xffffffff),
                (unsigned long long)(codec.hh & 0xffffffff), codec.latency, codec.minSliceSize,
                codec.sliceEncParams, codec.frameRateControl));
    }

    if (first) {
        return false;
    }

    ALOGV("H.264 tuples as R1 formats: %s", spec.c_str());
    return formats->parseFormatSpec(spec.c_str());
}

bool PickR2HEVCFormat(const Vector<R2VideoCodec>& codecs, size_t maxCeaIndex, size_t* ceaIndex,
                      R2VideoCodec* chosen) {
    bool found = false;
    uint64_t bestScore = 0;

    for (const R2VideoCodec& codec : codecs) {
        if (!(codec.codec & R2VideoCodec::CODEC_H265) ||
            !(codec.profile & R2VideoCodec::H265_PROFILE_MAIN)) {
            continue;
        }

        int maxLevel = HighestBit(codec.level & ((1u << kNumHEVCLevels) - 1));
        if (maxLevel < 0) {
            continue;
        }

        for (size_t i = 0; i < kNumR2CeaModes && i <= maxCeaIndex; ++i) {
            if (!(codec.cea & (1ull << i))) {
                continue;
            }

            size_t width, height, fps;
            bool interlaced;
            if (!VideoFormats::GetConfiguration(VideoFormats::RESOLUTION_CEA, i, &width, &height,
                                                &fps, &interlaced) ||
                interlaced) {
                continue;
            }

            uint64_t lumaPs = (uint64_t)width * height;
            uint64_t lumaSr = lumaPs * fps;

            int level = -1;
            for (size_t l = 0; l < kNumHEVCLevels; ++l) {
                if (lumaPs <= kHEVCLevels[l].maxLumaPs && lumaSr <= kHEVCLevels[l].maxLumaSr) {
                    level = l;
                    break;
                }
            }

            if (level < 0 || level > maxLevel) {
                continue;
            }

            // Prefer more pixels, then a higher frame rate.
            uint64_t score = lumaPs * 1000 + fps;
            if (found && score <= bestScore) {
                continue;
            }

            if (!HardwareEncoderSupports("video/hevc", width, height, fps)) {
                continue;
            }

            found = true;
            bestScore = score;
            *ceaIndex = i;

            *chosen = codec;
            chosen->codec = R2VideoCodec::CODEC_H265;
            chosen->profile = R2VideoCodec::H265_PROFILE_MAIN;
            chosen->level = 1u << level;
            chosen->cea = 1ull << i;
            chosen->vesa = 0;
            chosen->hh = 0;
            chosen->latency = 0;
            chosen->minSliceSize = 0;
            chosen->sliceEncParams = 0;
            // We neither skip frames nor change the frame rate.
            chosen->frameRateControl = 0;
        }
    }

    return found;
}

bool HardwareEncoderSupports(const char* mime, size_t width, size_t height, size_t fps) {
    sp<IMediaCodecList> list = MediaCodecList::getInstance();
    if (list == NULL) {
        return false;
    }

    for (size_t start = 0;;) {
        ssize_t index = list->findCodecByType(mime, true /* encoder */, start);
        if (index < 0) {
            break;
        }
        start = index + 1;

        sp<MediaCodecInfo> info = list->getCodecInfo(index);
        if (info == NULL || (info->getAttributes() & MediaCodecInfo::kFlagIsSoftwareOnly)) {
            continue;
        }

        sp<MediaCodecInfo::Capabilities> caps = info->getCapabilitiesFor(mime);
        if (caps == NULL) {
            continue;
        }

        sp<AMessage> details = caps->getDetails();
        AString value;

        if (details->findString("size-range", &value)) {
            const char* dash = strchr(value.c_str(), '-');
            uint64_t minW, minH, maxW, maxH;
            if (dash == NULL || !ParseSize(value.c_str(), &minW, &minH) ||
                !ParseSize(dash + 1, &maxW, &maxH)) {
                continue;
            }

            // Encoders usually accept rotated sizes as well.
            bool fits = (width >= minW && width <= maxW && height >= minH && height <= maxH) ||
                        (height >= minW && height <= maxW && width >= minH && width <= maxH);
            if (!fits) {
                continue;
            }
        }

        uint64_t blockWidth = 16, blockHeight = 16;
        if (details->findString("block-size", &value)) {
            ParseSize(value.c_str(), &blockWidth, &blockHeight);
        }

        if (details->findString("blocks-per-second-range", &value)) {
            uint64_t minBlocks, maxBlocks;
            if (ParseRange(value, '-', &minBlocks, &maxBlocks)) {
                uint64_t blocks = ((width + blockWidth - 1) / blockWidth) *
                                  ((height + blockHeight - 1) / blockHeight) * fps;
                if (blocks > maxBlocks) {
                    continue;
                }
            }
        }

        ALOGV("%s handles %s %zux%zu@%zu", info->getCodecName(), mime, width, height, fps);
        return true;
    }

    return false;
}

}  // namespace android
