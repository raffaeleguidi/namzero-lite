#include "audio/wasapi_io.h"

#if !defined(_WIN32)
#error "wasapi_io.cpp e' il backend Windows: non compilarlo altrove"
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// initguid.h PRIMA degli header che dichiarano le PKEY_*/IID_*: senza, mingw
// lascia PKEY_Device_FriendlyName non definito e il link fallisce con
// "undefined reference". MSVC non ha il problema: e' una delle ragioni per cui
// mingw affianca MSVC, non lo sostituisce (WIN_PLAN.md §11.3).
#include <initguid.h>
#include <mmdeviceapi.h>   // porta PROPERTYKEY (via propsys) e IMMDeviceEnumerator
#include <mmreg.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>   // PKEY_Device_FriendlyName
#include <oleauto.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace namzero {
namespace {

constexpr unsigned kChannels = 2;

// Stessa scala di main.cpp: i livelli fra Linux, macOS e Windows coincidono.
constexpr float kIntToFloat = 1.0f / 2147483648.0f;
constexpr float kFloatToInt = 2147483520.0f;

// Attesa di un periodo: se il device non consegna nulla per questo tempo si
// ricontrolla lo stato invece di restare appesi per sempre (come CoreAudio).
constexpr long kWaitMs = 100;

// ── stringhe e HRESULT ────────────────────────────────────────────────────

std::string wide_to_utf8(const wchar_t* s) {
    if (s == nullptr || *s == L'\0') return "";
    const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string out(static_cast<std::size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, &out[0], n, nullptr, nullptr);
    return out;
}

std::string hresult_text(HRESULT hr) {
    char* msg = nullptr;
    const DWORD n = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, static_cast<DWORD>(hr), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<char*>(&msg), 0, nullptr);
    char hex[32];
    std::snprintf(hex, sizeof(hex), "0x%08lx", static_cast<unsigned long>(hr));
    std::string out = hex;
    if (n > 0 && msg != nullptr) {
        std::string text(msg, n);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r' ||
                                 text.back() == ' ' || text.back() == '.'))
            text.pop_back();
        if (!text.empty()) out += " (" + text + ")";
    }
    if (msg != nullptr) LocalFree(msg);
    return out;
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (const char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
            out += buf;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

// RAII dell'apartment COM. MTA: gli oggetti che creiamo qui non attraversano
// thread, ma MTA e' l'apartment giusto per un motore audio che non ha finestre.
//
// RPC_E_CHANGED_MODE (l'host ha gia' inizializzato STA, es. un launcher) non
// e' un errore: le interfacce che usiamo restano valide sul thread corrente e
// le rilasciamo prima di tornare. Non chiamiamo CoUninitialize in quel caso,
// perche' l'inizializzazione non e' nostra.
struct ComScope {
    HRESULT hr = E_FAIL;
    bool owned = false;
    ComScope() {
        hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        owned = SUCCEEDED(hr);
    }
    ~ComScope() {
        if (owned) CoUninitialize();
    }
    bool ok() const { return SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE; }
};

void free_propvariant(PROPVARIANT& pv) {
    if (pv.vt == VT_LPWSTR && pv.pwszVal != nullptr) {
        CoTaskMemFree(pv.pwszVal);
    } else if (pv.vt == VT_BSTR && pv.bstrVal != nullptr) {
        SysFreeString(pv.bstrVal);
    } else if ((pv.vt == VT_UNKNOWN || pv.vt == VT_DISPATCH) && pv.punkVal != nullptr) {
        pv.punkVal->Release();
    }
    pv.vt = VT_EMPTY;
}

// ── enumerazione endpoint ─────────────────────────────────────────────────

struct EndpointRef {
    std::wstring id;
    std::string name;   // nome leggibile, UTF-8
    std::string key;    // nome "fisico" senza il ruolo (vedi device_key)
    unsigned channels = 0;
    unsigned rate = 0;
};

// Il nome di un endpoint WASAPI e' "<ruolo> (<device>)": "Speakers (XTONE)",
// "Microphone (XTONE)", "Cuffie (Realtek(R) Audio)". Il pezzo fra parentesi e'
// il nome del device fisico, ed e' l'unico modo per accoppiare l'endpoint di
// render con quello di capture dello STESSO device: in WASAPI ogni endpoint ha
// una direzione sola e l'id non e' condiviso.
std::string device_key(const std::string& name) {
    const std::size_t open = name.rfind('(');
    if (open != std::string::npos) {
        const std::size_t close = name.find(')', open);
        if (close != std::string::npos && close > open + 1) {
            std::string inner = name.substr(open + 1, close - open - 1);
            while (!inner.empty() && inner.front() == ' ') inner.erase(inner.begin());
            while (!inner.empty() && inner.back() == ' ') inner.pop_back();
            if (!inner.empty()) return lower_ascii(inner);
        }
    }
    return lower_ascii(name);
}

// L'id di un endpoint contiene un componente per-direzione ({0.0.0....} per il
// render, {0.0.1....} per la cattura) e un GUID di interfaccia finale. Per
// riconoscere due endpoint dello stesso device si neutralizza il primo e si
// toglie l'ultimo componente.
std::wstring normalized_id(const std::wstring& id) {
    std::wstring out = id;
    const std::wstring flows[] = {L"{0.0.0.", L"{0.0.1."};
    for (const auto& f : flows) {
        for (std::size_t p = out.find(f); p != std::wstring::npos; p = out.find(f, p)) {
            out.replace(p, f.size(), L"{0.0.x.");
        }
    }
    const std::size_t slash = out.rfind(L'\\');
    if (slash != std::wstring::npos && slash > 0) out.resize(slash);
    return out;
}

bool collect_endpoints(EDataFlow flow, std::vector<EndpointRef>& out, std::string& err) {
    out.clear();
    IMMDeviceEnumerator* enumr = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                                  IID_IMMDeviceEnumerator, reinterpret_cast<void**>(&enumr));
    if (FAILED(hr) || enumr == nullptr) {
        err = "WASAPI: enumeratore dei device non creato (" + hresult_text(hr) + ")";
        return false;
    }
    IMMDeviceCollection* coll = nullptr;
    hr = enumr->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &coll);
    enumr->Release();
    if (FAILED(hr) || coll == nullptr) {
        err = std::string("WASAPI: enumerazione ") +
              (flow == eRender ? "delle uscite" : "degli ingressi") + " non riuscita (" +
              hresult_text(hr) + ")";
        return false;
    }

    UINT count = 0;
    if (FAILED(coll->GetCount(&count))) count = 0;
    for (UINT i = 0; i < count; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(coll->Item(i, &dev)) || dev == nullptr) continue;

        EndpointRef ep;
        LPWSTR id = nullptr;
        if (SUCCEEDED(dev->GetId(&id)) && id != nullptr) {
            ep.id.assign(id);
            CoTaskMemFree(id);
        }

        IPropertyStore* props = nullptr;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props != nullptr) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) &&
                pv.vt == VT_LPWSTR && pv.pwszVal != nullptr) {
                ep.name = wide_to_utf8(pv.pwszVal);
            }
            free_propvariant(pv);
            props->Release();
        }

        // Formato misto dichiarato dall'engine: canali e rate. Non e' ancora
        // una negoziazione, serve a dire in UI se il device e' duplex e a che
        // rate gira.
        IAudioClient* client = nullptr;
        if (SUCCEEDED(dev->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(&client))) &&
            client != nullptr) {
            WAVEFORMATEX* mix = nullptr;
            if (SUCCEEDED(client->GetMixFormat(&mix)) && mix != nullptr) {
                ep.channels = mix->nChannels;
                ep.rate = mix->nSamplesPerSec;
                CoTaskMemFree(mix);
            }
            client->Release();
        }
        ep.key = device_key(ep.name);
        dev->Release();

        if (ep.id.empty() || ep.name.empty()) continue;
        out.push_back(std::move(ep));
    }
    coll->Release();
    return true;
}

