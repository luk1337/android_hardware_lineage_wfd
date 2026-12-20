/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef R2_VIDEO_FORMATS_H_

#define R2_VIDEO_FORMATS_H_

#include <media/stagefright/foundation/AString.h>
#include <utils/Vector.h>

#include <stdint.h>

namespace android {

struct VideoFormats;

// One <codec, profile, level, misc-params> tuple of the wfd2_video_formats parameter,
// see section 6.1.22 of the Wi-Fi Display Technical Specification v2.1.
struct R2VideoCodec {
    enum {
        CODEC_H264 = 1 << 0,
        CODEC_H265 = 1 << 1,
    };

    enum {
        // H.264, Table 77
        H264_PROFILE_CBP = 1 << 0,
        H264_PROFILE_RHP = 1 << 1,
        // H.265, Table 77
        H265_PROFILE_MAIN = 1 << 0,
    };

    uint32_t codec;
    uint32_t profile;
    uint32_t level;
    uint64_t cea;
    uint64_t vesa;
    uint64_t hh;
    uint32_t latency;
    uint32_t minSliceSize;
    uint32_t sliceEncParams;
    uint32_t frameRateControl;

    // Formats the parameter value of an M4 request selecting this tuple.
    AString toM4Spec() const;
};

// Parses the value of the wfd2_video_formats parameter of an M3 response.
bool ParseR2VideoFormats(const char* spec, Vector<R2VideoCodec>* codecs);

// Converts the H.264 tuples into R1 formats, so that VideoFormats::PickBestFormat() can be used
// to pick one of them. Returns false if there's none.
bool R2H264ToVideoFormats(const Vector<R2VideoCodec>& codecs, VideoFormats* formats);

// Picks the best H.265 Main profile CEA mode that both the sink and our encoder support, up to
// CEA index |maxCeaIndex|. On success, |chosen| holds the tuple to send in the M4 request.
bool PickR2HEVCFormat(const Vector<R2VideoCodec>& codecs, size_t maxCeaIndex, size_t* ceaIndex,
                      R2VideoCodec* chosen);

// Returns true if there's a hardware encoder of |mime| that handles |width|x|height| at |fps|.
bool HardwareEncoderSupports(const char* mime, size_t width, size_t height, size_t fps);

}  // namespace android

#endif  // R2_VIDEO_FORMATS_H_
