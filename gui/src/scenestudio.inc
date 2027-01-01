// Part of scenes.cpp. All actions stay in the existing, serial transaction queue.
static QStringList studioMode(const Scene &s) {
    return scenepolicy::displayMode(s.studio.value("mode").toString());
}

static QList<QStringList> panelActions(const Scene &s) {
    QList<QStringList> actions;
    auto mode = studioMode(s);
    if (!mode.isEmpty()) {
        mode.prepend("set-mode");
        actions.append(mode);
    } else if (s.refresh > 0) actions.append(QStringList{"set-refresh", QString::number(s.refresh, 'f', 2)});
    const auto scale = s.studio.value("scale").toDouble();
    if (scale >= 0.5 && scale <= 4) actions.append(QStringList{"set-scale", QString::number(scale)});
    const auto hdr = s.studio.value("hdr").toString();
    if (hdr == "on" || hdr == "off") actions.append(QStringList{"set-hdr", hdr});
    const auto color = s.studio.value("colorProfile").toString();
    if (color == "edid" || color == "srgb") actions.append(QStringList{"set-color-profile", color});
    return actions;
}

/// centurion-display arguments for the scene's screen brightness; --hold when the scene also changes the display.
static QStringList brightnessRequest(const Scene &s) {
    QStringList args{QStringLiteral("set-brightness"), QString::number(s.screenBrightness)};
    if (!panelActions(s).isEmpty()) args << QStringLiteral("--hold");
    return args;
}

// The one launch path for the Command step and the Studio hooks. Root approves the exact line first; the
// approval round trip can outlast a takeover by another scene or a game, so ownership is checked again right
// before the program starts. `gameBlocks`: a running game also stops the launch.
void SceneEngine::launchCommand(const QString &cmd, QJsonObject req, bool gameBlocks, Done done) {
    auto argv = QProcess::splitCommand(cmd);
    if (argv.isEmpty()) { done(false, tr("empty command")); return; }
    const auto request = commandRequest(cmd);
    for (auto it = request.begin(); it != request.end(); ++it) req.insert(it.key(), it.value());
    helper("tune-helper", req, [this, argv, gameBlocks, id = transactionId_, done](bool ok, const QString &m) mutable {
        if (!ok) { done(false, tr("command not approved: %1").arg(m)); return; }
        if (transactionId_ != id || readObject(stateFile()).value("scene_generation").toString() != id
            || (gameBlocks && gameOwnsMachine())) {
            done(false, tr("scene ownership changed before launch; command not started")); return;
        }
        const auto program = argv.takeFirst();
        consolelog::detached(program, argv);
        done(QProcess::startDetached(program, argv), tr("user command launch"));
    });
}

void SceneEngine::enqueueHook(const QString &phase, const QString &cmd) {
    if (cmd.trimmed().isEmpty()) return;
    // Only "before" prepares the hardware steps; the other hooks must not undo a scene that is in effect.
    Step step = [this, cmd, phase](Done done) {
        const bool failed = !ok_ || incomplete_ || lightingFailed_ || lightingIncomplete_;
        if ((phase == "failure" && !failed) || ((phase == "after" || phase == "restore") && failed)) {
            stepDisposition_ = QStringLiteral("not_needed");
            done(true, tr("condition not met"));
            return;
        }
        // An outgoing scene cannot acquire a fresh approval by switching to another one.
        launchCommand(cmd, {{"approve", approveSteps_ && phase != "exit"}}, autoApply_ || trackedDone_, std::move(done));
    };
    steps_.append({"Hook · " + phase, std::move(step), phase == "before"});
}

/// Why a recovery step must leave the machine as it is; `game` names what a game stands in the way of.
static QString recoveryHeld(const QString &game) {
    if (gameOwnsMachine()) return game;
    if (calibrationHold()) return SceneEngine::tr("Calibration is active");
    if (privileged::coSearchActive()) return SceneEngine::tr("Curve search is active");
    return {};
}