bool default_render_id(std::wstring& id, std::string& err) {
    id.clear();
    IMMDeviceEnumerator* enumr = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                                  IID_IMMDeviceEnumerator, reinterpret_cast<void**>(&enumr));
    if (FAILED(hr) || enumr == nullptr) {
        err = "WASAPI: enumeratore dei device non creato (" + hresult_text(hr) + ")";
        return false;
    }
    IMMDevice* dev = nullptr;
    hr = enumr->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
    enumr->Release();
    if (FAILED(hr) || dev == nullptr) {
        err = "nessun device audio di uscita predefinito (" + hresult_text(hr) + ")";
        return false;
    }
    LPWSTR raw = nullptr;
    if (SUCCEEDED(dev->GetId(&raw)) && raw != nullptr) {
        id.assign(raw);
        CoTaskMemFree(raw);
    }
    dev->Release();
    if (id.empty()) {
        err = "l'id del device predefinito non e' leggibile";
        return false;
    }
    return true;
}

std::string endpoint_list(const std::vector<EndpointRef>& eps) {
    std::string out;
    for (const auto& e : eps) {
        if (!out.empty()) out += ", ";
        out += "\"" + e.name + "\"";
    }
    if (out.empty()) out = "nessuno";
    return out;
}

// Sceglie l'endpoint di render: "default"/vuoto = quello di sistema, altrimenti
// nome esatto e poi sottostringa (case-insensitive), come CoreAudio.
bool resolve_render(const std::string& want, const std::vector<EndpointRef>& renders,
                    EndpointRef& out, std::string& err) {
    if (want.empty() || want == "default") {
        std::wstring id;
        if (!default_render_id(id, err)) return false;
        for (const auto& e : renders) {
            if (e.id == id) {
                out = e;
                return true;
            }
        }
        err = "il device predefinito non e' fra le uscite attive";
        return false;
    }

    const std::string needle = lower_ascii(want);
    const EndpointRef* partial = nullptr;
    for (const auto& e : renders) {
        if (e.name == want) {   // corrispondenza esatta: vince sempre
            out = e;
            return true;
        }
        if (partial == nullptr && lower_ascii(e.name).find(needle) != std::string::npos) {
            partial = &e;
        }
    }
    if (partial != nullptr) {
        out = *partial;
        return true;
    }
    err = "device \"" + want + "\" non trovato (disponibili: " + endpoint_list(renders) + ")";
    return false;
}

