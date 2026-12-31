// The pages, the status line and the tray entries of the live effects; the stream is in reactivelighting.cpp.
#include "reactivelighting.h"
#include "reactivelighting_p.h"
#include "glyphs.h"
#include "lampcanvas.h"
#include "lighting.h"
#include "lightingaccess.h"
#include "lightingpages.h"
#include "onscreen.h"
#include "pageparts.h"
#include "theme.h"

#include <QAbstractItemView>
#include <QAction>
#include <QActionGroup>
#include <QCheckBox>
#include <QColor>
#include <QColorDialog>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMenu>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <cmath>

using namespace livelighting;
// "● Running · Bass bloom": a dot in the state's colour and the status line.
QWidget *ReactiveLighting::statusLine(QWidget *parent) {
    auto *line = theme::experimentalEnabled() ? new pageparts::Note(420) : new QLabel(parent);
    line->setParent(parent);
    line->setObjectName(QStringLiteral("liveStatus"));
    line->setTextFormat(Qt::RichText);
    line->setWordWrap(true);
    const auto refresh = [this, line] {
        // While the capture check runs nothing has started yet: the effect waiting for it is named.
        const Mode shown = mode_ != Mode::Off ? mode_ : probeFor_;
        const QString name = liveEffect(shown).title();
        const bool lockedStream = !access_.granted() && userStream_;
        QString state, color;
        if (mode_ != Mode::Off && !layout_.lamps.isEmpty()) {
            state = tr("Running: %1").arg(name);
            color = QString::fromLatin1(theme::OK);
        } else if (shown != Mode::Off || pending_ != Mode::Off || stopping()) {
            state = shown != Mode::Off ? tr("Starting: %1").arg(name) : tr("Switching…");
            color = QString::fromLatin1(theme::WARN);
        } else {
            state = tr("Off: the keyboard shows its stored effect");
            color = QString::fromLatin1(theme::MUTED);
        }
        QString detail = lockedStream ? tr("Live lighting is running with keyboard-only access.") : status_;
        // Red is for what went wrong for good; an effect still waiting for another try is not.
        if (shown == Mode::Off && !status_.isEmpty() && pending_ == Mode::Off && !stopping())
            color = QString::fromLatin1(restoreAttempts_ > 0 ? theme::WARN : theme::DANGER);
        line->setText(QStringLiteral("<span style='color:%1;font-size:14px'>●</span>&nbsp; <b>%2</b>%3")
                          .arg(color, state.toHtmlEscaped(),
                               detail.isEmpty() ? QString() : QStringLiteral(" &nbsp;·&nbsp; ") + detail.toHtmlEscaped()));
    };
    connect(this, &ReactiveLighting::changed, line, refresh);
    refresh();
    return line;
}

QWidget *ReactiveLighting::rhythmLine(QWidget *parent) {
    auto *line = new QWidget(parent);
    auto *row = new QHBoxLayout(line);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(theme::GAP_S);
    auto *tempo = new QLabel(line);
    tempo->setObjectName(QStringLiteral("rhythm"));
    tempo->setProperty("role", "muted");
    tempo->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    tempo->setToolTip(tr("The tempo the light follows. Locked: the next beats are known and drawn on time."));
    const QString locked = tr("%1 BPM · locked"), searching = tr("Finding the rhythm…");
    // The longest text's width, so that the row stands still while the number changes.
    tempo->setMinimumWidth(std::max(tempo->fontMetrics().horizontalAdvance(locked.arg(888)), tempo->fontMetrics().horizontalAdvance(searching)) + 4);
    auto *sync = new QPushButton(tr("Sync…"), line);
    sync->setObjectName(QStringLiteral("liveSync"));
    sync->setToolTip(tr("Set the light against the sound, for example for wireless headphones. Needs a running sound effect."));
    row->addWidget(tempo);
    row->addWidget(sync);
    connect(sync, &QPushButton::clicked, this, [this, line] { openSync(line->window()); });
    const auto state = [this, sync] {
        sync->setEnabled(usesAudio(mode_) && !layout_.lamps.isEmpty() && sound_->input() == SoundSource::Input::Playback);
    };
    connect(this, &ReactiveLighting::changed, sync, state);
    state();
    const auto show = [this, tempo, locked, searching, shown = 0.0, since = QElapsedTimer()]() mutable {
        if (!onscreen::visible(tempo) || (hearing() && since.isValid() && since.elapsed() < 400)) return;
        since.start();
        const auto &ear = levels_.ear;
        // A number that wavers between two neighbours stays.
        if (ear.locked() && std::abs(ear.tempo() - shown) > 0.7) shown = ear.tempo();
        const bool running = hearing() && !layout_.lamps.isEmpty() && ear.quiet() < 2;
        const QString text = !running ? QString() : ear.locked() ? locked.arg(std::lround(shown)) : searching;
        if (tempo->text() != text) tempo->setText(text);
    };
    connect(this, &ReactiveLighting::frameShown, tempo, show);
    onscreen::whenShown(tempo, show);
    return line;
}

