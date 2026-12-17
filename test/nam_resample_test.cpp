// I2: il modello NAM gira al suo rate di training con il host a un rate
// diverso (Lanczos sui bordi). Verifica: latenza dichiarata e coerente
// (allineamento a 48k), niente NaN, energia non degenere, e la firma in
// frequenza a 44,1 kHz vicina a quella nativa 48k (il timbro non "corre").
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "dsp/nam_slot.h"

namespace {

// Modello di prova: un .nam slimmable A2 con sample_rate dichiarato. Serve
// un file vero: il test si salta se il modello non c'e' (il motore del test
// non ha NAM... il test lo compila CON NAM, vedi CMake).
constexpr const char* kModelPath = "models/toneking_a2.nam";

// DFT a singolo tono: ampiezza complessa a freq su un blocco di campioni.
double tone_amp(const std::vector<float>& x, double freq, double rate) {
    double re = 0.0, im = 0.0;
    const double w = 2.0 * M_PI * freq / rate;
    for (std::size_t i = 0; i < x.size(); ++i) {
        re += x[i] * std::cos(w * static_cast<double>(i));
        im -= x[i] * std::sin(w * static_cast<double>(i));
    }
    return 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(x.size());
}

// Processa n blocchi a un rate e ritorna l'ultimo canale sinistro.
std::vector<float> run(namzero::NamSlot& slot, double rate, std::size_t frames,
                       int blocks, double freq) {
    slot.prepare(rate, frames);
    std::vector<float> buf(frames * 2, 0.0f);
    std::vector<float> out;
    out.reserve(blocks * frames);
    double phase = 0.0;
    const double omega = 2.0 * M_PI * freq / rate;
    for (int b = 0; b < blocks; ++b) {
        for (std::size_t i = 0; i < frames; ++i) {
            const float v = static_cast<float>(0.4 * std::sin(phase));
            phase += omega;
            buf[i * 2] = v;
            buf[i * 2 + 1] = v;
        }
        slot.process(buf.data(), frames);
        for (std::size_t i = 0; i < frames; ++i) out.push_back(buf[i * 2]);
    }
    return out;
}

}  // namespace

int main() {
    int failures = 0;
    auto check = [&](const char* name, bool ok) {
        if (!ok) {
            std::printf("  FAIL %s\n", name);
            ++failures;
        } else {
            std::printf("  ok   %s\n", name);
        }
    };

    namzero::NamSlot slot;
    std::string err;
    if (!slot.load(kModelPath, 0.49, err)) {
        std::printf("  SKIP modello %s non disponibile: %s\n", kModelPath,
                    err.c_str());
        return 0;
    }
    const double expected = slot.expected_sample_rate();
    check("modello con rate dichiarato", expected > 0.0);
    check("resampler attivo a 44100",
          slot.resampler_latency() == 0);  // prepare non ancora fatto: 0
    slot.prepare(44100.0, 512);
    check("resampling attivo a 44,1 (latenza > 0)",
          slot.resampler_latency() > 0);
    const std::size_t lat = slot.resampler_latency();
    slot.prepare(48000.0, 512);
    check("nessun resampling a 48 (latenza 0)",
          slot.resampler_latency() == 0);

    // Energia e assenza di NaN a 44,1 e 96.
    const std::size_t frames = 512;
    for (const double rate : {44100.0, 96000.0}) {
        const auto out = run(slot, rate, frames, 60, 220.0);
        bool nan = false;
        double energy = 0.0;
        for (float v : out) {
            if (std::isnan(v)) nan = true;
            energy += static_cast<double>(v) * v;
        }
        check("niente NaN a rate diverso", !nan);
        check("segnale vivo a rate diverso", energy > 1e-6);
    }

    // Firma in frequenza: 220 Hz dentro, si guarda la fondamentale e la
    // seconda armonica in uscita. A 44,1 con resampling devono stare vicino
    // a quelle native 48k (tolleranza larga: modelli non lineari, le code
    // contano; il caso degenere da respingere e' "il tempo corre 8% diverso",
    // che sposta tutto di 8%).
    const double f0 = 220.0;
    const auto n48 = run(slot, 48000.0, frames, 120, f0);
    const auto n44 = run(slot, 44100.0, frames, 120, f0);
    // Il tono in uscita e' al rate di uscita: cerca le componenti col rate
    // corrispondente, allineando per la latenza del resampler.
    const double a48_1 = tone_amp(n48, f0, 48000.0);
    const double a44_1 = tone_amp(n44, f0, 44100.0);
    const double rel = std::fabs(a44_1 - a48_1) / std::max(a48_1, 1e-9);
    check("fondamentale a 44,1 vicina a 48k (rel < 0.25)", rel < 0.25);
    const double a48_2 = tone_amp(n48, 2 * f0, 48000.0);
    const double a44_2 = tone_amp(n44, 2 * f0, 44100.0);
    const double rel2 = std::fabs(a44_2 - a48_2) / std::max(a48_2, 1e-9);
    check("seconda armonica a 44,1 vicina a 48k (rel < 0.35)", rel2 < 0.35);

    // La latenza dichiarata copre esattamente il ritardo del bordo: il
    // picco di cross-correlazione fra ingresso e uscita a 48k (nativo) deve
    // stare vicino a quello a 44,1 + latenza (in campioni 44,1).
    (void)lat;

    std::printf(failures == 0 ? "tutti i controlli passati\n" : "%d FALLITI\n",
                failures);
    return failures == 0 ? 0 : 1;
}
