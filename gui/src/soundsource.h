#pragma once
// Where the sound effects get their sound: PipeWire itself where it is the sound server, else `parec`.
// It hears what the default output plays or, only when asked to, the default microphone or line input. The sound lives in
// memory for a quarter of a second and goes nowhere.
// CENTURION_AUDIO_BACKEND=parec leaves PipeWire out.
#include "roomgate.h"
#include <QByteArray>
#include <QObject>
#include <QProcess>
#include <memory>

class SoundSource : public QObject {
    Q_OBJECT
public:
    explicit SoundSource(QObject *parent = nullptr);
    ~SoundSource() override;

    enum class Input { Playback, Microphone };

    static bool available();
    /// PipeWire is this computer's sound server and Centurion was built to read it.
    static bool native();
    /// What is not there now can still come: the sound server may be starting.
    static bool mayAppear();

    void start();
    void stop();
    /// Another input. A running source goes on with it.
    void setInput(Input input);
    Input input() const { return input_; }
    /// Started and not ended yet; after stop() until parec is gone.
    bool running() const;
    /// Waits at most `ms` for parec to go after stop().
    void waitForEnd(int ms);

    /// The whole samples (stereo, 16 bit, 48 kHz) that came since the last call, at most a quarter of a second.
    QByteArray take();
    /// While resting nothing is reported but heard(), once, when something plays again.
    void rest(bool on);

    /// The source works. It may still be silent.
    Q_SIGNAL void ready();
    /// New samples (parec only: PipeWire's wait until they are taken).
    Q_SIGNAL void arrived();
    Q_SIGNAL void heard();
    /// The source ended without stop(), or could not start at all.
    Q_SIGNAL void lost(bool started);
    /// parec is gone after stop().
    Q_SIGNAL void stopped();

private:
    void open();
    void startParec();
    void readParec();
    QByteArray cleaned(QByteArray pcm);
    int gate() const;

    QProcess parec_;
    QByteArray pcm_;
    Input input_ = Input::Playback;
    lighting::RoomGate room_;
    bool reopen_ = false;  // once parec is gone
    bool wanted_ = false, ready_ = false, resting_ = false;
    class Native;
    std::unique_ptr<Native> native_;
};
