// Unit test for the firewall / lookup input checks (netrules.cpp). Plain asserts, like traffic_test.cpp.
#include "../src/netrules.h"

#include <cstdio>
#include <QJsonArray>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)
static QString s(const char *t) { return QString::fromUtf8(t); }

int main() {
    CHECK(expandPorts(s("22, 80,8000-8002,80"), 64) == QList<int>({22, 80, 8000, 8001, 8002}));
    CHECK(expandPorts(s("1-65"), 64).isEmpty());
    CHECK(expandPorts(s("1-64"), 64).size() == 64);
    for (const char *bad : {"0", "65536", "9-1", "x", "1-2-3"}) CHECK(expandPorts(s(bad), 64).isEmpty());

    CHECK(validPortList(QString()) && validPortList(s("80, 443,1000-65535")));
    CHECK(!validPortList(s("80;")) && !validPortList(s("0")) && !validPortList(s("90-80")));

    for (const char *ok : {"", "lan", "203.0.113.7", "198.51.100.0/24, 2001:db8::/32", "192.0.2.1 - 192.0.2.9"}) CHECK(validRemote(s(ok)));
    for (const char *bad : {"example.com", "0.0.0.0/0", "1.2.3.4 - ::1", "1.2.3.4 } accept"}) CHECK(!validRemote(s(bad)));
    // One entry, also the rule for a line of an imported file: the helper refuses /0.
    for (const char *ok : {"203.0.113.7", "2001:db8::1", "198.51.100.0/24", "192.0.2.1-192.0.2.9", "192.0.2.1 - 192.0.2.9"}) CHECK(validNetEntry(s(ok)));
    for (const char *bad : {"", "lan", "0.0.0.0/0", "::/0", "198.51.100.0/33", "1.2.3.4 - ::1", "example.com", "192.0.2.1,192.0.2.2"}) CHECK(!validNetEntry(s(bad)));

    CHECK(validInterface(QString()) && validInterface(s("wlan0")) && validInterface(s("wg*")));
    CHECK(!validInterface(s("lo")) && !validInterface(s("a b")) && !validInterface(s("eth0\"")) && !validInterface(s("0123456789abcdef")));
    CHECK(validInterface(s("0123456789abcde")) && validInterface(s("0123456789abcd*")) && !validInterface(s("0123456789abcde*")));

    CHECK(lookupHost(s(" https://Example.com/x ")) == s("example.com"));
    CHECK(lookupHost(s("8.8.8.0/24")) == s("8.8.8.0/24"));
    CHECK(lookupHost(s("türkiye.example")) == s("xn--trkiye-3ya.example"));
    CHECK(validHost(s("example.com")) && validHost(s("2001:db8::1")));
    CHECK(!validHost(s("-c1")) && !validHost(s("a b")) && !validHost(QString()));

    CHECK(reverseDnsName(s("192.0.2.5")) == s("5.2.0.192.in-addr.arpa"));
    CHECK(reverseDnsName(s("2001:db8::1")).startsWith(s("1.0.0.0.")) && reverseDnsName(s("2001:db8::1")).endsWith(s("8.b.d.0.1.0.0.2.ip6.arpa")));
    CHECK(reverseDnsName(s("nope")).isEmpty());

    const QJsonObject rule1{{"id",1},{"dir","in"},{"ports","22"},{"action","allow"}};
    const QJsonObject rule2{{"id",2},{"dir","in"},{"ports","443"},{"action","block"}};
    const QJsonObject rules{{"rules",QJsonArray{rule1,rule2}}};
    CHECK(firewallConfigDiff(rules,rules).isEmpty());
    CHECK(firewallConfigDiff(rules,QJsonObject{{"rules",QJsonArray{rule2,rule1}}}).size()==2);
    CHECK(firewallConfigDiff(rules,QJsonObject{{"rules",QJsonArray{rule1}}}).size()==1);
    CHECK(firewallConfigDiff(rules,QJsonObject{{"rules",QJsonArray{rule1,rule1}}}).size()==1);

    QJsonObject realRule{{"id",7},{"dir","in"},{"proto","tcp"},{"ports","80,81"},{"remote","2001:db8::1/32"},{"iface",""},{"enabled",true},{"action","reject"}};
    QJsonObject realCfg{{"enabled",true},{"inbound","block"},{"outbound","allow"},{"rules",QJsonArray{realRule}}};
    realCfg["shadowed"] = QJsonArray{}; // helper status adds derived metadata
    CHECK(firewallConnectionPreview(realCfg,"in","tcp","2001:db8::2",81).contains("Rule 7"));
    CHECK(firewallConnectionPreview(realCfg,"in","udp","2001:db8::2",81).contains("Default policy"));
    realRule["ports"]="80-81"; realRule["remote"]="2001:db8::/32";
    const QJsonObject equivalent{{"enabled",true},{"inbound","block"},{"outbound","allow"},{"rules",QJsonArray{realRule}}};
    CHECK(firewallConfigDiff(realCfg,equivalent).isEmpty());
    realRule["unsupported_expression"]="ct state";
    realCfg["rules"]=QJsonArray{realRule};
    CHECK(firewallConnectionPreview(realCfg,"in","tcp","2001:db8::2",81).startsWith("Unknown"));
    if (failures) { std::fprintf(stderr, "%d check(s) failed\n", failures); return 1; }
    std::printf("netrules: all checks passed\n");
    return 0;
}
