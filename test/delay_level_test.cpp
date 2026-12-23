#include <cmath>
#include <cstddef>
#include <cstdio>
#include <vector>

#include "dsp/delay_slot.h"

namespace {

constexpr double kFs = 48000.0;
constexpr std::size_t kBlock = 64;

int g_fail = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

// Rumore bianco deterministico: le code ritardate non sono correlate col
// diretto, quindi le potenze si sommano e la formula di normalizzazione dello
// slot e' esatta.
float noise(unsigned& s) {
    s = s * 1664525u + 1013904223u;
    return static_cast<float>((static_cast<double>(s) / 4294967296.0) * 2.0 - 1.0) * 0.2f;
}

struct Measure {
    double steady_db = 0.0;  // energia uscita/ingresso a regime
    double attack_db = 0.0;  // primo tratto (prima che arrivi il primo eco)
    bool finite = true;
};

Measure measure(float mix, float fb, float tone, float time_ms,
                namzero::DelaySlot::Mode mode) {
    namzero::DelaySlot slot;
    slot.set_time_ms(time_ms);
    slot.set_feedback(fb);
    slot.set_mix(mix);
    slot.set_tone(tone);
    slot.set_mode(mode);
    slot.prepare(kFs, kBlock);

    const std::size_t warm = static_cast<std::size_t>(0.6 * kFs);   // dopo il transitorio
    const std::size_t total = static_cast<std::size_t>(2.0 * kFs);
    const std::size_t attack = static_cast<std::size_t>(0.5 * time_ms * kFs / 1000.0);  // < primo eco
    unsigned s = 12345;

    std::vector<float> buf(kBlock * 2);
    double in_e = 0.0, out_e = 0.0;
    double in_a = 0.0, out_a = 0.0;
    Measure m;

    for (std::size_t b = 0; b * kBlock < total; ++b) {
        const std::size_t pos = b * kBlock;
        for (std::size_t i = 0; i < kBlock; ++i) {
            const float v = noise(s);
            buf[i * 2 + 0] = v;
            buf[i * 2 + 1] = v;
        }
        if (pos >= warm) {
            for (std::size_t i = 0; i < kBlock; ++i) in_e += buf[i * 2] * buf[i * 2];
        }
        if (pos < attack) {
            for (std::size_t i = 0; i < kBlock; ++i) in_a += buf[i * 2] * buf[i * 2];
        }

        slot.process(buf.data(), kBlock);

        for (std::size_t i = 0; i < kBlock; ++i) {
            if (!std::isfinite(buf[i * 2])) m.finite = false;
        }
        if (pos >= warm) {
            for (std::size_t i = 0; i < kBlock; ++i) out_e += buf[i * 2] * buf[i * 2];
        }
        if (pos < attack) {
            for (std::size_t i = 0; i < kBlock; ++i) out_a += buf[i * 2] * buf[i * 2];
        }
    }
    m.steady_db = 10.0 * std::log10(out_e / in_e);
    // Il primo tratto contiene il rumore ancora senza echi: la potenza attesa
    // e' (1-mix)^2 * norm^2, quindi basta che non ci sia un buco di volume.
    // Qui il rumore in ingresso c'e' gia' da 0, ma il primo eco arriva dopo
    // time_ms: il calo si misura sul dry moltiplicato per norm.
    if (in_a > 0.0) m.attack_db = 10.0 * std::log10(out_a / in_a);
    return m;
}

}  // namespace

int main() {
    // Mix diversi, config stereo di default: a regime il livello resta quello
    // d'ingresso (entro 0.5 dB, come la normalizzazione del tremolo).
    for (float mix : {0.0f, 0.1f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        const auto m = measure(mix, 0.35f, 0.5f, 350.0f, namzero::DelaySlot::Mode::kStereo);
        CHECK(m.finite);
        if (mix == 0.0f) {
            // Senza wet la correzione deve valere esattamente 1.
            CHECK(std::fabs(m.steady_db) < 1e-6);
        } else {
            CHECK(std::fabs(m.steady_db) < 0.5);
        }
    }

    // Prima del primo eco il direct non deve piu' cadere di (1-mix): con la
    // normalizzazione resta a circa 0 dB (per mix 0.25 prima erano -2.5 dB).
    {
        const auto m = measure(0.25f, 0.35f, 0.5f, 350.0f, namzero::DelaySlot::Mode::kStereo);
        CHECK(std::fabs(m.attack_db) < 0.6);
    }

    // I tre modi di default e il mix 1: tutti livellati a regime.
    const struct {
        float time_ms, fb, mix, tone;
        namzero::DelaySlot::Mode mode;
    } presets[] = {
        {350.0f, 0.35f, 0.25f, 0.50f, namzero::DelaySlot::Mode::kStereo},
        {400.0f, 0.42f, 0.25f, 0.45f, namzero::DelaySlot::Mode::kPingPong},
        {450.0f, 0.45f, 0.30f, 0.45f, namzero::DelaySlot::Mode::kPingPongStereo},
    };
    for (const auto& p : presets) {
        const auto m = measure(p.mix, p.fb, p.tone, p.time_ms, p.mode);
        CHECK(m.finite);
        // Ping-pong: con ingresso correlato l'energia wet e' circa meta' di
        // quella attesa dalla formula (che assume due canali indipendenti):
        // resta entro ~0.2 dB, si accetta 0.6 dB sul totale.
        CHECK(std::fabs(m.steady_db) < 0.6);
    }

    if (g_fail != 0) {
        std::fprintf(stderr, "delay_level: %d controlli falliti\n", g_fail);
        return 1;
    }
    std::printf("delay_level: livello normalizzato a ogni mix/feedback\n");
    return 0;
}
