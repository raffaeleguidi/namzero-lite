#pragma once

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>

namespace namzero {
namespace socket_util {

// Differenze POSIX fra Linux e macOS, in un posto solo.
//
// Linux accetta SOCK_NONBLOCK | SOCK_CLOEXEC direttamente in socket() e ha
// accept4(); su macOS i flag nel type non esistono e accept4() nemmeno.
// L'effetto da ottenere e' identico: descrittori non bloccanti e non ereditati
// dai figli (il motore si ri-esegue al cambio preset, e un socket ereditato
// terrebbe in vita il vecchio processo).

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
inline int accept_client(int fd) {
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

}  // namespace socket_util
}  // namespace namzero
