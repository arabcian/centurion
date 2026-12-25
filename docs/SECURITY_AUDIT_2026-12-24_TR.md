# 24 Aralık 2026 güvenlik düzeltmeleri

| Madde | Uygulama | Kabul testi |
|---|---|---|
| SEC-01 | OpenRC NetGuard için systemd ile uyumlu bilinen capability sınırı ve no-new-privs. Intel UV daemon, boot guard ve boot calibration başlangıcında no-new-privs. | Gerçek Gentoo/OpenRC'de PID durumunu ve /proc/PID/status içindeki NoNewPrivs ile CapBnd değerlerini doğrula. nftables, NFQUEUE ve socket görünürlüğü çalışmalı. |
| SEC-02 | OpenRC arm hatasında servis başarısız döner ve izleyici başlatılmaz. Systemd açılış profilleri de guard servisini zorunlu bağımlılık olarak kullanır. | Sahte arm dönüşü 1/2 ile test. Canlı cihazda yalnızca test sistemi veya izole ortam. |
| SEC-03/04 | NetGuard ile runtime sysadmin için bütün çağrılarda önbelleksiz yönetici doğrulaması. Mevcut config, firmware ve boot admin sınırları korunur. | Aynı oturumda art arda iki yönetim isteği; her biri ayrı doğrulama istemeli. GUI akışlarında iptal davranışını kontrol et. |
| SEC-05 | OpenRC NetGuard supervise-daemon, 5 saniye gecikme ve 120 saniyede en fazla 5 yeniden başlatma. Reload sinyali supervisor üzerinden gider. | İzole test ortamında daemon kapanması, tekrarlı hata, reload ve rc-service status. |
| SEC-06 | Boot Guard gerçek hata açıklaması OpenRC uyarısına aktarılır. | Hasarlı durum, önceki açılış ve tamamlanmamış deneme ayrı uyarı. |
| SEC-07/08 | Eski güvenlik regresyonu ve ACPICA gizlilik testleri CI'ya eklenir. | Push CI sonuçları. |
| SEC-09 | Yeni PIN 6–12 ASCII rakam; önceki 4 haneli PIN ile giriş sürer. 12–64 yazdırılabilir ASCII karakterli ve en az bir rakam dışı karakter içeren parola da seçilebilir. Klasik ve experimental arayüz değişken uzunluğu kabul eder. Otomatik 4. rakamda gönderme kaldırıldı. | Mevcut PIN, 6/12 haneli yeni PIN, farklı tekrar, iptal, 5/13 hane reddi, parola oluşturma ve giriş, kenar boşluğu ve kontrol karakterlerinin reddi. |
| SEC-10 | Polkit açıklamaları ve politika tutarlılığı kontrolü. | Her eylem kuralda mevcut, altı hassas eylem önbelleksiz. |
| SEC-11 | Root veya donanım erişimi gerektirmeyen regresyon fixture'ları ve bu kabul planı. | Gerçek donanım testi bekliyor. |

## Kapsam ve takip

- OpenRC NetGuard capability sınırı mevcut Linux capability numaraları için systemd listesiyle uyumludur. Gelecekte yeni capability eklenirse listeyi gözden geçir. OpenRC'nin libcap ve no-new-privs seçeneklerini destekleyen sürümü gerekir.
- Sysadmin içinde risk ayrıştırması için ayrı eylemler eklenebilir. Bu değişiklikte bütün sysadmin işlemlerinde daha sıkı doğrulama kullanılması tercih edildi.
- PIN için uzunluk ve isteğe bağlı parola modu eklendi. Gerçek donanım testleri takip kapsamındadır.
- Kullanıcı sistemi üzerinde deneme amaçlı firmware, MSR, sysfs veya nftables değişikliği yapılmaz. Gerçek donanım kabulü ve sistem servis testleri ayrı güvenli ortamda yapılmalıdır.
