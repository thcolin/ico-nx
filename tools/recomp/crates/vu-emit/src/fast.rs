//! The default emission: same bundles, same order and same control flow as
//! the reference one in emit.rs, with the VU registers in local variables,
//! the operations of recomp_vu1.h, and two analyses over the whole program.
//!
//! * Flag liveness (backward). An FMAC only computes the MAC and status
//!   bits something reads before the next FMAC overwrites them. Every exit
//!   reads them all, so the state left to the next program is exact, with
//!   one exception: the sticky ZSUO bits of status (0x3C0) would need the
//!   flags of every FMAC, and no program reads them. An fsand that does is
//!   an error here.
//! * Clean lanes (forward). A lane is clean when its exponent cannot be 255,
//!   which holds for every FMAC result. Only the others need rc_vf_cap
//!   before arithmetic. Nothing is assumed at a dispatch point.

use std::collections::BTreeSet;
use std::fmt::Write as _;

use anyhow::{bail, Result};
use vu_decode::{
    branch_target,
    lower::LowerOp,
    upper::{FmacOp, Rhs, UpperOp},
    Bundle, LowerSlot,
};

use crate::analyze::{lower_info, upper_info, Analysis, DivKind};
use crate::emit::{comp_idx, fixed_shift, single_lane, Ctl};

/// Flag sets: the ZSUO bits of status in the low nibble, the four nibbles
/// of MAC in the high one, both in the order Z 1, S 2, U 4, O 8.
const STATUS: u8 = 0x0F;
const ALL_FLAGS: u8 = 0xFF;
const STICKY_ZSUO: u16 = 0x3C0;

const ACC: usize = 32;

fn is_clean(bits: u32) -> bool {
    bits & 0x7F80_0000 != 0x7F80_0000
}

/// What is proven on entry to a bundle.
#[derive(Clone, PartialEq)]
struct Known {
    /// Clean lanes of each vf, then acc (dest mask order, x = 8).
    lanes: [u8; 33],
    q: bool,
    pending_q: bool,
    q_pending: Option<bool>,
    i: Option<u32>,
    /// The bits that can be set in each vi.
    vi_bits: [u16; 16],
}

impl Known {
    fn nothing() -> Known {
        let mut lanes = [0; 33];
        lanes[0] = 0xF;
        Known { lanes, q: false, pending_q: false, q_pending: None, i: None, vi_bits: [0xFFFF; 16] }
    }

    fn meet(&mut self, o: &Known) {
        for (a, b) in self.lanes.iter_mut().zip(o.lanes) {
            *a &= b;
        }
        for (a, b) in self.vi_bits.iter_mut().zip(o.vi_bits) {
            *a |= b;
        }
        self.q &= o.q;
        self.pending_q &= o.pending_q;
        if self.q_pending != o.q_pending {
            self.q_pending = None;
        }
        if self.i != o.i {
            self.i = None;
        }
    }

    fn set(&mut self, reg: usize, mask: u8, clean: u8) {
        if reg != 0 {
            self.lanes[reg] = (self.lanes[reg] & !mask) | (clean & mask);
        }
    }

    fn commit_q(&mut self) {
        self.q = match self.q_pending {
            Some(true) => self.pending_q,
            Some(false) => self.q,
            None => self.q && self.pending_q,
        };
        self.q_pending = Some(false);
    }

    fn rhs(&self, rhs: Rhs) -> u8 {
        let all = |c: bool| if c { 0xF } else { 0 };
        match rhs {
            Rhs::Ft(ft) => self.lanes[ft.0 as usize],
            Rhs::Bc(ft, c) => all(self.lanes[ft.0 as usize] & (8 >> comp_idx(c)) != 0),
            Rhs::Q => all(self.q),
            Rhs::I => all(self.i.is_some_and(is_clean)),
        }
    }
}

pub struct Fast {
    /// Flags read after each bundle and before the next FMAC.
    live_flags: Vec<u8>,
    /// Whether a Q result is pending on entry to each bundle, and what holds
    /// once its Q commit and LOI have taken effect.
    known: Vec<(Option<bool>, Known)>,
    vf_used: BTreeSet<u8>,
    vf_written: BTreeSet<u8>,
    vi_used: BTreeSet<u8>,
    vi_written: BTreeSet<u8>,
}