// L'endpoint di capture che appartiene allo stesso device fisico del render.
//
// WASAPI non lo dice: gli endpoint hanno una direzione sola e id distinti. Si
// prova, in ordine: stesso nome fisico ("XTONE" in "Speakers (XTONE)" e
// "Microphone (XTONE)"), stesso id a meno della direzione, e -- se c'e' un solo
// ingresso -- quello, che non puo' essere sbagliato.
bool capture_partner(const EndpointRef& render, const std::vector<EndpointRef>& captures,
                     EndpointRef& out, std::string& err) {
    if (captures.empty()) {
        err = "nessun ingresso audio attivo: \"" + render.name + "\" non puo' fare full-duplex";
        return false;
    }
    for (const auto& c : captures) {
        if (!render.key.empty() && c.key == render.key) {
            out = c;
            return true;
        }
    }
    const std::wstring want = normalized_id(render.id);
    for (const auto& c : captures) {
        if (normalized_id(c.id) == want) {
            out = c;
            return true;
        }
    }
    if (captures.size() == 1) {
        out = captures.front();
        return true;
    }
    err = "nessun ingresso che corrisponda a \"" + render.name +
          "\" (ingressi attivi: " + endpoint_list(captures) + ")";
    return false;
}

// ── formato ───────────────────────────────────────────────────────────────

struct FmtInfo {
    unsigned channels = 0;
    unsigned bytes_per_frame = 0;
    unsigned sample_bytes = 0;
    bool is_float = false;
    bool is_16 = false;
};

bool is_float_format(const WAVEFORMATEX* f) {
    if (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) return true;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f);
        // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT / _PCM: Data1 3 e 1. Confrontare
        // Data1 evita di includere ksmedia.h (e le sue GUID) per due costanti.
        return ext->SubFormat.Data1 == 3;
    }
    return false;
}

bool examine_format(const WAVEFORMATEX* f, const char* what, FmtInfo& info, std::string& err) {
    if (f == nullptr || f->nChannels == 0 || f->nBlockAlign == 0) {
        err = std::string(what) + ": formato del device non leggibile";
        return false;
    }
    info.channels = f->nChannels;
    info.bytes_per_frame = f->nBlockAlign;
    info.sample_bytes = f->wBitsPerSample / 8;
    info.is_float = is_float_format(f);
    info.is_16 = (!info.is_float && info.sample_bytes == 2);
    if (info.channels < 2) {
        err = std::string(what) + ": serve almeno 2 canali, il device ne offre " +
              std::to_string(info.channels);
        return false;
    }
    // 16 bit e float32 sono i formati che il mixer condiviso consegna; un
    // contenitore a 32 bit (anche con 24 bit validi, allineati a sinistra) si
    // legge come int32 senza conversioni. Il resto lo diciamo invece di
    // suonare rumore.
    if (info.is_float && info.sample_bytes != 4) {
        err = std::string(what) + ": float a " + std::to_string(f->wBitsPerSample) +
              " bit non supportato";
        return false;
    }
    if (!info.is_float && info.sample_bytes != 2 && info.sample_bytes != 4) {
        err = std::string(what) + ": " + std::to_string(f->wBitsPerSample) +
              " bit non supportati (servono 16, 24-in-32 o float32)";
        return false;
    }
    return true;
}

