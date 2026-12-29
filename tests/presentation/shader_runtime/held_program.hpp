#pragma once
// A program file whose opening does not come back, as a start call that Windows does not let go (Windows only): the file is held with
// an oplock, and whoever opens it waits until this object is gone.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <chrono>
#include <filesystem>
#include <thread>

class HeldProgram final {
public:
    // A copy of `program` that is held. held() is false when the system gives no oplock on it.
    explicit HeldProgram(const std::filesystem::path& program, const std::filesystem::path& copy) : copy_(copy) {
        std::error_code error;
        std::filesystem::copy_file(program, copy_, std::filesystem::copy_options::overwrite_existing, error);
        event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        // Something may still look at the new file, for example a virus scanner.
        for (int tries = 0; !error && event_ && tries < 100 && !held_; ++tries) {
            file_ = CreateFileW(copy_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (file_ != INVALID_HANDLE_VALUE) {
                waiting_ = {};
                waiting_.hEvent = event_;
                ResetEvent(event_);
                held_ = !DeviceIoControl(file_, FSCTL_REQUEST_BATCH_OPLOCK, nullptr, 0, nullptr, 0, nullptr, &waiting_) && GetLastError() == ERROR_IO_PENDING;
                if (!held_) close();
            }
            if (!held_) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    ~HeldProgram() {
        release();
        if (event_) CloseHandle(event_);
    }
    HeldProgram(const HeldProgram&) = delete;
    HeldProgram& operator=(const HeldProgram&) = delete;
    [[nodiscard]] bool held() const noexcept { return held_; }
    // Whoever waits goes on.
    void release() noexcept { close(); held_ = false; }
private:
    void close() noexcept {
        if (file_ == INVALID_HANDLE_VALUE) return;
        CloseHandle(file_); // ends the oplock and its request
        if (held_) WaitForSingleObject(event_, 5000);
        file_ = INVALID_HANDLE_VALUE;
    }
    std::filesystem::path copy_;
    HANDLE file_{INVALID_HANDLE_VALUE}, event_{};
    OVERLAPPED waiting_{};
    bool held_{};
};
