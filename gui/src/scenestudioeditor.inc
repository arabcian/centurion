// Included by scenestab.cpp. Options remain a draft until the ordinary Save.
QString ScenesTab::summary(const Scene &s) {
    QStringList parts;
    if (!s.platformProfile.isEmpty()) parts << HomeTab::profileLabel(s.platformProfile);
    if (s.studio.contains("parent") || s.studio.contains("layers")) parts << tr("Layers");
    if (s.studio.contains("adaptive")) parts << tr("Adaptive");
    if (s.studio.contains("effect")) parts << "RGB";
    if (s.studio.contains("amd")) parts << "AMD";
    return parts.join(" · ");
}

void ScenesTab::decorateCard(QListWidgetItem *item, const Scene &s) {
    const bool locked = scenes::locked(s.name);
    const int source = item->data(BadgeRole).toInt() & ~sceneicons::Locked;
    item->setData(IconRole,s.studio.value("icon").toString());
    item->setData(AccentRole,sceneicons::color(s.studio));
    item->setData(BadgeRole,source | (locked ? sceneicons::Locked : 0));
    QStringList about;
    if (const auto text = summary(s); !text.isEmpty()) about << text;
    if (source & sceneicons::Ac) about << tr("On AC power");
    if (source & sceneicons::Battery) about << tr("On battery");
    if (locked) about << tr("Locked");
    item->setData(SummaryRole,about.join(" · "));
    // The picture's badges say it to the eye; this says it to a pointer and to a screen reader.
    item->setToolTip(QStringList{item->text(),about.join(" · ")}.join('\n').trimmed());
    item->setData(Qt::AccessibleTextRole,QStringList{item->text(),about.join(", ")}.join(", "));
    item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
}