/// The bundles that can follow bundle `i`, and whether the program can end
/// there.
fn successors(a: &Analysis, i: usize) -> (Vec<usize>, bool) {
    let mut next = Vec::new();
    let mut exit = false;
    let mut falls = true;
    if let Some(p) = i.checked_sub(1) {
        let prev = &a.bundles[p];
        if prev.flags.e {
            exit = true;
            falls = a.labels.contains(&a.bundles[i].offset)
                || a.dispatch.contains(&a.bundles[i].offset);
        } else if let LowerSlot::Inst(op) = prev.lower {
            use LowerOp::*;
            match op {
                B { imm11 } | Bal { imm11, .. } => {
                    next.push(branch_target(prev.offset, imm11) as usize / 8);
                    falls = false;
                }
                Jr { .. } | Jalr { .. } => {
                    next.extend(a.dispatch.iter().map(|&d| d as usize / 8));
                    falls = false;
                }
                Ibeq { imm11, .. } | Ibne { imm11, .. } | Ibltz { imm11, .. }
                | Ibgtz { imm11, .. } | Iblez { imm11, .. } | Ibgez { imm11, .. } => {
                    next.push(branch_target(prev.offset, imm11) as usize / 8);
                }
                _ => {}
            }
        }
    }
    if falls {
        if i + 1 < a.bundles.len() {
            next.push(i + 1);
        } else {
            exit = true;
        }
    }
    (next, exit)
}

/// The Q commit and LOI that take effect before the bundle reads anything.
fn apply_top(a: &Analysis, i: usize, k: &mut Known) {
    if a.q_commit_sites.contains(&a.bundles[i].offset) {
        k.commit_q();
    }
    if let LowerSlot::Loi(bits) = a.bundles[i].lower {
        k.i = Some(bits);
    }
}

/// `k` from after `apply_top` to after the bundle.
fn apply_bundle(b: &Bundle, k: &mut Known) {
    let pre = k.clone();
    if let LowerSlot::Inst(op) = b.lower {
        use LowerOp::*;
        match op {
            Lq { dest, ft, .. } | Lqi { dest, ft, .. } | Mfir { dest, ft, .. } => {
                k.set(ft.0 as usize, dest.0, 0)
            }
            Move { dest, ft, fs } => k.set(ft.0 as usize, dest.0, pre.lanes[fs.0 as usize]),
            Mr32 { dest, ft, fs } => {
                let l = pre.lanes[fs.0 as usize];
                k.set(ft.0 as usize, dest.0, ((l << 1) | (l >> 3)) & 0xF);
            }
            Rget { dest, ft } => k.set(ft.0 as usize, dest.0, 0),
            _ => {}
        }
        let info = lower_info(b);
        if let Some(w) = info.writes_vi {
            k.vi_bits[w as usize] = match op {
                Iaddiu { is, imm15, .. } if is.0 == 0 => imm15 as u16,
                Fmand { is, .. } if is.0 != 0 => pre.vi_bits[is.0 as usize],
                _ => 0xFFFF,
            };
        }
        match info.div {
            Some(DivKind::Waitq) => k.commit_q(),
            Some(_) => {
                k.commit_q();
                k.pending_q = true;
                k.q_pending = Some(true);
            }
            None => {}
        }
    }
    match b.upper {
        UpperOp::Fmac { op: FmacOp::Max | FmacOp::Mini, dest, fd, fs, rhs } => {
            k.set(fd.0 as usize, dest.0, pre.lanes[fs.0 as usize] & pre.rhs(rhs))
        }
        UpperOp::Fmac { dest, fd, .. } => k.set(fd.0 as usize, dest.0, 0xF),
        UpperOp::FmacA { dest, .. } => k.set(ACC, dest.0, 0xF),
        UpperOp::Itof { dest, ft, .. } => k.set(ft.0 as usize, dest.0, 0xF),
        UpperOp::Ftoi { dest, ft, .. } => k.set(ft.0 as usize, dest.0, 0),
        UpperOp::Abs { dest, ft, fs } => {
            k.set(ft.0 as usize, dest.0, pre.lanes[fs.0 as usize])
        }
        _ => {}
    }
}