void SceneEngine::verifyPower(const Scene &s, Done done) {
    QStringList errors, verified, unknown;
    QMap<QString, QString> viaWmi;  // attribute → helper key: the kernel's value is not the firmware's
    const auto current = pp::currentProfile(pp::primaryHandler());
    if (!s.platformProfile.isEmpty()) {
        if (!current || current->isEmpty()) errors << tr("profile unreadable");
        else if (*current != s.platformProfile) errors << tr("profile now %1").arg(*current);
        else verified << *current;
    }
    if (!s.firmware.isEmpty()) {
        QMap<QString, int> values;
        for (const auto &a : FwattrTab::discover()) {
            if (a.viaWmi() && s.firmware.contains(a.name)) viaWmi.insert(a.name, a.wmiKey);
            else if (a.ranged) values.insert(a.name, a.current);
        }
        for (auto it = s.firmware.begin(); it != s.firmware.end(); ++it) {
            if (viaWmi.contains(it.key())) continue;
            if (!values.contains(it.key())) unknown << it.key();
            else if (values.value(it.key()) != it.value()) errors << tr("%1 differs").arg(it.key());
            else verified << it.key();
        }
    }
    const auto finish = [this, done](const QStringList &errors, const QStringList &verified, const QStringList &unknown) {
        QStringList report = errors;
        if (!verified.isEmpty()) report << tr("confirmed: %1").arg(verified.join(", "));
        if (!unknown.isEmpty()) report << tr("unverified: %1").arg(unknown.join(", "));
        if (errors.isEmpty()) {
            QStringList confirmed{"Power profile"};
            if (unknown.isEmpty()) confirmed << "Firmware limits";
            else stepDisposition_ = "partly_verified";
            confirmSteps(confirmed);
        }
        done(errors.isEmpty(), report.join(" · "));
    };
    if (viaWmi.isEmpty()) { finish(errors, verified, unknown); return; }
    // Read-only. No answer (acpi_call missing, GPU off) leaves a limit unverified; another value is a mismatch, as above.
    privileged::runUntilExit(privileged::helperPath("legion-gpu-helper"), QJsonObject{{"op", "status"}}, this,
        [=, wanted = s.firmware](const privileged::Result &r) mutable {
            const auto values = r.ok() ? r.json.value("values").toObject() : QJsonObject();
            for (auto it = viaWmi.cbegin(); it != viaWmi.cend(); ++it) {
                const auto value = values.value(it.value()).toObject().value("value");
                if (!value.isDouble() || value.toInt() <= 0) unknown << it.key();
                else if (value.toInt() != wanted.value(it.key())) errors << tr("%1 differs").arg(it.key());
                else verified << it.key();
            }
            finish(errors, verified, unknown);
        });
}

void SceneEngine::verifyFan(bool want, Done done) {
    privileged::runUntilExit(privileged::helperPath("legion-profile-helper"), QJsonObject{{"fan_fullspeed", "get"}}, this,
        [this,want,done](const privileged::Result &r) {
            const auto on = r.json.value("on");
            bool match = r.ok() && on.isBool() && on.toBool() == want;
            if (match) confirmSteps({"Fan boost", "Fan boost check"});
            done(match, match ? tr("confirmed") : tr("different or unavailable"));
        });
}

