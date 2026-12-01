#include <windows.h>
#include <tlhelp32.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmreg.h>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "mmdevapi.lib")

#define PI 3.14159265358979323846
#define MAX_PATH_LEN 32768
#define EXIT_BAD_USAGE 1
#define EXIT_PROC_NOT_FOUND 2
#define EXIT_AUDIO_FAILED 3
#define RENDER_BUFFER_DURATION 1000000
#define FILTER_DEFAULT_ORDER 2
#define FILTER_MIN_ORDER 2
#define FILTER_MAX_ORDER 16
#define FILTER_MIN_Q 0.1
#define FILTER_MAX_Q 18.0
#define FILTER_BUTTERWORTH_Q 0.70710678118654752440
#define NOTCH_DEFAULT_Q 4.0

HANDLE stop_event_handle = nullptr;

struct Proc
{
    DWORD pid;
    DWORD parent;
};

template <typename Interface>
class ComPointer
{
public:
    ComPointer() = default;

    ComPointer(const ComPointer&) = delete;
    ComPointer& operator=(const ComPointer&) = delete;

    ~ComPointer()
    {
        release();
    }

    Interface* get() const
    {
        return held_pointer;
    }

    Interface* operator->() const
    {
        return held_pointer;
    }

    Interface** address()
    {
        release();
        return &held_pointer;
    }

    void release()
    {
        if (held_pointer)
        {
            held_pointer->Release();
            held_pointer = nullptr;
        }
    }

private:
    Interface* held_pointer = nullptr;
};

class ActivationHandler : public IActivateAudioInterfaceCompletionHandler
{
public:
    HANDLE completed_event_handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    IAudioClient* client = nullptr;
    HRESULT result = E_FAIL;

    ~ActivationHandler()
    {
        CloseHandle(completed_event_handle);
        if (client)
        {
            client->Release();
        }
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID interface_id, void** object) override
    {
        bool supported = IsEqualIID(interface_id, __uuidof(IUnknown))
            || IsEqualIID(interface_id, __uuidof(IAgileObject))
            || IsEqualIID(interface_id, __uuidof(IActivateAudioInterfaceCompletionHandler));

        if (!supported)
        {
            *object = nullptr;
            return E_NOINTERFACE;
        }

        *object = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return InterlockedIncrement(&reference_count);
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG count = InterlockedDecrement(&reference_count);
        if (count == 0)
        {
            delete this;
        }

        return count;
    }

    HRESULT STDMETHODCALLTYPE ActivateCompleted(
        IActivateAudioInterfaceAsyncOperation* operation) override
    {
        ComPointer<IUnknown> activated;
        HRESULT activate_result = E_FAIL;

        result = operation->GetActivateResult(&activate_result, activated.address());
        if (SUCCEEDED(result))
        {
            result = activate_result;
        }

        if (SUCCEEDED(result))
        {
            result = activated->QueryInterface(IID_PPV_ARGS(&client));
        }

        SetEvent(completed_event_handle);
        return S_OK;
    }

private:
    LONG reference_count = 1;
};

enum class FilterType
{
    highpass,
    lowpass,
    notch
};

struct BiquadSection
{
    double b0;
    double b1;
    double b2;
    double a1;
    double a2;
};

struct BiquadState
{
    double first_delay = 0.0;
    double second_delay = 0.0;
};

struct Filter
{
    std::vector<BiquadSection> sections;
    std::vector<BiquadState> states;
};

struct AudioSettings
{
    std::optional<double> highpass_hertz;
    std::optional<double> lowpass_hertz;
    std::optional<double> notch_hertz;
    std::optional<double> highpass_q;
    std::optional<double> lowpass_q;
    std::optional<double> notch_q;
    int filter_order = FILTER_DEFAULT_ORDER;
};

struct AudioContext
{
    HANDLE process_handle = nullptr;
    HANDLE capture_event_handle = nullptr;
    std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> format { nullptr, CoTaskMemFree };
    UINT32 render_buffer_frames = 0;
    ComPointer<IMMDevice> render_device;
    ComPointer<IAudioClient> render_client;
    ComPointer<IAudioRenderClient> render_service;
    ComPointer<IAudioClient> capture_client;
    ComPointer<IAudioCaptureClient> capture_service;
    Filter highpass_filter;
    Filter lowpass_filter;
    Filter notch_filter;

