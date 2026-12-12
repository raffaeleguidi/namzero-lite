#include <cmath>
#include <cstddef>
#include <cstdio>
#include <vector>

#include "dsp/mod_slot.h"

namespace {

constexpr double kFs = 48000.0;
constexpr std::size_t kBlock = 64;
constexpr std::size_t kTotal = 96000;  // 2 s

// M_PI non e' standard C++: MSVC non lo espone. Valore identico a M_PI.
constexpr double kPi = 3.14159265358979323846;

int g_fail = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

struct Metrics {
    double min_rms = 0.0;
    double max_rms = 0.0;
    bool finite = true;
};

// Manda un tono e misura come varia il livello nel tempo: un effetto modulato
// deve "respirare", uno fermo no.
Metrics run(namzero::ModSlot::Type type, float depth, double f0) {
    namzero::ModSlot slot;
    slot.set_type(type);
    slot.set_rate_hz(3.0f);
    slot.set_depth(depth);
    slot.set_fx_mix(0.5f);
    slot.set_feedback(0.40f);
    slot.prepare(kFs, kBlock);

    std::vector<float> buf(kBlock * 2);
    Metrics m;
    double acc = 0.0;
    std::size_t n = 0;
    m.min_rms = 1e9;

    for (std::size_t b = 0; b < kTotal / kBlock; ++b) {
        for (std::size_t i = 0; i < kBlock; ++i) {
            const double k = static_cast<double>(b * kBlock + i);
            const float v = 0.2f * static_cast<float>(std::sin(2.0 * kPi * f0 * k / kFs));
            buf[i * 2 + 0] = v;
            buf[i * 2 + 1] = v;
        }
        slot.process(buf.data(), kBlock);

        for (std::size_t i = 0; i < kBlock; ++i) {
            if (!std::isfinite(buf[i * 2])) m.finite = false;
            acc += buf[i * 2] * buf[i * 2];
            ++n;
        }
        if (n >= 480) {  // finestre da 10 ms
            const double rms = std::sqrt(acc / static_cast<double>(n));
            if (b * kBlock > kFs / 2) {  // salta il transitorio
                if (rms < m.min_rms) m.min_rms = rms;
                if (rms > m.max_rms) m.max_rms = rms;
            }
            acc = 0.0;
            n = 0;
        }
    }
    return m;
}

double ratio(const Metrics& m) { return m.min_rms > 0.0 ? m.max_rms / m.min_rms : 0.0; }

// Energia in uscita / energia in ingresso su tutto il passaggio (transitorio
// escluso). Il tremolo ha la normalizzazione automatica: accenderlo o muovere
// Depth non deve cambiare il livello, solo la profondita' dell'oscillazione.
double energy_ratio(namzero::ModSlot::Type type, float depth, double f0,
                    float level_db = 0.0f) {
    namzero::ModSlot slot;
    slot.set_type(type);
    slot.set_rate_hz(3.0f);
    slot.set_depth(depth);
    slot.set_fx_mix(0.5f);
    slot.set_level_db(level_db);
    slot.prepare(kFs, kBlock);

    std::vector<float> buf(kBlock * 2);
    double in_e = 0.0;
    double out_e = 0.0;

    for (std::size_t b = 0; b < kTotal / kBlock; ++b) {
        const bool steady = b * kBlock > kFs / 2;
        for (std::size_t i = 0; i < kBlock; ++i) {
            const double k = static_cast<double>(b * kBlock + i);
            const float v = 0.2f * static_cast<float>(std::sin(2.0 * kPi * f0 * k / kFs));
            buf[i * 2 + 0] = v;
            buf[i * 2 + 1] = v;
        }
        if (steady) {
            for (std::size_t i = 0; i < kBlock; ++i) {
                in_e += static_cast<double>(buf[i * 2]) * buf[i * 2];
            }
        }

        slot.process(buf.data(), kBlock);

        if (steady) {
            for (std::size_t i = 0; i < kBlock; ++i) {
                out_e += static_cast<double>(buf[i * 2]) * buf[i * 2];
            }
        }
    }
    return in_e > 0.0 ? out_e / in_e : 0.0;
}

// Quanto L e R differiscono, relativo all'energia del canale sinistro.
// Il chorus e' l'unico tipo che deve APRIRE il segnale: con l'ingresso
// identico sui due canali (chitarra mono) le due linee in antifase devono
// produrre uscite diverse. A depth 0 le due copie hanno lo stesso ritardo,
// quindi devono restare identiche.
double stereo_diff(float depth) {
    namzero::ModSlot slot;
    slot.set_type(namzero::ModSlot::Type::kChorus);
    slot.set_rate_hz(1.0f);
    slot.set_depth(depth);
    slot.set_fx_mix(0.5f);
    slot.prepare(kFs, kBlock);

    std::vector<float> buf(kBlock * 2);
    double diff = 0.0;
    double energy = 0.0;

    for (std::size_t b = 0; b < kTotal / kBlock; ++b) {
        const bool steady = b * kBlock > kFs / 2;
        for (std::size_t i = 0; i < kBlock; ++i) {
            const double k = static_cast<double>(b * kBlock + i);
            const float v = 0.2f * static_cast<float>(std::sin(2.0 * kPi * 800.0 * k / kFs));
            buf[i * 2 + 0] = v;
            buf[i * 2 + 1] = v;
        }
        slot.process(buf.data(), kBlock);
        if (!steady) continue;
        for (std::size_t i = 0; i < kBlock; ++i) {
            const double d = static_cast<double>(buf[i * 2]) - buf[i * 2 + 1];
            diff += d * d;
            energy += static_cast<double>(buf[i * 2]) * buf[i * 2];
        }
    }
    return energy > 0.0 ? diff / energy : 0.0;
}

}  // namespace

