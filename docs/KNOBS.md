# Knob envanteri (kalibrasyon ve autotune)

## 26 Aralık 2026 güncellemesi

Toplam 362 ayar tanımı var. Değerler çekirdek kaynağından ve belgelerinden seçildi; etkileri henüz bir makinede ölçülmedi.

| Sayfa | Anahtar | Kapsam ve sınırlar |
|---|---|---|
| Optimize → CPU | `cpu.epp`, `cpu.epp_ccd{0,1}`, `cpu.epp_pcore`, `cpu.epp_ecore` | Çekirdek sayısal EPP kabul ediyorsa (amd-pstate 7.1+, `hwp_epp` olan intel_pstate) 64, 96 ve 160 da seçilebilir. Önayar 0–255 arası her tam sayıyı tutabilir. |
| Optimize → Memory | `thp.mthp_shmem_64k` | Yeni satır. Paylaşılan bellek için 64 KB sayfa. Autotune yalnızca ölçümle seçer; `always` ölçülmez. |
| Optimize → Scheduler | `kernel.rcu_expedited`, `kernel.rcu_normal` | Yeni satırlar. `rcu_normal=1` ötekini etkisiz bırakır. Autotune, önyükleme parametresi yokken açık kalmış `rcu_expedited` değerini 0 yapar. |
| Optimize → Scheduler | `wq.affinity_scope` | `cache_shard` eklendi (7.1'den beri çekirdek varsayılanı). |
| Optimize → Scheduler | `sched.feat_next_buddy` | Kural kaldırıldı, yalnızca ölçüm açar. |
| Optimize → Storage | `fs.f2fs_cp_interval_s` | Yeni satır. Bağlı bütün F2FS bölümleri, 10–600 s. Uzun aralıkta çökme anında kaybolabilecek iş artar. |
| Optimize → Storage | `fs.f2fs_wb_interval_ms` | Yeni satır. Bağlı bütün F2FS bölümleri, 100–30.000 ms, çekirdek 7.4+. |
| Optimize → Network | `net.mt76_{runtime_pm,deep_sleep,idle_timeout}` | Network Tuning sayfasından taşındı. İlk ikisi için kural var: Gaming kapatır, PowerSave açar. Kablosuz güç kilidi açıkken bu ikisi açılamaz. |

Kalibrasyona iki anahtar girdi: `thp.mthp_shmem_64k` ve `cpu.epp_dies`. İkincisi tabloda satırı olmayan bir ölçüm anahtarıdır; iki CCD'ye aynı EPP değerini yazar.

## 22 Aralık 2026 güncellemesi

Toplam 357 ayar tanımı vardı. Yeni satır: `npu.power_mode` (Optimize → Devices), `amdxdna` sürücüsünün beş güç modu. NPU'su olmayan işlemcide görünmez. Yerleşik profiller, kalibrasyon ve Autotune bu değeri seçmez.

## 21 Aralık 2026 güncellemesi

Toplam 356 ayar tanımı vardı. Bu sürümde eklenen 33 satırı elle seçebilirsiniz. Yerleşik profiller, kalibrasyon ve Autotune bu yeni değerleri seçmez. Çekirdeğin sunmadığı dosyanın satırı görünmez.

| Sayfa | Anahtar | Kapsam ve sınırlar |
|---|---|---|
| Network Tuning | `net.tcp_rmem_max`, `net.tcp_wmem_max` | `tcp_rmem` / `tcp_wmem` üçüncü değeri. Diğer iki değer olduğu gibi kalır. |
| Network Tuning | `net.tcp_rto_min_us`, `net.tcp_fin_timeout`, `net.tcp_keepalive_{time,intvl,probes}` | TCP süreleri ve yoklama sayısı. |
| Network Tuning | `net.tcp_comp_sack_{delay_ns,slack_ns,nr,rtt_percent}` | Seçmeli onayların birleştirilmesi. |
| Network Tuning | `net.skb_defer_max`, `net.rfs_flow_entries`, `net.rfs_flow_cnt` | Ertelenen tampon bırakma ve RFS. RFS için iki satır birlikte gerekir. |
| Storage Tuning | `blk.async_depth`, `blk.io_timeout_ms`, `blk.discard_max_bytes`, `blk.write_cache` | Discard boyutu her diskin donanım sınırına ve birim boyutuna göre denetlenir. `write_cache=through` veri kaybı riski taşır. |
| Kernel Tuning | `vm.overcommit_memory`, `vm.overcommit_ratio`, `vm.admin_reserve_kbytes`, `vm.user_reserve_kbytes` | Bellek taahhüdü. `overcommit_kbytes` ayarlıyken oran satırı görünmez. |
| Kernel Tuning | `vm.lowmem_reserve_ratio_dma32`, `vm.nr_hugepages`, `fs.fuse_max_pages_limit`, `kernel.watchdog_thresh`, `sched.tunable_scaling` | `lowmem_reserve_ratio` dizisinde yalnızca DMA32 sütunu değişir. |
| Optimize → Devices | `pm.sync_on_suspend`, `pm.async`, `pm.image_size`, `pm.hibernate_threads`, `snd.acp_pdm_gain`, `nvme.temp_warn_c` | NVMe uyarısı 40–95 °C. Disk tam kelvine yuvarlar; 0,5 °C'ye kadar fark aynı değer sayılır. |

`queue/io_poll` eklenmedi: güncel çekirdekler bu dosyaya yazılanı yok sayar.

## 18 Aralık 2026 güncellemesi

Toplam 322 ayar tanımı var. Bu sürümde eklenen 16 satırı elle seçebilirsiniz. Yerleşik profiller, kalibrasyon ve Autotune bu yeni değerleri seçmez. Aşağıdaki aralıklar Centurion’un kabul ettiği değerlerdir. Bir satırın kullanılabilirliği çekirdeğin sunduğu dosyalara ve aygıt kimliğinin doğrulanabilmesine bağlıdır.

| Sayfa | Anahtar | Kapsam ve sınırlar |
|---|---|---|
| Optimize → Storage | `blk.nvme{1,2}.max_sectors_kb` | Disk başına tek istek boyutu. En az 4 KiB, en çok donanım sınırı veya 1.048.576 KiB. Mantıksal blok boyutuna hizalı olmalıdır. |
| Optimize → Storage | `blk.nvme{1,2}.iostats` | Disk başına G/Ç sayaçlarını açar veya kapatır. İzleme sırasında açık tutun. |
| Kernel Tuning | `vm.numa_stat` | NUMA tahsis sayaçları. Kapatmak sayaçları sıfırlar. Ayarı geri almak geçmiş sayımları geri getirmez. |
| Kernel Tuning | `vm.min_slab_ratio`, `vm.min_unmapped_ratio` | Yerel geri kazanım eşikleri, %0–100. `zone_reclaim_mode=0` iken arayüz bu değerleri etkisiz olarak gösterir. |
| Storage Tuning | `f2fs.fs{1,2}.gc_max_sleep_time` | Bölüm başına normal çöp toplama döngüsünün en uzun beklemesi, 1–600.000 ms. Alt sınırı Optimize → Storage içindeki aynı bölümden seçin. |
| Network Tuning | `net.tx_queue_len` | Fiziksel ağ arayüzlerinin tümünde 16–16.384 paket. Kuyruk disiplininin kendi sınırı olabilir. |
| Network Tuning | `net.dev_weight_rx_bias`, `net.dev_weight_tx_bias` | RPS ve gönderim işleme bütçeleri için ayrı ayrı 1–8 çarpanı. |
| Network Tuning | `net.tcp_tso_rtt_log` | 0–31. Sıfır, TCP TSO boyutunun gidiş dönüş süresine göre ayarlanmasını kapatır. |
| Network Tuning | `net.tcp_rcvbuf_low_rtt` | TCP alım tamponunun daha yavaş büyüdüğü gidiş dönüş süresi eşiği, 0–100.000 µs. |
| Network Tuning | `net.tcp_pingpong_thresh`, `net.tcp_backlog_ack_defer` | İstek ve yanıt sınıflandırması için 1–255 alışveriş. Soket kuyruğunda toplu onay için 0 veya 1. |

Genel `blk.max_sectors_kb` veya `blk.iostats` seçiliyse aynı özelliğin disk satırları atlanır. NVMe istek boyutunda donanım sınırını aşan veya blok boyutuna uymayan değerler yazılmadan reddedilir. F2FS alt ve üst sınırları birlikte denetlenir. Geri alma sırasında diğer sınırla çelişen tek bir değer geri yüklenmez. Bu durumda iki sınırı birlikte geri alın.

Canlı değerin üzerinde bekleyin. F2FS üst sınırında okunabilen boş ve kirli segment sayıları, bekleyen discard komutları ve en kısa bekleme görünür. `vm.vfs_cache_pressure` satırında çekirdek paydayı sunuyorsa oran da görünür. Eksik sayaçlar sıfır olarak gösterilmez.

## 16 Aralık 2026 güncellemesi

16 Aralık sürümünde 306 ayar tanımı vardı. Aşağıdaki eski envanter tarihsel bir özettir. Bir ayarın görünmesi donanım, çekirdek yapılandırması ve okuma yetkisine bağlıdır. Bu 15 satır elle seçilir. Yerleşik profiller değişmedi. Sayısal aralıklar Centurion sınırlarıdır.

| Sayfa | Anahtar | Değer ve kapsam |
|---|---|---|
| Optimize → Storage | `blk.nvme{1,2}.nomerges` | Sürücü başına 0 tam birleştirme, 1 basit denetim, 2 kapalı |
| Optimize → Storage | `blk.nvme{1,2}.wbt_lat_usec` | Sürücü başına 0–1.000.000 µs, 0 kısıtlamayı kapatır |
| Kernel Tuning | `fs.inotify.max_queued_events` | Yeni inotify örneklerinde 1.024–262.144 olay |
| Kernel Tuning | `fs.aio_max_nr` | Linux AIO için 65.536–1.048.576 istek, io_uring kapsam dışı |
| Network Tuning | `net.tcp_moderate_rcvbuf` | TCP alım tamponunu otomatik büyütme, 0 veya 1 |
| Network Tuning | `net.tcp_min_tso_segs`, `net.tcp_tso_win_divisor` | 1–64, TCP gönderim gruplarını etkiler |
| Storage Tuning | `f2fs.fs{1,2}.readdir_ra` | Her F2FS bölümünde dizin okurken inode ön okuması, 0 veya 1 |
| Storage Tuning | `f2fs.fs{1,2}.gc_idle_interval`, `f2fs.fs{1,2}.discard_idle_interval` | Bölüm başına 1–60 saniye. Discard satırının etkisi arka plan discard desteğine bağlıdır. |

Genel `blk.nomerges` ve `blk.wbt_lat_usec` satırları seçilirse karşılık gelen disk satırları atlanır. NVMe sırası denetleyici seri numarası ve ad alanına göre belirlenir. Linux aygıt numarasına bakarak tahmin etmeyin.

**F2FS profil geçişi.** Eski sıralama `features` gibi genel dizinleri de sayıyordu. Yeni sıralama `free_segments` sunan bağlı örnekleri dizin adına göre sıralar. Eski `f2fs.fs{1,2}.{gc_idle,iostat_enable,min_gc_sleep_time}` ayarları yanlış bölüme yazılmaması için atlanır. İlgili profilleri açın, bölüm adını doğrulayın ve gerekiyorsa `f2fs.fs{1,2}.live.{gc_idle,iostat_enable,gc_min_sleep_time}` satırlarını yeniden seçip kaydedin. Bağlı bölümler veya sıraları değişirse profili yeniden kontrol edin.

**Veri toplama.** `bash lpm-collect.sh --tuning-only -o DIR` var olan dizine `lpm-tuning.tar.gz` yazar. Farklı ölçümler için farklı dizin kullanın. Normal toplama da aynı üç ayar dosyasını içerir. `missing` ve `unavailable` değerlerini sıfır kabul etmeyin. Sayaçları aynı açılıştaki iki ölçümün farkıyla yorumlayın. Paylaşmadan önce arşivi gözden geçirin. Tam toplama, özellikle root ile alınan ham ACPI (BIOS) tabloları, cihaza özgü bilgi içerebilir.

---

Kaynak koddan üretildi (2026-11-01; 2026-11-23: 13 EEVDF feature biti, /sys dökümünden 37 knob ve MC/PKG sched domain satırları eklendi; 2026-11-25: /sys dökümünden 6 knob daha, elle işlendi): `tune::TUNABLES`, `calib::EXCLUDED`, `calib::phases_for`, `calib::dev_key`; autotune sütunu `autotune.rs`'in test dışı kodunda knobun adının geçip geçmediğine göre.

- **Kalibrasyon**: evet = tasarım oturumunda ölçülür (makineye göre atlanma koşulu parantez içinde).
- Her knob, dosyası bu makinede/çekirdekte yoksa atlanır (ör. `cpu.epp_boost` yalnız yamalı çekirdekte).
- **Faz[test]**: knobun kendi test listesi. Idle/load tasarım koşuları her koşuda CPU paketini (oyun döngüsü, kare süreleri, single/multi, işler) ve bellek probunu (fault, TLB, RSS) birlikte çalıştırır; köşeli parantez tek-knob (`--oat`) modunu ve süre tahminini belirler.
- **Autotune**: *ölçüm (joint)* = ortak modelden seçilir; *kural + ölçüm* = kural ön bilgidir, ölçüm güvenle aksini gösterirse ezer; *yalnız kural* = ölçülmeden kuralla; — = hiç ayarlanmaz (yalnız elle).
- Birleşik knoblar (`thp`, `vm.dirty`, `launch.slice_us`, `cpu.epp_dies`) TUNABLES dışında tanımlıdır; `thp` 5 mod, idle+load; `vm.dirty` IO fazı; `cpu.epp_dies` birden çok CCD varken iki CCD'nin EPP'si, idle+load.

Not: Autotune sütunu "—" olan ve hiçbir yerleşik presette geçmeyen satırlar (`tune::HOME_NETWORK/STORAGE/KERNEL`) Optimizasyonlar sekmesinde değil, Sağlık > Sistem araçları > Ağ / Depolama / Çekirdek ayarları sayfalarında görünür.

Özet: 265 knob · kalibre + autotune 124 · yalnız autotune kuralı 57 · hiçbiri 84

## CPU (38)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `cpu.pstate_status` | hayır | — | yalnız kural | driver switch |
| `cpu.intel_pstate_status` | hayır | — | yalnız kural | driver switch |
| `cpu.dynamic_epp` | hayır | — | yalnız kural | hands EPP to the kernel: rewrites every EPP row (structural) |
| `cpu.governor` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.epp` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.epp_boost` | evet [Amd] | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.boost` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.min_freq` | hayır | — | yalnız kural | floor, power only |
| `cpu.floor_freq` | hayır | — | yalnız kural | floor, power only |
| `cpu.governor_ccd0` | hayır | — | yalnız kural | CCD role (structural) |
| `cpu.governor_ccd1` | hayır | — | yalnız kural | CCD role (structural) |
| `cpu.epp_ccd0` | hayır | — | yalnız kural | CCD role (structural) |
| `cpu.epp_ccd1` | hayır | — | yalnız kural | CCD role (structural) |
| `cpu.boost_ccd0` | hayır | — | yalnız kural | CCD role (structural) |
| `cpu.boost_ccd1` | hayır | — | yalnız kural | CCD role (structural) |
| `cpu.max_freq_ccd0` | hayır | — | yalnız kural | frequency cap: a role set by the goal, not a dose |
| `cpu.max_freq_ccd1` | hayır | — | yalnız kural | frequency cap: a role set by the goal, not a dose |
| `cpu.hwp_dynamic_boost` | evet [Intel] | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.max_perf_pct` | hayır | — | — | frequency cap: a role set by the goal, not a dose |
| `cpu.min_perf_pct` | hayır | — | — | frequency floor, power only |
| `cpu.epb` | evet [Intel] | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.epp_pcore` | hayır | — | yalnız kural | core-type role (structural) |
| `cpu.epp_ecore` | hayır | — | yalnız kural | core-type role (structural) |
| `cpu.max_freq_pcore` | hayır | — | — | core-type role (structural) |
| `cpu.max_freq_ecore` | hayır | — | — | core-type role (structural) |
| `cpu.uncore_max_khz` | hayır | — | yalnız kural | Intel uncore limit |
| `cpu.uncore_min_khz` | hayır | — | yalnız kural | Intel uncore limit |
| `cpu.rapl_pl1` | hayır | — | — | firmware power limit |
| `cpu.rapl_pl2` | hayır | — | — | firmware power limit |
| `cpu.tcc_offset` | hayır | — | — | thermal limit |
| `cpu.x3d_mode` | hayır | — | yalnız kural | V-Cache role (structural) |
| `cpu.idle_governor` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.cstate_max` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.wake_latency_us` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `cpu.schedutil_rate_limit_us` | evet | idle[cpu+power] load[cpu] | kural + ölçüm |  |
| `clock.source` | hayır | — | yalnız kural | repair only (structural) |
| `cpu.smt` | hayır | — | yalnız kural | takes CPUs offline |
| `cpu.ccd_park` | hayır | — | yalnız kural | takes CPUs offline |

## Memory (64)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `thp.enabled` | hayır | — | yalnız kural (birleşik knob üzerinden) | tested as the thp group |
| `thp.shmem_enabled` | evet | idle[mem] load[mem] | ölçüm (joint) |  |
| `thp.defrag` | evet | load[mem] | kural + ölçüm |  |
| `thp.khugepaged_defrag` | hayır | — | — | khugepaged: minutes |
| `thp.mthp_16k` | hayır | — | yalnız kural (birleşik knob üzerinden) | thp group |
| `thp.mthp_32k` | hayır | — | yalnız kural (birleşik knob üzerinden) | thp group |
| `thp.mthp_64k` | hayır | — | yalnız kural (birleşik knob üzerinden) | thp group |
| `thp.mthp_128k` | evet | idle[mem] load[mem] | kural + ölçüm |  |
| `thp.mthp_256k` | evet | idle[mem] load[mem] | kural + ölçüm |  |
| `thp.mthp_512k` | evet | idle[mem] load[mem] | kural + ölçüm |  |
| `thp.mthp_1m` | evet | idle[mem] load[mem] | kural + ölçüm |  |
| `thp.mthp_shmem_64k` | evet | idle[mem] load[mem] | ölçüm (joint) |  |
| `thp.khp_max_ptes_none` | hayır | — | yalnız kural | khugepaged: minutes |
| `thp.khp_pages_to_scan` | hayır | — | yalnız kural | khugepaged: minutes |
| `thp.khp_scan_sleep_ms` | hayır | — | yalnız kural | khugepaged: minutes |
| `thp.khp_max_ptes_swap` | hayır | — | yalnız kural | khugepaged: minutes |
| `thp.khp_alloc_sleep_ms` | hayır | — | — | khugepaged: minutes |
| `mm.lru_gen` | evet | idle[mem+cpu] load[mem+cpu] | kural + ölçüm |  |
| `mm.lru_gen_min_ttl` | evet | load[mem] | kural + ölçüm |  |
| `mm.ksm_run` | hayır | — | yalnız kural | no effect without mergeable memory |
| `mm.ksm_advisor` | hayır | — | — | no effect without mergeable memory |
| `thp.khp_max_ptes_shared` | hayır | — | — | khugepaged: minutes |
| `thp.use_zero_page` | evet | load[mem] | ölçüm (joint) |  |
| `vm.compact_unevictable_allowed` | evet | load[mem] | ölçüm (joint) |  |
| `vm.dirtytime_expire_seconds` | hayır | — | — | 12 h timestamp age: longer than a run, unmeasurable |
| `vm.max_map_count` | hayır | — | yalnız kural | a limit, not a cost |
| `vm.swappiness` | evet (swap yoksa atlanır) | load[mem] | kural + ölçüm |  |
| `vm.compaction_proactiveness` | evet | load[mem] | kural + ölçüm |  |
| `vm.watermark_boost_factor` | evet | load[mem] | kural + ölçüm |  |
| `vm.watermark_scale_factor` | evet | load[mem] | kural + ölçüm |  |
| `vm.min_free_kbytes` | evet | load[mem] | kural + ölçüm |  |
| `vm.zone_reclaim_mode` | evet (tek NUMA düğümünde atlanır) | load[mem] | kural + ölçüm |  |
| `vm.page_lock_unfairness` | evet | load[mem] | ölçüm (joint) |  |
| `vm.stat_interval` | evet | idle[cpu+power] | ölçüm (joint) |  |
| `vm.page_cluster` | evet (swap yoksa atlanır) | load[mem] | kural + ölçüm |  |
| `vm.dirty_background_ratio` | hayır | — | — (birleşik knob üzerinden) | vm.dirty |
| `vm.dirty_ratio` | hayır | — | — (birleşik knob üzerinden) | tested as vm.dirty |
| `vm.dirty_background_bytes` | hayır | — | yalnız kural (birleşik knob üzerinden) | vm.dirty |
| `vm.dirty_bytes` | hayır | — | yalnız kural (birleşik knob üzerinden) | vm.dirty |
| `vm.dirty_writeback_centisecs` | hayır | — | — | periodic flush every 5-15 s: longer than a run, unmeasurable |
| `vm.dirty_expire_centisecs` | hayır | — | — | 30-60 s data age: longer than a run, unmeasurable |
| `vm.vfs_cache_pressure` | evet | load[mem] | kural + ölçüm |  |
| `zswap.enabled` | evet (zram varsa / swap yoksa atlanır) | load[mem] | kural + ölçüm |  |
| `zswap.compressor` | evet (zram varsa / swap yoksa atlanır) | load[mem] | kural + ölçüm |  |
| `zswap.max_pool_percent` | evet (zram varsa / swap yoksa atlanır) | load[mem] | ölçüm (joint) |  |
| `zswap.shrinker_enabled` | evet (zram varsa / swap yoksa atlanır) | load[mem] | kural + ölçüm |  |
| `vm.defrag_mode` | evet | load[mem] | ölçüm (joint) |  |
| `thp.shrink_underused` | evet | load[mem] | ölçüm (joint) |  |
| `zswap.accept_threshold` | evet (zram varsa / swap yoksa atlanır) | load[mem] | ölçüm (joint) |  |
| `vm.percpu_pagelist_high_fraction` | evet | idle[mem] load[mem] | kural + ölçüm |  |
| `vm.extfrag_threshold` | evet | load[mem] | ölçüm (joint) |  |
| `mm.fault_around_bytes` | evet | load[mem] | ölçüm (joint) |  |
| `mm.tlb_single_page_flush_ceiling` | evet | load[mem] | ölçüm (joint) |  |
| `vm.laptop_mode` | evet | load[mem] | ölçüm (joint) |  |
| `vm.oom_kill_allocating_task` | hayır | — | — | behaviour, not performance |
| `fs.inotify.max_user_instances` | hayır | — | — | a limit, not a cost |
| `fs.inotify.max_user_watches` | hayır | — | — | a limit, not a cost |
| `mm.ksm_use_zero_pages` | hayır | — | — | no effect without mergeable memory |
| `mm.ksm_smart_scan` | hayır | — | — | no effect without mergeable memory |
| `mm.ksm_pages_to_scan` | hayır | — | — | no effect without mergeable memory |
| `mm.ksm_sleep_ms` | hayır | — | — | no effect without mergeable memory |
| `mm.damon_reclaim` | hayır | — | — | reclaims pages idle for 2 min: longer than a run, unmeasurable |
| `kernel.numa_promote_rate_limit` | hayır | — | — | memory tiering only |
| `mm.swap_vma_readahead` | evet | load[mem] | ölçüm (joint) |  |

## Scheduler (78)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `sched.ext` | hayır | — | yalnız kural | needs a userspace scheduler |
| `kernel.split_lock_mitigate` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.watchdog` | hayır | — | yalnız kural | never disabled |
| `kernel.nmi_watchdog` | evet | idle[cpu+power] | kural + ölçüm |  |
| `kernel.rcu_expedited` | hayır | — | yalnız kural | grace-period waits do not occur in the benchmarks: unmeasurable |
| `kernel.rcu_normal` | hayır | — | — | grace-period waits do not occur in the benchmarks: unmeasurable |
| `kernel.numa_balancing` | evet (tek NUMA düğümünde atlanır) | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.timer_migration` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.sched_autogroup` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.cfs_bandwidth_slice_us` | hayır | — | — | only with CPU quotas |
| `kernel.sched_util_clamp_min_rt_default` | hayır | — | yalnız kural | RT tasks only |
| `kernel.sched_energy_aware` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.sched_schedstats` | hayır | — | yalnız kural | debug counters |
| `sched.itmt` | hayır | — | yalnız kural | preferred cores go to the load phase's ballast, not to the probes (structural) |
| `sched.preempt` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `sched.base_slice_ns` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.min_base_slice_ns` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.migration_cost_ns` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `sched.nr_migrate` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.cgroup_mode` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.llc_balance` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.llc_aggr_tolerance` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.llc_imb_pct` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.llc_overload_pct` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_next_buddy` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_run_to_parity` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `kernel.sched_bore` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_burst_inherit_type` | evet (BORE kapalıysa atlanır) | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_burst_smoothness` | evet (BORE kapalıysa atlanır) | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_burst_penalty_offset` | evet (BORE kapalıysa atlanır) | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_burst_penalty_scale` | evet (BORE kapalıysa atlanır) | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_burst_cache_lifetime` | evet (BORE kapalıysa atlanır) | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.yield_type` | hayır | — | — | Project C kernels only: manual |
| `kernel.infinity_smt_divisor` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_preempt_short` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_delay_dequeue` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_hrtick` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_sis_util` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_ttwu_queue` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_cache_hot_buddy` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_place_lag` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_place_deadline_initial` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_place_rel_deadline` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_wakeup_preemption` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_pick_buddy` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_delay_zero` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_wa_idle` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_wa_weight` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_wa_bias` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_util_est` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_attach_age_load` | hayır | — | — | load-tracking accuracy, not a lever |
| `sched.feat_nontask_capacity` | hayır | — | — | capacity accounting, not a lever |
| `sched.feat_lb_min` | hayır | — | — | filter for nearly idle tasks: below what a run resolves |
| `sched.feat_ni_random` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.feat_ni_rate` | hayır | — | — | undocumented companion of NI_RANDOM |
| `sched.feat_hrtick_dl` | hayır | — | — | SCHED_DEADLINE entities only |
| `sched.feat_paranoid_avg` | hayır | — | — | bookkeeping check, not a policy |
| `wq.affinity_scope` | evet | idle[cpu] load[mem+cpu] | kural + ölçüm |  |
| `wq.cpumask` | hayır | — | yalnız kural | topology (structural) |
| `irq.affinity` | hayır | — | yalnız kural | topology (structural) |
| `irq.nvme1`, `irq.nvme2` | hayır | — | — | `irq.nvme` seçiliyse atlanır; yalnız taşınabilen kesmeler yazılır |
| `sched.llc_epoch_period` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.llc_epoch_affinity_timeout` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.numa_scan_size_mb` | hayır | — | — | single NUMA node: no effect |
| `sched.numa_scan_period_min_ms` | hayır | — | — | single NUMA node: no effect |
| `sched.numa_scan_period_max_ms` | hayır | — | — | single NUMA node: no effect |
| `sched.numa_scan_delay_ms` | hayır | — | — | single NUMA node: no effect |
| `sched.numa_hot_threshold_ms` | hayır | — | — | memory tiering only |
| `sched.rseq_slice_ext_nsec` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `kernel.sched_rt_runtime_us` | hayır | — | — | halving it throttles real-time audio and input threads |
| `kernel.sched_rr_timeslice_ms` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.mc_imbalance_pct` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.mc_min_interval` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.mc_max_interval` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.mc_busy_factor` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.pkg_imbalance_pct` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.pkg_min_interval` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.pkg_max_interval` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |
| `sched.pkg_busy_factor` | evet | idle[cpu] load[mem+cpu] | ölçüm (joint) |  |

## Storage (22)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `blk.scheduler` | evet | io[io] | kural + ölçüm |  |
| `blk.wbt_lat_usec` | evet | io[io] | kural + ölçüm |  |
| `blk.read_ahead_kb` | evet | io[io] | kural + ölçüm |  |
| `blk.rq_affinity` | evet | io[io] | kural + ölçüm |  |
| `blk.nomerges` | evet | io[io] | kural + ölçüm |  |
| `blk.iostats` | evet | io[io] | kural + ölçüm |  |
| `blk.add_random` | evet | io[io] | kural + ölçüm |  |
| `fs.f2fs_cp_interval_s` | hayır | — | yalnız kural | periodic checkpoint every 60 s: longer than a run, unmeasurable |
| `fs.f2fs_wb_interval_ms` | hayır | — | yalnız kural | periodic metadata writeback: too rare for a run to resolve |
| `blk.nr_requests` | evet | io[io] | kural + ölçüm |  |
| `blk.max_sectors_kb` | evet | io[io] | ölçüm (joint) |  |
| `blk.kyber_read_lat_ns` | hayır | — | — | elevator tunable: manual only |
| `blk.kyber_write_lat_ns` | hayır | — | — | elevator tunable: manual only |
| `blk.dl_read_expire_ms` | hayır | — | — | elevator tunable: manual only |
| `blk.dl_write_expire_ms` | hayır | — | — | elevator tunable: manual only |
| `blk.dl_fifo_batch` | hayır | — | — | elevator tunable: manual only |
| `blk.dl_writes_starved` | hayır | — | — | elevator tunable: manual only |
| `blk.bfq_low_latency` | hayır | — | — | elevator tunable: manual only |
| `blk.bfq_slice_idle_ms` | hayır | — | — | elevator tunable: manual only |
| `btrfs.discard_iops_limit` | hayır | — | — | background TRIM pacing: the storage suite never waits for it |
| `btrfs.discard_kbps_limit` | hayır | — | — | background TRIM pacing: the storage suite never waits for it |
| `btrfs.discard_max_size` | hayır | — | — | background TRIM pacing: the storage suite never waits for it |

## Network (32)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `net.tcp_congestion` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `net.default_qdisc` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `net.wifi_power_save` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `net.tcp_slow_start_after_idle` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.tcp_mtu_probing` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.netdev_max_backlog` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.tcp_notsent_lowat` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.tcp_fastopen` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.gro_flush_timeout` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.napi_defer_hard_irqs` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.busy_poll` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.busy_read` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.napi_threaded` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `net.wifi_aql_enable` | hayır | — | — | no calibration phase for this group |
| `net.wifi_aql_threshold` | hayır | — | — | no calibration phase for this group |
| `net.wifi_napi_threaded` | hayır | — | — | no calibration phase for this group |
| `net.mt76_runtime_pm` | hayır | — | yalnız kural | no calibration phase for this group |
| `net.mt76_idle_timeout` | hayır | — | — | no calibration phase for this group |
| `net.mt76_deep_sleep` | hayır | — | yalnız kural | no calibration phase for this group |
| `bt.conn_min_interval` | hayır | — | — | no calibration phase for this group |
| `bt.conn_max_interval` | hayır | — | — | no calibration phase for this group |
| `net.netdev_budget` | hayır | — | — | no calibration phase for this group |
| `net.netdev_budget_usecs` | hayır | — | — | no calibration phase for this group |
| `net.dev_weight` | hayır | — | — | no calibration phase for this group |
| `net.gro_normal_batch` | hayır | — | — | no calibration phase for this group |
| `net.tcp_limit_output_bytes` | hayır | — | — | no calibration phase for this group |
| `net.tcp_autocorking` | hayır | — | — | no calibration phase for this group |
| `net.tcp_pacing_ss_ratio` | hayır | — | — | no calibration phase for this group |
| `net.tcp_pacing_ca_ratio` | hayır | — | — | no calibration phase for this group |
| `net.tcp_ecn` | hayır | — | — | no calibration phase for this group |
| `net.rmem_max` | hayır | — | — | no calibration phase for this group |
| `net.wmem_max` | hayır | — | — | no calibration phase for this group |

## Devices (28)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `pci.aspm` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `pci.aspm_links` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `pci.aspm_nvme1`, `pci.aspm_nvme2`, `pci.aspm_network` | hayır | — | — | `pci.aspm_links` seçiliyse atlanır; `off` bağlantının uykusunu kapatır |
| `nvme1.temp_warn_c`, `nvme2.temp_warn_c` | hayır | — | — | `nvme.temp_warn_c` seçiliyse atlanır |
| `pm.mem_sleep` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `pm.ec_no_wakeup` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `pm.freeze_filesystems` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `pm.disk_events_poll_ms` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `pci.latency_timer` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `snd.hda_power_save` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `snd.hda_power_save_controller` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `usb.autosuspend` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `usb.autosuspend_ms` | evet (yalnız pilde) | dev[power] | ölçüm (joint) |  |
| `net.wol` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `net.eee` | evet (yalnız pilde) | dev[power] | ölçüm (joint) |  |
| `rf.bluetooth` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `rf.wlan` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `rf.wwan` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `gpu.amdgpu_abm` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `disk.apm_0` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `disk.apm_1` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `disk.apm_2` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `disk.apm_3` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.ahci_runtime_timeout` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.ahci_disk_runtime` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.ahci_port_runtime` | evet (yalnız pilde) | dev[power] | ölçüm (joint) |  |
| `gpu.amdgpu_dpm` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |
| `gpu.intel_max_mhz` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `gpu.intel_min_mhz` | hayır | — | — | grup kalibrasyon kapsamı dışında |
| `gpu.intel_slpc_profile` | hayır | — | yalnız kural | grup kalibrasyon kapsamı dışında |

## Power (4)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `pm.pci_runtime` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.usb_runtime` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.sata_alpm` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |
| `pm.nvme_latency_us` | evet (yalnız pilde) | dev[power] | kural + ölçüm |  |

## Stability (1)

| Knob | Kalibrasyon | Faz[test] | Autotune | Ölçülmeme nedeni |
|---|---|---|---|---|
| `mce.check_interval` | hayır | — | — | grup kalibrasyon kapsamı dışında |