/// What the Live effects page builds in steps and reads again on every change.
struct ReactiveLighting::LivePage {
    bool studio;  // the experimental interface
    QWidget *page;
    QVBoxLayout *root;
    QGroupBox *head, *soundBox, *screenBox, *area;
    QWidget *status;
    QHBoxLayout *light, *areaRow;
    QCheckBox *rotate, *thrifty, *screenRotate;
    QComboBox *input, *areaChoice;
    QSlider *brightness;
    QLabel *level, *areaNote;
    QPushButton *off;
    QToolButton *letters, *wasd;
    QList<QPair<QToolButton *, Mode>> tiles;     // classic
    QList<QPair<QListWidget *, bool>> lists;     // experimental; true = sound effects
};

static QString captureText() {
    return ReactiveLighting::tr("The last active effect resumes at launch. Screen effects use screen sharing. Your desktop may mute notifications while the screen is shared.");
}

bool ReactiveLighting::canDim() const {
    return access_.granted() && !stopping() && !layout_.lamps.isEmpty() && (usesAudio(mode_) || usesScreen(mode_));
}

QWidget *ReactiveLighting::liveEffectsPage(QWidget *parent) {
    auto *scroll = new QScrollArea(parent);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    auto *page = new QWidget(scroll);
    scroll->setWidget(page);
    auto *root = new QVBoxLayout(page);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(theme::GAP_S);

    LivePage ui{};
    ui.studio = theme::experimentalEnabled();
    ui.page = page;
    ui.root = root;
    buildControls(ui);
    // The studio uses the profile editor's effect lists. Classic keeps its five-column gallery.
    auto *galleries = ui.studio ? nullptr : new QHBoxLayout;
    if (galleries) galleries->setSpacing(theme::GAP_S);
    for (const bool sound : {true, false}) {
        auto *box = new QGroupBox(sound ? tr("Sound effects") : tr("Screen effects"), page);
        box->setObjectName(sound ? QStringLiteral("soundEffects") : QStringLiteral("screenEffects"));
        (sound ? ui.soundBox : ui.screenBox) = box;
        if (ui.studio) {
            fillEffectList(ui, box, sound);
            continue;
        }
        fillGallery(ui, box, sound);
        galleries->addWidget(box, 1);
    }
    if (galleries) root->addLayout(galleries);
    if (waylandSession() && !ui.studio) {
        auto *captureNote = new QLabel(captureText(), page);
        captureNote->setWordWrap(true);
        captureNote->setProperty("role", QStringLiteral("muted"));
        root->addWidget(captureNote);
    }
    buildScreenArea(ui);
    QGroupBox *keyboard = buildPreview(ui);
    QWidget *result = scroll;
    if (ui.studio) {
        result = arrangeStudio(ui, scroll, keyboard, parent);
    } else {
        root->addWidget(keyboard, 1);
        root->addStretch(0);
    }
    const auto refresh = [this, ui] { refreshLivePage(ui); };
    connect(this, &ReactiveLighting::changed, page, refresh);
    refresh();
    result->setObjectName(QStringLiteral("liveEffectsPage"));
    return result;
}

