# Centurion ada3751 — bağımsız test raporu

Tarih: 17 Aralık 2026. Kapsam tek commit: ada3751 ("Extend Ryzen verification and memory diagnostics, guard firmware by feature and serialize scene publication"). Önceki commit c8d912a. 362592a devrinin daha önce çalıştırılmamış kontrolleri de hedef üzerinde yeniden değerlendirildi.

## Ortam ve kimlikler

| Öğe | Değer |
|---|---|
| Hedef SHA | ada3751152307f0ad7ba12e4878e27ff81b25771 (origin/experimental ile aynı) |
| Ağaç kimliği | 5256567bb1e2082d626db84de73f527ad09385a3 (beklenenle aynı) |
| Worktree'ler | ../centurion-qa-ada3751 (hedef + test yamaları), ../centurion-base-c8d912a (karşılaştırma), ../centurion-clippy-ada3751 (temiz hedef) |
| Kullanıcı | Testler ve DRAM denemesi `tester` (root olmayan) ile koştu. İlk `cargo test` turu root ile koştu ve aynı sonucu verdi. |
| Çekirdek | Linux 6.18.44 (bulut VM, 4 vCPU, SMT yok, DMI/SMU/WMI/ACPI/EDAC yok) |
| Rust | rustc 1.97.0, cargo 1.97.0 |
| C++ | g++ 13.3.0, CMake 3.28.3, Ninja 1.11.1, Qt 6.4.2 (Ubuntu paketleri) |
| Python | 3.13.18 |
| Referans | brauliobo/zensmu aca7428 (salt okunur klon) |

Ana depodaki yerel değişikliklere dokunulmadı. Kapsayıcıya Qt 6 geliştirme paketleri kuruldu ve `tester` kullanıcısı eklendi. Sudo/pkexec, Centurion kurulumu ve gerçek aygıt erişimi yok. Hiçbir izin profili (`/etc/centurion/verified-rsmu`) oluşturulmadı. Uzak dala gönderim yapılmadı.

## Komutlar ve çıkış kodları

| Komut | ada3751 | c8d912a (aynı ortam) | ada3751 + test yamaları |
|---|---|---|---|
| `git rev-parse HEAD HEAD^{tree}` | beklenen kimlikler | — | — |
| `git diff --check c8d912a HEAD` | 0 | — | — |
| `git diff --stat 362592a HEAD` | 0 (46 dosya, +1915/−210) | — | — |
| `git diff --check f86c9e9 362592a` | 0 | — | — |
| `git diff --stat 2986ea1 HEAD` | 0 (57 dosya, +3376/−221) | — | — |
| `cargo check --workspace --locked --all-targets` | 0 | — | — |
| `cargo test --workspace --locked` | **101** (ilk hatada durdu) | — | — |
| `cargo test … --no-fail-fast` | **101**: 969 geçti, **1 başarısız**, 11 yok sayıldı | 0: 967 geçti, 0 başarısız, 11 yok sayıldı | 101: 983 geçti, **2 başarısız (bilerek yazılmış bulgu testleri)**, 11 yok sayıldı |
| `cargo build --workspace --locked --bins` | 0 | — | — |
| `cargo clippy … -D warnings` (verify-build.sh) | 0 | — | — |
| `python3 -m unittest discover -s tests -p 'test_*.py'` | 1 (66 test, 1 F) | 1 (aynı hata) | — |
| `python3 -m unittest discover -s tests -p '*_test.py'` | 0 (19 test) | — | — |
| `python3 -m unittest discover -s gui/tests -p '*test.py'` | 1 (68 test, 1 F, **8 E**) | 1 (67 test, 1 F, 7 E) | — |
| `gui/tests/*_test.py` ve `tests/*.py` tek tek betik olarak | 79 betikten 10'u ≠0 | 79 betikten 9'u ≠0 | — |
| `cmake -S gui -B build-verification/gui …` | 0 | — | — |
| `cmake --build build-verification/gui --parallel 4` | 0 (860/860) | — | — |
| `QT_QPA_PLATFORM=offscreen ctest …` | 0 (144/144) | çalıştırılmadı (hedefte hata yok) | costrategy testi: 0 (7 yeni senaryo) |
| `target/debug/centurion-cpustress dram 16 2` | 0 — `DRAM cache flush: true`, `Status: PASS (222 sweeps, 4 workers)`, EDAC yok uyarısı | — | — |
| `centurion-cpustress physical --load sse --seconds 2` | 0 (pass) | — | — |
| `physical --load co` / `--load hop` / `--cpus 0` | 3 (init_failed, beklenen ret) | — | — |

