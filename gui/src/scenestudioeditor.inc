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
    SceneOptionsDialog(win_,eng_,fromEditor(),display_,[&](const QJsonObject &options,QWidget *window) {
        if (revision != editorRevision_ || scenes::locked(loaded_.name)) {
            QMessageBox::warning(window,tr("Scene options"),tr("The scene editor was reloaded or the scene was locked while this window was open, so these options cannot be stored. Note them, then close this window and open Scene options again."));
            return false;
        }
        studio_ = options;
        updateDirty();
        return true;
    },this).exec();
}

void ScenesTab::healthReport() {
    const auto config = eng_->autoConfig();
    QStringList warnings;
    const auto all = scenes::names();
    for (const auto &name : {config.onAc,config.onBattery})
        if (!name.isEmpty() && !all.contains(name)) warnings << tr("Missing power-source scene · %1").arg(name);
    scenechecks::Machine machine;
    machine.profiles = win_->home()->offeredProfiles();
    machine.gameMode = !QStandardPaths::findExecutable(QStringLiteral("gamemoded")).isEmpty();
    const auto notes = scenechecks::rules(config.rules,machine);
    for (int i = 0; i < notes.size(); ++i)
        for (const auto &note : notes[i]) warnings << (note.error ? note.text : tr("Rule %1 · %2").arg(i+1).arg(note.text));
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
        if (changesMeaning(s.platformProfile)) warn(meaningNote());
        if (s.studio.contains("mode") && s.refresh>0) warn(tr("Display mode overrides refresh rate"));
        if (s.studio.contains("effect") && (s.lightProfile>=0 || !s.zone4.isEmpty())) warn(tr("Live effect follows static lighting"));
        if (s.studio.contains("adaptive") && s.platformProfile!="performance" && s.platformProfile!="balanced-performance")
            warn(tr("Adaptive control needs %1 or %2").arg(HomeTab::profileLabel(QStringLiteral("performance")),HomeTab::profileLabel(QStringLiteral("balanced-performance"))));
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
