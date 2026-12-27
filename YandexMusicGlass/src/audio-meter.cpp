#include "audio-meter.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <ksmedia.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <thread>

namespace ymgp {
namespace {
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

float decodeSample(const BYTE *sample, WORD bits, bool isFloat)
{
    if (!sample)
        return 0.0f;

    if (isFloat && bits == 32) {
        float value = 0.0f;
        std::memcpy(&value, sample, sizeof(value));
        return std::isfinite(value) ? std::clamp(value, -1.0f, 1.0f) : 0.0f;
    }
    if (isFloat && bits == 64) {
        double value = 0.0;
        std::memcpy(&value, sample, sizeof(value));
        return std::isfinite(value)
            ? static_cast<float>(std::clamp(value, -1.0, 1.0))
            : 0.0f;
    }

    switch (bits) {
    case 8:
        return (static_cast<float>(*sample) - 128.0f) / 128.0f;
    case 16: {
        int16_t value = 0;
        std::memcpy(&value, sample, sizeof(value));
        return static_cast<float>(value) / 32768.0f;
    }
    case 24: {
        int32_t value = static_cast<int32_t>(sample[0]) |
                        (static_cast<int32_t>(sample[1]) << 8) |
                        (static_cast<int32_t>(sample[2]) << 16);
        if (value & 0x800000)
            value |= static_cast<int32_t>(0xff000000);
        return static_cast<float>(value) / 8388608.0f;
    }
    case 32: {
        int32_t value = 0;
        std::memcpy(&value, sample, sizeof(value));
        return static_cast<float>(static_cast<double>(value) / 2147483648.0);
    }
    default:
        return 0.0f;
    }
}

bool getFormatInfo(const WAVEFORMATEX *format, bool &isFloat)
{
    if (!format || format->nChannels == 0 || format->nBlockAlign == 0)
        return false;

    isFloat = format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    bool isPcm = format->wFormatTag == WAVE_FORMAT_PCM;

    if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
        format->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)) {
        const auto *extended = reinterpret_cast<const WAVEFORMATEXTENSIBLE *>(format);
        isFloat = IsEqualGUID(extended->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != FALSE;
        isPcm = IsEqualGUID(extended->SubFormat, KSDATAFORMAT_SUBTYPE_PCM) != FALSE;
    }

    if (!isFloat && !isPcm)
        return false;

    if (isFloat && format->wBitsPerSample != 32 && format->wBitsPerSample != 64)
        return false;

    return format->wBitsPerSample == 8 || format->wBitsPerSample == 16 ||
           format->wBitsPerSample == 24 || format->wBitsPerSample == 32 ||
           (isFloat && format->wBitsPerSample == 64);
}

float measurePacket(const BYTE *buffer, UINT32 frames, DWORD flags,
                    const WAVEFORMATEX *format, bool isFloat)
{
    if (!buffer || frames == 0 || (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0)
        return 0.0f;

    const UINT32 channels = format->nChannels;
    const UINT32 bytesPerSample = format->wBitsPerSample / 8;
    if (bytesPerSample == 0 || channels * bytesPerSample > format->nBlockAlign)
        return 0.0f;

    double sumSquares = 0.0;
    float peak = 0.0f;
    uint64_t sampleCount = 0;

    for (UINT32 frame = 0; frame < frames; ++frame) {
        const BYTE *frameData = buffer + static_cast<size_t>(frame) * format->nBlockAlign;
        for (UINT32 channel = 0; channel < channels; ++channel) {
            const BYTE *sample = frameData + static_cast<size_t>(channel) * bytesPerSample;
            const float value = decodeSample(sample, format->wBitsPerSample, isFloat);
            const float magnitude = std::abs(value);
            peak = std::max(peak, magnitude);
            sumSquares += static_cast<double>(value) * value;
            ++sampleCount;
        }
    }

    if (sampleCount == 0)
        return 0.0f;

    const float rms = static_cast<float>(std::sqrt(sumSquares / sampleCount));
    // Give quieter music a visible response while keeping loud passages bounded.
    const float weighted = std::max(rms * 3.2f, peak * 0.72f);
    return std::pow(std::clamp(weighted, 0.0f, 1.0f), 0.78f);
}

void relaxMeter(std::atomic<float> &meter, float target)
{
    const float current = meter.load(std::memory_order_relaxed);
    const float factor = target > current ? 0.48f : 0.11f;
    meter.store(std::clamp(current + (target - current) * factor, 0.0f, 1.0f),
                std::memory_order_relaxed);
}

} // namespace

AudioMeter::~AudioMeter()
{
    stop();
}

void AudioMeter::start()
{
    if (worker_.joinable())
        return;
    stopping_.store(false, std::memory_order_release);
    worker_ = std::thread(&AudioMeter::run, this);
}

void AudioMeter::stop()
{
    stopping_.store(true, std::memory_order_release);
    if (worker_.joinable())
        worker_.join();
    level_.store(0.0f, std::memory_order_relaxed);
}

float AudioMeter::level() const noexcept
{
    return level_.load(std::memory_order_relaxed);
}

void AudioMeter::run()
{
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitializeCom = SUCCEEDED(comResult);
    if (FAILED(comResult) && comResult != RPC_E_CHANGED_MODE) {
        while (!stopping_.load(std::memory_order_acquire)) {
            relaxMeter(level_, 0.0f);
            std::this_thread::sleep_for(100ms);
        }
        return;
    }

    while (!stopping_.load(std::memory_order_acquire)) {
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        ComPtr<IAudioClient> audioClient;
        ComPtr<IAudioCaptureClient> captureClient;
        WAVEFORMATEX *mixFormat = nullptr;
        HANDLE sampleEvent = nullptr;
        bool audioStarted = false;
        bool isFloat = false;

        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                      CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
        if (SUCCEEDED(hr))
            hr = enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device);
        if (SUCCEEDED(hr))
            hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                  reinterpret_cast<void **>(audioClient.GetAddressOf()));
        if (SUCCEEDED(hr))
            hr = audioClient->GetMixFormat(&mixFormat);