void ScenesTab::editStudio() {
    if (loaded_.name.isEmpty()) return;
    const auto revision = editorRevision_;
    const auto cannotStore = [this,revision](QWidget *window) {
        if (revision != editorRevision_ || scenes::locked(loaded_.name)) {
            QMessageBox::warning(window,tr("Scene options"),tr("The scene editor was reloaded or the scene was locked while this window was open, so these options cannot be stored. Note them, then close this window and open Scene options again."));
            return true;
        }
        return false;
    };
    if (theme::experimentalEnabled()) {
        SceneOptionsDialog(win_,eng_,fromEditor(),display_,[&](const QJsonObject &options,QWidget *window) {
            if (cannotStore(window)) return false;
            studio_ = options;
            updateDirty();
            return true;
        },this).exec();
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Scene options · %1").arg(loaded_.name));
    dialog.resize(650,495);
    auto *layout = new QVBoxLayout(&dialog);
    auto *tabs = new QTabWidget;
    layout->addWidget(tabs);
    auto page = [&](const QString &name, const QString &text) {
        auto *widget = new QWidget;
        auto *form = new QFormLayout(widget);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        auto *note = new QLabel(text); note->setWordWrap(true); form->addRow(note);
        tabs->addTab(widget,name);
        return form;
    };
    QMap<QString,QComboBox*> choices;
    QMap<QString,QLineEdit*> edits;
    QMap<QString,QCheckBox*> checks;
    QMap<QString,QSpinBox*> numbers;
    auto choice = [&](QFormLayout *form, QString key, QString label, QStringList names) {
        auto *box = new QComboBox;
        box->addItem(tr("Unchanged"),QString());
        for (const auto &n : names) box->addItem(n,n);
        const auto selected = studio_.value(key).toString();
        if (box->findData(selected)<0) box->addItem(tr("%1 (missing)").arg(selected),selected);
        box->setCurrentIndex(box->findData(selected));
        choices[key] = box;
        form->addRow(label,box);
        return box;
    };
    auto field = [&](QFormLayout *form, QString key, QString label) {
        auto *line = new QLineEdit(studio_.value(key).toString());
        edits[key] = line; form->addRow(label,line); return line;
    };
    auto check = [&](QFormLayout *form, QString key, QString label) {
        auto *box = new QCheckBox(label);
        box->setChecked(studio_.value(key).toBool());
        checks[key] = box; form->addRow(box); return box;
    };
    auto number = [&](QFormLayout *form, QString key, QString label, int low, int high, int initial) {
        auto *box = new QSpinBox;
        box->setRange(low,high); box->setValue(studio_.value(key).toInt(initial));
        numbers[key] = box; form->addRow(label,box);
    };

    auto *card = page(tr("Card"),tr("Drag cards in the list to change their order. The overlay appears after desktop scene switches."));
    auto *icon = choice(card,"icon",tr("Icon"),sceneicons::icons());
    for (const auto &stored : sceneicons::icons()) icon->setItemText(icon->findData(stored),sceneicons::label(stored));
    icon->setIconSize(QSize(24,24));
    auto *color = field(card,"color",tr("Accent"));
    color->setPlaceholderText(sceneicons::tones().at(4));
    auto *swatches = new QHBoxLayout;
    for (const auto &tone : sceneicons::tones()) {
        auto *swatch = new QToolButton;
        swatch->setIcon(sceneicons::sceneIcon({},tone));
        swatch->setIconSize(QSize(24,24));
        swatch->setAutoRaise(true);
        swatch->setToolTip(tone);
        swatch->setAccessibleName(tone);
        swatches->addWidget(swatch);
        connect(swatch,&QToolButton::clicked,color,[color,tone] { color->setText(tone); });
    }
    swatches->addStretch();
    card->addRow(swatches);
    auto *exact = check(card,"exactColor",tr("Use exactly this color (off: the nearest of the eight tones)"));
    connect(color,&QLineEdit::textEdited,exact,[exact] { exact->setChecked(true); });
    const auto preview = [icon,color,exact,swatches] {
        const auto drawn = sceneicons::color({{"color",color->text().trimmed()},{"exactColor",exact->isChecked()}});
        const auto selected = icon->currentData().toString();
        for (int i=0;i<icon->count();++i) icon->setItemIcon(i,sceneicons::sceneIcon(icon->itemData(i).toString(),drawn));
        const auto tones = sceneicons::tones();
        for (int i=0;i<tones.size();++i) static_cast<QToolButton *>(swatches->itemAt(i)->widget())->setIcon(sceneicons::sceneIcon(selected,tones[i]));
    };
    connect(color,&QLineEdit::textChanged,&dialog,preview);
    connect(icon,&QComboBox::currentIndexChanged,&dialog,preview);
    connect(exact,&QCheckBox::toggled,&dialog,preview);
    preview();
    auto *pick = new QPushButton(tr("Pick a color…")); card->addRow(pick);
    connect(pick,&QPushButton::clicked,&dialog,[&] {
        const auto c = QColorDialog::getColor(QColor(color->text()),&dialog);
        if (c.isValid()) { color->setText(c.name()); exact->setChecked(true); }
    });
    check(card,"osd",tr("Show scene overlay"));
    number(card,"seconds",tr("Overlay duration (s)"),1,10,3);
    auto names = scenes::names(); names.removeAll(loaded_.name);
    auto *layers = page(tr("Layers"),tr("Apply parent first, then layers in order. Local choices win. Unchanged inherits. Commands, shortcuts and rules stay local."));
    choice(layers,"parent",tr("Parent"),names);
    auto *line = new QLineEdit;
    QStringList refs;
    for (const auto &v : studio_.value("layers").toArray()) refs << v.toString();
    line->setText(refs.join(", ")); line->setPlaceholderText(tr("Scene names separated by commas"));
    layers->addRow(tr("Layers"),line);
    auto *append = new QComboBox;
    append->addItem(tr("Append layer…")); append->addItems(names); layers->addRow(append);
    connect(append,&QComboBox::activated,&dialog,[=](int i) {
        if (i>0) line->setText(line->text().isEmpty() ? append->itemText(i) : line->text()+", "+append->itemText(i));
        append->setCurrentIndex(0);
    });

    auto *devices = page(tr("Devices"),tr("AMD GPU requires manual Apply and confirmation on the AMD GPU page. Live effects use stream authorization. Keyboard brightness scales the live effect only. Mode overrides refresh rate."));
    choice(devices,"amd",tr("AMD GPU trial"),win_->amdgpu() ? win_->amdgpu()->savedProfileNames() : QStringList{});
    QStringList ids; QMap<QString,QString> labels;
    if (win_->reactiveLighting()) for (const auto &pair : win_->reactiveLighting()->sceneModes()) {
        ids << pair.first; labels.insert(pair.first,pair.second);
    }
    auto *effects = choice(devices,"effect",tr("Live effect"),ids);
    for (int i=1;i<effects->count();++i) {
        const auto id = effects->itemData(i).toString();
        if (labels.contains(id)) effects->setItemText(i,labels.value(id));
    }
    field(devices,"mode",tr("Resolution and Hz"))->setPlaceholderText("1920x1080@60");
    auto *scale = new QDoubleSpinBox;
    scale->setRange(0,4); scale->setSingleStep(0.25); scale->setSpecialValueText(tr("Unchanged"));
    scale->setValue(studio_.value("scale").toDouble()); devices->addRow(tr("Scale"),scale);
    choice(devices,"hdr","HDR",{"on","off"});
    choice(devices,"colorProfile",tr("Color source"),{"edid","srgb"});

    auto *actions = page(tr("Actions"),tr("Launch as your user without a shell. Launch order does not imply completion. Exit requires prior approval. Restore runs after a stack or workload return. Deferred GPU changes are separate."));
    field(actions,"before",tr("Before apply"));
    field(actions,"after",tr("After success"));
    field(actions,"failure",tr("On failure"));
    field(actions,"exit",tr("On exit"));
    field(actions,"restore",tr("On restore"));
    check(actions,"recover",tr("Restore power profile and screen brightness on failure (except lighting errors)"));
    auto *rules = page(tr("Adaptive"),tr("On AC, step from Performance or Balanced Performance to Balanced after 6 s above either limit. Restore after 60 s below both limits by 6 °C. Pausing Scenes also pauses these rules."));
    check(rules,"adaptive",tr("Enable temperature control"));
    number(rules,"cpuLimit",tr("CPU limit (°C)"),50,100,85);
    number(rules,"gpuLimit",tr("GPU limit (°C)"),45,95,78);
    auto *explain = new QLabel(tr("Optional workload rule on AC with battery above 20%. Enter after 15 s above 65% GPU load. Return after 60 s below 20% load or at low battery. Requires an active DRM GPU with gpu_busy_percent and explicit power profiles."));
    explain->setWordWrap(true); rules->addRow(explain);
    auto *workload = choice(rules,"workload",tr("High load scene"),names);
    if (!scenes::gpuLoadReadable()) {
        workload->setEnabled(workload->currentIndex() > 0);  // a stored choice can still be removed
        auto *unsupported = new QLabel(tr("Not available here: no GPU on this machine reports its load through gpu_busy_percent (NVIDIA GPUs do not)."));
        unsupported->setWordWrap(true); rules->addRow(unsupported);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    buttons->button(QDialogButtonBox::Ok)->setEnabled(!scenes::locked(loaded_.name));
    connect(buttons,&QDialogButtonBox::accepted,&dialog,[&] {
        if (cannotStore(&dialog)) return;
        auto o = studio_;
        for (auto it=choices.begin();it!=choices.end();++it) {
            const auto value = it.value()->currentData().toString();
            if (value.isEmpty()) o.remove(it.key()); else o.insert(it.key(),value);
        }
        for (auto it=edits.begin();it!=edits.end();++it) {
            const auto value = it.value()->text().trimmed();
            if (value.isEmpty()) o.remove(it.key()); else o.insert(it.key(),value);
        }
        for (auto it=checks.begin();it!=checks.end();++it)
            if (it.value()->isChecked()) o.insert(it.key(),true); else o.remove(it.key());
        for (auto it=numbers.begin();it!=numbers.end();++it)
            if (o.contains(it.key()=="seconds" ? "osd" : "adaptive")) o.insert(it.key(),it.value()->value()); else o.remove(it.key());
        if (!o.contains("color")) o.remove("exactColor");
        QJsonArray ordered;
        for (auto name : line->text().split(',')) if (!name.trimmed().isEmpty()) ordered.append(name.trimmed());
        if (ordered.isEmpty()) o.remove("layers"); else o["layers"] = ordered;
        if (scale->value() == 0) o.remove("scale"); else o["scale"] = scale->value();
        auto draft = fromEditor(); draft.studio = o;
        QString error;
        const auto resolved = scenes::resolve(draft,&error);
        if (o.contains("color") && !QColor(o.value("color").toString()).isValid()) error = tr("Choose a valid accent color.");
        if (scale->value()>0 && scale->value()<0.5) error = tr("Minimum scale is 0.5.");
        if (o.contains("mode") && !QRegularExpression(QStringLiteral("^[0-9]{3,5}x[0-9]{3,5}@[0-9]{2,3}(?:[.][0-9]{1,4})?$")).match(o.value("mode").toString()).hasMatch())
            error = tr("Use WIDTHxHEIGHT@HZ, for example 1920x1080@60.");
        if (!resolved || !error.isEmpty()) { QMessageBox::warning(&dialog,tr("Scene options"),error); return; }
        studio_ = o;
        updateDirty();
        dialog.accept();
    });
    dialog.exec();
}

void ScenesTab::healthReport() {
    const auto config = eng_->autoConfig();
    QStringList warnings;
    const auto all = scenes::names();
    for (const auto &name : {config.onAc,config.onBattery})
        if (!name.isEmpty() && !all.contains(name)) warnings << tr("Missing power-source scene · %1").arg(name);
    for (int i = 0; i < config.rules.size(); ++i) {
        const auto &r = config.rules[i];
        const auto target = scenes::load(r.scene);
        if (!target || !scenes::resolve(*target)) warnings << tr("Rule %1 · missing or unusable scene %2").arg(i+1).arg(r.scene);
        for (int j = 0; j < i; ++j) {
            const auto &higher = config.rules[j];
            const bool same = higher.process == r.process;
            const bool covers = higher.gameMode == r.gameMode && (same || (higher.gameMode && higher.process.isEmpty()));
            const bool overlaps = higher.gameMode != r.gameMode && (same || higher.process.isEmpty() || r.process.isEmpty());
            if (covers || (overlaps && higher.scene != r.scene))
                warnings << tr("Rules %1 / %2 · %3 · %4 wins").arg(j+1).arg(i+1)
                    .arg(covers ? tr("shadowed") : tr("process and GameMode overlap"), higher.scene);
        }
    }
    QMap<QString,QString> bindings;
    for (const auto &name : all) {
        auto draft = scenes::load(name);
        if (!draft) { warnings << name + tr(" · unreadable scene"); continue; }
        QString reason;
        const auto effective = scenes::resolve(*draft,&reason);
        if (!effective) { warnings << name + " · " + reason; continue; }
        const auto &s = *effective;
        auto warn = [&](const QString &message) { warnings << name + " · " + message; };
        if (!s.shortcut.isEmpty()) {
            if (bindings.contains(s.shortcut)) warn(tr("Shortcut conflicts with %1").arg(bindings.value(s.shortcut)));
            bindings.insert(s.shortcut,name);
        }
        if (!s.platformProfile.isEmpty() && !win_->home()->offeredProfiles().contains(s.platformProfile))
            warn(tr("Unavailable power profile · %1").arg(s.platformProfile));
        if (s.studio.contains("mode") && s.refresh>0) warn(tr("Display mode overrides refresh rate"));
        if (s.studio.contains("effect") && (s.lightProfile>=0 || !s.zone4.isEmpty())) warn(tr("Live effect follows static lighting"));
        if (s.studio.contains("adaptive") && s.platformProfile!="performance" && s.platformProfile!="balanced-performance")
            warn(tr("Adaptive control needs Performance or Balanced Performance"));
        if (s.studio.contains("workload")) {
            const auto other = scenes::load(s.studio.value("workload").toString());
            const auto target = other ? scenes::resolve(*other) : std::nullopt;
            if (!target || target->platformProfile.isEmpty() || s.platformProfile.isEmpty() || target->name == name ||
                s.studio.contains("amd") || target->studio.contains("amd")) warn(tr("Invalid workload target or manual AMD trial in route"));
            if (config.rulesEnabled && !config.rules.isEmpty()) warn(tr("Process rules and load triggers may overlap. An owned override takes precedence."));
        }
        if (s.studio.contains("amd") && (config.onAc==name || config.onBattery==name)) warn(tr("Automatic switching skips AMD trials"));
        for (const auto &entry : eng_->preview(s)) if (entry.startsWith("✗")) warn(entry);
    }
    QDialog report(this);
    report.setWindowTitle(tr("Health & conflicts · saved scenes"));
    auto *layout = new QVBoxLayout(&report);
    layout->addWidget(new QLabel(tr("%1 scenes · %2 rules · %3 findings").arg(all.size()).arg(config.rules.size()).arg(warnings.size())));
    auto *details = new QPlainTextEdit;
    details->setReadOnly(true);
    details->setPlainText(warnings.isEmpty() ? tr("No known dependency or rule conflicts.") : warnings.join("\n"));
    layout->addWidget(details);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons,&QDialogButtonBox::rejected,&report,&QDialog::reject);
    layout->addWidget(buttons);
    report.resize(740,460); report.exec();
}
