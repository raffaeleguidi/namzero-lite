#include "engine/gui_client.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>

#include "engine/engine.h"

namespace namzero {

void GuiClient::start(Engine* engine, unsigned port) {
    engine_ = engine;
    port_ = port;
    stop_.store(false, std::memory_order_relaxed);
    if (thread_.joinable()) return;  // gia' in corsa: niente doppio thread
    thread_ = std::thread([this]() { run(); });
}

void GuiClient::stop() {
    stop_.store(true, std::memory_order_relaxed);
    if (thread_.joinable()) thread_.join();
    connected_.store(false, std::memory_order_relaxed);
}

bool GuiClient::connect_once(int& fd, std::string& err) {
    fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        err = "socket";
        return false;
    }
    // Connessione con timeout: il server GUI puo' non esserci, e il thread
    // non deve restare appeso se la porta e' tenuta da qualcosa che non
    // risponde (connect a una porta filtrata puo' bloccare a lungo).
    const int flags = ::fcntl(fd, F_GETFL, 0);
    (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<uint16_t>(port_));
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 &&
        errno != EINPROGRESS) {
        err = "connect";
        ::close(fd);
        fd = -1;
        return false;
    }
    pollfd p{fd, POLLOUT, 0};
    if (::poll(&p, 1, 2000) != 1) {
        err = "connect timeout";
        ::close(fd);
        fd = -1;
        return false;
    }
    int so_err = 0;
    socklen_t len = sizeof(so_err);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) != 0 || so_err != 0) {
        err = "connect rifiutato";
        ::close(fd);
        fd = -1;
        return false;
    }
    // Indietro in bloccante, con il recv a tempo: il ciclo usa il timeout
    // come cadenza dei tick di stato.
    (void)::fcntl(fd, F_SETFL, flags);
    timeval tv{0, 250 * 1000};  // 250 ms
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return true;
}

bool GuiClient::send_all(int fd, const std::string& data) {
    std::size_t done = 0;
    while (done < data.size()) {
        const ssize_t n = ::send(fd, data.data() + done, data.size() - done, MSG_NOSIGNAL);
        if (n > 0) {
            done += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && (errno == EINTR)) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            pollfd p{fd, POLLOUT, 500};
            if (::poll(&p, 1, 500) < 1) return false;
            continue;
        }
        return false;
    }
    return true;
}

void GuiClient::run() {
    while (!stop_.load(std::memory_order_relaxed)) {
        int fd = -1;
        std::string err;
        if (!connect_once(fd, err)) {
            // Nessun server GUI (o non raggiungibile): si riprova in
            // silenzio. Il server parte quando l'utente lo avvia, e l'aggancio
            // avviene entro un secondo da quel momento.
            for (int i = 0; i < 10 && !stop_.load(std::memory_order_relaxed); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }

        // Annuncio: il manager tiene una connessione per iid (due istanze
        // nello stesso host hanno lo stesso pid ma iid diversi).
        const std::string hello =
            "{\"op\":\"hello\",\"pid\":" + std::to_string(Engine::self_pid()) +
            ",\"iid\":\"" + engine_->gui_iid() + "\"" +
            ",\"kind\":\"plugin\",\"label\":\"istanza " + engine_->gui_iid() +
            "\",\"proto\":1}\n";
        if (!send_all(fd, hello)) {
            ::close(fd);
            continue;
        }
        connected_.store(true, std::memory_order_relaxed);

        std::string in;
        std::string last_state;
        auto last_push = std::chrono::steady_clock::now();
        bool alive = true;
        while (alive && !stop_.load(std::memory_order_relaxed)) {
            // Lettura comandi (con il timeout del socket come cadenza): le
            // righe arrivano dal server GUI quando la web UI manda un comando.
            char buf[4096];
            while (alive) {
                const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
                if (n > 0) {
                    in.append(buf, static_cast<std::size_t>(n));
                    std::size_t pos;
                    while ((pos = in.find('\n')) != std::string::npos) {
                        const std::string line = in.substr(0, pos);
                        in.erase(0, pos + 1);
                        if (!line.empty()) engine_->handle_command(line);
                    }
                    if (in.size() > 256 * 1024) in.clear();
                    continue;
                }
                if (n == 0) {
                    alive = false;  // il server ha chiuso
                    break;
                }
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;  // tick
                alive = false;
                break;
            }
            if (!alive) break;

            // Cambio preset in-process (E6): consuma la richiesta pendente e
            // pubblica la catena nuova. Il ritiro della vecchia avviene qui
            // stesso (thread di controllo: la distruzione non tocca l'audio).
            engine_->service_pending_swap();
            while (auto retired = engine_->swap_retire_one()) {
                retired.reset();  // distrutta fuori dal thread audio
            }

            // Spinta di stato a ogni tick, ma solo se e' cambiato; un beat
            // minimo ogni 2 s fa distinguere al server "fermo" da "sparito".
            const auto now = std::chrono::steady_clock::now();
            const bool due = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 now - last_push).count() >= 2000;
            const std::string snap = engine_->state_snapshot();
            if (snap == last_state && !due) continue;
            last_state = snap;
            if (!send_all(fd, "{\"op\":\"state\",\"state\":" + snap + "}\n")) {
                alive = false;
                break;
            }
            last_push = now;
        }
        connected_.store(false, std::memory_order_relaxed);
        ::close(fd);
        if (!stop_.load(std::memory_order_relaxed)) {
            // Riconnessione: un server GUI riavviato riprende l'istanza da
            // solo (questo e' il motivo del ciclo esterno).
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }
}

}  // namespace namzero
