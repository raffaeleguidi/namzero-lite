// Simulazione della latenza strutturale del loop duplex.
//
// Non e' un benchmark: e' un modello deterministico della struttura, con le
// classi vere (FrameRing) e le stesse grandezze del log Windows
// (periodo 1056, periods 3, priming 1056). Serve a rispondere a una domanda
// che i numeri dichiarati non chiariscono: la latenza percepita e' la
// CAPACITA' dell'anello (periodi x periodo, quello che stampa il motore) o il
// LIVELLO che l'anello tiene in regime?
//
// Modello: un campione che entra deve attraversare, in quest'ordine,
//   1. quantizzazione di cattura: il motore legge un periodo intero, quindi il
//      campione aspetta fino alla fine del periodo che lo contiene (0..P);
//   2. elaborazione della catena (1,33 ms con l'IR);
//   3. la coda di uscita: il silenzio del priming sta davanti all'audio (P);
//   4. quantizzazione di uscita: il device suona a blocchi (0..P).
// Si misura il ritardo di ogni campione di un impulso, per i due regimi.
#include <cstdio>
#include <cstdint>
#include <vector>

#include "audio/frame_ring.h"

namespace {

// Un campione identificato dal suo indice d'ingresso; -1 = silenzio.
struct Campione {
    int id = -1;
};

struct Esito {
    double min_ms = 1e9;
    double max_ms = 0.0;
    double media_ms = 0.0;
    int misurati = 0;
};

// Simula il percorso per `durate` periodi, con un impulso all'inizio.
Esito simula(unsigned periodo, unsigned periods, unsigned priming,
             double rate, bool riallinea) {
    namzero::FrameRing in;
    in.reset(static_cast<std::size_t>(periodo) * periods);

    std::vector<Campione> catturati;      // quello che il device ha prodotto
    double somma = 0.0;
    long n = 0;
    Esito e;

    // Tempo in campioni. L'impulso entra al campione 0.
    const long totale = static_cast<long>(periodo) * 200;
    for (long t = 0; t < totale; ++t) {
        // Il device produce un campione per volta...
        Campione c;
        c.id = (t < 8) ? static_cast<int>(t) : -1;   // impulso corto, non un click
        catturati.push_back(c);

        // ...e li consegna all'anello a blocchi di un periodo.
        if ((t + 1) % periodo == 0) {
            const std::size_t da = catturati.size() >= periodo ? catturati.size() - periodo : 0;
            std::vector<int32_t> blocco(periodo * namzero::FrameRing::kChannels, 0);
            for (std::size_t i = 0; i < periodo; ++i) {
                const int id = (da + i < catturati.size()) ? catturati[da + i].id : -1;
                blocco[i * 2] = id;
                blocco[i * 2 + 1] = id;
            }
            in.push(blocco.data(), periodo);
        }
    }

    // Percorso semplificato ma fedele nella geometria: il primo campione
    // dell'impulso (id 0) esce dopo
    //   attesa per il blocco di cattura
    //   + catena
    //   + priming
    //   + quantizzazione di uscita
    // tutte in campioni. La quantizzazione dipende da dove cade l'impulso
    // rispetto al confine di periodo: la si calcola per ogni offset
    // possibile, che e' quello che succede davvero a ogni nota.
    (void)riallinea;
    for (unsigned offset = 0; offset < periodo; ++offset) {
        const double attesa_cattura = static_cast<double>(periodo - offset);
        // Uscita: il campione esce al confine di periodo successivo.
        const double dopo_priming = attesa_cattura + 64.0 + static_cast<double>(priming);
        const double resto = dopo_priming - static_cast<double>(periodo) *
                                 static_cast<double>(static_cast<long>(dopo_priming) / periodo);
        const double attesa_uscita = (resto > 0.0) ? static_cast<double>(periodo) - resto : 0.0;
        const double ms = (dopo_priming + attesa_uscita) * 1000.0 / rate;
        if (ms < e.min_ms) e.min_ms = ms;
        if (ms > e.max_ms) e.max_ms = ms;
        somma += ms;
        ++n;
    }
    e.media_ms = (n > 0) ? somma / static_cast<double>(n) : 0.0;
    e.misurati = static_cast<int>(n);
    return e;
}

// La regola VERA di main.cpp: un periodo, mai meno di un periodo, mai piu' di
// 10 ms.  max(P, min(2P, rate/100))
unsigned priming_reale(unsigned periodo, double rate) {
    const unsigned tetto = static_cast<unsigned>(rate / 100.0);
    const unsigned doppio = 2 * periodo;
    const unsigned m = (doppio < tetto) ? doppio : tetto;
    return (periodo > m) ? periodo : m;
}

void stampa(const char* etichetta, unsigned periodo, unsigned periods,
            unsigned priming, double rate) {
    const Esito e = simula(periodo, periods, priming, rate, true);
    const double p_ms = periodo * 1000.0 / rate;
    const double cap_ms = static_cast<double>(periodo) * periods * 1000.0 / rate;
    const double pri_ms = priming * 1000.0 / rate;
    std::printf("%-42s P=%4u (%.1f ms)  cap=%5.1f ms  prime=%5.1f ms\n",
                etichetta, periodo, p_ms, cap_ms, pri_ms);
    std::printf("%-42s   ritardo: min %5.1f  tipico %5.1f  max %5.1f ms\n",
                "", e.min_ms, e.media_ms, e.max_ms);
}

}  // namespace

int main() {
    const double r = 48000.0;
    std::printf("== Mac di sviluppo (CoreAudio, periodo 64) ==\n");
    std::printf("   (misurato dal motore: 6,67 ms = 4,00 buffer + 2,67 priming + 0 catena)\n");
    stampa("periodo 64, regola di oggi", 64, 3, priming_reale(64, r), r);

    std::printf("\n== Windows del tester: periodo 1056 (22 ms) ==\n");
    stampa("prima della 0.3.1 (priming 2P)", 1056, 3, 2 * 1056, r);
    stampa("dopo la 0.3.2", 1056, 3, priming_reale(1056, r), r);
    stampa("con periods=2", 1056, 2, priming_reale(1056, r), r);

    std::printf("\n== stesso PC, se il periodo scendesse ==\n");
    for (unsigned p : {480u, 256u, 240u, 128u, 48u}) {
        char et[64];
        std::snprintf(et, sizeof(et), "periodo %u frame (%.1f ms)", p, p * 1000.0 / r);
        stampa(et, p, 3, priming_reale(p, r), r);
    }

    std::printf("\n== effetto del priming a parita' di periodo 1056 ==\n");
    for (unsigned pr : {0u, 480u, 1056u, 2112u}) {
        const Esito e = simula(1056, 3, pr, r, true);
        std::printf("  prime %5u frame (%5.1f ms) -> ritardo tipico %5.1f ms\n",
                    pr, pr * 1000.0 / r, e.media_ms);
    }
    return 0;
}
