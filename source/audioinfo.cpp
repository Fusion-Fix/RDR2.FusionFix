#include "audioinfo.h"

#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <string>

#include "log.h"

namespace audioinfo {
namespace {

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
