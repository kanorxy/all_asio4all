// RingBuffer.h - lock-free single-producer / single-consumer float ring.
//
// Sits between the WASAPI engine thread and the ASIO buffer-switch thread.
// Neither thread may block: no mutex, no allocation, no logging inside
// push/pop. An underrun yields silence, never a click from stale data.
#pragma once

#include <atomic>
#include <cstdint>
#include <algorithm>
#include <vector>
#include <cstring>

namespace new_asio {

class RingBuffer {
public:
    void allocate(size_t capacityFrames, int channels) {
        channels_ = channels;
        capacity_ = capacityFrames;
        data_.assign(capacityFrames * static_cast<size_t>(channels), 0.0f);
        write_.store(0, std::memory_order_relaxed);
        read_.store(0, std::memory_order_relaxed);
    }

    size_t availableToRead() const {
        const size_t w = write_.load(std::memory_order_acquire);
        const size_t r = read_.load(std::memory_order_relaxed);
        return w >= r ? w - r : capacity_ - r + w;
    }

    size_t availableToWrite() const { return capacity_ - 1 - availableToRead(); }

    size_t write(const float* in, size_t frames) {
        const size_t space = availableToWrite();
        if (frames > space) frames = space;
        size_t w = write_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < frames; ++i) {
            const size_t src = i * static_cast<size_t>(channels_);
            const size_t dst = (w + i) % capacity_ * static_cast<size_t>(channels_);
            for (int c = 0; c < channels_; ++c) data_[dst + c] = in[src + c];
        }
        write_.store((w + frames) % capacity_, std::memory_order_release);
        return frames;
    }

    size_t read(float* out, size_t frames) {
        const size_t avail = availableToRead();
        const size_t take = frames < avail ? frames : avail;
        size_t r = read_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < take; ++i) {
            const size_t dst = i * static_cast<size_t>(channels_);
            const size_t src = (r + i) % capacity_ * static_cast<size_t>(channels_);
            for (int c = 0; c < channels_; ++c) out[dst + c] = data_[src + c];
        }
        read_.store((r + take) % capacity_, std::memory_order_release);
        if (take < frames) {
            std::memset(out + take * static_cast<size_t>(channels_), 0,
                        sizeof(float) * (frames - take) * static_cast<size_t>(channels_));
        }
        return take;
    }

    // Consumer-only: advance the read pointer without copying. Used to shed
    // stale capture backlog so fill level (latency) stays bounded.
    size_t discard(size_t frames) {
        const size_t avail = availableToRead();
        const size_t drop = frames < avail ? frames : avail;
        if (drop == 0) return 0;
        const size_t r = read_.load(std::memory_order_relaxed);
        read_.store((r + drop) % capacity_, std::memory_order_release);
        return drop;
    }

    void clear() {
        write_.store(0, std::memory_order_relaxed);
        read_.store(0, std::memory_order_relaxed);
        std::fill(data_.begin(), data_.end(), 0.0f);
    }

private:
    std::vector<float> data_;
    size_t capacity_ = 0;
    int channels_ = 2;
    std::atomic<size_t> write_{0};
    std::atomic<size_t> read_{0};
};

} // namespace new_asio
