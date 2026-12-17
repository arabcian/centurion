# Centurion f86c9e9 — bağımsız test raporu

Tarih 17 Aralık 2026. Kapsam iki commit: 2a8ed3f ve f86c9e9. Temel commit 2986ea1.

## Ortam ve kimlikler

| Öğe | Değer |
|---|---|
| Sınanan SHA | f86c9e9a3a1afca24408bb97b126c0f6db54446c (origin/experimental ile aynı; dal ilerlememiş) |
| Ağaç kimliği | e17ded782c4627468d9ec477ad6e534552422017 (beklenenle aynı) |
| Worktree | ../centurion-check-f86c9e9 (detached). Karşılaştırma için ../centurion-base-2986ea1 |
| Kullanıcı | `tester` (uid 30033). Derleme ve testlerin hiçbiri root ile çalışmadı |
| Çekirdek | Linux 6.18.44-fc-v2771 (bulut VM, DMI/SMU/WMI/ACPI yok) |
| Rust | rustc 1.97.0, cargo 1.97.0 |
| C++ | g++ 13.3.0, CMake 3.28.3, Ninja 1.11.1 |
| Qt | 6.4.2 (Ubuntu 24.04 paketleri; libxkbcommon yok → yalnız uyarı) |
| Python | 3.13.18 |

Ana depodaki yerel değişikliklere dokunulmadı. Kapsayıcıya Qt 6 geliştirme paketleri kuruldu ve `tester` kullanıcısı eklendi.

## Komutlar ve çıkış kodları

| Komut | Hedef commit | Test yaması 1 ile |
|---|---|---|
| `git diff --check 2986ea1 HEAD` | 0 | — |
| `cargo check --workspace --locked --all-targets` | **101** (derleme hatası) | 0 |
| `cargo test --workspace --locked` | **101** | 0 (665 geçti, 5 atlandı) |
| `cargo build --locked --workspace --bins` | **101** | 0 |
| `cargo clippy … -D warnings` (verify-build.sh) | **101** | **101** (4 lint hatası) |
| `python3 -m unittest discover -s tests -p 'test_*.py'` | 1 (66 test, 1 başarısız) | aynı; temelde de aynı hata var |
| `python3 -m unittest discover -s tests -p '*_test.py'` | 0 (19 test) | — |
| `python3 -m unittest discover -s gui/tests -p '*test.py'` | 1 (67 test, 1 F, 9 E) | temele göre **2 yeni hata** |
| `cmake -S gui -B build-verification/gui …` | 0 | 0 |
| `cmake --build build-verification/gui` | **1** (derleme hatası) | 0 |
| `QT_QPA_PLATFORM=offscreen ctest …` | çalıştırılamadı | 0 (144/144) |
| `target/debug/centurion-cpustress dram 16 2` | — | 0, `Status: PASS (594 sweeps)` |
| Test yaması 2 dahil `cargo test` | — | 678 geçti, **1 başarısız (beklenen, bulgu F2)** |

Kalan Python hataları (test_session_audit_static, gui/tests altındaki 7 içe aktarma hatası ve 4 FAIL) 2986ea1'de de aynı biçimde var. Bunlar bu turun gerilemesi değil.

## Bulgular — önce güvenlik

### S1 · Yüksek · Ryzen deneme günlüğü bütün kurtarma yazmalarını kilitliyor
- Dosya: `crates/centurion-helpers/src/calctx.rs:25-40` (`hardware_lock`). Kullanıldığı yerler: `legion-profile-helper.rs:412`, `fwattr-helper.rs:209`, `legion-firmware-helper.rs:32`, `legion-gpu-helper.rs:21`, `legion_wmi.rs:617`, `nvcurve-root-helper.rs:410`.
- Tekrar üretme (statik kod yolu; çalıştırmak root gerektiriyor): `/run/centurion/ryzen-co-trial.json` var ve `restored.state` "original" değil (etkin 30 s deneme ya da doğrulanamamış geri alma). Ardından legion-profile-helper'a fan hedefi 0 (auto), `fan_table` geri yükleme veya platform profili gönder.
- Beklenen: termal kurtarma yazmaları (fan auto, kayıtlı fan tablosu, AOD/boot logo geri alma) her zaman yapılabilmeli.
- Gözlenen: tüm yazmalar "Finish or revert the active Ryzen CO trial first" ile reddediliyor. Geri alma doğrulanamazsa bu durum yeniden başlatmaya kadar sürüyor (/run).
- Öneri: kurtarma işlemleri için `nvcurve reset` ve `dgpu_restore` gibi yalnız `helper_lock(CO_LOCK)` kullan. `hardware_lock` yalnız yeni durum yaratan yazmalara uygulanmalı.

