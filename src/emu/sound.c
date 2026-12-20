// libdos by Zac Walker
//
// AdLib (YM3812 / OPL2) synthesis and the PC speaker. Register writes are
// timestamped with the machine's cycle counter and replayed against the sample
// clock, so a host can run a whole frame of emulation and only then ask for
// its audio without smearing note changes to frame boundaries.

#include "sound.h"

#include "machine-state.h"

#include <math.h>
#include <string.h>

static const double two_pi = 6.283185307179586;
static const double opl_native_rate = 49716.0;

// Frequency multiplier per operator, in halves.
static const double multiplier_table[16] = {0.5, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 12, 12, 15, 15};

// Key scale level attenuation in dB per octave above the base.
static const double ksl_table[4] = {0.0, 1.5, 3.0, 6.0};

// ops[i] holds the operator whose registers live at this offset from the
// start of each OPL register block.
static const uint8_t operator_slot[DOS_OPL_OPERATORS] = {0,  1,  2,  3,  4,  5,  8,  9,  10,
                                                         11, 12, 13, 16, 17, 18, 19, 20, 21};

static size_t modulator_of(size_t channel)
{
	return (channel / 3) * 6 + (channel % 3);
}

static double waveform(uint32_t shape, double phase)
{
	const double x = fmod(phase, 1.0) * two_pi;
	const double s = sin(x);
	switch (shape & 3)
	{
	case 1: return s > 0 ? s : 0.0;
	case 2: return fabs(s);
	case 3: return fmod(phase, 0.5) < 0.25 ? fabs(s) : 0.0;
	default: return s;
	}
}

static double amplitude_from_db(double db)
{
	if (db >= 96.0)
	{
		return 0.0;
	}
	return pow(10.0, -db / 20.0);
}

// Approximate the OPL envelope generator: the published rate tables are
// close to a halving of the time for every four steps of the effective
// rate, which is what these two helpers reproduce.
static double decay_step_per_sample(uint32_t rate)
{
	if (rate == 0)
	{
		return 0.0;
	}
	if (rate >= 63)
	{
		return 96.0;
	}
	const double milliseconds = pow(2.0, (60.0 - rate) / 4.0) * 1.2;
	return 96.0 / (milliseconds * DOS_SOUND_SAMPLE_RATE / 1000.0);
}

static double attack_step_per_sample(uint32_t rate)
{
	if (rate == 0)
	{
		return 0.0;
	}
	if (rate >= 60)
	{
		return 96.0;
	}
	const double milliseconds = pow(2.0, (60.0 - rate) / 4.0) * 0.35;
	return 96.0 / (milliseconds * DOS_SOUND_SAMPLE_RATE / 1000.0);
}

typedef struct opl_operator_settings
{
	uint32_t multiplier;
	uint32_t ksl;
	uint32_t total_level;
	uint32_t attack, decay, sustain, release;
	bool sustaining;
	bool ksr;
	uint32_t wave;
} opl_operator_settings;

static opl_operator_settings read_settings(const dos_opl_state* o, size_t index)
{
	const size_t slot = operator_slot[index];
	opl_operator_settings settings = {0};
	const uint8_t am = o->regs[0x20 + slot];
	settings.multiplier = am & 0x0fu;
	settings.ksr = (am & 0x10) != 0;
	settings.sustaining = (am & 0x20) != 0;
	const uint8_t ksl_tl = o->regs[0x40 + slot];
	settings.ksl = (ksl_tl >> 6) & 3u;
	settings.total_level = ksl_tl & 0x3fu;
	const uint8_t ad = o->regs[0x60 + slot];
	settings.attack = (ad >> 4) & 0x0fu;
	settings.decay = ad & 0x0fu;
	const uint8_t sr = o->regs[0x80 + slot];
	settings.sustain = (sr >> 4) & 0x0fu;
	settings.release = sr & 0x0fu;
	settings.wave = (o->regs[0x01] & 0x20) != 0 ? (o->regs[0xe0 + slot] & 3u) : 0;
	return settings;
}

static void opl_key(dos_opl_state* o, size_t channel, bool on)
{
	const size_t modulator = modulator_of(channel);
	for (size_t i = 0; i < 2; ++i)
	{
		dos_opl_operator* op = &o->ops[modulator + i * 3];
		if (on && !op->key_on)
		{
			op->state = DOS_OPL_ATTACK;
			op->phase = 0;
		}
		else if (!on && op->key_on)
		{
			op->state = DOS_OPL_RELEASE;
		}
		op->key_on = on;
	}
}

static void opl_write(dos_opl_state* o, uint8_t reg, uint8_t value)
{
	o->regs[reg] = value;
	if (reg != 0)
	{
		o->enabled = true;
	}
	if (reg >= 0xb0 && reg <= 0xb8)
	{
		opl_key(o, (size_t)(reg - 0xb0), (value & 0x20) != 0);
	}
}

