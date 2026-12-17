# Centurion ecfc8ec — haftalık devir test raporu

17 Aralık 2026. Devir belgesi: `docs/WEEKLY_REVIEW_CLAUDE_TR.md` (4190f22 ile eklendi, ecfc8ec ile genişletildi).

## Kimlikler ve ortam

| Öğe | Değer |
|---|---|
| Kaydedilen uzak experimental ucu | ecfc8ecf5b796b16e270859eca6ee2de2bc64a9f |
| Uzak main (başlangıçta) | c8d912aef2b2fec2a7fcc37d56f53d4b940b573b (experimental'ın 13 commit gerisinde) |
| Karşılaştırma tabanları | 3ab69b5 (ilk tur), 4190f22 (ikinci tur) |
| Devirden sonraki commitler | c3727e8 (Game Mode), 0f9f5f3 (Health Center), ecfc8ec (Execution Log) |
| Makine | Bulut VM, 4 vCPU, Linux 6.18.44, donanım/pkexec/Plasma yok |
| Araçlar | rustc 1.97.0, g++ 13.3.0, CMake 3.28.3, Ninja, Qt 6.4.2 (Ubuntu paketleri), Python 3.13.18 |

Gerçek kullanıcı günlükleri, donanım yazmaları, undervolt ve firmware denemeleri yapılmadı. Testler geçici XDG dizinleri ve sahte yardımcı yanıtlarıyla koştu.

## Komutlar ve sonuçlar

| Komut | ecfc8ec | ecfc8ec + bu commit |
|---|---|---|
| `cargo test --locked -p centurion-helpers` | 0 — 887 geçti, 0 başarısız, 10 yok sayıldı | 0 — 893 geçti, 0 başarısız (3 yeni test; yalıtılmış alt süreçler sonuç satırını ikinci kez yazdığı için her biri iki kez sayılır) |
| `cargo clippy --locked -p centurion-helpers --all-targets -- -D warnings` | — | 0 |
| `cmake -S gui -B build-review -G Ninja -DCENTURION_BUILD_TESTS=ON -DCENTURION_LTO=OFF -DCMAKE_BUILD_TYPE=RelWithDebInfo` | 0 (libxkbcommon yok: yalnız uyarı) | 0 |
| `cmake --build build-review --parallel 4` | 0 (860/860) | 0 |
| `QT_QPA_PLATFORM=offscreen ctest --test-dir build-review --output-on-failure` | — | 0 — 144/144 geçti |
| `python3 -m unittest discover -s tests -p 'test_*.py'` | 1 F | 1 F (3ab69b5'te de aynı) |
| `python3 -m unittest discover -s gui/tests -p '*test.py'` | 68 test, **2 F**, 8 E | 67 test, 1 F, 7 E (3ab69b5 ile birebir aynı) |

ecfc8ec'deki iki yeni Python hatası bayat metin kontrolleriydi: `gui_stage4_static_test` (b7a868c'deki `last()` → `constLast()`) ve `review_2026_12_static_test` (0f9f5f3'teki hızlı basınç yolu). İkisi de güncellendi. Tabanda da bulunan hatalar: `test_session_audit_static.test_incident_read_modify_write`, `scene_wifi_contract_static_test.test_scene_correlation`, dört "favorites/symptoms/incident" denetimi ve yükleme anında düşen yedi statik test modülü (advanced_17, console_watch, health_catalog_redesign, health_ui, palettecontrast_native, six_features, tur29_contract). Bunlara dokunulmadı.

## Bu committeki değişiklikler

1. **Execution Log okuması ayrı iş parçacığında** (`gui/src/scenestab.cpp`). Ölçüm aşağıda. Okuma işi tek iş parçacıklı özel bir `QThreadPool`'a taşındı. Genel havuzu kullanan 30 çağrı yeri (SMART, sağlık taramaları vb.) artık kayıtların gelişini geciktiremez. Kapatılan pencerenin iptal edilen okuması sonrakinin okumasıyla çakışmaz.
2. **`pressureFresh()`** (`gui/src/healthcenter.cpp`, `healthcenter_p.h`): 0f9f5f3'teki hızlı yol dosya okumasından ayrıldı, böylece tam taramayla doğrudan karşılaştırılabiliyor. Davranış değişmedi. Yalnız sayaç `pressureRows()` gibi 2160 ile sınırlandı.
3. **`launch_boost()`** (`centurion-gamemode.rs`): WRAP'ın ek ayar kararı küçük bir işleve ayrıldı (davranış aynı). Test yapısında kök sahipli onay deposu yerine `CENTURION_TEST_STORE` okunur (yalnız `#[cfg(test)]`).
4. Yeni testler: `wrap_boost_and_ab_turns_follow_pre_outcome`, `orphan_session_closes_only_after_confirmed_prune`, `game_scene_history_is_bounded_and_kept_when_damaged` (Rust, her biri kendi XDG dizinli alt süreçte) ve `healthcenter_test` içinde basınç tazeliği eşdeğerlik testi.

Yeni Rust testleri mutasyonla denetlendi. Boost kararında `status == 0` kaldırılınca, başarısız B sırayı tüketince ve yetim temizliği oturumu kapatmayınca testler kırıldı.

## Execution Log ölçümü (P0)

Atılabilir kıyas programı `diagsrc::scanSavedLog` ve `readRecord` ile `load` lambdasının okuma ve ayrıştırma işini yineledi. Girdi 512 KiB `scene-transactions.jsonl`, 512 KiB `.1` ve 256 KiB `game-scenes.json`, okuma başına 2813 satır.

| Durum | p50 | p95 | En kötü |
|---|---|---|---|
| Boş havuzda işçi okuması (30 tekrar) | 5,3 ms | 6,5 ms | 7,1 ms |
| Genel havuzun tüm iş parçacıkları 2 s'lik işle doluyken (5 tekrar) | 2007,5 ms | 2008,4 ms | 2008,4 ms |

Sonuç: okuma kendisi yavaş değil. "Zaman zaman çok geç" görünen kayıtlar genel havuz kuyruğunda bekliyordu. Bu yüzden yukarıdaki 1. değişiklik yapıldı. Tıklama → ilk boya ve GUI duraklaması ölçülmedi (aşağıda BLOCKED). Hız farkı için yüzde verilmedi.

## İkinci tur tablosu

| Öncelik | Senaryo | Sonuç | Kanıt |
|---|---|---|---|
| P0 | WRAP: PRE reddi, kısmi uygulama, hâlâ çalışan yardımcı, tam başarı | **PASS** | `wrap_boost_and_ab_turns_follow_pre_outcome`: ret → (false,1), POST yok, ek ayar yok. Kısmi → (true,1), POST var, ek ayar yok. Zaman aşımı → (true,1), ek ayar yok. Tam → (true,0), ek ayar var. Dört çağrı da kaydedildi ve `apply_preset/Fast` olarak doğrulandı. |
| P0 | A/B: B reddi → başarılı B → A; A sahipliği yazılamıyor; yetim prune başarısız → başarılı | **PASS** | Ret ve kısmi B `ab.json` yazmaz. Başarılı B `{"Test":1}` yazar. A sahipliği yazılamayınca (false,1) döner, sıra ilerlemez, yardımcı çağrılmaz. Tekrarda A kaydedilir, `{"Test":2}` olur ve ek ayar yapılmaz. Bozuk `ab.json` korunur. `orphan_session_closes_only_after_confirmed_prune`: üç başarısız yanıtta `game_session` ve sahne kalır. Doğrulanmış prune'dan sonra oturum `failed:true` ile kapanır. |
| P1 | Oyun olayları: 101 olay, kaçış karakterleri, 256 KiB, bozuk JSON | **PASS** | `game_scene_history_is_bounded_and_kept_when_damaged`: son 100 olay kronolojik kalır, kaçışlar korunur, büyük olaylar ≤ 256 KiB'a sığar, sınırı aşan olay reddedilir. Bozuk dosya bayt bayt korunur, `.tmp` kalmaz. `game_event` yazma hatasını loglar. |
| P1 | Execution Log seçimi, açık gruplar, kaydırma, aynı uzunlukta değişim, izin hatası, kapanışta iptal | **BLOCKED** | ScenesTab tam bir MainWindow ister. Gerçek ikili bu makineyi desteklenmeyen olarak reddeder ve sahne sekmesi için test yapısı yok. Kod okundu: inode+nanosaniye damgası aynı uzunluktaki değişimi yakalar, okuma hatasında son sağlam veri kalır, `Game Launch only` açıkken canlı sinyaller ağacı yenilemez. Bunlar çalıştırılarak doğrulanmadı. |
| P1 | Basınç halkası: 2159 → 0, önceki açılış, yanlış sıra, gelecek, 30/31 s | **PASS** | `healthcenter_test`: 445 durumda `pressureFresh` ile tam tarama aynı sonucu verdi. 60 ardışık yoklama hızlı yolda toplam 2,2 ms, tam taramada 198,5 ms sürdü (bu VM). Okuma sınırı aynı (512 × 2160 bayt). Ayrıştırılan satır sayısı sayılmadı. |
| P1 | Disk geçmişi, saat geri alma, AER > 30, sürücü bağlama | **BLOCKED** | `healthsampler.cpp` `work()` özel ve gerçek sysfs okuyor, test edilmedi. Kod okundu: boş `fsSample()` kaydedilmiyor, AER mevcut açılış + en yeni 29 kalıyor, sürücü bağlama en çok 20 kalıyor. Not: saat geri alındığında `t > now` olan eski AER girişleri, temizlik çalışırsa silinir (yalnız > 30 girişte). |

## İlk tur tablosu

| Öncelik | Alan | Sonuç | Kanıt / neden |
|---|---|---|---|
| P0 | Scenes • açılış | **Kısmen**: işçi süresi ölçüldü, gecikme kaynağı bulundu ve giderildi. Tıklama → ilk boya **BLOCKED** | Plasma Wayland oturumu ve ScenesTab test yapısı yok. |
| P0 | Scenes • yaşam süresi | **BLOCKED** | ASan derlemesi ve GUI test yapısı yok. Kod: `watcher.cancel()` + `isCanceled()` kontrolü var, özel havuz okuma sayısını 1 ile sınırlar. |
| P1 | Scenes • doğruluk | **BLOCKED** | Aynı neden. |
| P0 | Game Mode | **PASS** (yardımcı sürüm eşleşmesi hariç) | Yeni Rust testleri ve mevcut `simulate_scene_transitions`. İki gerçek yardımcıyı aynı sürümle denemek pkexec gerektirir: **BLOCKED**. |
| P0 | A/B ve kalibrasyon | **PASS** | Geçersiz açık profil (`Missing`) yardımcıya ulaşmadan reddedilir (mevcut test). İlk PRE reddi sırayı tüketmez. Zaman aşımında POST korunur (yeni test). |
| P0 | Veri bütünlüğü | **Kısmen PASS** | `historyio-*`, `healthcenter`, kalibrasyon ve geçmiş testleri ctest'te geçti. Satırdaki her alt durum tek tek eşleştirilmedi. |
| P1 | Ağ günlüğü | **Kısmen PASS** | `netpage` testi geçti. b7a868c'deki sınır baytı ve geliş sırası kodu okundu. Milyonuncu sıra geçişi ayrıca denenmedi. |
| P1 | Sağlık ölçümleri | **Kısmen** | 1 MiB stdout boşaltması kodu okundu, büyük çıktı üreten sahte araçla bellek ölçülmedi. |
| P1 | Ana sayfa ve RGB | **PASS** (otomatik testlerin kapsadığı kadar) | `hometab`, `livetiles`, `sensorbatch`, `slowdisk`, `minute`, `history` ve ilgili ctest'ler geçti. Gerçek EC/GPU yok. |
| P2 | Bildirim | **PASS** (otomatik testlerin kapsadığı kadar) | `notify`, `notifyorder`, `notifyowner`, `notifyactivation` geçti. Yedek işlev null denetimi b7a868c'de. |
| P1 | Haftalık regresyon | **PASS** (önceden var olan Python hataları dışında) | Rust 893 geçti / 0 başarısız, ctest 144/144. Donanım senaryoları (Lenovo/Ryzen kurtarma, NVMe/F2FS hedefleri, SMART, GPU eğrisi, portal) yalnız sahte girdili testlerle koştu. |

## Dallar

Uzak `claude/*` dallarının hepsi (beautiful-johnson-731nb7, dreamy-rubin-0myaci, eager-knuth-kqc9dd, ecstatic-cannon-so08tg, gallant-volta-0axj3x, stoic-galileo-hmcgy9) ecfc8ec'nin atası. experimental'a eklenecek fazla commit yok. main experimental'ın atasıydı, bu commitle birlikte ileri sarıldı. Dallar silinmedi.

## Açık kalanlar

- Execution Log tıklama → ilk boya ve tıklama → kayıt hazır süreleri: gerçek Plasma Wayland oturumunda 30 aç/kapat ile ölçülmeli. İki dosya 512 KiB'a yakın olmalı ve işçi 2 s geciktirilmeli.
- ScenesTab için ASan'lı yaşam süresi denemesi.
- Sağlık örnekleyicisinin disk, AER ve sürücü yolları için test yapısı.
