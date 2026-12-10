#pragma once

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace namzero {
namespace socket_util {

// Differenze fra i tre sistemi, in un posto solo.
//
// Linux accetta SOCK_NONBLOCK | SOCK_CLOEXEC direttamente in socket() e ha
// accept4(); su macOS i flag nel type non esistono e accept4() nemmeno. Su
// Windows AF_UNIX c'e' da Windows 10 1803 ma i descrittori sono SOCKET a 64
// bit, il non-blocking si mette con ioctlsocket e non esiste FD_CLOEXEC: li'
// il processo ri-eseguito e' creato con bInheritHandles=FALSE, quindi nessun
// handle passa al figlio.
//
// L'effetto da ottenere e' identico su tutti: descrittori non bloccanti e non
// ereditati dai figli.

#if defined(_WIN32)

// SOCKET e' UINT_PTR: su x64 NON sta in un int. Il tipo esiste apposta.
using socket_t = SOCKET;
constexpr socket_t kInvalidSocket = INVALID_SOCKET;
// MSG_NOSIGNAL non esiste: su Windows un send() su socket chiusa non genera un
// segnale, quindi 0 flag e' gia' il comportamento giusto.
constexpr int kSendFlags = 0;

inline bool ensure_winsock() {
    // WSAStartup una volta sola; il motore apre due socket (controllo e MIDI)
    // e non c'e' ragione di farlo da main.
    static const bool ok = []() {
        WSADATA wsa{};
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    return ok;
}

inline bool set_nonblock(socket_t fd) {
    u_long mode = 1;
    return ::ioctlsocket(fd, FIONBIO, &mode) == 0;
}

inline int close_socket(socket_t fd) { return ::closesocket(fd); }
inline bool would_block() { return ::WSAGetLastError() == WSAEWOULDBLOCK; }
inline bool interrupted() { return ::WSAGetLastError() == WSAEINTR; }
inline std::string last_error_text() {
    const int e = ::WSAGetLastError();
    // WSAEAFNOSUPPORT: questo Windows (o questo Wine) non ha AF_UNIX. Serve
    // Windows 10 1803+; Wine 8 non lo implementa. Il motore prosegue senza
    // socket di controllo, come dice il messaggio del chiamante.
    if (e == WSAEAFNOSUPPORT) {
        return "AF_UNIX non supportato su questo sistema (serve Windows 10 1803+; "
               "Wine non lo implementa)";
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "Winsock %d", e);
    return buf;
}

inline socket_t listen_socket() {
    if (!ensure_winsock()) return kInvalidSocket;
    const socket_t fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd == kInvalidSocket) return kInvalidSocket;
    if (!set_nonblock(fd)) {
        ::closesocket(fd);
        return kInvalidSocket;
    }
    return fd;
}

inline socket_t accept_client(socket_t fd) {
    const socket_t cfd = ::accept(fd, nullptr, nullptr);
    if (cfd == kInvalidSocket) return kInvalidSocket;
    if (!set_nonblock(cfd)) {
        ::closesocket(cfd);
        return kInvalidSocket;
    }
    return cfd;
}

// Socket TCP non bloccante, per il canale di controllo su loopback.
// Serve solo su Windows (vedi control_socket.h): AF_UNIX c'e' nel sistema ma
// non nel Python che serve la UI.
inline socket_t tcp_socket() {
    if (!ensure_winsock()) return kInvalidSocket;
    const socket_t fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == kInvalidSocket) return kInvalidSocket;
    if (!set_nonblock(fd)) {
        ::closesocket(fd);
        return kInvalidSocket;
    }
    return fd;
}

// Su Windows SO_REUSEADDR non protegge da un TIME_WAIT: permette a un altro
// processo di rubare la porta. Il listener usa una porta effimera nuova a ogni
// avvio, quindi non serve a niente e non si imposta (no-op esplicito).
inline bool set_reuse_addr(socket_t /*fd*/) { return true; }

#else

using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
constexpr int kSendFlags = MSG_NOSIGNAL;

inline bool ensure_winsock() { return true; }

inline bool interrupted() { return errno == EINTR; }
inline bool would_block() { return errno == EAGAIN || errno == EWOULDBLOCK; }
inline std::string last_error_text() { return std::string(std::strerror(errno)); }

inline bool set_nonblock_cloexec(int fd) {
    const int fl = ::fcntl(fd, F_GETFL, 0);
    if (fl < 0 || ::fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) return false;
    const int fdfl = ::fcntl(fd, F_GETFD, 0);
    if (fdfl < 0 || ::fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC) < 0) return false;
    return true;
}

// Un socket in ascolto AF_UNIX, gia' non bloccante e cloexec.
inline int listen_socket() {
#if defined(__APPLE__)
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (!set_nonblock_cloexec(fd)) {
        const int e = errno;
        ::close(fd);
        errno = e;
        return -1;
    }
    return fd;
#else
    return ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
#endif
}

// Accetta una connessione: il descrittore accettato deve essere non bloccante,
// altrimenti il primo recv si ferma e blocca il thread di controllo.
inline socket_t accept_client(socket_t fd) {
#if defined(__APPLE__)
    const int cfd = ::accept(fd, nullptr, nullptr);
    if (cfd < 0) return -1;
    if (!set_nonblock_cloexec(cfd)) {
        const int e = errno;
        ::close(cfd);
        errno = e;
        return -1;
    }
    return cfd;
#else
    // Su Linux il socket accettato NON eredita O_NONBLOCK: senza accept4()
    // servirebbe comunque un fcntl, ed e' quello che accept4 fa per noi.
    return ::accept4(fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
#endif
}

inline int close_socket(socket_t fd) { return ::close(fd); }

// Socket TCP non bloccante e cloexec (accetta() non eredita i flag: il
// listener si crea gia' con SOCK_NONBLOCK dove il sistema lo permette).
inline socket_t tcp_socket() {
#if defined(__APPLE__)
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (!set_nonblock_cloexec(fd)) {
        const int e = errno;
        ::close(fd);
        errno = e;
        return -1;
    }
    return fd;
#else
    return ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
#endif
}

// Sul listener TCP POSIX evita che un TIME_WAIT di una esecuzione precedente
// (stessa porta, se fosse fissa) blocchi il bind. La porta e' effimera, ma il
// riuso non costa e rende il comportamento prevedibile.
inline bool set_reuse_addr(socket_t fd) {
    const int on = 1;
    return ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) == 0;
}

#endif

}  // namespace socket_util
}  // namespace namzero
