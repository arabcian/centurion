#pragma once
#include "testingmodel.h"
#include <QWidget>
#include <functional>

class QLabel;
class QPushButton;
class QTreeWidget;

/// The Presets tab of Health → Misc: the settings in effect, the saved sets of them, and the one root loads at startup
/// (centurion_helpers::testing_presets). The values always come from root's journal, never from here.
class TestingPresets : public QWidget {
    Q_OBJECT
public:
    explicit TestingPresets(QWidget *parent = nullptr);
    /// `log` is the journal now. Reads the saved presets and what became of the startup preset.
    void refresh(const healthtesting::ChangeLog &log);
    /// Writing to hardware is allowed and nothing else is running.
    void setWritable(bool writable);
    bool operationActive() const { return busy_; }

Q_SIGNALS:
    /// The journal or `operationActive` may have changed.
    void changed();

private:
    void save();
    void apply();
    void toggleBoot();
    void remove();
    void request(const char *helper, const QJsonObject &payload, std::function<QString(const QJsonObject &)> done);
    void updateButtons();
    QString selected() const;
    QJsonObject preset(const QString &name) const;

    QTreeWidget *effect_, *presets_;
    QPushButton *save_, *apply_, *boot_, *delete_;
    QLabel *status_;
    QJsonObject store_;
    bool writable_ = false, busy_ = false;
};