/// Status, rotation, brightness, sound source and off.
void ReactiveLighting::buildControls(LivePage &ui) {
    ui.head = new QGroupBox(tr("Live lighting"), ui.page);
    glyphs::title(ui.head, ui.studio ? "sliders" : "pulse");
    auto *headRow = ui.studio ? nullptr : new QHBoxLayout(ui.head);
    ui.status = statusLine(ui.head);
    if (headRow) {
        headRow->setSpacing(theme::GAP_S);
        headRow->addWidget(ui.status, 1);
    }
    ui.rotate = new QCheckBox(tr("Rotate colors"), ui.head);
    ui.rotate->setObjectName(QStringLiteral("rotateColors"));
    ui.rotate->setToolTip(tr("Sound effects change to another set of colors every eight bars, on a beat. Screen effects go through the full color wheel every 16 seconds. Turn off to keep the original colors. Sound and screen effects each keep their own choice."));
    ui.thrifty = new QCheckBox(tr("Save power on battery"), ui.head);
    ui.thrifty->setObjectName(QStringLiteral("saveOnBattery"));
    ui.thrifty->setToolTip(tr("On battery, sound effects light the keyboard on every beat and twice between two beats, not all the time. Movement is less smooth."));
    ui.thrifty->setChecked(saveOnBattery_);
    connect(ui.thrifty, &QCheckBox::toggled, this, [this](bool enabled) {
        saveOnBattery_ = enabled;
        guiSettings().setValue(QLatin1String(SaveOnBatteryKey), enabled);
    });
    // Not kept for the next start: Centurion never opens the microphone on its own.
    ui.input = ui.studio ? new pageparts::Choice(ui.head) : new QComboBox(ui.head);
    ui.input->setObjectName(QStringLiteral("soundInput"));
    ui.input->setAccessibleName(tr("Sound source"));
    ui.input->addItem(tr("Sound of the computer"));
    ui.input->addItem(tr("Microphone or line input"));
    ui.input->setToolTip(tr("What the sound effects follow. For music in the room choose the microphone or line input: the default input of your system settings. It is never recorded, and after a restart Centurion follows the sound of the computer again."));
    connect(ui.input, &QComboBox::activated, this, [this](int index) {
        chooseInput(index ? SoundSource::Input::Microphone : SoundSource::Input::Playback);
    });
    ui.screenRotate = ui.studio ? new QCheckBox(tr("Rotate screen colors"), ui.page) : nullptr;
    if (ui.screenRotate) {
        ui.screenRotate->setObjectName(QStringLiteral("rotateScreenColors"));
        ui.screenRotate->setToolTip(ui.rotate->toolTip());
        ui.rotate->setText(tr("Rotate sound colors"));
    }
    ui.brightness = new QSlider(Qt::Horizontal, ui.head);
    ui.brightness->setObjectName(QStringLiteral("liveBrightness"));
    ui.brightness->setRange(0, lighting::MAX_BRIGHTNESS);
    ui.brightness->setPageStep(1);
    ui.brightness->setAccessibleName(tr("Brightness"));
    ui.brightness->setToolTip(tr("Adjust the running effect only. The stored keyboard profile stays unchanged."));
    auto *caption = new QLabel(ui.brightness->accessibleName(), ui.head);
    caption->setProperty("role", "muted");
    caption->setBuddy(ui.brightness);
    ui.level = new QLabel(ui.head);
    ui.light = new QHBoxLayout;
    ui.light->addWidget(caption);
    ui.light->addWidget(ui.brightness, 1);
    ui.light->addWidget(ui.level);
    connect(ui.brightness, &QSlider::valueChanged, this, [this](int value) {
        if (canDim()) {
            streamBrightness_ = value;
            screenDirty_ = true;
            remember(mode_);
        }
        Q_EMIT changed();
    });
    ui.off = new QPushButton(tr("Live effects off"), ui.head);
    ui.off->setObjectName(QStringLiteral("liveOff"));
    ui.off->setToolTip(tr("Stop the live effect: the keyboard shows its stored effect again."));
    if (headRow) {
        headRow->addLayout(ui.light);
        headRow->addWidget(rhythmLine(ui.head));
        headRow->addWidget(ui.rotate);
        headRow->addWidget(ui.thrifty);
        headRow->addWidget(ui.input);
        headRow->addWidget(ui.off);
        ui.root->addWidget(ui.head);
    }
    connect(ui.off, &QPushButton::clicked, this, [this] { select(Mode::Off); });
    const auto setRotation = [this](bool screen, bool enabled) {
        if (!access_.granted() || stopping()) {
            Q_EMIT changed();
            return;
        }
        // Until it is saved the screen effects' choice follows this one: fix it before they part.
        if (!screen) guiSettings().setValue(QLatin1String(RotateScreenKey), rotateScreen_);
        (screen ? rotateScreen_ : rotateColors_) = enabled;
        guiSettings().setValue(QLatin1String(screen ? RotateScreenKey : RotateColorsKey), enabled);
        screenDirty_ = true;
        Q_EMIT changed();
    };
    connect(ui.rotate, &QCheckBox::toggled, this, [this, studio = ui.studio, setRotation](bool on) {
        setRotation(!studio && usesScreen(shownMode()), on);
    });
    if (ui.screenRotate) connect(ui.screenRotate, &QCheckBox::toggled, this, [setRotation](bool on) { setRotation(true, on); });
}

