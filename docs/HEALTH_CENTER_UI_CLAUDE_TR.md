# Centurion Health Center • Claude test devri

18 Aralık 2026 · [arabcian/centurion](https://github.com/arabcian/centurion/tree/experimental) · `experimental`
Değişiklik öncesi sürüm `ef01ba7ba88cf5bac077ec0ce2802ac65892ef9c`. Arayüz değişikliği bu dosyayı ekleyen commit'te. [Kontroller ve menü yolları](HEALTH_CENTER_FEATURES.md).

**Claude için görev** — Güncel dalı ve test edilen SHA’yı kaydet. Aşağıdaki senaryoları uygula, bulguları kanıtlarıyla Türkçe raporla. Bu devir test içindir. Kaynak kodu değiştirme. Tüm satırlar başlangıçta **bekliyor**. Ön kontrolde sekiz C++ kaynak dosyası sözdizimi kontrolünden geçti ve Qt Türkçe çeviriyi derledi. Tam derleme, CTest, görsel inceleme ve donanım doğrulaması bekliyor.

## Hazırlık

Çalışma alanındaki değişiklikleri koru. Ayrı bir çalışma kopyası ve geçici kullanıcı profili kullan. Kayıt silme, arşivleme, sistem ayarı, ağ isteği, ekran kartını uyandırma ve ayrıcalıklı iz toplama yollarını taklit yardımcılarla doğrula. Gerçek kullanıcı verilerine veya donanım ayarlarına dokunma. Uygun test ortamı yoksa ilgili adımı **Engelli** olarak kaydet.

```bash
git fetch origin experimental
git rev-parse origin/experimental
git log -1 --diff-filter=A origin/experimental -- docs/HEALTH_CENTER_UI_CLAUDE_TR.md
work=$(mktemp -d)
git worktree add --detach "$work/src" origin/experimental
cd "$work/src" || exit 1
git rev-parse HEAD
cmake -S gui -B "$work/build" -DCENTURION_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build "$work/build" --parallel 2
QT_QPA_PLATFORM=offscreen ctest --test-dir "$work/build" --output-on-failure \
  -R '^(healthcenter|healthrefresh|overviewrefresh|advanceddiagnostics|diagnostictools|diagnostichistory|toolcatalog|navigation-targets|health-testing-model|klogpage|klogview|eventinfo)$'
```

Qt LinguistTools’un bulunduğunu ve Türkçe kaynağın pakete girdiğini doğrula. CTest listesinden eksik kalan hedefleri ayrıca belirt. Masaüstü senaryolarında gerçek bir Qt oturumu kullan. Önce temiz profille, ardından eski ayarların test kopyasıyla çalış.

## Devir tablosu

| ID | Öncelik | Uygulama | Kabul ölçütü |
| --- | --- | --- | --- |
| 01 | P0 | Tam derleme, yukarıdaki 12 CTest hedefi ve mevcut CI kontrolleri | Derleme ve bağlama hatasız. Çalışan, atlanan ve başarısız testleri say. |
| 02 | P0 | Temiz profille Sağlık Merkezi’ni aç. Donanım, bakım ve gelişmiş gruplarını fare ve klavyeyle açıp kapat. | Başlangıçta Sistem özeti, Tanılama, Olaylar ve uyarılar, Sistem araçları görünür. Donanıma bağlı sayfalar yalnız destek varsa listelenir. Grupları açmak araç çalıştırmaz. |
| 03 | P0 | Sistem özetine normal, denetlenmemiş, uyarılı ve önceden incelenmiş kartlar ver. Sonraki okumayı başarısız yap. | İncelenmemiş uyarılar açık ve öncelikli. Diğer kartlar ayrıntı oku ile açılır. Önem derecesi korunur. Başarısız okumada eski sonuç açıkça belirtilir. Boş veri sağlıklı sayılmaz. |
| 04 | P0 | `health/page` ayarını sırayla `runtimehealth`, `boot`, `evidence`, `investigations` ve `diagnostics` yap. Eski `health/page:runtimehealth` favorisini ve hızlı gezgini dene. | Tek Tanılama sayfası var. İlk dört anahtar sırasıyla Canlı ölçümler, Açılış geçmişi, Bu açılış ve Adım adım tanılama sekmesine gider. Genel anahtar temiz başlangıçta ilk sekmeyi açar. |
| 05 | P0 | Tanılama sekmelerini değiştir, araya bir araç ve başka bir sayfa ekle. Alt+Sol ve Alt+Sağ ile adımları tekrar et. Filtre varken kısayol kullan. | Doğru sekme ve araç geri gelir. Araya sahte katalog kaydı girmez. Filtre hedefi gizlemez. Yeniden başlatma son aracı çalıştırmaz. |
| 06 | P0 | Yedi belirtiyi hem özetten hem Tanılama’dan dene. Eksik kaynak, geç yanıt ve işlem sürerken ikinci seçim uygula. | Aynı belirti aynı kontrolleri çalıştırır. Okunamayan kaynaklar görünür. Sonuç yanlış kontrol altında gösterilmez. Taklit dGPU uykuda kalır, ECC kendiliğinden başlamaz. |
| 07 | P0 | Bu açılış sekmesinde başarı, iki bulgu, tek bulgu ve başarısız tarama simüle et. Xid veya PCI adresiyle filtrele ve temizle. | Tek tarama 13 raporu besler. İncelenecek bileşenler işaretlenir. Sonraki bulgu birden fazla bulgulu bileşen varsa aralarında dolaşır. Başarısızlık önceki sonuçları temiz göstermez. |
| 08 | P0 | Canlı ölçümlerde yedi konuyu sırayla seç. Şimdi ölç, otomatik ölçüm, başka sekmeye geçiş ve gecikmiş yanıtı izle. | Yalnız seçimle sorgu başlamaz. Otomatik ölçüm açıkken görünür sekmede yaklaşık 5 saniye arayla yenilenir. Konu değiştirmek otomatik ölçümü kapatır. Çekirdek ve USB için otomatik seçim yoktur. Eski yanıt yeni konuya yazılmaz. |
| 09 | P0 | Sistem araçlarını, yıldızları ve aramayı kullanırken işlem çağrılarını ve dGPU durumunu izle. CO Search kilidini taklit et. | Gezinme ve yıldızlama araç çalıştırmaz. Açmadan önce yetki, dGPU, ağ ve ayar uyarıları görünür. CO Search ile çakışan sayfa ve araçlar kilitli kalır. |
| 10 | P1 | Araçlarda kapsam ve kategori filtrelerini birlikte kullan. Sonuç yokken temizle. `Ctrl+Shift+F`, Türkçe karakterler, `runtime diagnostics`, `Xid 79` ve `IRQ` dene. | Kategori tercihi korunur. Süzülen sonuçlar otomatik açılır. Favoriler ve son kullanılanlar doğru araçları gösterir. Yazarken odak kaybolmaz. Canlı ölçümler aramayla bulunur. |
| 11 | P1 | Özel kontrolleri ve altı HC grubunu belgeyle karşılaştır. Ön ayar oluştur, çalıştır, sil. HC45 ve HC47 işlemlerini geçici profille dene. | Kayıp veya boş seçim yoktur. Ön ayarlar tekrar açılır. Çalışma sürerken seçim kilitlenir. Olay defterinden geç gelen yanıt diğer kontrolün mesajını değiştirmez. |
| 12 | P1 | Olay defterinde taslak, durum, tekli ve toplu inceleme, tam rapor, silmeyi iptal ve arşivlemeyi dene. | Taslak geçişte kalır. Silme iptalinde değişiklik olmaz. Onaylanmış silme taslağı geri getirmez. Tam rapor doğru olaya aittir. Dışa aktarımda maskeleme önizlemesi korunur. |
| 13 | P1 | Açılış geçmişine özet ve bulgudan git. Vurgulama, çekirdek günlüğü, karşılaştırma, dışa aktarma ve kayıt seçeneklerini dene. | Hedef açılışlar ve günlük kimliği doğrudur. Kayıt seçeneklerini açmak ayar yazmaz. pstore temizleme onay gerektirir. |
| 14 | P1 | Diğer işlemler menüsünü her ölçüm için aç. Taklit yardımcıyla SSD, USB, gecikme, Wi-Fi ve çekirdek referans yollarını dene. | Yalnız ilgili işlemler görünür. İptal veya hata sonrası düğmeler tekrar kullanılabilir. Ek işlemler yalnız açık kullanıcı seçimiyle başlar. |
| 15 | P1 | Türkçe ve İngilizce, Studio ve Classic, açık ve koyu tema, 1366×768 ve 1920×1080, %100 ve %150 ölçekle incele. | Metinler, oklar, uyarılar ve odak görünür. Dar görünümde tüm işlemlere ulaşılır. Özet, araç kataloğu ve dört sekmenin ekran görüntüsünü ekle. |
| 16 | P2 | Kalabalık olay geçmişiyle açılışı, hızlı aramayı, sekme geçişlerini ve tema değişimini önceki sürümle karşılaştır. | Aynı profilde en az üç tekrarın sürelerini ve en uzun arayüz duraklamasını kaydet. Görünmeyen araçlar açılmamalı. Yeni takılma varsa yeniden üretim adımlarını ver. |

## Sonuç biçimi

Her ID için **Geçti**, **Kaldı** veya **Engelli** durumunu, beklenen ve gözlenen davranışı, kanıt yolunu ve gerekirse tekrar adımlarını yaz. İlk satırda test edilen SHA, dağıtım, Qt sürümü, oturum türü ve donanımı belirt. Gerçek cihazda doğrulananlarla taklit kaynak sonuçlarını ayır. Günlüklerde kullanıcı adını, ağ adreslerini, seri numaralarını ve özel notları maskele.