void SceneEngine::verifyDisplay(const Scene &s, Done done) {
    userhelper::runProgram(displayTool(), {"list"}, {}, this, [this,s,done](const QJsonObject &r) {
        if (!r.value("ok").toBool()) { done(false,tr("display unavailable")); return; }
        QStringList mismatch;
        const auto mode = studioMode(s);
        const double hz = mode.isEmpty() ? s.refresh : mode.last().toDouble();
        if (hz > 0 && std::abs(r.value("current").toDouble(-1) - hz) > 0.6) mismatch << tr("refresh");
        if (!mode.isEmpty()) {
            bool found = false;
            for (const auto &v : r.value("modes").toArray()) {
                const auto m = v.toObject();
                if (m.value("current").toBool() && m.value("width").toInt() == mode[0].toInt()
                    && m.value("height").toInt() == mode[1].toInt()) found = true;
            }
            if (!found) mismatch << tr("resolution");
        }
        if (s.studio.contains("scale") && std::abs(r.value("scale").toDouble(-1) - s.studio.value("scale").toDouble()) > 0.01)
            mismatch << tr("scale");
        if (s.studio.contains("hdr") && (!r.value("hdr").isBool() || r.value("hdr").toBool() != (s.studio.value("hdr") == "on")))
            mismatch << tr("HDR");
        // centurion-display reads the color profile source from kscreen-doctor -o; older tools may not show it.
        const auto color = s.studio.value("colorProfile").toString();
        const auto source = r.value("color_profile_source").toString();
        const bool wantColor = color == "edid" || color == "srgb";
        const bool colorUnread = wantColor && source.isEmpty();
        if (wantColor && !colorUnread && source.compare(color, Qt::CaseInsensitive) != 0) mismatch << tr("color source");
        QString msg = mismatch.isEmpty() ? tr("readable fields match") : tr("different or unavailable: %1").arg(mismatch.join(", "));
        if (colorUnread) msg += tr(" · color source unverified");
        if (mismatch.isEmpty()) {
            QStringList confirmed{"Display", "Display · set-mode", "Display · set-scale", "Display · set-hdr"};
            if (!colorUnread) confirmed << "Display · set-color-profile";
            else stepDisposition_ = "partly_verified";
            confirmSteps(confirmed);
        }
        done(mismatch.isEmpty(), msg);
    }, 30000);
}

void SceneEngine::verifyBrightness(int want, Done done) {
    userhelper::runProgram(displayTool(), {"brightness"}, {}, this, [this,want,done](const QJsonObject &r) {
        int pct = r.value("percent").toInt(-100);
        if (r.value("ok").toBool() && std::abs(want-pct) <= 1) confirmSteps({"Screen brightness"});
        done(r.value("ok").toBool() && std::abs(want-pct) <= 1, pct < 0 ? tr("unavailable") : QString::number(pct) + "%");
    },30000);
}

/// Back to the power profile `before` this scene, unless something else changed or owns it by now.
void SceneEngine::recoverPower(const QString &before, const QString &want, Done done) {
    if (!recoveryNeeded_) { stepDisposition_ = "not_needed"; done(true,{}); return; }
    // Keep the pending choice until finish() records why it was cancelled.
    expectedProfile_.clear();
    auto h = pp::primaryHandler();
    const auto current = pp::currentProfile(h);
    if (current == before) {
        stepDisposition_ = "not_needed";
        done(true,tr("Previous power profile is already active"));
        return;
    }
    QString reason;
    if (const auto held = recoveryHeld(tr("Game owns the power profile")); !held.isEmpty()) reason = held;
    else if (!current || current->isEmpty()) reason = tr("Cannot read the current power profile");
    else if (*current != want) reason = tr("Profile changed externally to %1 (expected %2)").arg(*current,want);
    else if (pp::tlpManagesProfile()) reason = tr("TLP manages the power profile");
    else if (!pp::VALID_PROFILES.contains(before)) reason = tr("Unrecognized previous profile: %1").arg(before);
    if (!reason.isEmpty()) {
        stepDisposition_ = "recovery_held";
        done(true,reason);
        return;
    }
    QJsonObject req{{"profile",before},{"expect",want}};
    if (h) req["handler"] = h->node;
    privileged::runUntilExit(privileged::helperPath("legion-profile-helper"),req,this,[this,before,h,done](const privileged::Result &r) {
        bool restored = r.ok() && pp::currentProfile(h) == before;
        if (restored) Q_EMIT win_->home()->profileChanged(before);
        done(restored, restored ? tr("previous power profile restored") : tr("restore unconfirmed"));
    });
}

