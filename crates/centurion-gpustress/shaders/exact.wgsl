// Loads with known results (docs/GPUSTRESS.md §5a, §5b): `exact` and, with memory stalls between bursts, `droop`.
//
// The arithmetic: f32 arithmetic whose result is known in advance, so no reference run is
// needed. Each step takes a, b < 2^12 and c < 2^13 from a 32-bit state. a * b <= 4095^2 and a * b + c <= 2^24
// are whole numbers an f32 holds exactly, and Vulkan requires f32 add, multiply and the conversions to return
// a representable result as it is, whether or not the driver fuses the two operations.
//
// Two chains run side by side from one start: `s` steps with the f32 result, `t` with the same value from the
// integer unit. A wrong bit in either (also in the mixing) makes them part, and each step depends on the one
// before, so they stay apart. A fault that hits both alike, or a compiler that merges them, would go unseen
// here: exact.rs therefore computes the end state of a few invocations on the CPU as well.

struct Params {
    n: u32,        // exact: steps; droop: cycles; table_fill: first word
    seed: u32,     // the pass number: new data every pass
    sample: u32,   // invocations with this low 16 bits report their end states
    // fault-inject build only, else 0xffffffff: the invocation whose f32 chain / both chains start disturbed
    perturb: u32,
    perturb_both: u32,
    lanes: u32,    // which of the four words of `perturb` start disturbed, one bit each
    burst: u32,    // droop: steps between two stalls; table_fill: words
    reads: u32,    // droop: dependent table reads in a stall
    mask: u32,     // droop: table words - 1 (a power of two)
}
// count of all mismatches, then the first 16 as (word index, integer result, f32 result)
// Shared region ABI: first 16 examples, 32 bit counters and word-index bounds.
struct Found {
    count: atomic<u32>, first: array<u32, 48>, high: array<u32, 16>,
    bits: array<atomic<u32>, 32>, single: atomic<u32>,
    min_lo: atomic<u32>, max_lo: atomic<u32>, min_hi: atomic<u32>, max_hi: atomic<u32>,
}

var<push_constant> p: Params;
@group(0) @binding(0) var<storage, read_write> found: Found;
@group(0) @binding(1) var<storage, read_write> samples: array<u32, 128>;  // 16 invocations x (s, t)

@group(0) @binding(2) var<storage, read_write> table: array<u32>;

// The table holds next(i) = i * A + C mod its size. A % 4 == 1 and C odd make that one cycle through every word (a
// full-period linear congruential generator), and a big A puts each next word far from the last.
const TABLE_A = 0x915f77f5u;
const TABLE_C = 0x9e3779b9u;

const M12 = vec4<u32>(0xfffu);

// murmur3-style 32-bit finaliser, on four lanes
fn hash4(x: vec4<u32>) -> vec4<u32> {
    var h = x;
    h ^= h >> vec4<u32>(16u);
    h *= vec4<u32>(0x85ebca6bu);
    h ^= h >> vec4<u32>(13u);
    h *= vec4<u32>(0xc2b2ae35u);
    h ^= h >> vec4<u32>(16u);
    return h;
}

fn mix4(state: vec4<u32>, result: vec4<u32>) -> vec4<u32> {
    let x = (state ^ result) * vec4<u32>(0x9E3779B1u);
    return x ^ (x >> vec4<u32>(15u));
}

// a * b + c of a state, by the f32 unit and by the integer unit.
fn by_f32(s: vec4<u32>) -> vec4<u32> {
    return vec4<u32>(vec4<f32>(s & M12) * vec4<f32>((s >> vec4<u32>(12u)) & M12) + vec4<f32>(s >> vec4<u32>(19u)));
}
fn by_int(t: vec4<u32>) -> vec4<u32> {
    return (t & M12) * ((t >> vec4<u32>(12u)) & M12) + (t >> vec4<u32>(19u));
}

// Start of the integer chain of an invocation.
fn start(id: u32) -> vec4<u32> {
    let lane = vec4<u32>(0u, 1u, 2u, 3u) + vec4<u32>(id * 4u);
    var t = hash4(lane ^ vec4<u32>(hash4(vec4<u32>(p.seed)).x));
    if id == p.perturb_both { t.x ^= 1u; }
    return t;
}
// Every lane of the f32 chain has an input of its own that only the dispatch knows, so no compiler can prove
// the chains equal and drop one, in any lane.
fn start_f32(id: u32, t: vec4<u32>) -> vec4<u32> {
    if id == p.perturb { return t ^ ((vec4<u32>(p.lanes) >> vec4<u32>(0u, 1u, 2u, 3u)) & vec4<u32>(1u)); }
    return t;
}

