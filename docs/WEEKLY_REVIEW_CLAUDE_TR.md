# Centurion experimental • Claude test devri

17 Aralık 2026 · İnceleme tabanı [3ab69b5](https://github.com/arabcian/centurion/commit/3ab69b5924302a738c577d02238d494119b7e9b2)

Önce uzak experimental ucunu kaydet. Bu dosyanın eklendiği commitin ebeveyn zincirinde kod düzeltmelerini doğrula. Sonraki değişiklikleri ayrıca raporla. Testler ve gerçek donanım ölçümleri bekliyor. Özellikle Scenes → Execution Log zaman zaman çok geç açılıyor. Önce bunu ölç.

## İkinci tur • 17 Aralık

Bu tur için karşılaştırma tabanı [4190f22](https://github.com/arabcian/centurion/commit/4190f2295e384b2ba829e6306e3b36edb797a5c2). Önceki testlere şu senaryoları ekle. Bu turda da derleme, test ve ölçümler bekliyor.

| Öncelik | Deneme | Beklenen sonuç |
|---|---|---|
| P0 | WRAP ile PRE reddi, kısmi uygulama ve hâlâ çalışan yardımcı yanıtlarını ayrı ayrı taklit et. Sahte helper çağrılarını kaydet. | Oyun başlar. Ek nice, CPU bağlama, zram ve zamanlayıcı ayarları uygulanmaz. Reddedilen istek POST göndermez. Kısmi veya belirsiz edinimde POST korunur. Tam başarıda normal ayarlar uygulanır. |
| P0 | A/B açıkken B reddi → başarılı B → A uygula. A sahipliği yazılamadığında tekrarla. Yetim sahnede önce başarısız sonra başarılı prune yanıtı ver. | Başarısız başlangıç sırayı tüketmez. A sahipliği kaydedilemezse başarı bildirilmez. Sadece doğrulanmış son temizlemeden sonra yetim kayıt kare zamanı eşleşmesinden çıkar. |
| P1 | Geçici XDG dizininde 101 oyun olayı, kaçış karakterleri, 256 KiB sınırı ve bozuk JSON ile dene. | Yeni kayıtta kronolojik son en çok 100 olay sınır içinde kalır. Bozuk dosya korunur ve yazma hatası loglanır. |
| P1 | Execution Log açıkken grup ve alt adım seç, kaydır. Sadece oyun dosyasını aynı uzunlukta başka dosyayla değiştir. Sonra arşivi döndür, izinleri geçici kaldır ve geri ver. | Değişmeyen kaynak yeniden ayrıştırılmaz. Mevcut seçim ve açık gruplar korunur. Okuma hatasında son sağlam veri kalır, tekrar okumayla güncellenir. Kapanışta eski tarama iptal edilir. Game Launch only açıkken canlı normal sahne sinyalleri ağacı yenilemez. |
| P1 | 2160 yuvalı basınç geçmişinde 2159 → 0 geçişi, önceki açılış, yanlış sıra, gelecekteki zaman, 30 ve 31 saniyelik örneklerle dene. | Hızlı sonuç tam taramayla aynı olur. 60 ardışık yoklamada ayrıştırılan satır sayısını ve CPU süresini karşılaştır. Okunan dosya boyutu değişmedi. |
| P1 | Yeni mtime taşıyan boş veya eski disk geçmişi, saati geri alma, başarısız disk sorgusu, 30 üstü AER açılışı ve aşırı büyük tarih değerleri. | Yerel örnekleme gerektiğinde sürer. Boş sonuç kaydedilmez. AER temizliği sonlanır ve mevcut açılış dahil en fazla 30 giriş kalır. Sürücü bağlama geçmişi en çok 20 giriş içerir. |

## Kapsam

10 Aralık 12.52 – 17 Aralık 12.52 TSİ. İlk ebeveyn zincirinde 129, yan dallarda 29 benzersiz commit var. GitHub'ın 096d01c..3ab69b5 karşılaştırmasındaki 164 commitin altısı eski main geçmişine ait. Birleşimlerle birlikte net 276 dosya değişmiş. Aşağıdaki dizin zaman filtresine uyan 158 commiti içerir. Commit listesi ve erişilebilen yamalar statik olarak tarandı. Ayrıntılı kaynak incelemesi olası sorunların görüldüğü kod yollarına odaklandı. Dizin her satırın elle doğrulandığı veya her commitin ayrı ayrı derlendiği anlamına gelmez.

## Çalıştırma

İzole bir çalışma dizininde aynı Qt, derleyici ve donanımla tabanı ve düzeltilmiş sürümü karşılaştır. Geçici XDG dizinleri ve sahte yardımcılar kullan. Kullanıcının gerçek günlüklerini silme. Donanım yazma, gerçek undervolt ve firmware denemeleri gerekmiyor.

```sh
git fetch origin experimental
git rev-parse HEAD origin/experimental
cargo test --locked -p centurion-helpers
cmake -S gui -B build-review -G Ninja -DCENTURION_BUILD_TESTS=ON -DCENTURION_LTO=OFF -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build-review --parallel 4
QT_QPA_PLATFORM=offscreen ctest --test-dir build-review --output-on-failure
```

GUI zamanlamasını ayrıca gerçek Plasma Wayland oturumunda ölç. Eksik bağımlılıkları ve çalışmayan testleri ayrı listele.

## Devir tablosu

| Öncelik | Alan | Senaryo | Kabul ölçütü ve kanıt |
|---|---|---|---|
| P0 | Scenes • açılış | Boş, normal ve dolu geçmişle 30 aç/kapat. scene-transactions.jsonl ve .1 dosyalarının her birine 512 KiB, game-scenes.json dosyasına 256 KiB yaklaş. Uzun ayrıntılar ve 200 canlı olay ekle. Okuma işçisini ayrıca 2 saniye geciktir. | Tıklama → ilk boya ve tıklama → kayıtların hazır olması sürelerini ayrı ölç. p50, p95, en kötü ve en uzun GUI duraklamasını önce/sonra ver. Gecikmeli okumada pencere boyanıp hemen kapatılabilmeli. |
| P0 | Scenes • yaşam süresi | İşçi çalışırken kapat, yeniden aç, filtreleri hızla değiştir, arka arkaya transactionState ve finished gönder. ASan ile tekrarla. | Eski sonuç yeni pencereye taşınmaz. Aynı anda pencere başına en çok bir okuma olur. Filtre değişimi yeniden dosya taratmaz. |
| P1 | Scenes • doğruluk | Döndürülmüş ve güncel kayıtlarda canlı kimlikler, aynı saniye, yarım satır ve PRE/POST/orphan bulunsun. Grup açıp kapat. | En son 100 canlı olmayan işlem, canlı geçmiş ve oyunlar doğru sırada görünür. Alt adımlar açıldığında bir kez oluşur. 256 karakteri aşan ayrıntı seçimde tam görünür. Değişen dosya sonraki yoklamada yüklenir. |
| P0 | Game Mode | Oyun A açıkken B reddedilsin, ayrıca kısmi uygulama, kayıt hatası, boş ayar kümesi ve yalnız sahne kipini dene. | Pozitif toplam sayaç B için sahiplik sayılmaz. Kısmi başarılı edinim POST alır. Son gerçek sahip çıkana kadar kaynak game kalır, elle ayarlanan temel değerler korunur. İki yardımcıyı aynı sürümle dene. |
| P0 | A/B ve kalibrasyon | A sırasında geçersiz açık profil ver. İlk PRE yetkisini reddet, peşinden başarılı oyun başlat. Zaman aşımıyla hâlâ çalışan yardımcıyı ayrıca dene. | Geçersiz profil sırayı veya sahneyi değiştirmez. Kesin başarısız kayıt sonraki kare zamanı günlüğünü eşleştirmez. Belirsiz işlemin kurtarma yolu korunur. |
| P0 | Veri bütünlüğü | Kalibrasyon için ENOENT, EACCES ve okunabilir yedek. Health Center için boş nesne, bozuk 1–2 bayt, yanlış şema, büyük dosya, bağlantı ve geçici okuma hatası. | Eksik dosya oluşturulabilir. Bozuk geçmişin özeti değişmez. Kalibrasyon erişim hatasında uygun yedek veya Damaged sonucu verir. Qt geçerli boş nesneyi kabul eder. |
| P1 | Ağ günlüğü | 512 KiB sınırında başlayan tam satır, yarım son satır, 64 KiB üstü satır, rotasyon, aynı saniyede milyonuncu sıra geçişi. | Tam kayıtlar bir kez görünür. Aynı saniyedeki geliş sırası ve 3000 satır sınırı korunur. |
| P1 | Sağlık ölçümleri | Çok büyük stdout/stderr üreten sahte araç, zaman aşımı ve 360'tan fazla basınç örneği. | En fazla ilk 1 MiB stdout tutulur. Bellek tüketimini ölç. Son 360 geçerli örnek zaman sırasını korur. |
| P1 | Ana sayfa ve RGB | 1/60 dakika görünümü, boş aralık, tek örnek, uyuyan GPU, geciken EC, taşan CPU sayacı. | Aralık dışı çizim ve boşlukta sahte çizgi yok. Disk yüzdesi disk okuma zamanına dayanır. Geçersiz CPU örneği kullanılmaz. |
| P2 | Bildirim | D-Bus servisi yokken boş ve dolu yedek işlevi dene. | İstisna yok. En yeni istek için varsa yedek işlev bir kez çalışır. |
| P1 | Haftalık regresyon | Scenes kuralları, Lenovo/Ryzen kurtarma, NVMe/F2FS hedef doğrulama, SMART, GPU eğrisi, portal, tema ve tepsi testlerini de çalıştır. | Tabanla karşılaştır. Ortam yüzünden atlanan donanım senaryolarını açık yaz. |

Her satıra PASS, FAIL veya BLOCKED, kullanılan SHA, komut, kanıt ve varsa tekrarlama adımı ekle. Ölçülmeyen hız farkına yüzde verme.

## Commit dizini

Saatler UTC. Bağlantılar tekil GitHub commitlerini açar.

| UTC | Commit | Başlık |
|---|---|---|
| 12-17 09:45 | [3ab69b59](https://github.com/arabcian/centurion/commit/3ab69b5924302a738c577d02238d494119b7e9b2) | Keep Game Launch scenes active without a starred preset and explain returns in Scenes |
| 12-17 09:03 | [400f0682](https://github.com/arabcian/centurion/commit/400f068268fac59eb9bcca481e9356df15481765) | Fix review findings for ada3751 (B1-B6) |
| 12-17 09:03 | [23de1354](https://github.com/arabcian/centurion/commit/23de13543995996828593f123f74968801ac4065) | review ada3751: isolated regression tests (items 40, 42-45, 47-48, 51, 58) |
| 12-17 09:03 | [f85aaf58](https://github.com/arabcian/centurion/commit/f85aaf58be04e746d6101ab9b0c7e17496778414) | review ada3751: update stale additional-model count in machine test (10 -> 14) |
| 12-17 08:54 | [9d42c3a1](https://github.com/arabcian/centurion/commit/9d42c3a153f37d6705060702b7169237c153fa34) | Merge remote-tracking branch 'origin/experimental' into claude/ecstatic-cannon-so08tg |
| 12-17 08:26 | [3992f6d5](https://github.com/arabcian/centurion/commit/3992f6d5cd155292f88d55404ee400cb9d72d140) | Add ada3751 review report and test patches |
| 12-17 07:46 | [ada37511](https://github.com/arabcian/centurion/commit/ada3751152307f0ad7ba12e4878e27ff81b25771) | Extend Ryzen verification and memory diagnostics, guard firmware by feature and serialize scene publication |
| 12-17 07:27 | [c8d912ae](https://github.com/arabcian/centurion/commit/c8d912aef2b2fec2a7fcc37d56f53d4b940b573b) | Merge review fixes for f86c9e9 into experimental |
| 12-17 07:16 | [9a43c09e](https://github.com/arabcian/centurion/commit/9a43c09ef586b978fbba51b3c106ce492a639fbc) | Add f86c9e9 review report and patches |
| 12-17 07:14 | [bf7cb76f](https://github.com/arabcian/centurion/commit/bf7cb76f0282eaf2a77bb0075cdf0236a3d2acab) | Fix review findings for f86c9e9 (S1-S7, B1-B4, F1-F5) |
| 12-17 06:56 | [362592a0](https://github.com/arabcian/centurion/commit/362592a013ad4c0834b237d51444af8ae58f5677) | Separate firmware recovery gates, add native AOD inventory, qualified Ryzen limit trials and parallel DRAM checks |
| 12-17 04:51 | [f86c9e9a](https://github.com/arabcian/centurion/commit/f86c9e9a3a1afca24408bb97b126c0f6db54446c) | Guard advanced Ryzen trials, verify power rollback and extend memory and scene diagnostics |
| 12-17 01:52 | [2a8ed3f1](https://github.com/arabcian/centurion/commit/2a8ed3f14d252894087d8aeeed3b25cc8dca9df7) | Unify Lenovo discovery, harden firmware and fan writes, extend CO search and memory diagnostics |
| 12-16 14:54 | [2986ea15](https://github.com/arabcian/centurion/commit/2986ea1506778852d082db963b3f19872a486ab4) | Home: keep Live readings under the caption; add a ten-tile layout test |
| 12-16 14:54 | [bb2cc4d8](https://github.com/arabcian/centurion/commit/bb2cc4d81fae95adff542159c580ab3c320fec93) | Home: Live Sensors tiles fill the panel; time range joins the Monitoring legend row |
| 12-16 13:21 | [f27b8571](https://github.com/arabcian/centurion/commit/f27b85715dfaed337cc5a25d49a48172b45e198c) | GUI: even Optimize rows, equal Home card rows, Live Sensors traces clear of text |
| 12-16 11:54 | [a898a5a2](https://github.com/arabcian/centurion/commit/a898a5a247575deb3807480a15b25b5d81ce5970) | tune-helper: restore pre-binding APST originals; expire session storage targets |
| 12-16 11:45 | [ff1da546](https://github.com/arabcian/centurion/commit/ff1da546d5fa873d5c5082b7da6521e60738df48) | Fix duplicate 'values' declaration in the autotune save path |
| 12-16 11:22 | [600d9b7a](https://github.com/arabcian/centurion/commit/600d9b7a2d12732557514d262524fa689f882e1d) | Bind F2FS and NVMe optimization profiles to reviewed storage targets |
| 12-16 10:34 | [3688532c](https://github.com/arabcian/centurion/commit/3688532ce643bc8ff356fb075612f7d66c36053d) | Optimize: add per-NVMe, F2FS, TCP and kernel controls and focused tuning capture |
| 12-16 09:59 | [dd107940](https://github.com/arabcian/centurion/commit/dd107940ae4f2276471bb8e5d612a3258631d7d7) | Scenes: mark steps confirmed when a readback actually checked them |
| 12-16 08:39 | [0297f087](https://github.com/arabcian/centurion/commit/0297f087486f819dceff3f2f57b405bd341fb455) | Review round 5: Health Center freshness and sleep diffs (HC-01..02) |
| 12-16 08:37 | [fb7ec5f7](https://github.com/arabcian/centurion/commit/fb7ec5f7923aebf6859396f093d106c4b393dcb3) | Review round 4: live RGB result, scaling, saved brightness (RGB-01..03) |
| 12-16 08:34 | [d3c8a14b](https://github.com/arabcian/centurion/commit/d3c8a14bef1736e9c22805134266305b22e76bf3) | Review round 3: scene histories, deletion and recovery record (BUG-04..07) |
| 12-16 08:32 | [e21ef71c](https://github.com/arabcian/centurion/commit/e21ef71c1983b9cd48a3b08596842e38479ebf11) | Review round 2: tracked apply, deferred GPU curve, thermal priority (BUG-01..03) |
| 12-16 08:29 | [6aa29aac](https://github.com/arabcian/centurion/commit/6aa29aac5b465fbf7415358814a4411fe2b018bd) | Review round 1: keep secrets and approvals inside their owners (SEC-01..04) |
| 12-16 07:19 | [a95bef60](https://github.com/arabcian/centurion/commit/a95bef602d88b7617898a3ff5c3f6188f6538fe8) | Scale live RGB brightness in the stream and isolate lighting errors from scene recovery [skip ci] |
| 12-16 06:50 | [e49b276f](https://github.com/arabcian/centurion/commit/e49b276fb21b7ffda06f6a4297a576467f1169fc) | Use stream-only lighting authorization for live effect changes from Scenes [skip ci] |
| 12-16 00:55 | [df7cc519](https://github.com/arabcian/centurion/commit/df7cc519e2d82136a9af38ebeb018d97213ef738) | Fix ambiguous runUntilExit overload in Scenes fan readback [skip ci] |
| 12-15 23:47 | [e6992881](https://github.com/arabcian/centurion/commit/e699288186288e962d017424a2fe4a9031945023) | Extend Qt Scenes with layers, device controls, readback, recovery and adaptive switching [skip ci] |
| 12-15 20:07 | [2b523b09](https://github.com/arabcian/centurion/commit/2b523b091daf9aeee8eddb7646cd3add8c793fb4) | Merge remote-tracking branch 'origin/experimental' into experimental |
| 12-15 20:07 | [f5c4685c](https://github.com/arabcian/centurion/commit/f5c4685c9e2cab35e862918e6f04429c084624da) | Resource Reactive: localized percent boxes, close the style dialog when it cannot save, recover from damaged settings |
| 12-15 18:30 | [f46ddd2c](https://github.com/arabcian/centurion/commit/f46ddd2c1a26a39ea7139f251d41833edff23525) | Qualify Resource Reactive Display outside its namespace to avoid Qt X11 typedef collision |
| 12-15 17:09 | [33d9e695](https://github.com/arabcian/centurion/commit/33d9e695d1bfd695ed1b7fe3d78761ef138172c7) | Test Resource Reactive styles and tidy the Colours and fill dialog |
| 12-15 16:53 | [15327cd8](https://github.com/arabcian/centurion/commit/15327cd8b5b89bdcb30a6ccd95cb39f19a70edc2) | Add per-sensor palettes, fill modes and a simulated key preview to Resource Reactive |
| 12-15 14:43 | [082f1497](https://github.com/arabcian/centurion/commit/082f1497b3919e2f8268d88b3244ab9065685812) | Merge remote-tracking branch 'origin/claude/eager-goldberg-sq040p' into experimental |
| 12-15 14:43 | [a6dd2f09](https://github.com/arabcian/centurion/commit/a6dd2f09579e80b26b8070f53719452874990d81) | Merge remote-tracking branch 'origin/claude/keen-brahmagupta-axjdce' into experimental |
| 12-15 14:43 | [c55de870](https://github.com/arabcian/centurion/commit/c55de87044c0cef1c77c1c3b4eacd7ffcbb90cb2) | Merge remote-tracking branch 'origin/claude/jolly-cerf-azpd35' into experimental |
| 12-15 14:43 | [5b4b09d5](https://github.com/arabcian/centurion/commit/5b4b09d5dde13a4c4a4333803478499cff3c4e94) | Merge remote-tracking branch 'origin/claude/friendly-edison-k0uyx5' into experimental |
| 12-15 14:43 | [d1ac190f](https://github.com/arabcian/centurion/commit/d1ac190fdc16fa2d8c4b268eecb8edca8e2e636c) | Merge remote-tracking branch 'origin/claude/admiring-archimedes-liu0c9' into experimental |
| 12-15 14:41 | [a1a39087](https://github.com/arabcian/centurion/commit/a1a3908719b0b81304639bd902d7fdba34306d87) | Visual test: re-applying the active built-in palette is a no-op |
| 12-15 14:34 | [353e72be](https://github.com/arabcian/centurion/commit/353e72be36a54351a46be6a15f9f945d7d58bc12) | simulation-visual test: start the live-palette loop off the current palette |
| 12-15 14:23 | [29fa77eb](https://github.com/arabcian/centurion/commit/29fa77eb0c9d2232d5297550a00a3aa57bb29f96) | Visual test: start from a palette the loop changes away from |
| 12-15 14:17 | [b975f446](https://github.com/arabcian/centurion/commit/b975f44626bf78a8f2c400a0f1c409e4712823d1) | NetPage: drop helper-process callbacks before members are destroyed |
| 12-15 14:09 | [a1edf15b](https://github.com/arabcian/centurion/commit/a1edf15bc8f148096b518c5c2f77d5ee787e50da) | Fix clippy type_complexity and cloned_ref_to_slice_refs in overview.rs |
| 12-15 13:23 | [879db97c](https://github.com/arabcian/centurion/commit/879db97c5c85c75e797d6b0669fedcd6ebade63e) | GPU Curve: regression tests on the real NvidiaTab without hardware |
| 12-15 13:23 | [ce0333d6](https://github.com/arabcian/centurion/commit/ce0333d6aa54aa477efab3d0ebe8504c2ab26937) | GPU Curve: find nvidia-smi in /opt/bin and show both probes in the console |
| 12-15 13:23 | [c29c1a09](https://github.com/arabcian/centurion/commit/c29c1a09a8fddc6ed0e9991059ac4babdef5dd31) | GPU Curve: test the preview, probe, voltage and profile logic as pure functions |
| 12-15 12:55 | [e46fa4a8](https://github.com/arabcian/centurion/commit/e46fa4a8bcd84295d5a820b32879d7e1ebf9aecf) | GPU Curve: add live voltage, SM cycle probe, draft shaping and profile overlays |
| 12-15 12:29 | [1261ac4d](https://github.com/arabcian/centurion/commit/1261ac4d35c2435c0499a0fb7a39b3d98e75bcef) | GPU Curve: restore sensor colours and replace region recording with live V/F estimates |
| 12-15 10:43 | [10ceea4e](https://github.com/arabcian/centurion/commit/10ceea4eaedce86171c16a8166ec478520e8d364) | GUI tests: fix Qt 6.9+ build warnings |
| 12-15 10:23 | [e455ef2b](https://github.com/arabcian/centurion/commit/e455ef2bc1b99b20740337549a6b1340cee53bda) | Game detection: stop the 15 s sweep taking the 5 s sweep's turn |
| 12-15 09:53 | [f45cb381](https://github.com/arabcian/centurion/commit/f45cb381de09182694701f617147a9ec69232e32) | Gentoo: mention the session health collector after install |
| 12-15 09:42 | [54b9ea3e](https://github.com/arabcian/centurion/commit/54b9ea3e4d09e4a7ea774008cc068a05c3b476e4) | Health Center: sample HC23 process memory while the window is closed |
| 12-15 08:12 | [de7e2a7c](https://github.com/arabcian/centurion/commit/de7e2a7cb29b4b242ef3cf8168a2b079db82ce18) | Health Center: test PID reuse and unreadable /proc entries, add a live dGPU runner |
| 12-15 06:35 | [ff54f362](https://github.com/arabcian/centurion/commit/ff54f3626a7a7de33e2bc37744aabdde50711aa5) | Health Center: keep diagnostic history reads on demand |
| 12-15 06:28 | [53f4a2f1](https://github.com/arabcian/centurion/commit/53f4a2f1f7cdbcd934a1c581ca96e2c471967b15) | Health Center: extend background history and verify report coverage |
| 12-15 06:06 | [33d25609](https://github.com/arabcian/centurion/commit/33d2560921181eba5c29a34c220a9ce0496f5037) | Add Health Center handover report |
| 12-15 05:54 | [881f9769](https://github.com/arabcian/centurion/commit/881f976902b1adc0be4c10bf2bb111e59fcfe16e) | Health Center: settle the four open review items |
| 12-15 05:31 | [c944786c](https://github.com/arabcian/centurion/commit/c944786c7ac34f2157c4b95bc74c6243f06395e2) | Fix Health Center bugs found in the review |
| 12-15 05:19 | [6c1406dc](https://github.com/arabcian/centurion/commit/6c1406dc47a888bd9a04f21da55fc8a53b75c127) | Add Health Center checks and fix health monitor findings B1-B10 |
| 12-15 02:33 | [e604b09a](https://github.com/arabcian/centurion/commit/e604b09aa5b177f00edd69540f313d361a92e5c1) | Rework Health Center triage, event history and tool discovery |
| 12-15 01:38 | [b8d137c9](https://github.com/arabcian/centurion/commit/b8d137c919cfc342c079aceff62b63a6282da13d) | Center tray Quick Settings on Plasma Wayland and lay out readable profiles and sensor values |
| 12-15 01:22 | [deac5d80](https://github.com/arabcian/centurion/commit/deac5d80abda4800f6b058f9b828d3253f2de7ea) | Give screen lighting distinct edge waves, pleated scene transitions and silhouette rim lighting |
| 12-15 01:14 | [6a55f2ce](https://github.com/arabcian/centurion/commit/6a55f2ce3dbf668c0440f61bcf271dad0f5f717c) | Resume saved Wayland lighting and reuse portal permission with a native PipeWire reader |
| 12-15 00:52 | [b6fb9684](https://github.com/arabcian/centurion/commit/b6fb9684c6e651f7a281bb0d9d1ddcd1aa8881db) | Require an explicit choice before starting Wayland screen lighting |
| 12-15 00:46 | [7ceeaf02](https://github.com/arabcian/centurion/commit/7ceeaf02c18770b9596a16c0d66ace79af2a4422) | Bound Qt stylesheet refresh work on deeply nested pages and skip unchanged palettes |
| 12-15 00:28 | [49979141](https://github.com/arabcian/centurion/commit/49979141d41b54710be3293d95e60f1d5f4507d1) | Diversify 13 Qt palettes while preserving theme IDs and gallery order |
| 12-14 19:01 | [654f0c6c](https://github.com/arabcian/centurion/commit/654f0c6c923ce2f8d4ae354de0ae12153c83b8d2) | Soften 36 palettes and Qt highlights, add six cool themes and verify contrast |
| 12-14 19:01 | [a50c31b1](https://github.com/arabcian/centurion/commit/a50c31b16e0efdc1706c14f675268480885b9f26) | Restore both RGB profile panes after leaving compact tabs and test both transitions |
| 12-14 14:40 | [4c3d7151](https://github.com/arabcian/centurion/commit/4c3d7151e284dba59241a7187d9aee99570724cd) | Refresh 36 palettes and soften Qt cards, controls and navigation while preserving pastels and OLED |
| 12-14 13:34 | [35961f12](https://github.com/arabcian/centurion/commit/35961f127f9d339916298e3def4c84249234587d) | Fix duplicate notifications and four review findings from rounds 19-25 |
| 12-14 10:44 | [49bf5dc4](https://github.com/arabcian/centurion/commit/49bf5dc45db8bb11dc9bd479f2f870da181cfdb2) | Release pending sensor requests when D-Bus clients disconnect |
| 12-14 10:42 | [61abfc1c](https://github.com/arabcian/centurion/commit/61abfc1c5f15407fb4cf57fd403988945ce6ec9e) | Fail closed on SMART group lookup errors and isolate automatic sampling sessions |
| 12-14 10:35 | [da79c80c](https://github.com/arabcian/centurion/commit/da79c80c7de55858fd301458ffb84a26be56cbd1) | Check hwmon identities outside the cache lock and defer contended CPU sensor names |
| 12-14 10:30 | [6023ee5b](https://github.com/arabcian/centurion/commit/6023ee5bdb520b4a49a82d6e9cfc777a51f25b20) | Validate CO crash guards and preserve recovery journals across failed reads and stale writes |
| 12-14 10:19 | [76709761](https://github.com/arabcian/centurion/commit/7670976193c39ec8fa3207248279bbfa313c4a8f) | Keep desktop notifications working across tray delays, daemon restarts and reordered replies |
| 12-14 10:13 | [0c961999](https://github.com/arabcian/centurion/commit/0c961999e02efe990fc8dadb6e7e31900e347696) | Reject unsafe history inputs and distinguish missing archives from failed reads |
| 12-14 09:56 | [c09aef24](https://github.com/arabcian/centurion/commit/c09aef2452e2a041e582b1f8ca4d0b240c8dda95) | Serialize battery and dGPU history saves off the GUI thread |
| 12-14 09:44 | [ab9e6085](https://github.com/arabcian/centurion/commit/ab9e6085fa417c2b71bad47b8a3e9b12ba7f1613) | Resolve hwmon names outside discovery and check daily SMART eligibility on a worker |
| 12-14 09:34 | [505fc503](https://github.com/arabcian/centurion/commit/505fc5037df96e658fa68eec1f26eb4a769a4b8c) | Read hwmon temperature labels lazily outside the shared discovery lock |
| 12-14 09:31 | [183c86be](https://github.com/arabcian/centurion/commit/183c86be75eaa76d60a6160e9fa7adcc4d746a88) | Load SMART history and discover overview devices off the GUI thread |
| 12-14 09:22 | [790c8329](https://github.com/arabcian/centurion/commit/790c83294861075ad9859b9d65bfe08bd3d3e30c) | Save shared SMART samples on a worker and reuse committed history for drive trends |
| 12-14 09:20 | [b465c6ff](https://github.com/arabcian/centurion/commit/b465c6ff6b6c9cea66d74e99c58392d589a273cc) | Skip expired queued telemetry and prepare sensor replies once per D-Bus batch |
| 12-14 09:15 | [4c16f220](https://github.com/arabcian/centurion/commit/4c16f2208d64049f80b55eb7df544fef67e1d2ed) | Scope dGPU sweeps to visible sessions and restart accounting after PCI device replacement |
| 12-14 09:15 | [989a52af](https://github.com/arabcian/centurion/commit/989a52af05b3f648bca2c4192ca4a3d960306a44) | Reject non-regular SMART history and skip automatic probes until the record is readable |
| 12-14 09:09 | [c789db3f](https://github.com/arabcian/centurion/commit/c789db3fd2ba7ffe5ef47ba739a15f9a125fc44d) | Protect dGPU history on load failures, retry writes and skip abandoned holder scans |
| 12-14 09:08 | [9471fe8b](https://github.com/arabcian/centurion/commit/9471fe8b65b647e3a5c1b6c695b9fb6141da4065) | Sample battery history off the GUI thread and split intervals on device changes |
| 12-14 06:42 | [bf83152b](https://github.com/arabcian/centurion/commit/bf83152b5fd35a737b80e4cb55f80199c54de110) | Document the notification, screen permission and screen effect fixes |
| 12-14 06:42 | [e05efa5f](https://github.com/arabcian/centurion/commit/e05efa5fb898cddeecf139d556d7b628fc0d04fa) | Make the screen lighting effects follow the picture |
| 12-14 06:42 | [65977064](https://github.com/arabcian/centurion/commit/6597706474330101cfb7878dec689cd8b669af18) | Remember the Wayland screen choice again: register the portal app id first |
| 12-14 06:42 | [b1d4e181](https://github.com/arabcian/centurion/commit/b1d4e1817f23a6a186bf52f13dc84161a203afac) | Keep desktop notifications from vanishing on Plasma and with a late tray |
| 12-14 05:47 | [553c41f4](https://github.com/arabcian/centurion/commit/553c41f4b5bafed2c9185e7630396860bba48d51) | Share live battery telemetry and move charge mode and USB history reads off the GUI thread |
| 12-14 05:41 | [82e70c15](https://github.com/arabcian/centurion/commit/82e70c15f95c16d316bf2dbac241070bf3f310d9) | Protect battery history on load and save failures, reuse samples and isolate sensor discovery locks |
| 12-14 05:35 | [20ebf456](https://github.com/arabcian/centurion/commit/20ebf456ae386328425cd70a0af2cf21ac04dbee) | Share Home and QuickPanel telemetry and cancel closed tray subscriptions |
| 12-14 05:31 | [3fbafec1](https://github.com/arabcian/centurion/commit/3fbafec19085cc52a8b681984f2fe7a69ba2e179) | Bind battery display grace, cached device discovery and RAPL deltas to source identity |
| 12-14 05:18 | [336a6eec](https://github.com/arabcian/centurion/commit/336a6eeced84b84ff52b56c0f6b761a21cec900d) | Skip hidden Home sweeps and reject stale sensor samples after replacement or suspend |
| 12-14 04:49 | [12b68766](https://github.com/arabcian/centurion/commit/12b68766f1780cbefe41c58d0c6588f41eec5fa1) | Scope Home sweeps to visible sessions and share validated CPU samples across Qt views |
| 12-14 04:45 | [4bb6bdf5](https://github.com/arabcian/centurion/commit/4bb6bdf5d273d92207557ae0ba208601d7f6a7b7) | Skip abandoned queued telemetry reads and scope overview requests to visibility |
| 12-14 04:42 | [da0fdf61](https://github.com/arabcian/centurion/commit/da0fdf618f77ed5f15aee143466f957f79a89347) | Share bounded hardware command capture and consolidate power supply scans |
| 12-14 04:34 | [41e9e003](https://github.com/arabcian/centurion/commit/41e9e003450c49581040a961710a142104dc8111) | Separate configuration comparisons, batch archive reads and preserve age identity fd |
| 12-14 04:29 | [7b25e3cc](https://github.com/arabcian/centurion/commit/7b25e3cc548a9013a18d703565e0f218ef370486) | Centralize Qt tuning outcomes and preserve drafts on ambiguous readback |
| 12-14 04:24 | [05d7a2c7](https://github.com/arabcian/centurion/commit/05d7a2c73fedc706334245b2f85047290bf96d76) | Refactor autotune variant comparison and calibration journal recovery |
| 12-14 04:05 | [7a176234](https://github.com/arabcian/centurion/commit/7a176234497b61581995bf549c2e951c7226310d) | Refactor tuning readback, replacement snapshots and game restore retries |
| 12-14 03:59 | [b922fc74](https://github.com/arabcian/centurion/commit/b922fc7481c50a79cd9b7e986438c65914f3de14) | Merge remote-tracking branch 'origin/main' into tmp-merge |
| 12-14 03:55 | [5e6f4f20](https://github.com/arabcian/centurion/commit/5e6f4f20b05cd7311bbfefe254acbdec99b2b4cf) | Resume the saved live effect at launch without unlocking, accent the Health group headings |
| 12-14 03:54 | [187db763](https://github.com/arabcian/centurion/commit/187db7633e547d40d4d634cc73e9053834a6e543) | Resume the saved live effect at launch without unlocking, accent the Health group headings |
| 12-13 19:30 | [2ba1baff](https://github.com/arabcian/centurion/commit/2ba1baff2d2d709d1b214bd8938e40c262e3c6f3) | Network page: read a connection log backlog from its end (09) |
| 12-13 19:19 | [5235afba](https://github.com/arabcian/centurion/commit/5235afbaf0f87db0ee2ef7ebff8713c6da955346) | Network page: parse a row's sort key once per sort (06) |
| 12-13 19:16 | [412f7201](https://github.com/arabcian/centurion/commit/412f72017523983069c3eac62a50ab08b2ac0f42) | Network page: build only the table on screen (03) |
| 12-13 19:00 | [887cb6af](https://github.com/arabcian/centurion/commit/887cb6afb4c148709eee16cfcdd51c8fdd66dbc9) | Lighting sources: summarize /proc readings on the sampling worker (08) |
| 12-13 18:58 | [47093a70](https://github.com/arabcian/centurion/commit/47093a703d9e32b9dd079669e0ad070085230e91) | Model: check the shared kernel cache without cloning the design (11) |
| 12-13 18:52 | [4776482f](https://github.com/arabcian/centurion/commit/4776482f364173f74b53dedff5bb4d08ee476e33) | Model: copy each panel row into a per-worker buffer in chol (10) |
| 12-13 18:39 | [9d078065](https://github.com/arabcian/centurion/commit/9d078065d40c2c06a22b663c205736cfc8a9ec48) | Diagnostic report: stream the snapshot to disk through a byte limit (07) |
| 12-13 18:18 | [e4932a96](https://github.com/arabcian/centurion/commit/e4932a966886533b9d6977b6dd2dec4e31585661) | Kernel log: stop reading the saved log when a scan is abandoned (01) |
| 12-13 17:59 | [1aa1bf13](https://github.com/arabcian/centurion/commit/1aa1bf13864410f2edebd9e6bc234c4f8912a639) | Netguard config: skip the entry-name set when there are no labels (05) |
| 12-13 17:52 | [bfbcf0b0](https://github.com/arabcian/centurion/commit/bfbcf0b0e0d32c436cb3cc522cfa979eac0e0e4b) | Network list: move the rows into the reply instead of copying them (04) |
| 12-13 17:51 | [07eb3572](https://github.com/arabcian/centurion/commit/07eb3572165d5531be36c0b5c5c69ea1f30541e6) | Netguard: hand NFLOG packets to the log from the receive buffer (13) |
| 12-13 17:51 | [01d5f1ce](https://github.com/arabcian/centurion/commit/01d5f1cec8c6a9221c0fdcaf56a616d9547894cb) | Network list: look up a large blacklist in sorted ranges (02) |
| 12-13 17:06 | [70704d94](https://github.com/arabcian/centurion/commit/70704d94ee6472cb9c007da072cc9d4c937cf43f) | Record real-signature Autotune and wake probe measurements |
| 12-13 16:46 | [a1f5b52d](https://github.com/arabcian/centurion/commit/a1f5b52dfb5cdc21e94c69e7237da1e3708029f4) | Guard stale Autotune results and record calibration quality |
| 12-13 16:28 | [6a8820a5](https://github.com/arabcian/centurion/commit/6a8820a5816ef28a7d40871f9c33fdbeb098a57e) | Merge remote-tracking branch 'origin/experimental' into claude/upbeat-einstein-3n464n |
| 12-13 16:26 | [374a2aeb](https://github.com/arabcian/centurion/commit/374a2aeb7810d45c65b35af1ffc41bd4872821b1) | Calibration design: deadline, coverage, reserve, order, seed, retune skip |
| 12-13 16:26 | [97d24e56](https://github.com/arabcian/centurion/commit/97d24e56e3738b7c028219667df83f06dbe311ff) | Autotune: report weight-variant setup cost in timings_ms |
| 12-13 16:26 | [836ab2f2](https://github.com/arabcian/centurion/commit/836ab2f2e896405b659b147efefd279a8fa09208) | Wake probe: compute window tails only for the adaptive stop |
| 12-13 16:10 | [0001ad91](https://github.com/arabcian/centurion/commit/0001ad91c06de97a7ac9eebba98456265e8fb478) | Keep one autotune decision in one context from the 13 December handover (15-16) |
| 12-13 16:08 | [706fc78e](https://github.com/arabcian/centurion/commit/706fc78ed62a7666fe86d33cb445b37284f42d0d) | Changelog: performance review P01-P12 |
| 12-13 16:06 | [4b6cce6e](https://github.com/arabcian/centurion/commit/4b6cce6ed2adf32876cbcda382e068a4f1e926ec) | Keep calibration checks like for like from the 13 December handover (05-08) |
| 12-13 16:02 | [18c1c756](https://github.com/arabcian/centurion/commit/18c1c756e43bff2d0b2eb4489c42f0f2485fcd98) | Fix calibration measurement source and OOM paths from the 13 December handover (01-04) |
| 12-13 16:01 | [05729e38](https://github.com/arabcian/centurion/commit/05729e38cb039bc553958607fc8b4003fe98449b) | Model: reuse the kernel buffer across hyperparameter trials (P12) |
| 12-13 15:28 | [1d9f135e](https://github.com/arabcian/centurion/commit/1d9f135ef5604806357a0c1b3040b568c3f40422) | Autotune: score candidates on borrowed keys (P11) |
| 12-13 15:11 | [12f629ea](https://github.com/arabcian/centurion/commit/12f629ea48b5e7b4ddfc338ec7b5aa30e08629d5) | Calibration: serialize the signature without cloning it (P10) |
| 12-13 14:54 | [fc1f706f](https://github.com/arabcian/centurion/commit/fc1f706ff82f6dddfa43d2c453295104429a8c1d) | Traffic ledger: write the file without a JSON value tree (P09) |
| 12-13 14:49 | [4285b4d4](https://github.com/arabcian/centurion/commit/4285b4d4c06ca67e34fc824002100f4fdd1f388f) | Network page: filter connections without rebuilding the rows (P07) |
| 12-13 14:45 | [88f5cce0](https://github.com/arabcian/centurion/commit/88f5cce0031a1da475051fdc8851dd8c817e6052) | Game detection: one /proc sweep at a time, off the GUI thread (P06) |
| 12-13 14:42 | [9231e1b4](https://github.com/arabcian/centurion/commit/9231e1b4d48a696542e7611d405f71a3b56a14c7) | Kernel log: scan the saved log on a worker thread (P05) |
| 12-13 14:37 | [53bad420](https://github.com/arabcian/centurion/commit/53bad420b45674ad16450734eee91d48226413a7) | Health: watch the block log without building the Network page (P04) |
| 12-13 14:32 | [3a4876fb](https://github.com/arabcian/centurion/commit/3a4876fb4b51ce096888d559dabce337aff023b1) | Network page: blacklist as a tree model, rebuilt only on change (P01) |
| 12-13 14:27 | [e7732f96](https://github.com/arabcian/centurion/commit/e7732f9641677b68d2656070913566b4a8388036) | Network page: fold the block log before building rows (P03) |
| 12-13 14:27 | [2fbf9c3d](https://github.com/arabcian/centurion/commit/2fbf9c3dc9adda0b90499e034632a7a8daf59b20) | Network page: skip the connection log filter pass when nothing changed (P08) |
| 12-13 14:27 | [4e4aad41](https://github.com/arabcian/centurion/commit/4e4aad41be061a4e9e0c6f2f938aee4246623102) | Network page: look up blacklisted peers in a set (P02) |
| 12-13 12:24 | [77354e9f](https://github.com/arabcian/centurion/commit/77354e9f219cf09cf87fb4bebfbdedf67958349b) | Fix lighting and GUI test issues from the 13 December review (C13-C16) |
| 12-13 12:05 | [617cead6](https://github.com/arabcian/centurion/commit/617cead6643fbc7a9e65365917183ba83ebee2c0) | Fix calibration rollback, save and budget issues from the 13 December review (C08-C12) |
| 12-13 12:02 | [e2cd4fa0](https://github.com/arabcian/centurion/commit/e2cd4fa0840346637edea5a6ee07761b274e2870) | Fix restore and guard ownership issues from the 13 December review (C01-C07) |
| 12-13 11:21 | [6bdecb8f](https://github.com/arabcian/centurion/commit/6bdecb8f0be4bc5d9273d7b0675f6f7808028d2c) | Add GPU sources to Resource Reactive: amdgpu VRAM, NVIDIA load, VRAM and temperature in dGPU mode |
| 12-13 10:58 | [c467f0b2](https://github.com/arabcian/centurion/commit/c467f0b2c880a9ea5e1d786492451a5a5cd52751) | Fix the remaining minor issues from the experimental review |
| 12-13 09:58 | [3ec8be65](https://github.com/arabcian/centurion/commit/3ec8be657ca9badf46fe37f32209aea9b45c5322) | Fix the issues found in the review of the last week's experimental commits |
| 12-13 07:54 | [a959359c](https://github.com/arabcian/centurion/commit/a959359cdb5c6b5789c2d83f868b6f2d6d101ce8) | Merge main history into experimental |
| 12-13 07:50 | [9fc41f06](https://github.com/arabcian/centurion/commit/9fc41f06f7875ac622043e641168809fdefe54cb) | Complete runtime I/O, wakeup and link diagnostics |
| 12-13 07:25 | [21de4a1c](https://github.com/arabcian/centurion/commit/21de4a1c27334155c1e8199ea6a950d9faf9edc6) | Add runtime diagnostics and memory validation |
| 12-12 16:23 | [2d503331](https://github.com/arabcian/centurion/commit/2d50333190a4151992dbccbf014889c66b1f9209) | Merge branch 'experimental' of https://github.com/arabcian/centurion into experimental |
| 12-12 16:23 | [d20a2c6e](https://github.com/arabcian/centurion/commit/d20a2c6e588ae9c9df29dbd84187e44f481b2dcf) | Add tray Quick Settings, Live tiles, limiter line, charge limit and inotify knobs |
| 12-11 08:19 | [8e4627a4](https://github.com/arabcian/centurion/commit/8e4627a4bb3b2a863b0398435539de88cdcab570) | Let the simulator's false_seen move by one null knob |
| 12-11 07:23 | [ebe87063](https://github.com/arabcian/centurion/commit/ebe870631d7227ec32a754532bcbda3fe9fd7b7e) | Speed up the leave-one-session-out check and reset the probe slice per run |
| 12-11 00:40 | [07cfd046](https://github.com/arabcian/centurion/commit/07cfd0461dde55a4ea94d6eefe57a21423116918) | Validate calibration predictions on fresh contrasts and avoid redundant search work |
| 12-11 00:04 | [9cd6fa38](https://github.com/arabcian/centurion/commit/9cd6fa3818102214aeec3bf1f6298a68f21033a2) | Preserve calibration noise evidence and streamline autotune benchmarks |
| 12-10 23:29 | [85eaf60f](https://github.com/arabcian/centurion/commit/85eaf60f7ee3977e0abd9996a8c1874aa7eb4b5f) | Update yanked serde 1.0.229 to 1.0.230 |
| 12-10 23:11 | [04523dcc](https://github.com/arabcian/centurion/commit/04523dcc74772ac25897eee66748e44df8941a4a) | Fix CI: bump serde_json, refresh stale static tests, per-family CO floor in the GUI |
