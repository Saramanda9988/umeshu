//! Checked Windows guest address arithmetic, mirrored in `include/umeshu_guest.h`.
//!
//! The address-space owner publishes a layout and pins its lifetime and mappings
//! through the last use. Arithmetic checks cannot substitute for checking page
//! permissions, object lifetime or the identity of an asynchronous caller.
#![no_std]
#![forbid(unsafe_code)]

/// Current private in-process ABI.
pub const ABI_VERSION: u32 = 1;
/// Size and alignment of a 32-bit guest window.
pub const WINDOW_SIZE: u64 = 1 << 32;
/// Windows KUSER_SHARED_DATA address.
pub const SHARED_ADDRESS: u64 = 0x7ffe_0000;
/// A relocated x64 view and its inaccessible guard occupy two allocation units.
pub const SHARED_RESERVATION_SIZE: u64 = 0x2_0000;
/// Guest offsets are preserved in the second, inaccessible allocation unit.
pub const FAULT_OFFSET: u64 = 0x1_0000;
/// No guest displacement.
pub const IDENTITY: u32 = 0;
/// Nonzero 32-bit window displacement.
pub const WINDOW: u32 = 1;
/// Native and Windows shared data addresses coincide.
pub const FIXED: u32 = 0;
/// The native view is at a separate high address.
pub const RELOCATED: u32 = 1;

/// Optional WoW64 lookup for hosts with 16 KiB pages.
pub const SUBPAGE_ABI: u32 = 0x1_0001;
/// ARM64EC variant with a sparse directory and an in-process fault page.
pub const SUBPAGE64_ABI: u32 = 0x1_0002;
/// ARM64EC variant with a contiguous view of the same protection bytes.
pub const SUBPAGE64_FLAT_ABI: u32 = 0x1_0003;
/// Offset bit identifying a write in the ARM64EC fault page.
pub const SUBPAGE64_WRITE: u32 = 256;
/// Offset bit identifying the second page of a split access.
pub const SUBPAGE64_TAIL: u32 = 512;

/// Live Wine protection-table descriptor, private to one native process.
/// The address-space owner pins both ranges through the last JIT use.
#[derive(Clone, Copy, Eq, PartialEq)]
#[repr(C)]
pub struct GuestSubpagesV1 {
    /// [SUBPAGE_ABI] for WoW64, [SUBPAGE64_ABI] or [SUBPAGE64_FLAT_ABI] for ARM64EC.
    pub abi_version: u32,
    /// Exact length of this descriptor.
    pub struct_size: u32,
    /// Must match [GuestLayoutV1::instance_id].
    pub instance_id: u64,
    /// Must match [GuestLayoutV1::generation].
    pub generation: u64,
    /// Protection bytes indexed by 4 KiB guest page, except [SUBPAGE64_ABI]
    /// which uses a directory indexed by the upper 32 guest address bits.
    pub protections: u64,
    /// WoW64 read-fault window followed by the write-fault window, or the
    /// ARM64EC fault page with the operand register encoded in bits 3 to 7.
    pub fault_base: u64,
}

/// Guest address before narrowing. Inputs can come from wider bridge fields.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct GuestAddress(pub u64);

/// Host address as an integer, without permission to dereference.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct HostAddress(pub u64);

/// Numeric errors correspond to `enum umeshu_guest_status` in C.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u32)]
pub enum Error {
    /// Unsupported ABI version or structure size.
    BadAbi = 1,
    /// Inconsistent layout or operation for this architecture.
    BadLayout = 2,
    /// An asynchronous request belongs to a different process or lifetime.
    Stale = 3,
    /// A nonempty range is required.
    Empty = 4,
    /// At least one byte lies outside the addressable interval.
    OutOfRange = 5,
    /// A host reservation or its upper bound would wrap.
    Overflow = 6,
}

/// Classification of a 64-bit memory operand.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Access {
    /// Ordinary address, subject to normal mapping and permission checks.
    Ordinary(HostAddress),
    /// Read contained in the shared guest page.
    SharedRead(HostAddress),
    /// The instruction touches both shared and other pages.
    Crossing,
    /// Write to the guest's read-only view.
    WriteFault,
}

/// Immutable snapshot of a single guest's in-process address layout.
/// Fields use raw integers so even malformed C input is representable.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C)]
pub struct GuestLayoutV1 {
    /// Must match [ABI_VERSION].
    pub abi_version: u32,
    /// Exact size of this version, in bytes.
    pub struct_size: u32,
    /// Nonzero instance identity scoped to the host process.
    pub instance_id: u64,
    /// Nonzero lifetime identifier, changed before reuse.
    pub generation: u64,
    /// Aligned host window address or zero.
    pub base: u64,
    /// Exclusive upper bound of the guest address range.
    pub guest_end: u64,
    /// Native read-only view of the shared section.
    pub shared_data: u64,
    /// Guest pointer width, 32 or 64.
    pub guest_bits: u32,
    /// [IDENTITY] or [WINDOW]. Always [IDENTITY] for 64-bit guests.
    pub guest32_mode: u32,
    /// [FIXED] or [RELOCATED].
    pub shared_data_mode: u32,
    /// Host protection granule in bytes.
    pub host_page_size: u32,
    /// Windows page size in bytes.
    pub guest_page_size: u32,
    /// Windows allocation granularity in bytes.
    pub allocation_granularity: u32,
}

impl GuestLayoutV1 {
    fn shared_span(&self) -> u64 {
        if self.guest_bits == 64 && self.shared_data_mode == RELOCATED {
            SHARED_RESERVATION_SIZE
        } else {
            self.host_page_size.into()
        }
    }

