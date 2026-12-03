#pragma once

#include "windows/WindowsAudioLevels.h"
#include <QWidget>

class QLabel;
class QProgressBar;
class QSlider;
class QToolButton;

class AudioLevelControl final : public QWidget {
    Q_OBJECT
public:
    explicit AudioLevelControl(QWidget* parent);
    void setLevels(const AudioLevels& levels);

signals:
    void volumeRequested(const QString& deviceId, int percent);
    void muteRequested(const QString& deviceId, bool muted);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void updateDeviceLabel();
    void syncSlider();
    void syncMuteControl();

    AudioLevels levels_;
    QString dragDeviceId_;
    QToolButton* muteButton_;
    QLabel* percent_;
    QLabel* deviceLabel_;
    QSlider* slider_;
    QProgressBar* peak_;
};
