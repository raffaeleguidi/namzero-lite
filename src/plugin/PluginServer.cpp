#include "PluginServer.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace namzero_plugin {

namespace {

std::mutex g_mtx;
pid_t g_child_pid = -1;
int g_control_write_fd = -1;
unsigned g_http_port = 0;

#if defined(__APPLE__)

// Ancoraggio non inline: dladdr su questo simbolo da' il percorso del
// binario del plugin (bundle .component/.vst3/.app).
__attribute__((noinline)) void plugin_anchor_symbol() {
    asm volatile("" ::: "memory");
}

std::string plugin_resources_root() {
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(&plugin_anchor_symbol), &info) == 0 ||
        info.dli_fname == nullptr) {
        return {};
    }
    const std::string exe = info.dli_fname;
    const std::string marker = "/Contents/MacOS/";
    const std::size_t pos = exe.find(marker);
    if (pos == std::string::npos) return {};
    return exe.substr(0, pos) + "/Contents/Resources";
}

bool path_executable(const std::string& p) {
    return !p.empty() && ::access(p.c_str(), X_OK) == 0;
}

bool file_exists(const std::string& p) {
    return !p.empty() && ::access(p.c_str(), R_OK) == 0;
}

bool tcp_open(int port, int timeout_ms) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    const int fl = ::fcntl(fd, F_GETFL, 0);
    (void)::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<uint16_t>(port));
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa));
    if (rc != 0 && errno != EINPROGRESS) {
        ::close(fd);
        return false;
    }
    if (rc == 0) {
        ::close(fd);
        return true;
    }
    pollfd p{fd, POLLOUT, 0};
    const int ready = ::poll(&p, 1, timeout_ms);
    int so_err = 0;
    socklen_t len = sizeof(so_err);
    const bool ok = ready == 1 &&
                    ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 &&
                    so_err == 0;
    ::close(fd);
    return ok;
}

int pick_free_port() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = 0;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        ::close(fd);
        return 0;
    }
    socklen_t len = sizeof(sa);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &len) != 0) {
        ::close(fd);
        return 0;
    }
    const int port = static_cast<int>(ntohs(sa.sin_port));
    ::close(fd);
    return port;
}

std::string find_python() {
    if (const char* env = std::getenv("NAMZERO_PLUGIN_PYTHON");
        env != nullptr && path_executable(env)) {
        return env;
    }
    // Runtime Python incluso nel bundle: prima scelta (indispensabile in
    // sandbox: /usr/bin/python3 su macOS e' lo stub che chiama xcrun, vietato
    // dentro App Sandbox — xcrun: cannot be used within an App Sandbox).
    const std::string res = plugin_resources_root();
    for (const char* rel : {"/python/bin/python3", "/python3/bin/python3"}) {
        const std::string cand = res + rel;
        if (path_executable(cand)) return cand;
    }
    // Fallback fuori sandbox (sviluppo): veri binari Homebrew, non lo stub.
    for (const char* sys : {"/usr/local/bin/python3", "/opt/homebrew/bin/python3",
                            "/usr/bin/python3"}) {
        if (path_executable(sys)) return sys;
    }
    return {};
}

void stop_child_locked() {
    if (g_control_write_fd >= 0) {
        ::close(g_control_write_fd);
        g_control_write_fd = -1;
    }
    if (g_child_pid > 0) {
        ::kill(g_child_pid, SIGTERM);
        for (int i = 0; i < 20; ++i) {
            int status = 0;
            const pid_t r = ::waitpid(g_child_pid, &status, WNOHANG);
            if (r == g_child_pid || r < 0) break;
            ::usleep(50 * 1000);
        }
        (void)::waitpid(g_child_pid, nullptr, WNOHANG);
        g_child_pid = -1;
    }
    g_http_port = 0;
}

// Ripulisce il figlio all'uscita del processo (best effort; se il processo
// muore male, server.py esce da solo quando il pipe di controllo si chiude).
struct PluginServerAtExit {
    ~PluginServerAtExit() {
        std::lock_guard<std::mutex> lk(g_mtx);
        stop_child_locked();
    }
};
PluginServerAtExit g_at_exit;

#endif  // __APPLE__

}  // namespace

