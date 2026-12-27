#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QPair>
#include <optional>

namespace ryzenprofilediff {
// Compare by SMU slot instead of file array order. Never infer missing offsets
// from all-core or fill with zero; the two apply modes have different semantics.
inline std::optional<QJsonObject> normalize(const QJsonObject &profile) {
    if (!profile.value("cores").isUndefined() && !profile.value("cores").isArray()) return std::nullopt;
    const auto cores=profile.value("cores").toArray();
    if(cores.size()>512)return std::nullopt;
    const auto validOffset=[](const QJsonValue &v){const auto x=v.toInt(21);return v.isUndefined()||v.isNull()||(x>=-50&&x<=20);};
    if(!validOffset(profile.value("coall")))return std::nullopt;
    QJsonObject slotMap;
    for(const auto &v:cores){
        if(!v.isObject())return std::nullopt;
        auto c=v.toObject();
        const auto ccd=c.value("ccd").toInt(-1), ccx=c.contains("ccx")?c.value("ccx").toInt(-1):0;
        const auto slot=c.contains("slot")?c.value("slot").toInt(-1):c.value("core").toInt(-1);
        if(ccd<0||ccd>511||ccx<0||ccx>511||slot<0||slot>511||!validOffset(c.value("coper"))
           ||(c.contains("disabled")&&!c.value("disabled").isBool())
           ||(c.contains("slot")&&c.contains("core")&&c.value("core").toInt(-1)!=slot))return std::nullopt;
        const QString key=QStringLiteral("CCD %1 / CCX %2 / Slot %3").arg(ccd).arg(ccx).arg(slot);
        if(slotMap.contains(key))return std::nullopt;
        c.remove("ccd");c.remove("ccx");c.remove("slot");c.remove("core");
        slotMap[key]=c;
    }
    auto out=profile;if(profile.contains("cores"))out["cores"]=slotMap;return out;
}
enum class Match { No, Yes, NoOffsets };

/// Does the processor run with the offsets of this profile? `live`: {CCD, slot} -> offset for every slot that answered.
/// As applying it would leave them: per-core offsets win over the all-core one, and a slot the profile leaves out is 0.
/// A slot that did not answer (parked CCD) is not compared.
inline Match compare(const QJsonObject &profile, const QMap<QPair<int, int>, int> &live) {
    QMap<QPair<int, int>, int> wanted;
    for (const auto &v : profile.value("cores").toArray()) {
        const auto c = v.toObject();
        if (c.value("ccx").toInt() != 0 || c.value("disabled").toBool() || !c.value("coper").isDouble()) continue;
        wanted.insert({c.value("ccd").toInt(-1), c.contains("slot") ? c.value("slot").toInt(-1) : c.value("core").toInt(-1)}, c.value("coper").toInt());
    }
    const bool perCore = !wanted.isEmpty();
    if (!perCore && !profile.value("coall").isDouble()) return Match::NoOffsets;
    if (live.isEmpty()) return Match::No;
    for (auto it = live.cbegin(); it != live.cend(); ++it)
        if (it.value() != (perCore ? wanted.value(it.key(), 0) : profile.value("coall").toInt())) return Match::No;
    return Match::Yes;
}
} // namespace ryzenprofilediff
