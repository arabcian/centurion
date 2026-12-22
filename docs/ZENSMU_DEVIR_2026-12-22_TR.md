# ZenSMU özellikleri ve CPU testleri: devir notu (22 Aralık 2026)

Temel: `c33ee36` (yazıldığında `main` = `experimental` = `claude/stoic-bell-fjhdce`). Kaynak: ZenSMU 0.13.15, `98aed7a` (MIT, bkz. `NOTICE`).

Bu not yalnız ZenSMU'dan alınan işleri kapsar. Kalibrasyon, Autotune, Scenes ve Ryzen Curve için:
`CLAUDE_TEST_DEVIR_2026-12-22_TR.md`, `KALAN_ISLER_DEVIR_RAPORU_2026-12-22_TR.md`, `RYZEN_CURVE_DENETIM_DEVIR_2026-12-22_TR.md`.

## 1. Durum

Kod tamam. Bulut konteynerinde Rust, clippy, 162 CTest ve Python testleri geçti. **Hiçbiri gerçek donanımda denenmedi.**

CI: `c33ee36` için `rust` ve `deny` işleri geçti; `gui` işi bu not yazılırken sürüyordu, ilk iş sonucuna bakın.

| İş | Commit | Ana dosyalar |
|---|---|---|
| Dokuz özellik: bellek modları ve AOD, MCE birimi, `cpu_uncap` onarımı, limit raporu, SMU limit izleme, kendi stres testi, `fftram`, NPU modu | `4f8f01f` | `memory_spd.rs`, `aod_inventory.rs`, `health.rs`, `sysadmin.rs`, `npu.rs`, `smudrift.h`, `costrategy.cpp`, `cosearchdialog.cpp` |
| CPU testine altı ZenSMU yükü, CO döngüsü, çekirdekler arası geçiş, güç sınırı | `eef8c62` | `centurion-cpustress/src/zen.rs`, `main.rs`, `cpustress.cpp`, `cpustressbox.cpp` |

## 2. Kod işi: kısa test "uzun doğrulama" sayılıyor

Öncelikli tek açık hata; ZenSMU işinden önce de vardı. Kullanıcıya bildirildi, düzeltme onayı bekliyor.

- **Neden:** `CpuStressBox::conclude()` kayıttaki `seconds` alanına bütün testin geçen süresini yazıyor
  (`gui/src/cpustressbox.cpp:483`). `stresscoverage::kind()` ise çekirdek başına testte bunu çekirdek başına süre sayıp
  `cycles` ile çarpıyor (`gui/src/stresscoverage.h:16-22`).
- **Örnek:** 16 çekirdek × 3 dk = 2880 sn. Sınır 1200 sn, sonuç `LongVerification`; oysa her çekirdek 180 sn çalıştı.
- **Etkisi:** geçmiş listesindeki "kısa tarama" eki kayboluyor, ipucunda "long verification" yazıyor.
- **Dikkat:** listedeki süre sütunu aynı alanı toplam süre olarak gösteriyor. Eski kayıtlarda da `seconds` toplamdır;
  yeni bir alan eklenirse bu kayıtlar için ne yapılacağına karar verin. `hop` tek süreyi bütün çekirdeklere böler.
- **Kabul:** önce `report_features_test.cpp` içine gerçek kayıt biçimiyle (`cpus` dolu, `seconds` toplam) kırılan bir
  test; sonra düzeltme. 16 × 3 dk kısa, tüm çekirdeklerde 30 dk uzun çıkmalı.

## 3. Gerçek donanımda kabul

Hedef makine: Legion Pro 7 16AFR10H, Ryzen 9 9955HX3D. CPU yükleri ve `cpu_uncap` kullanıcının izniyle, açık işler
kaydedildikten sonra çalıştırılmalı.