Notlar:
- `cargo test` sayımlarında alt süreç olarak yeniden çağrılan üç "1 passed … filtered out" satırı çıkarıldı.
- cmake yapılandırmasına `-G Ninja` eklendi. Derleyici bayrakları aynı.
- Boş test keşfi yok. `tests/` altında `fixtures/amdgpu` dışında unittest dışında kalan betik yok. `gui/tests/*static_test.py` dosyaları ayrıca betik olarak koşuldu.
- Python'daki kalan hatalar (`test_session_audit_static`, gui/tests altındaki 7 içe aktarma hatası, `scene_wifi_contract_static_test` ve 4 alt FAIL) c8d912a'da da aynı. **Tek yeni Python hatası `tur38_scene_lifecycle_static_test` (B2).**

### Sayım özeti

| | Geçti | Kaldı | Engellendi (donanım/root) | Atlandı / yok sayıldı |
|---|---|---|---|---|
| Rust (hedef, yamasız) | 969 | 1 | — | 11 (#[ignore], donanım) |
| Rust (yamalı) | 983 | 2 (bulgu) | — | 11 |
| Qt ctest | 144 | 0 | — | 0 |
| Python tests/ | 65+19 | 1 (önceden var) | — | 0 |
| Python gui/tests | 59 | 9 (1 yeni) | — | 0 |
| 18 madde (aşağıdaki tablo) | 8 otomatik testle, 10 kod incelemesiyle | 6 bulgu (B1–B6) | 39, 42, 44, 54, 55 ve 59'da donanım ister | — |

## Bulgular — önem sırasıyla

### B1 · Orta · `cargo test` kırık: yeni modeller eski test sayısını bozdu
- Dosya: `crates/centurion-helpers/src/machine.rs:475` (`extra_models_require_a_lenovo_identity`).
- Tekrar üretim: `cargo test -p centurion-helpers --lib machine::tests::extra_models_require_a_lenovo_identity`.
- Beklenen: test geçmeli. Commit diğer testteki sayıyı (`additional_models_by_type`) 14'e çekti.
- Gözlenen: `left: 14, right: 10` paniği. Döngüdeki 14 modelin hepsi model başına doğrulamalardan geçiyor. Yalnız sabit sayı eskimiş. `cargo test` (fail-fast) bu yüzden sonraki crate'leri hiç çalıştırmıyor.
- Öneri: sayıyı 14 yap ya da `ADDITIONAL_MODELS` satır sayısından türet. Düzeltme yama 0001'de.

### B2 · Düşük · Yeni Python statik kontrol hatası (tur38)
- Dosya: `gui/tests/tur38_scene_lifecycle_static_test.py:24`. Kaynak değişikliği: `gui/src/scenes.cpp:2216`.
- Tekrar üretim: `python3 gui/tests/tur38_scene_lifecycle_static_test.py` → `IndexError` (modül içe aktarılamıyor).
- Gözlenen: test `step.apply([this, step]` metnini arıyor. Yeni yakalama listesi `[this, step, completed, generation=transactionId_]`. c8d912a'da bu betik 0 ile çıkıyor.
- Öneri: aramayı `step.apply([this, step,` olarak gevşet ve çift callback koruması için `std::exchange(*completed,true)` iddiasını ekle.

### B3 · Orta · DRAM önbellek temizleme dört desenden yalnız ikisini kapsıyor
- Dosya: `crates/centurion-cpustress/src/main.rs:432` (`if pass%4>=2 {flush_lines(chunk);}`). Desen seçimi `dram_word`: `(pass/2)%4`.
- Tekrar üretim: yama 0002'deki `review_ada3751::every_pattern_is_verified_after_a_cache_flush` testi → `patterns without a flushed read: [0, 2]`.
- Beklenen: CHANGELOG ve arayüz "cache flush phases" diyor. Her desen ve tersi en az bir kez önbellekten temizlenmiş okumayla doğrulanmalı.
- Gözlenen: `pass%4>=2` yalnız desen 1 ve 3 için doğru. Adres karması (0) ve yürüyen bir (2) desenleri hiç temizlenmiş okumaya girmiyor. 16 MiB gibi küçük testlerde bu desenler L3'ten doğrulanıyor. Ayrıca tek işçili genişlik (`main.rs:465`, `pass%16<2`) yalnız desen 0'da kullanılıyor.
- Öneri: temizleme fazını desenden bağımsız yap (örneğin `(pass/8)%2==1`, böylece her desen 16 tarama içinde iki kez temizlenir) ve tek/çoklu işçi fazını da desenden ayır. Sahte PASS yok: bozulma, işçi hatası ve EDAC artışı yine hata veriyor.

### B4 · Düşük · EXPO imzası iki yuvada bulunursa profiller iki kez listeleniyor
- Dosya: `crates/centurion-helpers/src/memory_spd.rs:96` (`for base in [640,832]`, `break` yok).
- Tekrar üretim: yama 0002'deki `memory_spd::review_ada3751::expo_signature_in_both_slots_is_listed_once` → `left: 2, right: 1`.
- Beklenen: ZenSMU aca7428 (`ops/memory/spd.rs` `decode_ddr5_oc_blocks`) ilk bulduğu EXPO bloğunda duruyor.
- Öneri: ilk EXPO bloğundan sonra döngüden çık. Bozuk ya da çakışan dökümde aynı profil iki satır olarak görünmemeli.

### B5 · Düşük · Sahne kirası artık donanım adımları boyunca tutuluyor; gamemode tarafında zaman aşımı yok
- Dosyalar: `crates/centurion-helpers/src/bin/centurion-gamemode.rs:845` (kilit) ve `:1139` (bırakma); `user_lock` `:564-573` (engelleyen `flock`, süre sınırı yok). GUI: `gui/src/scenes.cpp:1783` ve `:2320`.
- Senaryo (statik inceleme; iki süreç ve polkit gerekir): GUI bir sahnede pkexec parola istemi ya da uzun bir helper adımında beklerken oyun başlar. `centurion-gamemode PRE` `scene-write.lock` için süresiz bekler. Ters yönde GUI her 250 ms'de yeniden dener (`scenes.cpp:1758-1780`).
- Gözlenen: kendi kendine kilitlenme bulunmadı. `apply_scene` içinde yalnız ayrı `scene.json.lock` alınıyor. Ertelenen GPU işçisi kilidi bıraktıktan sonra yeniden alıyor. Çift callback ve eski generation korunuyor (`scenes.cpp:2216-2218`). Başarısız sahnede ertelenen GPU düşüyor. Kilit yalnız `finish()` içinde bırakılıyor. Hiç dönmeyen bir adım kirayı uygulama kapanana kadar tutar ve oyun geçişini bekletir.
- Öneri: gamemode'da `LOCK_NB` ile sınırlı bekleme (örneğin 10 s) ve açık "scene busy" günlüğü ekle. GUI adımlarına üst süre sınırı koy ya da `pkexec` beklemesinden önce kirayı bırakıp generation ile yeniden doğrula.

### B6 · Düşük · Sürekli doğrulamada geçersiz zamanlayıcı okunabiliyor
- Dosya: `gui/src/cosearchdialog.cpp:2641` (`cleanTime_.elapsed()`), başlatma `:2343-2348`.
- Senaryo: onaylama turu "Repeat confirmation" kapalıyken başlar. Kullanıcı tur sürerken kutuyu işaretler. `finishTrial` `repeat==true` olur, `cleanTime_` hiç başlatılmamıştır.
- Gözlenen: geçersiz `QElapsedTimer` üzerinde `elapsed()` Qt'de tanımsız. Ekranda anlamsız saniye görünebilir. O turda `physical` yükü de çalışmamış olduğu halde tur "clean round" sayılır.
- Öneri: `repeat` için `cleanTime_.isValid()` şartı koy ya da ilk temiz turu sayaca katma.

### Gözlemler (hata değil, karar gerektirir)
- G1 `trial.rs:199-213` `restore_advanced`: canlı okuma başarısızsa temel değer körlemesine yeniden yazılıyor. Ardından doğrulama başarısız olursa durum `unknown` kalıyor, kilit ve boot guard işareti sürüyor (madde 51 beklentisiyle uyumlu). Okuma yokken yazmanın istenip istenmediği belgelenmeli.
- G2 `advanced.rs:304-318` `verify_against`: sonradan oturan kısıt (eski, ara, ara) `clamped` değil `conflict` sayılıyor. Geç oturan hedef (eski, eski, hedef) `Ok`. Sınıflandırma ihtiyatlı. `clamped` yalnız üç kararlı ara okumada, `classification_basis` "firmware cause inferred" ile veriliyor. Firmware kanıtı iddia edilmiyor.
- G3 ZenSMU, Dragon Range'de STAPM (MP1 0x4F) ve Slow (MP1 0x5F) yollarını da tanımlıyor. Centurion bunları Dragon Range için kapalı tutuyor. Bu ihtiyatlı bir fark, hata değil.
- G4 `costrategy.cpp:257, 389`: eski bir all-core günlüğü `tuning.refine=true` taşıyorsa devam ettiğinde adım boyu 5 yerine `step` olur. Sürüm numarası değişmedi. Daha ihtiyatlı bir yön ama davranış sessizce değişiyor.
- G5 `centurion-cpustress physical` kullanım metni yalnız `sse` diyor, ayrıştırıcı `avx2|avx512|power` da kabul ediyor (`main.rs:78, 97`).

## 18 madde — sonuç tablosu

Durum: **G** = otomatik test geçti, **K** = kod incelemesi ve/veya sahte girdiyle doğrulandı, **B** = bulgu, **D** = donanım ya da root gerektiren alt adım (çalıştırılmadı).

| No | Sonuç | Kanıt |
|---|---|---|
| 39 | K + D | `physical` yükü fiziksel çekirdek başına ilk çevrimiçi iş parçacığını seçiyor (`topo::cores`). Ayrıştırma ile çalıştırma arasında topoloji değişirse `init_failed`. Stok ölçümü yoksa arama sıfırlanıyor. 500 ms bekleme ve 15 s SSE ön testi koddan doğrulandı. Uyku ve iptal `cleanTime_`'ı sıfırlıyor. **SMT açık/kapalı geçişi root gerektirir (D)**. B6 bu maddeye ait. |
| 40 | G | Yama 0002'deki 7 senaryo: −5 → −12 kaldı → −6, −7, −8 → −7 onayı. 1/2/10 adımları, ilk adım hatası, alt sınır ve refine kapalı eski davranış doğrulandı. Eski günlük için G4. |
| 41 | K | `ryzen-co-helper.rs:208-250`: aynı hedef, eski değer, üç sabit ara değer (clamp), dalgalı sonuç, hedefi görüp kaybetme (`lost_target`) ve geç oturma ayrı sınıflanıyor. Sınıflandırma (`verification`) ile geri alma (`rollback_verification`) ayrı alanlar. Erişilemeyen okuma `unavailable`. G2'ye bakın. Gerçek SMU enjeksiyonu için sahte sürücü kancası yok. |
| 42 | G + K | Shaper yalnız Fire Range ailesinde (yama 0002 `feature_matrix`). Granite ayrımı marka sözcüğü + PM 00620105/00620205. 9955HX3D Granite sayılmıyor ve 83RU/SMCN/00621202 şartına düşüyor. Strix'te Shaper eşlenmiyor. Threadripper `host_spec` ile reddediliyor. 15 hücre okuma `0x84` ve yazma `0xA6`, ZenSMU zen5_desktop ile aynı. **Gerçek 9700X/9950X3D okuması D**. |
| 43 | G | Yama 0002 `igpu_pairs_match_zensmu`: Cezanne C6/53, Rembrandt 30/B7, Phoenix/Hawk/Strix/Krackan/Halo 20/1F, Dragon/Fire D7/A7, hepsi ZenSMU ile aynı. `apu_display_requires_the_internal_bridge`: NVIDIA, ses işlevi, yuva kartı, köprü arkası, yanlış köprü ve eksik sysfs reddediliyor. Eksik sürücüde `mailbox` hata veriyor. |
| 44 | K | Dragon Range PPT yazma ve geri alma `mailbox(name,true)` ile MP1 0x3E. Okuma PM tablosundan geliyor. TDC 0x57, EDC 0x58, Tctl 0x59, Scalar 0x5B (×100), Fmax 0x70 RSMU, ZenSMU zen4_desktop ile aynı. Birimler: mW, mA, tam °C. Başarısız komut başka posta kutusunda tekrarlanmıyor. **Gerçek SMU D**. |
| 45 | G + B | CPUID'e bağlı destek, hizasız başlangıç, kısmi son satır, tek ve paralel çağrı testi geçti. Desteğin yokluğu `DRAM cache flush: false` olarak bildiriliyor. B3. |
| 46 | K | Hata satırı XOR maskesi, byte konumu, işçi, ikinci okuma (`repeat=`) ve işçi sayısını ayrı veriyor. EDAC artışı ayrı satır. GUI UMC ve fabric anahtar sözcüklerini ayrı sayıyor ve "diagnostic clues" olarak sunuyor. İlgisiz MCE FCLK sayılmıyor. |
| 47 | G | Yama 0002: CRC, tek/çift rank, x4/x8/x16, asimetrik paket, 3DS, bilinmeyen yoğunluk, CAS yüksek aralık, ince düzeltmeler, tRFC4, tWR, tRRD, tWTR, tFAW, tCCD_L ve kısa tamponlar. |
| 48 | G + B | XMP 2 / XMP 3 / EXPO profil bayrakları, çakışan blok, sınır kesimi, tRC, tRAS, tWR, tRFC ve saat dönüşümü ZenSMU ofsetleriyle aynı. DDR5 voltajı ham kod olarak kalıyor, `vdd_mv` yalnız XMP 2'de. B4. Gerçek EEPROM dökümü depoda yok, sentetik dökümler kullanıldı. |
| 49 | K | `pmtable::memory_clocks`: 00540108 → 0x118, 00540208 → 0x11C, Fire/Granite → 0x11C, +16/+32 aralık. ZenSMU `layouts.rs` ile aynı. Uzunluk eşitliği, 100..8000 MHz aralığı ve bilinmeyen sürümde `None` sıfır ve NaN'ı eliyor. PM yolu sabit olduğu için birim testi yazılamadı. |
| 51 | G + K | Yama 0002 `marker_states`. Pencere bittikten sonra başlayan deneme ve yeniden başlatma: `arm` tetikleniyor, otomatik ayarlar duruyor. Yanlış kimlik ve bozuk günlük `guard_pending`. Başarısız geri alma işareti temizlemiyor. Aynı açılışta `reset` reddediliyor. Sonraki açılışta `reset` temizliyor. `trial_revert` kurtarma yolu açık. G1. |
| 52 | K | `inventory()` `mapped`, `probe_allowed` ve `write_profile` alanlarını ayrı veriyor. `qualified_name` kök sahipli dizin (`root_only_dir`) ve `read_root_file` (O_NOFOLLOW, uid 0, g/o-w) istiyor. Eksik CPU/BIOS/SMU/PM kimliğinde false dönüyor. İzin dosyası oluşturulmadı. |
| 53 | K | `legion-firmware-helper.rs:43-53`: tek ya da karma toplu istekte yetkisiz bir alan varsa yazmadan önce ret. `fw_oc_write` ve `fw_oc_status` alan bazında da denetliyor. WMAC/WQA6 erişimi `oc_layout()` ve nesne varlığına bağlı. Tam sayı olmayan değerler `as_i64` ile reddediliyor. |
| 54 | K | `policy()` `bios_discovery_only`, `oc_fields` ve `ryzen` envanterini salt okunur veriyor. `verified_firmware` ve `oc_allowed` yalnız tam SMCN19WW/SMCN20WW sürümünü kabul ediyor. MUX ve logo yolu değişmedi. **Gerçek BIOS D**. |
| 55 | K + B | B5. Bağımsız harici komutlar dokümanda atomik sayılmıyor. **İki süreçli canlı yarış D** (oturum, gamemoded ve polkit gerekir). |
| 58 | G | Yama 0002: 4 yeni kayıt ad, MTM, 10 karakterli MTM, yanlış üretici, Legion adı + NonGaming tip, 83RU + NonGaming ad, 14 modelin bütün ad çiftleri. Yeni modellerde Legion RGB kapalı. B1 bu maddeye ait. |
| 59 | K | `lighting::stream` NonGaming'de root denetiminden önce reddediyor. `od_backend`: GameZone yanıtı 1 → GameZone, 0/2/0xffffffff → yok (WMAE'ye düşmüyor), hata → WMAE. GameZone yöntemi yoksa WMAE. CAPDATA sysfs kancası olmadığı için **WMAE çelişkisi otomatik test edilemedi (engellendi)**. Gen 6 ve GKCN 53/54 kuralları değişmedi. |

