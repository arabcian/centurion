// BIOS timing editor (MemoryDialog::openEditor) without root or an EFI variable: privileged::run
// answers aod_get with fixed fields and records the write request. A stored value outside the
// editable range must be shown as it is and must not be sent unless the user changes it.
// Plain asserts (no QtTest dependency); runs on the offscreen platform.
#include "../src/memorydialog.h"
#include "../src/prewrite.h"
#include "../src/privileged.h"
#include "../src/userhelper.h"

#include <QApplication>
#include <QCheckBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <cstdio>
#include <cstdlib>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

// ── stand-ins: requests are recorded, nothing runs as root ─────────────────
static QList<QJsonObject> writes;

namespace privileged {
QString helperPath(const QString &relative) { return relative; }
QString Result::message() const { return error; }
void run(const QString &, const QJsonObject &payload, QObject *, Callback cb, int) {
    if (payload.value("op") == QLatin1String("aod_set")) { writes.append(payload); return; }
    if (payload.value("memory") != QLatin1String("aod_get")) return;
    auto field = [](const char *name, bool manual, int value, int min, int max) {
        return QJsonObject{{"name", name}, {"manual", manual}, {"value", value}, {"min", min}, {"max", max}};
    };
    Result r;
    r.reached = true;
    r.json = QJsonObject{{"ok", true}, {"fields", QJsonArray{
        field("tRTP", true, 16, 6, 31), field("tWrWrSd", true, 18, 1, 15), field("tFAW", false, 0, 16, 80)}}};
    cb(r);
}
}  // namespace privileged
namespace prewrite {
void backupThen(const QString &, QObject *, std::function<void()> go) { go(); }
}
namespace userhelper {
void run(const QJsonObject &, QObject *, Callback, int) {}
}

static QPushButton *button(QWidget *w, const QString &text) {
    for (auto *b : w->findChildren<QPushButton *>()) if (b->text() == text) return b;
    std::fprintf(stderr, "no button %s\n", qPrintable(text));
    std::abort();
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    MemoryDialog dialog(QStringLiteral("helper"));
    button(&dialog, QStringLiteral("Edit timings…"))->click();   // hidden on other machines, still wired
    auto *editor = dialog.findChild<QDialog *>(QStringLiteral("editMemoryTimings"));
    if (!editor) { std::fprintf(stderr, "FAIL: editor did not open\n"); return 1; }
    auto spin = [&](const QString &name) {
        for (auto *l : editor->findChildren<QLabel *>())
            if (l->text() == name || l->text() == name + "  (auto)")
                if (auto *s = qobject_cast<QSpinBox *>(l->buddy())) return s;
        std::fprintf(stderr, "no field %s\n", qPrintable(name));
        std::abort();
    };
    auto *write = button(editor, QStringLiteral("Write to BIOS"));
    editor->findChild<QCheckBox *>()->setChecked(true);

    CHECK(spin("tWrWrSd")->value() == 18);
    CHECK(spin("tFAW")->value() == 0);
    CHECK(spin("tRTP")->maximum() == 31);

    // Only the field the user touched is written.
    spin("tRTP")->setValue(17);
    write->click();
    CHECK(writes.size() == 1);
    CHECK(writes.value(0).value("values").toObject() == (QJsonObject{{"tRTP", 17}}));

    // Bringing the stored value back into the range is still possible.
    write->setEnabled(true);
    spin("tWrWrSd")->setValue(15);
    write->click();
    CHECK(writes.value(1).value("values").toObject() == (QJsonObject{{"tRTP", 17}, {"tWrWrSd", 15}}));

    if (!failures) std::puts("memorydialog: ok");
    return failures ? 1 : 0;
}
