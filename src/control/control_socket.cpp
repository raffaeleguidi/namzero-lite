#include "control/control_socket.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <utility>

#if !defined(_WIN32)
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "control/socket_util.h"

namespace namzero {

namespace {
// Un client rotto non deve poter esaurire i descrittori del motore: oltre
// questi limiti lo si chiude invece di accumulare memoria.
constexpr std::size_t kMaxClients = 128;
constexpr std::size_t kMaxIn = 64 * 1024;
constexpr std::size_t kMaxOut = 1024 * 1024;
}  // namespace

ControlSocket::~ControlSocket() { close(); }

bool ControlSocket::listen(const std::string& path, std::string& err) {
    close();
    if (!socket_util::ensure_winsock()) {
        err = "socket: Winsock non inizializzato";
        return false;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) {
        err = "percorso socket troppo lungo: " + path;
        return false;
    }
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);

    fd_ = socket_util::listen_socket();
    if (fd_ == socket_util::kInvalidSocket) {
        err = "socket: " + socket_util::last_error_text();
        return false;
    }
#if defined(_WIN32)
    // Su Windows non ci sono lstat ne' S_ISSOCK: si prova il bind e, se il nome
    // e' gia' occupato (una socket nostra rimasta da un'esecuzione precedente),
    // si toglie e si riprova UNA volta. Il path e' per-utente dentro %TEMP%,
    // quindi il caso che conta e' davvero un residuo nostro.
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr), static_cast<int>(sizeof(addr))) != 0) {
        if (::WSAGetLastError() == WSAEADDRINUSE) {
            ::remove(path.c_str());
            if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr),
                       static_cast<int>(sizeof(addr))) != 0) {
                err = "bind " + path + ": " + socket_util::last_error_text();
                close();
                return false;
            }
        } else {
            err = "bind " + path + ": " + socket_util::last_error_text();
            close();
            return false;
        }
    }
#else
    struct stat st {};
    if (::lstat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode)) {
        ::unlink(path.c_str());
    }
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        err = "bind " + path + ": " + std::strerror(errno);
        close();
        return false;
    }
    ::chmod(path.c_str(), 0666);
#endif
    if (::listen(fd_, 64) != 0) {
        err = "listen " + path + ": " + socket_util::last_error_text();
        close();
        return false;
    }
    path_ = path;
    return true;
}

bool ControlSocket::listen_loopback(const std::string& port_file, std::string& err,
                                   std::string& endpoint) {
    close();
    if (!socket_util::ensure_winsock()) {
        err = "socket: Winsock non inizializzato";
        return false;
    }

    fd_ = socket_util::tcp_socket();
    if (fd_ == socket_util::kInvalidSocket) {
        err = "socket tcp: " + socket_util::last_error_text();
        return false;
    }
    // La porta e' effimera e il socket resta in ascolto finche' il motore vive:
    // il TIME_WAIT lo paga il lato client, quindi REUSEADDR non serve a
    // evitare collisioni fra due esecuzioni nostre (porte diverse per
    // costruzione). Si imposta lo stesso su POSIX per uniformita' di prova.
    socket_util::set_reuse_addr(fd_);

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // 127.0.0.1: solo locale
    sa.sin_port = 0;                              // il sistema sceglie la porta

    if (::bind(fd_, reinterpret_cast<sockaddr*>(&sa), static_cast<int>(sizeof(sa))) != 0) {
        err = "bind 127.0.0.1: " + socket_util::last_error_text();
        close();
        return false;
    }

    // La porta vera si legge dopo il bind: prima era 0.
    sockaddr_in bound{};
#if defined(_WIN32)
    int len = static_cast<int>(sizeof(bound));
#else
    socklen_t len = static_cast<socklen_t>(sizeof(bound));
#endif
    if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&bound), &len) != 0) {
        err = "getsockname: " + socket_util::last_error_text();
        close();
        return false;
    }
    const unsigned port = static_cast<unsigned>(ntohs(bound.sin_port));

    if (::listen(fd_, 64) != 0) {
        err = "listen 127.0.0.1: " + socket_util::last_error_text();
        close();
        return false;
    }

    // Il file-porta si scrive dopo listen(): un client che lo legge trova una
    // porta gia' in ascolto. Si scrive su un temporaneo e si rinomina, cosi' un
    // lettore concorrente non vede mai un file a meta'.
    const std::string tmp = port_file + ".tmp";
    {
        std::FILE* f = std::fopen(tmp.c_str(), "wb");
        if (f == nullptr) {
            err = "file porta " + tmp + ": " + std::strerror(errno);
            close();
            return false;
        }
        std::fprintf(f, "%u\n", port);
        const bool ok = std::fclose(f) == 0;
        if (!ok) {
            err = "file porta " + tmp + ": scrittura fallita";
            ::remove(tmp.c_str());
            close();
            return false;
        }
    }
    // Su Windows rename() non sovrascrive: si toglie prima la destinazione.
    // Il caso reale e' il re-exec del motore, che riscrive lo stesso nome.
    std::remove(port_file.c_str());
    if (std::rename(tmp.c_str(), port_file.c_str()) != 0) {
        err = "file porta " + port_file + ": " + std::strerror(errno);
        std::remove(tmp.c_str());
        close();
        return false;
    }
    port_file_ = port_file;

    endpoint = "127.0.0.1:" + std::to_string(port);
    return true;
}