void SceneEngine::recoverBrightness(int want, Done done) {
    if (!recoveryNeeded_ || previousBrightness_ == want) {
        stepDisposition_ = "not_needed"; done(true,{}); return;
    }
    if (previousBrightness_ < 1 || previousBrightness_ > 100 || brightnessDevice_.isEmpty()) {
        stepDisposition_ = "recovery_held"; done(true,tr("No brightness restore point")); return;
    }
    userhelper::runProgram(displayTool(), {"brightness"}, {}, this, [this,want,done](const QJsonObject &r) {
        QString reason;
        if (const auto held = recoveryHeld(tr("Game is active")); !held.isEmpty()) reason = held;
        else if (readObject(stateFile()).value("scene_generation").toString() != transactionId_)
            reason = tr("Another scene has taken over");
        else if (!r.value("ok").toBool()) reason = tr("Cannot read screen brightness");
        else if (r.value("device").toString() != brightnessDevice_) reason = tr("Backlight device changed");
        else if (std::abs(r.value("percent").toInt(-100)-want) > 1) reason = tr("Screen brightness changed externally");
        if (!reason.isEmpty()) {
            stepDisposition_ = "recovery_held";
            done(true,reason);
            return;
        }
        userhelper::runProgram(displayTool(), {"set-brightness",QString::number(previousBrightness_)}, {}, this,
            [done](const QJsonObject &reply) { done(reply.value("ok").toBool(),tr("restore request")); },30000);
    },30000);
}

void SceneEngine::enqueueChecks(const Scene &s, QString before) {
    if (!s.platformProfile.isEmpty() || !s.firmware.isEmpty())
        addStep("Live verification", [this, s](Done done) { verifyPower(s, std::move(done)); });
    if (s.fanFullSpeed >= 0)
        addStep("Fan readback", [this, want = s.fanFullSpeed != 0](Done done) { verifyFan(want, std::move(done)); });
    if (!panelActions(s).isEmpty())
        addStep("Display readback", [this, s](Done done) { verifyDisplay(s, std::move(done)); });
    if (s.screenBrightness > 0)
        addSoftStep("Brightness readback", [this, want = s.screenBrightness](Done done) { verifyBrightness(want, std::move(done)); });
    enqueueHook("after", s.studio.value("after").toString());
    if (trigger_ == "stack restore" || trigger_ == "workload restore" || trigger_ == scenepolicy::ruleReturnTrigger())
        enqueueHook("restore", s.studio.value("restore").toString());
    if (s.studio.value("recover").toBool() && !before.isEmpty() && !s.platformProfile.isEmpty() && before != s.platformProfile)
        addStep("Power recovery", [this, before, want = s.platformProfile](Done done) { recoverPower(before, want, std::move(done)); });
    if (s.studio.value("recover").toBool() && s.screenBrightness > 0)
        addStep("Brightness recovery", [this, want = s.screenBrightness](Done done) { recoverBrightness(want, std::move(done)); });
    enqueueHook("failure", s.studio.value("failure").toString());
}

