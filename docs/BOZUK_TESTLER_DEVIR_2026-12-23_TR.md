# Bozuk GUI testleri: devir tablosu

23 Aralık 2026 · arabcian/centurion · `060c38d` üzerinde, gerçek Legion dizüstünde (Ryzen 9 9955HX3D) koşuldu

**Durum:** B-1, B-2 ve B-3 düzeltildi. Düzeltmeyle aynı makinede 184 GUI testinin 184'ü ve 81 Python testinin 81'i geçti;
`appearance-layout`, `setupwizard`, `presetapprovals` ve `helperdrain` art arda 10 kez geçti. Aşağıdaki tablo neyin neden bozuk olduğunu ve nasıl düzeldiğini kaydeder.

183 GUI testinden 20'si bu makinede kalıyordu. Aynı 20 test `94f1c2a` ile birlikte gelen uyarı düzeltmesinde de, ondan
önceki `060c38d` üzerinde de aynı hatalarla kaldı; düzeltme bunlara yol açmadı. `060c38d` için GitHub CI (Ubuntu 24.04) başarılı.

**Kanıt sütunu:** *gdb* = çökme yeri yığın iziyle görüldü · *kod* = koda bakılarak doğrulandı · *gözlem* = davranış görüldü,
nedeni kanıtlanmadı.

## 1. Bulgular ve düzeltmeler

| No | Testler | Belirti | Neden | Kanıt | Düzeltme | Öncelik |
|---|---|---|---|---|---|---|
| B-1 | `setupwizard` | Segfault: `OptimizeTab::setPresetApprovalCheck` → `QWidget::setEnabled` | `presetapprovals::check()` süreci `MainWindow`'un çocuğu. Pencere yıkılırken `~QProcess` süreci bekliyor, `finished` geliyor ve geri çağrı artık geçersiz olan `optimize_` nesnesine erişiyor | gdb + kod | `presetapprovals.cpp`: süreç artık pencerenin değil uygulamanın çocuğu; bağlantılar pencereyle birlikte biter, süreç kendini siler. Yeni test: `presetapprovals` | **Yüksek:** aynı kod uygulamada da vardı |
| B-2 | 18 `scenes-*` testi (liste aşağıda) | `std::bad_function_call`, 0,03 sn'de çöküyor | Test derlemesinde `HomeTab::readDevice()` koşulsuz `testCharge()` çağırıyor; `sceneengine_test.cpp` bunu hiç atamıyor. Çağrı yalnızca cihaz satırları varsa (`hasDeviceRows()`) yapılıyor, yani gerçek Legion'da | gdb + kod | `hometab.cpp`: `testCharge` yalnız atanmışsa çağrılıyor (yalnız test derlemesi) | Orta: yalnız test kodu, ama 18 testi kapatıyor |
| B-3 | `appearance-layout` | `file dialog not answered … days-visible.csv`, 10 sn sonra kalıyor | Kararsız test: aynı kod bir koşuda geçti, yedi koşuda kaldı. Qt, pencere görünür ve ad kutusu odaktayken `QFileDialog::selectFile()` çağrısında kutuya yazmıyor; ad boşken `accept()` pencereyi kapatmıyor | kod (Qt 6.12.1 kaynağı) + gözlem | `appearance_layout_test.cpp`: ad doğrudan `fileNameEdit` kutusuna yazılıyor. Üründe değişiklik yok | Orta |

B-2 testleri: `scenes-lock`, `-hooks`, `-game`, `-amd`, `-policy`, `-rule`, `-inherit`, `-tab`, `-import`, `-rules`, `-log`,
`-limits`, `-light`, `-ryzen`, `-options`, `-translate`, `-values`, `-source`.

## 2. Bilinmesi gerekenler

- **B-1 uygulamayı da etkileyebilirdi:** açılıştaki önayar onay denetimi sürerken Centurion kapatılırsa aynı yol çalışıyordu.
  Gerçek uygulamada çökme görülmedi; bu, koddan çıkan bir olasılıktı.
- **B-1 CI'da görünmüyordu**, çünkü hata kurulu `tune-helper`'a bağlıydı. Yeni `presetapprovals` testi kendi sahte
  yardımcısını kullanır; CI'da kurulu Centurion gerekmez. Eski kodda kaldığı, düzeltmeyle geçtiği denendi.

## 3. Yeniden üretme

```bash
cmake -S gui -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCENTURION_HELPER_DIR=/usr/libexec/centurion -DCENTURION_BUILD_TESTS=ON
cmake --build build
QT_QPA_PLATFORM=offscreen ctest --test-dir build -R '^(scenes-.*|setupwizard|appearance-layout)$' --output-on-failure
```

Ortam: Linux 7.4.0, g++ 16.2.1, Qt 6.12.1, CMake 4.3.6. B-1 ve B-2 için kurulu Centurion yardımcıları ve Legion donanımı gerekir.
