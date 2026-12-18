#include "../src/cpuinventoryview.h"
#include <QTreeWidgetItemIterator>
#include <cstdio>
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); return 1; } } while (false)

static QTreeWidgetItem *findRow(QTreeWidget *tree, const QString &label) {
    for (QTreeWidgetItemIterator it(tree); *it; ++it)
        if ((*it)->text(0) == label) return *it;
    return nullptr;
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QLocale::setDefault(QLocale::c());
    QWidget page;
    QPushButton capabilitiesButton("Read CPU capabilities", &page), aodButton("Read ACPI AOD ranges", &page);
    CpuInventoryView capabilities(CpuInventoryView::Kind::Capabilities, &page);
    CpuInventoryView aod(CpuInventoryView::Kind::AodRanges, &page);
    int capabilityReads = 0, aodReads = 0;
    capabilities.bindToggle(&capabilitiesButton, &aodButton, "Hide CPU capabilities", [&] { ++capabilityReads; });
    aod.bindToggle(&aodButton, &capabilitiesButton, "Hide ACPI AOD ranges", [&] { ++aodReads; });
    CHECK(capabilities.isHidden() && aod.isHidden());
    capabilitiesButton.click();
    CHECK(!capabilities.isHidden() && capabilityReads == 1);
    capabilitiesButton.click();
    CHECK(capabilities.isHidden() && capabilitiesButton.text() == "Read CPU capabilities");
    capabilitiesButton.click();
    CHECK(!capabilities.isHidden() && capabilityReads == 1);
    aodButton.click();
    CHECK(capabilities.isHidden() && !aod.isHidden() && aodReads == 1);
    CHECK(!capabilitiesButton.isChecked());

    const auto reply = QJsonDocument::fromJson(R"({
        "ok":true,"bios":"TEST-01","boot_hold":null,
        "cpu":{"family":"Fire Range","readback_supported":true,"live_readback":false,"physical_slot_map_verified":false},
        "hardware_matrix":{"cpuid":[26,68],"features":{"ppt":{"mapped":true,"probe_allowed":true,"write_profile":false},"shaper":{"mapped":false}}},
        "factory":{"fused_ppt_w":125,"fused_tdc_a":null,"scalar":1.5,"overclockable":false,"tjmax_c":89,"tdp_w":55},
        "live_pbo_write":"experimental_chiplet_trial_keep","pm":{"limits":[{"name":"PPT","unit":"W","limit":125,"value":0,"pct":0}]},
        "aod":{"mapped":true,"aml_hints":[{"table":"SSDT10","tag":"AOD_"}],"parameters":[{"name":"tCL","min":22,"max":62}]}
    })").object();
    capabilities.finishRead(reply);
    CHECK(capabilities.isHidden()); // late results must not reopen a collapsed view
    auto *tree = capabilities.findChild<QTreeWidget *>("cpuCapabilitiesTree");
    CHECK(tree && findRow(tree, "CPU and firmware") && findRow(tree, "PBO factory limits"));
    CHECK(findRow(tree, "BIOS version")->text(1) == "TEST-01");
    CHECK(findRow(tree, "CPUID family / model")->text(1) == "0x1a / 0x44");
    CHECK(findRow(tree, "PBO · PPT")->text(1) == "Mapped");
    CHECK(findRow(tree, "PBO · PPT")->text(2).contains("Write candidate: No"));
    CHECK(findRow(tree, "Curve Shaper")->text(2).contains("Not reported"));
    CHECK(findRow(tree, "PPT (package power)")->text(1) == "125 W");
    CHECK(findRow(tree, "TDC (sustained current)")->text(1) == "Not reported");
    CHECK(findRow(tree, "Maximum junction temperature")->text(1) == "89 °C");
    CHECK(findRow(tree, "Firmware reports overclockable")->text(1) == "No");
    CHECK(findRow(tree, "EXPO active")->text(1) == "Not reported");
    CHECK(findRow(tree, "Live PBO write")->text(1).contains("optional Keep"));
    CHECK(findRow(tree, "PPT")->text(1) == "0 W");
    CHECK(findRow(tree, "PPT")->text(2).contains("0 %"));
    CHECK(findRow(tree, "tCL")->text(1) == "22 – 62");
    CHECK(findRow(tree, "AML hint")->text(2) == "Table: SSDT10");
    auto *copy = capabilities.findChild<QPushButton *>();
    CHECK(copy && copy->isEnabled());
    copy->click();
    CHECK(QJsonDocument::fromJson(QApplication::clipboard()->text().toUtf8()).object() == reply);

    aod.finishRead(QJsonDocument::fromJson(R"({"ok":true,"read_only":true,"version":1,"skipped":0,
        "parameters":[{"name":"tCL","current":42,"min":22,"max":62,"step":2,"id":5},
                      {"name":"Mode","current":0,"choices":[0,1,2]}]})").object());
    auto *aodTree = aod.findChild<QTreeWidget *>("acpiAodTree");
    CHECK(aodTree && findRow(aodTree, "tCL")->text(1) == "42");
    CHECK(findRow(aodTree, "tCL")->text(2).contains("Range: 22 – 62"));
    CHECK(findRow(aodTree, "Mode")->text(1) == "0");
    CHECK(findRow(aodTree, "Mode")->text(2).contains("Choices: 0, 1, 2"));

    capabilitiesButton.click();
    CHECK(!capabilities.isHidden() && aod.isHidden() && capabilityReads == 2);
    CHECK(!aodButton.isChecked() && tree->topLevelItemCount() == 0 && !copy->isEnabled());
    capabilities.finishRead(QJsonObject{{"ok", true}, {"pm", QJsonObject{{"error", "Driver missing"}}}});
    CHECK(findRow(tree, "Read error")->text(1) == "Driver missing");
    capabilitiesButton.click();
    capabilitiesButton.click();
    CHECK(capabilityReads == 3);
    capabilities.finishRead({}, "Authentication cancelled");
    CHECK(tree->topLevelItemCount() == 0);
    CHECK(capabilities.findChild<QLabel *>()->text().contains("Authentication cancelled"));
    CHECK(!copy->isEnabled());
    QPushButton liveButton("Read live", &page);
    CpuInventoryView live(CpuInventoryView::Kind::AdvancedLive, &page);
    int liveReads = 0;
    live.bindToggle(&liveButton, nullptr, "Hide live values", [&] { ++liveReads; });
    liveButton.click();
    live.setAdvancedFeature("shaper");
    liveButton.click();
    live.finishRead(QJsonDocument::fromJson(R"({"ok":true,"qualified":false,"live":{"shaper":[[-1,0,2],[3,4,5],[6,7,8],[9,10,11],[12,13,14]]}})").object());
    CHECK(live.isHidden() && liveReads == 1);
    auto *liveTree = live.findChild<QTreeWidget *>("advancedLiveTree");
    CHECK(findRow(liveTree, "Minimum")->text(1) == "Cold: -1");
    CHECK(findRow(liveTree, "Minimum")->text(2) == "Moderate: 0 · Hot: 2");
    CHECK(findRow(liveTree, "Write candidate")->text(1) == "No");
    liveButton.click();
    CHECK(liveReads == 2);
    live.setAdvancedFeature("ppt");
    live.finishRead(QJsonDocument::fromJson(R"({"ok":true,"qualified":true,"experimental_chiplet":true,"trial_bounds":[75,85],"live":{"ppt":80}})").object());
    CHECK(findRow(liveTree, "Experimental mobile profile")->text(1) == "Yes");
    CHECK(findRow(liveTree, "Trial range")->text(1) == "75 W – 85 W");
    CHECK(findRow(liveTree, "Current value")->text(1) == "80 W");
    liveButton.click();
    CHECK(live.isHidden());
    return 0;
}
