#include "audioinfo.h"

#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <MinHook.h>

#include <atomic>
#include <string>

#include "log.h"

namespace audioinfo {
namespace {

// Step two: what the game asks for, rather than what Windows offers.
//
// Step one is closed with a negative. A session that crackled and one that did
// not reported the same endpoint, the same id, the same mix format and the same
// periods -- identical in every column, 2026-08-27 against 2026-08-30. So
// nothing in front of the game distinguishes the two, and whatever is settled
// once at startup is settled inside it.
//
// `IAudioClient::Initialize` is where that happens: it carries the share mode,
// the buffer duration the caller wants and the format it wants it in, and
// `GetBufferSize` reports what was actually granted. Asking the client for that
// from inside the detour, right after the call succeeds, means one hook instead
// of two and no chance of pairing the wrong request with the wrong answer.
//
// Slot 3 of the interface, hooked on the vtable of a client we activate
// ourselves. Every IAudioClient from the same implementation shares it, so the
// game's own client comes through here too -- the same trick comprobe used on
// INetworkListManager, and the reason this needs no signature and no offset.
using InitializeFn = HRESULT(STDMETHODCALLTYPE*)(IAudioClient*, AUDCLNT_SHAREMODE, DWORD,
                                                 REFERENCE_TIME, REFERENCE_TIME,
                                                 const WAVEFORMATEX*, LPCGUID);
InitializeFn g_initialize = nullptr;

// Bounded. The game initialises a handful of clients; a log line for each is a
// record, a log line for every retry in a loop is noise.
constexpr unsigned kMaxInitialiseLines = 12;
std::atomic<unsigned> g_initialise_lines{0};

const char* sample_kind(const WAVEFORMATEX* format);
double to_ms(REFERENCE_TIME time);

HRESULT STDMETHODCALLTYPE initialize_detour(IAudioClient* self, AUDCLNT_SHAREMODE mode,
                                            DWORD flags, REFERENCE_TIME buffer,
                                            REFERENCE_TIME periodicity,
                                            const WAVEFORMATEX* format, LPCGUID session) {
    const HRESULT hr = g_initialize(self, mode, flags, buffer, periodicity, format, session);

    if (g_initialise_lines.fetch_add(1, std::memory_order_relaxed) < kMaxInitialiseLines) {
        logger::info("audio: Initialize {}, flags 0x{:08X}, buffer {:.2f} ms, periodicity {:.2f} ms",
                     mode == AUDCLNT_SHAREMODE_EXCLUSIVE ? "exclusive" : "shared",
                     static_cast<unsigned>(flags), to_ms(buffer), to_ms(periodicity));
        if (format != nullptr) {
            logger::info("audio:   asked for {} Hz, {} channel(s), {} bit, {}",
                         format->nSamplesPerSec, format->nChannels, format->wBitsPerSample,
                         sample_kind(format));
        }
        if (SUCCEEDED(hr)) {
            UINT32 frames = 0;
            if (SUCCEEDED(self->GetBufferSize(&frames)) && format != nullptr &&
                format->nSamplesPerSec != 0) {
                logger::info("audio:   granted {} frames ({:.2f} ms)", frames,
                             1000.0 * static_cast<double>(frames) /
                                 static_cast<double>(format->nSamplesPerSec));
            } else {
                logger::info("audio:   granted {} frames", frames);
            }
        } else {
            logger::info("audio:   refused, hr 0x{:08X}", static_cast<unsigned>(hr));
        }
    }
    return hr;
}

// Hooked from a client of our own, which is never initialised -- so nothing
// below is our own noise.
void hook_initialize(IAudioClient* client) {
    if (g_initialize != nullptr || client == nullptr) {
        return;
    }
    auto** vtable = *reinterpret_cast<void***>(client);
    void* target = vtable[3];
    if (MH_CreateHook(target, reinterpret_cast<void*>(&initialize_detour),
                      reinterpret_cast<void**>(&g_initialize)) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        logger::info("audio:   IAudioClient::Initialize could not be hooked");
        g_initialize = nullptr;
        return;
    }
    logger::info("audio:   watching IAudioClient::Initialize for what the game asks for");
}

// The device's display name, declared here rather than included.
//
// `functiondiscoverykeys_devpkey.h` collides with this project's include order
// and redefines DEFINE_PROPERTYKEY when it is pulled in after the rest. One
// property is wanted from it, and one property is a GUID and an index.
const PROPERTYKEY kFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

// A hundred-nanosecond count, which is what WASAPI speaks, in milliseconds.
double to_ms(REFERENCE_TIME time) { return static_cast<double>(time) / 10000.0; }

std::string narrow(const wchar_t* text) {
    if (text == nullptr) {
        return "<none>";
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return "<none>";
    }
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

// Float or integer samples, and how wide. The tag alone is not enough: modern
// endpoints report WAVE_FORMAT_EXTENSIBLE and put the real answer in a GUID.
const char* sample_kind(const WAVEFORMATEX* format) {
    if (format == nullptr) {
        return "?";
    }
    if (format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        return "float";
    }
    if (format->wFormatTag == WAVE_FORMAT_PCM) {
        return "pcm";
    }
    if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        format->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const auto* extensible = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(format);
        if (IsEqualGUID(extensible->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
            return "float (extensible)";
        }
        if (IsEqualGUID(extensible->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
            return "pcm (extensible)";
        }
        return "? (extensible)";
    }
    return "?";
}

std::string friendly_name(IMMDevice* device) {
    IPropertyStore* properties = nullptr;
    if (FAILED(device->OpenPropertyStore(STGM_READ, &properties)) || properties == nullptr) {
        return "<unnamed>";
    }
    PROPVARIANT value;
    PropVariantInit(&value);
    std::string name = "<unnamed>";
    if (SUCCEEDED(properties->GetValue(kFriendlyName, &value)) &&
        value.vt == VT_LPWSTR) {
        name = narrow(value.pwszVal);
    }
    PropVariantClear(&value);
    properties->Release();
    return name;
}

// The default endpoint, in full. This is the line that two sessions get compared
// on, so it carries everything that is negotiated rather than chosen.
void report_default(IMMDeviceEnumerator* enumerator) {
    IMMDevice* device = nullptr;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) ||
        device == nullptr) {
        logger::info("audio: no default render endpoint");
        return;
    }

    LPWSTR id = nullptr;
    device->GetId(&id);
    logger::info("audio: default endpoint \"{}\"", friendly_name(device));
    logger::info("audio:   id {}", narrow(id));
    if (id != nullptr) {
        CoTaskMemFree(id);
    }

    IAudioClient* client = nullptr;
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(&client))) ||
        client == nullptr) {
        logger::info("audio:   the endpoint could not be activated");
        device->Release();
        return;
    }

    WAVEFORMATEX* mix = nullptr;
    if (SUCCEEDED(client->GetMixFormat(&mix)) && mix != nullptr) {
        logger::info("audio:   mix {} Hz, {} channel(s), {} bit, {}", mix->nSamplesPerSec,
                     mix->nChannels, mix->wBitsPerSample, sample_kind(mix));
        CoTaskMemFree(mix);
    } else {
        logger::info("audio:   the mix format could not be read");
    }

    // The two periods are the interesting pair. A run that crackles and one that
    // does not should agree here; if they do not, the buffer is the answer and
    // the fix is to ask for a longer one before the game asks for a short one.
    REFERENCE_TIME default_period = 0;
    REFERENCE_TIME minimum_period = 0;
    if (SUCCEEDED(client->GetDevicePeriod(&default_period, &minimum_period))) {
        logger::info("audio:   period {:.2f} ms default, {:.2f} ms minimum", to_ms(default_period),
                     to_ms(minimum_period));
    } else {
        logger::info("audio:   the device period could not be read");
    }

    hook_initialize(client);

    client->Release();
    device->Release();
}