ControlSocket::Client* ControlSocket::find(int id) {
    for (auto& c : clients_) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

void ControlSocket::drop(std::size_t index) {
    if (index >= clients_.size()) return;
    if (clients_[index].fd != socket_util::kInvalidSocket) {
        socket_util::close_socket(clients_[index].fd);
    }
    clients_.erase(clients_.begin() + static_cast<std::ptrdiff_t>(index));
}

void ControlSocket::close() {
    for (auto& c : clients_) {
        if (c.fd != socket_util::kInvalidSocket) socket_util::close_socket(c.fd);
    }
    clients_.clear();
    if (fd_ != socket_util::kInvalidSocket) {
        socket_util::close_socket(fd_);
        fd_ = socket_util::kInvalidSocket;
        if (!path_.empty()) {
#if defined(_WIN32)
            ::remove(path_.c_str());
#else
            ::unlink(path_.c_str());
#endif
        }
        path_.clear();
    }
    // Il file-porta si toglie sempre, anche se il listener era gia' chiuso: un
    // residuo farebbe credere a un client che il motore sia in ascolto su una
    // porta che non esiste piu'.
    if (!port_file_.empty()) {
        ::remove(port_file_.c_str());
        port_file_.clear();
    }
}

bool ControlSocket::flush(Client& c) {
    while (!c.out.empty()) {
        const auto n = ::send(c.fd, c.out.data(), static_cast<int>(c.out.size()),
                              socket_util::kSendFlags);
        if (n > 0) {
            c.out.erase(0, static_cast<std::size_t>(n));
            continue;
        }
        if (n < 0 && socket_util::interrupted()) continue;
        if (n < 0 && socket_util::would_block()) return true;
        // Un client che si perde va detto: il sintomo "la GUI non si
        // collega" non deve restare un mistero come il bind su /tmp.
        std::fprintf(stderr, "ctl: client %d perso in invio (%s)\n", c.id,
                     socket_util::last_error_text().c_str());
        return false;
    }
    return true;
}

bool ControlSocket::queue(Client& c, const std::string& line) {
    if (c.out.size() + line.size() + 1 > kMaxOut) return false;
    c.out += line;
    c.out.push_back('\n');
    // c.last non si aggiorna qui: un client che riceve i broadcast ma non manda
    // piu' comandi resta "inattivo" e va chiuso dopo idle_ms. Altrimenti la web
    // UI aperta (che fa polling) terrebbe in vita per sempre ogni connessione
    // appesa, e il timeout non scatterebbe mai.
    return true;
}

void ControlSocket::poll(std::vector<CtlLine>& lines, int idle_ms) {
    if (fd_ == socket_util::kInvalidSocket) return;

    // Tutte le connessioni pendenti: il web ne apre una per richiesta e durante
    // il re-exec si accavallano. Accettarne una sola per poll riempirebbe il
    // backlog (64) e farebbe sembrare il motore irraggiungibile.
    for (;;) {
        const socket_util::socket_t cfd = socket_util::accept_client(fd_);
        if (cfd == socket_util::kInvalidSocket) {
            if (socket_util::interrupted()) continue;
            break;  // EAGAIN/EWOULDBLOCK: non c'e' altro, oppure errore
        }
        if (clients_.size() >= kMaxClients) {
            socket_util::close_socket(cfd);
            continue;
        }
        Client c;
        c.fd = cfd;
        c.id = next_id_++;
        c.last = std::chrono::steady_clock::now();
        clients_.push_back(std::move(c));
        ++accepted_total_;
    }

    const auto now = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < clients_.size();) {
        Client& c = clients_[i];
        bool alive = flush(c);

        char tmp[4096];
        while (alive) {
            const int n = ::recv(c.fd, tmp, static_cast<int>(sizeof(tmp)), 0);
            if (n > 0) {
                c.in.append(tmp, static_cast<std::size_t>(n));
                c.last = now;
                std::size_t pos = 0;
                while ((pos = c.in.find('\n')) != std::string::npos) {
                    std::string line = c.in.substr(0, pos);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    c.in.erase(0, pos + 1);
                    if (!line.empty()) lines.push_back(CtlLine{c.id, std::move(line)});
                }
                if (c.in.size() > kMaxIn) c.in.clear();  // client rotto: non cresce
                continue;
            }
            if (n == 0) {
                alive = false;  // EOF: il client ha chiuso
                break;
            }
            if (socket_util::interrupted()) continue;
            if (socket_util::would_block()) break;
            alive = false;
            break;
        }

        if (alive && idle_ms > 0) {
            const auto idle = std::chrono::duration_cast<std::chrono::milliseconds>(now - c.last);
            if (idle.count() > idle_ms) alive = false;  // appeso: non tenerlo
        }
        if (!alive) {
            drop(i);
            continue;
        }
        ++i;
    }
}

void ControlSocket::send(int client, const std::string& line) {
    Client* c = find(client);
    if (c == nullptr) return;
    if (!queue(*c, line) || !flush(*c)) {
        // find() non da' l'indice: si rilancia la ricerca per chiudere.
        for (std::size_t i = 0; i < clients_.size(); ++i) {
            if (clients_[i].id == client) {
                drop(i);
                break;
            }
        }
    }
}

void ControlSocket::broadcast(const std::string& line) {
    for (std::size_t i = 0; i < clients_.size();) {
        if (!queue(clients_[i], line) || !flush(clients_[i])) {
            drop(i);
            continue;
        }
        ++i;
    }
}

}  // namespace namzero
