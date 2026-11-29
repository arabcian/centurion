#pragma once

#include "lightingframes.h"
#include <QElapsedTimer>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <memory>

class QIcon;
class QMenu;
class QWidget;

class ReactiveLighting : public QObject {
    Q_OBJECT
public:
    explicit ReactiveLighting(QObject *parent = nullptr);
    ~ReactiveLighting() override;
    QWidget *controls(QWidget *parent);
    void addMenuActions(QMenu *menu, const QIcon &icon);

    Q_SIGNAL void failed(const QString &error);

private:
    using Mode = lighting::LiveMode;
    struct ScreenCapture;

    void start(Mode mode);
    void stop(const QString &status);
    void startHelper();
    void readHelper();
    void readAudio();
    bool submitFrame(const QByteArray &frame);
    void captureScreen();
    void screenImage(const QImage &image);
    void finishShutdown();
    QString audioTool() const;
    bool screenAvailable() const;
    bool modeAvailable(Mode mode) const;
    QList<QPair<Mode, QString>> modes() const;
    bool stopping() const {
        return mode_ == Mode::Off &&
            (helper_->state() != QProcess::NotRunning || audio_.state() != QProcess::NotRunning);
    }

    Q_SIGNAL void changed();

    QProcess *const helper_ = new QProcess;
    QProcess audio_;
    QTimer startup_;
    QTimer tick_;
    QTimer stopTimer_;
    QElapsedTimer lastAudio_;
    QElapsedTimer lastSignal_;
    QElapsedTimer lastFrame_;
    QElapsedTimer screenRate_;
    QElapsedTimer effectTime_;
    lighting::AudioLevels levels_;
    lighting::MotionHistory motion_;
    std::unique_ptr<ScreenCapture> screen_;
    lighting::LampLayout layout_;
    QByteArray reply_, pcm_, previousFrame_;
    QImage captured_;
    QString status_;
    Mode mode_ = Mode::Off;
    bool retryWithAuthorization_ = false;
    bool usingPkexec_ = false;
};