// And everything else that is plugged in, by name only.
//
// A session that crackles because Windows handed the game a different endpoint
// than usual would show up here and nowhere else, and it costs one line each.
void report_others(IMMDeviceEnumerator* enumerator) {
    IMMDeviceCollection* devices = nullptr;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)) ||
        devices == nullptr) {
        return;
    }
    UINT count = 0;
    devices->GetCount(&count);
    logger::info("audio: {} active render endpoint(s)", count);
    for (UINT i = 0; i < count && i < 12; ++i) {
        IMMDevice* device = nullptr;
        if (FAILED(devices->Item(i, &device)) || device == nullptr) {
            continue;
        }
        logger::info("audio:   {}", friendly_name(device));
        device->Release();
    }
    devices->Release();
}

DWORD WINAPI run(LPVOID) {
    // Our own thread, our own apartment. RPC_E_CHANGED_MODE means someone got
    // here first with a different model, which is not an error for us -- it just
    // means we must not uninitialise what we did not initialise.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool ours = SUCCEEDED(com);

    IMMDeviceEnumerator* enumerator = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&enumerator))) &&
        enumerator != nullptr) {
        report_default(enumerator);
        report_others(enumerator);
        enumerator->Release();
    } else {
        logger::info("audio: the device enumerator could not be created");
    }

    if (ours) {
        CoUninitialize();
    }
    return 0;
}

}  // namespace

void init() {
    if (HANDLE handle = CreateThread(nullptr, 0, run, nullptr, 0, nullptr)) {
        CloseHandle(handle);
    }
}

}  // namespace audioinfo