static void sceneToast(const QString &name, const QJsonObject &options, bool success) {
    if (!options.value("osd").toBool() || !qobject_cast<QApplication *>(QCoreApplication::instance())
        || !QGuiApplication::primaryScreen()) return;
    static QPointer<QLabel> previousToast;
    if (previousToast) {previousToast->hide(); previousToast->deleteLater();}
    auto *toast = new QLabel(nullptr, Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus
                                      | Qt::WindowTransparentForInput);
    previousToast=toast;
    toast->setAttribute(Qt::WA_ShowWithoutActivating);
    toast->setTextFormat(Qt::PlainText);
    QStringList detail;
    const auto source=options.value("appliedBy").toString().simplified().left(48);
    if (!source.isEmpty()) detail<<source;
    if (!success) detail<<QObject::tr("Partial apply");
    if (options.value("adaptive").toBool()) detail<<QObject::tr("Adaptive cooling");
    const auto failed=options.value("failedStep").toString().simplified().left(48);
    if (!failed.isEmpty()) detail<<failed;
    toast->setText(name.simplified().left(60)
        + (detail.isEmpty()?QString():QStringLiteral("\n")+detail.join(" · ")));
    toast->setMaximumWidth(QGuiApplication::primaryScreen()->availableGeometry().width()*3/4);
    toast->setWordWrap(true);
    const auto accent = sceneicons::color(options);
    toast->setStyleSheet(QStringLiteral("QLabel{background:#181b24;color:#f5f7ff;border-left:5px solid %1;"
        "padding:14px 22px 14px 76px;font-size:16px;font-weight:600;}").arg(accent));
    toast->setMinimumHeight(68);
    toast->adjustSize();
    const qreal dpr = QGuiApplication::primaryScreen()->devicePixelRatio();
    auto picture = QPixmap::fromImage(sceneicons::scene(options.value("icon").toString(), accent, qRound(44 * dpr),
                                                        success ? sceneicons::None : sceneicons::Partial));
    picture.setDevicePixelRatio(dpr);
    auto *tile = new QLabel(toast);
    tile->setStyleSheet(QStringLiteral("QLabel{background:transparent;border:none;padding:0;}"));
    tile->setPixmap(picture);
    tile->setGeometry(18, (toast->height() - 44) / 2, 44, 44);
    const auto area = QGuiApplication::primaryScreen()->availableGeometry();
    toast->move(area.center().x() - toast->width()/2, area.top() + 48);
#ifdef CENTURION_LAYER_SHELL
    // On Wayland a window cannot place itself: Plasma puts this one at the top in the middle, over the other windows.
    if (QGuiApplication::platformName().startsWith(QLatin1String("wayland"))
        && qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(':').contains(QStringLiteral("KDE"), Qt::CaseInsensitive)) {
        toast->winId();
        using Layer = LayerShellQt::Window;
        auto *layer = Layer::get(toast->windowHandle());
        layer->setLayer(Layer::LayerOverlay);
        layer->setWantsToBeOnActiveScreen(true);
        layer->setAnchors(Layer::AnchorTop);
        layer->setMargins(QMargins(0, 48, 0, 0));
        layer->setExclusiveZone(0);
        layer->setKeyboardInteractivity(Layer::KeyboardInteractivityNone);
        layer->setScope(QStringLiteral("centurion-scene"));
    }
#endif
    toast->show();
    QTimer::singleShot(std::clamp(options.value("seconds").toInt(3),1,10)*1000, toast, &QObject::deleteLater);
}

void scenes::showOverlayExample(const QString &name, QJsonObject studio) {
    studio.insert("osd", true);
    sceneToast(name, studio, true);
}

void SceneEngine::commitStudio(const QString &previous, bool success) {
    policyTimer_->stop();
    dwell_.invalidate();
    activeGeneration_ = transactionId_;
    activeStudio_ = policy_;
    scenepolicy::commitHistory(stack_, workloadBase_, trigger_, previous, success);
    if (trigger_ != "thermal adjustment") {
        adaptiveProfile_.clear();
        workloadTarget_ = policy_.value("workload").toString();
        auto overlay=policy_;
        overlay["appliedBy"]=trigger_;
        for (const auto &item:summary_.items()) {
            if (sceneapplysummary::bucket(item.state)==sceneapplysummary::Bucket::Failed) {
                overlay["failedStep"]=scenes::stepLabel(QString::fromStdString(item.step)); break;
            }
        }
        sceneToast(current_, overlay, success);
    }
    stackGeneration_ = transactionId_;
    if (!success) adaptiveProfile_.clear();
    // A workload switch that did not complete keeps its way back (commitHistory): say how to take it.
    workloadRetry_ = !success && !workloadBase_.isEmpty() && trigger_.startsWith(QLatin1String("workload "));
    if (workloadRetry_)
        log_ << (trigger_ == QLatin1String("workload enter")
                     ? tr("✗ Workload scene applied only partly; Return applies '%1' again").arg(workloadBase_)
                     : tr("✗ Automatic return to '%1' did not complete; Return tries again").arg(workloadBase_));
    if (success && (policy_.value("adaptive").toBool() || !workloadTarget_.isEmpty() || !workloadBase_.isEmpty()))
        policyTimer_->start();
}

void SceneEngine::pushScene(const QString &name) {
    auto state = readObject(stateFile());
    const QString gen = state.value("scene_generation").toString();
    if (operationActive() || gameOwnsMachine() || calibrationHold() || gen.isEmpty()
        || !validName(state.value("active").toString()) || active() == name || stack_.size() >= 16) {
        Q_EMIT finished({},false,{tr("Temporary scene needs an idle, different active scene (maximum depth 16)")}); return;
    }
    if (gen != stackGeneration_) { stack_.clear(); workloadBase_.clear(); }
    applyScene(name,"stack push",gen);
}

