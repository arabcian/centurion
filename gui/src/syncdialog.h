#pragma once

#include <QByteArray>
#include <QDialog>
#include <QProcess>

class QLabel;
class QSlider;

/// Plays a steady click and moves the light against it until both fall together. The keyboard flashes with every click
/// for as long as this is open: the click goes the whole way of any music, out of the speakers and through the monitor.
class SyncDialog final : public QDialog {
    Q_OBJECT
public:
    /// How far the light can be moved, in ms. Later is the longer way: wireless headphones play late.
    static constexpr int Earliest = -100, Latest = 400;
    static constexpr int ClicksPerMinute = 100;

    explicit SyncDialog(QWidget *parent = nullptr);
    ~SyncDialog() override;
    /// The output the light is set for and where it stands now.
    void setOutput(const QString &title, int offset);
    /// Whether the light follows the click yet.
    void setFollowing(bool following);
    /// Two clicks, interleaved stereo of 16 bit at 48 kHz, to be played round and round.
    static QByteArray clicks();

    /// The slider was moved.
    Q_SIGNAL void moved(int offset);

private:
    void feed();
    QProcess player_;
    QByteArray sound_;
    QLabel *output_, *state_, *value_;
    QSlider *slider_;
    int following_ = -1;
};
