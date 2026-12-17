// Test del registro istanze (E4): upsert, doppio upsert dello stesso pid,
// spazzatura dei pid morti, ritiro. NAMZERO_INSTANCES punta il file in una
// directory temporanea. POSIX-only come midi_socket_test (il ramo Windows
// della classe compila ma il test usa kill(pid,0)).
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

#include "engine/instances_registry.h"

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

    char tpl[] = "/tmp/nz-reg-test.XXXXXX";
    char* dir = mkdtemp(tpl);
    setenv("NAMZERO_INSTANCES", (std::string(dir) + "/instances.json").c_str(), 1);
    unsetenv("NAMZERO_ROOT");

    namzero::InstancesRegistry reg;
    std::string err;

    const int self = static_cast<int>(getpid());
    namzero::InstanceInfo a;
    a.pid = self;
    a.endpoint = "tcp:127.0.0.1:53001";
    a.kind = "plugin";
    a.label = "test-a";
    check("upsert", reg.upsert(a, err));

    // Seconda istanza con un pid che esiste per certo (1 = launchd su macOS,
    // init su Linux).
    namzero::InstanceInfo b;
    b.pid = 1;
    b.endpoint = "tcp:127.0.0.1:53002";
    b.kind = "standalone";
    b.label = "test-b";
    check("upsert seconda istanza", reg.upsert(b, err));

    auto rows = reg.alive(err);
    check("due istanze vive", rows.size() == 2);

    // Un pid fuori range (quindi morto): la spazzatura del lettore lo toglie
    // dal file, non solo dall'elenco.
    namzero::InstanceInfo c;
    c.pid = 999999999;
    c.endpoint = "tcp:127.0.0.1:53003";
    c.kind = "plugin";
    c.label = "test-c";
    (void)reg.upsert(c, err);
    rows = reg.alive(err);
    check("spazzatura pid morto", rows.size() == 2);

    // Aggiorno la prima: niente riga doppia, endpoint aggiornato
    a.endpoint = "tcp:127.0.0.1:53111";
    check("ri-upsert stesso pid", reg.upsert(a, err));
    rows = reg.alive(err);
    check("ancora due righe", rows.size() == 2);
    bool updated = false;
    for (const auto& r : rows) {
        if (r.pid == self) updated = (r.endpoint == "tcp:127.0.0.1:53111");
    }
    check("endpoint aggiornato", updated);

    // Ritiro della mia riga: resta solo quella del pid 1
    check("withdraw", reg.withdraw(self, err));
    rows = reg.alive(err);
    check("resta l'altra istanza", rows.size() == 1 && rows[0].pid == 1);

    std::printf(failures == 0 ? "tutti i controlli passati\n" : "%d FALLITI\n",
                failures);
    return failures == 0 ? 0 : 1;
}