## Önceki 362592a devrinin kontrolleri ve c8d912a düzeltmelerinin korunması

| Konu | Sonuç |
|---|---|
| c8d912a DMI çakışma kontrolü | Korunuyor ve genişletildi (`machine.rs:76-87`, `known_at`). Ad–ad çelişkisi artık yakalanıyor. |
| Güvenli dizin (S6) | Korunuyor: `root_only_dir("/etc/centurion")` (`smu/advanced.rs:129`, `qualified_name`). |
| Kurtarma kilidi (S1/S2) | Korunuyor: `calctx::recovery_lock` (`calctx.rs:45`). `before_write(true)` gelişmiş denemenin sonucunu CPU CO reset'ini engellemeden deniyor. |
| Aralık içindeki kısmi geri alma (S3) | Korunuyor: `restore_advanced` dış değeri ezmiyor (`trial.rs:204-207`). `between` testi satır bazlı kısmi yazmayı kabul ediyor. |
| Firmware izinleri, MUX, logo, AOD | MUX/logo/AOD yolu değişmedi. Firmware OC izni artık alan bazında (madde 53). Zorlanmış ekran ve AOD düzenleme hâlâ `verified_firmware` (83RU, 16AFR10H, SMCN19WW/20WW). Sahte WMI/EFI ile uçtan uca yazma testi bu turda yazılmadı. |
| Kurtarma (logo, AOD yedekleri) | Bu commit dokunmadı. Mevcut birim testleri geçiyor. |
| Yerel ACPI AOD (AM01/03/08/04/06; AM02/05 asla) | Bu commit dokunmadı. Mevcut testler geçiyor. 4120 baytlık ioctl için sahte `/dev/ryzen_smu` kancası yok (engellendi). |
| SMU/PBO, Fire Range PM 0x00621202 / 0x994 | Fire Range yolu değişmedi. 0x00620205 Granite tablosu limit ofsetleri (PPT 0x08, TDC 0x20, EDC 0xFC, THM 0x28) ZenSMU ile aynı. 0x5B4 Fire Range çözücüsünde kalıyor. |
| Mobil DPTC | MP1 0x14/0x15/0x16, ZenSMU apu1_base ile aynı. Fire Range ve Dragon Range bu yolu kullanmıyor. İzin yokken yazma sayısı sıfır (`send` → `qualified()`). |
| Süreli işlem sınırları | Mevcut `bounded_trials` testi: en fazla 5 birim ve yüzde 10, Scalar 1, Fmax 300 MHz, Shaper/iGPU eski sınırlar. Testler geçiyor. |
| Bellek testi | DRAM denemesi PASS. EDAC her taramada denetleniyor. Sayaç kaybı hata, baştan yokluğu uyarı. B3. |
| Arşiv (Markdown/JSON/Phoronix XML) | Bu commit dokunmadı. Mevcut testler (ctest 144/144, Rust) geçiyor. Phoronix içe aktarma ayrıca denenmedi (araç yok). |
| Qt/Rust model kararları, fan/güç, CO, SPD regresyonları | Mevcut test takımları geçiyor. Yeni gerileme yalnız B1 (Rust) ve B2 (Python statik). |

## Donanım doğrulaması gerektiren adımlar (çalıştırılmadı)

SMT açma/kapama; gerçek ryzen_smu/RSMU/MP1 okuma ve yazmaları (9700X, 9950X3D, Dragon Range, mobil APU'lar); WMI/GameZone/WMAE yanıtları; EFI logo/AOD yazma ve geri alma; gerçek boot_id ile yeniden başlatma; iki oturumlu Qt + gamemode yarışı; EDAC/MCE üreten bellek hatası. **Donanım doğrulaması olmadan hiçbir yazma profili onaylanmamıştır.**

## Test yamaları

- `0001-review-ada3751-update-stale-additional-model-count-i.patch`: yalnız B1 test düzeltmesi. Bununla hedefte `cargo test` yeşile döner.
- `0002-review-ada3751-isolated-regression-tests-items-40-42.patch`: 15 Rust + 7 C++ senaryo. Donanım, root ve ağ gerekmiyor. Sonuçlar: 20 geçti, 2 bilerek başarısız (B3, B4). Bu iki test ilgili düzeltme gelene kadar kırmızı kalmalı.

Her iki yama da ada3751 üzerinde `git apply --check` ile temiz uygulanıyor.