void SceneEngine::popScene() {
    if (operationActive() || gameOwnsMachine() || calibrationHold()
        || (stack_.isEmpty() && workloadBase_.isEmpty())
        || readObject(stateFile()).value("scene_generation").toString() != stackGeneration_) {
        Q_EMIT finished({},false,{tr("No owned temporary scene to restore")}); return;
    }
    while (!stack_.isEmpty() || !workloadBase_.isEmpty()) {
        // The manual stack first; the automatic workload return point with none, or right after a workload switch
        // that did not complete: its message names that scene.
        const bool workload = !workloadBase_.isEmpty() && (workloadRetry_ || stack_.isEmpty());
        const QString target = workload ? workloadBase_ : stack_.last().scene;
        if (scenes::load(target)) {
            applyScene(target, workload ? "workload restore" : "stack restore", stackGeneration_);
            return;
        }
        Q_EMIT finished({}, false, {tr("Scene '%1' no longer exists; skipped").arg(target)});
        if (workload) workloadBase_.clear();
        else stack_.removeLast();
    }
}

bool SceneEngine::policyAllowed() const {
    const auto state = readObject(stateFile());
    return !operationActive() && !auto_.paused && !startupPending_ && !loginAfterCalibration_
        && !flapHold_ && !candidate_ && pending_.isEmpty()
        && !privileged::coSearchActive() && !calibrationHold() && bootGuardReason().isEmpty()
        && loginGuardReason().isEmpty() && !gameOwnsMachine()
        && onAc().value_or(false) && !partialBlocksPolicy(state)
        && state.value("scene_generation").toString() == activeGeneration_;
}

bool scenes::gpuLoadReadable() {
    const QDir drm("/sys/class/drm");
    for (const auto &card : drm.entryList({"card[0-9]*"}, QDir::Dirs))
        if (!card.contains('-') && QFileInfo::exists(drm.filePath(card + "/device/gpu_busy_percent"))) return true;
    return false;
}

// Never start nvidia-smi or query a suspended adapter for workload rules.
static int activeGpuLoad() {
    QList<scenepolicy::GpuCard> cards;
    const QDir drm("/sys/class/drm");
    for (const auto &card : drm.entryList({"card[0-9]*"}, QDir::Dirs)) {
        if (card.contains('-')) continue;
        const QString path = drm.filePath(card + "/device/");
        if (!QFileInfo::exists(path+"gpu_busy_percent")) continue;
        scenepolicy::GpuCard gpu{pp::readText(path+"power/runtime_status").value_or(QString())};
        if (gpu.runtime == "active") {
            bool ok = false;
            const int pct = pp::readText(path+"gpu_busy_percent").value_or(QString()).toInt(&ok);
            if (ok && pct >= 0 && pct <= 100) gpu.busy = pct;
        }
        cards << gpu;
    }
    return scenepolicy::gpuLoad(cards);
}

// sysfs only, so the dGPU is not woken: suspended or not on the bus = idle. No NVIDIA device counts as idle.
static bool dgpuAsleep() {
    const QDir d(QStringLiteral("/sys/bus/pci/devices"));
    for (const auto &e : d.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        const auto path = d.filePath(e) + QLatin1Char('/');
        if (pp::readText(path + "vendor").value_or(QString()) != QLatin1String("0x10de")
            || !pp::readText(path + "class").value_or(QString()).startsWith(QLatin1String("0x03"))) continue;
        return pp::readText(path + "power/runtime_status").value_or(QString()) == QLatin1String("suspended");
    }
    return true;
}

