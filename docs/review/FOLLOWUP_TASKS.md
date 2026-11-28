# İnceleme sonrası ayrı görevler — devir (2026-11-28)

**Durum (oturum 4):** Görev 2 bitti (`dbfafa1`). Görev 1 kullanıcının seçtiği kapsamla bitti (`62947de`; kalanlar REVIEW_LOG F12.1). Görev 3: G1 / G/Ç / ayrıştırıcı dosyaları satır satır okundu, kalan 25 görünüm / rapor dosyası yalnızca hedefli tarandı; F15.4 düzeltildi (`5d14a10`), F15.2 kırmızı çizgi, onay bekliyor.

İnceleme planı bitti (`FINAL_REPORT.md`). Bu dosya, inceleme sırasında "değişiklik önerilmedi, istenirse ayrı görev" diye
kapanan üç işi tanımlar. Dal: `experimental`. Son kod commit'i `43bee2a`, son belge commit'i bu dosyayı ekleyen commit.

## 0. Başlarken

1. `git fetch origin` ile iki dalı da al. `git log origin/experimental..origin/main` boş değilse kullanıcıya sor (Codex
   `main`'e commit atabiliyor). Container'ın yerel klonu uzak dalla ortak geçmişe sahip değilse uzak dala geç (oturum 3'te
   böyle olmuştu; HANDOVER başı).
2. Kurallar `HANDOVER.md` bölüm 1'de: sadelik, cerrahi değişiklik, testleri geçsin diye değiştirme yok, kırmızı çizgiler.
   Bu görevlerin hiçbiri kırmızı çizgi alanında değil (yalnızca GUI metni / iş parçacığı). Görev 3'te kırmızı çizgiye dokunan
   bir bulgu çıkarsa yalnızca raporla, onay iste.
3. Doğrulama ortamı ve komutlar `HANDOVER.md` bölüm 2'de. Qt6 paketlerini kur, GUI'yi `-j3` ile derle (OOM), iki derlemeyi
   aynı anda çalıştırma. Başlangıç durumu: cargo test 739 / 0 / 9, clippy temiz, ctest 77/77, python 45/45.
4. Her görev ayrı commit(ler); mesaj sonunda `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>` ve oturum satırı.
   Bitince `REVIEW_LOG.md` (ilgili bulgunun Durum'u) ve `FINAL_REPORT.md` bölüm 3'ü güncelle, push et.

Önerilen sıra: Görev 2 (küçük, tek dosya) → Görev 1 → Görev 3.

## Görev 1 — F12.1: çevrilmemiş arayüz metinleri

**Sorun:** Türkçe arayüzde bazı mesaj kutuları ve durum satırları İngilizce görünüyor; metinler `tr()` dışında.

| Dosya | `QMessageBox::…(this, "…")` | Diğer sabit metinler (yaklaşık) |
|---|---:|---:|
| `gui/src/optimizetab.cpp` | 17 | ~47 (`showStatus(QStringLiteral(…))`, "Applied: %1 file(s) written", tablo başlıkları `heads[]`, ağırlık / boot kalibrasyonu diyalogları) |
| `gui/src/ryzentab.cpp` | 17 | ~21 (`log("…")` günlük satırları, "No Input" …) |
| `gui/src/inteltab.cpp` | 11 | ~22 |

Bulmak için: `grep -nE 'QMessageBox::(warning|question|information|critical)\(this, *"' <dosya>` ve
`grep -nE 'log\("|showStatus\(QStringLiteral\("|QStringLiteral\("[A-Z][a-z]+ [a-z]' <dosya>`. Liste kesin değil; okuyarak
tamamla.

**Yapılacak:**
- Kullanıcıya görünen metinleri `tr()` (sınıf üyesinde) ya da dosyanın kullandığı bağlamla
  `QCoreApplication::translate("OptimizeTab", …)` içine al. Birleştirilmiş metinleri (`"Overwrite \"" + name + "\"?"`)
  `%1` yer tutuculu tek metne çevir.
- `gui/i18n/centurion_tr.ts`'e doğru `<context>` altında Türkçe karşılıklarını ekle (mevcut terimlerle tutarlı:
  "ön ayar", "uygula", "geri yükle"…). `%1`… yer tutucuları kaynakla aynı olmalı (`gui/tests/translation_tr_test.py` denetler).
- **Çevrilmeyecekler:** helper'a giden anahtarlar / op adları, JSON alanları, günlük dosyasına giden makine metinleri, ayar
  anahtarları (`tune.json`, `QSettings`), komut satırı örnekleri (`sudo centurion-calibrate --restore`), birim/sayı biçimleri.
- **Statik test riski:** `tests/` ve `gui/tests/` metin kalıbı arıyor. Değiştirmeden önce her metni
  `grep -rn "<metin>" tests gui/tests` ile ara; bir test bir İngilizce metni sabitliyorsa testi değiştirme, dur ve sor.

**Bitti sayılır:** üç dosyada kullanıcıya görünen sabit metin kalmadı (ya da kalanlar gerekçesiyle listelendi); TS girdileri
eklendi; ctest ve 45 python adımı yeşil; `CENTURION_LANG=tr` ile sanal ekran görüntüsünde (HANDOVER bölüm 2'deki
`tools/real_shell_fixture.py`, `--lang tr`) Optimizations sayfası kontrol edildi.

## Görev 2 — F14.1: S18 teşhisinde GUI donması

**Sorun:** `gui/src/systemdiagnostics.cpp:1257` `kernelConfig()`; `/boot/config-<sürüm>` yoksa `/proc/config.gz`'yi zcat ile
okur ve 3 sn'ye kadar `waitForReadyRead` döngüsünde bekler. Çağıranlar GUI iş parçacığında:
`systools.cpp:1152` (`systemdiagnostics::byCode(code_)`, S18 sayfası yenilemesi) ve `advancedhealth.cpp:116` (`reportFor`).
Sonuç: en çok ~3,6 sn donma, yalnızca `/boot/config-*` olmayan sistemlerde (ör. Gentoo).

**Yapılacak (önerilen, en az kod):** S18'i iki çağıranda da `QThreadPool` / `QtConcurrent` ile arka planda hesapla, sonucu
GUI iş parçacığında göster (QPointer ile sayfa ömrü korunsun; bekleyen bir hesap varken ikinci kez başlatma). `kernelConfig()`
iş parçacığından çağrılabilir olmalı: içinde QObject ebeveyni yok, `QProcess` yığında — kontrol et. Alternatif: yalnızca zcat
kısmını önceden, sayfa açılınca arka planda doldurmak; hangisi daha sade ise onu seç, varsayımı yaz.

**Statik test:** `tests/test_session_audit_static.py::test_zcat_stdout_drained` şu satırı birebir arıyor:
`out += p.readAllStandardOutput();  // drained while it runs`. Bu satırı koru. Başka testler `systemdiagnostics.cpp`'yi de
okuyor (`gui/tests/gui_completion_static_test.py`, `gui_stage3_static_test.py`, `advanced_17_static_test.py`,
`tests/test_health_diagnostics_contract.py`); kırılırsa dur, sor.

**Test:** Mümkünse önce kıran test: `systemdiagnostics` için zaten fixture testleri var (ctest listesine bak); S18'in GUI
iş parçacığını bloke etmediğini ölçen bir test yazılamıyorsa bunu belirt ve elle doğrula (sahte yavaş zcat ile `PATH`
üzerinden, yalnızca test ortamında).

**Bitti sayılır:** S18 GUI iş parçacığında süreç beklemiyor; ctest, python, clippy yeşil.

## Görev 3 — Aşama 15'in satır satır okunması

**Durum:** Oturum 3'te kalan ~110 GUI dosyası (~19.7k satır, çoğu salt UI) yalnızca risk kalıplarıyla tarandı
(`REVIEW_LOG.md` "Okunan dosyalar / Aşama 15"). Liste: `gui/src/*.cpp` içinden REVIEW_LOG'da Aşama 11–14 altında adı geçmeyenler.
Çıkarmak için oturum 3'teki komut:

```bash
cd gui/src; covered="privileged main mainwindow dbusapi telemetryservice telemetrycache telemetrybroker prewrite unlock sysadmin userhelper optimizetab cosearchdialog ryzentab inteltab hometab nvidiatab curvepage amdgputab fwattrtab scenes scenestab lightingtab coolingpage fancurvedialog netpage netfirewall backuppage bootpage sleeppage kernelparamspage healthtab diagreportview systemdiagnostics advanceddiagnostics systools diagnostictools klogpage smartpage experimentalui theme"; for f in *.cpp; do b=${f%.cpp}; echo " $covered " | grep -q " $b " || echo "$(wc -l < $f) $f"; done | sort -rn
```

**Öncelik:** G1 (helper / süreç / dosya yazan) dosyalar önce: `cpustressbox`, `gpustressbox`, `memtestbox`, `driftwatch`,
`lighting`, `nvregdialog`, `bootlogodialog`, `bundle`, `launcherwatch`, `smartwatch`, `lidwatch`, `firstrunwizard`, `netlookup`,
`kblayout`, `panelcontrols`, `fanassist`, `tray`; sonra salt UI (`charts`, `sysinfo`, başlık yardımcıları …).

**Akış:** inceleme akışının aynısı (`HANDOVER.md` bölüm 1 "Akış"): oku → bulgu tablosu (`REVIEW_LOG.md`'de "Aşama 15"
başlığı altına, F15.2'den devam) → düşük/orta, kırmızı çizgi dışı düzeltmeler ayrı commit, önce yakalayan test → doğrula →
kırmızı çizgi bulgularını onaya sun → push. Bağlam dolmadan önce `REVIEW_LOG.md`'de hangi dosyaların bittiğini yaz.

**Dokunma:** CPU Curve (`ryzentab`) ve Overview (`hometab`) 27 Kasım düzeninde kalacak (HANDOVER 3b). UI-1 tercihi
(`ui/nav_icon_colors`) yeni; varsayılanı nötr.

## 4. Yeni oturum için başlangıç metni

> Centurion'da `experimental` dalında inceleme sonrası ayrı görevlere devam et. Önce `docs/review/FOLLOWUP_TASKS.md`'yi,
> ardından `docs/review/HANDOVER.md` (bölüm 1 kurallar ve kırmızı çizgiler, bölüm 2 doğrulama ortamı) ve
> `docs/review/FINAL_REPORT.md`'yi oku. Doğrulama ortamını kur ve başlangıç durumunu yeniden ölç. Görevleri sırayla yap:
> Görev 2 (F14.1), Görev 1 (F12.1), Görev 3 (Aşama 15'in satır satır okunması). Görevler arasında onay beklemeden ilerle;
> statik bir testi kıracak bir değişiklik, kırmızı çizgi bulgusu ya da belirsiz bir karar çıkarsa dur ve bana sor. Her görev
> sonunda belgeleri güncelle ve push et.
