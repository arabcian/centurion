#include "../src/sceneexternal.h"
#include <cstdio>
using sceneexternal::Notice;
int main() {
    int failures = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL line %d\n",__LINE__); ++failures; } } while (false)
    QJsonObject state{{"scene_generation","g1"},{"external_pending","g1"},{"partial",true}};
    CHECK(sceneexternal::notice(state, {}, true, false, true) == Notice::None);
    state["external_pending"] = QJsonValue(QJsonValue::Null);
    state["external_result"] = QJsonObject{{"generation","g1"},{"receipt","g1:apply"},{"ok",false}};
    CHECK(sceneexternal::notice(state, {}, true, true, false) == Notice::TerminalReceipt);
    CHECK(sceneexternal::notice(state, "g1:apply", true, true, false) == Notice::None);
    state["external_result"] = QJsonObject{{"generation","g1"},{"receipt","g1:gpu"},{"ok",false}};
    CHECK(sceneexternal::notice(state, "g1:apply", true, true, false) == Notice::TerminalReceipt);
    state["scene_generation"] = "g2";
    CHECK(sceneexternal::notice(state, {}, true, false, true) == Notice::None);
    state.remove("external_result");
    CHECK(sceneexternal::notice(state, {}, true, false, false) == Notice::LegacyChange);
    CHECK(sceneexternal::notice(state, {}, false, false, true) == Notice::None);
    return failures != 0;
}
