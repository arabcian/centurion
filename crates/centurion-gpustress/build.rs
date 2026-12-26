// Compiles shaders/*.wgsl to SPIR-V into OUT_DIR (embedded with include_bytes!), so building needs no
// external shader compiler and the WGSL source is what ships.
use std::{env, fs, path::Path};

fn main() {
    let out = env::var("OUT_DIR").unwrap();
    println!("cargo:rerun-if-changed=shaders");
    for e in fs::read_dir("shaders").unwrap().flatten() {
        let path = e.path();
        if path.extension().map_or(true, |x| x != "wgsl") { continue; }
        let src = fs::read_to_string(&path).unwrap();
        let module = naga::front::wgsl::parse_str(&src).unwrap_or_else(|err| panic!("{}: {}", path.display(), err.emit_to_string(&src)));
        let info = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::PUSH_CONSTANT)
            .validate(&module).unwrap_or_else(|err| panic!("{}: {err:?}", path.display()));
        let mut words = naga::back::spv::write_vec(&module, &info, &naga::back::spv::Options::default(), None).unwrap();
        relax_atomics(&mut words);
        if path.file_stem().is_some_and(|s| s == "coverage") { implicit_workgroup_layout(&mut words); }
        let bytes: Vec<u8> = words.iter().flat_map(|w| w.to_le_bytes()).collect();
        fs::write(Path::new(&out).join(path.file_stem().unwrap()).with_extension("spv"), bytes).unwrap();
    }
}

/// naga 22 writes `atomicAdd` with the memory semantics UniformMemory (0x40) and no ordering bit, which Vulkan
/// forbids (VUID-StandaloneSpirv-MemorySemantics-10871: a storage class needs Acquire / Release). WGSL atomics are relaxed, so
/// the operand of each supported relaxed integer atomic becomes a new constant 0. Nothing else uses it, and other constants stay.
/// Any other semantics stops the build: a later naga may write something this would break.
fn relax_atomics(words: &mut Vec<u32>) {
    const OP_TYPE_INT: u32 = 21;
    const OP_CONSTANT: u32 = 43;
    const OP_FUNCTION: u32 = 54;
    const OP_ATOMIC_IADD: u32 = 234;
    const OP_ATOMIC_UMIN: u32 = 237;
    const OP_ATOMIC_UMAX: u32 = 239;
    let zero = words[3];  // the header's bound: the first free id
    let (mut uint, mut functions, mut constants) = (None, None, std::collections::HashMap::new());
    let mut i = 5;
    while i < words.len() {
        let (op, len) = (words[i] & 0xffff, (words[i] >> 16) as usize);
        match op {
            OP_TYPE_INT if words[i + 2] == 32 && words[i + 3] == 0 => uint = Some(words[i + 1]),
            OP_CONSTANT if len == 4 => { constants.insert(words[i + 2], words[i + 3]); }
            OP_FUNCTION if functions.is_none() => functions = Some(i),
            OP_ATOMIC_IADD | OP_ATOMIC_UMIN | OP_ATOMIC_UMAX => {  // type, result, pointer, scope, semantics, value
                assert_eq!(constants.get(&words[i + 5]), Some(&0x40), "atomic has other memory semantics than naga 22 gave it");
                words[i + 5] = zero;
            }
            _ => {}
        }
        i += len;
    }
    let (uint, at) = (uint.expect("a u32 type"), functions.expect("a function"));
    words.splice(at..at, [4 << 16 | OP_CONSTANT, uint, zero, 0]);
    words[3] += 1;
}

// Naga 22 decorates even an ordinary private Workgroup array with ArrayStride.
// Vulkan requires implicit workgroup layout unless the explicit-layout feature
// is enabled. Only the dedicated, direct workgroup-only array in coverage.wgsl
// is eligible; storage/push-constant arrays and all memory barriers stay intact.
fn implicit_workgroup_layout(words: &mut Vec<u32>) {
    let mut at=5;
    let mut instructions=Vec::new();
    while at<words.len() {
        let len=(words[at]>>16) as usize;
        assert!(len>0 && at+len<=words.len());
        instructions.push(words[at..at+len].to_vec());
        at+=len;
    }
    let op=|w:&[u32]|w[0]&0xffff;
    let arrays:Vec<u32>=instructions.iter().filter(|w|op(w)==28).map(|w|w[1]).collect();
    let workgroup:Vec<u32>=instructions.iter().filter(|w|op(w)==32 && w[2]==4 && arrays.contains(&w[3])).map(|w|w[3]).collect();
    assert_eq!(workgroup.len(),1,"unexpected coverage workgroup layout");
    let ty=workgroup[0];
    for w in &instructions {
        match op(w) {
            32 if w[3]==ty => assert_eq!(w[2],4,"workgroup array used in another storage class"),
            30 => assert!(!w[2..].contains(&ty),"workgroup array is also a struct member"),
            28|29 => assert_ne!(w[2],ty,"nested workgroup array"),
            _=>{}
        }
    }
    let mut removed=0;
    instructions.retain(|w|{
        if op(w)==71 && w.get(1)==Some(&ty) && w.get(2)==Some(&6) {
            assert_eq!(w.as_slice(),&[(4<<16)|71,ty,6,4]);
            removed+=1;
            false
        } else {true}
    });
    assert_eq!(removed,1,"unexpected Naga ArrayStride behaviour");
    words.truncate(5);
    words.extend(instructions.into_iter().flatten());
}
