// wasapi_probe — POC-1 di WIN_PLAN.md §4: WASAPI regge il caso d'uso?
//
// Programma standalone, fuori da src/ e senza dipendenze dal motore: serve a
// comprare informazione, non a essere spedito. Risponde, con numeri scritti e
// non a orecchio, alle domande del piano:
//
//   1. l'interfaccia appare come endpoint duplex? quali canali e rate dichiara?
//   2. in shared mode quanti frame per callback consegna, e con che jitter?
//   3. in exclusive mode a 48 kHz / 64 frame il device si apre?
//   4. quanto e' il round-trip misurato (serve un cavo jack out -> in)?
//
// Compilazione (mingw, come in docker):
//   x86_64-w64-mingw32-g++ -std=c++17 -O2 -static poc/wasapi_probe.cpp
//       -o wasapi_probe.exe -luuid -lole32 -loleaut32 -lmmdevapi
// oppure, con MSVC: cl /std:c++17 /O2 poc\wasapi_probe.cpp ole32.lib uuid.lib
//                   oleaut32.lib mmdevapi.lib
//
// Uso:
//   wasapi_probe                  # elenco + 10 s di misura shared
//   wasapi_probe --seconds 60     # la misura vera e propria (60 s)
//   wasapi_probe --exclusive      # prova anche 48 kHz / 64 frame in exclusive
//   wasapi_probe --loopback       # misura il round-trip su un cavo out->in
//
// Nessuna dipendenza dal motore e nessuna scrittura: stampa su stdout, cosi'
// i numeri si incollano in poc/README.md con data e macchina.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <initguid.h>
#include <mmdeviceapi.h>   // porta PROPERTYKEY (via propsys) e IMMDeviceEnumerator
#include <mmreg.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>   // PKEY_Device_FriendlyName
#include <oleauto.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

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
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
        if (!text.empty()) out += " (" + text + ")";
    }
    if (msg != nullptr) LocalFree(msg);
    return out;
}

std::string format_text(const WAVEFORMATEX* f) {
    if (f == nullptr) return "?";
    bool is_float = f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        is_float = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f)->SubFormat.Data1 == 3;
    }
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s %u bit, %u ch, %lu Hz, block %u",
                  is_float ? "float" : "int", f->wBitsPerSample, f->nChannels,
                  static_cast<unsigned long>(f->nSamplesPerSec), f->nBlockAlign);
    return buf;
}

double qpc_ms(LONGLONG a, LONGLONG b) {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    return static_cast<double>(b - a) * 1000.0 / static_cast<double>(freq.QuadPart);
}

LONGLONG qpc_now() {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

struct Endpoint {
    std::string name;
    std::wstring id;
    std::string format;
    unsigned channels = 0;
    unsigned rate = 0;
};

void release_prop(PROPVARIANT& pv) {
    if (pv.vt == VT_LPWSTR && pv.pwszVal != nullptr) CoTaskMemFree(pv.pwszVal);
    else if (pv.vt == VT_BSTR && pv.bstrVal != nullptr) SysFreeString(pv.bstrVal);
    pv.vt = VT_EMPTY;
}

bool enumerate(IMMDeviceEnumerator* enumr, EDataFlow flow, std::vector<Endpoint>& out) {
    out.clear();
    IMMDeviceCollection* coll = nullptr;
    if (FAILED(enumr->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &coll)) || !coll) return false;
    UINT count = 0;
    coll->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(coll->Item(i, &dev)) || dev == nullptr) continue;
        Endpoint ep;
        LPWSTR id = nullptr;
        if (SUCCEEDED(dev->GetId(&id)) && id != nullptr) {
            ep.id.assign(id);
            CoTaskMemFree(id);
        }
        IPropertyStore* props = nullptr;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) &&
                pv.vt == VT_LPWSTR && pv.pwszVal != nullptr) {
                ep.name = wide_to_utf8(pv.pwszVal);
            }
            release_prop(pv);
            props->Release();
        }
        IAudioClient* client = nullptr;
        if (SUCCEEDED(dev->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(&client))) &&
            client) {
            WAVEFORMATEX* mix = nullptr;
            if (SUCCEEDED(client->GetMixFormat(&mix)) && mix) {
                ep.format = format_text(mix);
                ep.channels = mix->nChannels;
                ep.rate = mix->nSamplesPerSec;
                CoTaskMemFree(mix);
            }
            client->Release();
        }
        dev->Release();
        out.push_back(std::move(ep));
    }
    coll->Release();
    return true;
}

