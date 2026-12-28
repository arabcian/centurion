//! Why a setting was not written as asked: one code per reason, with the numbers a person needs to see.
//! The helper sends codes and values; the sentences are made by the GUI (gui/src/tunerefusal.h).
//! `error` keeps the English text for the log and for older readers.

use serde_json::{json, Map, Value};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Code {
    /// Outside the limits; `limit` has them.
    OutOfRange,
    /// Not in the list of this kernel; `options` has the list.
    NotOffered,
    /// Not a number, not on/off, or a spelling that a high-risk setting does not get corrected.
    Malformed,
    /// A number between two steps, on a high-risk setting; `near` has the neighbours.
    OffStep,
    /// Written; the kernel rounded it.
    Rounded,
    /// Written; the kernel reserved less than asked for (huge pages).
    AllocatedLess,
    /// Works only once another setting has a certain value; `needs` names it.
    NeedsFirst,
    /// Contradicts its partner; `by` names it.
    Conflict,
    /// Written, and something else stood there on reading back.
    NotKept,
    /// Another setting or lock decides over it; `by` names it.
    HeldBySystem,
    Busy,
    /// The kernel or driver said no; `errno` has its answer.
    Refused,
    /// Beyond Centurion's own safety limit.
    SafetyLimit,
    /// High risk and not confirmed on this computer yet.
    NeedsConfirm,
    TrialExpired,
    /// Was being tried when the computer went down.
    Suspect,
    RestoreFailed,
    NotHere,
    UnknownKey,
    /// Held, and went back with the one in `by`: its partner, or another setting of the same trial.
    RevertedWith,
}

impl Code {
    pub const ALL: &'static [Code] = &[
        Code::OutOfRange, Code::NotOffered, Code::Malformed, Code::OffStep, Code::Rounded, Code::AllocatedLess, Code::NeedsFirst,
        Code::Conflict, Code::NotKept, Code::HeldBySystem, Code::Busy, Code::Refused, Code::SafetyLimit, Code::NeedsConfirm,
        Code::TrialExpired, Code::Suspect, Code::RestoreFailed, Code::NotHere, Code::UnknownKey,
        Code::RevertedWith,
    ];

    pub fn as_str(self) -> &'static str {
        match self {
            Code::OutOfRange => "out_of_range",
            Code::NotOffered => "not_offered",
            Code::Malformed => "malformed",
            Code::OffStep => "off_step",
            Code::Rounded => "rounded",
            Code::AllocatedLess => "allocated_less",
            Code::NeedsFirst => "needs_first",
            Code::Conflict => "conflict",
            Code::NotKept => "not_kept",
            Code::HeldBySystem => "held_by_system",
            Code::Busy => "busy",
            Code::Refused => "refused",
            Code::SafetyLimit => "safety_limit",
            Code::NeedsConfirm => "needs_confirm",
            Code::TrialExpired => "trial_expired",
            Code::Suspect => "suspect",
            Code::RestoreFailed => "restore_failed",
            Code::NotHere => "not_here",
            Code::UnknownKey => "unknown_key",
            Code::RevertedWith => "reverted_with",
        }
    }

    /// The value was written and stands: information, not a failure.
    pub fn stands(self) -> bool { matches!(self, Code::Rounded | Code::AllocatedLess) }

    /// Left out on purpose, nothing was tried: counted as skipped, not as refused.
    pub fn skipped(self) -> bool {
        matches!(self, Code::NeedsFirst | Code::HeldBySystem | Code::NeedsConfirm | Code::Suspect | Code::NotHere)
    }

    /// What the kernel's answer to a write means.
    pub fn of_errno(errno: i32) -> Code {
        match errno {
            libc::EBUSY | libc::EAGAIN => Code::Busy,
            libc::ENOENT | libc::ENODEV | libc::ENXIO => Code::NotHere,
            _ => Code::Refused,
        }
    }
}

/// One setting's outcome, boxed: it travels as the error of functions that nearly always succeed.
#[derive(Clone, Debug, PartialEq)]
pub struct Refusal(Box<Reason>);

impl std::ops::Deref for Refusal { type Target = Reason; fn deref(&self) -> &Reason { &self.0 } }
impl std::ops::DerefMut for Refusal { fn deref_mut(&mut self) -> &mut Reason { &mut self.0 } }

/// Fields that say nothing are left out of the reply.
#[derive(Clone, Debug, PartialEq)]
pub struct Reason {
    pub code: Code,
    /// English, for the log.
    pub error: String,
    pub tried: Option<String>,
    pub now: Option<String>,
    pub old: Option<String>,
    pub limit: Option<(Option<i64>, Option<i64>)>,
    pub options: Vec<String>,
    /// "kernel", "driver", "centurion", or the key of the setting that is in the way.
    pub by: Option<String>,
    /// The setting that has to come first, and its value (None: any but "none").
    pub needs: Option<(String, Option<String>)>,
    /// Valid values next to the one asked for.
    pub near: Vec<String>,
    pub errno: Option<i32>,
}

