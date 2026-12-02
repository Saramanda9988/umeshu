use oxisynth::{MidiEvent, SoundFont, SoundFontId, Synth, SynthDescriptor};
use rtrb::{Consumer, Producer, RingBuffer};
use std::fs::File;
use std::io::BufReader;
use std::path::Path;
use std::sync::Mutex;

use crate::{INVALID, IO, Result, UNSUPPORTED};

pub(crate) enum Event {
    Midi(usize, MidiEvent),
    ModeReset(usize),
    MasterVolume(usize, f32),
    Reset,
    Gain(f32),
}

// One engine per 16-channel group preserves independent drum channels, bank
// selection and master volume even at the ABI maximum of 256 channels.
struct Group {
    synth: Synth,
    volume: f32,
    buffered: usize,
    has_played: bool,
    // CC0/32 may select a bank for a future program change. Remember the bank
    // of the currently sounding program independently.
    program_banks: [u32; 16],
}

impl Group {
    fn new(rate: u32) -> Result<Self> {
        let mut synth = Synth::new(SynthDescriptor {
            sample_rate: rate.min(96_000) as f32,
            // Dry output keeps all-sound-off immediate, including effect tails.
            reverb_active: false,
            chorus_active: false,
            ..Default::default()
        })
        .map_err(|_| UNSUPPORTED)?;
        // The descriptor caps rates at 96 kHz. The public setter updates the
        // voice pool and timing at the actual device rate before any note plays.
        if rate > 96_000 {
            synth.set_sample_rate(rate as f32);
        }
        let mut program_banks = [0; 16];
        program_banks[9] = 128; // GM percussion bank
        Ok(Self {
            synth,
            volume: 1.0,
            buffered: 0,
            has_played: false,
            program_banks,
        })
    }

    fn midi(&mut self, event: MidiEvent) {
        if let MidiEvent::ProgramChange { channel, .. } = event {
            self.program_banks[channel as usize] = self.synth.program(channel).unwrap().1;
        }
        // A channel with no preset in this bank legitimately plays silence.
        if self.synth.send_event(event).is_ok() && matches!(event, MidiEvent::NoteOn { .. }) {
            self.has_played = true;
        }
    }

    fn reset(&mut self, mode_reset: bool) {
        // OxiSynth generates 64 frames at once. Discard the remainder of the
        // previous block so a reset at an odd callback size is immediately quiet.
        for _ in 0..self.buffered {
            self.synth.read_next();
        }
        self.buffered = 0;
        self.has_played = false;
        for channel in 0..16 {
            self.midi(MidiEvent::AllSoundOff { channel });
            self.midi(MidiEvent::ControlChange {
                channel,
                ctrl: 121,
                value: 0,
            });
            if mode_reset {
                // Restore GM defaults which CC121 intentionally preserves.
                for (ctrl, value) in [(0, 0), (32, 0), (7, 100), (10, 64), (91, 0), (93, 0)] {
                    self.midi(MidiEvent::ControlChange {
                        channel,
                        ctrl,
                        value,
                    });
                }
                self.midi(MidiEvent::ProgramChange {
                    channel,
                    program_id: 0,
                });
                let _ = self.synth.set_pitch_wheel_sensitivity(channel, 2);
            }
        }
        if mode_reset {
            self.volume = 1.0;
        }
    }

    fn mix(&mut self, out: &mut [f32], gain: f32) {
        if !self.has_played {
            return;
        }
        let frames = out.len() / 2;
        self.synth.write_cb(frames, 2, |i, l, r| {
            out[i] += l * gain * self.volume;
            out[i + 1] += r * gain * self.volume;
        });
        self.buffered = self.buffered.wrapping_sub(frames) % 64;
    }
}

struct Renderer {
    events: Consumer<Event>,
    groups: Vec<Group>,
    gain: f32,
    bank_group: usize,
    bank_id: SoundFontId,
}