    ~AudioContext()
    {
        if (capture_event_handle)
        {
            CloseHandle(capture_event_handle);
        }

        if (process_handle)
        {
            CloseHandle(process_handle);
        }
    }
};

bool equal(const std::wstring& a, const std::wstring& b)
{
    return a.size() == b.size() && CSTR_EQUAL ==
        CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE);
}

bool check(HRESULT result, const wchar_t* step)
{
    if (SUCCEEDED(result))
    {
        return true;
    }

    std::wcerr
        << L"Failed to " << step
        << L" (HRESULT 0x" << std::hex << (unsigned long)result << std::dec << L")" << std::endl;

    return false;
}

std::optional<DWORD> get_pid(const std::wstring& exe_name)
{
    HANDLE snapshot_handle = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot_handle == INVALID_HANDLE_VALUE)
    {
        return std::nullopt;
    }

    std::vector<Proc> procs;
    PROCESSENTRY32W entry {};

    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot_handle, &entry))
    {
        do
        {
            if (equal(entry.szExeFile, exe_name))
            {
                procs.push_back({ entry.th32ProcessID, entry.th32ParentProcessID });
            }
        } while (Process32NextW(snapshot_handle, &entry));
    }

    CloseHandle(snapshot_handle);

    for (const Proc& proc : procs)
    {
        bool found = true;
        for (const Proc& other : procs)
        {
            if (proc.parent == other.pid)
            {
                found = false;
                break;
            }
        }

        if (found)
        {
            return proc.pid;
        }
    }

    return std::nullopt;
}

BOOL WINAPI handle_console_event(DWORD event_type)
{
    if (event_type != CTRL_C_EVENT && event_type != CTRL_BREAK_EVENT)
    {
        return FALSE;
    }

    SetEvent(stop_event_handle);
    return TRUE;
}

bool activate_loopback_client(DWORD pid, ComPointer<IAudioClient>& client)
{
    AUDIOCLIENT_ACTIVATION_PARAMS parameters {};
    parameters.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    parameters.ProcessLoopbackParams.TargetProcessId = pid;
    parameters.ProcessLoopbackParams.ProcessLoopbackMode =
        PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

    PROPVARIANT variant {};
    variant.vt = VT_BLOB;
    variant.blob.cbSize = sizeof(parameters);
    variant.blob.pBlobData = reinterpret_cast<BYTE*>(&parameters);

    ActivationHandler* handler = new ActivationHandler();
    ComPointer<IActivateAudioInterfaceAsyncOperation> operation;
    HRESULT result = ActivateAudioInterfaceAsync(
        VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
        __uuidof(IAudioClient),
        &variant,
        handler,
        operation.address());

    if (SUCCEEDED(result))
    {
        WaitForSingleObject(handler->completed_event_handle, INFINITE);
        result = handler->result;
    }

    *client.address() = handler->client;
    handler->client = nullptr;
    handler->Release();

    return check(result, L"activate process loopback capture");
}

bool open_render(AudioContext& context)
{
    ComPointer<IMMDeviceEnumerator> enumerator;
    HRESULT result = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        IID_PPV_ARGS(enumerator.address()));

    if (!check(result, L"create device enumerator"))
    {
        return false;
    }

    result = enumerator->GetDefaultAudioEndpoint(
        eRender, eConsole, context.render_device.address());

    if (!check(result, L"get default render device"))
    {
        return false;
    }

    result = context.render_device->Activate(
        __uuidof(IAudioClient),
        CLSCTX_ALL,
        nullptr,
        reinterpret_cast<void**>(context.render_client.address()));

    if (!check(result, L"activate render client"))
    {
        return false;
    }

    WAVEFORMATEX* mix_format = nullptr;
    result = context.render_client->GetMixFormat(&mix_format);
    context.format.reset(mix_format);
    if (!check(result, L"get render mix format"))
    {
        return false;
    }

    result = context.render_client->Initialize(
        AUDCLNT_SHAREMODE_SHARED, 0, RENDER_BUFFER_DURATION, 0, context.format.get(), nullptr);

    if (!check(result, L"initialize render client"))
    {
        return false;
    }

    result = context.render_client->GetBufferSize(&context.render_buffer_frames);
    if (!check(result, L"get render buffer size"))
    {
        return false;
    }

    result = context.render_client->GetService(IID_PPV_ARGS(context.render_service.address()));
    return check(result, L"get render service");
}

