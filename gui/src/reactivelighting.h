#pragma once

#include "lightingframes.h"
#include "sensorgraph.h"
#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <memory>

class LightingAccess;
class QMenu;
class QWidget;
class ScreenPortal;

class ReactiveLighting : public QObject {
    Q_OBJECT
public:
    explicit ReactiveLighting(LightingAccess &access, QObject *parent = nullptr);
    ~ReactiveLighting() override;
    QWidget *controls(QWidget *parent);
    void addMenuActions(QMenu *menu);
    /// Resumes the last effect after the user unlocks keyboard lighting.
    void restoreSaved();

    Q_SIGNAL void failed(const QString &error);

private:
    using Mode = lighting::LiveMode;
    struct ScreenCapture;

    void select(Mode mode);
    void remember(Mode mode);
    void start(Mode mode);
    void stop(const QString &status);
    void startHelper();
    void readHelper();
    void readAudio();
    bool frameDue() const;
    double frameSeconds();
    std::optional<double> paletteTurns() const;
    void renderAudio();
    bool submitFrame(const QByteArray &frame);
    void captureScreen();
    void startPortal();
    void screenImage(const QImage &image);
    void renderScreen();
    void finishShutdown();
    QString audioTool() const;
    bool screenAvailable() const;
    bool modeAvailable(Mode mode) const;
    bool canSelect(Mode mode) const;
    QList<QPair<Mode, QString>> modes() const;
    bool stopping() const {
        return mode_ == Mode::Off &&
            (helper_->state() != QProcess::NotRunning || audio_.state() != QProcess::NotRunning);
    }

    Q_SIGNAL void changed();

    LightingAccess &access_;
    SensorGraph *const graph_;
    QProcess *const helper_ = new QProcess;
    QProcess audio_;
    QTimer startup_;
    QTimer tick_;
    QTimer stopTimer_;
    QTimer restore_;
    QElapsedTimer lastAudio_;
    QElapsedTimer lastSignal_;
    QElapsedTimer lastRender_;
    QElapsedTimer screenRate_;
    QElapsedTimer paletteClock_;
    bool rotateColors_;
    bool screenDirty_ = false;
    lighting::AudioLevels levels_;
    lighting::MotionHistory motion_;
    std::unique_ptr<ScreenCapture> screen_;
    ScreenPortal *portal_ = nullptr;
    lighting::LampLayout layout_;
    QByteArray reply_, pcm_, previousFrame_;
    QImage captured_;
    QString status_;
    Mode mode_ = Mode::Off;
    Mode saved_ = Mode::Off;
    int restoreAttempts_ = 0;
    quint64 streamSession_ = 0; // Lighting access session that authorized start.
    bool userStream_ = false;
};
