#pragma once

// Client GUI del plugin (PIANO_PLUGIN.md I3, forma "semplice" decisa sul
// campo): una sola porta fissa per convenzione, nessuna variabile d'ambiente,
// nessun file di registro.
//
//   - La porta e' kGuiPort (51717): chi ha una GUI da servire (web/server.py
//     o l'app desktop) sta in listen su 127.0.0.1:kGuiPort e la tiene aperta.
//   - Il plugin e' SEMPRE client: si collega, si annuncia e sulla stessa
//     connessione spinge lo stato e riceve i comandi. Funziona anche dentro
//     un host sandboxato (GarageBand), dove creare un listener non e'
//     permesso: il tentativo del 2026-12-17 e' finito con connessioni
//     rifiutate dall'esterno.
//   - Senza server GUI il client riprova in silenzio: appena il server parte,
//     l'istanza si aggancia entro un secondo.
//
// Protocollo (righe JSON):
//   client -> server: {"op":"hello","pid":N,"kind":"plugin","label":"..."}
//                     {"op":"state","state":{...snapshot...}}
//   server -> client: {"cmd":...} (lo stesso protocollo di ControlSocket)

#include <atomic>
#include <string>
#include <thread>

namespace namzero {

class Engine;

// Convenzione fissa condivisa con web/server.py (GUI_PORT). Nessuna
// variabile d'ambiente: la porta e' parte del contratto.
constexpr unsigned kGuiPort = 51717;

class GuiClient {
public:
    void start(Engine* engine, unsigned port);
    void stop();

    bool connected() const { return connected_.load(std::memory_order_relaxed); }
    unsigned port() const { return port_; }

private:
    void run();
    bool connect_once(int& fd, std::string& err);
    bool send_all(int fd, const std::string& data);

    Engine* engine_ = nullptr;
    unsigned port_ = kGuiPort;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> connected_{false};
};

}  // namespace namzero
