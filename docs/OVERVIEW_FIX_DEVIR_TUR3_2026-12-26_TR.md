# Centurion Overview — 3. tur, birleşik Claude devri
**Tarih:** 26 Aralık 2026. Dal: experimental. İlk denetim 5401333. İlk kod tabanı f54afb948b32d6e542ce938819637816df8d63cb.
- Uzak experimental güncel HEAD: 67e943c79c639529e07b063f2952512e54df0e03 (fetch doğrulandı).
- İlk yerel paket 0d2cbea0 zaten upstream'de eşdeğer 422cc0e5. Claude'un 83598eff (PR #59) fan koruması, logout, Full Speed, durum bildirimleri, Türkçe metinler ve homeguard fixture iyileştirmeleri korunmuştur. Commit ve test kaynakları incelendi; bu oturumda sonuçları yeniden çalıştırılmadı.
- İkinci yerel paket 3e843d85, upstream üzerine iki HomeTab çakışması çözülerek 0133e009ed2acca7ba2fccac19744b02c8428c50 oldu. Upstream'in silentAccess test noktası korundu. Yerel eski zincir overview-local-before-sync-3e843d85 dalında saklandı.
- Üçüncü paket için git log -1. Push yok. Üçüncü turda sadece git diff --check ve ZIP bütünlük kontrolü; build, unit test, simülasyon, gerçek donanım testi Claude'a bırakıldı.
- Önceki denetim ve her tur raporu ZIP içinde ayrı; raporlardaki eski SHA/status tarihsel kayıt. Güncel uygulanacak patch yalnız upstream 67e943c7 → yeni HEAD. Birinci ve ikinci eski patchleri bunun üzerine tekrar uygulama.

## Bu turda değişenler
| ID | Kod değişikliği | Gerçek sınır |
|---|---|---|
| OV-04 | Charge mode, charge behaviour ve white backlight okunamıyorsa seçim -1 ve Unknown. Device snapshot başlangıç boottime + suspend offset; eski snapshot Auto doğrulamaz ve varsa düşük manuel hedefi konservatif guard'a ekleyebilir. | Charge threshold spinbox, tüm stable device identity ve per-field acquisition metadata açık. |
| OV-09 | SceneEngine AC değişiminde firmware limit cache/generation reset, suspend de reset, 15 sn üstü limit kart/limiter için geçersiz. | Gerçek throttle flags, tam kaynak kimliği ve AC değişimini SceneEngine dışındaki yollardan tespit açık. |
| OV-12 | Pasif PCI directory inode/dev identity; aynı BDF yeni incarnation'da EC cache geçersiz. ecFresh mevcut identity'yi stat ile kontrol eder. | Runtime polling tek NVIDIA path, multi-GPU, dinamik Graphics kartı ve AMD iGPU/dGPU topolojisi açık. |
| OV-13 | Fan sensor seçiminde ilk geçerli kaynak, 0 RPM dahil; yalnız okunamayan değer fallback tetikler. | Model bazlı index eşleme/semantic provenance ve tüm numeric headline dönüşümü açık. |
| OV-15 | 15 sn geçerli sample gelmeyince EC stdin kapatılır, kapanmakta olan süreçten yeni sample kabul edilmez, eski process exit'e kadar yenisi başlatılmaz. Header timestamp/boottime ve suspend freshness devam. Guard hidden'da da EC demand kontrolü yapar. | Process EOF'ye rağmen kapanmazsa zorla root kill veya bağımsız watchdog yok; helper ve GUI birlikte deploy. Denied/unsupported ayrımı açık. |
| OV-21 | Normal device refresh artık kendi tek uçuşlu QThreadPool okuması; bir bekleyen talep coalesced; write generation, synchronous read epoch, lifecycle ve TTL kontrolü. Tray explicit nonblocking cache refresh isteyebilir; stale target Max demek değil. Nonfan write, cancellation, profile refresh worker'a taşındı. | İlk discovery read, fan recovery/CPU guard, Cooling ve bazı WMI/system queries senkron. Worker global pool; kernel I/O gerçekten takılırsa hard cancellation yok. Tray ilk açılışta Unknown olup sonraki açılışta güncellenebilir. |
| OV-03 | Claude'un upstream logout/quit iyileştirmesi korunmuş. | SIGKILL/SIGTERM bağımsız daemon garantisi yok; güvenlik policy büyük değişikliği sonraki tur. |

## 24 bulgunun güncel birleşik kod durumu
- Uygulandı (kabul testleri yeni HEAD için gerekli): OV-01,02,05,06,07,14,16,20,24.
- Kısmi: OV-03,04,08,09,10,11,12,13,15,17,18,19,21,22,23.
- Bütün 24 maddeye kod müdahalesi yapıldı; tam kabul edilmiş gibi raporlama. Upstream Claude'un önceki testleri yeni rebase + tur 3 için PASS kanıtı değildir.
- Öncelik: OV-03/21 safety worker/independent fail-safe; OV-10 uzun chart acquisition dedup, OV-11 typed CCD domain, OV-12 dynamic cards, OV-23 persistent MUX pending failure policy ve diğer kısmi işler.
- GPU stream test fixture: homeguard_test.cpp::gpuTemp helper yalnız ecAt_/ecGpuTemp_ atıyor; yeni protokole göre ecSuspendNs_ ve gerçek fake PCI metadata (testNvidiaPci), fake boottime ayarlanmalı. Eski assert'leri gevşetme; yeni invariant için güncelle. Sparkline testleri eski sample-count/visibility davranışını bekliyor. Testleri bu oturumda değiştirmedim.

## Claude — tek devir protokolü
1. ZIP README'deki kaynak SHA ve upstream tabanı doğrula; mevcut checkout'ta uncommitted kullanıcı değişikliklerini koru. Uygun AGENTS.md/CLAUDE.md varsa kullan.
2. Birinci A1–D2 ve ikinci C1–C11 senaryolarını çalıştır; upstream homeguard, hometab ve cooling testleri dahil. Mevcut kanıtı SHA ile sakla, değişmeyen testleri gereksiz tekrarlama.
3. Rust ve Qt derle. Test hedeflerini CMakeLists/ctest -N'den doğrula. Qt offscreen/mock sysfs+fake helper: root/EC/MUX/BIOS yazma yok. Gerçek donanım testi ayrı onay.
4. Ek aşağıdaki senaryoları fixture ile test et. Her sonuç için SHA, komut, exit code, kanıt ve runtime durumu; PASS/FAIL/BLOCKED ayrımı.

| Test | Beklenti |
|---|---|
| E1 | 500ms/5s/10s mock device read, 100 rapid refresh: GUI heartbeat devam, en çok tek arka plan read + bir coalesced request; write gen değişince eski callback reddedilir; synchronous safety read epoch daha eski callback'i reddeder. |
| E2 | Suspend sırasında async device read, geç/geri timestamp; cached target Unknown, eski data all-Auto success üretmez, düşük stale hedef guard'ı sadece konservatif ekler. |
| E3 | Fan recovery ve manual/Max/Cooling restore senaryoları upstream 83598eff davranışını korur; Full Speed hot guard ile kapanmaz; ordinary Auto bildirim spam yok; logout takılmaz. |
| E4 | Charge/kbd invalid input → Unknown; recovery valid response, no signals/write; popup açıkken seçim bozulmaz. |
| E5 | AC→battery→AC, profile change ve sleep sırasında limits callback: eski generation yok sayılır; 15 s limit TTL, proximity = throttle değil. |
| E6 | NVIDIA BDF aynı path remove/readd (inode değişimi); eski EC değerini yeni device'ta kullanma; passive discovery no NVIDIA wake. |
| E7 | EC malformed/no output 15 s, old process exits late, EOF refusal, reauthorization; stream kapanırken readback kabul etme, no parallel restart, silent retry. |
| E8 | 0 RPM valid vs alternate driver positive, unavailable source vs valid fallback, sparse fan4; source sırası RPM'e göre değişmez. |
| E9 | Tray target stale/unknown, async read ardından yeniden açılış, stale max flag; Cooling doğrudan verified readback korunur, max/auto command semantics doğru. |

Üretime hazır kabul etmeden önce mock regresyon + derleme gerekli. Kullanıcı testi Claude'a ayırmıştır; bu paket için remote push/merge izni verilmedi.

## Claude incelemesi sonrası (2026-12-26)
Bu iki tur güncel `experimental` üzerine alındı, aşağıdakiler değiştirildi. Yukarıdaki tablolar yamanın ilk halini anlatır.

- Düzeltildi: kutucuk grafikleri hiç görünmüyordu; tepsi, Home kapalıyken fanları "Bilinmiyor" gösteriyordu; EC ve kamera yardımcıları reddedilince veya desteklenmeyince sonsuz yeniden deneniyor, parolasız erişimi olmayan kullanıcıya yeniden parola sorulabiliyordu; sınır bilgisi 15 saniyede bir kaybolabiliyordu; clippy hatası; eksik Türkçe metinler.
- Geri alındı: boyutlandırma sırasındaki LayoutRequest döngüsünün silinmesi (OV-22), Tccd için ayrı satırlar (OV-11; eski değer temizliği kaldı), topoloji etiketleri (OV-12), watt listesinin kaldırılması (OV-19; pending/generation kaldı), fan ve güç kaynağı seçimi (OV-13; sayısal grafikler kaldı).
- Testler: `homeguard-streams` ve `hometab` içindeki `deviceReads` yeni; `Sparkline` testleri zaman damgalı sözleşmeye çevrildi. Gerçek donanımda denenmedi.
