#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "audio/audio_config.h"
#include "audio/audio_defaults.h"
#include "audio/frame_ring.h"

namespace namzero {

// Full-duplex WASAPI (shared mode) su un'unica interfaccia, con la stessa
// superficie pubblica di AlsaDuplex e CoreAudioDuplex: main.cpp non sa quale
// dei tre sta usando.
//
// Struttura, ricalcata sul backend CoreAudio perche' e' il modello giusto:
//
//   thread WASAPI ---capture---> [anello in]  ---> read_i32
//   thread WASAPI <--playback--- [anello out] <--- write_i32
//
// Una differenza da CoreAudio che vale la pena sapere: in shared mode il mixer
// di Windows impone il periodo dell'engine (~10 ms a 48 kHz su un device
// tipico). Il periodo chiesto con audio.buffer e' un *desiderio*: se il driver
// concede IAudioClient3::InitializeSharedAudioStream si usa quello, altrimenti
// si usa il periodo dell'engine e lo si dichiara. La latenza che ne esce non va
// nascosta: e' quella che il device puo' dare in shared.
//
// I due IAudioClient sono attivati sullo stesso device fisico: un endpoint di
// render e il suo corrispondente di capture (vedi capture_partner()). Non sono
// lo stesso IMMDevice per forza: in WASAPI l'endpoint e' per-direzione, e solo
// le interfacce full-duplex ne espongono due che si corrispondono.
//
// Un solo thread fa capture e render: i due IAudioClient vivono nella stessa
// thread-affinity (MTA) e non serve marshalare interfacce COM fra thread.
class WasapiDuplex {
public:
    WasapiDuplex() = default;
    ~WasapiDuplex();

    WasapiDuplex(const WasapiDuplex&) = delete;
    WasapiDuplex& operator=(const WasapiDuplex&) = delete;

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

    // Come CoreAudio: un errore qui significa device fermo, non un xrun
    // recuperabile. Si dice di no, main.cpp esce dal loop e riapre.
    bool recover(int err, bool capture_side);

    bool prime_playback(std::size_t frames);

    unsigned rate() const { return rate_; }
    unsigned period_frames() const { return period_frames_; }
    unsigned periods() const { return periods_; }
    unsigned buffer_frames() const { return buffer_frames_; }
    unsigned input_channel() const { return input_; }
    unsigned output_channel() const { return output_; }
    const std::string& device() const { return device_; }

    // Glitch contati dal thread del device (non arrivano come errore al
    // chiamante): pacchetti persi in cattura, silenzio riempito in uscita.
    unsigned long overruns() const { return overruns_.load(std::memory_order_relaxed); }
    unsigned long underruns() const { return underruns_.load(std::memory_order_relaxed); }

private:
    // Cosa fa il thread del device: tutto cio' che tocca COM deve stare qui,
    // cosi' gli oggetti COM non attraversano mai un confine di thread. I
    // puntatori COM (IAudioClient e i servizi) sono variabili locali di questa
    // funzione: la classe non ne tiene nessuno.
    void run_device_thread(std::wstring render_id, std::wstring capture_id,
                           unsigned want_rate, unsigned want_period_frames);
    void clear();

    std::thread thread_;
    std::atomic<bool> running_{false};
    // Falso finche' il loop applicativo non ha letto il primo periodo: serve
    // a scartare l'accumulo iniziale (vedi read_i32).
    bool primed_read_ = false;
    std::atomic<bool> stopping_{false};
    // Errore fatale dal thread del device (device invalidato): read/write
    // devono smettere di aspettare e far riaprire il motore.
    std::atomic<bool> failed_{false};

    std::string device_;
    unsigned rate_ = 0;
    unsigned period_frames_ = 0;
    unsigned periods_ = 0;
    unsigned buffer_frames_ = 0;
    unsigned input_ = 0;
    unsigned output_ = 0;
    // Scritto dal device thread prima di segnalare ready_event_; letto da
    // open() dopo l'attesa (l'evento e' la barriera, non serve altro).
    std::string init_error_;

    FrameRing in_ring_;
    FrameRing out_ring_;

    // Handle Win32 (void* per non mettere <windows.h> nell'header).
    // in_event_/out_event_ svegliano read_i32/write_i32; cap_event_/
    // render_event_ arrivano dal device; ready_event_ serve alla stretta di
    // mano di open().
    void* in_event_ = nullptr;
    void* out_event_ = nullptr;
    void* cap_event_ = nullptr;
    void* render_event_ = nullptr;
    void* ready_event_ = nullptr;

    std::atomic<unsigned long> overruns_{0};
    std::atomic<unsigned long> underruns_{0};
    unsigned long long frames_seen_ = 0;   // scritto solo dal device thread
};

// Elenco dei device che possono fare duplex (ingresso E uscita), in JSON.
// Stessa forma del corrispettivo CoreAudio: {"name","in","out","rate","default"}.
std::string list_devices_json();

}  // namespace namzero