int main() {
    const struct {
        const char* name;
        namzero::ModSlot::Type type;
    } effects[] = {
        {"tremolo", namzero::ModSlot::Type::kTremolo},
        {"univibe", namzero::ModSlot::Type::kUnivibe},
        {"phaser", namzero::ModSlot::Type::kPhaser},
        {"flanger", namzero::ModSlot::Type::kFlanger},
        {"chorus", namzero::ModSlot::Type::kChorus},
    };

    for (const auto& fx : effects) {
        const auto mod = run(fx.type, 0.8f, 800.0);
        CHECK(mod.finite);
        CHECK(mod.max_rms < 2.0);
        CHECK(ratio(mod) > 3.0);  // l'effetto deve modulare davvero

        // A profondita' zero non deve muoversi: se "respira" lo stesso, c'e'
        // qualcosa che oscilla per conto suo.
        const auto still = run(fx.type, 0.0f, 800.0);
        CHECK(still.finite);
        CHECK(ratio(still) < 1.2);
    }

    // Livello: la normalizzazione del tremolo deve tenere il volume fermo a
    // ogni profondita' (entro 0.5 dB, l'errore residuo e' dell'analisi a
    // finestre, non della correzione). A depth 0 deve valere esattamente 1:
    // chi accende lo slot senza profondita' non deve guadagnare nulla.
    for (float d : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        const double r = energy_ratio(namzero::ModSlot::Type::kTremolo, d, 800.0);
        const double db = 10.0 * std::log10(r);
        if (d == 0.0f) {
            CHECK(std::fabs(db) < 1e-6);
        } else {
            CHECK(std::fabs(db) < 0.5);
        }
    }

    // Livello d'uscita: la manopola "Level" del mod deve valere esattamente
    // quello che promette, su tutti e quattro i tipi. E' la compensazione
    // manuale delle perdite che il tremolo non ha piu' e gli altri tre hanno
    // ancora: se il gain fosse applicato prima del mix non sarebbe lineare.
    for (const auto& fx : effects) {
        for (float db : {-6.0f, 6.0f}) {
            const double r = energy_ratio(fx.type, 0.6f, 800.0, db);
            const double base = energy_ratio(fx.type, 0.6f, 800.0, 0.0f);
            const double got = 10.0 * std::log10(r / base);
            CHECK(std::fabs(got - db) < 0.15);
        }
    }

    // Chorus: il segnale si apre. A depth 0 le due linee hanno lo stesso
    // ritardo e L/R devono restare identici; con depth la differenza cresce.
    CHECK(stereo_diff(0.0f) < 1e-9);
    CHECK(stereo_diff(0.8f) > 0.05);

    // E la profondita' deve contare: un chorus che non si allarga alzando
    // Depth non e' un chorus.
    CHECK(stereo_diff(0.9f) > stereo_diff(0.2f));

    if (g_fail != 0) {
        std::fprintf(stderr, "mod_fx: %d controlli falliti\n", g_fail);
        return 1;
    }
    std::printf("mod_fx: tremolo, univibe, phaser, flanger e chorus modulano "
                "(e tacciono a depth 0)\n");
    return 0;
}