### S2 · Yüksek · Doğrulanamayan gelişmiş deneme CPU CO `reset` yolunu kapatıyor
- Dosya: `bin/ryzen-co/trial.rs:177-192`, çağıran `ryzen-co-helper.rs` (`trial::before_write(op == "reset")`).
- Senaryo: Advanced yedekli deneme, geri alma sonrası `state: unknown`. Ardından `{"op":"reset"}`.
- Beklenen: stok sıfırlama, hata mesajının da önerdiği gibi kurtarma yolu olarak açık kalmalı.
- Gözlenen: `before_write(true)` geri almayı yeniden dener. Başarısız olursa "…Revert again or **reset to stock** before applying" döner ve reset'in kendisi reddedilir. Yalnız `trial_revert` kalır. S1 ile birlikte bütün donanım denetimi kilitlenir.
- Öneri: Advanced kaynak CPU CO'dan ayrı tutulmalı. Reset, Advanced durumunu "unknown" olarak kaydedip CPU CO sıfırlamaya devam etmeli. Mesaj gerçek yolu göstermeli.

### S3 · Orta · Geri alma, dışarıdan değişmiş değeri körlemesine eziyor
- Dosya: `trial.rs:146-155` (`Backup::Advanced` → `value.restore()`). Ayrıca `ryzen-co-helper.rs` "Unstable readback during timed trial" dalı → `trial::restore`.
- Senaryo: deneme sırasında başka bir araç Fmax, Shaper veya CO'yu değiştirir. 30 s işçisi ya da çakışma dalı geri yükleme yapar.
- Beklenen: canlı değer deneme hedefiyle aynı değilse yazmadan "conflict/unknown" bildirilmeli.
- Gözlenen: temel değer koşulsuz yazılıyor. RYZEN_TRIALS.md bu riski belgeliyor, ama yeni kod yorumundaki "never overwrite an external curve blindly" ifadesiyle çelişiyor.
- Öneri: geri yüklemeden önce bir okuma yap. Yalnız `live == target` (ya da kısmi yazma kümesi) ise geri yükle, aksi halde durumu unknown olarak bırak.

### S4 · Orta · AMD harici GPU, iGPU sanılabilir
- Dosya: `smu/advanced.rs:56-61`.
- Senaryo: herhangi bir PCI aygıtı `vendor=0x1002` ve `class=0x03xxxx` taşıyor (USB4/TB eGPU, takılı AMD kart). MUX dGPU modunda iGPU gizli olabilir.
- Beklenen: iGPU CO okuma ve denemesi yalnız işlemciye tümleşik GPU'da açılmalı.
- Gözlenen: tek ölçüt üretici ve sınıf. Köprü veya veri yolu konumu, aygıt kimliği ya da `boot_vga` denetlenmiyor.
- Öneri: 00:xx kök kompleksinde, köprü arkasında olmayan ve Fire Range iGPU aygıt kimliği listesine uyan aygıtı şart koş. eGPU'yu açıkça reddet.

### S5 · Orta (önceden var) · nvcurve-root-helper'da model kapısı yok
- Dosya: `crates/nvcurve/src/bin/nvcurve-root-helper.rs` (`init()` veya `machine::check()` çağrılmıyor).
- Beklenen (kabul ölçütü): bilinmeyen modelde yardımcıya doğrudan yazma reddedilmeli.
- Gözlenen: diğer helper'lar DMI olmayan bu ortamda `unsupported` ile kapanıyor (doğrulandı). nvcurve ise yalnız root denetimi yapıyor.
- Öneri: yazma işlemlerinde `machine::check()` kullan, ya da bunun neden bilinçli olarak dışarıda bırakıldığını belgele.