@compute @workgroup_size(256)
fn exact(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = gid.x;
    var t = start(id);
    var s = start_f32(id, t);
    // The first step where the two disagreed, per lane: that is where the wrong bits can be read.
    var want = vec4<u32>(0u);
    var got = vec4<u32>(0u);
    for (var i = 0u; i < p.n; i++) {
        let r = by_f32(s);
        let w = by_int(t);
        let fresh = want == got;
        want = select(want, w, fresh);
        got = select(got, r, fresh);
        s = mix4(s, r);
        t = mix4(t, w);
    }
    report(id, s, t, want, got);
}

fn report(id: u32, s: vec4<u32>, t: vec4<u32>, first_want: vec4<u32>, first_got: vec4<u32>) {
    // Only the last step's mixing went wrong: no step's results differed, the end states do.
    let late = first_want == first_got;
    let want = select(first_want, t, late);
    let got = select(first_got, s, late);
    for (var j = 0u; j < 4u; j++) {
        if want[j] != got[j] {
            let slot = atomicAdd(&found.count, 1u);
            let diff = want[j] ^ got[j];
            if countOneBits(diff) == 1u { atomicAdd(&found.single, 1u); }
            var remaining = diff;
            while remaining != 0u {
                let bit = firstTrailingBit(remaining);
                atomicAdd(&found.bits[bit], 1u);
                remaining &= remaining - 1u;
            }
            atomicMin(&found.min_lo, id * 4u + j);
            atomicMax(&found.max_lo, id * 4u + j);
            atomicMin(&found.min_hi, 0u);
            atomicMax(&found.max_hi, 0u);
            if slot < 16u {
                found.first[slot * 3u] = id * 4u + j;
                found.first[slot * 3u + 1u] = want[j];
                found.first[slot * 3u + 2u] = got[j];
            }
        }
    }
    if (id & 0xffffu) == p.sample {
        let k = (id >> 16u) * 8u;
        for (var j = 0u; j < 4u; j++) {
            samples[k + j] = s[j];
            samples[k + 4u + j] = t[j];
        }
    }
}

// Voltage droop: the whole workgroup computes, then waits for memory together, then starts again together. The load
// step on the supply is what an undervolt has least room for; how long the bursts and stalls are is swept
// (droop.rs), because which period hurts differs from card to card. Checked like `exact`: the f32 chain follows the table
// it reads, the integer chain computes the same words.
@compute @workgroup_size(256)
fn droop(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = gid.x;
    var t = start(id);
    var s = start_f32(id, t);
    var want = vec4<u32>(0u);
    var got = vec4<u32>(0u);
    for (var c = 0u; c < p.n; c++) {
        for (var i = 0u; i < p.burst; i++) {
            let r = by_f32(s);
            let w = by_int(t);
            let fresh = want == got;
            want = select(want, w, fresh);
            got = select(got, r, fresh);
            s = mix4(s, r);
            t = mix4(t, w);
        }
        workgroupBarrier();  // stop together ...
        var x = s;
        var y = t;
        for (var r = 0u; r < p.reads; r++) {
            x &= vec4<u32>(p.mask);  // a wrong word must not lead outside the table
            x = vec4<u32>(table[x.x], table[x.y], table[x.z], table[x.w]);
            y = ((y & vec4<u32>(p.mask)) * TABLE_A + vec4<u32>(TABLE_C)) & vec4<u32>(p.mask);
        }
        let fresh = want == got;
        want = select(want, y, fresh);
        got = select(got, x, fresh);
        s = mix4(s, x);
        t = mix4(t, y);
        workgroupBarrier();  // ... and go on together
    }
    report(id, s, t, want, got);
}

@compute @workgroup_size(256)
fn table_fill(@builtin(workgroup_id) wg: vec3<u32>, @builtin(num_workgroups) nwg: vec3<u32>, @builtin(local_invocation_index) li: u32) {
    let first = ((wg.y * nwg.x + wg.x) * 256u + li) * 4u;
    if first >= p.burst { return; }  // a multiple of 4
    for (var j = 0u; j < 4u; j++) {
        let i = p.n + first + j;
        table[i] = (i * TABLE_A + TABLE_C) & p.mask;
    }
}
