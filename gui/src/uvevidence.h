#pragma once
// What is already known about curves of this GPU, for the undervolt planner and the profile marks: the core tests of
// Health → Curve stability and the GPU errors logged while a curve was in use. Read-only.
#include "curvehistory.h"
#include "uvplan.h"

#include <QJsonArray>

namespace uvevidence {

/// The GPU a curve was read from: its base curve, the index of each point, and how a test result names it.
struct Gpu {
    QVector<QPointF> base;
    QVector<int> ids;
    QString pci, name;  // "00000000:01:00.0", "NVIDIA GeForce RTX 5080 Laptop GPU"; either may be empty
    QJsonObject device, readback;
};

/// One record of gpustress.json. Nothing for a VRAM test, another GPU, an unfinished run, or a curve that was not kept.
/// `bootId`: the current boot; a run still "running" from another one took the machine down.
std::optional<uvplan::Evidence> fromTest(const QJsonObject &record, const Gpu &gpu, const QString &bootId);
/// The curves whose recorded GPU errors are well above stock (curvehistory::suspect).
QVector<uvplan::Evidence> fromUse(const QMap<QString, curvehistory::Stat> &stats, const Gpu &gpu);

/// Everything recorded on this machine.
QVector<uvplan::Evidence> collect(const Gpu &gpu, const curvehistory::Sources &sources = {});

} // namespace uvevidence