| # | Kontrol | Beklenen |
|---|---|---|
| 1 | Bellek penceresi: GDM, komut hızı, power-down, yenileme modu, AOD değerleri | BIOS'takiyle aynı |
| 2 | tMRD ve tMOD | Sıraları ZenSMU'dan alındı. Eldeki okumada ikisi de 40 olduğu için doğrulanamadı; değerleri farklı bir okuma gerekli (`memory_spd.rs:281`) |
| 3 | `cpu_uncap` | Sınır kalkar; boost, governor, EPP ve en düşük saat eski değerinde kalır |
| 4 | CPU profili olan sahne uygulanır, bir şey değiştirilmez | SMU limit uyarısı **çıkmaz**. Limit dışarıdan değişirse çıkar, geri yazılmaz |
| 5 | Sağlık → güç sınırları → "Bu Sınırları Neler Değiştirebilir" | Makinedeki `bios_limit`, `amd_pmf`, `nvidia-powerd` durumuyla aynı |
| 6 | CPU testi, her yük 1 dk, stok eğri | Geçer. ZenSMU yüklerinin saat, güç ve sıcaklık davranışı hiç ölçülmedi |
| 7 | CPU testi: çekirdekler arası geçiş ve güç sınırı, 10 dk | Geçer; güç sınırı yükü PPT'ye dayanır |
| 8 | CO Search → Kendi testiniz, örneğin `mprime -t` | Tur sonunda kullanıcı olarak çalışır, süre dolunca alt süreçleriyle kapanır |
| 9 | Tekrarlı doğrulama sırasında kesinti | Arama sürdürülür, çöken değer kaydedilmiş olur |
| 10 | NPU güç modu | Bu makinede `amdxdna` yoksa satır gizli. Yazma, NPU'su olan başka bir makine ister |

MCE birim adları ancak gerçek bir bellek denetleyicisi, Fabric veya SMU kaydıyla sınanabilir; hata üretmeye çalışmayın.

Kanıtlanmamış varsayım: ani yük değişimi ve çekirdekler arası geçişin kararsız bir offset'i diğer yüklerden önce
yakalaması. Karşılaştırmak için bilinen kararsız bir offset gerekir.

## 4. Verilmiş kararlar, yeniden açmayın

- UMC'ye doğrudan zamanlama yazılmaz; bellek salt okunur.
- SMU limitleri otomatik geri yazılmaz, yalnız uyarı verilir.
- L3 bank hataları otomatik olarak çekirdek hatası sayılmaz.
- `fftram` ve `mem` CO Search'e girmez: hata RAM'den de gelebilir.
- ZenSMU yükleri aynı çekirdekte ikinci koşuyla değil, başka çekirdeklerin referansıyla karşılaştırılır.
- Kullanıcının kendi stres komutu root olarak çalışmaz.
- `experimental`, `main` ile aynı commit'te tutulur; `main` yalnız kullanıcının onayıyla ilerler.

## 5. Küçük notlar

- `gui/i18n/centurion_tr.ts`, `HealthTab` bağlamında "Recently used" iki kez var; `lrelease` uyarı veriyor.
- Ryzen Curve rozetinin ipucu yeni yükleri kısa adıyla yazıyor (`HOP`, `MEM`); liste tam adı gösteriyor.
- Aynı rozet yük ayırt etmiyor: `mem` veya `fftram` hatası RAM'den gelse de profili "failed" gösterir.
- `irusanov/ZenStates-Core` deposuna erişim reddedildi; tMRD/tMOD sırası oradan doğrulanmadı.

## 6. Doğrulama komutları

```bash
cargo clippy --workspace --all-targets --locked -- -D warnings
```

```bash
cargo test --workspace --locked --no-fail-fast
```

```bash
cmake -S gui -B build -DCMAKE_BUILD_TYPE=Debug -DCENTURION_BUILD_TESTS=ON && cmake --build build
```

```bash
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure
```

```bash
python3 gui/tests/translation_tr_test.py
```

Rust testlerini `nohup` ile başlatmayın: `every_stop_signal_ends_the_session_and_nohup_is_kept` SIGHUP yok sayıldığı için
yanlışlıkla kırılır. Hata yolunu denemek için `cargo build -p centurion-cpustress --features fault-inject` en yüksek
numaralı CPU'da yanlış sonuç üretir; bu ikiliyi kurmayın.
