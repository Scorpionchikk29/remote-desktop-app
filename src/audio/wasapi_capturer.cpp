#include "rmt/audio/wasapi_capturer.hpp"

#include <algorithm>
#include <cstring>
#include <format>

#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <opus.h>
#include <opus_defines.h>

namespace rdp::audio {

namespace {

using Microsoft::WRL::ComPtr;

constexpr std::size_t kMaxOpusPacketBytes = 4000;
constexpr std::size_t kSamplesPerFrameTotal = kOpusFrameSamples * kAudioChannels;

class ComInitializer {
public:
    ComInitializer() noexcept {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        initialized_ = SUCCEEDED(hr);
    }
    ~ComInitializer() {
        if (initialized_) {
            CoUninitialize();
        }
    }
private:
    bool initialized_ = false;
};

// Простой линейный ресемплер в 48 кГц стерео float32 при несовпадении формата микшера Windows
std::vector<float> ConvertTo48kStereoFloat(
    const std::uint8_t* data,
    std::uint32_t num_frames,
    const WAVEFORMATEX* fmt
) {
    if (num_frames == 0 || fmt == nullptr) {
        return {};
    }

    const std::uint16_t src_channels = fmt->nChannels;
    const std::uint32_t src_rate = fmt->nSamplesPerSec;
    const bool is_float = (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) ||
        (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
         reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);

    std::vector<float> src_stereo(static_cast<std::size_t>(num_frames) * 2, 0.0f);

    for (std::uint32_t i = 0; i < num_frames; ++i) {
        float left = 0.0f;
        float right = 0.0f;

        if (is_float && fmt->wBitsPerSample == 32) {
            const auto* samples = reinterpret_cast<const float*>(data) + static_cast<std::size_t>(i) * src_channels;
            left = samples[0];
            right = (src_channels > 1) ? samples[1] : left;
        } else if (!is_float && fmt->wBitsPerSample == 16) {
            const auto* samples = reinterpret_cast<const std::int16_t*>(data) + static_cast<std::size_t>(i) * src_channels;
            left = static_cast<float>(samples[0]) / 32768.0f;
            right = (src_channels > 1) ? (static_cast<float>(samples[1]) / 32768.0f) : left;
        }

        src_stereo[i * 2] = left;
        src_stereo[i * 2 + 1] = right;
    }

    if (src_rate == kAudioSampleRate) {
        return src_stereo;
    }

    const double ratio = static_cast<double>(src_rate) / static_cast<double>(kAudioSampleRate);
    const auto out_frames = static_cast<std::size_t>(static_cast<double>(num_frames) / ratio);
    std::vector<float> resampled(out_frames * 2, 0.0f);

    for (std::size_t i = 0; i < out_frames; ++i) {
        const double src_pos = static_cast<double>(i) * ratio;
        const auto idx0 = static_cast<std::size_t>(src_pos);
        const auto idx1 = std::min(idx0 + 1, static_cast<std::size_t>(num_frames - 1));
        const float frac = static_cast<float>(src_pos - static_cast<double>(idx0));

        resampled[i * 2] = src_stereo[idx0 * 2] * (1.0f - frac) + src_stereo[idx1 * 2] * frac;
        resampled[i * 2 + 1] = src_stereo[idx0 * 2 + 1] * (1.0f - frac) + src_stereo[idx1 * 2 + 1] * frac;
    }

    return resampled;
}

} // namespace

struct WasapiCapturer::Impl {
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> audio_client;
    ComPtr<IAudioCaptureClient> capture_client;
    WAVEFORMATEX* mix_format = nullptr;
    HANDLE audio_event = nullptr;

    OpusEncoder* encoder = nullptr;
    std::vector<float> pcm_accumulator;

