#include "rmt/audio/wasapi_player.hpp"
#include "rmt/audio/wasapi_capturer.hpp"

#include <algorithm>
#include <cstring>
#include <format>

#include <windows.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <opus/opus.h>

namespace rdp::audio {

namespace {

using Microsoft::WRL::ComPtr;

constexpr std::size_t kSamplesPerFrameTotal = kOpusFrameSamples * kAudioChannels;
// Кольцевой буфер на ~200 мс (10 фреймов по 20 мс) для сглаживания сетевого джиттера
constexpr std::size_t kRingBufferCapacity = kSamplesPerFrameTotal * 10;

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

} // namespace

struct WasapiPlayer::Impl {
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> audio_client;
    ComPtr<IAudioRenderClient> render_client;
    HANDLE audio_event = nullptr;
    UINT32 buffer_frame_count = 0;

    OpusDecoder* decoder = nullptr;
    std::vector<float> decode_scratch;

    ~Impl() {
        if (decoder != nullptr) {
            opus_decoder_destroy(decoder);
            decoder = nullptr;
        }
        if (audio_event != nullptr) {
            CloseHandle(audio_event);
            audio_event = nullptr;
        }
    }
};

WasapiPlayer::WasapiPlayer()
    : impl_(std::make_unique<Impl>()),
      ring_buffer_(kRingBufferCapacity, 0.0f) {}

WasapiPlayer::~WasapiPlayer() {
    StopPlayback();
}

std::expected<void, std::string> WasapiPlayer::InitializePlayback() {
    StopPlayback();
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

    // Запрашиваем стандартный формат 48 кГц, 32-bit float, стерео с автоконвертацией WASAPI
    WAVEFORMATEXTENSIBLE wfex{};
    wfex.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wfex.Format.nChannels = kAudioChannels;
    wfex.Format.nSamplesPerSec = kAudioSampleRate;
    wfex.Format.wBitsPerSample = 32;
    wfex.Format.nBlockAlign = (wfex.Format.nChannels * wfex.Format.wBitsPerSample) / 8;
    wfex.Format.nAvgBytesPerSec = wfex.Format.nSamplesPerSec * wfex.Format.nBlockAlign;
    wfex.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wfex.Samples.wValidBitsPerSample = 32;
    wfex.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wfex.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

    impl_->audio_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (impl_->audio_event == nullptr) {
        return std::unexpected("CreateEventW failed for WASAPI playback.");
    }

    constexpr REFERENCE_TIME hns_buffer_duration = 40 * 10000; // 40 мс
    const DWORD stream_flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                               AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                               AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;

    hr = impl_->audio_client->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        stream_flags,
        hns_buffer_duration,
        0,
        reinterpret_cast<const WAVEFORMATEX*>(&wfex),
        nullptr
    );
    if (FAILED(hr)) {
        return std::unexpected(std::format("IAudioClient::Initialize(Playback) failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    hr = impl_->audio_client->SetEventHandle(impl_->audio_event);
    if (FAILED(hr)) {
        return std::unexpected(std::format("IAudioClient::SetEventHandle failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    hr = impl_->audio_client->GetBufferSize(&impl_->buffer_frame_count);
    if (FAILED(hr)) {
        return std::unexpected(std::format("IAudioClient::GetBufferSize failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    hr = impl_->audio_client->GetService(IID_PPV_ARGS(&impl_->render_client));
    if (FAILED(hr)) {
        return std::unexpected(std::format("GetService(IAudioRenderClient) failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    int opus_err = OPUS_OK;
    impl_->decoder = opus_decoder_create(kAudioSampleRate, kAudioChannels, &opus_err);
    if (opus_err != OPUS_OK || impl_->decoder == nullptr) {
        return std::unexpected(std::format("opus_decoder_create failed: {}", opus_strerror(opus_err)));
    }

    impl_->decode_scratch.resize(kSamplesPerFrameTotal * 2);

    std::scoped_lock lock(buffer_mutex_);
    std::fill(ring_buffer_.begin(), ring_buffer_.end(), 0.0f);
    read_pos_ = 0;
    write_pos_ = 0;
    available_samples_ = 0;

    return {};
}

std::expected<void, std::string> WasapiPlayer::StartPlayback() {
    if (!impl_->audio_client || !impl_->render_client || impl_->decoder == nullptr) {
        return std::unexpected("WasapiPlayer не инициализирован.");
    }
    if (playing_.load(std::memory_order_acquire)) {
        return {};
    }

    HRESULT hr = impl_->audio_client->Start();
    if (FAILED(hr)) {
        return std::unexpected(std::format("IAudioClient::Start failed: 0x{:08X}", static_cast<std::uint32_t>(hr)));
    }

    playing_.store(true, std::memory_order_release);
    playback_thread_ = std::jthread([this](std::stop_token st) {
        PlaybackLoop(st);
    });

    return {};
}

void WasapiPlayer::StopPlayback() {
    if (playing_.exchange(false, std::memory_order_acq_rel)) {
        if (playback_thread_.joinable()) {
            playback_thread_.request_stop();
            if (impl_->audio_event != nullptr) {
                SetEvent(impl_->audio_event);
            }
            playback_thread_.join();
        }
        if (impl_->audio_client) {
            impl_->audio_client->Stop();
        }
    }
}

std::expected<void, std::string> WasapiPlayer::PushAudioPacket(std::span<const std::uint8_t> opus_packet) {
    if (impl_->decoder == nullptr) {
        return std::unexpected("Opus декодер не инициализирован.");
    }
    if (opus_packet.empty()) {
        return {};
    }

    const int decoded_frames = opus_decode_float(
        impl_->decoder,
        opus_packet.data(),
        static_cast<opus_int32>(opus_packet.size()),
        impl_->decode_scratch.data(),
        static_cast<int>(kOpusFrameSamples),
        0
    );

    if (decoded_frames < 0) {
        return std::unexpected(std::format("opus_decode_float failed: {}", opus_strerror(decoded_frames)));
    }

    const std::size_t total_samples = static_cast<std::size_t>(decoded_frames) * kAudioChannels;

    std::scoped_lock lock(buffer_mutex_);
    // При переполнении буфера (накопилась задержка > 200 мс) сбрасываем старые сэмплы
    if (available_samples_ + total_samples > kRingBufferCapacity) {
        const std::size_t overflow = (available_samples_ + total_samples) - kRingBufferCapacity;
        read_pos_ = (read_pos_ + overflow) % kRingBufferCapacity;
        available_samples_ -= overflow;
    }

    for (std::size_t i = 0; i < total_samples; ++i) {
        ring_buffer_[write_pos_] = impl_->decode_scratch[i];
        write_pos_ = (write_pos_ + 1) % kRingBufferCapacity;
    }
    available_samples_ += total_samples;

    return {};
}

void WasapiPlayer::SetVolume(float volume) noexcept {
    volume_.store(std::clamp(volume, 0.0f, 1.0f), std::memory_order_relaxed);
}

void WasapiPlayer::PlaybackLoop(std::stop_token stop_token) {
    ComInitializer com_guard;

    DWORD task_index = 0;
    HANDLE mmcss_handle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);

    while (!stop_token.stop_requested() && playing_.load(std::memory_order_acquire)) {
        WaitForSingleObject(impl_->audio_event, 20);
        if (stop_token.stop_requested()) {
            break;
        }

        UINT32 num_frames_padding = 0;
        if (FAILED(impl_->audio_client->GetCurrentPadding(&num_frames_padding))) {
            break;
        }

        const UINT32 frames_available = impl_->buffer_frame_count - num_frames_padding;
        if (frames_available == 0) {
            continue;
        }

        BYTE* data = nullptr;
        if (FAILED(impl_->render_client->GetBuffer(frames_available, &data))) {
            break;
        }

        auto* out_samples = reinterpret_cast<float*>(data);
        const std::size_t needed_samples = static_cast<std::size_t>(frames_available) * kAudioChannels;
        const bool is_muted = muted_.load(std::memory_order_relaxed);
        const float gain = is_muted ? 0.0f : volume_.load(std::memory_order_relaxed);

        {
            std::scoped_lock lock(buffer_mutex_);
            const std::size_t to_copy = std::min(needed_samples, available_samples_);

            for (std::size_t i = 0; i < to_copy; ++i) {
                out_samples[i] = ring_buffer_[read_pos_] * gain;
                read_pos_ = (read_pos_ + 1) % kRingBufferCapacity;
            }
            available_samples_ -= to_copy;

            // Если данных в буфере не хватило — заполняем остаток тишиной, чтобы избежать щелчков
            if (to_copy < needed_samples) {
                std::fill(out_samples + to_copy, out_samples + needed_samples, 0.0f);
            }
        }

        impl_->render_client->ReleaseBuffer(frames_available, 0);
    }

    if (mmcss_handle != nullptr) {
        AvRevertMmThreadCharacteristics(mmcss_handle);
    }
}

} // namespace rdp::audio
