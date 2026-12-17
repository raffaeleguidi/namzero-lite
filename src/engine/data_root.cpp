#include "engine/data_root.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace namzero {

std::string data_join(const std::string& root, const std::string& rel) {
    if (root.empty() || root == ".") return rel;
    return root + "/" + rel;
}

#if defined(_WIN32)
// Windows: per ora resta il comportamento di oggi (cwd = root dati, il
// launcher la prepara). La root per-utente qui sotto e' POSIX-only; per il
// plugin Windows servira' %LOCALAPPDATA%\namzero (vedi launcher docstring).
std::string data_root(std::string& err) {
    err = "root per-utente non ancora su Windows: si usa la cwd";
    if (const char* env = std::getenv("NAMZERO_ROOT");
        env != nullptr && env[0] != '\0') {
        return env;
    }
    return ".";
}
#else

namespace {

bool is_dir(const std::string& p) {
    struct stat st {};
    return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

void mkdir_p(const std::string& p) {
    std::string cur;
    for (std::size_t i = 0; i < p.size(); ++i) {
        cur += p[i];
        if (p[i] == '/' || i + 1 == p.size()) {
            if (cur != "/" && cur.size() > 1) ::mkdir(cur.c_str(), 0755);
        }
    }
}

// Copia i .json della config factory (app_dir/config) nella root per-utente.
// Un file che esiste gia' non si tocca: la config dell'utente vince sempre.
void copy_factory_config(const std::string& app_dir, const std::string& user_cfg,
                         std::string& note) {
    const std::string src = app_dir + "/config";
    DIR* d = ::opendir(src.c_str());
    if (d == nullptr) {
        note = "nessuna config factory in " + src;
        return;
    }
    while (const dirent* e = ::readdir(d)) {
        const std::string name = e->d_name;
        if (name.size() < 5 || name.substr(name.size() - 5) != ".json") continue;
        const std::string from = src + "/" + name;
        const std::string to = user_cfg + "/" + name;
        struct stat st {};
        if (::stat(to.c_str(), &st) == 0) continue;  // esiste: vince l'utente
        FILE* in = std::fopen(from.c_str(), "rb");
        if (in == nullptr) continue;
        FILE* out = std::fopen(to.c_str(), "wb");
        if (out == nullptr) {
            std::fclose(in);
            continue;
        }
        char buf[8192];
        std::size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), in)) > 0) {
            std::fwrite(buf, 1, n, out);
        }
        std::fclose(in);
        std::fclose(out);
    }
    ::closedir(d);
}

}  // namespace

std::string data_root(std::string& err) {
    // 1. Esplicito: vince sempre, nessuna copia factory (chi lo imposta ha
    //    gia' preparato la root, come fa il launcher).
    if (const char* env = std::getenv("NAMZERO_ROOT");
        env != nullptr && env[0] != '\0') {
        return env;
    }

    // 2. cwd con config dentro: il device e lo sviluppo. Il launcher avvia il
    //    motore con cwd = root dati per-utente, quindi finisce qui per via.
    if (is_dir("config")) return ".";

    // 3. Root per-utente: la via del plugin (nessun launcher, cwd dell'host).
    const char* home = ::getenv("HOME");
    if (home == nullptr || home[0] == '\0') home = "/tmp";
    const std::string user_cfg = std::string(home) + "/.config/namzero";
    const std::string user_data = std::string(home) + "/.local/share/namzero";
    mkdir_p(user_cfg);
    mkdir_p(user_data);
    mkdir_p(user_data + "/models");
    mkdir_p(user_data + "/irs");
    mkdir_p(user_data + "/config/presets");

    // config -> user_cfg (giunzione, come fa il launcher con un symlink)
    const std::string link = user_data + "/config";
    struct stat st {};
    if (::lstat(link.c_str(), &st) != 0) {
        (void)::symlink(user_cfg.c_str(), link.c_str());
    }

    // Factory: NAMZERO_APP_DIR (installazione alternativa) o /opt. Serve solo
    // al primo avvio: se manca, la root e' vuota ma usabile.
    const char* app = std::getenv("NAMZERO_APP_DIR");
    const std::string app_dir = (app != nullptr && app[0] != '\0')
                                    ? std::string(app)
                                    : std::string("/opt/namzero-lite");
    copy_factory_config(app_dir, user_cfg, err);
    return user_data;
#endif  // _WIN32
}

}  // namespace namzero