void print_endpoints(const char* label, const std::vector<Endpoint>& eps) {
    std::printf("%s: %zu endpoint(s)\n", label, eps.size());
    for (std::size_t i = 0; i < eps.size(); ++i) {
        std::printf("  [%zu] \"%s\"  %s\n", i, eps[i].name.c_str(), eps[i].format.c_str());
    }
}

// Apre il device predefinito per una direzione e ne ritorna il client gia'
// pronto per Initialize (formato misto).
IAudioClient* default_client(IMMDeviceEnumerator* enumr, EDataFlow flow, WAVEFORMATEX** fmt,
                             IMMDevice** keep, std::string& err) {
    HRESULT hr = enumr->GetDefaultAudioEndpoint(flow, eConsole, keep);
    if (FAILED(hr) || *keep == nullptr) {
        err = std::string("device predefinito ") + (flow == eRender ? "render" : "capture") +
              ": " + hresult_text(hr);
        return nullptr;
    }
    IAudioClient* client = nullptr;
    hr = (*keep)->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr,
                           reinterpret_cast<void**>(&client));
    if (FAILED(hr) || client == nullptr) {
        err = "IAudioClient: " + hresult_text(hr);
        return nullptr;
    }
    hr = client->GetMixFormat(fmt);
    if (FAILED(hr) || *fmt == nullptr) {
        err = "GetMixFormat: " + hresult_text(hr);
        client->Release();
        return nullptr;
    }
    return client;
}

struct Result {
    bool open_ok = false;
    double callback_p50_ms = 0.0;
    double callback_p99_ms = 0.0;
    double glitch_per_min = 0.0;
    long frames_per_callback = 0;
};

