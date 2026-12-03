#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QObject>
#include <QString>

#include <memory>
#include <optional>

class QTimer;

struct SoundOutputDevice {
    QString id;
    QString name;
    bool operator==(const SoundOutputDevice&) const = default;
};
Q_DECLARE_METATYPE(SoundOutputDevice)

struct AudioLevels {
    QString deviceId;
    std::optional<int> volumePercent;
    std::optional<int> peakPercent;
    std::optional<bool> muted;
    QString deviceName;
    bool operator==(const AudioLevels&) const = default;
};
Q_DECLARE_METATYPE(AudioLevels)

// Monitors the selected Windows playback device on the audio thread.
class WindowsAudioLevels final : public QObject {
    Q_OBJECT
public:
    WindowsAudioLevels();
    ~WindowsAudioLevels() override;
    void listOutputDevices();
    void selectOutputDevice(const QString& deviceId);
    void setMonitoring(bool enabled);
    void setVolume(const QString& deviceId, int percent);
    void stepSpeakerVolume(bool increase);
    void setMuted(const QString& deviceId, bool muted);

signals:
    void outputDevicesListed(const QList<SoundOutputDevice>& devices);
    void levelsChanged(const AudioLevels& levels);
    void writeFailed();

private:
    struct PlaybackDevice;
    bool ensureDevice();
    void poll();
    void publish(bool force = false);

    std::unique_ptr<PlaybackDevice> device_;
    QString selectedOutputId_;
    bool initializedCom_ = false;
    QTimer* timer_;
    QElapsedTimer lastDeviceCheck_;
};