impl Renderer {
    fn midi(&mut self, group: usize, event: MidiEvent) -> Result<()> {
        if let MidiEvent::NoteOn { channel, .. } = event {
            // The registry API takes ownership of a SoundFont. Active voices
            // retain their sample references when their engine releases it.
            if self.bank_group != group {
                let bank = self.groups[self.bank_group]
                    .synth
                    .remove_font(self.bank_id, false)
                    .ok_or(IO)?;
                self.bank_id = self.groups[group].synth.add_font(bank, false);
                self.bank_group = group;
            }
            let target = &mut self.groups[group];
            if target.synth.channel_preset(channel).is_none() {
                let (_, pending_bank, program) = target.synth.program(channel).map_err(|_| IO)?;
                target
                    .synth
                    .select_bank(channel, target.program_banks[channel as usize])
                    .map_err(|_| IO)?;
                target
                    .synth
                    .send_event(MidiEvent::ProgramChange {
                        channel,
                        program_id: program as u8,
                    })
                    .map_err(|_| IO)?;
                target
                    .synth
                    .select_bank(channel, pending_bank)
                    .map_err(|_| IO)?;
            }
        }
        self.groups[group].midi(event);
        Ok(())
    }
}

/// Opaque MIDI synthesizer handle. See the public C header for its lifetime contract.
pub struct MidiSynth {
    group_count: usize,
    // Separate try-locks enforce exclusive access to each SPSC endpoint. The
    // producer and callback never acquire the same mutex.
    producer: Mutex<Producer<Event>>,
    renderer: Mutex<Renderer>,
}

impl MidiSynth {
    pub(crate) fn new(path: &Path, rate: u32, groups: u32) -> Result<Self> {
        if !(8000..=192000).contains(&rate) || !(1..=16).contains(&groups) {
            return Err(INVALID);
        }
        let file = File::open(path).map_err(|_| IO)?;
        let bank = SoundFont::load(&mut BufReader::new(file)).map_err(|_| UNSUPPORTED)?;
        let mut engines = (0..groups)
            .map(|_| Group::new(rate))
            .collect::<Result<Vec<_>>>()?;
        let synth = &mut engines[0].synth;
        let bank_id = synth.add_font(bank, true);
        // Exercise OxiSynth's lazy pitch and interpolation tables on the creating
        // thread. End on an internal block boundary with no buffered audio.
        let _ = synth.send_event(MidiEvent::NoteOn {
            channel: 0,
            key: 60,
            vel: 100,
        });
        synth.write_cb(128, 1, |_, _, _| {});
        let _ = synth.send_event(MidiEvent::AllSoundOff { channel: 0 });
        let (producer, events) = RingBuffer::new(1024);
        Ok(Self {
            group_count: groups as usize,
            producer: Mutex::new(producer),
            renderer: Mutex::new(Renderer {
                events,
                groups: engines,
                gain: 1.0,
                bank_group: 0,
                bank_id,
            }),
        })
    }

    pub(crate) fn group(&self, index: u32) -> Result<usize> {
        ((index as usize) < self.group_count)
            .then_some(index as usize)
            .ok_or(INVALID)
    }

    pub(crate) fn submit(&self, event: Event) -> Result<()> {
        self.producer
            .try_lock()
            .map_err(|_| IO)?
            .push(event)
            .map_err(|_| IO)
    }

    pub(crate) fn render(&self, out: &mut [f32]) -> Result<()> {
        let mut renderer = self.renderer.try_lock().map_err(|_| IO)?;
        // Snapshot once so a continuously sending producer cannot starve audio.
        for _ in 0..renderer.events.slots() {
            match renderer.events.pop().map_err(|_| IO)? {
                Event::Midi(group, event) => renderer.midi(group, event)?,
                Event::MasterVolume(group, volume) => renderer.groups[group].volume = volume,
                Event::ModeReset(group) => renderer.groups[group].reset(true),
                Event::Reset => renderer.groups.iter_mut().for_each(|g| g.reset(false)),
                Event::Gain(gain) => renderer.gain = gain,
            }
        }
        let gain = renderer.gain;
        for group in &mut renderer.groups {
            group.mix(out, gain);
        }
        Ok(())
    }
}
