// Experimental FMA profiles. Each variant has a fixed pipeline and checks every output
// word against an independently produced reference. Table checks have an independent
// integer oracle; a sticky per-lane difference cannot cancel across bursts.
struct Params {
    n: u32, seed: u32, burst: u32, reads: u32, mask: u32,
    stride: u32, flag_start: u32, flag_period: u32, off: u32, words: u32,
    inject_word: u32, inject_cycle: u32,
}
// Shared region ABI: first 16 examples, 32 bit counters and word-index bounds.
struct Found {
    count: atomic<u32>, first: array<u32, 48>, high: array<u32, 16>,
    bits: array<atomic<u32>, 32>, single: atomic<u32>,
    min_lo: atomic<u32>, max_lo: atomic<u32>, min_hi: atomic<u32>, max_hi: atomic<u32>,
}
@group(0) @binding(0) var<storage,read_write> output: array<u32>;
@group(0) @binding(1) var<storage,read> reference: array<u32>;
@group(0) @binding(2) var<storage,read_write> found: Found;
@group(0) @binding(3) var<storage,read_write> table: array<u32>;
var<push_constant> p: Params;

struct Chain { u: vec4<u32>, f: vec4<f32>, a: vec4<f32>, b: vec4<f32> }
fn hash4(x: vec4<u32>) -> vec4<u32> {
    var h=x;
    h ^= h >> vec4<u32>(16u); h *= vec4<u32>(0x85ebca6bu);
    h ^= h >> vec4<u32>(13u); h *= vec4<u32>(0xc2b2ae35u);
    return h ^ (h >> vec4<u32>(16u));
}
fn init(id: u32, chain: u32) -> Chain {
    let lane = vec4<u32>(0u,1u,2u,3u)+vec4<u32>(id*4u);
    let seed = hash4(vec4<u32>(p.seed ^ (chain*0x9e3779b9u),0u,0u,0u)).x;
    let u = hash4(lane ^ vec4<u32>(seed));
    let a = vec4<f32>(0.9)+vec4<f32>(hash4(u ^ vec4<u32>(0x68e31da4u)) >> vec4<u32>(8u))*(0.099/16777216.0);
    let b = vec4<f32>(0.001)+vec4<f32>(hash4(u ^ vec4<u32>(0xb5297a4du)) >> vec4<u32>(8u))*(0.001/16777216.0);
    let f = vec4<f32>(1.0)+vec4<f32>(hash4(u ^ vec4<u32>(0x1b873593u)) >> vec4<u32>(8u))*(1.0/16777216.0);
    return Chain(u,f,a,b);
}
fn fma_step(c: Chain) -> Chain {
    var v=c;
    v.f=fma(v.f,v.a,v.b+vec4<f32>(v.u >> vec4<u32>(24u))*1.0e-6);
    return v;
}
fn feedback(c: Chain) -> Chain {
    var v=c;
    v.u=(v.u*vec4<u32>(0x9e3779b1u)) ^ (v.u >> vec4<u32>(15u)) ^ bitcast<vec4<u32>>(v.f);
    return v;
}
fn iteration(c: Chain) -> Chain { return feedback(fma_step(c)); }
fn expected(x: vec4<u32>) -> vec4<u32> {
    return ((x & vec4<u32>(p.mask))*vec4<u32>(0x915f77f5u)+vec4<u32>(0x9e3779b9u)) & vec4<u32>(p.mask);
}
fn actual(x: vec4<u32>) -> vec4<u32> {
    let i=x & vec4<u32>(p.mask);
    return vec4<u32>(table[i.x],table[i.y],table[i.z],table[i.w]);
}
fn write_chain(base: u32, c: Chain, flags: vec4<u32>) {
    for(var j=0u;j<4u;j++) {
        let flip=select(0u,1u,base+j==p.inject_word);
        output[base+j]=c.u[j]^flip;
        output[base+4u+j]=bitcast<u32>(c.f[j]);
        // Flag words are always checked against zero, including reference flags.
        output[base+8u+j]=flags[j];
    }
}
@compute @workgroup_size(256)
fn fill(@builtin(global_invocation_id) gid: vec3<u32>) {
    if gid.x>=p.words { return; }
    let i=p.off+gid.x;
    table[i]=expected(vec4<u32>(i)).x;
}