impl Refusal {
    pub fn new(code: Code, error: impl Into<String>) -> Refusal {
        Refusal(Box::new(Reason {
            code, error: error.into(), tried: None, now: None, old: None, limit: None, options: Vec::new(), by: None, needs: None, near: Vec::new(), errno: None,
        }))
    }

    /// The answer of the kernel to a write.
    pub fn os(errno: i32, error: impl Into<String>) -> Refusal {
        let mut r = Refusal::new(Code::of_errno(errno), error);
        r.errno = Some(errno);
        r
    }

    pub fn tried(mut self, v: impl Into<String>) -> Refusal { self.tried = Some(v.into()); self }
    pub fn now(mut self, v: Option<String>) -> Refusal { self.now = v; self }
    pub fn old(mut self, v: Option<String>) -> Refusal { self.old = v; self }
    pub fn by(mut self, v: impl Into<String>) -> Refusal { self.by = Some(v.into()); self }
    pub fn near(mut self, v: Vec<String>) -> Refusal { self.near = v; self }
    pub fn needs(mut self, key: &str, value: Option<&str>) -> Refusal { self.needs = Some((key.to_owned(), value.map(str::to_owned))); self }
    pub fn offers(mut self, v: Vec<String>) -> Refusal { self.options = v; self }
    pub fn limit(mut self, min: Option<i64>, max: Option<i64>) -> Refusal { self.limit = Some((min, max)); self }

    /// The row of a reply.
    pub fn to_row(&self, key: &str) -> Value {
        let mut row = Map::new();
        row.insert("key".into(), json!(key));
        row.insert("ok".into(), json!(self.code.stands()));
        row.insert("code".into(), json!(self.code.as_str()));
        let mut put = |name: &str, v: Option<Value>| if let Some(v) = v { row.insert(name.into(), v); };
        put("tried", self.tried.as_ref().map(|v| json!(v)));
        put("now", self.now.as_ref().map(|v| json!(v)));
        put("old", self.old.as_ref().map(|v| json!(v)));
        put("limit", self.limit.map(|(min, max)| json!({"min": min, "max": max})));
        put("options", (!self.options.is_empty()).then(|| json!(self.options)));
        put("by", self.by.as_ref().map(|v| json!(v)));
        put("needs", self.needs.as_ref().map(|(k, v)| needs_json(k, v.as_deref())));
        put("near", (!self.near.is_empty()).then(|| json!(self.near)));
        put("errno", self.errno.map(|v| json!(v)));
        // A value that stands is no error to an older reader.
        put("error", (!self.code.stands()).then(|| json!(self.error)));
        Value::Object(row)
    }
}

/// A text that says no and nothing more.
impl From<String> for Refusal { fn from(error: String) -> Refusal { Refusal::new(Code::Refused, error) } }
impl From<&str> for Refusal { fn from(error: &str) -> Refusal { Refusal::new(Code::Refused, error) } }
impl From<Refusal> for String { fn from(r: Refusal) -> String { r.0.error } }

pub fn needs_json(key: &str, value: Option<&str>) -> Value {
    match value { Some(v) => json!({"key": key, "value": v}), None => json!({"key": key}) }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn codes_are_distinct_words() {
        let words: std::collections::BTreeSet<_> = Code::ALL.iter().map(|c| c.as_str()).collect();
        assert_eq!(words.len(), Code::ALL.len());
        assert!(words.iter().all(|w| w.bytes().all(|b| b.is_ascii_lowercase() || b == b'_')));
    }

    #[test]
    fn a_row_carries_what_is_known_and_nothing_else() {
        let row = Refusal::new(Code::OutOfRange, "1000 outside [6666, 100000]").tried("1000").now(Some("6666".into()))
            .limit(Some(6666), None).by("kernel").to_row("net.netdev_budget_usecs");
        assert_eq!(row, json!({"key": "net.netdev_budget_usecs", "ok": false, "code": "out_of_range", "tried": "1000", "now": "6666",
                               "limit": {"min": 6666, "max": null}, "by": "kernel", "error": "1000 outside [6666, 100000]"}));
    }

    #[test]
    fn a_rounded_value_is_a_success() {
        let row = Refusal::new(Code::Rounded, "rounded").tried("100000").now(Some("131072".into())).to_row("fs.pipe_max_size");
        assert_eq!(row, json!({"key": "fs.pipe_max_size", "ok": true, "code": "rounded", "tried": "100000", "now": "131072"}));
    }

    #[test]
    fn the_answer_of_the_kernel_decides_the_code() {
        assert_eq!(Refusal::os(libc::EBUSY, "").code, Code::Busy);
        assert_eq!(Refusal::os(libc::EINVAL, "").code, Code::Refused);
        assert_eq!(Refusal::os(libc::ENODEV, "").to_row("k")["errno"], libc::ENODEV);
    }
}
