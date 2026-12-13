#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace namzero {

// Anello di frame int32 interleaved. Un solo produttore e un solo
// consumatore per anello, sempre thread diversi: nessun lock.
// Si tiene un frame di sentinella per distinguere pieno da vuoto, quindi
// la capacita' utile e' `capacity` con buffer di `capacity + 1` frame.
//
// Era annidato in CoreAudioDuplex; vive qui perche' lo usano tutti i backend
// che hanno un callback del device (CoreAudio e WASAPI). Il comportamento e'
// identico a prima: e' stato spostato, non riscritto.
struct FrameRing {
    std::vector<int32_t> buf;
    std::size_t capacity = 0;
    std::atomic<std::size_t> write{0};
    std::atomic<std::size_t> read{0};

    // Canali per frame: il motore lavora sempre su 2 interleaved.
    static constexpr unsigned kChannels = 2;

    void reset(std::size_t frames) {
        capacity = frames;
        // Un frame in piu': serve a distinguere "pieno" da "vuoto" senza un
        // contatore aggiuntivo.
        buf.assign((frames + 1) * kChannels, 0);
        write.store(0, std::memory_order_relaxed);
        read.store(0, std::memory_order_relaxed);
    }

    std::size_t used() const {
        const std::size_t w = write.load(std::memory_order_acquire);
        const std::size_t r = read.load(std::memory_order_acquire);
        return (w >= r) ? (w - r) : (capacity + 1 - r + w);
    }

    std::size_t free_frames() const { return capacity - used(); }

    std::size_t push(const int32_t* src, std::size_t frames) {
        std::size_t w = write.load(std::memory_order_relaxed);
        const std::size_t r = read.load(std::memory_order_acquire);
        const std::size_t freef = ((w >= r) ? (capacity + 1 - w + r) : (r - w)) - 1;
        const std::size_t n = std::min(frames, freef);
        for (std::size_t i = 0; i < n; ++i) {
            std::memcpy(&buf[w * kChannels], src + i * kChannels,
                        kChannels * sizeof(int32_t));
            w = (w + 1 > capacity) ? 0 : w + 1;
        }
        write.store(w, std::memory_order_release);
        return n;
    }

    // Scarta campioni senza copiarli: serve a riallineare quando il produttore
    // e' andato avanti piu' del consumatore. Senza, l'accumulo resta per
    // sempre e diventa latenza: e' quello che succede all'avvio, quando il
    // device riempie l'anello mentre il motore finisce di preparare MIDI e
    // socket, e che puo' ripetersi a ogni stallo del thread applicativo.
    std::size_t discard(std::size_t frames) {
        std::size_t r = read.load(std::memory_order_relaxed);
        const std::size_t w = write.load(std::memory_order_acquire);
        const std::size_t avail = (w >= r) ? (w - r) : (capacity + 1 - r + w);
        const std::size_t n = std::min(frames, avail);
        r = (r + n) % (capacity + 1);
        read.store(r, std::memory_order_release);
        return n;
    }

    std::size_t pop(int32_t* dst, std::size_t frames) {
        std::size_t r = read.load(std::memory_order_relaxed);
        const std::size_t w = write.load(std::memory_order_acquire);
        const std::size_t avail = (w >= r) ? (w - r) : (capacity + 1 - r + w);
        const std::size_t n = std::min(frames, avail);
        for (std::size_t i = 0; i < n; ++i) {
            std::memcpy(dst + i * kChannels, &buf[r * kChannels],
                        kChannels * sizeof(int32_t));
            r = (r + 1 > capacity) ? 0 : r + 1;
        }
        read.store(r, std::memory_order_release);
        return n;
    }
};

}  // namespace namzero
