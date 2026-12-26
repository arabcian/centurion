# Scenes — 26 Aralık 2026, üç tur test devri

İlk denetim tabanı: `dba727044d3713aed9a2c9caba414073322ae3fa`. Düzeltmelerin test edileceği dalın güncel ucunu öncelikle doğrula. Kapsam SC-35–SC-43. `main` üzerinde değişiklik istenmedi.

| ID | Değişiklik | Claude için davranış testi |
|---|---|---|
| SC-35 | Import hata dönüşünde editör korunur; başarılı veya boş importta taslak korunur, temiz editör güncellenir | Düzenlenmiş A sahnesiyle geçersiz, boş, iptal edilen, başarılı ve kısmen başarılı bundle dene. Dosya ve taslak ayrı doğrulansın. NVIDIA helper beklerken başka düzenleme yap. |
| SC-36 | Silme reddedilirse eski Auto yapılandırması geri yazılır; modal sırasında Auto değişirse silme iptal edilir | QFile silme hatasını enjekte et; AC/battery ve process rule aynı kalmalı. Geri yazma hatasında açık uyarı olmalı. |
| SC-37 | Yeni/kopyalanmış/yeniden oluşturulmuş sahne Auto seçimlerine dahil edilir | New, Copy ve dışarıdan silinmiş taslağın Save sonrası iki comboda bulunmasını doğrula. |
| SC-38 | Auto kayıt hatasında combo ve checkbox'lar gerçek engine durumuna döner | CO lease veya yazma hatası ile storeAuto reddettir; tüm UI alanları ve engine aynı kalmalı. |
| SC-39 | Geç Reactive hatası/iptali yalnızca yayımlanmış sahip generation'ı partial yapar | Aynı ve farklı scene_generation/published ile hata enjekte et. GPU pending alanı değişmemeli; partial_window_only temizlenmeli. Eski GPU/CPU ayarı etkilenmemeli. |
| SC-40 | Başarı, hata ve superseded kalıcı deferred_step kaydı üretir; başlangıçta bekleyen Reactive terminal özetinde gösterilir | İzin ver/reddet, bekleyen efektte Off ve başka efekt seç, log kapat/aç ve uygulamayı yeniden başlat. Aynı transaction ID ve terminal bileşen kaydı doğrula. Portal gerçek donanım testi gerekir. |
| SC-41 | Temiz editör tekrar açıldığında harici değişiklik okunur; dirty editörde çakışan ve okunamayan mevcut dosyaya Save engellenir | A'yı harici düzenle; temiz görünüm yenilenmeli. Yerel taslağı değiştir, diskte ikinci sürüm oluştur, Save engellensin. Copy ile taslağı kurtar; silinmiş dosya eski davranışla yeniden oluşturulabilsin. |
| SC-42 | Gösterimde ve ekran sinyallerinde refresh list sorgulanır; eşzamanlı sorgular birleştirilir | Monitör tak/çıkar ve refresh değiştir. Sorgu sayısını gözle; sahnenin seçili değeri korunmalı. |
| SC-43 | Başarısız/timeout sorgusu in-flight bayrağını serbest bırakır; sonra yeniden denenebilir | centurion-display yok, bozuk JSON ve 10 s üzeri geciken fake helper kullan. Yeniden açmada tekrar denenmeli, UI donmamalı. |

## Kanıt ve sınırlar

- `python3 gui/tests/scenes_audit_static_test.py` — 9 kontrol geçti.
- `python3 gui/tests/tur38_scene_lifecycle_static_test.py` — geçti.
- `python3 gui/tests/scene_wifi_contract_static_test.py` — 4 kontrol geçti.
- `git diff --check` — geçti.
- `gui/tests/sceneengine_test.cpp` mevcut tab/log senaryolarına davranış kontrolleri eklendi. Qt6Widgets yerel ortamda bulunmadığından çalıştırılmadı.
- Mevcut 22 Aralık test planı tekrar edilmeden önce değişiklikle ilgili `scenes-tab`, `scenes-import`, `scenes-log`, `scenes-light`, `scenes-rule`, `scenes-policy`, `scenes-options` ve ilgili static testler çalıştırılsın. Sonra gerçek donanımda Wayland portal + ekran değişimi doğrulansın.
- Önceki K-06 gerçek donanım doğrulaması hâlâ açık. Bunlar donanım test sonucu değildir.
- Harici dosya değişikliği kontrolü kaydetmeden önce sahne içeriğini karşılaştırır. Uygulama dışındaki eşzamanlı yazıcılarla atomik compare-and-swap sağlamaz.

## 26 Aralık test güncellemesi

Yerel Qt derleme ve 32/32 Scenes test sonucu: [SCENES_TEST_SONUCLARI_2026-12-26_TR.md](SCENES_TEST_SONUCLARI_2026-12-26_TR.md). Gerçek cihaz/portal kısıtları aynı raporda kayıtlıdır.