PluginServerInfo ensure_plugin_server(const std::string& data_root) {
    std::lock_guard<std::mutex> lk(g_mtx);
    PluginServerInfo out;
#if !defined(__APPLE__)
    out.error = "server interno al plugin: solo macOS per ora";
    return out;
#else
    if (g_http_port != 0 && g_child_pid > 0) {
        out.http_port = g_http_port;
        out.spawned = true;
        return out;
    }

    // 1. C'e' gia' un server GUI esterno? Manager 51717 + HTTP 8080 vivi:
    //    si usa quello, niente secondo processo (la porta manager e' una).
    if (tcp_open(51717, 250) && tcp_open(8080, 250)) {
        out.http_port = 8080;
        out.spawned = false;
        return out;
    }

    // 2. Server interno: server.py copiato nel bundle del plugin.
    const std::string res = plugin_resources_root();
    const std::string script = res + "/server/web/server.py";
    if (!file_exists(script)) {
        out.error = "server.py non trovato nel bundle: " + script;
        return out;
    }
    const std::string python = find_python();
    if (python.empty()) {
        out.error = "nessun interprete Python trovato per il server interno";
        return out;
    }
    const int http_port = pick_free_port();
    if (http_port <= 0) {
        out.error = "nessuna porta libera per il server interno";
        return out;
    }

    // log del server nel data root (scrive nel container quando e' sandbox).
    std::error_code ec;
    const std::string state_dir = data_root + "/state";
    std::filesystem::create_directories(state_dir, ec);
    const std::string log_path = state_dir + "/plugin-server.log";

    int ctl_pipe[2] = {-1, -1};
    if (::pipe(ctl_pipe) != 0) {
        out.error = "pipe di controllo del server fallita";
        return out;
    }

    // Ambiente del figlio: eredita l'ambiente dell'host (sandbox compresa) e
    // aggiunge le nostre variabili.
    std::vector<std::string> env_strings;
    for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
        const std::string kv(*e);
        if (kv.rfind("NAMZERO_ROOT=", 0) == 0 ||
            kv.rfind("NAMZERO_WEB_PORT=", 0) == 0 ||
            kv.rfind("NAMZERO_GUI_PORT=", 0) == 0 ||
            kv.rfind("NAMZERO_WEB_BIND=", 0) == 0 ||
            kv.rfind("NAMZERO_EXIT_ON_STDIN_CLOSE=", 0) == 0) {
            continue;
        }
        env_strings.push_back(kv);
    }
    env_strings.push_back("NAMZERO_ROOT=" + data_root);
    env_strings.push_back("NAMZERO_WEB_PORT=" + std::to_string(http_port));
    env_strings.push_back("NAMZERO_WEB_BIND=127.0.0.1");
    env_strings.push_back("NAMZERO_GUI_PORT=51717");
    env_strings.push_back("NAMZERO_EXIT_ON_STDIN_CLOSE=1");
    std::vector<char*> envp;
    envp.reserve(env_strings.size() + 1);
    for (auto& s : env_strings) envp.push_back(const_cast<char*>(s.c_str()));
    envp.push_back(nullptr);

    std::vector<std::string> args;
    args.push_back("-u");  // stdout/stderr non bufferizzati nel log
    args.push_back(script);
    std::vector<char*> argv;
    argv.reserve(args.size() + 2);
    argv.push_back(const_cast<char*>(python.c_str()));
    for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    // stdin del figlio = pipe di controllo (si chiude quando usciamo noi)
    posix_spawn_file_actions_adddup2(&actions, ctl_pipe[0], STDIN_FILENO);
    posix_spawn_file_actions_addclose(&actions, ctl_pipe[0]);
    posix_spawn_file_actions_addclose(&actions, ctl_pipe[1]);
    const int log_fd = ::open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND,
                              0644);
    if (log_fd >= 0) {
        posix_spawn_file_actions_adddup2(&actions, log_fd, STDOUT_FILENO);
        posix_spawn_file_actions_adddup2(&actions, log_fd, STDERR_FILENO);
        posix_spawn_file_actions_addclose(&actions, log_fd);
    }

    pid_t pid = -1;
    const int rc = posix_spawn(&pid, python.c_str(), &actions, nullptr,
                               argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&actions);
    if (log_fd >= 0) ::close(log_fd);
    ::close(ctl_pipe[0]);
    if (rc != 0) {
        ::close(ctl_pipe[1]);
        out.error = "avvio del server interno fallito: " + std::string(std::strerror(rc));
        return out;
    }
    g_child_pid = pid;
    g_control_write_fd = ctl_pipe[1];
    g_http_port = static_cast<unsigned>(http_port);

    // Attende che la porta HTTP risponda (il server parte in poche centinaia
    // di ms; l'editor ha comunque il suo timer di retry).
    for (int i = 0; i < 40; ++i) {
        if (tcp_open(http_port, 100)) break;
        ::usleep(100 * 1000);
    }
    out.http_port = g_http_port;
    out.spawned = true;
    return out;
#endif
}

void shutdown_plugin_server() {
    std::lock_guard<std::mutex> lk(g_mtx);
#if defined(__APPLE__)
    stop_child_locked();
#else
    (void)g_http_port;
#endif
}

}  // namespace namzero_plugin
