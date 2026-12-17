#include "engine/instances_registry.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "json.hpp"

namespace namzero {

#if !defined(_WIN32)
namespace {
// kill(pid,0)==0 = esiste e si puo' segnalare; EPERM = esiste ma di un altro
// utente: e' vivo lo stesso. Trattarlo come morto farebbe sparire dal
// registro le istanze di processi che girano con privilegi diversi (il caso
// launchd/init, pid 1).
bool pid_alive(int pid) {
    if (pid <= 0) return false;
    if (::kill(pid, 0) == 0) return true;
    return errno == EPERM;
}
}  // namespace
#else
namespace {
bool pid_alive(int pid) {
    if (pid <= 0) return false;
    const HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                   static_cast<DWORD>(pid));
    if (h == nullptr) return false;
    ::CloseHandle(h);
    return true;
}
}  // namespace
#endif

std::string InstancesRegistry::default_path() {
    if (const char* env = std::getenv("NAMZERO_INSTANCES");
        env != nullptr && env[0] != '\0') {
        return env;
    }
#if !defined(_WIN32)
    const char* home = std::getenv("HOME");
    return (home != nullptr && home[0] != '\0')
               ? std::string(home) + "/.local/state/namzero/instances.json"
               : std::string("/tmp/namzero-instances.json");
#else
    const char* lad = std::getenv("LOCALAPPDATA");
    return std::string(lad != nullptr ? lad : ".") +
           "\\namzero\\state\\instances.json";
#endif
}

namespace {

nlohmann::json read_all(const std::string& path) {
    nlohmann::json j = nlohmann::json::object();
    std::ifstream in(path);
    if (!in) return j;
    try {
        in >> j;
    } catch (...) {
        // File corrotto (o scritto a meta' da un'altra esecuzione): si parte
        // da vuoto, la prossima scrittura lo ricrea.
        j = nlohmann::json::object();
    }
    if (!j.is_object()) j = nlohmann::json::object();
    if (!j.contains("instances") || !j["instances"].is_array()) {
        j["instances"] = nlohmann::json::array();
    }
    return j;
}

bool write_all(const std::string& path, const nlohmann::json& j,
               std::string& err) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp);
        if (!out) {
            err = "impossibile scrivere " + tmp;
            return false;
        }
        out << j.dump(2) << "\n";
        if (!out) {
            err = "scrittura fallita: " + tmp;
            return false;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        err = "rename " + tmp + ": " + std::strerror(errno);
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

InstanceInfo to_info(const nlohmann::json& row) {
    InstanceInfo i;
    i.pid = row.value("pid", 0);
    i.endpoint = row.value("endpoint", std::string{});
    i.kind = row.value("kind", std::string{});
    i.label = row.value("label", std::string{});
    i.started = row.value("started", 0LL);
    return i;
}

nlohmann::json to_row(const InstanceInfo& i) {
    return {{"pid", i.pid},
            {"endpoint", i.endpoint},
            {"kind", i.kind},
            {"label", i.label},
            {"started", i.started}};
}

}  // namespace

bool InstancesRegistry::upsert(const InstanceInfo& info, std::string& err) {
    const std::string path = default_path();
    nlohmann::json j = read_all(path);
    auto& rows = j["instances"];
    for (auto& r : rows) {
        if (r.value("pid", 0) == info.pid) {
            r = to_row(info);
            return write_all(path, j, err);
        }
    }
    rows.push_back(to_row(info));
    return write_all(path, j, err);
}

bool InstancesRegistry::withdraw(int pid, std::string& err) {
    const std::string path = default_path();
    nlohmann::json j = read_all(path);
    auto& rows = j["instances"];
    bool had = false;
    nlohmann::json kept = nlohmann::json::array();
    for (auto& r : rows) {
        if (r.value("pid", 0) == pid) {
            had = true;
            continue;
        }
        kept.push_back(r);
    }
    j["instances"] = kept;
    if (!had) return true;  // niente da ritirare: ok
    return write_all(path, j, err);
}

std::vector<InstanceInfo> InstancesRegistry::alive(std::string& err) {
    const std::string path = default_path();
    nlohmann::json j = read_all(path);
    auto& rows = j["instances"];
    std::vector<InstanceInfo> out;
    nlohmann::json kept = nlohmann::json::array();
    bool dirty = false;
    for (auto& r : rows) {
        const int pid = r.value("pid", 0);
        if (!pid_alive(pid)) {
            dirty = true;
            continue;
        }
        out.push_back(to_info(r));
        kept.push_back(r);
    }
    if (dirty) {
        j["instances"] = kept;
        write_all(path, j, err);  // il fallback e' solo il messaggio: l'elenco
                                  // ritornato e' comunque quello visto ora.
    }
    return out;
}

}  // namespace namzero
