#pragma once
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdexcept>
#include <string>
#include <utility>

namespace jam2::audio {
// Owned on the device lifecycle thread. A close dialog in another Jam2
// process must not permit two instances to manipulate the same ASIO driver.
class AsioDriverLease {
public:
    explicit AsioDriverLease(const std::string& id) {
        const auto name = "Local\\Jam2-ASIO-" + id;
        handle_ = CreateMutexA(nullptr, FALSE, name.c_str());
        if (!handle_) throw std::runtime_error("Could not create ASIO ownership guard: " + std::to_string(GetLastError()));
        const DWORD result = WaitForSingleObject(handle_, 0);
        if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED) {
            const auto error = GetLastError(); CloseHandle(handle_); handle_ = nullptr;
            if (result == WAIT_TIMEOUT) throw std::runtime_error("This ASIO driver is still owned by a running Jam2 audio stream");
            throw std::runtime_error("Could not acquire ASIO ownership guard: " + std::to_string(error));
        }
    }
    ~AsioDriverLease() { if (handle_) { ReleaseMutex(handle_); CloseHandle(handle_); } }
    AsioDriverLease(const AsioDriverLease&) = delete;
    AsioDriverLease& operator=(const AsioDriverLease&) = delete;
    AsioDriverLease(AsioDriverLease&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
private:
    HANDLE handle_ = nullptr;
};
}
#endif
