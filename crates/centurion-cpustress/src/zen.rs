//! The six stress workloads of ZenSMU (https://github.com/brauliobo/zensmu, `bench/workload.rs`, MIT, see NOTICE),
//! as chunks whose 64-bit hash depends on every step:
//!
//!   - `int`: 64-bit multiply / shift / rotate in a Feistel network, 1024 rounds forward and the same rounds back;
//!   - `fp`: a chain of scalar double-precision FMAs on 8 values;
//!   - `cache`: writes, changes and reads back 256 KiB (L1 and L2), each pass over the cache lines in another order;
//!   - `mem`: the same on a buffer larger than L3, with alternating bit patterns: memory controller and RAM;
//!   - `transient`: a 256-point FFT followed by dense 256-bit FMA, with a 250 µs sleep after every 24 passes, so
//!     the current steps up from idle thousands of times a minute;
//!   - `mixed`: `int`, `fp` and `cache` in turn, about 0.1 ms each round.
//!
//! What differs from ZenSMU: it compares each result with a second run on the same core, so a core that is wrong
//! twice in the same way passes. Here the hash is compared with the one two other cores agreed on. Values that
//! shrink towards a fixed point (`fp`, `transient`) feed their raw bits into the hash at every step, because their
//! rounding can absorb a wrong low bit.

use std::hint::black_box;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Zen { Int, Fp, Cache, Mem, Transient, Mixed }

pub const ALL: [Zen; 6] = [Zen::Int, Zen::Fp, Zen::Cache, Zen::Mem, Zen::Transient, Zen::Mixed];

const LINE: usize = 8;                      // u64 words of a cache line
const CACHE_WORDS: usize = 32 * 1024;       // 256 KiB
const MEM_WORDS: usize = 16 * 1024 * 1024;  // 128 MiB for one or two threads: more than an X3D L3
const MEM_WORDS_MANY: usize = MEM_WORDS / 4;
const K1: u64 = 0xBF58_476D_1CE4_E5B9;
const K2: u64 = 0x94D0_49BB_1331_11EB;
const GOLD: u64 = 0x9E37_79B9_7F4A_7C15;
const FFT_N: usize = 256;
/// No fault injected (see `chunk_with`).
const NO_FLIP: u64 = u64::MAX;

impl Zen {
    pub fn parse(s: &str) -> Option<Zen> { ALL.into_iter().find(|z| z.name() == s) }
    pub fn name(self) -> &'static str {
        match self { Zen::Int => "int", Zen::Fp => "fp", Zen::Cache => "cache", Zen::Mem => "mem", Zen::Transient => "transient", Zen::Mixed => "mixed" }
    }
    pub fn supported(self) -> bool {
        #[cfg(target_arch = "x86_64")]
        let fma = is_x86_feature_detected!("avx2") && is_x86_feature_detected!("fma");
        #[cfg(not(target_arch = "x86_64"))]
        let fma = false;
        fma || matches!(self, Zen::Int | Zen::Cache | Zen::Mem)
    }
    /// Buffer of one thread, in words, when `threads` run at once.
    pub fn words(self, threads: usize) -> usize {
        match self {
            Zen::Cache | Zen::Mixed => CACHE_WORDS,
            Zen::Mem => if threads <= 2 { MEM_WORDS } else { MEM_WORDS_MANY },
            _ => 0,
        }
    }
    /// Rounds per chunk: a chunk takes about 10-20 ms (`mem`: one pass over its buffer).
    fn batches(self) -> u64 {
        match self { Zen::Int => 1200, Zen::Fp => 3000, Zen::Cache => 200, Zen::Mem => 1, Zen::Transient => 480, Zen::Mixed => 140 }
    }
}

/// One chunk. The caller has checked `supported()` and sized `buf` with `words()`.
pub fn chunk(z: Zen, seed: u64, buf: &mut [u64]) -> u64 { chunk_with(z, seed, buf, NO_FLIP) }

/// `flip`: batch in which one low bit is flipped (a simulated fault, tests only).
fn chunk_with(z: Zen, seed: u64, buf: &mut [u64], flip: u64) -> u64 {
    let n = z.batches();
    let mut h = GOLD ^ seed;
    for i in 0..n {
        let (b, bad) = (seed * n + i, i == flip);
        match z {
            Zen::Int => h = fold(h, int(b, bad)),
            Zen::Fp => h = fold(h, fp(b, bad)),
            Zen::Cache => h = fold(h, cache(buf, b, bad)),
            Zen::Mem => h = fold(h, mem(buf, b, bad)),
            Zen::Transient => {
                if i % 24 == 0 { std::thread::sleep(std::time::Duration::from_micros(250)); }
                h = fold(h, transient(b, bad));
            }
            Zen::Mixed => {
                h = fold(h, int(b, false));
                h = fold(h, fp(b, false));
                h = fold(h, cache(buf, b, bad));
            }
        }
    }
    h
}