// An envelope's rate, its four bits made six and scaled by the key, as the chip caps it.
static uint32_t envelope_rate(uint32_t setting, uint32_t key_scale)
{
	const uint32_t rate = 4 * setting + key_scale;
	return rate < 63 ? rate : 63;
}

static double operator_output(dos_opl_state* o, size_t index, size_t channel, double modulation,
                              double samples_per_step)
{
	dos_opl_operator* op = &o->ops[index];
	const opl_operator_settings settings = read_settings(o, index);

	const uint8_t low = o->regs[0xa0 + channel];
	const uint8_t high = o->regs[0xb0 + channel];
	const uint32_t fnum = ((high & 3u) << 8) | low;
	const uint32_t block = (high >> 2) & 7u;

	const uint32_t key_scale = settings.ksr ? (block * 2 + (fnum >> 9)) : (block / 2);

	switch (op->state)
	{
	case DOS_OPL_ATTACK:
	{
		const double step = attack_step_per_sample(envelope_rate(settings.attack, key_scale)) * samples_per_step;
		if (settings.attack == 0)
		{
			op->envelope = 96.0;
		}
		else
		{
			op->envelope -= step;
		}
		if (op->envelope <= 0.0)
		{
			op->envelope = 0.0;
			op->state = DOS_OPL_DECAY;
		}
		break;
	}
	case DOS_OPL_DECAY:
	{
		const double step = decay_step_per_sample(envelope_rate(settings.decay, key_scale)) * samples_per_step;
		op->envelope += step;
		const double sustain_db = settings.sustain == 15 ? 96.0 : settings.sustain * 3.0;
		if (op->envelope >= sustain_db)
		{
			op->envelope = sustain_db;
			op->state = DOS_OPL_SUSTAIN;
		}
		break;
	}
	case DOS_OPL_SUSTAIN:
		if (!settings.sustaining)
		{
			op->envelope += decay_step_per_sample(envelope_rate(settings.release, key_scale)) * samples_per_step;
			if (op->envelope >= 96.0)
			{
				op->envelope = 96.0;
				op->state = DOS_OPL_OFF;
			}
		}
		break;
	case DOS_OPL_RELEASE:
	{
		op->envelope += decay_step_per_sample(envelope_rate(settings.release, key_scale)) * samples_per_step;
		if (op->envelope >= 96.0)
		{
			op->envelope = 96.0;
			op->state = DOS_OPL_OFF;
		}
		break;
	}
	case DOS_OPL_OFF: return 0.0;
	}

	const double frequency = (double)fnum * opl_native_rate / pow(2.0, 20.0 - block);
	const double increment = frequency * multiplier_table[settings.multiplier] / DOS_SOUND_SAMPLE_RATE;
	op->phase += increment * samples_per_step;
	if (op->phase > 1e6)
	{
		op->phase = fmod(op->phase, 1.0);
	}

	const uint32_t ksl_steps = block > 3 ? block - 3 : 0;
	const double ksl_db = ksl_table[settings.ksl] * ksl_steps;
	const double attenuation = op->envelope + settings.total_level * 0.75 + ksl_db;
	const double value = waveform(settings.wave, op->phase + modulation) * amplitude_from_db(attenuation);
	op->previous = op->output;
	op->output = value;
	return value;
}

static double opl_sample(dos_opl_state* o, double samples_per_step)
{
	if (!o->enabled)
	{
		return 0.0;
	}

	double mix = 0.0;
	for (size_t channel = 0; channel < DOS_OPL_CHANNELS; ++channel)
	{
		const size_t modulator = modulator_of(channel);
		const size_t carrier = modulator + 3;
		if (o->ops[modulator].state == DOS_OPL_OFF && o->ops[carrier].state == DOS_OPL_OFF)
		{
			continue;
		}

		const uint8_t connection = o->regs[0xc0 + channel];
		const uint32_t feedback = (connection >> 1) & 7u;
		const double feedback_amount = feedback == 0 ? 0.0
		                                             : (o->ops[modulator].output + o->ops[modulator].previous) * 0.5 *
		                                                   pow(2.0, feedback - 1.0) / 8.0;

		const double modulator_value = operator_output(o, modulator, channel, feedback_amount, samples_per_step);
		if ((connection & 1) != 0)
		{
			mix += modulator_value;
			mix += operator_output(o, carrier, channel, 0.0, samples_per_step);
		}
		else
		{
			mix += operator_output(o, carrier, channel, modulator_value * 0.5, samples_per_step);
		}
	}
	return mix / 9.0;
}

