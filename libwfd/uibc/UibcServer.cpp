/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

// #define LOG_NDEBUG 0
#define LOG_TAG "UibcServer"

#include "UibcServer.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/uhid.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <utils/Log.h>

#include <iterator>

namespace android {

namespace {

// Input categories
constexpr uint8_t kCategoryGeneric = 0;
constexpr uint8_t kCategoryHidc = 1;

// HIDC usage
constexpr uint8_t kHidcUsageInputReport = 0;
constexpr uint8_t kHidcUsageReportDescriptor = 1;

constexpr const char* kHidcTypeNames[] = {
        "Keyboard", "Mouse",  "SingleTouch", "MultiTouch",
        "Joystick", "Camera", "Gesture",     "RemoteControl",
};

// Generic input type IDs
constexpr uint8_t kGenericTouchDown = 0;
constexpr uint8_t kGenericTouchUp = 1;
constexpr uint8_t kGenericTouchMove = 2;
constexpr uint8_t kGenericKeyDown = 3;
constexpr uint8_t kGenericKeyUp = 4;
constexpr uint8_t kGenericZoom = 5;
constexpr uint8_t kGenericVScroll = 6;
constexpr uint8_t kGenericHScroll = 7;
constexpr uint8_t kGenericRotate = 8;

constexpr size_t kHeaderSize = 4;
constexpr size_t kMaxPacketSize = 64 * 1024;

uint16_t U16_AT(const uint8_t* p) {
    return (p[0] << 8) | p[1];
}

}  // namespace

struct UibcServer::ServerThread : public Thread {
    explicit ServerThread(UibcServer* server)
        // Events are forwarded to Java from this thread.
        : Thread(true /* canCallJava */), mServer(server) {}

  private:
    UibcServer* mServer;

    bool threadLoop() override { return mServer->threadLoop(); }
};

UibcServer::UibcServer(const sp<Listener>& listener) : mListener(listener) {}

UibcServer::~UibcServer() {
    stop();
}

status_t UibcServer::start(int32_t* port) {
    if (pipe2(mStopPipe, O_CLOEXEC) < 0) {
        return -errno;
    }

    mListenFd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (mListenFd < 0) {
        return -errno;
    }

    int on = 1;
    setsockopt(mListenFd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = 0;

    socklen_t addrLen = sizeof(addr);
    if (bind(mListenFd, (const struct sockaddr*)&addr, sizeof(addr)) < 0 ||
        listen(mListenFd, 1) < 0 || getsockname(mListenFd, (struct sockaddr*)&addr, &addrLen) < 0) {
        status_t err = -errno;
        ALOGE("Failed to set up UIBC socket: %s", strerror(errno));
        stop();
        return err;
    }

    *port = ntohs(addr.sin_port);

    mThread = new ServerThread(this);
    status_t err = mThread->run("UibcServer");
    if (err != OK) {
        mThread.clear();
        stop();
        return err;
    }

    ALOGI("Listening for UIBC connection on port %d", *port);

    return OK;
}

void UibcServer::stop() {
    if (mThread != nullptr) {
        mThread->requestExit();
        if (mStopPipe[1] >= 0) {
            char c = 0;
            TEMP_FAILURE_RETRY(write(mStopPipe[1], &c, 1));
        }
        mThread->requestExitAndWait();
        mThread.clear();
    }

    for (int* fd : {&mListenFd, &mStopPipe[0], &mStopPipe[1]}) {
        if (*fd >= 0) {
            close(*fd);
            *fd = -1;
        }
    }
}

bool UibcServer::threadLoop() {
    struct pollfd fds[2] = {
            {.fd = mListenFd, .events = POLLIN},
            {.fd = mStopPipe[0], .events = POLLIN},
    };

    if (TEMP_FAILURE_RETRY(poll(fds, 2, -1)) < 0 || fds[1].revents) {
        return false;
    }

    int fd = accept4(mListenFd, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0) {
        return true;
    }

    ALOGI("UIBC client connected");

    int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));

    handleClient(fd);
    close(fd);
    destroyHidDevices();

    ALOGI("UIBC client disconnected");

    // Thread stops looping once requestExit() was called, stop() also wakes up poll()
    return true;
}

