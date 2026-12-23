# Kalan kod işleri: plan ve sonuç (23 Aralık 2026)

`docs/` içindeki devir notları okundu, her madde kodla karşılaştırıldı ve planlanmış kod işleri yapıldı.
**Hiçbir şey gerçek Legion'da denenmedi.** Donanım işleri bölüm 4'te, ayrı oturum için.

## 1. Plan ve sonuç

| No | İş | Doğrulama | Sonuç |
|---|---|---|---|
| Z-1 | Bellek zamanlamaları: tRFC1/2 ilk dolu CS'den, tSTAG ve tPHYWRD genişliği, yenileme modu, power-down | `memory_spd` testleri; önce kaldı, sonra geçti | Yapıldı |
| P-1 | Kararlı Arch paketi 0.9.0, `epoch=1` | Kaynak iki kez indirildi, özet aynı; `bash -n` | Yapıldı; `makepkg` koşulmadı |
| T-1 | Testing: cTGP ve sürücü limiti çizgileri, kalıcı NVMe koşuları, gecikmede HCTM denetimi, uyarı | Üç ctest, Rust testi, 1765×765 ekran görüntüsü | Yapıldı. T03 ve T11 eşikleri donanım sonucunu bekliyor |
| L-2 | X11 ekran yakalama ayrı iş parçacığında | Yeni `reactivelighting-x11` testi (Xvfb, 1920x1080): bekletme %27 → %1 | Yapıldı |
| L-3 | `CENTURION_SCREEN_CAPTURE` yolu Qt 6.8 ile derlensin | Qt 6.8.3 ile derlendi, iki aydınlatma testi geçti | Derleniyor; Qt'nin Wayland yakalaması çalıştırılmadı |
| 48H | Yazılmamış kabul testleri (2, 3, 4, 5, 7, 8, 10, 11) | `REVIEW_48H_FIX_VALIDATION…` "Ek testler" | Yazıldı; açık kalan parçalar orada |
| I18N | NPU satırlarının Türkçesi | `translation_tr_test.py` | Yapıldı |
| Belge | F15.2, ekran efektleri hatası, kalan işler tablosu | Koda bakıldı | F15.2 zaten düzeltilmişti; notlar güncellendi |

## 2. Son denetim (bulut)

`main` (`ee44023`, Intel undervolt düzeltmeleri) alındıktan sonra koşuldu.

| Kontrol | Sonuç |
|---|---|
| `cargo test --workspace --locked` | 1249 geçti, 0 kaldı, 21 atlandı (uzun simülasyonlar, `#[ignore]`) |
| `cargo clippy --workspace --all-targets --locked -- -D warnings` | Temiz |
| GUI derlemesi ve CTest (Qt 6.4.2) | 183/183 |
| CI'daki Python testleri ve `tests/*static.py` | 60/60 |
| `reactivelighting-x11`, ASAN ve UBSAN ile | Geçti (birleştirmeden önce) |

## 3. Bilerek yapılmayanlar

| Konu | Neden |
|---|---|
| Q-4 / PERF-02, `HealthTab`'ı ilk açılışta kurmak | Ölçüldü (Debug, offscreen, 3 koşu): `HealthTab` 144–167 ms, ana pencere 615–684 ms, yani yaklaşık %24. Alarm ve örnekleyiciyi arayüzden ayırmak ister; devir notu bunun için ayrı onay istiyor |
| Bellek P-state'i (`0xD6C`) | BIOS düzenleyicisinin güvenli alt sınırlarını düşürebilir |
| CAL-K10'un GUI'si, CAL-A04, M04–M07, M09, M10, K11, NEW-02, A07, A-1, A-2, Flatpak | Önceki kararlarda kapsam dışı veya ertelendi |
| L-1 (renk farkı ölçütü), Q-1, Q-2, Q-3 | Kullanıcı kararı |
| G-1 | Somut kanıt yok; FIX-01–21'in özgün metni eksik |

## 4. Donanım oturumu

Sıra ve ayrıntı `KALAN_ISLER_DEVIR_TABLOSU_2026-12-22_TR.md` bölüm 5'te. Bu tura özgü ekler:

| İş | Beklenen |
|---|---|
| **Önce güvenlik:** dGPU uykudayken Testing gözlemi | `runtime_status` `suspended` kalır |
| Bellek zamanlamaları, ZenTimings ile karşılaştırma | tRFC1/2, tSTAG, tPHYWRD, yenileme modu aynı |
| NVMe: aynı HCTM ile ve HCTM değiştirilerek gecikme ölçümü; Centurion'u kapatıp açma | Yalnız aynı HCTM'deki gecikme koşuya yazılır; koşular durur |
| Güç limiti gözlemi, canlı GPU ölçümüyle; bu sırada cTGP değişsin | Çizgiler tablodaki değerlerle aynı |
| Gerçek X11 oturumunda ekran efekti; bu sırada ekranı çıkar, efekti kapat | Takılma ve çökme yok |
| KDE Wayland'da ekran efektleri ve kısayollar (`4e7d85f`) | Çalışır |
| Intel undervolt: üç açık madde (255HX) | `INTEL_UNDERVOLT_DENETIM_DEVIR_2026-12-23_TR.md` |
| Arch'ta `makepkg`, 2.0.0'dan yükseltme | 0.9.0 kurulur |
| `tools/perf-measure.sh` | HealthTab payı, Release derlemede |
