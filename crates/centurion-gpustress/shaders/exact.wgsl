// Exact test (docs/GPUSTRESS.md §5a): f32 arithmetic whose result is known in advance, so no reference run is
// needed. Each step takes a, b < 2^12 and c < 2^13 from a 32-bit state. a * b <= 4095^2 and a * b + c <= 2^24
// are whole numbers an f32 holds exactly, and Vulkan requires f32 add, multiply and the conversions to return
// a representable result as it is, whether or not the driver fuses the two operations.
//
// Two chains run side by side from one start: `s` steps with the f32 result, `t` with the same value from the
// integer unit. A wrong bit in either (also in the mixing) makes them part, and each step depends on the one
// before, so they stay apart. A fault that hits both alike, or a compiler that merges them, would go unseen
// here: exact.rs therefore computes the end state of a few invocations on the CPU as well.

struct Params {
    n: u32,        // steps (calibrated to ~100 ms a dispatch)
    seed: u32,     // the pass number: new data every pass
    sample: u32,   // invocations with this low 16 bits report their end states
    // fault-inject build only, else 0xffffffff: the invocation whose f32 chain / both chains start disturbed
    perturb: u32,
    perturb_both: u32,
    lanes: u32,    // which of the four words of `perturb` start disturbed, one bit each
}
// count of all mismatches, then the first 16 as (word index, integer result, f32 result)
struct Found { count: atomic<u32>, first: array<u32, 48> }

var<push_constant> p: Params;
@group(0) @binding(0) var<storage, read_write> found: Found;
@group(0) @binding(1) var<storage, read_write> samples: array<u32, 128>;  // 16 invocations x (s, t)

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

@compute @workgroup_size(256)
fn exact(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = gid.x;
    let lane = vec4<u32>(0u, 1u, 2u, 3u) + vec4<u32>(id * 4u);
    var t = hash4(lane ^ vec4<u32>(hash4(vec4<u32>(p.seed)).x));
    if id == p.perturb_both { t.x ^= 1u; }
    // Every lane of the f32 chain has an input of its own that only the dispatch knows, so no compiler can prove
    // the chains equal and drop one, in any lane.
    var s = t;
    if id == p.perturb { s ^= (vec4<u32>(p.lanes) >> vec4<u32>(0u, 1u, 2u, 3u)) & vec4<u32>(1u); }
    // The first step where the two disagreed, per lane: that is where the wrong bits can be read.
    var want = vec4<u32>(0u);
    var got = vec4<u32>(0u);
    for (var i = 0u; i < p.n; i++) {
        let f = vec4<f32>(s & M12) * vec4<f32>((s >> vec4<u32>(12u)) & M12) + vec4<f32>(s >> vec4<u32>(19u));
        let r = vec4<u32>(f);
        let w = (t & M12) * ((t >> vec4<u32>(12u)) & M12) + (t >> vec4<u32>(19u));
        let fresh = want == got;
        want = select(want, w, fresh);
        got = select(got, r, fresh);
        s = mix4(s, r);
        t = mix4(t, w);
    }
    // Only the last step's mixing went wrong: no step's results differed, the end states do.
    let late = want == got;
    want = select(want, t, late);
    got = select(got, s, late);
    for (var j = 0u; j < 4u; j++) {
        if want[j] != got[j] {
            let slot = atomicAdd(&found.count, 1u);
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