    ~Impl() {
        if (encoder != nullptr) {
            opus_encoder_destroy(encoder);
            encoder = nullptr;
        }
        if (mix_format != nullptr) {
            CoTaskMemFree(mix_format);
            mix_format = nullptr;
        }
        if (audio_event != nullptr) {
            CloseHandle(audio_event);
            audio_event = nullptr;
        }
    }
};

WasapiCapturer::WasapiCapturer() : impl_(std::make_unique<Impl>()) {}

WasapiCapturer::~WasapiCapturer() {
    StopCapture();
}

std::expected<void, std::string> WasapiCapturer::InitializeLoopback(std::int32_t opus_bitrate) {
    StopCapture();
    impl_ = std::make_unique<Impl>();

    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        IID_PPV_ARGS(&impl_->enumerator)
    );
    if (FAILED(hr)) {
        return std::unexpected(std::format("CoCreateInstance(MMDeviceEnumerator) failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    hr = impl_->enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &impl_->device);
    if (FAILED(hr)) {
        return std::unexpected(std::format("GetDefaultAudioEndpoint failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    hr = impl_->device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(impl_->audio_client.GetAddressOf()));
    if (FAILED(hr)) {
        return std::unexpected(std::format("IMMDevice::Activate(IAudioClient) failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    hr = impl_->audio_client->GetMixFormat(&impl_->mix_format);
    if (FAILED(hr) || impl_->mix_format == nullptr) {
        return std::unexpected(std::format("IAudioClient::GetMixFormat failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    impl_->audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (impl_->audio_event == nullptr) {
        return std::unexpected("CreateEventW failed for WASAPI loopback.");
    }

    // Буфер 40 мс (в 100-наносекундных единицах)
    constexpr REFERENCE_TIME hns_buffer_duration = 40 * 10000;
    hr = impl_->audio_client->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        hns_buffer_duration,
        0,
        impl_->mix_format,
        nullptr
    );
    if (FAILED(hr)) {
        return std::unexpected(std::format("IAudioClient::Initialize(LOOPBACK) failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    hr = impl_->audio_client->SetEventHandle(impl_->audio_event);
    if (FAILED(hr)) {
        return std::unexpected(std::format("IAudioClient::SetEventHandle failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    hr = impl_->audio_client->GetService(IID_PPV_ARGS(&impl_->capture_client));
    if (FAILED(hr)) {
        return std::unexpected(std::format("GetService(IAudioCaptureClient) failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    int opus_err = OPUS_OK;
    impl_->encoder = opus_encoder_create(kAudioSampleRate, kAudioChannels, OPUS_APPLICATION_AUDIO, &opus_err);
    if (opus_err != OPUS_OK || impl_->encoder == nullptr) {
        return std::unexpected(std::format("opus_encoder_create failed: {}", opus_strerror(opus_err)));
    }

    opus_encoder_ctl(impl_->encoder, OPUS_SET_BITRATE(opus_bitrate));
    opus_encoder_ctl(impl_->encoder, OPUS_SET_COMPLEXITY(5));
    opus_encoder_ctl(impl_->encoder, OPUS_SET_SIGNAL(OPUS_AUTO));

    impl_->pcm_accumulator.reserve(kSamplesPerFrameTotal * 4);
    return {};
}

std::expected<void, std::string> WasapiCapturer::StartCapture(EncodedAudioCallback on_packet) {
    if (!impl_->audio_client || !impl_->capture_client || impl_->encoder == nullptr) {
        return std::unexpected("WasapiCapturer не инициализирован.");
    }
    if (capturing_.load(std::memory_order_acquire)) {
        return {};
    }

    packet_callback_ = std::move(on_packet);
    HRESULT hr = impl_->audio_client->Start();
    if (FAILED(hr)) {
        return std::unexpected(std::format("IAudioClient::Start failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    capturing_.store(true, std::memory_order_release);
    capture_thread_ = std::jthread([this](std::stop_token st) {
        CaptureLoop(st);
    });

    return {};
}

void WasapiCapturer::StopCapture() {
    if (capturing_.exchange(false, std::memory_order_acq_rel)) {
        if (capture_thread_.joinable()) {
            capture_thread_.request_stop();
            if (impl_->audio_event != nullptr) {
                SetEvent(impl_->audio_event);
            }
            capture_thread_.join();
        }
        if (impl_->audio_client) {
            impl_->audio_client->Stop();
        }
    }
}

std::expected<std::vector<std::uint8_t>, std::string> WasapiCapturer::EncodeAudioChunk(
    std::span<const float> pcm_samples
) {
    if (impl_->encoder == nullptr) {
        return std::unexpected("Opus энкодер не инициализирован.");
    }
    if (pcm_samples.size() != kSamplesPerFrameTotal) {
        return std::unexpected(std::format("Ожидалось {} сэмплов, получено {}.", kSamplesPerFrameTotal, pcm_samples.size()));
    }

    std::vector<std::uint8_t> packet(kMaxOpusPacketBytes);
    const opus_int32 encoded_bytes = opus_encode_float(
        impl_->encoder,
        pcm_samples.data(),
        static_cast<int>(kOpusFrameSamples),
        packet.data(),
        static_cast<opus_int32>(packet.size())
    );

    if (encoded_bytes < 0) {
        return std::unexpected(std::format("opus_encode_float failed: {}", opus_strerror(encoded_bytes)));
    }

    packet.resize(static_cast<std::size_t>(encoded_bytes));
    return packet;
}

void WasapiCapturer::CaptureLoop(std::stop_token stop_token) {
    ComInitializer com_guard;

    DWORD task_index = 0;
    HANDLE mmcss_handle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);

    std::vector<float> silence_frame(kSamplesPerFrameTotal, 0.0f);

    while (!stop_token.stop_requested() && capturing_.load(std::memory_order_acquire)) {
        const DWORD wait_res = WaitForSingleObject(impl_->audio_event, 20);
        if (stop_token.stop_requested()) {
            break;
        }

        UINT32 packet_length = 0;
        HRESULT hr = impl_->capture_client->GetNextPacketSize(&packet_length);
        if (FAILED(hr)) {
            break;
        }

        // В режиме Loopback WASAPI не отдаёт пакеты при полной тишине — генерируем тишину для непрерывности потока
        if (wait_res == WAIT_TIMEOUT && packet_length == 0) {
            impl_->pcm_accumulator.insert(impl_->pcm_accumulator.end(), silence_frame.begin(), silence_frame.end());
        }

        while (packet_length > 0) {
            BYTE* data = nullptr;
            UINT32 num_frames = 0;
            DWORD flags = 0;

            hr = impl_->capture_client->GetBuffer(&data, &num_frames, &flags, nullptr, nullptr);
            if (FAILED(hr)) {
                break;
            }

            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr) {
                const std::size_t samples_count = static_cast<std::size_t>(num_frames) * kAudioChannels;
                impl_->pcm_accumulator.insert(impl_->pcm_accumulator.end(), samples_count, 0.0f);
            } else {
                auto converted = ConvertTo48kStereoFloat(data, num_frames, impl_->mix_format);
                impl_->pcm_accumulator.insert(impl_->pcm_accumulator.end(), converted.begin(), converted.end());
            }

            impl_->capture_client->ReleaseBuffer(num_frames);

            if (FAILED(impl_->capture_client->GetNextPacketSize(&packet_length))) {
                break;
            }
        }

        // Кодируем накопившиеся фреймы по 20 мс (960 сэмплов на канал)
        while (impl_->pcm_accumulator.size() >= kSamplesPerFrameTotal) {
            std::span<const float> frame_span(impl_->pcm_accumulator.data(), kSamplesPerFrameTotal);
            if (auto encoded = EncodeAudioChunk(frame_span); encoded && packet_callback_) {
                packet_callback_(*encoded);
            }
            impl_->pcm_accumulator.erase(
                impl_->pcm_accumulator.begin(),
                impl_->pcm_accumulator.begin() + static_cast<std::ptrdiff_t>(kSamplesPerFrameTotal)
            );
        }
    }

    if (mmcss_handle != nullptr) {
        AvRevertMmThreadCharacteristics(mmcss_handle);
    }
}

} // namespace rdp::audio
