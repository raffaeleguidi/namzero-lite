#include "audio/rt.h"

#include <cerrno>
#include <cstring>

#if defined(__APPLE__)

#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <unistd.h>

namespace namzero {
namespace rt {

// Su macOS il realtime non si ottiene con SCHED_FIFO, che non e' nemmeno
// dichiarato negli header pubblici, e mlockall non esiste affatto ("Function
// not implemented", verificato sul campo). Il meccanismo vero e' la politica
// di vincolo temporale per thread: si dichiara ogni quanto il thread deve
// essere servito e quanto tempo gli serve, e il kernel lo tratta come
// realtime.
//
// I valori non sono inventati: un periodo audio, con meta' periodo di tempo
// di calcolo e il 90% del periodo come scadenza. Con 64 frame a 48 kHz
// significa "servimi ogni 1.33 ms, dammi 0.67 ms, entro 1.2 ms".
bool install(std::string& err, unsigned period_frames, unsigned rate) {
    if (period_frames == 0 || rate == 0) {
        period_frames = 64;
        rate = 48000;
    }

    mach_timebase_info_data_t tb{};
    if (mach_timebase_info(&tb) != KERN_SUCCESS) {
        err = "mach_timebase_info non riuscita";
        return false;
    }
    // Da nanosecondi alle unita' assolute di mach_absolute_time().
    const double ns_to_abs = static_cast<double>(tb.denom) / static_cast<double>(tb.numer);
    const double period_ns = 1e9 * static_cast<double>(period_frames) / static_cast<double>(rate);

    thread_time_constraint_policy_data_t policy{};
    policy.period = static_cast<uint32_t>(period_ns * ns_to_abs);
    policy.computation = static_cast<uint32_t>(period_ns * 0.5 * ns_to_abs);
    policy.constraint = static_cast<uint32_t>(period_ns * 0.9 * ns_to_abs);
    policy.preemptible = 1;

    const kern_return_t kr = thread_policy_set(
        mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY,
        reinterpret_cast<thread_policy_t>(&policy), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    if (kr != KERN_SUCCESS) {
        err = "thread_policy_set(THREAD_TIME_CONSTRAINT_POLICY): kern_return " +
              std::to_string(kr);
        return false;
    }
    return true;
}

bool lock_memory(std::string& err) {
    // Non e' un guasto da segnalare: su Darwin non esiste un equivalente di
    // mlockall. Si dice com'e' e si prosegue.
    err = "mlockall non esiste su macOS: memoria non bloccata (normale qui)";
    return false;
}

}  // namespace rt
}  // namespace namzero

#elif defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace namzero {
namespace rt {

// Su Windows la priorita' del thread audio si dichiara con
// SetThreadPriority: THREAD_PRIORITY_TIME_CRITICAL e' l'equivalente pratico
// di SCHED_FIFO per un thread che deve servire l'engine audio. Non richiede
// privilegi (a differenza di SCHED_FIFO su Linux) e non cambia la politica di
// scheduling del processo.
bool install(std::string& err, unsigned, unsigned) {
    if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL)) {
        err = "SetThreadPriority(THREAD_PRIORITY_TIME_CRITICAL) non riuscita (codice " +
              std::to_string(static_cast<unsigned long>(GetLastError())) + ")";
        return false;
    }
    return true;
}

bool lock_memory(std::string& err) {
    // Su Windows non c'e' mlockall; il working set del motore resta in RAM
    // perche' le pagine audio sono toccate a ogni blocco. Non e' un guasto da
    // segnalare: si dice com'e' e si prosegue, come su macOS.
    err = "mlockall non esiste su Windows: memoria non bloccata (normale qui)";
    return false;
}

}  // namespace rt
}  // namespace namzero

#else  // Linux e altri POSIX con ALSA e pthread standard

#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>

namespace namzero {
namespace rt {
namespace {

std::string sys_error(const char* what, int err) {
    std::string s(what);
    s += ": ";
    s += std::strerror(err);
    return s;
}

}  // namespace

bool lock_memory(std::string& err) {
    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        err = sys_error("mlockall", errno);
        return false;
    }
    return true;
}

bool install(std::string& err, unsigned, unsigned) {
    bool ok = true;

    sched_param param{};
    param.sched_priority = 80;
    // pthread_* restituiscono il codice d'errore: errno non e' affidabile qui.
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);
    if (rc != 0) {
        err = sys_error("pthread_setschedparam(SCHED_FIFO)", rc);
        ok = false;
    }

    std::string lock_err;
    if (!lock_memory(lock_err)) {
        if (ok) err = lock_err;
        ok = false;
    }
    return ok;
}

}  // namespace rt
}  // namespace namzero

#endif
