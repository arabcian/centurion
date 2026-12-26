// Independent bounded workloads. Buffer regions and error counters are per submission.
struct Params { rounds: u32, seed: u32, fault: u32, groups: u32, }
struct Found {
    count: atomic<u32>, first: array<u32, 48>, high: array<u32, 16>,
    bits: array<atomic<u32>, 32>, single: atomic<u32>,
    min_lo: atomic<u32>, max_lo: atomic<u32>, min_hi: atomic<u32>, max_hi: atomic<u32>,
}
@group(0) @binding(0) var<storage, read_write> work: array<u32>;
@group(0) @binding(1) var<storage, read_write> found: Found;
@group(0) @binding(2) var<storage, read_write> samples: array<u32>;
var<push_constant> p: Params;
var<workgroup> shared_words: array<u32, 1024>;

fn hash(x: u32) -> u32 {
    var h = x;
    h ^= h >> 16u; h *= 0x85ebca6bu;
    h ^= h >> 13u; h *= 0xc2b2ae35u;
    return h ^ (h >> 16u);
}
fn report(index: u32, expected: u32, got: u32) {
    if expected == got { return; }
    let slot = atomicAdd(&found.count, 1u);
    var diff = expected ^ got;
    if countOneBits(diff) == 1u { atomicAdd(&found.single, 1u); }
    while diff != 0u {
        atomicAdd(&found.bits[firstTrailingBit(diff)], 1u);
        diff &= diff - 1u;
    }
    atomicMin(&found.min_lo, index); atomicMax(&found.max_lo, index);
    atomicMin(&found.min_hi, 0u); atomicMax(&found.max_hi, 0u);
    if slot < 16u {
        found.first[slot*3u] = index;
        found.first[slot*3u+1u] = expected;
        found.first[slot*3u+2u] = got;
        found.high[slot] = 0u;
    }
}
fn initial(index: u32, round: u32) -> u32 {
    return hash(index ^ hash(p.seed + round * 0x9e3779b9u));
}
fn sample(id: u32, value: u32) {
    if (id & 4095u) == (hash(p.seed) & 4095u) {
        samples[id >> 12u] = value;
    }
}
// Every lane writes four words, then reads another lane's words. All barriers
// are uniform, including the read -> write dependency between rounds.
@compute @workgroup_size(256)
fn shared_test(@builtin(workgroup_id) g: vec3<u32>, @builtin(local_invocation_index) li: u32) {
    let id = g.x*256u+li;
    for (var r=0u; r<p.rounds; r++) {
        for (var j=0u; j<4u; j++) {
            let addr = g.x*1024u+li*4u+j;
            shared_words[li*4u+j] = initial(addr,r) ^ select(0u,1u,p.fault==1u && addr==0u && r==0u);
        }
        workgroupBarrier();
        let peer = (li + 1u + (p.seed & 127u) + (r & 127u)) & 255u;
        for (var j=0u; j<4u; j++) {
            let at=peer*4u+j;
            let addr=g.x*1024u+at;
            let got=shared_words[at];
            report(addr,initial(addr,r),got);
            if j==0u && r+1u==p.rounds { sample(id,got); }
        }
        workgroupBarrier();
    }
}
// Disjoint workgroup regions, never a cross-group race. A second independently
// checked, small global working set; no assertion about physical cache residency.
@compute @workgroup_size(256)
fn storage_test(@builtin(workgroup_id) g: vec3<u32>, @builtin(local_invocation_index) li: u32) {
    let id=g.x*256u+li;
    for (var r=0u; r<p.rounds; r++) {
        for (var j=0u; j<4u; j++) {
            let addr=g.x*1024u+li*4u+j;
            work[addr]=initial(addr,r) ^ select(0u,1u,p.fault==2u && addr==0u && r==0u);
        }
        storageBarrier();
        let peer=(li+1u+(p.seed & 127u)+(r & 127u)) & 255u;
        for (var j=0u; j<4u; j++) {
            let addr=g.x*1024u+peer*4u+j;
            let got=work[addr];
            report(addr,initial(addr,r),got);
            if j==0u && r+1u==p.rounds { sample(id,got); }
        }
        storageBarrier();
    }
}
fn branch_step(s: u32, selector: u32) -> u32 {
    switch selector {
        case 0u: { return (s ^ 0x85ebca6bu) * 0x9e3779b1u; }
        case 1u: { return (s << 7u | s >> 25u) + 0xc2b2ae35u; }
        case 2u: { return (s + 0xa511e9b3u) ^ (s >> 13u); }
        default: { return (s ^ (s << 11u)) + 0x7f4a7c15u; }
    }
}
// Separate reference dispatch uses a fixed-length loop and select-based state
// changes, rather than the variable loop and conditional path above.
fn reference_step(s: u32) -> u32 {
    let a=(s ^ 0x85ebca6bu)*0x9e3779b1u;
    let b=(s << 7u | s >> 25u)+0xc2b2ae35u;
    let c=(s+0xa511e9b3u) ^ (s >> 13u);
    let d=(s ^ (s << 11u))+0x7f4a7c15u;
    let k=s & 3u;
    return select(select(a,b,k==1u),select(c,d,k==3u),k>=2u);
}
@compute @workgroup_size(256)
fn branch_test(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id=gid.x;
    var s=hash(id ^ hash(p.seed));
    for (var r=0u; r<p.rounds; r++) {
        let n=1u+((s >> 16u)&15u);
        for (var j=0u; j<n; j++) {
            var k=s&3u;
            if p.fault==3u && id==0u && r==0u && j==0u { k ^= 1u; }
            s=branch_step(s,k);
        }
    }
    work[id]=s;
}
@compute @workgroup_size(256)
fn branch_check(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id=gid.x;
    var s=hash(id ^ hash(p.seed));
    for (var r=0u; r<p.rounds; r++) {
        let n=1u+((s >> 16u)&15u);
        for (var j=0u; j<16u; j++) { s=select(s,reference_step(s),j<n); }
    }
    let got=work[id];
    report(id,s,got);
    sample(id,got);
}
