// The `wait` mode's work: a chain nothing can shorten, long enough that the driver sleeps until the interrupt.
struct Params { rounds: u32, seed: u32, }
@group(0) @binding(0) var<storage, read_write> out: array<u32>;
var<push_constant> p: Params;

@compute @workgroup_size(64)
fn chain(@builtin(local_invocation_index) li: u32) {
    var h = p.seed ^ li;
    for (var i = 0u; i < p.rounds; i++) {
        h ^= h >> 16u; h *= 0x85ebca6bu;
        h ^= h >> 13u; h *= 0xc2b2ae35u;
    }
    out[li] = h;
}
