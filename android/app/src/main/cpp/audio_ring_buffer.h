#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

/// 无锁单生产者单消费者 (SPSC) 立体声音频环形缓冲区
/// 模拟器线程写入 int16_t 立体声采样，AAudio 实时线程无锁读取，零堆分配与互斥锁竞争。
class AudioRingBuffer {
public:
    explicit AudioRingBuffer(size_t capacityFrames = 16384)
        : capacity_(capacityFrames), buffer_(capacityFrames * 2, 0) {}

    size_t write(const int16_t* stereoSamples, size_t frameCount) {
        const size_t r = readIdx_.load(std::memory_order_acquire);
        const size_t w = writeIdx_.load(std::memory_order_relaxed);
        const size_t freeFrames = capacity_ - (w - r) - 1;
        const size_t toWrite = frameCount < freeFrames ? frameCount : freeFrames;
        if (toWrite == 0) return 0;

        for (size_t i = 0; i < toWrite; ++i) {
            const size_t pos = ((w + i) % capacity_) * 2;
            buffer_[pos] = stereoSamples[i * 2];
            buffer_[pos + 1] = stereoSamples[i * 2 + 1];
        }
        writeIdx_.store(w + toWrite, std::memory_order_release);
        return toWrite;
    }

    size_t read(int16_t* outStereo, size_t frameCount) {
        const size_t w = writeIdx_.load(std::memory_order_acquire);
        const size_t r = readIdx_.load(std::memory_order_relaxed);
        const size_t avail = w - r;
        const size_t toRead = frameCount < avail ? frameCount : avail;

        for (size_t i = 0; i < toRead; ++i) {
            const size_t pos = ((r + i) % capacity_) * 2;
            outStereo[i * 2] = buffer_[pos];
            outStereo[i * 2 + 1] = buffer_[pos + 1];
        }
        if (toRead < frameCount) {
            std::memset(outStereo + toRead * 2, 0, (frameCount - toRead) * 2 * sizeof(int16_t));
        }
        readIdx_.store(r + toRead, std::memory_order_release);
        return toRead;
    }

    void clear() {
        readIdx_.store(writeIdx_.load(std::memory_order_acquire), std::memory_order_release);
    }

private:
    size_t capacity_;
    std::vector<int16_t> buffer_;
    std::atomic<size_t> readIdx_{0};
    std::atomic<size_t> writeIdx_{0};
};