void ReactiveLighting::fillEffectList(LivePage &ui, QGroupBox *box, bool sound) {
    glyphs::title(box, sound ? "audio" : "display");
    box->setProperty("tint", "purple");
    auto *column = new QVBoxLayout(box);
    column->setSpacing(theme::GAP_S);
    auto *list = LightingPages::effectList();
    ui.lists.append({list, sound});
    list->setAccessibleName(box->title());
    // Arrow keys browse without starting capture. Only the controller selects the running row.
    list->setSelectionMode(QAbstractItemView::NoSelection);
    for (const auto &effect : liveEffects()) {
        if (sound ? !usesAudio(effect.mode) : !usesScreen(effect.mode)) continue;
        auto *item = new QListWidgetItem(effect.title(), list);
        item->setData(Qt::UserRole, int(effect.mode));
        item->setToolTip(effect.description());
    }
    const auto activate = [this](QListWidgetItem *item) {
        const auto mode = Mode(item->data(Qt::UserRole).toInt());
        if (mode != shownMode()) select(mode);
    };
    connect(list, &QListWidget::itemClicked, this, activate);
    connect(list, &QListWidget::itemActivated, this, activate);
    column->addWidget(list, 1);
    auto *why = new QLabel(box);
    why->setObjectName(QStringLiteral("whyNot"));
    why->setProperty("role", "muted");
    why->setAlignment(Qt::AlignCenter);
    why->setWordWrap(true);
    column->addWidget(why);
}