bool open_capture(AudioContext& context, DWORD pid)
{
    if (!activate_loopback_client(pid, context.capture_client))
    {
        return false;
    }

    DWORD stream_flags = AUDCLNT_STREAMFLAGS_LOOPBACK
        | AUDCLNT_STREAMFLAGS_EVENTCALLBACK
        | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
        | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

    HRESULT result = context.capture_client->Initialize(
        AUDCLNT_SHAREMODE_SHARED, stream_flags, 0, 0, context.format.get(), nullptr);

    if (!check(result, L"initialize capture client"))
    {
        return false;
    }

    result = context.capture_client->SetEventHandle(context.capture_event_handle);
    if (!check(result, L"set capture event"))
    {
        return false;
    }

    result = context.capture_client->GetService(IID_PPV_ARGS(context.capture_service.address()));
    return check(result, L"get capture service");
}

bool is_float_format(const WAVEFORMATEX& format)
{
    if (format.wBitsPerSample != 32)
    {
        return false;
    }

    if (format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
    {
        return true;
    }

    if (format.wFormatTag != WAVE_FORMAT_EXTENSIBLE)
    {
        return false;
    }

    const WAVEFORMATEXTENSIBLE& extensible =
        reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format);

    return extensible.SubFormat.Data1 == WAVE_FORMAT_IEEE_FLOAT;
}

void add_butterworth_sections(
    Filter& filter,
    FilterType type,
    double cutoff_hertz,
    double q,
    int order,
    const WAVEFORMATEX& format)
{
    double omega = 2.0 * PI * cutoff_hertz / format.nSamplesPerSec;
    double cosine = cos(omega);
    double sine = sin(omega);
    double resonance_scale = q / FILTER_BUTTERWORTH_Q;
    int section_count = order / 2;

    for (int index = 0; index < section_count; index++)
    {
        double pole_angle = PI * (2 * index + 1) / (2.0 * order);
        double alpha = sine * cos(pole_angle);
        if (index == section_count - 1)
        {
            alpha /= resonance_scale;
        }

        double a0 = 1.0 + alpha;

        bool is_highpass = type == FilterType::highpass;
        double edge = (is_highpass ? 1.0 + cosine : 1.0 - cosine) / 2.0;
        double middle = is_highpass ? -2.0 * edge : 2.0 * edge;

        BiquadSection section;
        section.b0 = edge / a0;
        section.b1 = middle / a0;
        section.b2 = edge / a0;
        section.a1 = -2.0 * cosine / a0;
        section.a2 = (1.0 - alpha) / a0;
        filter.sections.push_back(section);
    }
}

void add_notch_section(Filter& filter, std::complex<double> pole, double warped_center)
{
    double sigma = pole.real();
    double magnitude_squared = std::norm(pole);
    double center_squared = warped_center * warped_center;
    double gain = magnitude_squared / center_squared;
    double a0 = 1.0 - 2.0 * sigma + magnitude_squared;

    BiquadSection section;
    section.b0 = gain * (1.0 + center_squared) / a0;
    section.b1 = gain * (2.0 * center_squared - 2.0) / a0;
    section.b2 = section.b0;
    section.a1 = (2.0 * magnitude_squared - 2.0) / a0;
    section.a2 = (1.0 + 2.0 * sigma + magnitude_squared) / a0;
    filter.sections.push_back(section);
}

void add_notch_sections(
    Filter& filter,
    double notch_hertz,
    double q,
    int order,
    const WAVEFORMATEX& format)
{
    double warped_center = tan(PI * notch_hertz / format.nSamplesPerSec);
    double warped_bandwidth = warped_center / q;

    for (int index = 0; index < order / 2; index++)
    {
        double pole_angle = PI * (2 * index + 1) / (2.0 * order);
        std::complex<double> prototype_pole(-cos(pole_angle), sin(pole_angle));

        std::complex<double> half = warped_bandwidth / (2.0 * prototype_pole);
        std::complex<double> spread = std::sqrt(half * half - warped_center * warped_center);

        add_notch_section(filter, half + spread, warped_center);
        add_notch_section(filter, half - spread, warped_center);
    }
}