inline int32_t convert_sample(const BYTE* p, const FmtInfo& f) {
    if (f.is_16) {
        int16_t v = 0;
        std::memcpy(&v, p, sizeof(v));
        return static_cast<int32_t>(v) << 16;
    }
    if (f.is_float) {
        float v = 0.0f;
        std::memcpy(&v, p, sizeof(v));
        if (v > 1.0f) v = 1.0f;
        if (v < -1.0f) v = -1.0f;
        return static_cast<int32_t>(v * kFloatToInt);
    }
    int32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

inline void store_sample(BYTE* p, int32_t v, const FmtInfo& f) {
    if (f.is_16) {
        const auto s = static_cast<int16_t>(v >> 16);
        std::memcpy(p, &s, sizeof(s));
    } else if (f.is_float) {
        const float x = static_cast<float>(v) * kIntToFloat;
        std::memcpy(p, &x, sizeof(x));
    } else {
        std::memcpy(p, &v, sizeof(v));
    }
}

// Initialize in shared. Se il driver offre IAudioClient3 si chiede il periodo
// breve (64 frame, se concesso); altrimenti si usa il periodo dell'engine, che
// in shared e' tipicamente ~10 ms. Non e' un errore: e' la latenza che il
// shared mode da', e va dichiarata, non nascosta.
bool init_shared(IAudioClient* client, WAVEFORMATEX* fmt, unsigned want_period_frames,
                 unsigned periods, unsigned rate, const char* what, std::string& err) {
    const REFERENCE_TIME dur = static_cast<REFERENCE_TIME>(
        (static_cast<unsigned long long>(want_period_frames) *
         static_cast<unsigned long long>(periods) * 10000000ull) /
        static_cast<unsigned long long>(rate));

    HRESULT hr = E_FAIL;
#if defined(NAMZERO_HAVE_IAUDIOCLIENT3)
    IAudioClient3* c3 = nullptr;
    if (SUCCEEDED(client->QueryInterface(IID_IAudioClient3, reinterpret_cast<void**>(&c3))) &&
        c3 != nullptr) {
        UINT32 def_period = 0;
        UINT32 fund_period = 0;
        UINT32 min_period = 0;
        UINT32 max_period = 0;
        if (SUCCEEDED(c3->GetSharedModeEnginePeriod(fmt, &def_period, &fund_period,
                                                    &min_period, &max_period))) {
            UINT32 want = want_period_frames;
            if (want < min_period) want = min_period;
            if (want > max_period) want = max_period;
            hr = c3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, want, fmt,
                                                 nullptr);
        }
        c3->Release();
    }
#endif
    if (FAILED(hr)) {
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, dur,
                                0, fmt, nullptr);
    }
    if (FAILED(hr)) {
        err = std::string(what) + ": apertura shared non riuscita (" + hresult_text(hr) + ")";
        return false;
    }
    return true;
}

}  // namespace

// ── elenco device ─────────────────────────────────────────────────────────

std::string list_devices_json() {
    ComScope com;
    if (!com.ok()) return "[]";

    std::vector<EndpointRef> renders;
    std::vector<EndpointRef> captures;
    std::string err;
    if (!collect_endpoints(eRender, renders, err)) return "[]";
    if (!collect_endpoints(eCapture, captures, err)) return "[]";

    std::wstring def;
    std::string derr;
    const bool have_default = default_render_id(def, derr);

    std::string out = "[";
    for (const auto& r : renders) {
        EndpointRef cap;
        std::string cerr_;
        // Solo i device che possono fare duplex: gli altri non sono
        // selezionabili e mostrarli confonderebbe soltanto.
        if (!capture_partner(r, captures, cap, cerr_)) continue;
        if (out.size() > 1) out += ",";
        out += "{\"name\":\"" + json_escape(r.name) + "\",\"in\":" +
               std::to_string(cap.channels) + ",\"out\":" + std::to_string(r.channels) +
               ",\"rate\":" + std::to_string(r.rate) +
               ",\"default\":" + (have_default && r.id == def ? "true" : "false") + "}";
    }
    out += "]";
    return out;
}

// ── ciclo di vita ─────────────────────────────────────────────────────────

WasapiDuplex::~WasapiDuplex() { close(); }

void WasapiDuplex::clear() {
    running_.store(false, std::memory_order_release);
    primed_read_ = false;  // riapertura: il primo read riallinea di nuovo
    failed_.store(false, std::memory_order_release);
    void** handles[] = {&in_event_, &out_event_, &cap_event_, &render_event_, &ready_event_};
    for (void** h : handles) {
        if (*h != nullptr) {
            CloseHandle(static_cast<HANDLE>(*h));
            *h = nullptr;
        }
    }
    frames_seen_ = 0;   // il prossimo open riparte col warmup
    in_ring_.reset(0);
    out_ring_.reset(0);
}

void WasapiDuplex::close() {
    stopping_.store(true, std::memory_order_release);
    if (thread_.joinable()) {
        // Sveglia il thread: sta aspettando gli eventi del device, che potrebbero
        // non arrivare piu' (device sparito).
        if (cap_event_ != nullptr) SetEvent(static_cast<HANDLE>(cap_event_));
        if (render_event_ != nullptr) SetEvent(static_cast<HANDLE>(render_event_));
        thread_.join();
    }
    clear();
    stopping_.store(false, std::memory_order_release);
    rate_ = 0;
    period_frames_ = 0;
    periods_ = 0;
    buffer_frames_ = 0;
    init_error_.clear();
}

void WasapiDuplex::configure_offline(unsigned rate, unsigned period_frames, unsigned periods,
                                     unsigned input, unsigned output) {
    close();
    rate_ = rate;
    period_frames_ = period_frames;
    periods_ = periods;
    buffer_frames_ = period_frames * periods;
    input_ = clamp_audio_input(input);
    output_ = clamp_audio_output(output);
}

// ── apertura ──────────────────────────────────────────────────────────────