void ReactiveLighting::fillGallery(LivePage &ui, QGroupBox *box, bool sound) {
    auto *grid = new QGridLayout(box);
    grid->setHorizontalSpacing(theme::GAP_S);
    grid->setVerticalSpacing(theme::GAP_XS);
    theme::setLiveSheet(box, [] {
        return QStringLiteral(
                   "QToolButton#effectTile{background:%1;border:1px solid %2;border-radius:8px;padding:3px 6px;color:%3}"
                   "QToolButton#effectTile:hover{background:%4}"
                   "QToolButton#effectTile:checked{background:%4;border:2px solid %5;color:%3;font-weight:bold}"
                   "QToolButton#effectTile:disabled{color:%6;background:%7}")
            .arg(theme::BG2, theme::BORDER_SOFT, theme::FG, theme::BG3, theme::ACCENT, theme::MUTED, theme::BG1);
    });
    constexpr int across = 5;
    int index = 0;
    for (const auto &effect : liveEffects()) {
        const Mode mode = effect.mode;
        if (sound ? !usesAudio(mode) : !usesScreen(mode)) continue;
        auto *tile = new QToolButton(box);
        tile->setObjectName(QStringLiteral("effectTile"));
        tile->setProperty("effect", QLatin1String(effect.id));
        tile->setText(effect.title());
        tile->setAccessibleName(effect.title());
        tile->setCheckable(true);
        tile->setToolButtonStyle(Qt::ToolButtonTextOnly);
        tile->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        tile->setMinimumHeight(30);  // the natural size hint still grows with the font
        grid->addWidget(tile, index / across, index % across);
        ++index;
        ui.tiles.append({tile, mode});
        connect(tile, &QToolButton::clicked, this, [this, mode] {
            if (mode != mode_) select(mode);
            Q_EMIT changed();  // a click on the running effect leaves it checked
        });
    }
    for (int c = 0; c < across; ++c) grid->setColumnStretch(c, 1);
    grid->setRowStretch(index / across + 1, 1);
}

/// Where screen effects show (LampArray keyboards report each lamp's key, so the rear strip is known).
void ReactiveLighting::buildScreenArea(LivePage &ui) {
    ui.area = new QGroupBox(tr("Screen effect area"), ui.page);
    glyphs::title(ui.area, "table");
    ui.areaRow = ui.studio ? new QHBoxLayout : new QHBoxLayout(ui.area);
    ui.areaRow->setSpacing(theme::GAP_S);
    ui.areaChoice = ui.studio ? new pageparts::Choice(ui.area) : new QComboBox(ui.area);
    ui.areaChoice->setObjectName(QStringLiteral("liveArea"));
    ui.areaChoice->addItem(tr("Whole keyboard"), QStringLiteral("all"));
    ui.areaChoice->addItem(tr("Rear strip only"), QStringLiteral("rear"));
    ui.areaChoice->setToolTip(tr("Rear strip only: the screen colours go to the light strip behind the keys; letter keys and "
                              "W A S D take the fixed colours beside, every other key and the front strip stay off."));
    ui.areaChoice->setCurrentIndex(rearOnly_ ? 1 : 0);
    const auto colorButton = [this, area = ui.area](const QString &text, QRgb *target, const char *key) {
        auto *b = new QToolButton(area);
        b->setText(text);
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        const auto paint = [b, target] {
            const bool round = theme::experimentalEnabled();
            QPixmap swatch = round ? LightingPages::colorDisc(QColor(*target)) : QPixmap(18, 12);
            if (round) b->setIconSize(swatch.size());
            else swatch.fill(QColor(*target));
            b->setIcon(QIcon(swatch));
            b->setToolTip(QColor(*target).name());
        };
        paint();
        connect(this, &ReactiveLighting::changed, b, [paint, b, target] {
            if (b->toolTip() != QColor(*target).name()) paint();
        });
        connect(b, &QToolButton::clicked, this, [this, b, target, key, text] {
            const QColor c = QColorDialog::getColor(QColor(*target), b, text);
            if (!c.isValid() || !access_.granted()) return;
            *target = c.rgb();
            guiSettings().setValue(QLatin1String(key), c.name());
            screenDirty_ = true;
            Q_EMIT changed();
        });
        return b;
    };
    ui.letters = colorButton(tr("Letters"), &lettersColor_, LettersKey);
    ui.wasd = colorButton(tr("WASD"), &wasdColor_, WasdKey);
    ui.letters->setObjectName(QStringLiteral("liveLetters"));
    ui.wasd->setObjectName(QStringLiteral("liveWasd"));
    ui.areaNote = ui.studio ? new pageparts::Note(460) : new QLabel(ui.area);
    ui.areaNote->setParent(ui.area);
    ui.areaNote->setProperty("role", "muted");
    ui.areaNote->setWordWrap(true);
    if (!ui.studio) ui.areaRow->addWidget(ui.areaChoice);
    ui.areaRow->addWidget(ui.letters);
    ui.areaRow->addWidget(ui.wasd);
    if (!ui.studio) {
        ui.areaRow->addWidget(ui.areaNote, 1);
        ui.root->addWidget(ui.area);
    }
    connect(ui.areaChoice, &QComboBox::activated, this, [this, areaChoice = ui.areaChoice] {
        if (!access_.granted()) { Q_EMIT changed(); return; }
        rearOnly_ = areaChoice->currentData().toString() == QStringLiteral("rear");
        guiSettings().setValue(QLatin1String(LiveAreaKey), areaChoice->currentData().toString());
        screenDirty_ = true;
        Q_EMIT changed();
    });
}

