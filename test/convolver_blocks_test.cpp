// Il convolutore con periodi che NON sono multipli del blocco interno.
//
// Perche' esiste: e' il caso normale su WASAPI. In shared mode il periodo lo
// impone il sistema (tipicamente 480 frame a 48 kHz = 10 ms = 7,5 blocchi da
// 64), quindi `process()` riceve quasi sempre una lunghezza che non e' un
// multiplo di `block`. Con la versione precedente, in quella situazione
// l'uscita correva avanti all'ingresso e i campioni in eccesso venivano
// buttati: un buco ogni periodo, cioe' un click a 100 Hz, esattamente il
// sintomo riportato ("con l'IR accesa fa parecchi click e pop").
//
// Il difetto non si vedeva nei test esistenti perche' processavano tutti con
// `frames == block * k`. Un test che prova solo le lunghezze "comode" non
// dice niente su come il codice si comporta nel caso reale.

#include <cmath>
#include <cstdio>
#include <vector>

#include "dsp/partitioned_convolver.h"

namespace {

int g_fail = 0;

void check(bool ok, const char* cosa, const char* dettaglio = "") {
    if (ok) {
        std::printf("  ok   %s\n", cosa);
    } else {
        std::printf("  FAIL %s %s\n", cosa, dettaglio);
        ++g_fail;
    }
}

// Con IR unitaria l'uscita deve essere l'ingresso ritardato esattamente di
// `latency_samples()`. Rampa monotona: un campione perso o doppio si vede
// subito come scarto grande.
void run(std::size_t frames, std::size_t blocchi) {
    std::vector<float> ir(64, 0.0f);
    ir[0] = 1.0f;

    namzero::PartitionedConvolver c;
    if (!c.init(ir, 64)) {
        check(false, "init", "");
        return;
    }
    c.reset();
    const std::size_t lat = c.latency_samples();

    // Storia dell'ingresso, con `lat` zeri davanti (il ritardo iniziale).
    std::vector<float> storia(lat, 0.0f);
    std::vector<float> in(frames), out(frames);
    std::size_t errati = 0;
    double maxerr = 0.0;

    for (std::size_t b = 0; b < blocchi; ++b) {
        for (std::size_t i = 0; i < frames; ++i) {
            in[i] = static_cast<float>(storia.size() - lat + i);
        }
        c.process(in.data(), out.data(), frames);
        const std::size_t base = storia.size();
        storia.insert(storia.end(), in.begin(), in.end());
        for (std::size_t k = 0; k < frames; ++k) {
            const double d = std::fabs(static_cast<double>(out[k]) -
                                       static_cast<double>(storia[base + k - lat]));
            if (d > 0.5) {
                ++errati;
                if (d > maxerr) maxerr = d;
            }
        }
    }

    char nome[128];
    std::snprintf(nome, sizeof(nome),
                  "frames %zu (%.1f blocchi da 64): nessun campione perso",
                  frames, static_cast<double>(frames) / 64.0);
    char det[96];
    std::snprintf(det, sizeof(det), "errati %zu, scarto max %.1f", errati, maxerr);
    check(errati == 0, nome, det);
}

}  // namespace

int main() {
    std::printf("periodi NON multipli del blocco (il caso WASAPI)\n");
    // 480 = 10 ms a 48 kHz: il periodo tipico dell'engine condiviso.
    run(480, 60);
    // Altre lunghezze realistiche e scomode.
    run(441, 60);   // 44.1k/100
    run(100, 60);
    run(96, 60);    // 1,5 blocchi
    run(33, 60);    // sotto un blocco
    run(7, 200);    // molto sotto un blocco
    run(1, 400);    // un campione per volta

    std::printf("\nperiodi multipli del blocco (controllo)\n");
    run(64, 60);
    run(256, 60);
    run(512, 60);

    // La latenza dichiarata non deve cambiare con la lunghezza del periodo:
    // se cambiasse, il ritardo della catena dipenderebbe dal device.
    std::printf("\nlatenza dichiarata, indipendente dal periodo\n");
    {
        std::vector<float> ir(64, 0.0f);
        ir[0] = 1.0f;
        namzero::PartitionedConvolver c;
        c.init(ir, 64);
        const std::size_t atteso = c.latency_samples();
        bool costante = atteso == 64;
        for (std::size_t frames : {1u, 7u, 33u, 96u, 100u, 441u, 480u}) {
            std::vector<float> in(frames, 0.0f), out(frames, 0.0f);
            c.process(in.data(), out.data(), frames);
            if (c.latency_samples() != atteso) costante = false;
        }
        check(costante, "resta 64 campioni qualunque sia il periodo", "");
    }

    if (g_fail != 0) {
        std::printf("\nconvolver_blocks: %d controlli falliti\n", g_fail);
        return 1;
    }
    std::printf("\nconvolver_blocks: nessun buco con periodi irregolari\n");
    return 0;
}