impl Fast {
    pub fn new(prog: &str, a: &Analysis) -> Result<Fast> {
        let n = a.bundles.len();
        let succ: Vec<_> = (0..n).map(|i| successors(a, i)).collect();

        // Clean lanes, forward. None: not reached yet.
        let mut entry: Vec<Option<Known>> = vec![None; n];
        for &d in &a.dispatch {
            entry[d as usize / 8] = Some(Known::nothing());
        }
        let mut changed = true;
        while changed {
            changed = false;
            for i in 0..n {
                let Some(mut k) = entry[i].clone() else { continue };
                apply_top(a, i, &mut k);
                apply_bundle(&a.bundles[i], &mut k);
                for &s in &succ[i].0 {
                    let merged = match &entry[s] {
                        None => k.clone(),
                        Some(old) => {
                            let mut m = old.clone();
                            m.meet(&k);
                            m
                        }
                    };
                    if entry[s].as_ref() != Some(&merged) {
                        entry[s] = Some(merged);
                        changed = true;
                    }
                }
            }
        }
        let known: Vec<(Option<bool>, Known)> = entry
            .into_iter()
            .enumerate()
            .map(|(i, k)| {
                let mut k = k.unwrap_or_else(Known::nothing);
                let pending = k.q_pending;
                apply_top(a, i, &mut k);
                (pending, k)
            })
            .collect();

        // Flags, backward. A snapshot counts as its reader's read, moved to
        // where the snapshot is taken; both come before the bundle's own
        // FMAC commits.
        let mut gen = vec![0u8; n];
        for (i, b) in a.bundles.iter().enumerate() {
            let read = match b.lower {
                LowerSlot::Inst(LowerOp::Fsand { imm12, .. }) => {
                    if imm12 & STICKY_ZSUO != 0 {
                        bail!("{prog}: fsand at {:#x} reads sticky ZSUO bits", b.offset);
                    }
                    imm12 as u8 & STATUS
                }
                LowerSlot::Inst(LowerOp::Fmand { is, .. }) => {
                    let mask = known[i].1.vi_bits[is.0 as usize];
                    (0..4).filter(|n| mask >> (4 * n) & 0xF != 0).fold(0, |m, n| m | 0x10 << n)
                }
                _ => continue,
            };
            let save = a
                .flag_save_sites
                .iter()
                .find(|(_, reads)| reads.iter().any(|r| r.0 == b.offset));
            gen[save.map_or(i, |(&off, _)| off as usize / 8)] |= read;
        }
        let kills: Vec<bool> = a.bundles.iter().map(|b| upper_info(b).sets_macstatus).collect();
        let mut live_in = vec![0u8; n];
        let mut live_flags = vec![0u8; n];
        changed = true;
        while changed {
            changed = false;
            for i in (0..n).rev() {
                let (next, exit) = &succ[i];
                let out = next
                    .iter()
                    .fold(if *exit { ALL_FLAGS } else { 0 }, |m, &s| m | live_in[s]);
                let inn = gen[i] | if kills[i] { 0 } else { out };
                changed |= out != live_flags[i] || inn != live_in[i];
                live_flags[i] = out;
                live_in[i] = inn;
            }
        }

        let mut f = Fast {
            live_flags,
            known,
            vf_used: BTreeSet::new(),
            vf_written: BTreeSet::new(),
            vi_used: BTreeSet::new(),
            vi_written: BTreeSet::new(),
        };
        for b in &a.bundles {
            let (u, l) = (upper_info(b), lower_info(b));
            f.vf_used.extend(u.reads_vf.iter().chain(&l.reads_vf));
            f.vf_written.extend(u.writes_vf.map(|w| w.0).into_iter().chain(l.writes_vf));
            f.vi_used.extend(&l.reads_vi);
            f.vi_used.extend(l.branch.iter().flat_map(|b| &b.0));
            f.vi_written.extend(l.writes_vi);
        }
        for s in [&mut f.vf_written, &mut f.vi_written, &mut f.vi_used, &mut f.vf_used] {
            s.remove(&0);
        }
        f.vf_used.extend(&f.vf_written);
        f.vi_used.extend(&f.vi_written);
        Ok(f)
    }

