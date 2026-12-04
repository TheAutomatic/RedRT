#pragma once

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <mutex>
#include <shared_mutex>
#endif

namespace rdna4 {

// Lightweight reader-writer lock using native SRWLOCK on Windows (zero
// libwinpthread dependency under MinGW win32 thread model, static-init safe)
// and std::shared_mutex on POSIX hosts.
class RwLock {
public:
    RwLock() noexcept = default;
    RwLock(const RwLock&) = delete;
    RwLock& operator=(const RwLock&) = delete;

    void lock_shared() noexcept {
#if defined(_WIN32)
        AcquireSRWLockShared(&lock_);
#else
        lock_.lock_shared();
#endif
    }

    void unlock_shared() noexcept {
#if defined(_WIN32)
        ReleaseSRWLockShared(&lock_);
#else
        lock_.unlock_shared();
#endif
    }

    void lock() noexcept {
#if defined(_WIN32)
        AcquireSRWLockExclusive(&lock_);
#else
        lock_.lock();
#endif
    }

    void unlock() noexcept {
#if defined(_WIN32)
        ReleaseSRWLockExclusive(&lock_);
#else
        lock_.unlock();
#endif
    }

private:
#if defined(_WIN32)
    SRWLOCK lock_ = SRWLOCK_INIT;
#else
    std::shared_mutex lock_;
#endif
};

class ReadGuard {
public:
    explicit ReadGuard(RwLock& lock) noexcept : lock_(lock) { lock_.lock_shared(); }
    ~ReadGuard() noexcept { lock_.unlock_shared(); }
    ReadGuard(const ReadGuard&) = delete;
    ReadGuard& operator=(const ReadGuard&) = delete;

private:
    RwLock& lock_;
};

class WriteGuard {
public:
    explicit WriteGuard(RwLock& lock) noexcept : lock_(lock) { lock_.lock(); }
    ~WriteGuard() noexcept { lock_.unlock(); }
    WriteGuard(const WriteGuard&) = delete;
    WriteGuard& operator=(const WriteGuard&) = delete;

private:
    RwLock& lock_;
};

}  // namespace rdna4