        if (SUCCEEDED(hr) && !getFormatInfo(mixFormat, isFloat))
            hr = AUDCLNT_E_UNSUPPORTED_FORMAT;

        if (SUCCEEDED(hr)) {
            sampleEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!sampleEvent)
                hr = HRESULT_FROM_WIN32(GetLastError());
        }

        if (SUCCEEDED(hr)) {
            const DWORD streamFlags =
                AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
            hr = audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags,
                                         0, 0, mixFormat, nullptr);
        }
        if (SUCCEEDED(hr))
            hr = audioClient->SetEventHandle(sampleEvent);
        if (SUCCEEDED(hr))
            hr = audioClient->GetService(IID_PPV_ARGS(&captureClient));
        if (SUCCEEDED(hr)) {
            hr = audioClient->Start();
            audioStarted = SUCCEEDED(hr);
        }

        if (FAILED(hr)) {
            if (mixFormat)
                CoTaskMemFree(mixFormat);
            if (sampleEvent)
                CloseHandle(sampleEvent);
            relaxMeter(level_, 0.0f);
            std::this_thread::sleep_for(900ms);
            continue;
        }

        while (!stopping_.load(std::memory_order_acquire)) {
            const DWORD waitResult = WaitForSingleObject(sampleEvent, 40);
            if (waitResult == WAIT_FAILED)
                break;

            float packetLevel = 0.0f;
            bool gotPacket = false;

            if (waitResult == WAIT_OBJECT_0) {
                UINT32 packetFrames = 0;
                while (SUCCEEDED(captureClient->GetNextPacketSize(&packetFrames)) &&
                       packetFrames > 0) {
                    BYTE *buffer = nullptr;
                    UINT32 frames = 0;
                    DWORD flags = 0;
                    UINT64 devicePosition = 0;
                    UINT64 qpcPosition = 0;
                    hr = captureClient->GetBuffer(&buffer, &frames, &flags,
                                                  &devicePosition, &qpcPosition);
                    if (FAILED(hr))
                        break;

                    const float measured = measurePacket(buffer, frames, flags,
                                                         mixFormat, isFloat);
                    packetLevel = std::max(packetLevel, measured);
                    gotPacket = true;
                    captureClient->ReleaseBuffer(frames);
                }
            }

            relaxMeter(level_, gotPacket ? packetLevel : 0.0f);
        }

        if (audioStarted)
            audioClient->Stop();
        if (mixFormat)
            CoTaskMemFree(mixFormat);
        if (sampleEvent)
            CloseHandle(sampleEvent);
        relaxMeter(level_, 0.0f);
    }

    level_.store(0.0f, std::memory_order_relaxed);
    if (uninitializeCom)
        CoUninitialize();
}

} // namespace ymgp