    /// Validate ABI, mode, page geometry and the entire reservation before use.
    pub fn validate(&self) -> Result<(), Error> {
        if self.abi_version != ABI_VERSION || self.struct_size as usize != size_of::<Self>() {
            return Err(Error::BadAbi);
        }
        if self.instance_id == 0
            || self.generation == 0
            || self.guest_page_size != 4096
            || self.allocation_granularity != 65536
            || !self.host_page_size.is_power_of_two()
            || !(self.guest_page_size..=self.allocation_granularity).contains(&self.host_page_size)
            || self.guest_end < SHARED_ADDRESS + u64::from(self.guest_page_size)
            || !self.guest_end.is_multiple_of(self.guest_page_size.into())
            || !self.shared_data.is_multiple_of(self.host_page_size.into())
        {
            return Err(Error::BadLayout);
        }
        match self.shared_data_mode {
            FIXED if self.shared_data == SHARED_ADDRESS => {}
            RELOCATED if self.shared_data >= WINDOW_SIZE => {}
            _ => return Err(Error::BadLayout),
        }
        if self.guest_bits == 64
            && self.shared_data_mode == RELOCATED
            && !self
                .shared_data
                .is_multiple_of(self.allocation_granularity.into())
        {
            return Err(Error::BadLayout);
        }
        self.shared_data
            .checked_add(self.shared_span())
            .ok_or(Error::Overflow)?;
        match self.guest_bits {
            32 => {
                if self.guest_end > WINDOW_SIZE
                    || !self.base.is_multiple_of(WINDOW_SIZE)
                    || self.guest32_mode != if self.base == 0 { IDENTITY } else { WINDOW }
                {
                    return Err(Error::BadLayout);
                }
                let end = self.base.checked_add(WINDOW_SIZE).ok_or(Error::Overflow)?;
                if (self.base..end).contains(&self.shared_data)
                    && self.shared_data != self.base + SHARED_ADDRESS
                {
                    return Err(Error::BadLayout);
                }
            }
            64 if self.guest32_mode == IDENTITY
                && self.base == 0
                && self.guest_end > WINDOW_SIZE => {}
            _ => return Err(Error::BadLayout),
        }
        Ok(())
    }

    /// Compare an asynchronous request's identifiers with the current live owner.
    pub fn check_instance(&self, instance_id: u64, generation: u64) -> Result<(), Error> {
        self.validate()?;
        if self.instance_id != instance_id || self.generation != generation {
            return Err(Error::Stale);
        }
        Ok(())
    }

    fn validate_bits(&self, bits: u32) -> Result<(), Error> {
        self.validate()?;
        if self.guest_bits != bits {
            return Err(Error::BadLayout);
        }
        Ok(())
    }

    fn check_span(&self, start: u64, len: u64) -> Result<(), Error> {
        if len == 0 {
            return Err(Error::Empty);
        }
        if start >= self.guest_end || len > self.guest_end - start {
            return Err(Error::OutOfRange);
        }
        Ok(())
    }

    /// Translate a nonempty CPU operand. Zero denotes the first address.
    pub fn decode_span32(&self, guest: GuestAddress, len: u64) -> Result<HostAddress, Error> {
        self.validate_bits(32)?;
        self.check_span(guest.0, len)?;
        Ok(HostAddress(self.base + guest.0))
    }

    /// Interpret zero as an absent optional pointer, even when length is zero.
    pub fn decode_optional32(
        &self,
        guest: GuestAddress,
        len: u64,
    ) -> Result<Option<HostAddress>, Error> {
        if guest.0 == 0 {
            self.validate_bits(32)?;
            return Ok(None);
        }
        self.decode_span32(guest, len).map(Some)
    }

    /// Recover the 32-bit guest pointer only if the whole host span fits.
    pub fn encode_span32(&self, host: HostAddress, len: u64) -> Result<u32, Error> {
        self.validate_bits(32)?;
        if len == 0 {
            return Err(Error::Empty);
        }
        let offset = host.0.checked_sub(self.base).ok_or(Error::OutOfRange)?;
        self.check_span(offset, len)?;
        Ok(offset as u32)
    }

    /// Translate an allocation bound, including the one-past-end address.
    pub fn translate_limit32(&self, limit: u64) -> Result<HostAddress, Error> {
        self.validate_bits(32)?;
        if limit > self.guest_end {
            return Err(Error::OutOfRange);
        }
        Ok(HostAddress(self.base + limit))
    }

    /// Classify 64-bit shared accesses without exposing the private native view.
    pub fn classify_shared_access(
        &self,
        guest: GuestAddress,
        len: u64,
        write: bool,
    ) -> Result<Access, Error> {
        self.validate_bits(64)?;
        self.check_span(guest.0, len)?;
        let start = guest.0;
        let end = start + len;
        let shared_end = SHARED_ADDRESS + u64::from(self.guest_page_size);
        if start >= shared_end || end <= SHARED_ADDRESS {
            if start < self.shared_data + self.shared_span() && end > self.shared_data {
                return Err(Error::OutOfRange);
            }
            return Ok(Access::Ordinary(HostAddress(start)));
        }
        if start < SHARED_ADDRESS || end > shared_end {
            return Ok(Access::Crossing);
        }
        if write {
            return Ok(Access::WriteFault);
        }
        Ok(Access::SharedRead(HostAddress(
            self.shared_data + (start - SHARED_ADDRESS),
        )))
    }
}