bool WasapiDuplex::open(const AudioConfig& cfg, std::string& err) {
    close();
    device_ = cfg.device;
    input_ = clamp_audio_input(cfg.input);
    output_ = clamp_audio_output(cfg.output);
    periods_ = clamp_audio_periods(cfg.periods);

    ComScope com;
    if (!com.ok()) {
        err = "WASAPI: COM non inizializzato (" + hresult_text(com.hr) + ")";
        return false;
    }

    std::vector<EndpointRef> renders;
    std::vector<EndpointRef> captures;
    if (!collect_endpoints(eRender, renders, err)) return false;
    if (!collect_endpoints(eCapture, captures, err)) return false;

    EndpointRef render;
    if (!resolve_render(cfg.device, renders, render, err)) return false;
    EndpointRef capture;
    if (!capture_partner(render, captures, capture, err)) return false;

    in_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);        // auto-reset
    out_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    cap_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    render_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ready_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (in_event_ == nullptr || out_event_ == nullptr || cap_event_ == nullptr ||
        render_event_ == nullptr || ready_event_ == nullptr) {
        err = "WASAPI: creazione degli eventi non riuscita (" + hresult_text(HRESULT_FROM_WIN32(GetLastError())) + ")";
        close();
        return false;
    }

    init_error_.clear();
    const unsigned want_rate = cfg.rate;
    const unsigned want_period = cfg.period_frames;
    thread_ = std::thread(&WasapiDuplex::run_device_thread, this, render.id, capture.id,
                          want_rate, want_period);

    // La stretta di mano: il thread apre i due client e negozia il formato,
    // poi segnala. 5 s sono abbondanti; un device che non risponde non deve
    // appendere l'avvio (in offline si resta vivi per la UI).
    const DWORD w = WaitForSingleObject(static_cast<HANDLE>(ready_event_), 5000);
    if (w != WAIT_OBJECT_0) {
        err = "WASAPI: il device non ha risposto all'avvio (timeout)";
        close();
        return false;
    }
    if (!init_error_.empty()) {
        err = init_error_;
        close();
        return false;
    }
    return true;
}

// ── thread del device ─────────────────────────────────────────────────────

