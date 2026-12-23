# Bozuk GUI testleri: devir tablosu

23 Aralık 2026 · arabcian/centurion · `060c38d` üzerinde, gerçek Legion dizüstünde (Ryzen 9 9955HX3D) koşuldu

183 GUI testinden 20'si bu makinede kalıyor. Aynı 20 test `94f1c2a` ile birlikte gelen uyarı düzeltmesinde de, ondan
önceki `060c38d` üzerinde de aynı hatalarla kaldı; düzeltme bunlara yol açmadı. `060c38d` için GitHub CI (Ubuntu 24.04) başarılı.

**Kanıt sütunu:** *gdb* = çökme yeri yığın iziyle görüldü · *kod* = koda bakılarak doğrulandı · *gözlem* = davranış görüldü,
nedeni kanıtlanmadı.

## 1. Açık işler

| No | Testler | Belirti | Neden | Kanıt | Önerilen düzeltme | Öncelik |
|---|---|---|---|---|---|---|
| B-1 | `setupwizard` | Segfault: `OptimizeTab::setPresetApprovalCheck` → `QWidget::setEnabled` | `presetapprovals::check()` süreci `MainWindow`'un çocuğu. Pencere yıkılırken `~QProcess` süreci bekliyor, `finished` geliyor ve geri çağrı artık geçersiz olan `optimize_` nesnesine erişiyor | gdb + kod | Pencere yıkılırken geri çağrı çalışmasın: `~MainWindow` içinde süreci ayır veya bağlantıyı kes; ya da `optimize_` için `QPointer` kullan | **Yüksek:** aynı kod uygulamada da var |
| B-2 | 18 `scenes-*` testi (liste aşağıda) | `std::bad_function_call`, 0,03 sn'de çöküyor | Test derlemesinde `HomeTab::readDevice()` koşulsuz `testCharge()` çağırıyor; `sceneengine_test.cpp` bunu hiç atamıyor. Çağrı yalnızca cihaz satırları varsa (`hasDeviceRows()`) yapılıyor, yani gerçek Legion'da | gdb + kod | `hometab.cpp:2478`: `if (testCharge) s.charge = testCharge();` ya da `sceneEngineTest()` başında boş dönen bir işlev ata | Orta: yalnız test kodu, ama 18 testi kapatıyor |
| B-3 | `appearance-layout` | `file dialog not answered … days-visible.csv`, 10 sn sonra kalıyor | `DayBars` menüsünden açılan kaydetme penceresi `QDialog::exec()` içinde kalıyor; testin zamanlayıcısı onu kapatamıyor. Aynı testteki ilk dışa aktarma (`samples.csv`, menüsüz) geçiyor. Kök neden **bilinmiyor**; Qt 6.12.1 farkı olabilir | gözlem (3/3 tekrar, temiz ortam değişkenleriyle de) | Önce zamanlayıcıda `activeModalWidget()`, `isVisible()` ve `accept()` sonrasını yazdır; sonra testi mi ürünü mü düzelteceğine karar ver | Orta |

B-2 testleri: `scenes-lock`, `-hooks`, `-game`, `-amd`, `-policy`, `-rule`, `-inherit`, `-tab`, `-import`, `-rules`, `-log`,
`-limits`, `-light`, `-ryzen`, `-options`, `-translate`, `-values`, `-source`.

## 2. Bilinmesi gerekenler

- **B-1 uygulamayı da etkileyebilir.** Centurion, açılıştaki önayar onay denetimi sürerken kapatılırsa aynı yol çalışabilir.
  Gerçek uygulamada çökme **görülmedi**; bu, koddan çıkan bir olasılıktır.
- **B-1 kurulu yardımcıya bağlı.** Test, derlemedeki `CENTURION_HELPER_DIR` altındaki gerçek `tune-helper`'ı çalıştırıyor
  (`preset_check`, yetkisiz). CI'da yardımcı kurulu olmadığı için hatanın orada görünmemesi beklenir; bu ayrıca denenmedi.
- **B-2 düzelince** 18 testin arkasında başka hatalar çıkabilir; testler şu an ilk pencerede çöküyor.

## 3. Yeniden üretme

```bash
cmake -S gui -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCENTURION_HELPER_DIR=/usr/libexec/centurion -DCENTURION_BUILD_TESTS=ON
cmake --build build
QT_QPA_PLATFORM=offscreen ctest --test-dir build -R '^(scenes-.*|setupwizard|appearance-layout)$' --output-on-failure
```

Ortam: Linux 7.4.0, g++ 16.2.1, Qt 6.12.1, CMake 4.3.6. B-1 ve B-2 için kurulu Centurion yardımcıları ve Legion donanımı gerekir.

## 4. Bitti sayılması için

1. Yukarıdaki komut bu makinede 0 hata vermeli, ardından tam CTest koşusu geçmeli.
2. B-1 için, denetim sürerken pencereyi yıkan bir test eklenmeli; kurulu yardımcıya bağlı olmamalı.
3. CI yeşil kalmalı.