### S6 · Düşük · `verified-rsmu` üst dizini denetlenmiyor
- `lib.rs:228-236` `read_root_bytes` dosyanın sahibini ve kipini denetliyor, `/etc/centurion` dizininin sahibini ve kipini denetlemiyor. Öneri: üst dizinin de uid 0 ve g/o-w olmasını şart koş.

### S7 · Düşük · Uyuşmayan DMI alanları kabul ediliyor
- Test: `machine::review_f86c9e9::mismatched_dmi_fields_accepted`. ThinkBook makine tipi 21J8 ile "Legion 5" adı ve 83RU ile "ThinkBook 16p" adı yazılabilir kabul ediliyor. Öneri: makine tipi ve pazarlama adı birbiriyle çelişiyorsa yalnız envanter.

## Derleme ve süreç bulguları

### B1 · Kritik (engelleyici) · Helper kütüphanesi derlenmiyor
- `crates/centurion-helpers/src/machine.rs:496-497`: `json!` içinde `[...] .into_iter()…` → `error: no rules expected '.'`. Tüm Rust ikilileri ve testleri derlenemiyor. Commit derlenmeden gönderilmiş.
- Düzeltme (yama 1): vektörü makro dışında hesapla.

### B2 · Yüksek · GUI Qt 6.4'te derlenmiyor
- `gui/src/cosearchdialog.cpp:2236`: `QJsonObject::clear()` Qt 6.4.2'de yok. CMake en düşük sürüm olarak 6.4 bildiriyor.
- Düzeltme (yama 1): `initialStock_ = QJsonObject();`.

### B3 · Orta · clippy `-D warnings` başarısız, verify-build.sh kırmızı
- `machine.rs:286` items_after_test_module, `smu/advanced.rs:128,130` suspicious_assignment_formatting (`=-5`), `centurion-cpustress/src/main.rs:385` manual_is_multiple_of. Dördü de stil sorunu.

### B4 · Orta · CO arama yürüyüşünün davranış testleri sessizce devre dışı kaldı
- `gui/tests/co_walk_native_test.py` ve `co_reboot_native_test.py`, `costrategy.cpp` içindeki eski kaynak parçalarını `assert` ile arıyor. Bu yüzden import aşamasında düşüyorlar (temelde geçiyordu). Refine mantığı hiçbir davranış testinde sınanmıyor. Yama 2 güncellenmiş kopyayı ekliyor (bkz. F1).

## İşlevsel bulgular

### F1 · Orta · "Refine by 1" stok tarafındaki sınırı kaçırıyor
- Dosya: `gui/src/costrategy.cpp:51-68` (`coreCandidate`, `up` dalı).
- Tekrar üretme: `gui/tests/co_walk_refine_native_test.py` (yama 2). Refine açık, adım 2–10, tüm limit, start ve kararlı eşik kombinasyonları.
- Beklenen: refine açıkken sonuç tam eşik olmalı.
- Gözlenen: 454.710 refine yürüyüşünün 29.072'si stokta (0) bitiyor. Örnek: adım 2, limit −50, start −50, kararlı −1 → sonuç 0, −1 hiç denenmiyor. Güvenli (kararsız değer asla seçilmiyor, `pass >= stable` her durumda tuttu) ama eksik.
- Öneri: `if (c < pass) return c; return tuning.refine && pass - 1 > floor ? pass - 1 : 1;`. Simülasyonda 909.420 yürüyüşün tamamında 0 sapma ile doğrulandı.
- Ek (Düşük, statik): kayıtlı bir çökme tabanı varken refine, ilk geçişten sonra adım yerine 1'er iniyor. Süre tahmini bunu hesaba katmıyor.

### F2 · Orta · Dynamic Boost aralığı taşınırken geçici geçersiz ara durum
- Dosya: `crates/centurion-helpers/src/lib.rs:473-500` (`FW_PL_CHAINS` içinde `gpu_nv_cpu_boost` / `gpu_nv_ppab` yok), çağıran `legion_wmi.rs` `apply_locked`.
- Tekrar üretme: `review_f86c9e9::boost_interval_intermediate_order` → **FAILED**: (5,10)→(15,20) yazılırken ara durum taban 15 > tavan 10.
- Beklenen: her ara durumda taban ≤ tavan.
- Öneri: `["gpu_nv_cpu_boost","gpu_nv_ppab"]` zincirini `FW_PL_CHAINS`'e ekle.