Filter design_filter(
    FilterType type,
    double frequency_hertz,
    double q,
    int order,
    const WAVEFORMATEX& format)
{
    Filter filter;

    if (type == FilterType::notch)
    {
        add_notch_sections(filter, frequency_hertz, q, order, format);
    }
    else
    {
        add_butterworth_sections(filter, type, frequency_hertz, q, order, format);
    }

    filter.states.assign(filter.sections.size() * format.nChannels, BiquadState());
    return filter;
}

bool open_filter(
    Filter& filter,
    FilterType type,
    std::optional<double> frequency_hertz,
    double q,
    int order,
    const wchar_t* option_name,
    const WAVEFORMATEX& format)
{
    if (!frequency_hertz)
    {
        return true;
    }

    double nyquist_hertz = format.nSamplesPerSec / 2.0;
    if (*frequency_hertz >= nyquist_hertz)
    {
        std::wcerr << option_name << L" must be below " << nyquist_hertz << L" Hz" << std::endl;
        return false;
    }

    filter = design_filter(type, *frequency_hertz, q, order, format);
    return true;
}

bool open_effect(AudioContext& context, const AudioSettings& settings)
{
    if (!settings.highpass_hertz && !settings.lowpass_hertz && !settings.notch_hertz)
    {
        return true;
    }

    if (!is_float_format(*context.format))
    {
        std::wcerr << L"Filters need a 32-bit float output format" << std::endl;
        return false;
    }

    return open_filter(
            context.highpass_filter, FilterType::highpass, settings.highpass_hertz,
            settings.highpass_q.value_or(FILTER_BUTTERWORTH_Q),
            settings.filter_order, L"--hp", *context.format)
        && open_filter(
            context.lowpass_filter, FilterType::lowpass, settings.lowpass_hertz,
            settings.lowpass_q.value_or(FILTER_BUTTERWORTH_Q),
            settings.filter_order, L"--lp", *context.format)
        && open_filter(
            context.notch_filter, FilterType::notch, settings.notch_hertz,
            settings.notch_q.value_or(NOTCH_DEFAULT_Q),
            settings.filter_order, L"--notch", *context.format);
}

bool open_audio(AudioContext& context, DWORD pid, const AudioSettings& settings)
{
    context.process_handle = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!context.process_handle)
    {
        std::wcerr << L"Could not open process with PID: " << pid << std::endl;
        return false;
    }

    context.capture_event_handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!context.capture_event_handle)
    {
        std::wcerr << L"Could not create capture event" << std::endl;
        return false;
    }

    return open_render(context)
        && open_effect(context, settings)
        && open_capture(context, pid);
}

double filter_sample(Filter& filter, UINT16 channel, double input)
{
    size_t section_count = filter.sections.size();
    double value = input;

    for (size_t index = 0; index < section_count; index++)
    {
        const BiquadSection& section = filter.sections[index];
        BiquadState& state = filter.states[channel * section_count + index];

        double output = section.b0 * value + state.first_delay;
        state.first_delay = section.b1 * value - section.a1 * output + state.second_delay;
        state.second_delay = section.b2 * value - section.a2 * output;
        value = output;
    }

    return value;
}

void process_filter(Filter& filter, float* samples, UINT32 frame_count, UINT16 channel_count)
{
    if (filter.sections.empty())
    {
        return;
    }

    for (UINT32 frame = 0; frame < frame_count; frame++)
    {
        for (UINT16 channel = 0; channel < channel_count; channel++)
        {
            float& sample = samples[(size_t)frame * channel_count + channel];
            sample = (float)filter_sample(filter, channel, sample);
        }
    }
}

void apply_effect(AudioContext& context, BYTE* data, UINT32 frame_count)
{
    float* samples = reinterpret_cast<float*>(data);
    UINT16 channel_count = context.format->nChannels;

    process_filter(context.notch_filter, samples, frame_count, channel_count);
    process_filter(context.highpass_filter, samples, frame_count, channel_count);
    process_filter(context.lowpass_filter, samples, frame_count, channel_count);
}

