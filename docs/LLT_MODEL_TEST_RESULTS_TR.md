# LLT model kataloğu · test sonuçları

Devir: [LLT_MODEL_HANDOFF_TR.md](LLT_MODEL_HANDOFF_TR.md). Taban `3166ca27f8efb2f5828d64fa392d02acc3b25f16`,
test edilen experimental `df85c23f50f37637225c207ac855269d1803be0b`, düzeltmeler `claude/zen-rubin-ac92yk` dalında.
Ortam bulut kapsayıcısı: Legion donanımı, gerçek DMI, WMI, HID ve EC yok. Aşağıdaki her sonuç fixture,
statik inceleme veya gerçek yardımcı ikilisinin sahte DMI ile çalıştırılmasıdır. Donanımda yazma doğrulanmadı.

## P0 · Derleme ve test komutları

| Komut | SHA | Sonuç |
|---|---|---|
| `cargo test --workspace --locked` | df85c23 | **Başarısız**: `tests/properties.rs` `dmi::machine_type_wins` (4/10 karakter MT kuralı; test 5–8 karakter bekliyordu). Cargo ilk başarısız hedefte durduğu için sonraki hedefler çalışmadı. |
| `python3 tests/test_llt_model_sync_static.py` (CI adımı) | df85c23 | **Başarısız**: 3/5 (14→32 ek model, 3'lü `MACHINE_TYPES` biçimi, `15AGP`/`16AGP`). |
| `cargo test --workspace --locked` | düzeltme sonrası | 1006 geçti, 0 başarısız, 11 atlandı (hepsi performans, simülasyon veya canlı donanım testi `#[ignore]`). |
| `cargo clippy --workspace --all-targets --locked -- -D warnings` | düzeltme sonrası | Temiz. |
| `python3 tests/nvcurve_safety_static_test.py` | düzeltme sonrası | Geçti. |
| `cmake -S gui -B build/gui -DBUILD_TESTING=ON` | df85c23 | Yapılandırılıyor ama `BUILD_TESTING` kullanılmıyor (CMake uyarısı), test hedefi oluşmuyor. Projenin seçeneği `-DCENTURION_BUILD_TESTS=ON`. |
| CI GUI adımları (`-DCMAKE_BUILD_TYPE=Debug -DCENTURION_BUILD_TESTS=ON -DCENTURION_SANITIZE=ON -DCENTURION_LTO=OFF`, `cmake --build -j2`, `ctest`) | düzeltme sonrası | Derleme temiz; `ctest` 144/144 geçti. |
| CI GUI Python adımları (44) | düzeltme sonrası | 40 geçti. 4 başarısız (`console_watch_static_test`, `tur29_contract_static_test`, `scene_wifi_contract_static_test`, `palettecontrast_native_test`); dördü de taban `3166ca2`'de aynı şekilde başarısız, bu değişiklikten değil. |

## P0 · DMI fixture matrisi

`machine.rs` içindeki `llt_handoff_tests` modülü 103 oyun ve 32 ek kaydın tamamında çalışır.

| Durum | Beklenen | Gerçekleşen |
|---|---|---|
| 4 karakter MT, küçük harf MT, 10 karakter MTM (büyük ve küçük) | Tanınır | Tanınıyor (135/135) |
| Boş, `Not Specified`, `None`, `Default string`, `To Be Filled By O.E.M.` adlar | Tipten etiket | Tanınıyor |
| 3, 5, 9, 11 karakter ve tireli ürün adı | Reddedilir | Reddediliyor |
| Boş, ASUS, Dell, `LENOVO Inc` üretici | Reddedilir | Reddediliyor |
| Oyun tipi + başka aile adı (LOQ/Legion/IdeaPad Gaming/ThinkBook/Yoga/ThinkPad/IdeaPad) | Yazma kapalı | Kapalı |
| Ek model tipi + oyun veya ThinkPad adı | Yazma kapalı | Kapalı |
| Yalnız tipten tanınan tüm kayıtlar | `requires_discovered_wmi` | Doğru (135/135) |
| Ek modeller (Yoga/ThinkBook/IdeaPad/Slim) | Legion RGB engeli | Engelli (32/32) |
| `83RU` + boş ad, `Not Specified` | BIOS/OC izni yok | Yok |
| `83RU` + yalnız `16AFR10H` sürümü | BIOS/OC izni yok | **Hata: izin veriyordu**, düzeltildi (aşağıda) |

Sabit ACPI adresi (statik inceleme, `legion_wmi.rs`): `WMAE`/`WMAA` blokları keşfedilmezse `acpi_raw_inner`
çağrıyı reddediyor. `WMAC`/`WQA6` yalnız `oc_layout()` ile açılıyor. VPC2004 ve fan yöntemi WMI veriyolundan
bulunuyor. `requires_discovered_wmi` doğruysa panel Over Drive arka ucu kapanıyor, doğrulanmış WMAE anahtarları
sunulmuyor, profil yazımı çekirdeğin `choices` listesiyle sınırlanıyor. Klavye RGB komutlarını HID yoklaması
ve `rgb_firmware_controlled` yönetiyor. `lighting_hints` hiçbir kod yolunda özellik açmıyor (yalnız envanter JSON'u).

## P1 · `legion-profile-helper --machine-policy` (gerçek ikili, sahte DMI)

`unshare -m` ile `/sys/class` üzerine tmpfs bağlanıp `/sys/class/dmi/id` fixture'ı yazıldı.
Home → Device info (`device_report`) ve `--machine-policy` aynı `machine::info()` sonucunu kullanıyor.

| MT | DMI adı | BIOS | Seri / nesil | Beklenen | Gerçekleşen |
|---|---|---|---|---|---|
| 82N6 | boş / `Legion 7 16ACHg6` | GKCN58WW | Legion 7 / 6 | Gen 6 RGB engeli | `keyboard_rgb_block` dolu |
| 83Q8 | boş | GKCN58WW | Legion 7 / 11 | Panel kısıtı | `panel_od_restricted: true` |
| 82K2 | boş / `IdeaPad Gaming 3 15ACH6` | GKCN58WW | IdeaPad Gaming / 6 | Ters Fn Lock | `fn_lock_inverted: true` |
| 83JE | `LOQ 15IRX10` | GKCN58WW | LOQ / 10 | Normal Fn Lock, 24 bölge ipucu | `false`, `24-zone` |
| 83RU | `16AFR10H` | SMCN19WW | Legion Pro 7 / 10 | BIOS/OC izni yok | `aod_edit: false`, `firmware_oc_layout: false` |
| 83RU | `Legion Pro 7 16AFR10H` | SMCN19WW | Legion Pro 7 / 10 | Mevcut doğrulanmış yol | `aod_edit: true`, `firmware_oc_layout: true` |
| 83AG | boş | GKCN58WW | Legion 9 / 8 | Alternatif düzen | `alternative_layout: true` |
| 82JU | boş | GKCN58WW | Legion 5 / 6 | Panel istisnası | `panel_lighting_excluded: true` |
| 83E2 | boş | GKCN58WW | Yoga / 9 | NonGaming, keşif WMI | RGB engeli, `requires_discovered_wmi: true` |

Nesiller (fixture, ad boş ve dolu, `product_serial` var): 81SX 0, 82B1 5, 82JU 6, 82RF 7, 82XV 8, 83GS 9,
83JE 10, 83Q8 11. `Legion 7`, `LOQ15`, `Legion5` ve seri numarası nesil vermiyor.

Eski yardımcıyla GUI: `sysinfo::fnLockInverted()` anahtar yoksa önceki `ideapad gaming` ad kontrolüne dönüyor
(statik inceleme). Eski yardımcı ve yeni GUI birlikte çalıştırılmadı.

## LLT karşılaştırması (dev `20af9c85`)

ZIP açılamadığı için dev dalındaki iki dosya indirildi. `MachineTypeMap` 2.34.0 ile aynı, Centurion tablosunun
alt kümesi ve seriler eşleşiyor. Spectrum 24 bölge ve tuş başına listeleri, `83G0`/`83AG` alternatif düzeni ve
`82JH`…`82NW` panel istisnası `lighting_hints` ile birebir aynı. `AllowedModelsPrefix` listesine Centurion yalnız
`15AGP` ve `16AGP` ekliyor. Diğer 50+ tip LLT haritasından gelmiyor (Lenovo Support / LenovoLegionLinux).

## Yapılan düzeltmeler

1. `mapped_83ru_at`: `16AFR10H` kelimesi Legion/LOQ aile adı taşıyan DMI alanında olmalı. Yeni `type_label`
   yolu yalnız platform kodunu kabul ettiği için BIOS/AOD/OC izni adsız 83RU'da açılıyordu.
2. `properties.rs` ve `test_llt_model_sync_static.py` yeni 4/10 karakter kuralına ve 103/32 tabloya güncellendi.
3. Testlenebilirlik için `requires_discovered_wmi_at` ve `mapped_83ru_at` ayrıldı (davranış aynı).

## Açık işler

| İş | Neden açık |
|---|---|
| P2 özellik değerlendirmesi (profil, fan, pil, GPU, klavye, ekran) | Fiziksel cihaz yok. Durum: belirsiz. |
| `lpm-collect.sh --share` çıktıları ve HID kimlikleri | Cihaz başına toplanmalı. Hiçbiri yok. |
| Lenovo Slim serisi Fn Lock kutbu | `fn_lock_inverted` Yoga/ThinkBook/IdeaPad'i ters kabul ediyor, `LenovoSlim` (83D8) normal. Cihazla doğrulanmalı. |
| Aynı oyun ailesinde alt seri çelişkisi | Kaynak düzeltildi: katalogda kesin tanınan çelişkili platform kodu veya aynı platformda katalogla doğrulanabilen farklı seri yazmayı engeller; genel adlar, bölgesel adlar ve belirsiz kısaltmalar korunur. Fiziksel cihazda doğrulama bekliyor. |
| Legion ailesi adı taşıyan LOQ/IdeaPad Gaming DMI kayıtları | Gerçek cihazda ad `Legion` içeriyorsa yazma kapanır. Örnek DMI ile doğrulanmalı. |
| LLT ZIP karşılaştırması | ZIP erişilemedi. Erişildiğinde iki dosya dev `20af9c85` ile karşılaştırılmalı. |
| Devirdeki GUI komutu | `-DBUILD_TESTING=ON` yerine `-DCENTURION_BUILD_TESTS=ON` yazılmalı. |

## 20 Aralık 2026 — DMI çelişki düzeltmesi

`machine.rs` bilinen oyun cihazı tipiyle `product_version`/`product_family` içindeki katalogda tanınan platform ve seri çelişkilerini kontrol ediyor. 83RU + Legion 5 15ARH05H (iki DMI alanında da), 83RU + başka nesil, paylaşılan platform kodunda farklı seri ve 83RU BIOS/OC izin kontrolü için fixture eklendi. Kısaltılmış veya bilinmeyen platformlar ve genel/bölgesel adlar tek başına çelişki kanıtı sayılmıyor. 135 katalog kimliği için mevcut testler korunuyor.

- İzole `machine.rs` Rust testleri (gerçek SMU yerine stub): 28/28 geçti. Yeni kontrol çıkarıldığında hedefli test başarısız oldu.
- LLT model senkronizasyonu: 5/5 geçti.
- Tam workspace/GUI ve fiziksel test yapılmadı. İzole Clippy'de iki mevcut `unnecessary_map_or` uyarısı var; bu uyarı hariç yeni lint hatası görülmedi.