fn fold<const N: usize>(mut h: u64, words: [u64; N]) -> u64 {
    for w in words { h = (h ^ w).wrapping_mul(K1).rotate_left(23); }
    h
}

fn feistel(x: u64, key: u64) -> u64 {
    let mut v = x.wrapping_add(key);
    v = (v ^ (v >> 30)).wrapping_mul(K1);
    v = (v ^ (v >> 27)).wrapping_mul(K2);
    v ^ (v >> 31) ^ v.rotate_left(13)
}

/// The state after the forward rounds and after the inverse ones: a wrong bit in either half changes one of them.
fn int(batch: u64, bad: bool) -> [u64; 8] {
    const ROUNDS: u64 = 1024;
    let seed = batch.wrapping_mul(GOLD) ^ 0xA5A5_5A5A_F00F_0FF0;
    let key = |round: u64| seed.wrapping_add(round.wrapping_mul(GOLD));
    let mut s = [seed ^ 0x0123_4567_89AB_CDEF, seed.rotate_left(29) ^ 0xFEDC_BA98_7654_3210,
                 seed.wrapping_add(0x517C_C1B7_2722_0A95), seed.rotate_right(19) ^ 0x6C62_272E_07BB_0142];
    for r in 0..ROUNDS {
        if bad && r == ROUNDS / 2 { s[0] ^= 1; }
        let k = key(r);
        s = [s[1], s[0] ^ feistel(s[1], k), s[3], s[2] ^ feistel(s[3], k ^ 0xD1B5_4A32_D192_ED03)];
    }
    let mid = black_box(s);
    s = mid;
    for r in (0..ROUNDS).rev() {
        let k = key(r);
        s = [s[1] ^ feistel(s[0], k), s[0], s[3] ^ feistel(s[2], k ^ 0xD1B5_4A32_D192_ED03), s[2]];
    }
    [mid[0], mid[1], mid[2], mid[3], s[0], s[1], s[2], s[3]]
}

fn fp(batch: u64, bad: bool) -> [u64; 8] {
    #[cfg(target_arch = "x86_64")]
    #[target_feature(enable = "avx2,fma")]
    unsafe fn hw(batch: u64, bad: bool) -> [u64; 8] { fp_pass(batch, bad) }
    #[cfg(target_arch = "x86_64")]
    // SAFETY: Zen::supported checked the CPU features before any chunk runs.
    return unsafe { hw(batch, bad) };
    #[cfg(not(target_arch = "x86_64"))]
    fp_pass(batch, bad)
}

#[inline(always)]
fn fp_pass(batch: u64, bad: bool) -> [u64; 8] {
    let base = ((batch & 0xFF) as f64 + 1.0) * 0.003_906_25;
    let mut acc = [1.000_000_1 + base, 0.999_999_7 - base * 0.5, 1.141_592_6 + base * 0.25, 0.718_281_8 + base * 0.125,
                   std::f64::consts::SQRT_2 - base * 0.0625, 0.618_033_9 + base * 0.375, 1.732_050_8 - base * 0.1875, 0.866_025_4 + base * 0.3125];
    let mut h = [0u64; 8];
    for step in 0..512u32 {
        if bad && step == 100 { acc[0] = f64::from_bits(acc[0].to_bits() ^ 1); }
        let bias = (step & 7) as f64 * 0.000_122_070_312_5;
        for i in 0..8 {
            let mul = 1.0 - (i + 1) as f64 * 0.000_122_070_312_5;
            let add = 0.000_317_382_812_5 + i as f64 * 0.000_094_168_526_785;
            let next = acc[i].mul_add(mul, add + bias);
            acc[i] = next.mul_add(0.999_5, acc[(i + 1) & 7] * 0.000_5);
            h[i] = h[i].rotate_left(9) ^ acc[i].to_bits();
        }
    }
    h
}

fn pattern(idx: usize, seed: u64) -> u64 {
    let x = (idx as u64).wrapping_mul(GOLD).wrapping_add(seed);
    let y = (x ^ (x >> 30)).wrapping_mul(K1);
    y ^ (y >> 27)
}