/// The keyboard as the running effect lights it.
QGroupBox *ReactiveLighting::buildPreview(LivePage &ui) {
    auto *keyboard = new QGroupBox(ui.studio ? QString() : tr("Keyboard colors"), ui.page);
    if (!ui.studio) glyphs::title(keyboard, "keyboard");
    auto *keyboardLayout = new QVBoxLayout(keyboard);
    auto *preview = new LampCanvas(keyboard);
    preview->setObjectName(QStringLiteral("lampPreview"));
    preview->setPlaceholder(tr("The key layout is read when a live effect starts."));
    keyboardLayout->addWidget(preview, 1);
    if (ui.studio) {
        using namespace pageparts;
        // Keep the same zoom row and pinned action bar as the profile editor.
        keyboard->setAccessibleName(tr("Keyboard colors"));
        keyboard->setProperty("bare", true);
        auto *zoomOut = new QPushButton(QStringLiteral("−")), *zoomIn = new QPushButton(QStringLiteral("+")), *fit = new QPushButton(tr("Fit"));
        zoomOut->setToolTip(tr("Zoom out (Ctrl+wheel)"));
        zoomIn->setToolTip(tr("Zoom in (Ctrl+wheel)"));
        fit->setToolTip(tr("Show the whole keyboard (double click beside the keys)"));
        connect(zoomOut, &QPushButton::clicked, preview, [preview] { preview->zoomBy(1 / 1.2); });
        connect(zoomIn, &QPushButton::clicked, preview, [preview] { preview->zoomBy(1.2); });
        connect(fit, &QPushButton::clicked, preview, &LampCanvas::fit);
        ui.areaNote->setAlignment(Qt::AlignCenter);
        keyboardLayout->insertWidget(0, (new ActionBar(nullptr, ui.areaNote, strip({zoomOut, zoomIn, fit})))->bare(HEAD_ROW));
    }
    // The colours are decoded only while they can be seen; shown again, it catches up with the keyboard.
    const auto paint = [this, preview] {
        preview->setLampLayout(previewLayout_);
        if (onscreen::visible(preview)) preview->setColors(lighting::frameColors(previousFrame_));
    };
    connect(this, &ReactiveLighting::frameShown, preview, paint);
    onscreen::whenShown(preview, paint);
    return keyboard;
}

/// Experimental: lists and options beside the keyboard, status and keys in the bar below.
QWidget *ReactiveLighting::arrangeStudio(LivePage &ui, QScrollArea *scroll, QGroupBox *keyboard, QWidget *parent) {
    using namespace pageparts;
    auto *options = new QVBoxLayout(ui.head);
    options->addLayout(ui.light);
    options->addWidget(ui.rotate);
    options->addWidget(ui.thrifty);
    options->addWidget(ui.input);
    auto *screen = new QVBoxLayout(ui.area);
    screen->addWidget(ui.areaChoice);
    screen->addLayout(ui.areaRow);
    screen->addWidget(ui.screenRotate);
    new EqualHeight(ui.head, ui.area);
    even(scroll);
    ui.root->addWidget(new Flanks(LightingPages::side(ui.soundBox, ui.head), keyboard, LightingPages::side(ui.screenBox, ui.area),
                               KEYBOARD_SIDE, KEYBOARD_MIDDLE), 1);
    auto *host = new QWidget(parent);
    auto *layout = new QVBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme::GAP_S);
    layout->addWidget(scroll, 1);
    layout->addWidget(new ActionBar(ui.status, ui.off, rhythmLine(host)));
    return host;
}

