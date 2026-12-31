#pragma once
// Network Protection → Wi-Fi → Channel View in the Classic look: the cached scan drawn per band, and as a table.
// The Experimental look has its own window (wifichannelview.h).
#include "wifiage.h"

#include <optional>

class QDateTime;
class QJsonObject;
class QWidget;

namespace wifichanneldialog {

/// `cached`: the helper's answer to the last scan request, received at `received` and, on the boot clock, `receivedTick`.
void show(QWidget *parent, const QJsonObject &cached, const QDateTime &received, std::optional<wifiage::Tick> receivedTick);

}  // namespace wifichanneldialog
