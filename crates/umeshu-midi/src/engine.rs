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

const FADE_FRAMES: usize = 64;

struct Fade {
    last: [f32; 2],
    from: [f32; 2],
    pos: usize,
    // A partial CC120 leaves other channels running on the original block clock.
    // Fade their fresh block in when OxiSynth has consumed its old mixed samples.
    live_delay: usize,
    // A group reset can hold the attack of a newly queued note until the tail ends.
    hold: bool,
}

fn fade_window() -> [f32; FADE_FRAMES] {
    std::array::from_fn(|i| {
        0.5 * (1.0 + (std::f32::consts::PI * i as f32 / FADE_FRAMES as f32).cos())
    })
}

impl Fade {
    fn new() -> Self {
        Self {
            last: [0.0; 2],
            from: [0.0; 2],
            pos: FADE_FRAMES,
            live_delay: 0,
            hold: false,
        }
    }

    fn start(&mut self, hold: bool, live_delay: usize) {
        if self.pos < FADE_FRAMES && self.hold {
            return;
        }
        self.from = self.last;
        self.pos = if self.last == [0.0; 2] && live_delay == 0 {
            FADE_FRAMES
        } else {
            0
        };
        self.live_delay = live_delay;
        self.hold = hold;
    }
}

// One engine per 16-channel group preserves independent drum channels, bank
// selection and master volume even at the ABI maximum of 256 channels.
struct Group {
    synth: Synth,
    volume: f32,
    buffered: usize,
    sounding_channels: u16,
    fade: Fade,
    // CC0/32 may select a bank for a future program change. Remember the bank
    // of the currently sounding program independently.
    program_banks: [u32; 16],
}

impl Group {
    fn new(rate: u32) -> Result<Self> {
        let mut synth = Synth::new(SynthDescriptor {
            sample_rate: rate.min(96_000) as f32,
            polyphony: 256,
            // A stopped voice must not leave a reverb or chorus tail after the fade.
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
            sounding_channels: 0,
            fade: Fade::new(),
            program_banks,
        })
    }

    fn midi(&mut self, event: MidiEvent) {
        if let MidiEvent::ProgramChange { channel, .. } = event {
            self.program_banks[channel as usize] = self.synth.program(channel).unwrap().1;
        }
        // A channel with no preset in this bank legitimately plays silence.
        if self.synth.send_event(event).is_ok()
            && let MidiEvent::NoteOn { channel, .. } = event
        {
            self.sounding_channels |= 1 << channel;
        }
    }

    fn discard_buffered(&mut self) {
        // These samples were synthesized before the stop and no longer reflect it.
        for _ in 0..self.buffered {
            self.synth.read_next();
        }
        self.buffered = 0;
    }

    fn all_sound_off(&mut self, channel: u8) {
        self.midi(MidiEvent::AllSoundOff { channel });
        if self.sounding_channels & (1 << channel) != 0 {
            self.sounding_channels &= !(1 << channel);
            if self.sounding_channels == 0 {
                self.discard_buffered();
                self.fade.start(true, 0);
            } else {
                self.fade.start(false, self.buffered);
            }
        }
    }

    fn reset(&mut self, mode_reset: bool) {
        if self.sounding_channels != 0 {
            self.fade.start(true, 0);
        }
        self.discard_buffered();
        self.sounding_channels = 0;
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

    fn mix(&mut self, out: &mut [f32], gain: f32, window: &[f32; FADE_FRAMES]) {
        let scale = gain * self.volume;
        let fading = (FADE_FRAMES + self.fade.live_delay - self.fade.pos).min(out.len() / 2);
        let (tail, rest) = out.split_at_mut(fading * 2);
        let advance = self.sounding_channels != 0 && !self.fade.hold;
        for frame in tail.chunks_exact_mut(2) {
            let (l, r) = if advance {
                self.synth.read_next()
            } else {
                (0.0, 0.0)
            };
            let weight = window.get(self.fade.pos).copied().unwrap_or(0.0);
            let live_weight = 1.0 - window[self.fade.pos.saturating_sub(self.fade.live_delay)];
            for (ch, live) in [l, r].into_iter().enumerate() {
                self.fade.last[ch] = self.fade.from[ch] * weight + live * scale * live_weight;
                frame[ch] += self.fade.last[ch];
            }
            self.fade.pos += 1;
        }

        let frames = rest.len() / 2;
        if self.sounding_channels != 0 {
            self.synth.write_cb(frames, 2, |i, l, r| {
                self.fade.last = [l * scale, r * scale];
                rest[i] += self.fade.last[0];
                rest[i + 1] += self.fade.last[1];
            });
            let consumed = frames + if advance { fading } else { 0 };
            self.buffered = self.buffered.wrapping_sub(consumed) % 64;
        } else if frames != 0 {
            self.fade.last = [0.0; 2];
        }
    }
}

struct Renderer {
    events: Consumer<Event>,
    window: [f32; FADE_FRAMES],
    groups: Vec<Group>,
    gain: f32,
    bank_group: usize,
    bank_id: SoundFontId,
}

impl Renderer {
    fn midi(&mut self, group: usize, event: MidiEvent) -> Result<()> {
        if let MidiEvent::AllSoundOff { channel } = event {
            self.groups[group].all_sound_off(channel);
            return Ok(());
        }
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
                window: fade_window(),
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
                Event::MasterVolume(group, volume) => {
                    let group = &mut renderer.groups[group];
                    if volume == 0.0 && group.volume != 0.0 {
                        group.fade.start(false, 0);
                    }
                    group.volume = volume;
                }
                Event::ModeReset(group) => renderer.groups[group].reset(true),
                Event::Reset => renderer.groups.iter_mut().for_each(|g| g.reset(false)),
                Event::Gain(gain) => {
                    if gain == 0.0 && renderer.gain != 0.0 {
                        for group in &mut renderer.groups {
                            group.fade.start(false, 0);
                        }
                    }
                    renderer.gain = gain;
                }
            }
        }
        let Renderer {
            gain,
            groups,
            window,
            ..
        } = &mut *renderer;
        for group in groups {
            group.mix(out, *gain, window);
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reset_preserves_each_channels_last_contribution_across_callbacks() {
        let mut group = Group::new(48_000).unwrap();
        group.fade.last = [0.75, -0.25];
        group.sounding_channels = 1;
        group.reset(false);
        let window = fade_window();
        // The caller's buffer already contains the contribution of another group.
        let mut mixed = [1.0; 130];
        group.mix(&mut mixed[..18], 1.0, &window);
        group.reset(false);
        group.mix(&mut [], 1.0, &window);
        group.mix(&mut mixed[18..], 1.0, &window);
        assert_eq!(&mixed[..2], &[1.75, 0.75]);
        assert_eq!(&mixed[64..66], &[1.375, 0.875]);
        assert_eq!(&mixed[128..], &[1.0, 1.0]);
        for pair in mixed.windows(4).step_by(2) {
            assert!((0.0..0.019).contains(&(pair[0] - pair[2])));
            assert!((0.0..0.007).contains(&(pair[3] - pair[1])));
        }
    }

    #[test]
    fn group_voice_limit_is_256_at_all_supported_rates() {
        for rate in [8_000, 48_000, 192_000] {
            assert_eq!(Group::new(rate).unwrap().synth.polyphony(), 256);
        }
    }
}
