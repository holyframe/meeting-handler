#include "WindowsAudioLevels.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <wrl/client.h>
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <QTimer>

using Microsoft::WRL::ComPtr;

namespace {
QString endpointId(IMMDevice* device) {
    LPWSTR rawId = nullptr;
    if (device) device->GetId(&rawId);
    const auto id = rawId ? QString::fromWCharArray(rawId) : QString{};
    ::CoTaskMemFree(rawId);
    return id;
}

QString endpointName(IMMDevice* device) {
    ComPtr<IPropertyStore> properties;
    if (FAILED(device->OpenPropertyStore(STGM_READ, properties.GetAddressOf()))) return {};
    PROPVARIANT value{};
    QString name;
    if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR)
        name = QString::fromWCharArray(value.pwszVal);
    ::PropVariantClear(&value);
    return name;
}

bool isActiveOutput(const ComPtr<IMMDevice>& device) {
    DWORD state = 0;
    ComPtr<IMMEndpoint> endpoint;
    EDataFlow flow{};
    return device && SUCCEEDED(device->GetState(&state)) && state == DEVICE_STATE_ACTIVE &&
           SUCCEEDED(device.As(&endpoint)) && SUCCEEDED(endpoint->GetDataFlow(&flow)) && flow == eRender;
}
}

struct WindowsAudioLevels::PlaybackDevice {
    ComPtr<IMMDeviceEnumerator> enumerator;
    QString id;
    QString name;
    ComPtr<IAudioEndpointVolume> volume;
    ComPtr<IAudioMeterInformation> meter;
    AudioLevels lastPublished;

    IMMDeviceEnumerator* deviceEnumerator() {
        if (!enumerator)
            ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                               IID_PPV_ARGS(enumerator.GetAddressOf()));
        return enumerator.Get();
    }

    void refresh(const QString& selectedId) {
        ComPtr<IMMDevice> device;
        if (auto* source = deviceEnumerator()) {
            HRESULT result;
            if (selectedId.isEmpty()) {
                result = source->GetDefaultAudioEndpoint(eRender, eConsole, device.GetAddressOf());
            } else {
                result = source->GetDevice(reinterpret_cast<LPCWSTR>(selectedId.utf16()), device.GetAddressOf());
                if (!isActiveOutput(device)) device.Reset();
            }
            if (FAILED(result) && result != E_NOTFOUND) enumerator.Reset();
        }
        const auto nextId = endpointId(device.Get());
        if (nextId != id) {
            volume.Reset();
            meter.Reset();
            id = nextId;
        }
        name = id.isEmpty() ? QString{} : endpointName(device.Get());
        if (id.isEmpty()) return;
        if (!volume) device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                     reinterpret_cast<void**>(volume.GetAddressOf()));
        if (!meter) device->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(meter.GetAddressOf()));
    }

    AudioLevels read() {
        AudioLevels levels;
        levels.deviceId = id;
        levels.deviceName = name;
        float scalar = 0;
        if (volume) {
            if (SUCCEEDED(volume->GetMasterVolumeLevelScalar(&scalar)))
                levels.volumePercent = qBound(0, qRound(scalar * 100), 100);
            BOOL muted = FALSE;
            if (SUCCEEDED(volume->GetMute(&muted))) levels.muted = muted != FALSE;
            if (!levels.volumePercent && !levels.muted.has_value()) volume.Reset();
        }
        if (meter) {
            if (SUCCEEDED(meter->GetPeakValue(&scalar)))
                levels.peakPercent = qBound(0, qRound(scalar * 100), 100);
            else
                meter.Reset();
        }
        return levels;
    }
};

WindowsAudioLevels::WindowsAudioLevels() : timer_(new QTimer(this)) {
    timer_->setInterval(100);
    connect(timer_, &QTimer::timeout, this, &WindowsAudioLevels::poll);
}

WindowsAudioLevels::~WindowsAudioLevels() {
    device_.reset();
    if (initializedCom_) ::CoUninitialize();
}

bool WindowsAudioLevels::ensureDevice() {
    if (!device_) {
        const HRESULT result = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(result) && result != RPC_E_CHANGED_MODE) return false;
        initializedCom_ = SUCCEEDED(result);
        device_ = std::make_unique<PlaybackDevice>();
    }
    return true;
}

void WindowsAudioLevels::listOutputDevices() {
    QList<SoundOutputDevice> devices;
    auto* source = ensureDevice() ? device_->deviceEnumerator() : nullptr;
    ComPtr<IMMDeviceCollection> outputs;
    UINT count = 0;
    if (source && SUCCEEDED(source->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, outputs.GetAddressOf())) &&
        SUCCEEDED(outputs->GetCount(&count))) {
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> output;
            if (FAILED(outputs->Item(i, output.GetAddressOf()))) continue;
            const QString id = endpointId(output.Get());
            if (id.isEmpty()) continue;
            const QString name = endpointName(output.Get());
            devices.append({id, name.isEmpty() ? id : name});
        }
    }
    emit outputDevicesListed(devices);
}

void WindowsAudioLevels::selectOutputDevice(const QString& deviceId) {
    selectedOutputId_ = deviceId;
    if (device_) {
        device_->refresh(selectedOutputId_);
        publish(true);
    }
}

void WindowsAudioLevels::setMonitoring(bool enabled) {
    if (!enabled) {
        timer_->stop();
        return;
    }
    if (!ensureDevice()) return;
    lastDeviceCheck_.invalidate();
    poll();
    timer_->start();
}

void WindowsAudioLevels::poll() {
    if (!lastDeviceCheck_.isValid() || lastDeviceCheck_.elapsed() >= 1000) {
        device_->refresh(selectedOutputId_);
        lastDeviceCheck_.start();
    }
    publish();
}

void WindowsAudioLevels::publish(bool force) {
    const AudioLevels levels = device_->read();
    if (force || levels != device_->lastPublished) {
        device_->lastPublished = levels;
        emit levelsChanged(levels);
    }
}

void WindowsAudioLevels::setVolume(const QString& deviceId, int percent) {
    if (!device_ || deviceId.isEmpty()) return;
    // A headset can change between displaying the slider and releasing it.
    device_->refresh(selectedOutputId_);
    if (device_->volume && device_->id == deviceId &&
        FAILED(device_->volume->SetMasterVolumeLevelScalar(qBound(0, percent, 100) / 100.0f, nullptr)))
        emit writeFailed();
    // Hardware can round or reject a write. Always return the actual setting.
    publish(true);
}

void WindowsAudioLevels::stepSpeakerVolume(bool increase) {
    if (!device_) {
        emit writeFailed();
        return;
    }
    device_->refresh(selectedOutputId_);
    if (!device_->volume || FAILED(increase ? device_->volume->VolumeStepUp(nullptr)
                                            : device_->volume->VolumeStepDown(nullptr)))
        emit writeFailed();
    publish(true);
}

void WindowsAudioLevels::setMuted(const QString& deviceId, bool muted) {
    if (!device_ || deviceId.isEmpty()) return;
    device_->refresh(selectedOutputId_);
    const bool applied = device_->id == deviceId && device_->volume &&
                         SUCCEEDED(device_->volume->SetMute(muted ? TRUE : FALSE, nullptr));
    publish(true);
    if (!applied || device_->lastPublished.muted != muted) emit writeFailed();
}
