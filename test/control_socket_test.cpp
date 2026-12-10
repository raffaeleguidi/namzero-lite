// Canale di controllo su TCP loopback (ControlSocket::listen_loopback).
//
// Perche' esiste: su Windows il motore non puo' usare AF_UNIX perche' il Python
// della web UI non espone socket.AF_UNIX (CPython compila _socket con
// _WIN32_WINNT=Win8), anche se il sistema lo supporta da Windows 10 1803. Il
// canale e' quindi TCP su 127.0.0.1 con porta effimera, e la porta si comunica
// al client con un file in %TEMP% / /tmp.
//
// Il test gira anche fuori da Windows apposta: il codice e' lo stesso, e cosi'
// il percorso Windows si collauda dal Mac invece di scoprirlo sul campo.

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "control/control_socket.h"

namespace {

int g_failures = 0;

void check(bool ok, const char* what) {
    std::printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}

#if defined(_WIN32)
using client_t = SOCKET;
constexpr client_t kBadClient = INVALID_SOCKET;
#else
using client_t = int;
constexpr client_t kBadClient = -1;
#endif

// Client bloccante minimale: il motore vuole un peer vero, non i suoi stessi
// helper non bloccanti.
void client_close(client_t fd) {
    if (fd == kBadClient) return;
#if defined(_WIN32)
    ::closesocket(fd);
#else
    ::close(fd);
#endif
}

client_t client_connect(unsigned port) {
    client_t fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd == kBadClient) return kBadClient;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<unsigned short>(port));
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        client_close(fd);
        return kBadClient;
    }
    return fd;
}

bool client_send(client_t fd, const std::string& data) {
#if defined(_WIN32)
    const int n = ::send(fd, data.data(), static_cast<int>(data.size()), 0);
#else
    const ssize_t n = ::send(fd, data.data(), data.size(), 0);
#endif
    return n == static_cast<decltype(n)>(data.size());
}

std::string client_recv(client_t fd) {
    char buf[4096];
#if defined(_WIN32)
    const int n = ::recv(fd, buf, static_cast<int>(sizeof(buf)), 0);
#else
    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
#endif
    if (n <= 0) return std::string();
    return std::string(buf, static_cast<std::size_t>(n));
}

unsigned read_port_file(const std::string& path) {
    std::ifstream in(path);
    unsigned port = 0;
    in >> port;
    return port;
}

}  // namespace

int main() {
#if defined(_WIN32)
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::printf("WSAStartup fallita\n");
        return 1;
    }
#endif

    const auto tmp = std::filesystem::temp_directory_path();
    const std::string port_file =
        (tmp / ("namzero-ctl-test-" + std::to_string(
#if defined(_WIN32)
                                            ::GetCurrentProcessId()
#else
                                            static_cast<long>(::getpid())
#endif
                                            ) + ".port"))
            .string();
    std::filesystem::remove(port_file);

    std::printf("porta: %s\n", port_file.c_str());

    // Un file-porta residuo di un'esecuzione precedente (o del re-exec) non
    // deve impedire l'avvio: si sovrascrive.
    {
        std::ofstream stale(port_file);
        stale << "99999\n";
    }

    namzero::ControlSocket ctl;
    std::string err;
    std::string endpoint;
    if (!ctl.listen_loopback(port_file, err, endpoint)) {
        std::printf("listen_loopback: %s\n", err.c_str());
        return 1;
    }
    check(ctl.is_open(), "il listener e' aperto");

    const unsigned port = read_port_file(port_file);
    check(port != 0 && port < 65536, "il file-porta contiene una porta valida");
    check(port != 99999, "il file-porta residuo e' stato sovrascritto");
    check(endpoint == "127.0.0.1:" + std::to_string(port),
          "l'endpoint riportato coincide con la porta scritta");

    client_t client = client_connect(port);
    check(client != kBadClient, "un client TCP si connette a 127.0.0.1");
    if (client == kBadClient) {
        ctl.close();
        std::printf("\n%d controlli falliti\n", g_failures);
        return 1;
    }

    check(client_send(client, "{\"cmd\":\"state\"}\n"), "il client manda una riga JSON");

    // La riga arriva al motore: si polla finche' non compare (accettazione e
    // lettura sono nello stesso poll, quindi un giro puo' non bastare).
    std::vector<namzero::CtlLine> lines;
    bool got = false;
    for (int i = 0; i < 200 && !got; ++i) {
        ctl.poll(lines, 10000);
        if (!lines.empty()) got = true;
        else std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    check(got, "il motore riceve la riga del client");
    if (got) {
        check(lines.front().line == "{\"cmd\":\"state\"}", "il contenuto e' integro");
        ctl.send(lines.front().client, "{\"level\":-12.5}");
    }

    const std::string reply = client_recv(client);
    check(reply == "{\"level\":-12.5}\n", "il client riceve la risposta");

    // Un secondo client sullo stesso listener: l'API del motore accetta piu'
    // connessioni, e il caso reale (UI + test) lo usa.
    client_t second = client_connect(port);
    check(second != kBadClient, "un secondo client si connette");
    client_close(second);

    client_close(client);
    ctl.close();

    check(!std::filesystem::exists(port_file), "close() toglie il file-porta");
    check(!ctl.is_open(), "il listener e' chiuso");

    // Riapertura con lo stesso nome, come fa il re-exec del motore: il
    // percorso non deve restare occupato.
    namzero::ControlSocket again;
    std::string err2;
    std::string endpoint2;
    const bool reopened = again.listen_loopback(port_file, err2, endpoint2);
    check(reopened, "si riapre sullo stesso nome dopo close()");
    if (reopened) check(endpoint2.find("127.0.0.1:") == 0, "il nuovo endpoint e' loopback");
    again.close();

#if defined(_WIN32)
    WSACleanup();
#endif

    if (g_failures != 0) {
        std::printf("\n%d controlli falliti\n", g_failures);
        return 1;
    }
    std::printf("\ntutti i controlli passano\n");
    return 0;
}
