// Test della radice dati (E3, D7 di PIANO_PLUGIN.md): NAMZERO_ROOT vince,
// cwd con config dentro = ".", altrimenti root per-utente con la struttura
// creata. POSIX-only: il ramo Windows della funzione e' cwd per ora.
#include <cstdio>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>

#include "engine/data_root.h"

int main() {
    int failures = 0;
    auto check = [&](const char* name, bool ok) {
        if (!ok) {
            std::printf("  FAIL %s\n", name);
            ++failures;
        } else {
            std::printf("  ok   %s\n", name);
        }
    };

    // 1. NAMZERO_ROOT esplicito vince su tutto
    setenv("NAMZERO_ROOT", "/tmp/nz-root-esplicita", 1);
    std::string err;
    check("NAMZERO_ROOT vince", namzero::data_root(err) == "/tmp/nz-root-esplicita");

    // 2. cwd con config/ = "."
    unsetenv("NAMZERO_ROOT");
    char cwd_orig[4096];
    getcwd(cwd_orig, sizeof(cwd_orig));
    char tpl[] = "/tmp/nz-root-test.XXXXXX";
    char* dir = mkdtemp(tpl);
    mkdir((std::string(dir) + "/config").c_str(), 0755);
    chdir(dir);
    check("cwd con config = '.'", namzero::data_root(err) == ".");
    chdir(cwd_orig);

    // 3. Senza nulla: root per-utente sotto HOME finto
    setenv("HOME", (std::string(dir) + "/home").c_str(), 1);
    unsetenv("NAMZERO_APP_DIR");
    const std::string root = namzero::data_root(err);
    check("root per-utente creata",
          root == std::string(dir) + "/home/.local/share/namzero");
    check("dir models esiste", access((root + "/models").c_str(), F_OK) == 0);
    check("giunzione config esiste",
          access((root + "/config").c_str(), F_OK) == 0);

    // data_join
    check("join relativo",
          namzero::data_join(root, "models/x.nam") == root + "/models/x.nam");
    check("join con root cwd", namzero::data_join(".", "a.json") == "a.json");

    std::printf(failures == 0 ? "tutti i controlli passati\n" : "%d FALLITI\n",
                failures);
    return failures == 0 ? 0 : 1;
}
