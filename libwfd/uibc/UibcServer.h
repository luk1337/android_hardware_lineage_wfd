/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include <map>
#include <vector>

#include <utils/Mutex.h>
#include <utils/RefBase.h>
#include <utils/Thread.h>

namespace android {

// Receives Wi-Fi Display UIBC (User Input Back Channel) packets from the
// sink. The generic input category is decoded into UibcEvents, HIDC input
// is forwarded to virtual uhid devices.
struct UibcEvent {
    enum Type {
        TOUCH_DOWN,
        TOUCH_UP,
        TOUCH_MOVE,
        KEYBOARD_DOWN,
        KEYBOARD_UP,
        VSCROLL,
        HSCROLL,
    };

    struct Pointer {
        int32_t id;
        int32_t x;
        int32_t y;
    };

    Type type;
    // TOUCH_*: pointers, in negotiated video resolution coordinates.
    std::vector<Pointer> pointers;
    // KEY_*: UTF-16 key codes, keyCode2 is 0 if unused.
    int32_t keyCode1 = 0;
    int32_t keyCode2 = 0;
    // *SCROLL: signed number of scroll steps, positive is down/right.
    int32_t amount = 0;
};

struct UibcServer : public RefBase {
    struct Listener : public virtual RefBase {
        virtual void onUibcEvent(const UibcEvent& event) = 0;
    };

    explicit UibcServer(const sp<Listener>& listener);

    // Starts listening on an ephemeral TCP port, returned in |port|.
    status_t start(int32_t* port);
    void stop();

  protected:
    ~UibcServer() override;

  private:
    struct ServerThread;

    struct HidDevice {
        int fd = -1;
        std::vector<uint8_t> descriptor;
    };

    sp<Listener> mListener;
    // Keyed by (input path << 8) | HID type, only accessed from the thread
    std::map<uint16_t, HidDevice> mHidDevices;
    sp<ServerThread> mThread;
    int mListenFd = -1;
    int mStopPipe[2] = {-1, -1};

    bool threadLoop();
    void handleClient(int fd);
    void handlePacket(const uint8_t* data, size_t size);
    void handleGenericInput(uint8_t id, const uint8_t* data, size_t size);
    void handleHidcInput(const uint8_t* data, size_t size);
    void createHidDevice(uint8_t path, uint8_t type, const uint8_t* descriptor, size_t size);
    void handleHidDeviceEvent(HidDevice& device);
    void destroyHidDevices();

    UibcServer(const UibcServer&) = delete;
    UibcServer& operator=(const UibcServer&) = delete;
};

}  // namespace android
