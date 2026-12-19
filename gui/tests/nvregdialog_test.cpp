// NVIDIA → Driver options on the real NvRegDialog, without root or a driver: tune-helper's
// nvreg_describe is a script printing a fixed reply, and privileged::run records the request
// instead of running anything. Checks that only the options the user changed are sent (each with
// the value read from Centurion's file), that Enter never writes, and that unreviewed (discovered)
// options stay read-only until the user unlocks them.
// Plain asserts (no QtTest dependency); runs on the offscreen platform.
#include "../src/nvregdialog.h"
#include "../src/privileged.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <cstdio>
#include <utility>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

// ── privileged stand-ins: requests are recorded, nothing runs as root ──────
namespace {
QString describeHelper;
QList<QJsonObject> requests;
privileged::Callback pendingReply;
}
namespace privileged {
QString helperPath(const QString &relative) {
    return relative == QLatin1String("tune-helper") ? describeHelper : QStringLiteral("/nonexistent-centurion-test/") + relative;
}
QString Result::message() const { return error; }
void run(const QString &, const QJsonObject &payload, QObject *, Callback cb, int) {
    requests.append(payload);
    pendingReply = std::move(cb);
}
}  // namespace privileged

struct NvRegDialogTestAccess {
    NvRegDialog &d;
    bool loaded() const { return !d.busy_ && !d.rows_.isEmpty(); }
    const NvRegDialog::Row &row(const QString &name) const {
        for (const auto &r : d.rows_) if (r.name == name) return r;
        std::fprintf(stderr, "no row %s\n", qPrintable(name));
        std::abort();
    }
    QComboBox *combo(const QString &name) const { return row(name).combo; }
    QLineEdit *edit(const QString &name) const { return row(name).edit; }
    QPushButton *apply() const { return d.apply_; }
    QCheckBox *unreviewed() const { return d.unreviewed_; }
    QString status() const { return d.status_->text(); }
};

static bool waitFor(const std::function<bool()> &done, int ms = 8000) {
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return true;
}

// Answers the next modal message box with `button`; records its text and whether No was the default.
// Stops waiting once `armed` is cleared.
struct Prompts { QStringList texts; bool defaultNo = true, armed = true; };
static void answerNext(QMessageBox::StandardButton button, Prompts *seen) {
    QTimer::singleShot(10, [=] {
        if (!seen->armed) return;
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) { answerNext(button, seen); return; }
        seen->armed = false;
        seen->texts << box->text();
        seen->defaultNo = seen->defaultNo && box->defaultButton() == box->button(QMessageBox::No);
        box->button(button)->click();
    });
}

