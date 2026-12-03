#pragma once

#include <AudioToolbox/AudioToolbox.h>
#include <mach/semaphore.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "audio/audio_config.h"
#include "audio/audio_defaults.h"

namespace namzero {

// Full-duplex su un unico device CoreAudio, con la stessa superficie di
// AlsaDuplex: main.cpp non sa quale dei due sta usando.
//
// Differenza strutturale da ALSA, che determina tutto il resto: su CoreAudio
// il device chiama, non il motore. Il loop applicativo (main.cpp) resta
// com'e' - legge un periodo, processa, scrive un periodo - e il ponte sono
// due anelli single-producer/single-consumer:
//
//   IOProc ----capture----> [anello in]  ---> read_i32
//   IOProc <---playback---- [anello out] <--- write_i32
//
// Regole che tengono il callback realtime sano:
//   - nell'IOProc nessun lock, nessuna allocazione, nessuna syscall bloccante;
//   - la sveglia del thread applicativo e' un semaforo Mach (semaphore_signal
//     non blocca mai chi segnala, al contrario di una condition variable);
//   - gli indici degli anelli sono atomici con release/acquire.
//
// Il device espone float32 interleaved (verificato sulle interfacce USB
// class-compliant); qui si converte in int32 perche' il contratto storico del
// motore e' S32 interleaved con la conversione fatta dal chiamante. La scala
// di conversione e' la stessa di main.cpp, cosi' i livelli non cambiano.
class CoreAudioDuplex {
public:
    CoreAudioDuplex() = default;
    ~CoreAudioDuplex();

    CoreAudioDuplex(const CoreAudioDuplex&) = delete;
    CoreAudioDuplex& operator=(const CoreAudioDuplex&) = delete;

    bool open(const AudioConfig& cfg, std::string& err);
    void close();

    bool online() const { return running_.load(std::memory_order_acquire); }

    // Parametri nominali senza aprire nulla: modalita' offline, come in ALSA.
    void configure_offline(unsigned rate, unsigned period_frames, unsigned periods,
                           unsigned input, unsigned output);

    // Bloccante: attende il periodo completo. Ritorna frames, oppure -EIO se il
    // device ha smesso di consegnare (sparito, stop, sospensione).
    long read_i32(int32_t* dst, std::size_t frames);
    long write_i32(const int32_t* src, std::size_t frames);

    // Su CoreAudio gli xrun non arrivano come errore: il HAL riempie o scarta
    // e prosegue. Un errore qui significa che il device e' fermo davvero.
    bool recover(int err, bool capture_side);

    bool prime_playback(std::size_t frames);

    unsigned rate() const { return rate_; }
    unsigned period_frames() const { return period_frames_; }
    unsigned periods() const { return periods_; }
    unsigned buffer_frames() const { return buffer_frames_; }
    unsigned input_channel() const { return input_; }
    unsigned output_channel() const { return output_; }
    const std::string& device() const { return device_; }

    // Quante volte il device ha consegnato piu' o meno di quanto il motore
    // consumava: sono gli xrun veri, quelli che su ALSA arrivano come -EPIPE.
    unsigned long overruns() const { return overruns_.load(std::memory_order_relaxed); }
    unsigned long underruns() const { return underruns_.load(std::memory_order_relaxed); }

private:
    // Anello di frame int32 interleaved. Un solo produttore e un solo
    // consumatore per anello, sempre thread diversi: nessun lock.
    // Si tiene un frame di sentinella per distinguere pieno da vuoto, quindi
    // la capacita' utile e' `capacity` con buffer di `capacity + 1` frame.
    struct FrameRing {
        std::vector<int32_t> buf;
        std::size_t capacity = 0;
        std::atomic<std::size_t> write{0};
        std::atomic<std::size_t> read{0};

        void reset(std::size_t frames);
        std::size_t used() const;
        std::size_t free_frames() const { return capacity - used(); }
        std::size_t push(const int32_t* src, std::size_t frames);
        std::size_t pop(int32_t* dst, std::size_t frames);
    };

    static OSStatus io_proc(AudioDeviceID device, const AudioTimeStamp* now,
                            const AudioBufferList* input, const AudioTimeStamp* input_time,
                            AudioBufferList* output, const AudioTimeStamp* output_time,
                            void* user);
    OSStatus on_io(const AudioBufferList* input, AudioBufferList* output);

    bool resolve_device(const std::string& want, AudioDeviceID& out, std::string& err);
    bool ensure_format(std::string& err);
    bool set_rate(unsigned want, std::string& err);
    bool set_buffer_frames(unsigned want, std::string& err);
    void clear();

    // L'id del device HAL e la stringa con cui l'ha chiesto l'utente sono
    // due cose diverse: tenerli distinti evita confusione a ogni uso.
    AudioDeviceID dev_id_ = kAudioObjectUnknown;
    AudioDeviceIOProcID proc_ = nullptr;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopping_{false};

    std::string device_;
    unsigned rate_ = 0;
    unsigned period_frames_ = 0;
    unsigned periods_ = 0;
    unsigned buffer_frames_ = 0;
    unsigned input_ = 0;
    unsigned output_ = 0;

    // Formato realmente in uso sul device.
    AudioStreamBasicDescription format_{};
    unsigned bytes_per_frame_ = 0;
    unsigned device_channels_ = 2;

    FrameRing in_ring_;
    FrameRing out_ring_;
    std::vector<int32_t> in_scratch_;
    std::vector<int32_t> out_scratch_;
    std::size_t scratch_frames_ = 0;

    semaphore_t in_sem_ = MACH_PORT_NULL;
    semaphore_t out_sem_ = MACH_PORT_NULL;

    std::atomic<unsigned long> overruns_{0};
    std::atomic<unsigned long> underruns_{0};
};

// Elenco dei device utilizzabili (ingresso E uscita: il motore fa duplex su un
// solo device), in JSON. Lo consuma la web UI: su macOS non c'e' `aplay -l` da
// interrogare, e il backend e' comunque l'unico che sa quali device esistono.
std::string list_devices_json();

}  // namespace namzero
