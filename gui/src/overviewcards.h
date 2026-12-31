#pragma once
// The areas of Health → Overview (kernel errors, battery, last backup …): what each is called, where it leads and
// how it says what the helper recorded. A new area gets its row in overviewcards.cpp.
#include <QJsonObject>
#include <QList>
#include <QString>
#include <span>
#include <utility>

namespace overviewcards {

// The levels of overview.rs.
enum { kNoData = -1, kOk = 0, kWatch = 1, kAttention = 2 };

/// Name and value.
using Facts = QList<std::pair<QString, QString>>;

struct Area {
    const char *id;       // as the helper sends it
    const char *title;
    const char *target;   // the Health page behind "View details"
    const char *picture, *tint;  // Experimental
    const char *empty;    // the sentence while nothing was recorded
    const char *advice;   // the suggested next step while the area needs a look
    QString (*figure)(const QJsonObject &card);
    Facts (*facts)(const QJsonObject &card);
    QString (*body)(const QJsonObject &card);
};

/// In the order the Experimental board shows them.
std::span<const Area> all();
/// nullptr for an id this version does not know; the functions below then fall back to general words.
const Area *find(const QString &id);

QString title(const QString &id);
QString target(const QString &id);
QString advice(const QString &id);
/// The one number or word of a card; the body says it in full.
QString figure(const QJsonObject &card);
/// Name and value of everything the helper recorded for a card. Empty where only the sentence of body() fits:
/// nothing recorded, or an archive whose verification needs explaining.
Facts facts(const QJsonObject &card);
QString body(const QJsonObject &card);

} // namespace overviewcards
