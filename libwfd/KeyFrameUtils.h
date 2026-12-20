/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef KEY_FRAME_UTILS_H_

#define KEY_FRAME_UTILS_H_

#include <media/stagefright/foundation/ADebug.h>
#include <media/stagefright/foundation/avc_utils.h>

#include <stdint.h>

namespace android {

// Returns true if the HEVC access unit contains an IRAP picture (BLA, IDR or CRA),
// i.e. the decoder can start decoding from here.
inline bool IsHEVCIRAP(const uint8_t* data, size_t size) {
    const uint8_t* nalStart;
    size_t nalSize;
    while (getNextNALUnit(&data, &size, &nalStart, &nalSize, true) == OK) {
        if (nalSize == 0) {
            continue;
        }

        unsigned nalType = (nalStart[0] >> 1) & 0x3f;
        if (nalType >= 16 && nalType <= 21) {
            return true;
        }
    }

    return false;
}

inline bool IsKeyFrame(bool isHEVC, const uint8_t* data, size_t size) {
    return isHEVC ? IsHEVCIRAP(data, size) : IsIDR(data, size);
}

}  // namespace android

#endif  // KEY_FRAME_UTILS_H_