    /// Local variables, loaded from the state.
    pub fn load(&self) -> String {
        let mut o = String::new();
        let _ = writeln!(o, "    rc_vf f0 = rc_vf_vf00();\n    RC_VF_OPAQUE(f0);");
        for r in &self.vf_used {
            let _ = writeln!(o, "    rc_vf f{r} = rc_vf_load(&vu->vf[{r}]);");
        }
        for r in &self.vi_used {
            let _ = writeln!(o, "    uint32_t i{r} = vu->vi[{r}];");
        }
        let _ = writeln!(
            o,
            "    rc_vf acc = rc_vf_load(&vu->acc);\n    \
             float q = vu->q, pending_q = vu->pending_q;\n    \
             uint32_t q_pending = vu->q_pending, r = vu->r;\n    \
             rc_vf i = rc_vf_splat(vu->i);\n    \
             uint32_t status = vu->status, mac = vu->mac, clip = vu->clip;"
        );
        o
    }

    /// The macro every way out of the function uses.
    pub fn store(&self) -> String {
        let mut o = String::from("#define STORE_STATE() do { \\\n");
        for r in &self.vf_written {
            let _ = writeln!(o, "    rc_vf_store(&vu->vf[{r}], f{r}); \\");
        }
        for r in &self.vi_written {
            let _ = writeln!(o, "    vu->vi[{r}] = (uint16_t)i{r}; \\");
        }
        o.push_str(
            "    rc_vf_store(&vu->acc, acc); \\\n    \
             vu->q = q; vu->pending_q = pending_q; vu->q_pending = q_pending; \\\n    \
             vu->r = r; vu->i = rc_vf_lane(i, 0); \\\n    \
             vu->status = status; vu->mac = mac; vu->clip = clip; \\\n\
             } while (0)\n",
        );
        o
    }

    pub fn bundle(&self, prog: &str, a: &Analysis, i: usize) -> Result<(Vec<String>, Ctl)> {
        let b = &a.bundles[i];
        let off = b.offset;
        let (pending, k) = &self.known[i];
        let mut lines = Vec::new();
        for &(read_off, is_mac) in a.flag_save_sites.get(&off).into_iter().flatten() {
            lines.push(format!("fl_{read_off:04X} = {};", if is_mac { "mac" } else { "status" }));
        }
        if a.q_commit_sites.contains(&off) {
            lines.push(commit_q(*pending).into());
        }
        if let LowerSlot::Loi(bits) = b.lower {
            lines.push(format!("i = rc_vf_splat_bits(0x{bits:08X}u); RC_VF_OPAQUE(i);"));
        }
        for r in a.old_vi_sites.get(&(off + 8)).into_iter().flatten() {
            lines.push(format!("ov_{:04X}_{r} = {};", off + 8, vi(*r)));
        }
        let (calc, commit) = self.upper(prog, b, k, self.live_flags[i])?;
        let (lower, ctl) = self.lower(prog, a, b, k)?;
        lines.extend(calc);
        lines.extend(lower);
        lines.extend(commit);
        lines.retain(|l| !l.is_empty());
        Ok((lines, ctl))
    }