void forward_packet(AudioContext& context)
{
    BYTE* captured_data = nullptr;
    UINT32 captured_frames = 0;
    DWORD captured_flags = 0;
    HRESULT result = context.capture_service->GetBuffer(
        &captured_data, &captured_frames, &captured_flags, nullptr, nullptr);

    if (FAILED(result))
    {
        return;
    }

    UINT32 padding_frames = 0;
    context.render_client->GetCurrentPadding(&padding_frames);

    UINT32 free_frames = context.render_buffer_frames - padding_frames;
    UINT32 frames_to_write = captured_frames;
    if (frames_to_write > free_frames)
    {
        frames_to_write = free_frames;
    }

    BYTE* render_data = nullptr;
    bool can_write = frames_to_write > 0
        && SUCCEEDED(context.render_service->GetBuffer(frames_to_write, &render_data));

    if (can_write)
    {
        size_t byte_count = (size_t)frames_to_write * context.format->nBlockAlign;
        bool is_silent = (captured_flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;

        if (is_silent)
        {
            memset(render_data, 0, byte_count);
        }
        else
        {
            memcpy(render_data, captured_data, byte_count);
        }

        apply_effect(context, render_data, frames_to_write);
        context.render_service->ReleaseBuffer(frames_to_write, 0);
    }

    context.capture_service->ReleaseBuffer(captured_frames);
}

void forward_audio(AudioContext& context)
{
    UINT32 packet_frames = 0;
    while (SUCCEEDED(context.capture_service->GetNextPacketSize(&packet_frames)))
    {
        if (packet_frames == 0)
        {
            return;
        }

        forward_packet(context);
    }
}

bool run_audio_loop(AudioContext& context)
{
    if (!check(context.render_client->Start(), L"start render client"))
    {
        return false;
    }

    if (!check(context.capture_client->Start(), L"start capture client"))
    {
        return false;
    }

    HANDLE wait_handles[] =
    {
        stop_event_handle, context.process_handle,
        context.capture_event_handle
    };

    while (true)
    {
        DWORD wait_result = WaitForMultipleObjects(
            ARRAYSIZE(wait_handles), wait_handles, FALSE, INFINITE);

        if (wait_result != WAIT_OBJECT_0 + 2)
        {
            break;
        }

        forward_audio(context);
    }

    context.capture_client->Stop();
    context.render_client->Stop();
    return true;
}

int process_audio(DWORD pid, const AudioSettings& settings)
{
    AudioContext context;
    if (!open_audio(context, pid, settings))
    {
        return EXIT_AUDIO_FAILED;
    }

    std::cout << "processing audio, press Ctrl+C to stop"  << std::endl;
    return run_audio_loop(context) ? 0 : EXIT_AUDIO_FAILED;
}

int run_audio(DWORD pid, const AudioSettings& settings)
{
    stop_event_handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event_handle)
    {
        std::wcerr << L"Could not create stop event" << std::endl;
        return EXIT_AUDIO_FAILED;
    }

    if (!check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), L"initialize COM"))
    {
        CloseHandle(stop_event_handle);
        return EXIT_AUDIO_FAILED;
    }

    SetConsoleCtrlHandler(handle_console_event, TRUE);
    int exit_code = process_audio(pid, settings);
    SetConsoleCtrlHandler(handle_console_event, FALSE);

    CoUninitialize();
    CloseHandle(stop_event_handle);
    return exit_code;
}

void print_usage()
{
    std::wcerr
        << L"Usage: proceq <process executable name>"
        << L" [--hp <hertz>] [--hp-q <q>]"
        << L" [--lp <hertz>] [--lp-q <q>]"
        << L" [--notch <hertz>] [--notch-q <q>]"
        << L" [--order <even number " << FILTER_MIN_ORDER << L"-" << FILTER_MAX_ORDER << L">]"
        << std::endl
        << L"q is a number from " << FILTER_MIN_Q << L" to " << FILTER_MAX_Q << std::endl;
}

bool parse_hertz(const wchar_t* text, double& hertz)
{
    wchar_t* end = nullptr;
    hertz = wcstod(text, &end);

    return end != text && *end == L'\0' && hertz > 0.0;
}

std::optional<double>* find_option_target(AudioSettings& settings, const std::wstring& name)
{
    if (equal(name, L"--hp"))
    {
        return &settings.highpass_hertz;
    }

    if (equal(name, L"--lp"))
    {
        return &settings.lowpass_hertz;
    }

    if (equal(name, L"--notch"))
    {
        return &settings.notch_hertz;
    }

    return nullptr;
}