/// Shows the state of the stream: called on every change().
void ReactiveLighting::refreshLivePage(const LivePage &ui) {
    const QSignalBlocker blockRotation(ui.rotate);
    ui.input->setCurrentIndex(sound_->input() == SoundSource::Input::Microphone);
    ui.areaChoice->setCurrentIndex(rearOnly_ ? 1 : 0);
    ui.areaChoice->setEnabled(access_.granted());
    ui.letters->setEnabled(access_.granted() && rearOnly_);
    ui.wasd->setEnabled(access_.granted() && rearOnly_);
    const bool known = !layout_.lamps.isEmpty();
    ui.areaNote->setText(!rearOnly_ ? (ui.studio ? tr("The keyboard as the running effect lights it") : QString())
                      : known && lighting::rearStripLamps(layout_).isEmpty()
                          ? tr("This keyboard reports no rear strip: the whole keyboard shows the effect.")
                          : tr("Applies to screen effects."));
    if (ui.studio) ui.areaNote->setVisible(!ui.areaNote->text().isEmpty());
    const QSignalBlocker blockBrightness(ui.brightness);
    ui.brightness->setEnabled(canDim());
    ui.brightness->setValue(mode_ == Mode::Off || streamBrightness_ < 0 ? lighting::MAX_BRIGHTNESS : streamBrightness_);
    ui.level->setText(QString::number(ui.brightness->value()));
    ui.rotate->setChecked(ui.studio ? rotateColors_ : rotates(shownMode()));
    ui.rotate->setEnabled(access_.granted() && !stopping() && mode_ != Mode::ResourceReactive);
    ui.off->setEnabled(canSelect(Mode::Off) && (mode_ != Mode::Off || restoreAttempts_ > 0 || pending_ != Mode::Off || probeFor_ != Mode::Off));
    for (const auto &[tile, mode] : ui.tiles) {
        tile->setChecked(probeFor_ != Mode::Off ? mode == probeFor_ : mode == mode_ || mode == pending_);
        tile->setEnabled(canSelect(mode));
        tile->setToolTip(!modeAvailable(mode) && usesAudio(mode) ? tr("Needs PipeWire or parec.")
                         : !modeAvailable(mode) && usesScreen(mode) ? tr("Needs X11 or Wayland screen capture support.")
                         : !access_.granted() ? tr("Unlock keyboard lighting to choose an effect.")
                         : liveEffect(mode).description());
    }
    // Why a whole group is unavailable, where it shows.
    if (ui.studio) {
        const QSignalBlocker blockScreen(ui.screenRotate);
        ui.screenRotate->setChecked(rotateScreen_);
        ui.screenRotate->setEnabled(ui.rotate->isEnabled());
        for (const auto &[list, sound] : ui.lists) {
            list->setEnabled(access_.granted() && !stopping() && (sound ? SoundSource::available() : screenAvailable()));
            auto *selection = list->selectionModel();
            const auto matches = list->model()->match(list->model()->index(0, 0), Qt::UserRole, int(shownMode()), 1, Qt::MatchExactly);
            if (matches.isEmpty()) selection->clearSelection();
            else if (!selection->isSelected(matches.first())) {
                selection->select(matches.first(), QItemSelectionModel::ClearAndSelect);
                list->scrollTo(matches.first());
            }
            list->setToolTip(access_.granted() ? QString() : tr("Unlock keyboard lighting to choose an effect."));
        }
        const auto say = [](QGroupBox *box, const QString &text) {
            auto *why = box->findChild<QLabel *>(QStringLiteral("whyNot"));
            why->setText(text);
            why->setVisible(!text.isEmpty());
        };
        say(ui.soundBox, !SoundSource::available() ? tr("Needs PipeWire or parec.") : QString());
        say(ui.screenBox, !screenAvailable() ? tr("Needs X11 or Wayland screen capture support.")
                       : waylandSession() ? captureText() : tr("The last active effect resumes at launch."));
        return;
    }
    ui.soundBox->setTitle(!SoundSource::available() ? tr("Sound effects · needs PipeWire or parec") : tr("Sound effects"));
    ui.screenBox->setTitle(screenAvailable() ? tr("Screen effects") : tr("Screen effects · needs X11 or Wayland screen capture"));
}