void dos_sound_reset(dos_sound_state* s)
{
	memset(s, 0, sizeof *s);
	for (size_t i = 0; i < DOS_OPL_OPERATORS; ++i)
	{
		s->opl.ops[i].envelope = 96.0;
	}
	s->volume = 100;
}

void dos_sound_queue_write(dos_machine* s, uint16_t port, uint16_t value)
{
	dos_sound_state* sound = &s->sound;

	// The AdLib detection sequence writes the timer control register and reads
	// the status back at once, so that path cannot wait for the mixer.
	if (port == 0x388)
	{
		sound->opl.live_index = (uint8_t)value;
	}
	if (port == 0x389 && sound->opl.live_index == 0x04)
	{
		if ((value & 0x80) != 0)
		{
			sound->opl.live_timer = 0;
		}
		else
		{
			sound->opl.live_timer = (uint8_t)(value & 0x03);
		}
	}

	if (sound->queue_count >= DOS_SOUND_QUEUE_SIZE)
	{
		// The queue only overflows when a host stops asking for audio; drop
		// the oldest event rather than the newest so state stays current.
		memmove(sound->queue, sound->queue + 1, sizeof(dos_sound_event) * (DOS_SOUND_QUEUE_SIZE - 1));
		--sound->queue_count;
	}
	dos_sound_event* event = &sound->queue[sound->queue_count++];
	event->cycle = s->cycles;
	event->port = port;
	event->value = value;

	if (!sound->enabled)
	{
		// With audio off the queue is never drained, so apply writes directly
		// to keep register reads consistent.
		if (port == 0x389)
		{
			opl_write(&sound->opl, sound->opl.index, (uint8_t)value);
		}
		else if (port == 0x388)
		{
			sound->opl.index = (uint8_t)value;
		}
		sound->queue_count = 0;
	}
}

uint8_t dos_opl_read_status(dos_machine* s)
{
	// Programs detect an AdLib by starting timer 1 and watching the two top
	// status bits come up.
	return s->sound.opl.live_timer != 0 ? 0xc0 : 0x00;
}

void dos_sound_render(dos_machine* s, dd_slice_i16 out)
{
	dos_sound_state* sound = &s->sound;
	const size_t frames = out.len;
	if (frames == 0)
	{
		return;
	}

	const uint64_t span = s->cycles > sound->last_cycle ? s->cycles - sound->last_cycle : 0;
	const uint64_t start = sound->last_cycle;
	const double cycles_per_sample = span > 0 ? (double)span / (double)frames : 0.0;
	const double samples_per_step = 1.0;

	size_t event = 0;
	double speaker_phase = sound->speaker.phase;
	uint16_t speaker_reload = s->pit.channel[2].reload;

	for (size_t i = 0; i < frames; ++i)
	{
		const uint64_t now = start + (uint64_t)(cycles_per_sample * (double)i);
		while (event < sound->queue_count && sound->queue[event].cycle <= now)
		{
			const dos_sound_event* e = &sound->queue[event];
			switch (e->port)
			{
			case 0x388: sound->opl.index = (uint8_t)e->value; break;
			case 0x389: opl_write(&sound->opl, sound->opl.index, (uint8_t)e->value); break;
			case 0x42: speaker_reload = e->value; break;
			case 0x61:
				sound->speaker.timer_gate = (e->value & 1) != 0;
				sound->speaker.data_bit = (e->value & 2) != 0;
				break;
			default: break;
			}
			++event;
		}

		double sample = opl_sample(&sound->opl, samples_per_step) * 0.85;

		if (sound->speaker.timer_gate && sound->speaker.data_bit)
		{
			const double frequency = speaker_reload == 0 ? (double)DOS_PIT_FREQUENCY / 65536.0
			                                             : (double)DOS_PIT_FREQUENCY / speaker_reload;
			speaker_phase += frequency / DOS_SOUND_SAMPLE_RATE;
			if (speaker_phase >= 1.0)
			{
				speaker_phase -= floor(speaker_phase);
			}
			sample += (speaker_phase < 0.5 ? 0.18 : -0.18);
		}
		else if (sound->speaker.data_bit)
		{
			// Direct speaker toggling, as used for sampled sound effects.
			sample += 0.18;
		}

		sample *= sound->volume / 100.0;
		if (sample > 1.0)
		{
			sample = 1.0;
		}
		if (sample < -1.0)
		{
			sample = -1.0;
		}
		out.p[i] = (int16_t)(sample * 30000.0);
	}

	sound->speaker.phase = speaker_phase;

	// Anything left in the queue happened after the span we just rendered.
	if (event > 0)
	{
		const size_t remaining = sound->queue_count - event;
		if (remaining > 0)
		{
			memmove(sound->queue, sound->queue + event, sizeof(dos_sound_event) * remaining);
		}
		sound->queue_count = remaining;
	}
	sound->last_cycle = s->cycles;
}
