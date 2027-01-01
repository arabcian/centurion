# Refaktör: ertelenen satırlar (31 Aralık 2026)

`experimental` dalının genel refaktöründe 158 satırlık bir geliştirme tablosu çıkarıldı. Bu belge o tablonun kodlanmayan
satırlarını tutar. Satır numaraları tablodakilerle aynıdır; commit iletilerinde de bu numaralar geçer.

- **Neden ertelendi:** kullanıcı düşük öncelikli satırları sonraya bıraktı (31 Aralık 2026). Hiçbiri hata değildir; kazanç yalnız okunurluktur.
- **Ne zaman ele alınır:** ilgili dosyada başka bir iş yapılırken. Tek başına geniş bir PR'a değmez.
- **Yer sütunu:** 1-xx, 2-34 ve 3-30 satırları `claude/refactor-rust-packaging`, diğerleri `claude/refactor-gui-approved` dalındaki yerdir.
  Satır numaraları kayabilir, fonksiyon adıyla arayın.
- **Taşımadan önce:** kaynak metnini okuyan testler vardır (`tests/*.py`, `gui/tests/*.py`, `doc_consistency.rs`). Kod taşınınca
  aranan yol aynı değişiklikte güncellenir, aranan güvenlik kuralı silinmez.

## 1. Rust çekirdeği

`H` = `crates/centurion-helpers/src`.