void UibcServer::handleClient(int fd) {
    std::vector<uint8_t> buffer;

    for (;;) {
        std::vector<struct pollfd> fds = {
                {.fd = fd, .events = POLLIN},
                {.fd = mStopPipe[0], .events = POLLIN},
        };
        for (const auto& [key, device] : mHidDevices) {
            fds.push_back({.fd = device.fd, .events = POLLIN});
        }

        if (TEMP_FAILURE_RETRY(poll(fds.data(), fds.size(), -1)) < 0 || fds[1].revents) {
            return;
        }

        for (auto& [key, device] : mHidDevices) {
            for (size_t i = 2; i < fds.size(); ++i) {
                if (fds[i].fd == device.fd && fds[i].revents) {
                    handleHidDeviceEvent(device);
                }
            }
        }

        if (!fds[0].revents) {
            continue;
        }

        uint8_t tmp[4096];
        ssize_t n = TEMP_FAILURE_RETRY(read(fd, tmp, sizeof(tmp)));
        if (n <= 0) {
            return;
        }

        buffer.insert(buffer.end(), tmp, tmp + n);

        size_t offset = 0;
        while (buffer.size() - offset >= kHeaderSize) {
            size_t length = U16_AT(&buffer[offset + 2]);
            if (length < kHeaderSize || length > kMaxPacketSize) {
                ALOGE("Invalid UIBC packet length %zu", length);
                return;
            }

            if (buffer.size() - offset < length) {
                break;
            }

            handlePacket(&buffer[offset], length);
            offset += length;
        }

        buffer.erase(buffer.begin(), buffer.begin() + offset);
    }
}

void UibcServer::handlePacket(const uint8_t* data, size_t size) {
    // Header: version (3 bits), T (1 bit), reserved (8 bits),
    // input category (4 bits), length (16 bits), [timestamp (16 bits)]
    bool hasTimestamp = data[0] & 0x10;
    uint8_t category = data[1] & 0x0f;

    size_t offset = kHeaderSize + (hasTimestamp ? 2 : 0);
    if (offset > size) {
        return;
    }

    if (category == kCategoryHidc) {
        handleHidcInput(&data[offset], size - offset);
        return;
    }

    if (category != kCategoryGeneric) {
        ALOGV("Ignoring UIBC input category %d", category);
        return;
    }

    // Generic input body: ID (8 bits), length (16 bits), describe
    while (size - offset >= 3) {
        uint8_t id = data[offset];
        size_t length = U16_AT(&data[offset + 1]);
        offset += 3;

        if (size - offset < length) {
            ALOGE("Truncated UIBC generic input %d", id);
            return;
        }

        handleGenericInput(id, &data[offset], length);
        offset += length;
    }
}

void UibcServer::handleGenericInput(uint8_t id, const uint8_t* data, size_t size) {
    UibcEvent event;

    switch (id) {
        case kGenericTouchDown:
        case kGenericTouchUp:
        case kGenericTouchMove: {
            // Number of pointers (8 bits), then per pointer:
            // pointer ID (8 bits), X (16 bits), Y (16 bits)
            if (size < 1) {
                return;
            }

            size_t count = data[0];
            if (size < 1 + count * 5) {
                return;
            }

            event.type = id == kGenericTouchDown ? UibcEvent::TOUCH_DOWN
                         : id == kGenericTouchUp ? UibcEvent::TOUCH_UP
                                                 : UibcEvent::TOUCH_MOVE;

            for (size_t i = 0; i < count; ++i) {
                const uint8_t* p = &data[1 + i * 5];
                event.pointers.push_back({p[0], U16_AT(&p[1]), U16_AT(&p[3])});
            }
            break;
        }

        case kGenericKeyDown:
        case kGenericKeyUp: {
            // Reserved (8 bits), key code 1 (16 bits), key code 2 (16 bits)
            if (size < 5) {
                return;
            }

            event.type = id == kGenericKeyDown ? UibcEvent::KEYBOARD_DOWN : UibcEvent::KEYBOARD_UP;
            event.keyCode1 = U16_AT(&data[1]);
            event.keyCode2 = U16_AT(&data[3]);
            break;
        }

        case kGenericVScroll:
        case kGenericHScroll: {
            // Unit (2 bits), direction (1 bit), number of scroll (13 bits)
            if (size < 2) {
                return;
            }

            uint16_t value = U16_AT(data);
            int32_t amount = value & 0x1fff;

            event.type = id == kGenericVScroll ? UibcEvent::VSCROLL : UibcEvent::HSCROLL;
            event.amount = (value & 0x2000) ? -amount : amount;
            break;
        }

        case kGenericZoom:
        case kGenericRotate:
        default:
            ALOGV("Ignoring UIBC generic input %d", id);
            return;
    }

    mListener->onUibcEvent(event);
}