void WasapiDuplex::run_device_thread(std::wstring render_id, std::wstring capture_id,
                                     unsigned want_rate, unsigned want_period_frames) {
    // Priorita' del thread del device. E' QUESTO thread che deve rispondere
    // all'evento del device entro la scadenza, non il thread applicativo: senza
    // priorita' alta, un DPC o un altro processo possono ritardarlo oltre il
    // periodo, l'anello di uscita si svuota e si sente un click. Su Windows non
    // servono privilegi (a differenza di SCHED_FIFO su Linux).
    //
    // main.cpp alza gia' il thread applicativo a TIME_CRITICAL, ma quello serve
    // per il DSP: il thread che parla col device e' un altro, e finora restava
    // a priorita' normale.
    if (!SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL)) {
        std::fprintf(stderr,
                     "audio: priorita' del thread WASAPI non alzata (codice %lu): "
                     "possibili click quando il sistema e' carico\n",
                     static_cast<unsigned long>(GetLastError()));
    }

    const auto finish_init = [this](const std::string& e) {
        if (!e.empty()) init_error_ = e;
        if (ready_event_ != nullptr) SetEvent(static_cast<HANDLE>(ready_event_));
    };

    ComScope com;
    if (!com.ok()) {
        finish_init("WASAPI: COM non inizializzato sul thread audio (" + hresult_text(com.hr) +
                    ")");
        return;
    }

    IMMDeviceEnumerator* enumr = nullptr;
    IMMDevice* rdev = nullptr;
    IMMDevice* cdev = nullptr;
    IAudioClient* rclient = nullptr;
    IAudioClient* cclient = nullptr;
    IAudioRenderClient* render = nullptr;
    IAudioCaptureClient* capture = nullptr;
    WAVEFORMATEX* rfmt = nullptr;
    WAVEFORMATEX* cfmt = nullptr;

    // Rilascio in ordine inverso: i servizi prima dei client, i client prima
    // dei device. Stop() su un client mai avviato ritorna un errore che qui
    // non interessa.
    const auto cleanup = [&]() {
        if (render != nullptr) { render->Release(); render = nullptr; }
        if (capture != nullptr) { capture->Release(); capture = nullptr; }
        if (rclient != nullptr) { rclient->Stop(); rclient->Release(); rclient = nullptr; }
        if (cclient != nullptr) { cclient->Stop(); cclient->Release(); cclient = nullptr; }
        if (rfmt != nullptr) { CoTaskMemFree(rfmt); rfmt = nullptr; }
        if (cfmt != nullptr) { CoTaskMemFree(cfmt); cfmt = nullptr; }
        if (rdev != nullptr) { rdev->Release(); rdev = nullptr; }
        if (cdev != nullptr) { cdev->Release(); cdev = nullptr; }
        if (enumr != nullptr) { enumr->Release(); enumr = nullptr; }
    };

    HRESULT hr = CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                                  IID_IMMDeviceEnumerator, reinterpret_cast<void**>(&enumr));
    if (FAILED(hr) || enumr == nullptr) {
        finish_init("WASAPI: enumeratore non creato sul thread audio (" + hresult_text(hr) + ")");
        cleanup();
        return;
    }
    if (FAILED(enumr->GetDevice(render_id.c_str(), &rdev)) || rdev == nullptr) {
        finish_init("WASAPI: il device di uscita e' sparito durante l'apertura");
        cleanup();
        return;
    }
    if (FAILED(enumr->GetDevice(capture_id.c_str(), &cdev)) || cdev == nullptr) {
        finish_init("WASAPI: il device di ingresso e' sparito durante l'apertura");
        cleanup();
        return;
    }
    if (FAILED(rdev->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(&rclient))) ||
        rclient == nullptr) {
        finish_init("WASAPI: IAudioClient di uscita non attivato");
        cleanup();
        return;
    }
    if (FAILED(cdev->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(&cclient))) ||
        cclient == nullptr) {
        finish_init("WASAPI: IAudioClient di ingresso non attivato");
        cleanup();
        return;
    }

    hr = rclient->GetMixFormat(&rfmt);
    if (FAILED(hr) || rfmt == nullptr) {
        finish_init("WASAPI: formato di uscita non leggibile (" + hresult_text(hr) + ")");
        cleanup();
        return;
    }
    hr = cclient->GetMixFormat(&cfmt);
    if (FAILED(hr) || cfmt == nullptr) {
        finish_init("WASAPI: formato di ingresso non leggibile (" + hresult_text(hr) + ")");
        cleanup();
        return;
    }

    FmtInfo rinfo;
    FmtInfo cinfo;
    std::string ferr;
    if (!examine_format(rfmt, "uscita", rinfo, ferr) ||
        !examine_format(cfmt, "ingresso", cinfo, ferr)) {
        finish_init("WASAPI: " + ferr);
        cleanup();
        return;
    }
    if (rfmt->nSamplesPerSec != cfmt->nSamplesPerSec) {
        finish_init("WASAPI: ingresso a " + std::to_string(cfmt->nSamplesPerSec) +
                    " Hz e uscita a " + std::to_string(rfmt->nSamplesPerSec) +
                    " Hz: senza ricampionare la catena non puo' fare duplex");
        cleanup();
        return;
    }

    rate_ = rfmt->nSamplesPerSec;
    if (rate_ != want_rate) {
        // Come ALSA con set_rate_near e come CoreAudio: si usa quello che il
        // device ha negoziato e la catena si prepara sul rate reale.
        std::fprintf(stderr, "audio: rate negoziato %u Hz (richiesti %u)\n", rate_, want_rate);
    }

    if (!init_shared(cclient, cfmt, want_period_frames, periods_, rate_, "ingresso", ferr) ||
        !init_shared(rclient, rfmt, want_period_frames, periods_, rate_, "uscita", ferr)) {
        finish_init("WASAPI: " + ferr);
        cleanup();
        return;
    }

    if (FAILED(cclient->SetEventHandle(static_cast<HANDLE>(cap_event_))) ||
        FAILED(rclient->SetEventHandle(static_cast<HANDLE>(render_event_)))) {
        finish_init("WASAPI: SetEventHandle non riuscita");
        cleanup();
        return;
    }
    if (FAILED(cclient->GetService(IID_IAudioCaptureClient,
                                   reinterpret_cast<void**>(&capture))) ||
        capture == nullptr) {
        finish_init("WASAPI: IAudioCaptureClient non disponibile");
        cleanup();
        return;
    }
    if (FAILED(rclient->GetService(IID_IAudioRenderClient,
                                   reinterpret_cast<void**>(&render))) ||
        render == nullptr) {
        finish_init("WASAPI: IAudioRenderClient non disponibile");
        cleanup();
        return;
    }

    UINT32 rbuf = 0;
    UINT32 cbuf = 0;
    if (FAILED(rclient->GetBufferSize(&rbuf)) || FAILED(cclient->GetBufferSize(&cbuf)) ||
        rbuf == 0 || cbuf == 0) {
        finish_init("WASAPI: dimensione del buffer del device non leggibile");
        cleanup();
        return;
    }

    // Il periodo del motore e' quello che il device consegna per volta; la
    // capacita' degli anelli resta periodi x periodo, come CoreAudio.
    period_frames_ = rbuf;
    buffer_frames_ = period_frames_ * periods_;
    const std::size_t ring_cap = static_cast<std::size_t>(period_frames_) * periods_;
    in_ring_.reset(ring_cap);
    out_ring_.reset(ring_cap);

    // Appoggio per la conversione: il massimo che una callback puo' consegnare
    // (non il periodo nominale), cosi' nessun pacchetto grande sfonda il
    // buffer. Si spezza comunque a blocchi di questa capienza.
    const unsigned chunk = std::max(rbuf, cbuf);
    std::vector<int32_t> scratch(static_cast<std::size_t>(chunk) * kChannels, 0);

    const auto warm_now = [this]() {
        return frames_seen_ < static_cast<unsigned long long>(rate_);
    };

    // Cattura: pacchetti dal device -> int32 negli anelli. Nessuna allocazione
    // (scratch e' preallocato) e nessun lock: si gira su questo thread.
    const auto drain_capture = [&]() -> bool {
        for (;;) {
            UINT32 packet = 0;
            const HRESULT g = capture->GetNextPacketSize(&packet);
            if (FAILED(g)) {
                failed_.store(true, std::memory_order_release);
                return false;
            }
            if (packet == 0) return true;

            BYTE* data = nullptr;
            UINT32 n = 0;
            DWORD flags = 0;
            UINT64 qpc = 0;
            const HRESULT b = capture->GetBuffer(&data, &n, &flags, nullptr, &qpc);
            if (b == AUDCLNT_S_BUFFER_EMPTY) return true;
            if (FAILED(b)) {
                failed_.store(true, std::memory_order_release);
                return false;
            }
            if (data != nullptr && n > 0) {
                const bool warm = warm_now();
                frames_seen_ += n;
                for (std::size_t off = 0; off < n; off += chunk) {
                    const std::size_t m = std::min<std::size_t>(chunk, n - off);
                    for (std::size_t i = 0; i < m; ++i) {
                        for (unsigned c = 0; c < kChannels; ++c) {
                            const unsigned sc = (c < cinfo.channels) ? c : cinfo.channels - 1;
                            const BYTE* src = data +
                                (off + i) * cinfo.bytes_per_frame + sc * cinfo.sample_bytes;
                            scratch[i * kChannels + c] = convert_sample(src, cinfo);
                        }
                    }
                    const std::size_t pushed = in_ring_.push(scratch.data(), m);
                    if (pushed < m && !warm) overruns_.fetch_add(1, std::memory_order_relaxed);
                    if (pushed > 0) SetEvent(static_cast<HANDLE>(in_event_));
                }
                // Un salto dichiarato dal device (USB staccato/riattaccato) e'
                // un buco vero, non un glitch dell'anello.
                if (!warm && (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0) {
                    overruns_.fetch_add(1, std::memory_order_relaxed);
                }
            }
            capture->ReleaseBuffer(n);
        }
    };

    // Uscita: int32 dagli anelli -> formato del device. Si riempie tutto lo
    // spazio disponibile; il silenzio riempie quel che il motore non ha ancora
    // prodotto (e si conta come underrun, tranne nel warmup).
    const auto drain_render = [&]() -> bool {
        UINT32 pad = 0;
        if (FAILED(rclient->GetCurrentPadding(&pad))) {
            failed_.store(true, std::memory_order_release);
            return false;
        }
        if (rbuf <= pad) return true;
        const UINT32 avail = rbuf - pad;
        BYTE* data = nullptr;
        const HRESULT b = render->GetBuffer(avail, &data);
        if (FAILED(b) || data == nullptr) {
            failed_.store(true, std::memory_order_release);
            return false;
        }
        const bool warm = warm_now();
        std::size_t total = 0;
        for (std::size_t off = 0; off < avail; off += chunk) {
            const std::size_t m = std::min<std::size_t>(chunk, avail - off);
            const std::size_t popped = out_ring_.pop(scratch.data(), m);
            total += popped;
            if (popped > 0) SetEvent(static_cast<HANDLE>(out_event_));
            for (std::size_t i = 0; i < m; ++i) {
                for (unsigned c = 0; c < rinfo.channels; ++c) {
                    const int32_t v = (i < popped && c < kChannels)
                                          ? scratch[i * kChannels + c]
                                          : 0;
                    BYTE* dst = data + (off + i) * rinfo.bytes_per_frame + c * rinfo.sample_bytes;
                    store_sample(dst, v, rinfo);
                }
            }
        }
        if (total < avail && !warm) underruns_.fetch_add(1, std::memory_order_relaxed);
        render->ReleaseBuffer(avail, 0);
        return true;
    };

    if (FAILED(cclient->Start())) {
        finish_init("WASAPI: avvio dello stream di ingresso non riuscito");
        cleanup();
        return;
    }
    if (FAILED(rclient->Start())) {
        finish_init("WASAPI: avvio dello stream di uscita non riuscito");
        cleanup();
        return;
    }

    running_.store(true, std::memory_order_release);
    finish_init("");

    // Un solo thread per entrambi i versi: i due IAudioClient vivono qui.
    int idle = 0;
    while (!stopping_.load(std::memory_order_acquire)) {
        HANDLE ev[2] = {static_cast<HANDLE>(cap_event_), static_cast<HANDLE>(render_event_)};
        const DWORD w = WaitForMultipleObjects(2, ev, FALSE, 200);
        if (w == WAIT_TIMEOUT) {
            // 4 s senza un evento dal device: e' fermo davvero (USB tolta,
            // sospensione). Si dice al motore di riaprire.
            if (++idle >= 20) {
                failed_.store(true, std::memory_order_release);
                break;
            }
            continue;
        }
        if (w == WAIT_FAILED) {
            failed_.store(true, std::memory_order_release);
            break;
        }
        idle = 0;
        // Si drenano sempre entrambi: un evento perso non deve far riempire o
        // svuotare un anello in silenzio.
        if (!drain_capture()) break;
        if (!drain_render()) break;
    }

    cleanup();
    running_.store(false, std::memory_order_release);
    if (failed_.load(std::memory_order_acquire)) {
        std::fprintf(stderr, "audio: il device WASAPI ha smesso di consegnare\n");
    }
}

