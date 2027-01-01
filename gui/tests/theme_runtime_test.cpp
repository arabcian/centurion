// Isolated offscreen presentation and settings; no hardware access or real user config writes.
#include "../src/theme.h"
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QLabel>
#include <QLineEdit>
#include <QFile>
#include <QGroupBox>
#include <QImage>
#include <QSaveFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QByteArray>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "Failed: %s\n", #x); return 1; } } while (false)
class StyleProbe final : public QLabel {
public:
    using QLabel::QLabel;
    int changes = 0;
protected:
    void changeEvent(QEvent *event) override {
        if (event->type() == QEvent::StyleChange) ++changes;
        QLabel::changeEvent(event);
    }
};

// The panels as they are drawn, on both ends of the backdrop, in every palette: text keeps four fifths of the contrast
// it has on the window colour, and the slow gradient has no steps once the grain of single pixels is averaged out.
static bool panels(QApplication &app) {
    const auto mean = [](const QImage &image, int y) {
        std::array<double, 3> sum{};
        for (int x = 100; x < 356; ++x) {
            const QRgb c = image.pixel(x, y);
            sum[0] += qRed(c); sum[1] += qGreen(c); sum[2] += qBlue(c);
        }
        for (double &v : sum) v /= 256;
        return sum;
    };
    double worstKept = 9, worstStep = 0;
    QString worstAt;
    for (const auto &entry : theme::themes()) {
        if (!theme::applyLivePalette(app, entry.first)) continue;
        for (const char *tint : {"", "cpu", "gpu", "accent", "purple", "warn"}) for (const bool top : {true, false}) {
            QWidget ground;
            ground.setObjectName(QStringLiteral("ground"));
            ground.setStyleSheet(QStringLiteral("QWidget#ground { background: %1; }").arg((top ? theme::backdropTop() : theme::backdropBottom()).name()));
            auto *panel = new QGroupBox(&ground);
            panel->setProperty("tint", QString::fromLatin1(tint));
            ground.resize(460, 420);
            panel->setGeometry(10, 10, 440, 400);
            const QImage image = ground.grab().toImage().convertToFormat(QImage::Format_RGB32);
            const auto bright = mean(image, 60);
            const QColor surface(int(std::lround(bright[0])), int(std::lround(bright[1])), int(std::lround(bright[2])));
            if (surface == (top ? theme::backdropTop() : theme::backdropBottom())) { std::fprintf(stderr, "%s: no panel\n", qPrintable(entry.first)); return false; }
            for (const char *token : {theme::FG, theme::FG_DIM, theme::MUTED, theme::ACCENT, theme::OK, theme::WARN, theme::DANGER, theme::INFO, theme::PURPLE}) {
                const QColor ink(QString::fromLatin1(token));
                const double drawn = theme::contrastRatio(ink, surface), own = theme::contrastRatio(ink, QColor(QString::fromLatin1(theme::BG0)));
                worstKept = std::min(worstKept, drawn / own);
                if (drawn < 4.45 || drawn < own * 0.78) {
                    std::fprintf(stderr, "%s, tint '%s': %s has %.2f, %.2f on the window\n", qPrintable(entry.first), tint, token, drawn, own);
                    return false;
                }
            }
            // Between y - 12 and y + 12 the light changes at an even rate: the middle is the mean of both ends.
            const auto level = [&](int y, size_t c) { double sum = 0; for (int i = -2; i <= 2; ++i) sum += mean(image, y + i)[c]; return sum / 5; };
            for (int y = 60; y < 360; y += 3) for (size_t c = 0; c < 3; ++c)
                if (const double step = std::abs(level(y, c) - (level(y - 12, c) + level(y + 12, c)) / 2); step > worstStep) {
                    worstStep = step;
                    worstAt = QStringLiteral("%1, tint '%2', %3 of the backdrop, row %4, channel %5")
                                  .arg(entry.first, QString::fromLatin1(tint), top ? QStringLiteral("top") : QStringLiteral("bottom")).arg(y).arg(c);
                }
        }
    }
    std::printf("panels: least contrast kept %.2f, largest step %.2f (%s)\n", worstKept, worstStep, qPrintable(worstAt));
    return worstStep < 0.35;
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());
    // The drawing: rich unless plain was saved, and a saved choice shows at the next start only.
    {
        const QByteArray given = qgetenv("CENTURION_GRAPHICS");
        qunsetenv("CENTURION_GRAPHICS");
        theme::load();
        CHECK(theme::richGraphics() && theme::savedRichGraphics());
        CHECK(theme::saveRichGraphics(false));
        CHECK(theme::richGraphics() && !theme::savedRichGraphics());
        theme::load();
        CHECK(!theme::richGraphics());
        qputenv("CENTURION_GRAPHICS", "rich");
        theme::load();
        CHECK(theme::richGraphics() && !theme::savedRichGraphics());  // for this start only
        qunsetenv("CENTURION_GRAPHICS");
        CHECK(theme::saveRichGraphics(true));
        theme::load();
        CHECK(theme::richGraphics());
        // Somebody who had the Classic interface: its setting says nothing about the drawing.
        QSettings user(QSettings::IniFormat, QSettings::UserScope, "centurion", "gui");
        user.remove("ui/graphics");
        user.setValue("ui/mode", "classic");
        user.sync();
        theme::load();
        CHECK(theme::richGraphics() && theme::savedRichGraphics());
        if (!given.isEmpty()) qputenv("CENTURION_GRAPHICS", given);
        theme::load();
    }
    theme::setRestartGuard([] { return false; });
    theme::requestRestart();
    CHECK(!theme::restartRequested());
    theme::setRestartGuard({});
    CHECK(theme::saveCompactDensity(true));
    CHECK(!theme::compactDensity());
    theme::load(); CHECK(theme::compactDensity());
    CHECK(theme::saveCompactDensity(false)); theme::load(); CHECK(!theme::compactDensity());
    CHECK(theme::typographyPreference().points == theme::FONT_PT);
    CHECK(!theme::saveTypography({{}, {}, 100}));
    CHECK(!theme::saveTypography({QStringLiteral("bad;family"), {}, 9}));
    CHECK(theme::saveTypography({QStringLiteral("Missing font"), QStringLiteral("Missing fixed font"), 12}));
    CHECK(theme::typographyPreference().points == 12);
    CHECK(theme::typographyPreference().numericFamily == QStringLiteral("Missing fixed font"));
    CHECK(theme::saveTypography({}));
    CHECK(theme::saveTheme(QStringLiteral("oled-black"))); theme::load();
    CHECK(QByteArray(theme::BG0) == QByteArray("#000000"));
    const auto original = theme::paletteColors(QStringLiteral("graphite"));
    CHECK(original.size() == 19);
    auto custom = original;
    custom[8] = QStringLiteral("#aabbcc");
    CHECK(!theme::saveCustomPalette({QStringLiteral("#ffffff")}));
    CHECK(theme::saveCustomPalette(custom));
    auto malformed = custom;
    malformed[8] += QLatin1Char('\n');
    CHECK(!theme::validCustomPalette(malformed));
    CHECK(!theme::saveCustomPalette(malformed));
    CHECK(theme::paletteColors(QStringLiteral("custom")) == custom);
    malformed[8] = QStringLiteral("#aabbc");
    CHECK(!theme::saveCustomPalette(malformed));
    malformed[8] = QStringLiteral("#aabbcg");
    CHECK(!theme::saveCustomPalette(malformed));
    CHECK(theme::saveTheme(QStringLiteral("custom")));
    theme::load();
    CHECK(theme::currentTheme() == QStringLiteral("custom"));
    CHECK(QByteArray(theme::FG) == QByteArray("#aabbcc"));
    CHECK(theme::paletteColors(QStringLiteral("custom")) == custom);
    CHECK(theme::saveTheme(QStringLiteral("graphite")));
    theme::load();
    CHECK(theme::paletteColors(theme::currentTheme()) == original);
    const char *const address = theme::FG;
    for (int i=0; i<20; ++i) {
        CHECK(theme::saveTheme(i%2 ? QStringLiteral("graphite") : QStringLiteral("custom")));
        theme::load(); CHECK(theme::FG == address);
        CHECK(QByteArray(theme::FG) == (i%2 ? original[8] : custom[8]).toLatin1());
    }
    CHECK(theme::contrastRatio(QColor(Qt::black), QColor(Qt::white)) > 20.99);
    CHECK(theme::contrastRatio(QColor(Qt::black), QColor(Qt::black)) == 1.0);
    CHECK(theme::contrastChecks({}).isEmpty());
    for (const auto &entry : theme::themes()) {
        const auto checks = theme::contrastChecks(theme::paletteColors(entry.first));
        CHECK(!checks.isEmpty());
        bool selection = false, disabled = false;
        for (const auto &check : checks) {
            CHECK(check.ratio >= 1 && check.ratio <= 21.00001);
            if (check.role == QStringLiteral("Selection text")) { CHECK(check.ratio >= 4.5); selection = true; }
            if (check.exempt) disabled = true;
        }
        CHECK(selection && disabled);
    }
    auto lowContrast=original;
    for (int i : {8,9,10,11,12,13,14,15,17,18}) lowContrast[i]=lowContrast[2];
    const auto repaired=theme::repairPaletteContrast(lowContrast);
    CHECK(repaired.has_value());
    for (int i=0;i<8;++i) CHECK((*repaired)[i]==lowContrast[i]);
    CHECK((*repaired)[16]==lowContrast[16]);
    for (const auto &c:theme::contrastChecks(*repaired)) CHECK(c.exempt || c.ratio>=c.target);
    CHECK(theme::repairPaletteContrast(*repaired)==repaired);
    CHECK(!theme::repairPaletteContrast({}));
    auto impossible=lowContrast;
    impossible[0]=QStringLiteral("#ffffff"); impossible[1]=QStringLiteral("#000000"); impossible[2]=QStringLiteral("#808080");
    CHECK(!theme::repairPaletteContrast(impossible));
    for (const auto &entry:theme::themes()) {
        if (entry.first==QStringLiteral("custom")) continue;
        for(const auto &c:theme::contrastChecks(theme::paletteColors(entry.first))) CHECK(c.exempt || c.ratio>=c.target);
    }
    theme::apply(app);
    CHECK(panels(app));
    CHECK(theme::applyLivePalette(app,QStringLiteral("graphite")));
    QLabel label;
    QLineEdit draft;
    draft.setText(QStringLiteral("unchanged")); draft.setSelection(1,3);
    int calls=0; int nestedRejected=0;
    theme::bindPresentation(&label,[&] {
        ++calls; theme::setSheet(&label,QStringLiteral("color:%1").arg(theme::WARN));
        if(calls>1 && !theme::applyLivePalette(app,QStringLiteral("graphite"))) ++nestedRejected;
    });
    auto settingsBytes=[&] {
        QSettings s(QSettings::IniFormat,QSettings::UserScope,QStringLiteral("centurion"),QStringLiteral("gui"));
        QFile f(s.fileName()); return f.open(QIODevice::ReadOnly)?f.readAll():QByteArray{};
    };
    const QByteArray before=settingsBytes(); CHECK(!before.isEmpty());
    const quint64 initial=theme::revision();
    for (int i=0;i<20;++i) {
        const QString id=i%2?QStringLiteral("graphite"):QStringLiteral("pastel-mint-cream");
        CHECK(theme::applyLivePalette(app,id)); app.processEvents();
        CHECK(theme::profileAccent(QStringLiteral("performance"))==QString::fromLatin1(theme::DANGER));
        CHECK(theme::profileAccent(QStringLiteral("quiet"))==QString::fromLatin1(theme::INFO));
        CHECK(label.styleSheet()==QStringLiteral("color:%1").arg(theme::WARN));
        CHECK(draft.text()==QStringLiteral("unchanged") && draft.selectionStart()==1 && draft.selectedText()==QStringLiteral("nch"));
        CHECK(theme::revision()==initial+quint64(i)+1 && theme::lastLiveRefreshNanos()>=0);
    }
    CHECK(calls==21 && nestedRejected==20 && before==settingsBytes());
    int deletedCalls=0;
    auto *deleted=new QLabel;
    theme::bindPresentation(deleted,[&]{++deletedCalls;}); delete deleted;
    CHECK(theme::applyLivePalette(app,QStringLiteral("oled-black")) && deletedCalls==1);
    CHECK(!theme::applyLivePalette(app,QStringLiteral("not-a-theme")) && before==settingsBytes());
    CHECK(!theme::restartRequested());
    // Normal-shell preference APIs use the same snapshot as the visible palette.
    QWidget bound;
    int oldBinding=0, newBinding=0;
    theme::setLiveSheet(&bound,[&]{++oldBinding; return QStringLiteral("color:%1").arg(theme::WARN);});
    theme::setLiveSheet(&bound,[&]{++newBinding; return QStringLiteral("color:%1").arg(theme::OK);});
    const auto children=bound.children().size();
    draft.setText(QStringLiteral("draft")); draft.end(false); draft.insert(QStringLiteral(" edit"));
    CHECK(draft.isUndoAvailable());
    for(int i=0;i<20;++i) {
        const auto id=i%2?QStringLiteral("graphite"):QStringLiteral("pastel-mint-cream");
        CHECK(theme::applyLivePreference(app,id));
        CHECK(theme::currentTheme()==id);
        QSettings s(QSettings::IniFormat,QSettings::UserScope,QStringLiteral("centurion"),QStringLiteral("gui"));
        CHECK(s.value(QStringLiteral("theme")).toString()==id);
        CHECK(bound.styleSheet()==QStringLiteral("color:%1").arg(theme::OK));
        CHECK(bound.children().size()==children && draft.text()==QStringLiteral("draft edit"));
    }
    CHECK(oldBinding==1 && newBinding==21);
    draft.undo(); CHECK(draft.text()==QStringLiteral("draft"));
    CHECK(theme::applyLiveCustomPreference(app,custom));
    CHECK(theme::currentTheme()==QStringLiteral("custom"));
    CHECK(theme::paletteColors(QStringLiteral("custom"))==custom);
    // Depth used to multiply StyleChange deliveries on each switch. Check
    // work, not wall time, so this also runs on slow CI hosts.
    {
        QWidget root;
        QWidget *parent = &root;
        for (int i = 0; i < 12; ++i) parent = new QWidget(parent);
        StyleProbe leaf(parent);
        leaf.setText(QStringLiteral("nested"));
        root.show();
        app.processEvents();
        leaf.changes = 0;
        const auto previous = theme::revision();
        CHECK(theme::applyLiveCustomPreference(app, custom));
        CHECK(leaf.changes == 0 && theme::revision() == previous);
        auto edited = custom;
        edited[8] = QStringLiteral("#fedcba");
        CHECK(theme::applyLiveCustomPreference(app, edited));
        app.processEvents();
        CHECK(theme::revision() == previous + 1);
        CHECK(leaf.changes > 0 && leaf.changes <= 4);
        CHECK(leaf.palette().windowText().color() == QColor(edited[8]));
        CHECK(theme::applyLiveCustomPreference(app, custom));
        CHECK(leaf.palette().windowText().color() == QColor(custom[8]));
    }
    const auto committed=settingsBytes(); const auto committedRevision=theme::revision();
    CHECK(!theme::applyLiveCustomPreference(app,malformed));
    CHECK(!theme::applyLivePreference(app,QStringLiteral("not-a-theme")));
    CHECK(settingsBytes()==committed && theme::revision()==committedRevision);
    CHECK(theme::currentTheme()==QStringLiteral("custom") && QByteArray(theme::FG)==custom[8].toLatin1());
    CHECK(!theme::restartRequested());

    // An accent of the user's own: laid over every palette, readable on each, and gone without a trace.
    {
        CHECK(theme::applyLivePreference(app, QStringLiteral("graphite")) && theme::accentPreference().isEmpty());
        const auto before = settingsBytes(); const auto start = theme::revision();
        for (const char *bad : {"red", "#12345", "#12345g", "#112233;"}) CHECK(!theme::applyLiveAccent(app, QString::fromLatin1(bad)));
        CHECK(settingsBytes() == before && theme::revision() == start);
        const QString gold = QStringLiteral("#e0b968");
        CHECK(theme::applyLiveAccent(app, gold) && theme::revision() == start + 1);
        CHECK(theme::ACCENT == gold && theme::currentTheme() == QStringLiteral("graphite") && theme::accentPreference() == gold);
        CHECK(QByteArray(theme::FG) == original[8].toLatin1() && theme::paletteColors(QStringLiteral("graphite")) == original);
        CHECK(theme::applyLiveAccent(app, gold) && theme::revision() == start + 1);  // nothing to do
        int own = 0;
        for (const auto &entry : theme::themes()) {
            const auto raw = theme::paletteColors(entry.first);
            CHECK(theme::saveTheme(entry.first)); theme::load();
            CHECK(theme::currentTheme() == entry.first);
            for (const char *surface : {theme::BG0, theme::BG1, theme::BG2, theme::BG3, theme::BG4, theme::WELL})
                CHECK(theme::contrastRatio(QColor(theme::ACCENT), QColor(surface)) >= 4.5);
            CHECK(theme::contrastRatio(QColor(theme::ACCENT_SOFT), QColor(theme::BG2)) >= 3.0);
            if (theme::ACCENT == raw[11]) ++own;
        }
        CHECK(own <= 1);  // the custom palette of this test may have no room for it
        CHECK(theme::saveTheme(QStringLiteral("graphite"))); theme::load();
        CHECK(theme::ACCENT == gold && theme::applyLiveAccent(app, QString()));
        CHECK(theme::ACCENT == original[11] && theme::ACCENT_SOFT == original[12]);
        CHECK(!settingsBytes().contains("accent"));
    }

    const QString configDir = tmp.filePath(QStringLiteral("config"));
    const QString dataDir = tmp.filePath(QStringLiteral("data"));
    CHECK(QDir().mkpath(configDir));
    CHECK(QDir().mkpath(dataDir + QStringLiteral("/color-schemes")));
    qputenv("XDG_CONFIG_HOME", QFile::encodeName(configDir));
    qputenv("XDG_CONFIG_DIRS", QFile::encodeName(configDir));
    qputenv("XDG_DATA_HOME", QFile::encodeName(dataDir));
    qputenv("XDG_DATA_DIRS", QFile::encodeName(dataDir));
    qunsetenv("KDE_FULL_SESSION");
    const QString plasma = QStringLiteral("plasma");
    const auto hasPlasma = [&] {
        for (const auto &entry : theme::themes()) if (entry.first == plasma) return true;
        return false;
    };
    qputenv("XDG_CURRENT_DESKTOP", "GNOME");
    CHECK(!hasPlasma() && !theme::applyLivePreference(app, plasma));
    qputenv("XDG_CURRENT_DESKTOP", "KDE:Plasma");
    CHECK(hasPlasma());
    const QString globals = configDir + QStringLiteral("/kdeglobals");
    const auto write = [](const QString &path, const QByteArray &contents) {
        QSaveFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size() && file.commit();
    };
    CHECK(write(dataDir + QStringLiteral("/color-schemes/TestDark.colors"),
        "[Colors:Window]\nBackgroundNormal=24,25,26\nForegroundNormal=240,241,242\n"
        "[Colors:Selection]\nBackgroundNormal=115,196,232\n"));
    CHECK(write(globals, "[General]\nColorScheme=TestDark\nAccentColor=0,0,0,0\n"));
    CHECK(theme::applyLivePreference(app, plasma));
    theme::load();
    CHECK(theme::currentTheme() == plasma);
    CHECK(QByteArray(theme::BG0) == "#18191a" && QByteArray(theme::ACCENT) == "#73c4e8");
    const QByteArray followSettings = settingsBytes();
    const auto waitFor = [&](auto ready, int timeout = 3000) {
        QElapsedTimer timer;
        timer.start();
        do {
            app.processEvents();
            if (ready()) return true;
            QThread::msleep(10);
        } while (timer.elapsed() < timeout);
        return false;
    };
    CHECK(write(globals, "[General]\nColorScheme=TestDark\nAccentColor=190,210,145\n"));
    CHECK(waitFor([] { return QByteArray(theme::ACCENT) == "#bed291"; }));
    const quint64 darkRevision = theme::revision();
    CHECK(write(globals,
        "[General]\nColorScheme=TestDark\nAccentColor=61,174,233\n"
        "[Colors:Window]\nBackgroundNormal=245,246,247\nForegroundNormal=28,29,30\n"
        "[Colors:View]\nBackgroundNormal=255,255,255\n"
        "[Colors:Selection]\nBackgroundNormal=100,120,140\n"));
    CHECK(waitFor([] { return QByteArray(theme::BG0) == "#f5f6f7"; }));
    CHECK(theme::revision() == darkRevision + 1 && settingsBytes() == followSettings);
    CHECK(app.palette().window().color() == QColor("#f5f6f7"));
    CHECK(theme::contrastRatio(QColor(theme::ACCENT), QColor(theme::BG0)) >= 4.5);
    CHECK(draft.text() == QStringLiteral("draft"));
    CHECK(theme::applyLivePreference(app, QStringLiteral("graphite")));
    const quint64 fixedRevision = theme::revision();
    CHECK(write(globals, "[General]\nColorScheme=TestDark\n"));
    CHECK(!waitFor([&] { return theme::revision() != fixedRevision; }, 400));
    CHECK(QByteArray(theme::BG0) == original.at(0).toLatin1());
    return 0;
}