QWidget *ReactiveLighting::resourcePage(QWidget *parent) {
    auto *header = new QWidget(parent);
    auto *row = new QHBoxLayout(header);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(theme::GAP_M);
    // The accent marks the action open to take: starting. Stopping is an ordinary button.
    auto *start = new QPushButton(header), *stop = new QPushButton(tr("Stop"), header);
    start->setObjectName(QStringLiteral("btnAccent"));
    start->setProperty("rrRun", QStringLiteral("start"));
    stop->setObjectName(QStringLiteral("rrStop"));
    for (auto *b : {start, stop}) {
        b->setMinimumWidth(170);
        row->addWidget(b);
    }
    // Experimental: the page's bar takes the state on the left and these keys in the middle.
    QWidget *state = statusLine(header);
    if (theme::experimentalEnabled()) {
        start->setProperty("primary", true);
        state->setProperty("rrState", true);
    } else {
        row->addWidget(state, 1);
    }
    connect(start, &QPushButton::clicked, this, [this] { select(Mode::ResourceReactive); });
    connect(stop, &QPushButton::clicked, this, [this] { select(Mode::Off); });
    const auto refresh = [this, start, stop] {
        const bool on = mode_ == Mode::ResourceReactive || pending_ == Mode::ResourceReactive;
        start->setVisible(!on);
        stop->setVisible(on);
        start->setText(mode_ != Mode::Off ? tr("Switch to Resource Reactive") : tr("Start Resource Reactive"));
        start->setEnabled(canSelect(Mode::ResourceReactive));
        stop->setEnabled(canSelect(Mode::Off));
    };
    connect(this, &ReactiveLighting::changed, start, refresh);
    refresh();
    return resource_->page(parent, header);
}

void ReactiveLighting::addMenuActions(QMenu *menu) {
    auto *off = menu->addAction(tr("Live effects off"), this, [this] { select(Mode::Off); });
    menu->addSeparator();
    auto *audio = menu->addMenu(QIcon::fromTheme(QStringLiteral("audio-volume-high")), tr("Audio effects"));
    auto *screen = menu->addMenu(QIcon::fromTheme(QStringLiteral("video-display")), tr("Screen effects"));
    // The tray knows an entry by its data and draws its picture.
    audio->menuAction()->setData(QStringLiteral("audio-effects"));
    screen->menuAction()->setData(QStringLiteral("screen-effects"));
    auto *group = new QActionGroup(menu);
    const auto bind = [this, group](QAction *action, Mode mode) {
        group->addAction(action);
        action->setCheckable(true);
        action->setData(QLatin1String(liveEffect(mode).id));
        const auto refresh = [this, action, mode] {
            action->setChecked(mode == mode_);
            action->setEnabled(canSelect(mode));
        };
        connect(this, &ReactiveLighting::changed, action, refresh);
        refresh();
    };
    bind(off, Mode::Off);
    for (const auto &effect : liveEffects()) {
        const Mode mode = effect.mode;
        if (mode == Mode::Off) continue;
        auto *category = usesAudio(mode) ? audio : usesScreen(mode) ? screen : menu;
        bind(category->addAction(effect.title(), this, [this, mode] { select(mode); }), mode);
    }
}
