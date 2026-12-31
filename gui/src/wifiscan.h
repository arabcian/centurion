#pragma once
// Reads the Wi-Fi answers of netguard-helper: the adapter they belong to, and one network of a scan.
#include "wifiage.h"

#include <QJsonObject>
#include <QString>

#include <optional>

/// Identity of the adapter behind an interface name (device, inode, index); empty when it cannot be read.
QString wifiAdapterStamp(const QString &iface);
std::optional<wifiage::Tick> wifiSeen(const QJsonValue &value);
bool wifiSignal(const QJsonValue &value);
/// The channel range(s) a network advertises; nothing when the parts of the answer do not agree.
std::optional<wifiage::Ranges> wifiRange(const QJsonObject &network);
