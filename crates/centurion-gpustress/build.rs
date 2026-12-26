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