/// Calls `f(first word index, line)` for every cache line of `buf` once, `stride` lines apart (made coprime to the count).
fn lines(buf: &mut [u64], stride: usize, mut f: impl FnMut(usize, &mut [u64; LINE])) {
    let (all, _) = buf.as_chunks_mut::<LINE>();
    let n = all.len();
    let gcd = |mut a: usize, mut b: usize| { while b != 0 { (a, b) = (b, a % b); } a };
    let stride = (stride % n..n).find(|&s| gcd(s, n) == 1).unwrap_or(1);
    let mut line = 0;
    for _ in 0..n {
        f(line * LINE, &mut all[line]);
        line += stride;
        if line >= n { line -= n; }
    }
    black_box(buf.as_mut_ptr());
}

/// The words read back, one hash per position in the line so that the loads need not wait for each other.
fn read_back(buf: &mut [u64], stride: usize) -> [u64; LINE] {
    let mut h = [0u64; LINE];
    lines(buf, stride, |_, l| for (h, w) in h.iter_mut().zip(l) { *h = (*h ^ *w).wrapping_mul(K1).rotate_left(23); });
    h
}

fn cache(buf: &mut [u64], batch: u64, bad: bool) -> [u64; LINE] {
    let seed = batch.wrapping_mul(0xD1B5_4A32_D192_ED03).wrapping_add(0x6A09_E667_F3BC_C908);
    let mask = seed.rotate_left(23) ^ 0xA55A_5AA5_C33C_3CC3;
    lines(buf, 131, |i, l| for (w, v) in l.iter_mut().enumerate() { *v = pattern(i + w, seed); });
    if bad { buf[12_345] ^= 1; }
    lines(buf, 257, |_, l| for v in l { *v = v.rotate_left(19) ^ mask; });
    read_back(buf, 521)
}

fn mem(buf: &mut [u64], batch: u64, bad: bool) -> [u64; LINE] {
    let seed = batch.wrapping_mul(GOLD).wrapping_add(K1);
    let bits = [!0, 0xAAAA_AAAA_AAAA_AAAA, 0x5555_5555_5555_5555, 0x0F0F_F0F0_3C3C_C3C3][(batch & 3) as usize];
    let mask = seed.rotate_left(17) ^ bits;
    lines(buf, 19_937, |i, l| for (w, v) in l.iter_mut().enumerate() { *v = pattern(i + w, seed) ^ if w & 1 == 0 { bits } else { !bits }; });
    if bad { buf[12_345] ^= 1; }
    lines(buf, 31_991, |_, l| for v in l { *v = (!*v).rotate_left(13) ^ mask; });
    read_back(buf, 47_779)
}

fn transient(batch: u64, bad: bool) -> [u64; 8] {
    let (mut re, mut im) = ([0.0f64; FFT_N], [0.0f64; FFT_N]);
    let phase = ((batch & 0xFF) as f64 + 1.0) * 0.007_812_5;
    for i in 0..FFT_N {
        let t = i as f64 * (std::f64::consts::TAU / FFT_N as f64) + phase;
        re[i] = t.cos() + 0.5 * (3.0 * t).sin();
        im[i] = t.sin() - 0.25 * (5.0 * t).cos();
    }
    if bad { re[7] = f64::from_bits(re[7].to_bits() ^ 1); }
    #[cfg(target_arch = "x86_64")]
    // SAFETY: Zen::supported checked AVX2 and FMA before any chunk runs.
    unsafe { x86::fft_burst(&mut re, &mut im) }
    #[cfg(not(target_arch = "x86_64"))]
    unreachable!("transient is x86_64 only")
}

#[cfg(target_arch = "x86_64")]
mod x86 {
    use super::FFT_N;
    use std::arch::x86_64::*;

    /// Radix-2 FFT in place.
    #[target_feature(enable = "avx2,fma")]
    fn fft(re: &mut [f64; FFT_N], im: &mut [f64; FFT_N]) {
        let mut j = 0usize;
        for i in 1..FFT_N {
            let mut bit = FFT_N >> 1;
            while j & bit != 0 { j ^= bit; bit >>= 1; }
            j ^= bit;
            if i < j { re.swap(i, j); im.swap(i, j); }
        }
        let mut len = 2;
        while len <= FFT_N {
            let half = len / 2;
            let (step_im, step_re) = (-std::f64::consts::TAU / len as f64).sin_cos();
            for start in (0..FFT_N).step_by(len) {
                let (mut wr, mut wi) = (1.0f64, 0.0f64);
                for a in start..start + half {
                    let b = a + half;
                    let (tr, ti) = (re[b].mul_add(wr, -(im[b] * wi)), re[b].mul_add(wi, im[b] * wr));
                    (re[b], im[b]) = (re[a] - tr, im[a] - ti);
                    (re[a], im[a]) = (re[a] + tr, im[a] + ti);
                    (wr, wi) = (wr.mul_add(step_re, -(wi * step_im)), wr.mul_add(step_im, wi * step_re));
                }
            }
            len *= 2;
        }
    }

