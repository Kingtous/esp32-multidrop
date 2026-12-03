#pragma once

#include <mutex>

inline std::mutex &storageMutex() {
    static std::mutex mutex;
    return mutex;
}

using StorageGuard = std::lock_guard<std::mutex>;
