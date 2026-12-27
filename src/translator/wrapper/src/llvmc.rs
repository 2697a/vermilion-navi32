// SPDX-License-Identifier: LGPL-3.0-or-later
//! Minimal runtime dlopen binding to libLLVM's C API for optional function-constant folding (`reduce.rs`).
//! Looks for `libLLVM.dylib` next to this library, then MacPorts LLVM 21, then default search paths.
//! When unavailable or blocked by an app sandbox, returns `None` and the translator falls back cleanly.

use std::ffi::{c_char, c_void, CStr, CString};
use std::sync::OnceLock;

extern "C" {
    fn dlopen(path: *const c_char, mode: i32) -> *mut c_void;
    fn dlsym(handle: *mut c_void, symbol: *const c_char) -> *mut c_void;
    fn dladdr(addr: *const c_void, info: *mut DlInfo) -> i32;
}

const RTLD_NOW: i32 = 2;
const RTLD_LOCAL: i32 = 4;

#[repr(C)]
struct DlInfo {
    fname: *const c_char,
    fbase: *mut c_void,
    sname: *const c_char,
    saddr: *mut c_void,
}

pub(crate) type P = *mut c_void;

fn own_dir() -> Option<String> {
    let mut info = DlInfo {
        fname: std::ptr::null(),
        fbase: std::ptr::null_mut(),
        sname: std::ptr::null(),
        saddr: std::ptr::null_mut(),
    };
    if unsafe { dladdr(own_dir as *const c_void, &mut info) } == 0 || info.fname.is_null() {
        return None;
    }
    let path = unsafe { CStr::from_ptr(info.fname) }.to_string_lossy().into_owned();
    std::path::Path::new(&path)
        .parent()
        .map(|p| p.to_string_lossy().into_owned())
}

fn open_llvm() -> Option<P> {
    let mut candidates = Vec::new();
    if let Some(p) = std::env::var_os("NVMTL_LIBLLVM") {
        if let Ok(s) = p.into_string() {
            candidates.push(s);
        }
    }
    if let Some(dir) = own_dir() {
        candidates.push(format!("{dir}/air-runtime/libLLVM.dylib"));
        candidates.push(format!("{dir}/libLLVM.dylib"));
    }
    candidates.push("/opt/local/libexec/llvm-21/lib/libLLVM.dylib".to_string());
    candidates.push("/opt/homebrew/opt/llvm/lib/libLLVM.dylib".to_string());
    candidates.push("/usr/local/opt/llvm/lib/libLLVM.dylib".to_string());
    candidates.push("libLLVM.dylib".to_string());
    for c in candidates {
        let Ok(c) = CString::new(c) else { continue };
        let h = unsafe { dlopen(c.as_ptr(), RTLD_NOW | RTLD_LOCAL) };
        if !h.is_null() {
            return Some(h);
        }
    }
    None
}

macro_rules! sym {
    ($h:expr, $name:literal) => {{
        let p = unsafe { dlsym($h, concat!($name, "\0").as_ptr() as *const c_char) };
        if p.is_null() {
            return None;
        }
        unsafe { std::mem::transmute(p) }
    }};
}

pub struct Llvm {
    context_create: extern "C" fn() -> P,
    context_dispose: extern "C" fn(P),
    membuf_copy: extern "C" fn(*const c_char, usize, *const c_char) -> P,
    parse_ir: extern "C" fn(P, P, *mut P, *mut *mut c_char) -> i32,
    print_module: extern "C" fn(P) -> *mut c_char,
    dispose_message: extern "C" fn(*mut c_char),
    dispose_module: extern "C" fn(P),
    pb_options_create: extern "C" fn() -> P,
    pb_options_dispose: extern "C" fn(P),
    run_passes: extern "C" fn(P, *const c_char, P, P) -> P,
}

unsafe impl Send for Llvm {}
unsafe impl Sync for Llvm {}

impl Llvm {
    fn load() -> Option<Llvm> {
        let h = open_llvm()?;
        Some(Llvm {
            context_create: sym!(h, "LLVMContextCreate"),
            context_dispose: sym!(h, "LLVMContextDispose"),
            membuf_copy: sym!(h, "LLVMCreateMemoryBufferWithMemoryRangeCopy"),
            parse_ir: sym!(h, "LLVMParseIRInContext"),
            print_module: sym!(h, "LLVMPrintModuleToString"),
            dispose_message: sym!(h, "LLVMDisposeMessage"),
            dispose_module: sym!(h, "LLVMDisposeModule"),
            pb_options_create: sym!(h, "LLVMCreatePassBuilderOptions"),
            pb_options_dispose: sym!(h, "LLVMDisposePassBuilderOptions"),
            run_passes: sym!(h, "LLVMRunPasses"),
        })
    }

    fn message(&self, m: *mut c_char) -> String {
        if m.is_null() {
            return String::new();
        }
        let s = unsafe { CStr::from_ptr(m) }.to_string_lossy().into_owned();
        (self.dispose_message)(m);
        s
    }
}

pub fn llvm() -> Option<&'static Llvm> {
    static L: OnceLock<Option<Llvm>> = OnceLock::new();
    L.get_or_init(Llvm::load).as_ref()
}

pub struct Ctx<'a> {
    l: &'a Llvm,
    ctx: P,
    modules: Vec<P>,
}

impl<'a> Ctx<'a> {
    pub fn new(l: &'a Llvm) -> Ctx<'a> {
        Ctx { l, ctx: (l.context_create)(), modules: Vec::new() }
    }

    pub fn parse_text(&mut self, text: &str, name: &str) -> Result<P, String> {
        let n = CString::new(name).unwrap_or_default();
        let mut owned = text.as_bytes().to_vec();
        owned.push(0);
        let buf = (self.l.membuf_copy)(owned.as_ptr() as *const c_char, owned.len() - 1, n.as_ptr());
        if buf.is_null() {
            return Err("cannot make an LLVM memory buffer".into());
        }
        let mut m: P = std::ptr::null_mut();
        let mut msg: *mut c_char = std::ptr::null_mut();
        let failed = (self.l.parse_ir)(self.ctx, buf, &mut m, &mut msg);
        let msg = self.l.message(msg);
        if failed != 0 || m.is_null() {
            return Err(format!("LLVM cannot parse the text of {name}: {}", msg.lines().next().unwrap_or("")));
        }
        self.modules.push(m);
        Ok(m)
    }

    pub fn print(&self, m: P) -> String {
        self.l.message((self.l.print_module)(m))
    }

    pub fn run_passes(&self, m: P, passes: &str) -> Result<(), String> {
        let p = CString::new(passes).map_err(|_| "a pipeline with a NUL")?;
        let o = (self.l.pb_options_create)();
        let err = (self.l.run_passes)(m, p.as_ptr(), std::ptr::null_mut(), o);
        (self.l.pb_options_dispose)(o);
        if err.is_null() {
            Ok(())
        } else {
            Err(format!("LLVM pipeline {passes} failed"))
        }
    }
}

impl Drop for Ctx<'_> {
    fn drop(&mut self) {
        for m in self.modules.drain(..) {
            (self.l.dispose_module)(m);
        }
        (self.l.context_dispose)(self.ctx);
    }
}