void SceneEngine::policyTick() {
    if (policyReading_ || !policyAllowed()) { dwell_.invalidate(); return; }
    const bool thermal = policy_.value("adaptive").toBool();
    const bool workload = !workloadTarget_.isEmpty() || !workloadBase_.isEmpty();
    const auto gen = activeGeneration_;
    if (thermal && win_->home()) win_->home()->wantGpuTemp();  // EC stream also while Home is hidden (MUX: dGPU never sleeps)
    const int gpu = thermal && win_->home() ? win_->home()->gpuTempC().value_or(-1) : -1;
    policyReading_ = true;
    QThreadPool::globalInstance()->start([self=QPointer<SceneEngine>(this),gen,thermal,workload,gpu] {
        double cpu = thermal ? sysinfo::cpuTempC().value_or(-1) : -1;
        int battery = workload ? sysinfo::batteryState().capacity : -1;
        int load = workload ? activeGpuLoad() : -1;
        const bool asleep = thermal && gpu < 0 && dgpuAsleep();
        QMetaObject::invokeMethod(QCoreApplication::instance(),[self,gen,cpu,gpu,battery,load,asleep] {
            if (!self) return;
            self->policyReading_ = false;
            self->acceptMetrics(gen,cpu,gpu,battery,load,asleep);
        }, Qt::QueuedConnection);
    });
}

void SceneEngine::acceptMetrics(const QString &generation, double cpu, int gpu, int battery, int load, bool gpuAsleep) {
    if (generation != activeGeneration_ || !policyAllowed()) { dwell_.invalidate(); return; }
    const auto now = clock_.elapsed();
    if (now - lastPolicyMs_ > 6000) dwell_.invalidate();
    lastPolicyMs_ = now;
    const auto live = pp::currentProfile(pp::primaryHandler());
    const auto expected = adaptiveProfile_.isEmpty() ? baseProfile_ : adaptiveProfile_;
    if (!live || expected.isEmpty() || *live != expected || pp::tlpManagesProfile()) {
        dwell_.invalidate(); return;
    }
    scenepolicy::Policy p;
    p.adaptive = policy_.value("adaptive").toBool();
    p.gpuRequired = policy_.value("gpuRequired").toBool();
    p.cpuLimit = std::clamp(policy_.value("cpuLimit").toInt(85),50,100);
    p.gpuLimit = std::clamp(policy_.value("gpuLimit").toInt(78),45,95);
    p.baseProfile = baseProfile_;
    p.adaptiveProfile = adaptiveProfile_;
    p.workloadBase = workloadBase_;
    p.workloadTarget = ruleHolds() ? QString() : workloadTarget_;  // an app rule comes before the load rule
    p.current = current_;
    // Only needed while thermal control holds the profile down: may the return raise it?
    if (!adaptiveProfile_.isEmpty() && !workloadBase_.isEmpty()) {
        const auto draft = scenes::load(workloadBase_);
        const auto base = draft ? resolve(*draft) : std::nullopt;
        if (base) p.workloadBaseProfile = base->platformProfile;
    }
    const auto decision = scenepolicy::decide(p, {cpu, gpu, battery, load, gpuAsleep});
    const QString action = decision.action, target = decision.target;
    const int seconds = decision.seconds;
    if (action.isEmpty()) { dwell_.invalidate(); return; }
    if (!dwell_.isValid() || dwellKey_ != action + target) {
        dwell_.start(); dwellKey_ = action + target; return;
    }
    if (dwell_.elapsed() < seconds*1000) return;
    dwell_.invalidate();
    if (action == "thermal adjustment") {
        Scene delta;
        delta.name = current_;
        delta.platformProfile = target;
        const auto oldAdaptive = adaptiveProfile_;
        adaptiveProfile_ = target == baseProfile_ ? QString() : target;
        if (gpu >= 0) policy_["gpuRequired"] = true;
        nextAuto_ = true;
        applyExpect_ = *live;
        nextTrigger_ = action;
        start(delta,generation);
        if (!busy_) adaptiveProfile_ = oldAdaptive;
        applyExpect_.clear();
    } else {
        const auto draft = scenes::load(target);
        const auto raw = draft ? resolve(*draft) : std::nullopt;
        if (!raw || raw->platformProfile.isEmpty() || raw->studio.contains("amd") || policy_.contains("amd")) return;
        nextAuto_ = true;
        applyExpect_ = *live;
        applyScene(target,action,generation);
        applyExpect_.clear();
    }
}
