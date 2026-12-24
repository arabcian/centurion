# Kalan işler: devir tablosu (24 Aralık 2026)

arabcian/centurion · `experimental` ucu `797272fb` üzerinde yazıldı. Ana konu performans projesi (`PERF_REFACTOR_DEVIR_2026-12-21_TR.md`);
diğer alanlar bölüm 3'te kaynak belgeleriyle listelendi.

**Kanıt sütunu:** *kod* = bu turda koda bakıldı · *test* = bu turda çalıştırıldı · *belge* = kaynak belgeden alındı, yeniden doğrulanmadı.

## 1. Performans projesi: açık işler

| No | İş | Durum | Nereden başlanır / kabul | Kanıt |
|---|---|---|---|---|
| P-1 | `HealthTab` payını Release derlemede ölçmek | Yalnız Debug ölçümü var: 144–167 ms, pencere kurulumunun yaklaşık %24'ü (`PLAN_VE_SONUC_2026-12-23_TR.md` bölüm 3). P-2'den önce yapılmalı | `CENTURION_PERF_HEALTH=1` ve `CENTURION_PERF_LOG` (`perfprobe.h`), kullanıcının makinesinde | belge |
| P-2 | `HealthTab` sayfalarını ilk gösterimde kurmak | **Kullanıcı onayı bekliyor.** Yedekler, Kernel Log, Curve Stability, Cooling, Battery Use ve Diagnostics hâlâ `HealthTab` kurucusunda oluşturuluyor | Aşağıda "P-2 notları" | kod |
| P-3 | KDE Wayland'da ekran efektleri ve genel kısayollar (`4e7d85f`, `94f1c2a`) | Gerçek makinede deneme kaydı yok | İkisi de çalışır; açılışta portal, çıkışta QProcess uyarısı çıkmaz | belge |
| P-4 | Küçültülmüş pencerede CPU (`81bb29b`) | Gerçek makinede ölçülmedi. `tools/perf-measure.sh` bu durumu ölçmez, elle bakılmalı | Pencere açık ve küçültülmüş hâlde boştaki CPU karşılaştırılır | kod |
| P-5 | Ryzen Curve kartları ilk gösterimde kuruluyor (`92de0d8`) | Gerçek makinede denenmedi | Sayfa hiç açılmadan ve açıldıktan sonra profil yükle, uygula, geri oku | belge |
| P-6 | Boşta CPU, bellek ve sekme süreleri | Son turların kazançları yalnız konteynerde ölçüldü | `tools/perf-measure.sh <binary> <klasör>`; çiftler: `d3dab1a` / `b051325` (CPU), `9b8b8f5` / `f0dce02` (bellek) | belge |

### P-2 notları

Sayfalar yalnız arayüz değil. Tembel kurulursa aşağıdaki işler, kullanıcı sayfayı açana kadar durur; önce arayüzden ayrılmaları gerekir:

| Sayfa | Açılıştan itibaren çalışması gereken |
|---|---|
| Yedekler | Açılıştan 3 dk sonra ve 6 saatte bir otomatik yedek ve hatırlatma (`autoTick`), bildirimler |
| Kernel Log | Çekirdek mesajlarının yakalanıp diske yazılması |
| Curve Stability | Hata gelince eğriyi sıfırlayan koruma (`onFault`) ve bildirimleri. **Güvenlik işlevi, kesintisiz kalmalı** |
| Battery Use | Periyodik pil ve USB güç örnekleri, dGPU uyanık bildirimi |
| Cooling | `MainWindow` açılışta `setFanControls` çağırıyor; `operationActive()` çıkış denetiminde okunuyor |
| Diagnostics | `HealthTab` başka yerlerden bağlanıyor; arama kısayollarının adları bu sayfadan geliyor |

Kabul: davranış ve bildirimler aynı, dGPU uyandırılmıyor, ctest geçiyor, sayfa ekran görüntüleri aynı.

## 2. Kapananlar, yeniden açmayın