// Misura in shared (o exclusive) per `seconds` secondi, event-driven come nel
// motore: due eventi, due client, e si contano gli intervalli fra le callback
// di render e i buchi dichiarati dalla cattura.
Result measure(IMMDeviceEnumerator* enumr, int seconds, bool exclusive,
               bool loopback, bool verbose) {
    Result r;
    WAVEFORMATEX* rfmt = nullptr;
    WAVEFORMATEX* cfmt = nullptr;
    IMMDevice* rdev = nullptr;
    IMMDevice* cdev = nullptr;
    IAudioClient* rc = nullptr;
    IAudioClient* cc = nullptr;
    IAudioRenderClient* render = nullptr;
    IAudioCaptureClient* capture = nullptr;
    HANDLE rev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE cev = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    std::string err;
    rc = default_client(enumr, eRender, &rfmt, &rdev, err);
    if (rc == nullptr) {
        std::printf("open_ok=0  (%s)\n", err.c_str());
        if (rev) CloseHandle(rev);
        if (cev) CloseHandle(cev);
        return r;
    }
    cc = default_client(enumr, eCapture, &cfmt, &cdev, err);
    if (cc == nullptr) {
        std::printf("open_ok=0  (%s)\n", err.c_str());
        rc->Release();
        CoTaskMemFree(rfmt);
        if (rdev) rdev->Release();
        if (rev) CloseHandle(rev);
        if (cev) CloseHandle(cev);
        return r;
    }

    HRESULT hr;
    if (exclusive) {
        // 48 kHz / 64 frame: il caso che decide se l'exclusive e' un'opzione.
        // Serve float32 packed, che il driver deve accettare in esclusiva.
        WAVEFORMATEXTENSIBLE want{};
        want.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        want.Format.nChannels = 2;
        want.Format.nSamplesPerSec = 48000;
        want.Format.wBitsPerSample = 32;
        want.Format.nBlockAlign = static_cast<WORD>(2 * 4);
        want.Format.nAvgBytesPerSec = 48000 * 2 * 4;
        want.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        want.Samples.wValidBitsPerSample = 32;
        want.dwChannelMask = 3;
        want.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
        // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT: dichiarata qui per non tirare
        // dentro ksmedia.h per una GUID sola.
        want.SubFormat.Data1 = 3;
        want.SubFormat.Data2 = 0x0000;
        want.SubFormat.Data3 = 0x0010;
        want.SubFormat.Data4[0] = 0x80;
        want.SubFormat.Data4[1] = 0x00;
        want.SubFormat.Data4[2] = 0x00;
        want.SubFormat.Data4[3] = 0xaa;
        want.SubFormat.Data4[4] = 0x00;
        want.SubFormat.Data4[5] = 0x38;
        want.SubFormat.Data4[6] = 0x9b;
        want.SubFormat.Data4[7] = 0x71;
        const REFERENCE_TIME hns = 64 * 10000000LL / 48000;
        hr = rc->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                            hns, hns, reinterpret_cast<WAVEFORMATEX*>(&want), nullptr);
        if (FAILED(hr)) {
            std::printf("exclusive_open_ok=0  (%s)\n", hresult_text(hr).c_str());
            rc->Release();
            cc->Release();
            CoTaskMemFree(rfmt);
            CoTaskMemFree(cfmt);
            if (rdev) rdev->Release();
            if (cdev) cdev->Release();
            if (rev) CloseHandle(rev);
            if (cev) CloseHandle(cev);
            return r;
        }
        hr = cc->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                            hns, hns, reinterpret_cast<WAVEFORMATEX*>(&want), nullptr);
        if (FAILED(hr)) {
            std::printf("exclusive_capture_ok=0  (%s)\n", hresult_text(hr).c_str());
            rc->Release();
            cc->Release();
            CoTaskMemFree(rfmt);
            CoTaskMemFree(cfmt);
            if (rdev) rdev->Release();
            if (cdev) cdev->Release();
            if (rev) CloseHandle(rev);
            if (cev) CloseHandle(cev);
            return r;
        }
        std::printf("exclusive_open_ok=1  (48000 Hz, 64 frame, float32 stereo)\n");
    } else {
        // Shared a 10 ms: e' il default dell'engine e il caso che l'MVP usa.
        const REFERENCE_TIME hns = 10 * 10000;
        hr = rc->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, hns, 0,
                            rfmt, nullptr);
        if (FAILED(hr)) {
            std::printf("open_ok=0  (render: %s)\n", hresult_text(hr).c_str());
            rc->Release();
            cc->Release();
            CoTaskMemFree(rfmt);
            CoTaskMemFree(cfmt);
            if (rdev) rdev->Release();
            if (cdev) cdev->Release();
            if (rev) CloseHandle(rev);
            if (cev) CloseHandle(cev);
            return r;
        }
        hr = cc->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, hns, 0,
                            cfmt, nullptr);
        if (FAILED(hr)) {
            std::printf("open_ok=0  (capture: %s)\n", hresult_text(hr).c_str());
            rc->Release();
            cc->Release();
            CoTaskMemFree(rfmt);
            CoTaskMemFree(cfmt);
            if (rdev) rdev->Release();
            if (cdev) cdev->Release();
            if (rev) CloseHandle(rev);
            if (cev) CloseHandle(cev);
            return r;
        }
    }

    UINT32 rbuf = 0;
    UINT32 cbuf = 0;
    if (FAILED(rc->GetBufferSize(&rbuf)) || FAILED(cc->GetBufferSize(&cbuf))) {
        std::printf("open_ok=0  (GetBufferSize)\n");
        rc->Release();
        cc->Release();
        CoTaskMemFree(rfmt);
        CoTaskMemFree(cfmt);
        if (rdev) rdev->Release();
        if (cdev) cdev->Release();
        if (rev) CloseHandle(rev);
        if (cev) CloseHandle(cev);
        return r;
    }
    r.frames_per_callback = static_cast<long>(rbuf);

    if (FAILED(rc->SetEventHandle(rev)) || FAILED(cc->SetEventHandle(cev)) ||
        FAILED(rc->GetService(IID_IAudioRenderClient, reinterpret_cast<void**>(&render))) ||
        FAILED(cc->GetService(IID_IAudioCaptureClient, reinterpret_cast<void**>(&capture)))) {
        std::printf("open_ok=0  (eventi/servizi)\n");
        rc->Release();
        cc->Release();
        CoTaskMemFree(rfmt);
        CoTaskMemFree(cfmt);
        if (rdev) rdev->Release();
        if (cdev) cdev->Release();
        if (rev) CloseHandle(rev);
        if (cev) CloseHandle(cev);
        return r;
    }

    if (FAILED(cc->Start()) || FAILED(rc->Start())) {
        std::printf("open_ok=0  (Start)\n");
        rc->Release();
        cc->Release();
        CoTaskMemFree(rfmt);
        CoTaskMemFree(cfmt);
        if (rdev) rdev->Release();
        if (cdev) cdev->Release();
        if (rev) CloseHandle(rev);
        if (cev) CloseHandle(cev);
        return r;
    }

    r.open_ok = true;
    std::printf("open_ok=1  buffer render %u frame, buffer capture %u frame (%.2f ms a 48 kHz)\n",
                rbuf, cbuf, static_cast<double>(rbuf) * 1000.0 / 48000.0);

    std::vector<double> intervals;
    intervals.reserve(static_cast<std::size_t>(seconds) * 200);
    long glitches = 0;
    long callbacks = 0;
    LONGLONG start = qpc_now();
    LONGLONG last_render = 0;
    double roundtrip_ms = -1.0;
    bool impulse_sent = false;
    LONGLONG impulse_at = 0;
    int impulse_period = 0;

    while (qpc_ms(start, qpc_now()) < static_cast<double>(seconds) * 1000.0) {
        HANDLE evs[2] = {rev, cev};
        const DWORD w = WaitForMultipleObjects(2, evs, FALSE, 500);
        const LONGLONG now = qpc_now();
        if (w == WAIT_TIMEOUT) {
            ++glitches;   // nessun evento per 500 ms: device fermo o buffer perso
            continue;
        }
        if (w == WAIT_FAILED) break;

        if (w == WAIT_OBJECT_0) {
            ++callbacks;
            if (last_render != 0) intervals.push_back(qpc_ms(last_render, now));
            last_render = now;

            UINT32 pad = 0;
            if (SUCCEEDED(rc->GetCurrentPadding(&pad)) && rbuf > pad) {
                const UINT32 avail = rbuf - pad;
                BYTE* data = nullptr;
                if (SUCCEEDED(render->GetBuffer(avail, &data)) && data != nullptr) {
                    // Silenzio, tranne un impulso ogni secondo se si misura il
                    // round-trip su un cavo out -> in.
                    std::memset(data, 0, static_cast<std::size_t>(avail) * rfmt->nBlockAlign);
                    if (loopback && !impulse_sent && impulse_period >= 0 && callbacks % 2 == 0) {
                        if (rfmt->wBitsPerSample == 32) {
                            reinterpret_cast<float*>(data)[0] = 0.9f;
                        } else {
                            auto* s = reinterpret_cast<int16_t*>(data);
                            s[0] = 30000;
                        }
                        impulse_sent = true;
                        impulse_at = now;
                        impulse_period = 0;
                    }
                    render->ReleaseBuffer(avail, 0);
                }
            }
        } else {
            UINT32 packet = 0;
            while (SUCCEEDED(capture->GetNextPacketSize(&packet)) && packet > 0) {
                BYTE* data = nullptr;
                UINT32 n = 0;
                DWORD flags = 0;
                if (FAILED(capture->GetBuffer(&data, &n, &flags, nullptr, nullptr))) break;
                if ((flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) != 0) ++glitches;
                if (loopback && impulse_sent && data != nullptr) {
                    // Soglia semplice: il primo campione oltre 1/8 di fondo
                    // scala dopo l'impulso e' il ritorno.
                    bool found = false;
                    for (UINT32 i = 0; i < n && !found; ++i) {
                        float v = 0.0f;
                        if (cfmt->wBitsPerSample == 32) {
                            v = std::fabs(reinterpret_cast<const float*>(data)[i]);
                        } else {
                            v = std::fabs(static_cast<float>(
                                reinterpret_cast<const int16_t*>(data)[i]) / 32768.0f);
                        }
                        if (v > 0.125f) found = true;
                    }
                    if (found) {
                        roundtrip_ms = qpc_ms(impulse_at, now);
                        std::printf("roundtrip_ms=%.2f  (misurato su cavo out->in)\n",
                                    roundtrip_ms);
                        impulse_sent = false;
                        ++impulse_period;
                        if (impulse_period > 3) impulse_period = 3;   // stop dopo 3
                        if (impulse_period >= 3) impulse_period = -1;
                    }
                }
                capture->ReleaseBuffer(n);
            }
        }
        if (verbose && callbacks % 500 == 0) {
            std::printf("  ... %ld callback, %.1f s\n", callbacks,
                        qpc_ms(start, qpc_now()) / 1000.0);
        }
    }

    cc->Stop();
    rc->Stop();
    render->Release();
    capture->Release();
    rc->Release();
    cc->Release();
    CoTaskMemFree(rfmt);
    CoTaskMemFree(cfmt);
    if (rdev) rdev->Release();
    if (cdev) cdev->Release();
    CloseHandle(rev);
    CloseHandle(cev);

    if (!intervals.empty()) {
        std::sort(intervals.begin(), intervals.end());
        const auto at = [&](double q) {
            const std::size_t i = static_cast<std::size_t>(q * static_cast<double>(intervals.size() - 1));
            return intervals[i];
        };
        r.callback_p50_ms = at(0.50);
        r.callback_p99_ms = at(0.99);
    }
    r.glitch_per_min = static_cast<double>(glitches) * 60000.0 /
                       std::max(1.0, qpc_ms(start, qpc_now()));
    return r;
}

}  // namespace

