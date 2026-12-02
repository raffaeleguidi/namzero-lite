// Test del misuratore di livello.
//
// Verifica i tre comportamenti che contano per uniformare i preset:
//   - i dB corrispondono all'ampiezza (sine a fondo scala = -3 dBFS di RMS);
//   - il livello scende quando il segnale sparisce;
//   - il picco resta visibile per qualche secondo e poi decade.
#include "dsp/meter.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++failures;
    }
}

bool near(float a, float b, float tol) { return std::fabs(a - b) <= tol; }

constexpr unsigned kRate = 48000;

// Blocco stereo interleaved da una sinusoide con ampiezza data.
// La frequenza di default e' 375 Hz = 48000/128, cioe' esattamente un ciclo in
// un blocco da 128 campioni. Con una frequenza qualsiasi (440 Hz) il blocco
// contiene 1,17 cicli e l'RMS calcolato sui soli campioni del blocco si scosta
// di qualche decimo di dB da A/sqrt(2): e' una proprieta' del calcolo a blocco,
// non un errore del meter, ma renderebbe il test impreciso.
std::vector<float> sine(std::size_t frames, float amplitude, float freq = 375.0f,
                        std::size_t start = 0) {
    std::vector<float> b(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
        const float v =
            amplitude * std::sin(2.0f * 3.14159265358979f * freq *
                                 static_cast<float>(i + start) / kRate);
        b[i * 2] = v;
        b[i * 2 + 1] = v;
    }
    return b;
}

}  // namespace

int main() {
    namzero::Meter m;

    // 1. Silenzio: fondo scala, non -inf.
    {
        std::vector<float> quiet(128 * 2, 0.0f);
        m.process(quiet.data(), 128, kRate);
        check(near(m.level_db, namzero::Meter::kFloor, 0.01f), "silenzio = fondo scala");
        check(near(m.peak_db, namzero::Meter::kFloor, 0.01f), "silenzio = picco fondo scala");
    }

    // 2. Sinusoide a fondo scala: RMS = 1/sqrt(2) = -3,01 dBFS,
    //    picco = 0 dBFS. E' il caso di riferimento per la scala.
    {
        std::vector<float> loud = sine(128, 1.0f);
        m.reset();
        m.process(loud.data(), 128, kRate);
        check(near(m.level_db, -3.01f, 0.2f), "sinusoide pieno scala -> -3 dBFS RMS");
        check(near(m.peak_db, 0.0f, 0.2f), "sinusoide pieno scala -> 0 dBFS di picco");
    }

    // 2b. Frequenza arbitraria: l'RMS resta nella stessa fascia, con la
    //     tolleranza che il calcolo a blocco impone. Serve a non legare il
    //     test alla frequenza di riferimento.
    {
        std::vector<float> a440 = sine(128, 1.0f, 440.0f);
        m.reset();
        m.process(a440.data(), 128, kRate);
        check(m.level_db > -4.0f && m.level_db < -2.0f,
              "440 Hz a fondo scala -> RMS intorno a -3 dBFS");
    }

    // 3. Meta' ampiezza: -6 dB in meno sia sull'RMS sia sul picco.
    {
        std::vector<float> half = sine(128, 0.5f);
        m.reset();
        m.process(half.data(), 128, kRate);
        check(near(m.level_db, -9.03f, 0.2f), "mezza ampiezza -> -9 dBFS RMS");
        check(near(m.peak_db, -6.02f, 0.2f), "mezza ampiezza -> -6 dBFS di picco");
    }

    // 4. Il livello segue il segnale, il picco resta.
    //    Dopo un blocco forte e uno in silenzio: level scende al fondo scala,
    //    peak no (deve decadere, non crollare).
    {
        m.reset();
        std::vector<float> loud = sine(128, 1.0f);
        m.process(loud.data(), 128, kRate);
        const float peak_after_loud = m.peak_db;
        std::vector<float> quiet(128 * 2, 0.0f);
        m.process(quiet.data(), 128, kRate);
        check(near(m.level_db, namzero::Meter::kFloor, 0.01f), "level segue il silenzio");
        check(m.peak_db < peak_after_loud, "peak inizia a decadere");
        check(m.peak_db > 0.0f - 1.0f, "peak resta vicino a 0 dopo un blocco");
    }

    // 5. Decadimento ~7 dB/s: dopo 1 s il picco e' calato di ~7 dB, e dopo
    //    almeno 3 s da un picco pieno scala e' ancora ben sopra il fondo scala.
    //    La tenuta di 3 s e' il requisito pratico: si smette di suonare, si
    //    guarda la tacca e deve esserci ancora.
    {
        m.reset();
        std::vector<float> loud = sine(128, 1.0f);
        m.process(loud.data(), 128, kRate);
        std::vector<float> quiet(128 * 2, 0.0f);
        const std::size_t n = kRate / 128;  // ~1 secondo
        for (std::size_t i = 0; i < n; ++i) m.process(quiet.data(), 128, kRate);
        check(near(m.peak_db, -7.0f, 2.0f), "dopo 1 s il picco e' calato di ~7 dB");
    }
    {
        m.reset();
        std::vector<float> loud = sine(128, 1.0f);
        m.process(loud.data(), 128, kRate);
        std::vector<float> quiet(128 * 2, 0.0f);
        const std::size_t n = (kRate * 3) / 128;  // ~3 secondi
        for (std::size_t i = 0; i < n; ++i) m.process(quiet.data(), 128, kRate);
        check(m.peak_db > -25.0f, "dopo 3 s da un picco pieno la tacca e' ancora alta");
    }
    // 5b. Un picco gia' basso resta visibile: -30 dBFS non deve sparire
    //     in meno di 3 s (era il difetto del decadimento a 20 dB/s).
    {
        m.reset();
        std::vector<float> mid = sine(128, 0.03f);  // circa -30 dBFS di picco
        m.process(mid.data(), 128, kRate);
        const float at_peak = m.peak_db;
        std::vector<float> quiet(128 * 2, 0.0f);
        const std::size_t n = (kRate * 3) / 128;
        for (std::size_t i = 0; i < n; ++i) m.process(quiet.data(), 128, kRate);
        check(at_peak > -35.0f && m.peak_db > -55.0f,
              "un picco a -30 dBFS e' ancora visibile dopo 3 s");
    }

    // 6. Fondo scala rispettato: un segnale molto debole non produce -inf.
    {
        m.reset();
        std::vector<float> tiny = sine(128, 0.0001f);  // -80 dBFS
        m.process(tiny.data(), 128, kRate);
        check(m.level_db >= namzero::Meter::kFloor, "valori sotto il fondo scala vengono limitati");
        check(near(m.level_db, namzero::Meter::kFloor, 0.01f), "segnale -80 dBFS -> fondo scala");
    }

    if (failures == 0) {
        std::printf("meter: %d controlli ok\n", 9);
    } else {
        std::printf("meter: %d controlli falliti\n", failures);
    }
    return failures == 0 ? 0 : 1;
}