static QJsonObject param(const char *name, const char *kind, bool reviewed, const QJsonValue &centurion,
                         const QJsonArray &sources, const QJsonValue &options = {}) {
    return QJsonObject{{"module", "nvidia"}, {"name", name}, {"kind", kind}, {"reviewed", reviewed},
                       {"desc", "fixture"}, {"centurion", centurion}, {"sources", sources}, {"options", options}};
}

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);

    QTemporaryDir dir;
    const QString file = QStringLiteral("/etc/modprobe.d/zz-centurion-nvidia.conf");
    const QJsonObject describe{{"ok", true}, {"can_write", true}, {"loaded", true}, {"file", file},
        {"unavailable_saved", QJsonArray{}}, {"params", QJsonArray{
            param("NVreg_EnableMSI", "bool", true, "1", {QJsonObject{{"source", file}, {"value", "1"}}}),
            param("NVreg_DynamicPowerManagement", "choice", true, QJsonValue::Null,
                  {QJsonObject{{"source", "/etc/modprobe.d/nvidia.conf"}, {"value", "0x02"}}},
                  QJsonArray{QJsonArray{"0x00", "off"}, QJsonArray{"0x02", "fine"}, QJsonArray{"0x03", "auto"}}),
            param("NVreg_TemporaryFilePath", "path", true, "/var/tmp", {QJsonObject{{"source", file}, {"value", "/var/tmp"}}}),
            param("NVreg_Discovered", "scalar", false, "5", {QJsonObject{{"source", file}, {"value", "5"}}}),
            param("NVreg_DiscoveredFlag", "bool", false, QJsonValue::Null, {}),
        }}};
    QFile reply(dir.filePath("describe.json"));
    CHECK(reply.open(QIODevice::WriteOnly));
    reply.write(QJsonDocument(describe).toJson(QJsonDocument::Compact));
    reply.close();
    describeHelper = dir.filePath("tune-helper");
    QFile script(describeHelper);
    CHECK(script.open(QIODevice::WriteOnly));
    script.write(QStringLiteral("#!/bin/sh\ncat >/dev/null\ncat '%1'\n").arg(reply.fileName()).toUtf8());
    script.close();
    script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

    NvRegDialog dialog;
    NvRegDialogTestAccess t{dialog};
    dialog.show();
    CHECK(waitFor([&] { return t.loaded(); }));

    // Nothing changed: nothing to apply, and Apply is not the dialog's default button.
    CHECK(!t.apply()->isEnabled());
    for (const QPushButton *b : dialog.findChildren<QPushButton *>()) CHECK(!b->isDefault());
    // Unreviewed options are read-only until unlocked; reviewed ones are editable.
    CHECK(!t.unreviewed()->isChecked());
    CHECK(!t.edit("NVreg_Discovered")->isEnabled());
    CHECK(!t.combo("NVreg_DiscoveredFlag")->isEnabled());
    CHECK(t.combo("NVreg_EnableMSI")->isEnabled() && t.edit("NVreg_TemporaryFilePath")->isEnabled());

    // Enter in a field (pressed to confirm a value) never starts a write.
    Prompts stray;
    QLineEdit *path = t.edit("NVreg_TemporaryFilePath");
    path->setFocus();
    path->setText(QStringLiteral("/var/tmp/x"));
    CHECK(t.apply()->isEnabled());
    answerNext(QMessageBox::No, &stray);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(path, &enter);
    waitFor([&] { return !stray.texts.isEmpty(); }, 500);  // a wrongly opened prompt would be answered here
    stray.armed = false;
    CHECK(stray.texts.isEmpty());
    CHECK(requests.isEmpty());
    CHECK(t.edit("NVreg_TemporaryFilePath") == path);  // not reloaded either: the edit is still there
    path->setText(QStringLiteral("/var/tmp"));
    CHECK(!t.apply()->isEnabled());  // back to the file's value: nothing to write

    // A change and its undo; then two real changes.
    QComboBox *msi = t.combo("NVreg_EnableMSI");
    msi->setCurrentIndex(msi->findData(QStringLiteral("0")));
    CHECK(t.apply()->isEnabled());
    msi->setCurrentIndex(msi->findData(QStringLiteral("1")));
    CHECK(!t.apply()->isEnabled());
    msi->setCurrentIndex(msi->findData(QStringLiteral("0")));
    QComboBox *rtd3 = t.combo("NVreg_DynamicPowerManagement");
    rtd3->setCurrentIndex(rtd3->findData(QStringLiteral("0x03")));

    // Declined: nothing written, the changes stay pending.
    Prompts declined;
    answerNext(QMessageBox::No, &declined);
    t.apply()->click();
    CHECK(declined.texts.size() == 1);
    CHECK(declined.defaultNo);
    CHECK(requests.isEmpty());
    CHECK(t.apply()->isEnabled());
    const QString list = declined.texts.value(0);
    CHECK(list.contains(QStringLiteral("NVreg_EnableMSI (nvidia): 1 → 0")));
    CHECK(list.contains(QStringLiteral("NVreg_DynamicPowerManagement (nvidia): not set → 0x03")));
    CHECK(!list.contains(QStringLiteral("NVreg_TemporaryFilePath")) && !list.contains(QStringLiteral("NVreg_Discovered")));
    CHECK(!list.contains(QStringLiteral("Discovered options have type checks only")));

    // Confirmed: exactly the two changed options, each with the value read from the file.
    Prompts confirmed;
    answerNext(QMessageBox::Yes, &confirmed);
    t.apply()->click();
    CHECK(requests.size() == 1);
    const QJsonObject sent = requests.value(0);
    CHECK(sent.value("op").toString() == QLatin1String("nvreg_set"));
    CHECK(!sent.contains("values"));
    const QJsonObject changes = sent.value("changes").toObject();
    CHECK(changes.keys() == (QStringList{"NVreg_DynamicPowerManagement", "NVreg_EnableMSI"}));
    CHECK(changes.value("NVreg_EnableMSI").toObject() == (QJsonObject{{"from", "1"}, {"to", "0"}}));
    CHECK(changes.value("NVreg_DynamicPowerManagement").toObject() == (QJsonObject{{"from", ""}, {"to", "0x03"}}));
    CHECK(!t.apply()->isEnabled());  // busy until the helper answers
    std::exchange(pendingReply, {})({true, QJsonObject{{"ok", true}, {"written", 4}, {"changed", 2}}, {}});
    CHECK(t.status().startsWith(QStringLiteral("Changed 2 option(s); Centurion’s file now sets 4.")));
    CHECK(waitFor([&] { return t.loaded(); }));  // reloaded from the (unchanged) fixture
    CHECK(!t.apply()->isEnabled());

    // Unlocking makes discovered options editable; locking again discards their edits.
    t.unreviewed()->setChecked(true);
    QLineEdit *discovered = t.edit("NVreg_Discovered");
    CHECK(discovered->isEnabled() && t.combo("NVreg_DiscoveredFlag")->isEnabled());
    discovered->setText(QStringLiteral("6"));
    CHECK(t.apply()->isEnabled());
    t.unreviewed()->setChecked(false);
    CHECK(discovered->text() == QLatin1String("5") && !discovered->isEnabled());
    CHECK(!t.apply()->isEnabled());

    // A discovered option is written only after the extra warning, alone.
    t.unreviewed()->setChecked(true);
    discovered->setText(QStringLiteral("6"));
    Prompts warned;
    answerNext(QMessageBox::Yes, &warned);
    t.apply()->click();
    CHECK(warned.texts.size() == 1 && warned.texts.value(0).contains(QStringLiteral("Discovered options have type checks only")));
    CHECK(requests.size() == 2);
    CHECK(requests.value(1).value("changes").toObject()
          == (QJsonObject{{"NVreg_Discovered", QJsonObject{{"from", "5"}, {"to", "6"}}}}));

    // A refused write keeps the change pending and Apply available.
    std::exchange(pendingReply, {})({true, QJsonObject{{"ok", false}, {"error", "refused"}}, {}});
    CHECK(t.apply()->isEnabled());

    if (failures) std::fprintf(stderr, "%d check(s) failed\n", failures);
    else std::puts("PASS: NVIDIA driver options write only what the user changed");
    return failures ? 1 : 0;
}
