//! SoundFont synthesis C ABI for the Unix side of Wine's MIDI drivers.

mod engine;
use engine::Event;
pub use engine::MidiSynth;
use oxisynth::MidiEvent;
use std::ffi::{CStr, c_char};
use std::panic::{AssertUnwindSafe, catch_unwind};
use std::{path::Path, ptr, slice};

const INVALID: i32 = -1;
const UNSUPPORTED: i32 = -2;
const IO: i32 = -3;
type Result<T> = std::result::Result<T, i32>;

fn status(f: impl FnOnce() -> Result<()>) -> i32 {
    catch_unwind(AssertUnwindSafe(f))
        .unwrap_or(Err(IO))
        .err()
        .unwrap_or(0)
}

unsafe fn handle<'a>(synth: *mut MidiSynth) -> Result<&'a MidiSynth> {
    if !synth.is_aligned() {
        return Err(INVALID);
    }
    // SAFETY: the caller keeps each non-null handle live for the call.
    unsafe { synth.as_ref() }.ok_or(INVALID)
}

/// Returns the public C ABI version.
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_midi_abi_version() -> u32 {
    1
}

/// Loads a bank and constructs an independent synth.
/// # Safety
/// `path` must be a readable C string and `out` a writable handle slot.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_midi_synth_new(
    path: *const c_char,
    rate: u32,
    groups: u32,
    out: *mut *mut MidiSynth,
) -> i32 {
    status(|| {
        if out.is_null() || !out.is_aligned() {
            return Err(INVALID);
        }
        // SAFETY: out points to writable pointer storage.
        unsafe {
            out.write(ptr::null_mut());
        }
        if path.is_null() {
            return Err(INVALID);
        }
        // SAFETY: the caller supplies a readable NUL-terminated path.
        let path = unsafe { CStr::from_ptr(path) }
            .to_str()
            .map_err(|_| INVALID)?;
        if path.is_empty() {
            return Err(INVALID);
        }
        let synth = MidiSynth::new(Path::new(path), rate, groups)?;
        // SAFETY: transfer ownership only after successful construction.
        unsafe {
            out.write(Box::into_raw(Box::new(synth)));
        }
        Ok(())
    })
}

/// Releases a synth. NULL is allowed.
/// # Safety
/// Supply an owned handle from `umeshu_midi_synth_new` after all users have stopped.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_midi_synth_free(synth: *mut MidiSynth) {
    if !synth.is_null() && synth.is_aligned() {
        let _ = catch_unwind(AssertUnwindSafe(|| {
            // SAFETY: the caller transfers sole ownership back to the library.
            drop(unsafe { Box::from_raw(synth) });
        }));
    }
}

/// Sends a complete packed short message to a group.
/// # Safety
/// `synth` must be a live handle or NULL.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_midi_short_msg(synth: *mut MidiSynth, group: u32, msg: u32) -> i32 {
    status(|| {
        // SAFETY: the caller keeps the handle live.
        let synth = unsafe { handle(synth) }?;
        let group = synth.group(group)?;
        let [status, a, b, _] = msg.to_le_bytes();
        let channel = status & 15;
        if status < 0x80 {
            return Err(INVALID);
        }
        if status == 0xff {
            return synth.submit(Event::ModeReset(group));
        }
        if status >= 0xf0 {
            return Err(UNSUPPORTED);
        }
        if a > 127 || (status & 0xe0 != 0xc0 && b > 127) {
            return Err(INVALID);
        }
        let event = match status >> 4 {
            8 => MidiEvent::NoteOff { channel, key: a },
            9 if b == 0 => MidiEvent::NoteOff { channel, key: a },
            9 => MidiEvent::NoteOn {
                channel,
                key: a,
                vel: b,
            },
            10 => MidiEvent::PolyphonicKeyPressure {
                channel,
                key: a,
                value: b,
            },
            11 if a == 120 => MidiEvent::AllSoundOff { channel },
            11 => MidiEvent::ControlChange {
                channel,
                ctrl: a,
                value: b,
            },
            12 => MidiEvent::ProgramChange {
                channel,
                program_id: a,
            },
            13 => MidiEvent::ChannelPressure { channel, value: a },
            _ => MidiEvent::PitchBend {
                channel,
                value: u16::from(a) | u16::from(b) << 7,
            },
        };
        synth.submit(Event::Midi(group, event))
    })
}

/// Accepts a complete MIDI system-exclusive message.
/// # Safety
/// `synth` must be live or NULL. `data` must be readable for `len` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_midi_sysex(
    synth: *mut MidiSynth,
    group: u32,
    data: *const u8,
    len: u32,
) -> i32 {
    status(|| {
        // SAFETY: the caller keeps the handle live.
        let synth = unsafe { handle(synth) }?;
        let group = synth.group(group)?;
        if data.is_null() || len < 2 || len as usize > isize::MAX as usize {
            return Err(INVALID);
        }
        // SAFETY: non-null readable range supplied by the caller.
        let bytes = unsafe { slice::from_raw_parts(data, len as usize) };
        let [0xf0, payload @ .., 0xf7] = bytes else {
            return Err(INVALID);
        };
        if payload.iter().any(|&b| b > 127) {
            return Err(INVALID);
        }
        match payload {
            [0x7e, _, 9, 1]
            | [0x41, _, 0x42, 0x12, 0x40, 0, 0x7f, 0, 0x41]
            | [0x43, 0x10..=0x1f, 0x4c, 0, 0, 0x7e, 0] => synth.submit(Event::ModeReset(group)),
            [0x7f, _, 4, 1, lo, hi] => synth.submit(Event::MasterVolume(
                group,
                f32::from(u16::from(*hi) << 7 | u16::from(*lo)) / 16383.0,
            )),
            _ => Ok(()),
        }
    })
}

/// Stops all sound and resets controllers in every group.
/// # Safety
/// `synth` must be a live handle or NULL.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_midi_reset(synth: *mut MidiSynth) -> i32 {
    // SAFETY: the caller keeps the handle live.
    status(|| unsafe { handle(synth) }?.submit(Event::Reset))
}

/// Overwrites the output buffer with interleaved stereo samples.
/// # Safety
/// `synth` must be live or NULL. `out` must hold `2 * frames` writable floats,
/// exclusive to this call. For zero frames, NULL is also allowed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_midi_render_f32(
    synth: *mut MidiSynth,
    out: *mut f32,
    frames: u32,
) -> i32 {
    status(|| {
        // SAFETY: the caller keeps the handle live.
        let synth = unsafe { handle(synth) }?;
        if frames == 0 {
            return synth.render(&mut []);
        }
        if out.is_null() || !out.is_aligned() || frames as usize > isize::MAX as usize / 8 {
            return Err(INVALID);
        }
        let samples = frames as usize * 2;
        // SAFETY: the caller provides exclusive writable storage. Initialize it
        // before creating a Rust slice, including for uninitialized C buffers.
        let out = unsafe {
            out.write_bytes(0, samples);
            slice::from_raw_parts_mut(out, samples)
        };
        synth.render(out)
    })
}

/// Sets the linear gain applied to mixed output.
/// # Safety
/// `synth` must be a live handle or NULL.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_midi_set_gain(synth: *mut MidiSynth, gain: f32) -> i32 {
    status(|| {
        if !(0.0..=10.0).contains(&gain) {
            return Err(INVALID);
        }
        // SAFETY: the caller keeps the handle live.
        unsafe { handle(synth) }?.submit(Event::Gain(gain))
    })
}
