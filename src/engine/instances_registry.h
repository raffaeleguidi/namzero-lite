#pragma once

// Registro delle istanze vivi (E4 di PIANO_PLUGIN.md): un file JSON per-
// utente dove ogni Engine che ha la socket aperta si iscrive con pid,
// endpoint e kind. Il lato client (server.py) lo legge per il discovery e
// spazza le righe dei pid morti: un host si puo' uccidere senza distruttori,
// quindi la spazzatura non puo' stare solo nell'uscita pulita dell'istanza.
//
// Multi-writer: ogni scrittura e' leggi-tutto-modifica-riscrivi con temp +
// rename (pattern del file-porta di ControlSocket). Due istanze che si
// iscrivono insieme possono perdersi una riga: raro e benigno, il client
// ristampa alla prossima scrittura. Lo schema resta:
//   {"instances": [{"pid":N,"endpoint":"tcp:127.0.0.1:P","kind":"...",
//                   "label":"...","started":epoch}]}
// endpoint in forma URI copre AF_UNIX ("unix:/percorso") e TCP; oggi le
// Engine usano la via TCP loopback su tutti i OS (D3).

#include <string>
#include <vector>

namespace namzero {

struct InstanceInfo {
    int pid = 0;
    std::string endpoint;  // "tcp:127.0.0.1:53112" | "unix:/tmp/x.sock"
    std::string kind;      // "standalone" | "plugin"
    std::string label;
    long long started = 0;  // epoch s
};

class InstancesRegistry {
public:
    // Percorso di default: ~/.local/state/namzero/instances.json (XDG state;
    // su macOS resta valido: il launcher mette gia' i log in
    // ~/.local/state/namzero). NAMZERO_INSTANCES lo fissa (test).
    static std::string default_path();

    bool upsert(const InstanceInfo& info, std::string& err);
    // Ritira l'istanza del pid indicato. false se il file non esiste o non
    // la contiene (entrambe le cose ok per il chiamante).
    bool withdraw(int pid, std::string& err);
    // Elenco delle istanze con pid vivo; le righe morte vengono rimosse dal
    // file (la spazzatura sta nel lettore, non nell'uscita dell'istanza).
    std::vector<InstanceInfo> alive(std::string& err);
};

}  // namespace namzero