### F3 · Orta · Bilinmeyen modelde "yalnız envanter" uygulanmamış
- `gui/src/main.cpp:419-429`: "Read-only hardware inventory…" iletisini gösteriyor, ardından `return 1` ile çıkıyor. Envanter penceresi yok. Ayrıntı metni ham JSON ve çevrilmemiş. Ayrıca `sysinfo.cpp` `machinePolicy()` sonucu süreç boyunca önbellekte kalıyor (3 s zaman aşımı, bozuk JSON → boş → kapalı-güvenli; bu kısım doğru).

### F4 · Orta (donanım bekliyor) · `supportsCustom()` olası gerileme
- `gui/src/platformprofile.cpp:108-117`: adında "ideapad" geçen bir handler, `choices` içinde `custom` olsa bile reddediliyor. Genel "lenovo" eşleşmesi kaldırıldı. Kernel handler'ı ideapad olan Legion modellerinde (ör. Legion 7 Gen 6, eski çekirdekler) Custom kaybolabilir. Gerçek `platform_profile_choices` karşılaştırması gerekiyor.

### F5 · Düşük · Türkçe çeviriler eksik
- Yeni eklenen 48 tek satırlık `tr()` dizgesinin 40'ı `gui/i18n/centurion_tr.ts` içinde yok (ör. "Test for 30 s", "Curve Shaper", "Read-only hardware inventory…", "Boot presets paused").

### F6 · Bilgi · `verification_class=clamped`
- Yalnız çıkarım olarak etiketleniyor (`classification_basis`), bu doğru. GUI bu alanı hiç kullanmıyor; arayüz desteği henüz yok.

## Geçen maddeler (çalıştırılarak doğrulandı)
- DMI kapısı: yabancı üretici red; 83RU/16AFR10H; CN adları (Y9000P, R9000K, G5000, "XY9000" red); 10 ek model hem tiple hem adla; IdeaPad Slim ve ThinkPad red; "Legion Future/ZZZZ" yalnız envanter (mevcut test).
- Helper ikilileri DMI olmadan `unsupported` ile kapanıyor: `legion-profile-helper`, `ryzen-co-helper advanced_read`. `--machine-policy` root gerektirmiyor ve `writable:false` döndürüyor.
- Gelişmiş deneme sınırları (`Setting::allowed`): Shaper −20…0 ve en fazla 5 adım; değişmeyen pencere dışı hücreler korunuyor; iGPU −15…0; Fmax yalnız aşağı ve en fazla 300 MHz; tür uyuşmazlığı, yanlış boyut, taşma ve dize değerleri reddediliyor.
- Fan `write_checked`: yazma hatası → geri yükleme ve doğrulama; geri alma sonrası okuma kaybı "could NOT restore" olarak bildiriliyor (başarı gibi görünmüyor); kısmi tablo başarısızlık sayılıyor; sıcak basamak tabanları korunuyor.
- Yerleşik DRAM testi: 16 MiB/2 s PASS; 0 MiB, aşırı MiB ve eksik argüman reddediliyor; SIGINT ile kesildiğinde PASS satırı yok. GUI kararı: PASS satırı yoksa Incomplete, iptal Incomplete, MCE ve "Hardware Error" Fail.
- PM tablosu: 0x00620205 ve 0x994 Fire Range çözücüsünden reddediliyor (mevcut test). MCLK ≤ 0 ise oran gösterilmiyor (statik).
- DDR4 ee1004: ince ofset (negatif), XMP 2 başlığı, kısa EEPROM (mevcut testler). DDR4 modülleri AOD güvenlik tabanına ve UMC çözücüsüne girmiyor (statik).
- ctest 144/144, cargo test (yama 1 ile) tamamı geçti.