// ── I/O dal thread del motore ─────────────────────────────────────────────

long WasapiDuplex::read_i32(int32_t* dst, std::size_t frames) {
    if (!online()) return -EIO;
    if (frames == 0) return 0;
    if (frames > static_cast<std::size_t>(buffer_frames_)) return -EINVAL;

    // Riallineamento (vedi CoreAudio, stessa ragione): con WASAPI il periodo
    // e' grande - qui 1056 frame, 22 ms - e bastano pochi stalli perche'
    // l'accumulo diventi un ritardo permanente di centinaia di millisecondi.
    // Al PRIMO read si scarta sempre l'eccedenza oltre un periodo: e' il
    // tempo speso fra l'apertura del device e l'inizio del loop (MIDI, socket,
    // LED, stampe) durante il quale il device ha gia' riempito l'anello. Non
    // c'e' audio da preservare, quindi non si sente niente.
    // Dopo, si scarta solo se l'accumulo supera due periodi: un click raro e'
    // meglio di un ritardo che cresce, ma non lo si fa per un blocco di
    // scarto fisiologico.
    const std::size_t accumulo = in_ring_.used();
    const bool primo = !primed_read_;
    primed_read_ = true;
    if (primo || accumulo > 2 * frames) {
        if (accumulo > frames) in_ring_.discard(accumulo - frames);
        if (!primo) overruns_.fetch_add(1, std::memory_order_relaxed);
    }

    std::size_t done = 0;
    int idle = 0;
    while (done < frames) {
        done += in_ring_.pop(dst + done * kChannels, frames - done);
        if (done >= frames) break;
        if (!online() || failed_.load(std::memory_order_acquire)) return -EIO;
        const DWORD w = WaitForSingleObject(static_cast<HANDLE>(in_event_),
                                            static_cast<DWORD>(kWaitMs));
        if (w == WAIT_OBJECT_0) {
            idle = 0;
            continue;
        }
        if (w == WAIT_TIMEOUT) {
            // Due secondi senza un blocco dal device: e' sparito o e' stato
            // fermato. Il motore deve uscire e riaprire, non restare appeso.
            if (++idle >= 20) return -EIO;
            continue;
        }
        return -EIO;
    }
    return static_cast<long>(frames);
}