int main(int argc, char** argv) {
    int seconds = 10;
    bool exclusive = false;
    bool loopback = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            seconds = std::atoi(argv[++i]);
            if (seconds <= 0) seconds = 10;
        } else if (std::strcmp(argv[i], "--exclusive") == 0) {
            exclusive = true;
        } else if (std::strcmp(argv[i], "--loopback") == 0) {
            loopback = true;
        } else if (std::strcmp(argv[i], "-h") == 0 || std::strcmp(argv[i], "--help") == 0) {
            std::printf("uso: wasapi_probe [--seconds N] [--exclusive] [--loopback]\n");
            return 0;
        }
    }

    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        std::printf("CoInitializeEx: %s\n", hresult_text(hr).c_str());
        return 1;
    }

    IMMDeviceEnumerator* enumr = nullptr;
    const HRESULT ch = CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL,
                                        IID_IMMDeviceEnumerator,
                                        reinterpret_cast<void**>(&enumr));
    if (FAILED(ch) || enumr == nullptr) {
        std::printf("CoCreateInstance(MMDeviceEnumerator): %s\n", hresult_text(ch).c_str());
        CoUninitialize();
        return 1;
    }

    std::printf("CoInitializeEx: OK\n");
    std::vector<Endpoint> renders;
    std::vector<Endpoint> captures;
    enumerate(enumr, eRender, renders);
    enumerate(enumr, eCapture, captures);
    print_endpoints("render", renders);
    print_endpoints("capture", captures);

    IMMDevice* def = nullptr;
    const HRESULT dh = enumr->GetDefaultAudioEndpoint(eRender, eConsole, &def);
    std::printf("default render endpoint: %s\n",
                FAILED(dh) ? hresult_text(dh).c_str() : "OK");
    if (def != nullptr) def->Release();

    std::printf("-- misura %s, %d s\n", exclusive ? "exclusive 48k/64" : "shared 10 ms", seconds);
    const Result r = measure(enumr, seconds, exclusive, loopback, true);
    std::printf("callback_p50_ms=%.3f\n", r.callback_p50_ms);
    std::printf("callback_p99_ms=%.3f\n", r.callback_p99_ms);
    std::printf("glitch_per_min=%.2f\n", r.glitch_per_min);
    std::printf("frames_per_callback=%ld\n", r.frames_per_callback);
    if (!loopback) std::printf("roundtrip_ms=n/d  (serve --loopback e un cavo jack)\n");

    enumr->Release();
    CoUninitialize();
    return r.open_ok ? 0 : 2;
}
