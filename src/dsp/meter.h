#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace namzero {

// Misuratore di livello per l'uscita.
//
// Due valori con scopi diversi:
//   level_db = RMS del blocco appena elaborato: quanto esce adesso
//   peak_db  = massimo assoluto con decadimento lento: il picco "recente"
//
// Il picco con decadimento serve a uniformare i preset fra loro. Un RMS
// istantaneo oscilla troppo per confrontare due suoni (dipende da dove cade la
// pennata nel blocco); il massimo per blocco tenuto per qualche secondo e'
// stabile e leggibile.
//
// Tutto in dBFS: 0 = fondo scala. Valori sotto kFloor vengono riportati a
// kFloor invece di -inf, perche' il resto del sistema (JSON, UI) lavora meglio
// con un numero che con un caso speciale.
struct Meter {
    static constexpr float kFloor = -60.0f;
    // 7 dB/s: da 0 dBFS a fondo scala servono ~8 s, quindi un picco resta
    // leggibile almeno 3 s anche se era gia' basso. Prima erano 20 dB/s (~3 s
    // da fondo scala, ma solo ~1,5 s da -30): troppo veloce per uniformare i
    // preset, dove si guarda la tacca dopo aver smesso di suonare.
    static constexpr float kDecayDbPerSecond = 7.0f;

    float level_db = kFloor;
    float peak_db = kFloor;

    // Aggiorna con un blocco interleaved. sample_rate serve solo al
    // decadimento (dipende dal tempo, non dai campioni).
    void process(const float* interleaved, std::size_t frames,
                 unsigned sample_rate) {
        if (frames == 0) return;
        const std::size_t samples = frames * 2;
        double acc = 0.0;
        float pk = 0.0f;
        for (std::size_t i = 0; i < samples; ++i) {
            const float v = interleaved[i];
            acc += static_cast<double>(v) * v;
            const float a = std::fabs(v);
            if (a > pk) pk = a;
        }
        const float rms =
            static_cast<float>(std::sqrt(acc / static_cast<double>(samples)));
        level_db = to_db(rms);

        const float decay = sample_rate > 0
                                ? kDecayDbPerSecond * static_cast<float>(frames) /
                                      static_cast<float>(sample_rate)
                                : 0.0f;
        peak_db = std::max(to_db(pk), peak_db - decay);
    }

    void reset() {
        level_db = kFloor;
        peak_db = kFloor;
    }

    // Ampiezza lineare -> dBFS, con fondo scala kFloor.
    static float to_db(float amplitude) {
        if (amplitude <= 1e-6f) return kFloor;
        const float db = 20.0f * std::log10(amplitude);
        return db < kFloor ? kFloor : db;
    }
};

}  // namespace namzero