    fn upper(
        &self,
        prog: &str,
        b: &Bundle,
        k: &Known,
        live: u8,
    ) -> Result<(Vec<String>, Vec<String>)> {
        let off = b.offset;
        // Register `reg` for arithmetic on `need`.
        let operand = |reg: u8, need: u8| {
            if need & !k.lanes[reg as usize] == 0 {
                format!("f{reg}")
            } else {
                format!("rc_vf_cap(f{reg})")
            }
        };
        let raw_rhs = |rhs: Rhs| match rhs {
            Rhs::Ft(ft) => format!("f{}", ft.0),
            Rhs::Bc(ft, c) => format!("rc_vf_bc(f{}, {})", ft.0, comp_idx(c)),
            Rhs::Q => "rc_vf_splat(q)".into(),
            Rhs::I => "i".into(),
        };
        let write = |fd: u8, mask: u8, calc: String| {
            if fd == 0 || mask == 0 {
                (vec![], vec![])
            } else {
                (
                    vec![format!("const rc_vf ur = {calc};")],
                    vec![format!("f{fd} = {};", blend(&format!("f{fd}"), "ur", mask))],
                )
            }
        };
        let fmac = |op: FmacOp, mask: u8, fs: u8, rhs: Rhs, target: Option<String>| {
            let x = operand(fs, mask);
            let y = match rhs {
                Rhs::Ft(ft) => operand(ft.0, mask),
                Rhs::Bc(ft, c) => {
                    let lane = comp_idx(c);
                    format!("rc_vf_bc({}, {lane})", operand(ft.0, 8 >> lane))
                }
                _ if k.rhs(rhs) == 0 => format!("rc_vf_cap({})", raw_rhs(rhs)),
                _ => raw_rhs(rhs),
            };
            let acc = if mask & !k.lanes[ACC] == 0 { "acc" } else { "rc_vf_cap(acc)" };
            let v = match op {
                FmacOp::Add => format!("rc_vf_add({x}, {y})"),
                FmacOp::Sub => format!("rc_vf_sub({x}, {y})"),
                FmacOp::Mul => format!("rc_vf_mul({x}, {y})"),
                // x * 1.0f is x, and the add flushes a denormal x itself.
                FmacOp::Madd if matches!(rhs, Rhs::Bc(ft, c) if ft.0 == 0 && comp_idx(c) == 3) => {
                    format!("rc_vf_add({acc}, {x})")
                }
                FmacOp::Madd => format!("rc_vf_add({acc}, rc_vf_mul({x}, {y}))"),
                _ => bail!("{prog}: upper {op:?} at {off:#x} not in the measured census"),
            };
            if target.is_none() && live == 0 {
                return Ok((vec![], vec![]));
            }
            let calc = vec![
                format!("const rc_vf uv = {v};"),
                if target.is_some() { "const rc_vf ur = rc_vf_cap(uv);" } else { "" }.to_string(),
            ];
            let mut commit = Vec::new();
            let (status, mac) = (live & STATUS, live >> 4);
            if mac != 0 {
                commit.push(format!("mac = rc_vf_mac(uv, 0x{mask:X}, 0x{:X});", mac | status));
            }
            if status != 0 {
                let from = if mac != 0 {
                    "mac".into()
                } else {
                    format!("rc_vf_mac(uv, 0x{mask:X}, 0x{status:X})")
                };
                commit.push(format!("status = rc_vf_status(status, {from});"));
            }
            if let Some(t) = target {
                commit.push(format!("{t} = {};", blend(&t, "ur", mask)));
            }
            Ok((calc, commit))
        };
        Ok(match b.upper {
            UpperOp::Nop => (vec![], vec![]),
            UpperOp::Fmac { op: op @ (FmacOp::Max | FmacOp::Mini), dest, fd, fs, rhs } => {
                // Against a value that is not negative, comparing the raw
                // words as signed integers is already the VU's order.
                let positive = match rhs {
                    Rhs::Bc(ft, _) | Rhs::Ft(ft) => ft.0 == 0,
                    Rhs::I => k.i.is_some_and(|v| v >> 31 == 0),
                    Rhs::Q => false,
                };
                let name = match (op, positive) {
                    (FmacOp::Max, true) => "rc_vf_smax",
                    (FmacOp::Max, false) => "rc_vf_max",
                    (_, true) => "rc_vf_smin",
                    (_, false) => "rc_vf_min",
                };
                write(fd.0, dest.0, format!("{name}(f{}, {})", fs.0, raw_rhs(rhs)))
            }
            UpperOp::Fmac { op, dest, fd, fs, rhs } => {
                let target = (fd.0 != 0).then(|| format!("f{}", fd.0));
                fmac(op, dest.0, fs.0, rhs, target)?
            }
            UpperOp::FmacA { op, dest, fs, rhs } => {
                fmac(op, dest.0, fs.0, rhs, Some("acc".into()))?
            }
            UpperOp::Ftoi { fixed, dest, ft, fs } => write(
                ft.0,
                dest.0,
                format!("rc_vf_ftoi({}, {})", operand(fs.0, dest.0), fixed_shift(fixed)),
            ),
            UpperOp::Itof { fixed, dest, ft, fs } => {
                write(ft.0, dest.0, format!("rc_vf_itof(f{}, {})", fs.0, fixed_shift(fixed)))
            }
            UpperOp::Abs { dest, ft, fs } => {
                write(ft.0, dest.0, format!("rc_vf_abs(f{})", fs.0))
            }
            UpperOp::Clip { fs, ft } => (
                vec![format!(
                    "const uint32_t uc = rc_vf_clip(clip, {}, rc_vf_abs(rc_vf_bc({}, 3)));",
                    operand(fs.0, 0xE),
                    operand(ft.0, 0x1)
                )],
                vec!["clip = uc;".into()],
            ),
            UpperOp::Opmula { .. } | UpperOp::Opmsub { .. } | UpperOp::Invalid { .. } => {
                bail!("{prog}: upper {:?} at {off:#x} not in the measured census", b.upper)
            }
        })
    }

