//! What the emitter still has to correct on the operands of one VU0 or COP1
//! operation, passed to the helpers of recomp_vu0.h as their `need` argument.
//!
//! An operand needs the exponent-255 correction unless the block it is in
//! computed it: every arithmetic result is already clamped. The knowledge is
//! dropped at each label and after each call, so it only covers straight-line
//! code.
//!
//! MAC and status only matter to `cfc2` of vi16 or vi17. `needs_flags` holds
//! the argument that no other function has to keep them.

use anyhow::{bail, Result};
use r5900_decode::{Insn, Operand};

use crate::cop2::{self, Cop2, Fmac, Sel};
use crate::flow::{classify, Flow};

const FS: u8 = 1;
const FT: u8 = 2;
const ACC: u8 = 4;
const FLAGS: u8 = 8;

const VI_STATUS: u8 = 16;
const VI_MAC: u8 = 17;

/// Lanes (dest mask order, x = 8) and registers free of exponent 255.
#[derive(Clone)]
pub struct Need {
    vf: [u8; 32],
    acc: u8,
    q: bool,
    fpr: u32,
    flags: bool,
}

impl Need {
    /// Nothing known. With `flags`, every FMAC keeps MAC and status.
    pub fn all(flags: bool) -> Need {
        let mut vf = [0; 32];
        vf[0] = 0xF;
        Need { vf, acc: 0, q: false, fpr: 0, flags }
    }

    pub fn forget(&mut self) {
        *self = Need::all(self.flags);
    }

    fn source(&self, ft: u8, sel: Sel, mask: u8) -> bool {
        match sel {
            Sel::Vec => mask & !self.vf[ft as usize] == 0,
            Sel::Lane(l) => self.lane(ft, l),
            Sel::Q => self.q,
        }
    }

    fn lane(&self, reg: u8, lane: u8) -> bool {
        self.vf[reg as usize] & (8 >> lane) != 0
    }

    fn set(&mut self, reg: u8, mask: u8, clean: u8) {
        if reg != 0 {
            let r = &mut self.vf[reg as usize];
            *r = (*r & !mask) | (clean & mask);
        }
    }

    /// The `need` argument of `op`, then the effect of `op`.
    pub fn cop2(&mut self, op: &Cop2) -> u8 {
        let bits = |fs: bool, ft: bool, acc: bool, flags: bool| {
            (if fs { 0 } else { FS })
                | (if ft { 0 } else { FT })
                | (if acc { 0 } else { ACC })
                | (if flags { FLAGS } else { 0 })
        };
        let whole = |reg: u8, mask: u8| mask & !self.vf[reg as usize] == 0;
        match *op {
            Cop2::Fmac { family: Fmac::Max | Fmac::Mini, fd, fs, ft, sel, mask } => {
                let other = match sel {
                    Sel::Vec => self.vf[ft as usize],
                    _ if self.source(ft, sel, mask) => 0xF,
                    _ => 0,
                };
                self.set(fd, mask, self.vf[fs as usize] & other);
                0
            }
            Cop2::Fmac { family, fd, fs, ft, sel, mask } => {
                let acc = !matches!(family, Fmac::Madd | Fmac::Msub) || mask & !self.acc == 0;
                let n = bits(whole(fs, mask), self.source(ft, sel, mask), acc, self.flags);
                self.set(fd, mask, 0xF);
                n
            }
            Cop2::FmacAcc { family, fs, ft, sel, mask } => {
                let acc = family != cop2::AccFmac::Madda || mask & !self.acc == 0;
                let n = bits(whole(fs, mask), self.source(ft, sel, mask), acc, self.flags);
                self.acc |= mask;
                n
            }
            Cop2::Opmula { fs, ft } => {
                let n = bits(whole(fs, 0xE), whole(ft, 0xE), true, self.flags);
                self.acc |= 0xE;
                n
            }
            Cop2::Opmsub { fd, fs, ft } => {
                let n = bits(whole(fs, 0xE), whole(ft, 0xE), 0xE & !self.acc == 0, self.flags);
                self.set(fd, 0xE, 0xF);
                n
            }
            Cop2::Ftoi { ft, fs, mask, .. } => {
                let n = bits(whole(fs, mask), true, true, false);
                self.set(ft, mask, 0);
                n
            }
            Cop2::Itof { ft, mask, .. } => {
                self.set(ft, mask, 0xF);
                0
            }
            Cop2::Move { ft, fs, mask } => {
                self.set(ft, mask, self.vf[fs as usize]);
                0
            }
            Cop2::Mr32 { ft, fs, mask } => {
                let l = self.vf[fs as usize];
                self.set(ft, mask, (l << 1 | l >> 3) & 0xF);
                0
            }
            Cop2::Div { fs, fsf, ft, ftf } | Cop2::Rsqrt { fs, fsf, ft, ftf } => {
                let n = bits(self.lane(fs, fsf), self.lane(ft, ftf), true, false);
                self.q = true;
                n
            }
            Cop2::Sqrt { ft, ftf } => {
                let n = bits(true, self.lane(ft, ftf), true, false);
                self.q = true;
                n
            }
            Cop2::Clipw { fs, ft } => bits(whole(fs, 0xE), self.lane(ft, 3), true, false),
            Cop2::Lqc2 { ft, .. } | Cop2::Qmtc2 { fd: ft, .. } => {
                self.set(ft, 0xF, 0);
                0
            }
            Cop2::Lqi { ft, mask, .. } | Cop2::Lqd { ft, mask, .. } | Cop2::Rnext { ft, mask } => {
                self.set(ft, mask, 0);
                0
            }
            Cop2::Cfc2 { .. } | Cop2::Ctc2 { .. } => {
                self.forget();
                0
            }
            Cop2::Sqc2 { .. } | Cop2::Qmfc2 { .. } | Cop2::Sqi { .. } | Cop2::Iaddi { .. }
            | Cop2::Rinit { .. } | Cop2::Rxor { .. } | Cop2::Waitq | Cop2::Nop => 0,
        }
    }

