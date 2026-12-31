#include "wifiscan.h"

#include "netparts.h"

#include <QFile>

#include <sys/stat.h>

using netparts::str;

QString wifiAdapterStamp(const QString &iface) {
    if (iface.isEmpty() || iface == QLatin1String(".") || iface == QLatin1String("..")
        || iface.contains(QLatin1Char('/')) || iface.contains(QChar::Null)) return {};
    const QString path = QStringLiteral("/sys/class/net/") + iface;
    const QByteArray encoded = QFile::encodeName(path);
    struct stat before{}, after{};
    if (::stat(encoded.constData(), &before) != 0) return {};
    QFile indexFile(path + QStringLiteral("/ifindex"));
    if (!indexFile.open(QIODevice::ReadOnly)) return {};
    bool valid = false;
    const uint index = indexFile.read(32).trimmed().toUInt(&valid);
    if (!valid || !index || ::stat(encoded.constData(), &after) != 0
        || before.st_dev != after.st_dev || before.st_ino != after.st_ino) return {};
    return QStringLiteral("%1:%2:%3").arg(qulonglong(before.st_dev)).arg(qulonglong(before.st_ino)).arg(index);
}

std::optional<wifiage::Tick> wifiSeen(const QJsonValue &value) {
    return value.isDouble() ? wifiage::integer(value.toDouble()) : std::nullopt;
}
bool wifiSignal(const QJsonValue &value) {
    return value.isDouble() && wifiage::validSignal(value.toDouble());
}

std::optional<wifiage::Ranges> wifiRange(const QJsonObject &network) {
    const auto primary = network.value(QStringLiteral("freq"));
    if (!primary.isDouble()) return {};
    const auto op = network.value(QStringLiteral("channel_range")).toObject();
    const auto split = network.value(QStringLiteral("channel_80p80")).toObject();
    if (!split.isEmpty()) {
        const auto first = split.value(QStringLiteral("primary_center_mhz"));
        const auto second = split.value(QStringLiteral("secondary_center_mhz"));
        if (!op.isEmpty() || !first.isDouble() || !second.isDouble()) return {};
        const auto source = str(split, "source");
        const bool he = source == QStringLiteral("HE operation");
        if ((!source.isEmpty() && !he && source != QStringLiteral("VHT operation"))
            || (!he && wifiage::band(primary.toDouble()) != 1)) return {};
        return wifiage::split80Ranges(primary.toDouble(), first.toDouble(), second.toDouble(), he);
    }
    const auto source = str(op,"source");
    const bool he = source == QStringLiteral("HE operation"), eht = source == QStringLiteral("EHT operation");
    if (!he && !eht && source != QStringLiteral("HT operation") && source != QStringLiteral("VHT operation")) return {};
    const auto c = op.value(QStringLiteral("center_mhz")), w = op.value(QStringLiteral("width_mhz"));
    if (!c.isDouble() || !w.isDouble()) return {};
    if ((source == QStringLiteral("HT operation") && w.toDouble() > 40) ||
        (source == QStringLiteral("VHT operation") && w.toDouble() < 80)) return {};
    if (he && (wifiage::band(primary.toDouble()) == 0 || w.toDouble() > 160)) return {};
    auto range = wifiage::channelRange(primary.toDouble(), c.toDouble(), w.toDouble(), he || eht);
    if (!range) return {};
    const auto reportedMask = op.value(QStringLiteral("disabled_subchannels"));
    if (eht && !reportedMask.isDouble()) return {};
    const auto mask = reportedMask.isUndefined() ? 0 : reportedMask.toInteger(-1);
    if (mask < 0 || mask > 0xffff || (!eht && mask != 0)
        || !wifiage::validDisabledMask(*range, primary.toInt(), unsigned(mask))) return {};
    range->disabled = unsigned(mask);
    return wifiage::Ranges{*range, std::nullopt};
}