| No | Yer | Sorun | Önerilen değişiklik | Not |
|---|---|---|---|---|
| 1-22 | `H/autotune.rs`, `H/calib.rs`, `H/model.rs`, `H/intel_uv.rs`, `H/bench.rs`, `H/memory_spd.rs`, `H/bin/tune-helper.rs`, `H/bin/centurion-gamemode.rs` | Birkaç konu içeren 1200 ile 6400 satır arası dosyalar | Konu başına modül, yalnız o dosyada iş yapılırken | `autotune.rs` ve `calib.rs` sabitlerini `doc_consistency.rs` yerinden okuyor. Toplu bölme yapılmasın |
| 1-33 (kalanı) | `H/bin/centurion-cooltest.rs`, `H/bin/legion-firmware-helper.rs` | Birim testi yok | Sahte klasörle saf kısımlara test | `isolate.rs` ve `dgpu.rs` testleri yazıldı (f2931804) |
| 1-35 | `now()` / `unix_now()`: `caljob.rs`, `stability.rs`, `boothist.rs`, `bootguard.rs`, `defaults.rs`, `autotune.rs`, `tunesuspect.rs`, `unlock.rs`, `netguard/daemon.rs`, `bin/centurion-calibrate.rs`, `bin/centurion-gamemode.rs`. `boot_id`: `bootguard.rs:26`, `defaults.rs:65`, `autotune.rs:426`, `health.rs:400,454`, `testing_knobs.rs:38`, `testing_nvme.rs:74`. `random/uuid`: `caljob.rs`, `amdgpu/trial.rs`, `testing_knobs.rs`, `bin/tune/trial.rs`, `bin/ryzen-co/trial.rs`, `bin/tune-helper.rs` (hepsi `H` içinde) | Saat, açılış kimliği ve rastgele kimlik okuma her yerde ayrı yazılmış | `lib.rs` içinde `unix_now()` ve `random_uuid()`, var olan `bootguard::boot_id()` | Hata iletisi farklı olan çağrılar iletisini korur |
| 1-36 | `H/bench.rs` (11 yer), `H/iorate.rs:192`, `H/testing_nvme_load.rs:39`; `probe_child` ve `collapse_child` (`H/bench.rs:317,399`) | Rastgele sayı adımı 13 kez elle yazılmış, iki alt süreç okuma fonksiyonu aynı | `#[inline] fn xorshift(&mut u64)` ve ortak `child_metrics` | Ölçüm döngülerinin hızı değişmemeli: önce ve sonra ölçülmeli |
| 1-37 | `H/tune.rs:3265,4350,4365,4383,4396,4401,4415,4595,4850` | "Hepsi aynıysa değer, değilse mixed" kalıbı tekrar ediyor | `uniform(iter) -> Option<String>` | |
| 1-40 | `H/pmtable.rs` (`exact_limits`, `memory_clocks`, `sample`), `H/nvreg.rs` (`running`, `running_dynamic`), `H/lighting.rs` (`la_probe`, `la_restore`, `la_fill`), `H/memory_spd.rs:835-860` (`efivar_write`, `aod_raw_write`), `H/calib.rs:1652,1686,1856,1876` | Dosya içi küçük kopyalar; `Phase::ALL` yerine elle liste | Her biri için dosya içinde tek özel fonksiyon | `efivar_write` ile `aod_raw_write` BIOS değişkeni yazar ve hata türleri farklıdır: en son, gerçek makinede denenerek |
| 1-41 | `H/autotune.rs:2283` (`let _ = (ram, gb)`), `H/autotune.rs:3608` (`predict` içindeki `goal`), `crates/centurion-gpustress/src/ctx.rs:331` (`wait` içindeki `sent`), `crates/centurion-gpustress/src/stock.rs:25` (hep sıfıra yakın süre), `H/defaults.rs:166` (hep `false` gelen `rollback`), `H/tune.rs` (`let _ = f`), `H/intel_uv_daemon.rs:168` (`full_apply`, yalnız test), `H/model.rs:450` (`alpha`, yalnız test) | Kullanılmayan parametre ve alanlar | Tek küçük temizlik | |
| 1-42 (kalanı) | `H/tune.rs:2743,4949`, `H/bin/tune-helper.rs:203,685`, `H/bin/centurion-gamemode.rs:487,2014`, `H/bin/calibrate/verify.rs:598`, `H/calib.rs:1411`, `H/bin/intel-uv-helper.rs:34`, `H/bench.rs:842,1373`, `H/defaults.rs:73`, `H/lib.rs:635` | Belge yorumu yanlış fonksiyonun üstünde kalmış | Yorumu ait olduğu yere taşımak | Yalnız yorum değişir. `service_ctl` ve `verify_key` yorumları düzeltildi |
| 1-43 | `crates/centurion-spectrum/src/lib.rs:890-968`, `crates/nvcurve/src/atomicio.rs:13-24` | 4 bölgeli klavye modülü testlerin ardında ve `hid_ioc` hesabını yeniden yazıyor; tek kullanım için trait | `zone4.rs` dosyası ve `hid_ioc(0x06, REPORT_LEN)`; trait yerine doğrudan `OpenOptionsExt` | |
| 2-34 | `crates/nvcurve/src/ops.rs:207,219`, `crates/nvcurve/src/hal/limits.rs:513,527` | Sıfırlama ve kilit işlevleri neredeyse aynı | Ortak iç işlev, dış adlar kalır. Üç "desteklenmiyor" tanımı birleştirilmez | GPU'ya yazar, gerçek kartta deneme ister |
| 3-30 | `crates/centurion-gpustress/shaders/{core,coverage,exact,experimental,vram}.wgsl` | Hata sayacı yapısı ve kaydetme kodu beş gölgelendiricide tekrar | Ortak parçayı `build.rs` içinde başa eklemek | Test yükü değişmemeli; Lavapipe, `fault-inject` ve `spirv-val` ile denetlenir |

## 2. Arayüz

Yollar belirtilmedikçe `gui/src` içindedir.

