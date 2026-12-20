# AT-A3 — seen yöntemi teşhisi (2026-12-20)

Kod: `claude/practical-maxwell-5frx6j` (0ad3191 sonrası). Ölçüm: release derleme, bu konteyner.
Araç: `calsim::seen_dump` (yoksayılan test; her düğme × değer × hedef için posterior ve shrinkage-düzeltilmiş
kanıt) + `scripts/seen_rules.py` (kuralları yeniden simülasyon olmadan değerlendirir). Döküm mevcut testlerin
sayılarını birebir üretir (realistic7: false 0,071, tespit 0,906; eski tespit 0,811).

Holdout: senaryo 43 (realistic/noise, tohum 10–12) kural seçilmeden önce ayrıldı; seçimde kullanılmadı.

## 1. Güncel durum

| Test | Sonuç |
|---|---|
| `seen_test_rates` | BAŞARISIZ: realistic7 false_seen 0,071 (> 0,05); tespit 0,906 (≥ 0,90) |
| `sim_regression` | BAŞARISIZ: realistic cover 0,833 (baseline 0,917), false_seen 0,071 (baseline 0, tolerans 1/42 + 0,001); regret artık tolerans içinde (gaming 0,111) |

## 2. Teşhis

- Yanlış görülen null düğmeler (realistic7: b13, n01, n07) eşiğe yakın gerçek efektlerle iç içe: z, shrinkage k,
  ikinci en büyük z veya etkilenen hedef sayısıyla ayrılmıyorlar (ör. FP b13 z 2,65 / TP b10 z 2,70; FP n07 z 3,13 / eşik 3,02).
- Büyük örneklemde mevcut yöntemin yanlış görme oranı nominalin altında: noise7/19/43 = %2,1 / %3,5 / %1,4 (144'er deneme);
  realistic 7+19+43 birleşik = 5/120 = %4,2.
- realistic7'nin 42 denemesinde 3 yanlış görme (%7,1), gerçek oran %5 iken de yaklaşık %35 olasılıkla görülür;
  `sim_regression`'ın "baseline 0 ± bir düğme" koşulu ise ≤ 1/42 ister. Kabul ölçütleri küçük örnekte kırılgan.
- `sim_regression` cover = 12 aralıktan isabet oranı; bir aralığın dönmesi 1/12 = 0,083 > tolerans 0,03.
  false_seen için var olan "bir adım" toleransı cover için yok. Cover kaybı seen yönteminden bağımsız (fa20275 bütçe kovaryansı; 0ad3191 regret'i geri getirdi, cover 0,818 → 0,833).

## 3. Taranan kurallar (geliştirme kümesi: classic, noise/realistic 7 ve 19)

Aile: z = z_posterior / max(k, taban)^(p/2), eşik Φ⁻¹(1 − α/(2m)); p ∈ [0, 2], α ∈ {0,005 … 0,1}, taban ∈ {0,3 … 0,7}.
Koşullar: tüm noise/realistic false ≤ 0,05; realistic7 false ≤ 1/42; classic ≤ 1/15; realistic7 tespit ≥ 0,90; tespit ≥ eski.

Yalnız **p = 1 (mevcut yöntem), α = 0,03** geçiyor (taban 0,3–0,5 fark etmiyor):

| Kural | realistic7 false / tespit | realistic19 | realistic43 (holdout) | noise7/19/43 false | classic tespit |
|---|---|---|---|---|---|
| eski (p=0, α=0,05) | 0,000 / 0,811 | 0,024 / 0,797 | 0,028 / 0,782 | 0,007 / 0 / 0 | 1,000 |
| mevcut (p=1, α=0,05) | 0,071 / 0,906 | 0,024 / 0,855 | 0,028 / 0,836 | 0,021 / 0,035 / 0,014 | 1,000 |
| p=1, α=0,04 | 0,071 / 0,906 | 0,024 / 0,855 | 0,028 / 0,818 | 0,021 / 0,028 / 0,007 | 1,000 |
| **p=1, α=0,03** | 0,024 / 0,906 | 0,024 / 0,841 | 0,028 / 0,818 | 0,007 / 0 / 0 | 0,952 |
| p=1, α=0,02 | 0,024 / 0,868 | 0,024 / 0,812 | 0,028 / 0,818 | 0,007 / 0 / 0 | 0,952 |

Holdout 43'te α=0,03 korumaları geçiyor (false 0,028; tespit 0,818 > eski 0,782). Ancak geçiş penceresi tek nokta
(0,04 ve 0,02 düşüyor), ayrı senaryo 19'un tespiti %90'ın altında kalıyor (0,841) ve `sim_regression` cover yüzünden yine başarısız.

## 4. Sonuç

Gerçek kaliteyi yükselten yeni bir seen yöntemi bulunmadı; yanlış pozitifleri ayıran bir özellik yok. α=0,03 küçük örnekli
ölçütü geçirmeye ayarlanmış bir sabittir (aşırı uyum riski). Kod değiştirilmedi; baseline yeniden yazılmadı.
Karar seçenekleri (ayrı onay): (a) SEEN_ALPHA 0,05 → 0,03; (b) `sim_regression` cover toleransını false_seen gibi
"bir aralık adımı"na genişletmek (ölçüt değişikliği); (c) ölçüt güvenilirliği için daha çok tohum/senaryo.

## 5. Uygulanan karar: (a) SEEN_ALPHA = 0,03

Kullanıcı onayıyla uygulandı. `seen_test_rates`'in "eski yöntem" kıyası `seen_enter_at(n, 0.05)` ile eski α'da sabit tutuldu
(çıta sessizce düşmesin diye). Release ölçümü:

| Test | Sonuç |
|---|---|
| `seen_test_rates` | GEÇTİ: senaryo 7 realistic false 0,024, tespit 0,811 → 0,906; senaryo 19 false 0,024, tespit 0,797 → 0,841; noise 0,007 / 0,000 |
| `sim_regression` | BAŞARISIZ yalnız cover: 0,833 vs 0,917; false_seen 0,024 (tolerans içinde), regret tolerans içinde |
| `optimism_sim_regression`, `loso_against_loo` | GEÇTİ |
| lib 728, calibrate bin 66 birim testi | GEÇTİ |

Açık: senaryo 19 tespiti %90 altında; `sim_regression` cover (seçenek b); ölçüt güvenilirliği (seçenek c).

## 6. Uygulanan karar: (b) cover toleransı bir aralık adımı

Kullanıcı onayıyla `sim_regression` cover toleransı max(0,03; 1/(hedef × tohum) + 0,001) yapıldı (12 aralıkta 0,084).
Baseline yeniden yazılmadı; iki aralık kaybı hâlâ başarısız sayılır. Release: `sim_regression` GEÇTİ
(realistic cover 0,833, false_seen 0,024, gaming regret 0,111; classic değişmedi).

Kalan açık: senaryo 19 tespiti 0,841 (< %90); ölçüt güvenilirliği için daha çok tohum/senaryo (seçenek c).

## 7. Uygulanan karar: (c) holdout 43 kalıcı koruma

`seen_test_rates` artık 7, 19 ve 43 makinelerini ölçer (43 yalnız koruma: false ≤ %5, tespit ≥ eski). Release: GEÇTİ —
43: noise false 0,000, realistic false 0,028, tespit 0,782 → 0,818. Test süresi ~118 s (release).
Kalan açık: senaryo 19 tespiti 0,841 (< %90 hedef).
