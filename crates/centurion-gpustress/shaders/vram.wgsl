// VRAM test patterns (docs/GPUSTRESS.md §4). The expected value of a word depends only on
// (pattern, global word index, seed, phase), so `verify` needs no copy of the data.
// vram.rs holds the same functions in Rust; its unit test compares the two by running this shader.

struct Params {
    pattern: u32,  // 0 addr, 1 walk1, 2 walk0, 3 solid, 4 random
    seed: u32,     // the pass number
    base: u32,     // global index of the first word of this dispatch's slice of a chunk, low 32 bits
    words: u32,    // words in the slice
    phase: u32,    // solid: 0/1; fused verify/invert: 2 = original, 3 = complement
    base_hi: u32,  // the same index, high 32 bits
    offset: u32,   // where the slice starts in the chunk, in words
    chunk_words: u32,
}
// count of all mismatches, then the first 16 as (global word index, expected, actual), then the high 32 bits
// of those 16 indices: one submission covers many chunks, so the host cannot tell them from the chunk
// Shared region ABI: first 16 examples, 32 bit counters and word-index bounds.
struct Found {
    count: atomic<u32>, first: array<u32, 48>, high: array<u32, 16>,
    bits: array<atomic<u32>, 32>, single: atomic<u32>,
    min_lo: atomic<u32>, max_lo: atomic<u32>, min_hi: atomic<u32>, max_hi: atomic<u32>,
}

@group(0) @binding(0) var<storage, read_write> data: array<u32>;
var<push_constant> p: Params;
@group(0) @binding(1) var<storage, read_write> found: Found;

// murmur3-style 32-bit finaliser
fn hash(x: u32) -> u32 {
    var h = x;
    h ^= h >> 16u;
    h *= 0x85ebca6bu;
    h ^= h >> 13u;
    h *= 0xc2b2ae35u;
    h ^= h >> 16u;
    return h;
}

// `index` is the low 32 bits of the global word index, `hi` the high 32 bits. addr and random mix
// hash(hi) in (hash(0) = 0, so below 2^32 words they are unchanged) so words 2^32 apart differ.
fn value(index: u32, hi: u32) -> u32 {
    switch p.pattern {
        case 0u: { return index ^ hash(p.seed) ^ hash(hi); }
        case 1u: { return 1u << ((index + p.seed) % 32u); }
        case 2u: { return ~(1u << ((index + p.seed) % 32u)); }
        case 3u: { return select(0u, 0xffffffffu, ((p.seed + p.phase) & 1u) == 1u); }
        default: { return hash(index ^ hash(p.seed + 0x9e3779b9u) ^ hash(hi)); }
    }
}

// High half of the global index of the word `lo` (= base + offset, wrapped): a carry when it wrapped.
fn high(lo: u32) -> u32 {
    return p.base_hi + select(0u, 1u, lo < p.base);
}

// 256 invocations x 4 consecutive words; the dispatch is 2D because a 256 MiB chunk needs 65536
// workgroups, more than the guaranteed maxComputeWorkGroupCount of 65535.
fn first_word(wg: vec3<u32>, nwg: vec3<u32>, li: u32) -> u32 {
    return ((wg.y * nwg.x + wg.x) * 256u + li) * 4u;
}

// Decompose the chunk into disjoint power-of-two regions, including an arbitrary short tail.
fn scattered_index(i: u32, checking: bool) -> u32 {
    var left = p.chunk_words;
    var base = 0u;
    for (var region=0u; region<32u; region++) {
        let n = 1u << firstLeadingBit(left);
        if i - base < n {
            let mask = n - 1u;
            let salt = p.seed ^ select(0x19581dafu, 0x920d71b3u, checking);
            let a = hash(salt) | 1u;
            let b = hash(salt ^ 0x51b32109u);
            return base + ((a * (i - base) + b) & mask);
        }
        base += n;
        left -= n;
        if left == 0u { return i; }
    }
    return i;
}

@compute @workgroup_size(256)
fn fill(@builtin(workgroup_id) wg: vec3<u32>, @builtin(num_workgroups) nwg: vec3<u32>, @builtin(local_invocation_index) li: u32) {
    let first = first_word(wg, nwg, li);
    if first >= p.words { return; }  // words is a multiple of 4
    for (var j = 0u; j < 4u; j++) {
        if first + j >= p.words { break; }
        var at = p.offset + first + j;
        var lo = p.base + first + j;
        if p.phase == 4u {
            at = scattered_index(at, false);
            lo = p.base + at;
        }
        data[at] = value(lo, high(lo));
    }
}

@compute @workgroup_size(256)
fn verify(@builtin(workgroup_id) wg: vec3<u32>, @builtin(num_workgroups) nwg: vec3<u32>, @builtin(local_invocation_index) li: u32) {
    let first = first_word(wg, nwg, li);
    if first >= p.words { return; }
    for (var j = 0u; j < 4u; j++) {
        if first + j >= p.words { break; }
        var at = p.offset + first + j;
        var lo = p.base + first + j;
        if p.phase == 4u {
            at = scattered_index(at, true);
            lo = p.base + at;
        }
        let hi = high(lo);
        let initial = value(lo, hi);
        let want = select(initial, ~initial, p.phase == 3u);
        let got = data[at];
        if got != want {
            let slot = atomicAdd(&found.count, 1u);
            let diff = want ^ got;
            if countOneBits(diff) == 1u { atomicAdd(&found.single, 1u); }
            var remaining = diff;
            while remaining != 0u {
                let bit = firstTrailingBit(remaining);
                atomicAdd(&found.bits[bit], 1u);
                remaining &= remaining - 1u;
            }
            atomicMin(&found.min_lo, lo);
            atomicMax(&found.max_lo, lo);
            atomicMin(&found.min_hi, hi);
            atomicMax(&found.max_hi, hi);
            if slot < 16u {
                found.first[slot * 3u] = lo;
                found.high[slot] = hi;
                found.first[slot * 3u + 1u] = want;
                found.first[slot * 3u + 2u] = got;
            }
        }
        if p.phase == 2u || p.phase == 3u { data[at] = ~want; }
    }
}
