#pragma once

// Server Python interno al plugin (progetto webview incorporata, 19-12).
// Un solo server per processo host: l'editor del plugin carica la web UI
// embedded da http://127.0.0.1:<porta>/?instance=<iid>. Il server porta con
// se' web/server.py (copiato in Contents/Resources/server/web dal build) e
// parla col manager sulla porta fissa 51717 come sempre: i GuiClient delle
// istanze si collegano la'.
//
// Se c'e' gia' un server GUI esterno (app desktop) in ascolto sulla 8080 e col
// manager sulla 51717, si riusa quello: due processi non possono tenere la
// stessa porta manager.

#include <string>

namespace namzero_plugin {

struct PluginServerInfo {
    unsigned http_port = 0;   // 0 = errore
    bool spawned = false;     // true = processo figlio nostro
    std::string error;
};

// Avvia (una volta sola per processo) il server interno se non ce n'e' gia'
// uno utilizzabile. thread-safe.
PluginServerInfo ensure_plugin_server(const std::string& data_root);

// Termina il figlio (se l'abbiamo avviato noi) e chiude il pipe di controllo.
void shutdown_plugin_server();

}  // namespace namzero_plugin