| İş | Commit | Kanıt |
|---|---|---|
| 6 eski Python testi | `3b7b9a6` | kod, test (`gui/tests` altındaki 70 dosya `858e166` üzerinde geçti) |
| Portal ve "QProcess: Destroyed" uyarıları | `94f1c2a` | kod |
| Scenes'in ilk açılışı | `4ee05ff`, `b051325` | belge |
| Optimize'ın ilk açılışı | Ölçüldü, değişiklik önerilmedi | belge |
| Gerçek Legion'da kalan 20 GUI testi (`appearance-layout` dahil) | `0ca7891` | belge (184/184) |
| Ekran efektlerinde HSV, `RyzenTab` CCD kartları | `589827c`, `92de0d8` | kod |
| Bass-bloom boş karesi | Kazanç en çok yaklaşık %0,02 CPU; yapılmadı | belge |
| Pencere kapanınca stil belleğini geri vermek | Kullanıcı kararı: yapılmayacak | belge |

## 3. Diğer alanlar

Bu bölüm yalnız yönlendirir; maddeler koddan tek tek denetlenmedi. Ayrıntıda kaynak belge geçerlidir.

| Alan | Açık kalan | Kaynak |
|---|---|---|
| Autotune | AT-A3 ölçütü geçti; `sim_regression` ve `optimism_sim_regression` kalıyor, baseline kullanıcı kararı. A-3 ve A8 donanım sonucu bekliyor | `AUTOTUNE_KALAN_ISLER_DEVIR_2026-12-22_TR.md` |
| Kalibrasyon | Çekirdek 7.4'te yeni kalibrasyon ve sabit kuralların ölçüme açılması kullanıcı kararı; gerçek cihaz kabulleri | `KALAN_ISLER_DEVIR_TABLOSU_2026-12-22_TR.md` bölüm 2, 4, 5 |
| Testing (Health → Misc) | Donanım kabul listesi. **Önce güvenlik:** gözlem, uyuyan dGPU'yu uyandırmamalı | `TESTING_KALAN_EKSIKLER_DEVIR_2026-12-22_TR.md` bölüm 4, 5, 7 |
| Sahneler | K-06, 10 adımlık donanım denemesi | `SCENES_KALAN_ISLER_DEVIR_2026-12-22_TR.md` |
| Ryzen Curve | Donanım kabulü | `RYZEN_CURVE_DENETIM_DEVIR_2026-12-22_TR.md` |
| ZenSMU ve bellek zamanlamaları | Donanım kabulü, ZenStates-Core ile farklar | `ZENSMU_KALAN_ISLER_DEVIR_2026-12-22_TR.md` bölüm 2, 3 |
| Aydınlatma | Klavyede denemeler; L-1 renk farkı ölçütü kullanıcı kararı | `LIGHTING_KALAN_ISLER_DEVIR_2026-12-22_TR.md` |
| Intel undervolt | Donanım isteyen açık maddeler (255HX) | `INTEL_UNDERVOLT_DENETIM_DEVIR_2026-12-23_TR.md` |
| Paketleme | Gentoo'da `emerge`, Arch'ta `makepkg` ve yükseltme denemesi | `PLAN_VE_SONUC_2026-12-23_TR.md` bölüm 4 |

## 4. Önerilen sıra

1. Tek donanım oturumu: P-3, P-4, P-5, P-6 ve P-1.
2. P-1 sonucuna göre P-2 için kullanıcıdan **Yaz / Atla** al. Pay küçükse P-2 yapılmasın.
3. Bölüm 3'teki donanım kabulleri.

## 5. Kurallar

- Yanıt Türkçe; kod, yorum, commit ve CHANGELOG İngilizce. Yeni arayüz metni `gui/i18n/centurion_tr.ts` çevirisi ister.
- Davranış değişmemeli; görünür bir değişiklikten önce kullanıcıya sor. Donanımda denenmemiş işe "tamamlandı" deme.
- Kullanıcının makinesinde: sudo, paket kurulumu ve sistem ayarı yok; çalışan Centurion'u öldürme, tepsiden kapatmasını iste; `~/centurion`'a dokunma.
- `perf-measure.sh` bütün sekmeleri gezer: NVIDIA GPU'yu uyandırır, polkit penceresi çıkabilir.
- Bu tablo yazılırken `main` ve `experimental` ayrışıktı (`main`'de 8, `experimental`'da 46 ayrı commit). Push'tan önce yeniden bak.