long WasapiDuplex::write_i32(const int32_t* src, std::size_t frames) {
    if (!online()) return -EIO;
    if (frames == 0) return 0;
    if (frames > static_cast<std::size_t>(buffer_frames_)) return -EINVAL;

    std::size_t done = 0;
    int idle = 0;
    while (done < frames) {
        done += out_ring_.push(src + done * kChannels, frames - done);
        if (done >= frames) break;
        if (!online() || failed_.load(std::memory_order_acquire)) return -EIO;
        const DWORD w = WaitForSingleObject(static_cast<HANDLE>(out_event_),
                                            static_cast<DWORD>(kWaitMs));
        if (w == WAIT_OBJECT_0) {
            idle = 0;
            continue;
        }
        if (w == WAIT_TIMEOUT) {
            if (++idle >= 20) return -EIO;
            continue;
        }
        return -EIO;
    }
    return static_cast<long>(frames);
}

bool WasapiDuplex::recover(int, bool) {
    // Su WASAPI un errore di I/O significa device invalidato: non c'e' un
    // "prepare" che lo riprenda come in ALSA. Si dice di no, cosi' main.cpp
    // esce dal loop e riapre (stesso percorso di un device perso in CoreAudio).
    return false;
}

bool WasapiDuplex::prime_playback(std::size_t frames) {
    if (!online() || frames == 0) return false;
    // Riempie di silenzio lo spazio disponibile: il device parte con l'anello
    // gia' pieno invece che vuoto, evitando il buco iniziale.
    const std::size_t n = std::min(frames, out_ring_.free_frames());
    std::vector<int32_t> silence(n * kChannels, 0);
    const std::size_t pushed = out_ring_.push(silence.data(), n);
    return pushed == n;
}

}  // namespace namzero