@compute @workgroup_size(256)
fn power1(@builtin(global_invocation_id) gid: vec3<u32>) {
    var c0=init(gid.x,0u);
    var bad0=vec4<u32>(0u);
    for(var i=0u;i<p.n;i++) {
        for(var k=0u;k<8u;k++) {
            c0=fma_step(c0);
        }
        c0=feedback(c0);
    }
    write_chain(gid.x*p.stride+0u,c0,bad0);
}

@compute @workgroup_size(256)
fn power2(@builtin(global_invocation_id) gid: vec3<u32>) {
    var c0=init(gid.x,0u);
    var bad0=vec4<u32>(0u);
    var c1=init(gid.x,1u);
    var bad1=vec4<u32>(0u);
    for(var i=0u;i<p.n;i++) {
        for(var k=0u;k<8u;k++) {
            c0=fma_step(c0);
            c1=fma_step(c1);
        }
        c0=feedback(c0);
        c1=feedback(c1);
    }
    write_chain(gid.x*p.stride+0u,c0,bad0);
    write_chain(gid.x*p.stride+12u,c1,bad1);
}

@compute @workgroup_size(256)
fn power4(@builtin(global_invocation_id) gid: vec3<u32>) {
    var c0=init(gid.x,0u);
    var bad0=vec4<u32>(0u);
    var c1=init(gid.x,1u);
    var bad1=vec4<u32>(0u);
    var c2=init(gid.x,2u);
    var bad2=vec4<u32>(0u);
    var c3=init(gid.x,3u);
    var bad3=vec4<u32>(0u);
    for(var i=0u;i<p.n;i++) {
        for(var k=0u;k<8u;k++) {
            c0=fma_step(c0);
            c1=fma_step(c1);
            c2=fma_step(c2);
            c3=fma_step(c3);
        }
        c0=feedback(c0);
        c1=feedback(c1);
        c2=feedback(c2);
        c3=feedback(c3);
    }
    write_chain(gid.x*p.stride+0u,c0,bad0);
    write_chain(gid.x*p.stride+12u,c1,bad1);
    write_chain(gid.x*p.stride+24u,c2,bad2);
    write_chain(gid.x*p.stride+36u,c3,bad3);
}

@compute @workgroup_size(256)
fn power_mem64(@builtin(global_invocation_id) gid: vec3<u32>) {
    var c0=init(gid.x,0u);
    var bad0=vec4<u32>(0u);
    var c1=init(gid.x,1u);
    var bad1=vec4<u32>(0u);
    var c2=init(gid.x,2u);
    var bad2=vec4<u32>(0u);
    var c3=init(gid.x,3u);
    var bad3=vec4<u32>(0u);
    for(var i=0u;i<p.n;i++) {
        for(var k=0u;k<8u;k++) {
            c0=fma_step(c0);
            c1=fma_step(c1);
            c2=fma_step(c2);
            c3=fma_step(c3);
        }
        c0=feedback(c0);
        c1=feedback(c1);
        c2=feedback(c2);
        c3=feedback(c3);
        if (i+1u)%8u==0u {
            let x0=actual(c0.u);
            let w0=expected(c0.u);
            bad0|=x0^w0;
            c0.u^=x0;
            let x1=actual(c1.u);
            let w1=expected(c1.u);
            bad1|=x1^w1;
            c1.u^=x1;
            let x2=actual(c2.u);
            let w2=expected(c2.u);
            bad2|=x2^w2;
            c2.u^=x2;
            let x3=actual(c3.u);
            let w3=expected(c3.u);
            bad3|=x3^w3;
            c3.u^=x3;
        }
    }
    write_chain(gid.x*p.stride+0u,c0,bad0);
    write_chain(gid.x*p.stride+12u,c1,bad1);
    write_chain(gid.x*p.stride+24u,c2,bad2);
    write_chain(gid.x*p.stride+36u,c3,bad3);
}