    /// The `need` argument of a two-operand COP1 operation, which writes `fd`.
    pub fn fpu(&mut self, fd: u8, fs: u8, ft: u8) -> u8 {
        let raw = |r: u8| self.fpr >> r & 1 == 0;
        let n = if raw(fs) { FS } else { 0 } | if raw(ft) { FT } else { 0 };
        self.set_fpr(fd, true);
        n
    }

    pub fn copy_fpr(&mut self, fd: u8, fs: u8) {
        self.set_fpr(fd, self.fpr >> fs & 1 != 0);
    }

    pub fn set_fpr(&mut self, fd: u8, clean: bool) {
        self.fpr = self.fpr & !(1 << fd) | (clean as u32) << fd;
    }
}

/// Whether a function has to keep MAC and status, which is the case when it
/// reads them. Everywhere else they are dead, calls and returns included,
/// because each reader is checked to depend on nothing it was entered with:
/// it clears the sticky bits with `ctc2` before its first branch, makes no
/// call, and masks the non-sticky bits, which that `ctc2` keeps, out of what
/// it read.
pub fn needs_flags(members: &[&[Insn]]) -> Result<bool> {
    let creg = |insn: &Insn, name: &str| match (insn.mnemonic(), insn.operands().get(1)) {
        (Some(m), Some(Operand::Vi(n))) if m == name => Some(*n),
        _ => None,
    };
    let mut reads = false;
    for insn in members.iter().flat_map(|m| m.iter()) {
        match creg(insn, "cfc2.ni") {
            Some(VI_MAC) => bail!("cfc2 of MAC at {:#x}: MAC is not kept between functions", insn.vram),
            Some(VI_STATUS) => reads = true,
            _ => {}
        }
    }
    if !reads {
        return Ok(false);
    }
    let [insns] = members else { bail!("cfc2 of status in a merged function group") };
    let mut cleared = false;
    let mut straight = true;
    for (i, insn) in insns.iter().enumerate() {
        match classify(insn) {
            Flow::Normal => {}
            Flow::Branch { target, .. } if target >= insns[0].vram => {
                straight = false;
                // A loop back to before the ctc2 goes through it again.
            }
            Flow::JrRa => straight = false,
            _ => bail!("call at {:#x} in a function that reads VU0 status", insn.vram),
        }
        if creg(insn, "ctc2.ni") == Some(VI_STATUS) && straight {
            cleared = true;
        }
        if creg(insn, "cfc2.ni") == Some(VI_STATUS) {
            // The mask may sit in the delay slot of the return.
            let ret = insns.get(i + 1).is_some_and(|n| matches!(classify(n), Flow::JrRa));
            let masked = insns.get(i + 1 + ret as usize).is_some_and(|next| {
                next.mnemonic() == Some("andi")
                    && next.operands().first() == insn.operands().first()
                    && next.operands().get(1) == insn.operands().first()
                    && matches!(next.operands().get(2), Some(Operand::UImm(v)) if v & !0xFC0 == 0)
            });
            if !cleared || !masked {
                bail!("cfc2 at {:#x} reads VU0 status bits the function did not set", insn.vram);
            }
        }
    }
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_lanes_the_block_computed_go_without_the_correction() {
        let mut n = Need::all(false);
        let add = |fd, fs, mask| Cop2::Fmac {
            family: Fmac::Add, fd, fs, ft: 0, sel: Sel::Lane(3), mask,
        };
        n.cop2(&Cop2::Lqc2 { ft: 1, offset: 0, base: 4 });
        assert_eq!(n.cop2(&add(2, 1, 0xE)), FS);
        assert_eq!(n.cop2(&add(3, 2, 0xE)), 0);
        // vf2.w was never written.
        assert_eq!(n.cop2(&add(3, 2, 0xF)), FS);
        n.forget();
        assert_eq!(n.cop2(&add(3, 2, 0xE)), FS);
        assert_eq!(Need::all(true).cop2(&add(3, 2, 0xE)), FS | FLAGS);
    }
}