    /// The FFT, then 48 rounds of 256-bit FMA over its spectrum (ZenSMU's burst). The bits of every value are
    /// added up before each step and stirred once per round (t · (2^17 + 1): invertible).
    #[target_feature(enable = "avx2,fma")]
    pub fn fft_burst(re: &mut [f64; FFT_N], im: &mut [f64; FFT_N]) -> [u64; 8] {
        fft(re, im);
        let scale = _mm256_set1_pd(0.999_511_718_75);
        let bias_re = _mm256_setr_pd(0.000_244_140_625, -0.000_122_070_312_5, 0.000_366_210_937_5, -0.000_244_140_625);
        let bias_im = _mm256_setr_pd(-0.000_183_105_468_75, 0.000_305_175_781_25, -0.000_122_070_312_5, 0.000_244_140_625);
        let mut acc = [_mm256_setzero_si256(); 2];
        for _ in 0..48 {
            for (r4, i4) in re.as_chunks_mut::<4>().0.iter_mut().zip(im.as_chunks_mut::<4>().0) {
                // SAFETY: each reference is to 4 doubles; the unaligned load and store need nothing else.
                let (r, m) = unsafe { (_mm256_loadu_pd(r4.as_ptr()), _mm256_loadu_pd(i4.as_ptr())) };
                acc[0] = _mm256_add_epi64(acc[0], _mm256_castpd_si256(r));
                acc[1] = _mm256_add_epi64(acc[1], _mm256_castpd_si256(m));
                let nr = _mm256_fmadd_pd(r, scale, _mm256_fmadd_pd(m, bias_re, bias_im));
                let nm = _mm256_fmsub_pd(m, scale, _mm256_fmadd_pd(r, bias_im, bias_re));
                // SAFETY: as above.
                unsafe { _mm256_storeu_pd(r4.as_mut_ptr(), nr); _mm256_storeu_pd(i4.as_mut_ptr(), nm); }
            }
            for a in acc.iter_mut() {
                let t = _mm256_xor_si256(*a, _mm256_srli_epi64::<29>(*a));
                *a = _mm256_add_epi64(t, _mm256_slli_epi64::<17>(t));
            }
        }
        let mut out = [0u64; 8];
        for (o, a) in out.as_chunks_mut::<4>().0.iter_mut().zip(acc) {
            // SAFETY: `o` is 4 words, the size of the vector.
            unsafe { _mm256_storeu_si256(o.as_mut_ptr() as *mut __m256i, a) };
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// `mem` on a small buffer: the code does not depend on its size.
    fn cases() -> Vec<(Zen, Vec<u64>)> {
        ALL.into_iter().filter(|z| z.supported()).map(|z| (z, vec![0; if z == Zen::Mem { 1 << 16 } else { z.words(1) }])).collect()
    }

    #[test]
    fn same_seed_same_result_on_any_thread_other_seed_other_result() {
        for (z, mut b) in cases() {
            let a = chunk(z, 7, &mut b);
            let len = b.len();
            assert_eq!(a, std::thread::spawn(move || chunk(z, 7, &mut vec![0; len])).join().unwrap(), "{z:?}");
            assert_ne!(a, chunk(z, 6, &mut b), "{z:?}");
        }
    }

    #[test]
    fn one_flipped_bit_changes_the_result() {
        for (z, mut b) in cases() {
            for seed in 0..4 {
                let good = chunk(z, seed, &mut b);
                for flip in [0, z.batches() / 2, z.batches() - 1] {
                    assert_ne!(good, chunk_with(z, seed, &mut b, flip), "{z:?} seed {seed} batch {flip}");
                }
            }
        }
    }

    #[test]
    fn the_inverse_rounds_undo_the_forward_ones() {
        let seed = 5u64.wrapping_mul(GOLD) ^ 0xA5A5_5A5A_F00F_0FF0;
        assert_eq!(int(5, false)[4], seed ^ 0x0123_4567_89AB_CDEF);
    }

    #[test]
    fn every_cache_line_is_visited_once() {
        for n in [1usize, 7, 4096, 19_937] {
            let mut b = vec![0u64; n * LINE];
            lines(&mut b, 19_937, |i, l| { assert_eq!(i % LINE, 0); l[0] += 1; });
            assert!(b.iter().step_by(LINE).all(|&v| v == 1), "{n} lines");
        }
    }

    #[test]
    fn names_round_trip() {
        for z in ALL { assert_eq!(Zen::parse(z.name()), Some(z)); }
        assert_eq!(Zen::parse("sse"), None);
    }
}