void UibcServer::handleHidcInput(const uint8_t* data, size_t size) {
    // HIDC body: input path (8 bits), HID type (8 bits), usage (8 bits),
    // length (16 bits), HID input report or report descriptor
    while (size >= 5) {
        uint8_t path = data[0];
        uint8_t type = data[1];
        uint8_t usage = data[2];
        size_t length = U16_AT(&data[3]);
        data += 5;
        size -= 5;

        if (length > size) {
            ALOGE("Truncated UIBC HIDC input");
            return;
        }

        if (usage == kHidcUsageReportDescriptor) {
            createHidDevice(path, type, data, length);
        } else if (usage == kHidcUsageInputReport) {
            auto it = mHidDevices.find((path << 8) | type);
            if (it == mHidDevices.end()) {
                ALOGV("Dropping HID report for type %d without descriptor", type);
            } else if (length > UHID_DATA_MAX) {
                ALOGE("HID report too large (%zu)", length);
            } else {
                struct uhid_event ev = {};
                ev.type = UHID_INPUT2;
                ev.u.input2.size = length;
                memcpy(ev.u.input2.data, data, length);
                if (TEMP_FAILURE_RETRY(write(it->second.fd, &ev, sizeof(ev))) < 0) {
                    ALOGE("Failed to write HID report: %s", strerror(errno));
                }
            }
        }

        data += length;
        size -= length;
    }
}

void UibcServer::createHidDevice(uint8_t path, uint8_t type, const uint8_t* descriptor,
                                 size_t size) {
    uint16_t key = (path << 8) | type;

    auto it = mHidDevices.find(key);
    if (it != mHidDevices.end()) {
        if (it->second.descriptor == std::vector<uint8_t>(descriptor, descriptor + size)) {
            return;
        }
        close(it->second.fd);
        mHidDevices.erase(it);
    }

    if (size > HID_MAX_DESCRIPTOR_SIZE) {
        ALOGE("HID report descriptor too large (%zu)", size);
        return;
    }

    int fd = open("/dev/uhid", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        ALOGE("Failed to open /dev/uhid: %s", strerror(errno));
        return;
    }

    const char* typeName = type < std::size(kHidcTypeNames) ? kHidcTypeNames[type] : "Unknown";

    struct uhid_event ev = {};
    ev.type = UHID_CREATE2;
    snprintf(reinterpret_cast<char*>(ev.u.create2.name), sizeof(ev.u.create2.name),
             "Wi-Fi Display %s", typeName);
    snprintf(reinterpret_cast<char*>(ev.u.create2.phys), sizeof(ev.u.create2.phys),
             "wfd-uibc/%d/%d", path, type);
    ev.u.create2.rd_size = size;
    ev.u.create2.bus = BUS_VIRTUAL;
    memcpy(ev.u.create2.rd_data, descriptor, size);

    if (TEMP_FAILURE_RETRY(write(fd, &ev, sizeof(ev))) < 0) {
        ALOGE("Failed to create HID device: %s", strerror(errno));
        close(fd);
        return;
    }

    ALOGI("Created HID device for %s", typeName);

    HidDevice& device = mHidDevices[key];
    device.fd = fd;
    device.descriptor.assign(descriptor, descriptor + size);
}

void UibcServer::handleHidDeviceEvent(HidDevice& device) {
    struct uhid_event ev = {};
    if (TEMP_FAILURE_RETRY(read(device.fd, &ev, sizeof(ev))) <= 0) {
        return;
    }

    // The sink can't answer feature report requests, fail them right away
    // instead of letting drivers wait for a timeout.
    struct uhid_event reply = {};
    if (ev.type == UHID_GET_REPORT) {
        reply.type = UHID_GET_REPORT_REPLY;
        reply.u.get_report_reply.id = ev.u.get_report.id;
        reply.u.get_report_reply.err = EIO;
    } else if (ev.type == UHID_SET_REPORT) {
        reply.type = UHID_SET_REPORT_REPLY;
        reply.u.set_report_reply.id = ev.u.set_report.id;
        reply.u.set_report_reply.err = EIO;
    } else {
        return;
    }

    TEMP_FAILURE_RETRY(write(device.fd, &reply, sizeof(reply)));
}

void UibcServer::destroyHidDevices() {
    // Closing the fd destroys the device
    for (auto& [key, device] : mHidDevices) {
        close(device.fd);
    }
    mHidDevices.clear();
}

}  // namespace android