    fn lower(&self, prog: &str, a: &Analysis, b: &Bundle, k: &Known) -> Result<(Vec<String>, Ctl)> {
        let off = b.offset;
        let LowerSlot::Inst(op) = b.lower else { return Ok((vec![], Ctl::None)) };
        let old = |reg: u8| {
            if a.old_vi_sites.get(&off).is_some_and(|v| v.contains(&reg)) {
                format!("ov_{off:04X}_{reg}")
            } else {
                vi(reg)
            }
        };
        let flag = |reg: &str| {
            if a.flag_read_sites.contains_key(&off) {
                format!("fl_{off:04X}")
            } else {
                reg.to_string()
            }
        };
        let write = |ft: u8, mask: u8, v: String| {
            if ft == 0 || mask == 0 {
                String::new()
            } else {
                format!("f{ft} = {};", blend(&format!("f{ft}"), &v, mask))
            }
        };
        // Scalar divider input.
        let lane = |reg: u8, lane: u8| {
            if k.lanes[reg as usize] & (8 >> lane) != 0 {
                format!("rc_vf_lane(f{reg}, {lane})")
            } else {
                format!("rc_vf_lane(rc_vf_cap(f{reg}), {lane})")
            }
        };
        let branch = |imm11: i16| Ctl::Cond { target: branch_target(off, imm11) };
        use LowerOp::*;
        let lines = match op {
            Nop => vec![],
            Move { dest, ft, fs } => vec![write(ft.0, dest.0, format!("f{}", fs.0))],
            Mr32 { dest, ft, fs } => {
                vec![write(ft.0, dest.0, format!("rc_vf_rotate(f{})", fs.0))]
            }
            Lq { dest, ft, is, imm11 } => {
                vec![write(ft.0, dest.0, format!("rc_vf_lq(vu, {})", address(is.0, imm11)))]
            }
            Lqi { dest, ft, is } => vec![
                write(ft.0, dest.0, format!("rc_vf_lq(vu, {})", vi(is.0))),
                set_vi(is.0, format!("{} + 1u", vi(is.0))),
            ],
            Sq { dest, fs, it, imm11 } => vec![format!(
                "rc_vf_sq(vu, f{}, 0x{:X}, {});",
                fs.0,
                dest.0,
                address(it.0, imm11)
            )],
            Sqi { dest, fs, it } => vec![
                format!("rc_vf_sq(vu, f{}, 0x{:X}, {});", fs.0, dest.0, vi(it.0)),
                set_vi(it.0, format!("{} + 1u", vi(it.0))),
            ],
            Sqd { dest, fs, it } => vec![
                set_vi(it.0, format!("{} - 1u", vi(it.0))),
                format!("rc_vf_sq(vu, f{}, 0x{:X}, {});", fs.0, dest.0, vi(it.0)),
            ],
            Ilwr { dest, it, is } => vec![set_vi(
                it.0,
                format!("rc_vu1_ilw(vu, {}, {})", vi(is.0), single_lane(prog, off, dest)?),
            )],
            Iswr { dest, it, is } => {
                vec![format!("rc_vu1_isw(vu, {}, 0x{:X}, {});", vi(is.0), dest.0, vi(it.0))]
            }
            Isw { dest, it, is, imm11 } => vec![format!(
                "rc_vu1_isw(vu, {}, 0x{:X}, {});",
                address(is.0, imm11),
                dest.0,
                vi(it.0)
            )],
            Iadd { id, is, it } => vec![set_vi(id.0, format!("{} + {}", vi(is.0), vi(it.0)))],
            Iand { id, is, it } => vec![set_vi(id.0, format!("{} & {}", vi(is.0), vi(it.0)))],
            Iaddi { it, is, imm5 } => vec![set_vi(it.0, format!("{} + (uint32_t){imm5}", vi(is.0)))],
            Iaddiu { it, is, imm15 } => vec![set_vi(it.0, format!("{} + 0x{imm15:X}u", vi(is.0)))],
            Isubiu { it, is, imm15 } => vec![set_vi(it.0, format!("{} - 0x{imm15:X}u", vi(is.0)))],
            Mfir { dest, ft, is } => vec![write(
                ft.0,
                dest.0,
                format!("rc_vf_splat_bits((uint32_t)(int16_t){})", vi(is.0)),
            )],
            Div { fs, fsf, ft, ftf } | Rsqrt { fs, fsf, ft, ftf } => vec![
                commit_q(k.q_pending).into(),
                format!(
                    "pending_q = rc_vf_{}(&status, {}, {}); q_pending = 1;",
                    if matches!(op, Div { .. }) { "div" } else { "rsqrt" },
                    lane(fs.0, comp_idx(fsf)),
                    lane(ft.0, comp_idx(ftf))
                ),
            ],
            Waitq => vec![commit_q(k.q_pending).into()],
            Rinit { fs, fsf } => vec![format!(
                "r = 0x3F800000u | (rc_f2bits(rc_vf_lane(f{}, {})) & 0x007FFFFFu);",
                fs.0,
                comp_idx(fsf)
            )],
            Rget { dest, ft } => vec![write(ft.0, dest.0, "rc_vf_splat_bits(r)".into())],
            Fsand { it, imm12 } => {
                vec![set_vi(it.0, format!("{} & 0x{imm12:X}u", flag("status")))]
            }
            Fmand { it, is } => vec![set_vi(it.0, format!("{} & {}", flag("mac"), vi(is.0)))],
            Fcand { imm24 } => vec![format!("i1 = (clip & 0x{imm24:X}u) != 0u;")],
            Fcor { imm24 } => {
                vec![format!("i1 = ((clip | 0x{imm24:X}u) & 0xFFFFFFu) == 0xFFFFFFu;")]
            }
            Fcget { it } => vec![set_vi(it.0, "clip & 0xFFFu".into())],
            Xtop { it } => vec![set_vi(it.0, "vu->xtop & 0x3FFu".into())],
            // rt_xgkick reads data memory, and clip in the geometry checker.
            Xgkick { is } => {
                vec![format!("vu->clip = clip; rt_xgkick(vu, {} & 0x3FFu);", vi(is.0))]
            }
            B { imm11 } => return Ok((vec![], Ctl::Jump { target: branch_target(off, imm11) })),
            Bal { it, imm11 } => {
                return Ok((
                    vec![set_vi(it.0, format!("0x{:X}u", off / 8 + 2))],
                    Ctl::Jump { target: branch_target(off, imm11) },
                ))
            }
            Jr { is } => return Ok((vec![format!("pc = {} << 3;", old(is.0))], Ctl::Indirect)),
            Ibeq { it, is, imm11 } => {
                return Ok((
                    vec![format!("bc = {} == {};", old(it.0), old(is.0))],
                    branch(imm11),
                ))
            }
            Ibne { it, is, imm11 } => {
                return Ok((
                    vec![format!("bc = {} != {};", old(it.0), old(is.0))],
                    branch(imm11),
                ))
            }
            Ibgtz { is, imm11 } => {
                return Ok((vec![format!("bc = (int16_t){} > 0;", old(is.0))], branch(imm11)))
            }
            other => bail!("{prog}: lower {other:?} at {off:#x} not in the measured census"),
        };
        Ok((lines, Ctl::None))
    }
}

fn commit_q(pending: Option<bool>) -> &'static str {
    match pending {
        Some(true) => "q = pending_q; q_pending = 0;",
        Some(false) => "",
        None => "if (q_pending) { q = pending_q; q_pending = 0; }",
    }
}

fn vi(reg: u8) -> String {
    if reg == 0 { "0u".into() } else { format!("i{reg}") }
}

fn set_vi(reg: u8, v: String) -> String {
    if reg == 0 { String::new() } else { format!("i{reg} = (uint16_t)({v});") }
}

fn address(is: u8, imm11: i16) -> String {
    if imm11 == 0 { vi(is) } else { format!("{} + (uint32_t){imm11}", vi(is)) }
}

fn blend(old: &str, new: &str, mask: u8) -> String {
    if mask == 0xF { new.into() } else { format!("rc_vf_blend({old}, {new}, 0x{mask:X})") }
}