## Statik inceleme ile değerlendirilenler (davranış testi değil)
Statik kontroller davranış testinin yerini tutmaz. Aşağıdakiler kod okunarak değerlendirildi, çalıştırılmadı:
- Gelişmiş deneme akışı (beklenen anlık görüntü, kilit, PIN `unlock::refuse(Null)` → sahne onayıyla atlanamıyor, kalibrasyon, boot guard, `trial_keep` red, işçi ve günlük): mantık tutarlı. `Setting::send` gerçek ioctl'e bağlı ve enjekte edilebilir bir posta kutusu yok. Bu yüzden 3. satırda kısmi yazma, ilk geri alma satırında hata ve gecikmeli okumayı bozma senaryoları **çalıştırılamadı**. Öneri: `DriverMb`'yi bir trait arkasına al.
- Eski günlük uyumu: `#[serde(untagged)] Backup` önce `Cpu(Baseline)` dener. Baseline `before` ve `restore` alanlarını zorunlu tuttuğu için bir Advanced kaydı yanlış türe çözülmez.
- Qt Curve Shaper: 5 satır (Minimum…Maximum) × 3 sütun (Cold/Moderate/Hot), JSON `[[i8;3];5]` ile aynı sırada. Okumadan önce deneme düğmesi kapalı; özellik değişince düğme kapanıyor ve yeniden okuma gerekiyor; yanıt bağlamı pencereye bağlı. Satır ve sütunların firmware anlamı **donanım bekliyor**.
- ZenSMU: yalnız /usr/bin ve /usr/local/bin; 1 MiB çıktı sınırı; 15 s zaman aşımı; başlatma hatası işleniyor; bloklamayan QProcess.
- Sahne/OSD: OSD kapalıysa toast yok; önceki toast siliniyor; tetikleyici ve hatalı adım gösteriliyor; Home sahne durumu 3 s'de bir güncelleniyor.
- Phoronix XML: QXmlStreamWriter kaçışı kullanıyor; çekirdek değerleri yalnız doğrulama ve reset başarılıysa yazılıyor. Ayrıştırma ve PTS içe aktarma **sınanmadı** (PTS yok, kod diyalog içinde).
- Güç geri alma: başlangıç değerlerinden biri okunamazsa yazma yok; ters sırada geri alma; başkasının değiştirdiği alan ezilmiyor; önceki değer 0 ise geri yükleme yapılmıyor ve `verified:false` dürüstçe bildiriliyor.
- Sürekli onay: 500 ms aralık; başarısızlıkta tek kademe geri dönüş ve sayaç sıfırlama; kutu kaldırılınca bitiş; iki şüpheli yeniden başlatma veya boot guard otomatik devamı durduruyor.

## Henüz uygulanmamış
- Bilinmeyen model için GUI envanter kipi (F3).
- Aramadan önceki stok ölçümü yalnız "sürekli onay" açıkken yapılıyor ve yalnız dışa aktarılıyor; sonraki ölçümle karşılaştırılmıyor.
- GUI'de `verification_class` / `possible_clamp` gösterimi.
- `/etc/centurion/verified-rsmu` için hiçbir profil gelmiyor (tasarım gereği; gelişmiş yazma her yerde kapalı).

## Donanım bekleyen
RSMU 0x84/0x6E/0xD7 okuma ve 0xA6/0xA7/0x70 yazma anlamı; Shaper satır ve sütun eşlemesi; WMI GameZone/Other GUID ayrımı, WMAC/WQA6 object_id ve pahalı blok davranışı; gerçek fan EC'si; CAPDATA ve vBIOS sınırları; GKCN 53/54, Legion 7 Gen 6, Gen 10 OLED ve NonGaming platform-profile choices; XMP 3 ve EXPO profil ofsetleri (bilinen SPD dökümü yok, yalnız yapay testler); FCLK/UCLK/MCLK ve mobil STAPM/PPT birimleri; AOD; OSD görsel kontrolü; gerçek askıya alma ve yeniden başlatma.

## Test için yapılan değişiklikler (ayrı yamalar, gönderilmedi)
- `0001-…build-fixes…patch`: B1 ve B2 için en küçük derleme düzeltmeleri (birleştirme için değil, testleri koşturmak için).
- `0002-…adversarial-regression-tests.patch`: machine, smu/advanced, fan_table, lib (boost sırası, bilerek başarısız), memtest_test.cpp (Builtin), co_walk_refine_native_test.py (F1'i gösterir; bilerek başarısız).

İki yama worktree'de yerel commit olarak da duruyor (1360cf7 ve 1e52350, detached). Uzak dala hiçbir şey gönderilmedi.