@compute @workgroup_size(256)
fn power_mem256(@builtin(global_invocation_id) gid: vec3<u32>) {
    var c0=init(gid.x,0u);
    var bad0=vec4<u32>(0u);
    var c1=init(gid.x,1u);
    var bad1=vec4<u32>(0u);
    var c2=init(gid.x,2u);
    var bad2=vec4<u32>(0u);
    var c3=init(gid.x,3u);
    var bad3=vec4<u32>(0u);
    for(var i=0u;i<p.n;i++) {
        for(var k=0u;k<8u;k++) {
            c0=fma_step(c0);
            c1=fma_step(c1);
            c2=fma_step(c2);
            c3=fma_step(c3);
        }
        c0=feedback(c0);
        c1=feedback(c1);
        c2=feedback(c2);
        c3=feedback(c3);
        if (i+1u)%32u==0u {
            let x0=actual(c0.u);
            let w0=expected(c0.u);
            bad0|=x0^w0;
            c0.u^=x0;
            let x1=actual(c1.u);
            let w1=expected(c1.u);
            bad1|=x1^w1;
            c1.u^=x1;
            let x2=actual(c2.u);
            let w2=expected(c2.u);
            bad2|=x2^w2;
            c2.u^=x2;
            let x3=actual(c3.u);
            let w3=expected(c3.u);
            bad3|=x3^w3;
            c3.u^=x3;
        }
    }
    write_chain(gid.x*p.stride+0u,c0,bad0);
    write_chain(gid.x*p.stride+12u,c1,bad1);
    write_chain(gid.x*p.stride+24u,c2,bad2);
    write_chain(gid.x*p.stride+36u,c3,bad3);
}

@compute @workgroup_size(256)
fn droop_control(@builtin(global_invocation_id) gid: vec3<u32>) {
    var c=init(gid.x,0u);
    var observation=vec4<u32>(0u);
    var bad=vec4<u32>(0u);
    for(var cycle=0u;cycle<p.n;cycle++) {
        for(var j=0u;j<p.burst;j++) { c=iteration(c); }
    }
    let base=gid.x*p.stride;
    write_chain(base,c,bad);
    for(var j=0u;j<4u;j++) { output[base+12u+j]=observation[j]; }
}

@compute @workgroup_size(256)
fn droop_barrier(@builtin(global_invocation_id) gid: vec3<u32>) {
    var c=init(gid.x,0u);
    var observation=vec4<u32>(0u);
    var bad=vec4<u32>(0u);
    for(var cycle=0u;cycle<p.n;cycle++) {
        for(var j=0u;j<p.burst;j++) { c=iteration(c); }
        workgroupBarrier();
        var want=c.u;
        for(var j=0u;j<p.reads;j++) {
            want=expected(want);
        }
        observation=hash4(observation ^ want);
        workgroupBarrier();
    }
    let base=gid.x*p.stride;
    write_chain(base,c,bad);
    for(var j=0u;j<4u;j++) { output[base+12u+j]=observation[j]; }
}

@compute @workgroup_size(256)
fn droop_fma(@builtin(global_invocation_id) gid: vec3<u32>) {
    var c=init(gid.x,0u);
    var observation=vec4<u32>(0u);
    var bad=vec4<u32>(0u);
    for(var cycle=0u;cycle<p.n;cycle++) {
        for(var j=0u;j<p.burst;j++) { c=iteration(c); }
        workgroupBarrier();
        var want=c.u;
        var got=c.u;
        for(var j=0u;j<p.reads;j++) {
            want=expected(want);
            got=actual(got);
            bad|=got^want;
        }
        observation=hash4(observation ^ want);
        if cycle==p.inject_cycle && gid.x==0u { got.x ^= 1u; }
        let difference=got^want;
        bad|=difference;
        c.u^=difference;
        workgroupBarrier();
    }
    let base=gid.x*p.stride;
    write_chain(base,c,bad);
    for(var j=0u;j<4u;j++) { output[base+12u+j]=observation[j]; }
}

@compute @workgroup_size(256)
fn compare(@builtin(global_invocation_id) gid: vec3<u32>) {
    for(var j=0u;j<p.stride;j++) {
        let i=gid.x*p.stride+j;
        let flag=j%p.flag_period>=p.flag_start && j%p.flag_period<p.flag_start+4u;
        var want=reference[i];
        var got=output[i];
        if flag { got|=want; want=0u; }
        if want!=got {
            let slot=atomicAdd(&found.count,1u);
            let diff = want ^ got;
            if countOneBits(diff) == 1u { atomicAdd(&found.single, 1u); }
            var remaining = diff;
            while remaining != 0u {
                let bit = firstTrailingBit(remaining);
                atomicAdd(&found.bits[bit], 1u);
                remaining &= remaining - 1u;
            }
            atomicMin(&found.min_lo, i);
            atomicMax(&found.max_lo, i);
            atomicMin(&found.min_hi, 0u);
            atomicMax(&found.max_hi, 0u);
            if slot<16u {
                found.first[slot*3u]=i;
                found.first[slot*3u+1u]=want;
                found.first[slot*3u+2u]=got;
            }
        }
    }
}