| No | Yer | Sorun | Önerilen değişiklik | Not |
|---|---|---|---|---|
| 2-17 | `memorydialog.cpp:112` (`load`), `:355` (`openEditor`) | İki uzun işlev | `timingRows()` ve `compareBios()` saf işlev; düzenleyici kur, geri yükle, yaz olarak bölünür | İkincisi BIOS yazma isteğini kurar: gerçek donanımda deneme ister |
| 2-18 | `advanceddiagnostics.cpp`, `diagnostichistoryview.cpp`, `bootadvisor.cpp:187`, `mainwindow.cpp:125`, `fwattrtab.cpp` | 270-385 satırlık kurucular | Aynı dosyada adlandırılmış alt işlevler, sıra korunur | |
| 2-32 (kalanı) | 15 dosya | `unpolish` / `polish` elle çağrılıyor | Tek `theme::repolish(w)` | Tablo süzgeci ve soluk etiket yapıldı (abda80d0) |
| 2-33 | `coolingpage.cpp`, `amdgputab.cpp`, `cotestpreset.cpp`, `healthcenter*.cpp`, `evidencereports.cpp` | Dosya içi küçük kopyalar (satır doldurma, uyanık denetimi, yük listesi, PCI kimliği, cihaz adı) | Dosya başına tek küçük işlev | |
| 3-11 | `gui/tests/hometab_test.cpp` | 3672 satırın yarısından çoğu Home dışını sınıyor | Sayfa başına `.cpp`, aynı test programına bağlı | |
| 3-13 | `gui/tests/` içinde `fwattrtab_test`, `healthnavigation_test`, `homeguard_test`, `sceneengine_test` | Test kancaları için elle yazılmış 16 `extern` bildirimi | Tek `testhooks.h` başlığı | |
| 3-26 | `screenportal.cpp`, `shortcuts.cpp` | Masaüstü portalı istek kodu iki kez yazılmış | Küçük ortak istek yardımcısı | Canlı masaüstü portalında deneme ister |
| 3-35 | `scenestudio.inc`, `scenestudioeditor.inc` | Başka bir `.cpp` içine alınıyorlar; araçlar ve testler kaçırabilir | Normal `.cpp` yapmak | |
| 3-36 | `scenes.cpp`: kural tarama, `applyCpuProfile` (`:1727`), `finish` (`:2731`), `gpuDeferredFire` (`:2950`), `orderedPreview` (`:1891`), `preview` (`:1973`) | Uzun işlevler; iki ön izleme aynı kuralları iki kez kodluyor | Küçük işlevler; iki ön izleme için tek plan | |
| 3-43 | `testingpage.cpp` | Tek sınıf altı deneyi yönetiyor, yaklaşık 65 alanı var | Sekme başına küçük sınıf | Büyük iş |
| 3-45 | `resourcereactive.cpp` | 476 satırlık sayfa kurma, içinde 228 satırlık yenileme; `idleColor` (`:255`) yalnız testte kullanılıyor | Kart kurma ve yenilemeyi ayırmak; testi üretimdeki `blend` ifadesine bağlamak | |
| 3-49 | `theme.cpp:841-1575` | Stil metni 735 satırlık tek işlev | Bölüm başına metin parçaları | Token sırası önemli, aynı kalmalı |
| 3-50 | `smutelemetrytab.cpp:300`, `uinavigator.cpp`, `reportpreview.cpp:44`, `ryzenadvanced.cpp:109`, `quickpanel.cpp:113` | 175-375 satırlık kurma işlevleri | Bölüm başına işlev; `uinavigator` içinde hedef toplama saf işlev | |

## 3. Onay bekleyen

| No | Yer | Sorun | Önerilen değişiklik | Neden bekliyor |
|---|---|---|---|---|
| 2-23 / 3-15 (kalanı) | `gui.ini` açan arayüz dosyaları | Dosya iki yolla açılıyor: yerel ayarlar ve `guisettings::file()` | Tek yol | Davranışı değiştirebilir, kullanıcının onayı gerekir. Dosya adı tek yerde toplandı (879cc41e) |

## 4. Bilerek yapılmayan

Bunlar ertelenmedi; yeni bir gerekçe çıkmadıkça yapılmasın.

| No | Yer | Sorun | Neden yapılmadı |
|---|---|---|---|
| 2-55 | `crates/nvcurve/src/config.rs:16` | `host` ve `port` okunuyor, hiçbir yerde kullanılmıyor | Kullanıcı olduğu gibi bırakmayı seçti: eski ayar dosyaları açılmaya devam ediyor |
| 3-8 | 12 test dosyası (örnek `gui/tests/gpucurve_test.cpp`, `amdgputab_test.cpp`) | Sahte `privileged` uygulaması tekrar tekrar yazılmış | Sahte uygulamalar testten teste farklı; ortak başlık kodu azaltmıyor |
| 3-48 | `pageparts.h`, `themepicker.h`, `profilediff.h` | Büyük sınıflar başlık dosyasında satır içi | Ölçüldü: derleme süresine katkısı yaklaşık %1 |
