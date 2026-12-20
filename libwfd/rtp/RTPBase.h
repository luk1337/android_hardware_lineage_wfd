/*
 * SPDX-FileCopyrightText: 2013 The Android Open Source Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef RTP_BASE_H_

#define RTP_BASE_H_

namespace android {

struct RTPBase {
    enum PacketizationMode {
        PACKETIZATION_TRANSPORT_STREAM,
        PACKETIZATION_H264,
        PACKETIZATION_AAC,
        PACKETIZATION_NONE,
    };

    enum TransportMode {
        TRANSPORT_UNDEFINED,
        TRANSPORT_NONE,
        TRANSPORT_UDP,
        TRANSPORT_TCP,
        TRANSPORT_TCP_INTERLEAVED,
    };

    // Really UDP _payload_ size
    const unsigned int kMaxUDPPacketSize = 1472;  // 1472 good, 1473 bad on Android@Home

    static int32_t PickRandomRTPPort();
};

}  // namespace android

#endif  // RTP_BASE_H_