bool parse_q(const wchar_t* text, double& q)
{
    wchar_t* end = nullptr;
    q = wcstod(text, &end);

    return end != text && *end == L'\0' && q >= FILTER_MIN_Q && q <= FILTER_MAX_Q;
}

std::optional<double>* find_q_target(AudioSettings& settings, const std::wstring& name)
{
    if (equal(name, L"--hp-q"))
    {
        return &settings.highpass_q;
    }

    if (equal(name, L"--lp-q"))
    {
        return &settings.lowpass_q;
    }

    if (equal(name, L"--notch-q"))
    {
        return &settings.notch_q;
    }

    return nullptr;
}

bool parse_order(const wchar_t* text, int& order)
{
    wchar_t* end = nullptr;
    long value = wcstol(text, &end, 10);

    bool in_range = value >= FILTER_MIN_ORDER && value <= FILTER_MAX_ORDER;
    order = (int)value;

    return end != text && *end == L'\0' && in_range && value % 2 == 0;
}

bool parse_option(AudioSettings& settings, const std::wstring& name, const wchar_t* text)
{
    if (equal(name, L"--order"))
    {
        bool is_valid = parse_order(text, settings.filter_order);
        if (!is_valid)
        {
            std::wcerr
                << name << L" needs an even number from "
                << FILTER_MIN_ORDER << L" to " << FILTER_MAX_ORDER << std::endl;
        }

        return is_valid;
    }

    std::optional<double>* q_target = find_q_target(settings, name);
    if (q_target)
    {
        double q = 0.0;
        if (!parse_q(text, q))
        {
            std::wcerr
                << name << L" needs a number from "
                << FILTER_MIN_Q << L" to " << FILTER_MAX_Q << std::endl;

            return false;
        }

        *q_target = q;
        return true;
    }

    std::optional<double>* target = find_option_target(settings, name);
    if (!target)
    {
        std::wcerr << L"Unknown option: " << name << std::endl;
        return false;
    }

    double hertz = 0.0;
    if (!parse_hertz(text, hertz))
    {
        std::wcerr << name << L" needs a positive number of hertz" << std::endl;
        return false;
    }

    *target = hertz;
    return true;
}

bool check_q_has_filter(
    const std::optional<double>& q,
    const std::optional<double>& frequency_hertz,
    const wchar_t* q_name,
    const wchar_t* option_name)
{
    if (q && !frequency_hertz)
    {
        std::wcerr << q_name << L" needs " << option_name << std::endl;
        return false;
    }

    return true;
}

bool parse_effect_options(int argc, wchar_t* argv[], AudioSettings& settings)
{
    for (int index = 2; index < argc; index += 2)
    {
        std::wstring name = argv[index];
        if (index + 1 >= argc)
        {
            std::wcerr << name << L" needs a value" << std::endl;
            return false;
        }

        if (!parse_option(settings, name, argv[index + 1]))
        {
            return false;
        }
    }

    bool has_both = settings.highpass_hertz && settings.lowpass_hertz;
    if (has_both && *settings.highpass_hertz >= *settings.lowpass_hertz)
    {
        std::wcerr << L"--hp must be lower than --lp" << std::endl;
        return false;
    }

    return check_q_has_filter(
            settings.highpass_q, settings.highpass_hertz, L"--hp-q", L"--hp")
        && check_q_has_filter(
            settings.lowpass_q, settings.lowpass_hertz, L"--lp-q", L"--lp")
        && check_q_has_filter(
            settings.notch_q, settings.notch_hertz, L"--notch-q", L"--notch");
}

int wmain(int argc, wchar_t* argv[])
{
    if (argc < 2)
    {
        std::wcerr << L"Expected at least 1 argument but got " << (argc - 1) << std::endl;
        print_usage();

        return EXIT_BAD_USAGE;
    }

    AudioSettings settings;
    if (!parse_effect_options(argc, argv, settings))
    {
        print_usage();

        return EXIT_BAD_USAGE;
    }

    std::wstring exe_name = argv[1];
    std::optional<DWORD> pid = get_pid(exe_name);
    if (!pid)
    {
        std::wcerr
            << L"Could not find process with executable: " << exe_name << std::endl;

        return EXIT_PROC_NOT_FOUND;
    }

    std::cout << "found PID: " << *pid << '\n';
    return run_audio(*pid, settings);
}
