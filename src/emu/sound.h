#ifndef DOS_SOUND_H
#define DOS_SOUND_H

// libdos by Zac Walker
//
// Audio: a YM3812 (AdLib / OPL2) synthesiser and the PC speaker driven from
// timer channel 2. Register writes are timestamped with the machine's cycle
// counter and replayed when the host asks for samples, so a host can run a
// whole frame and only then collect its audio without losing sub-frame note
// changes.

#include "dos-base.h"
#include "libdos/machine.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DOS_SOUND_SAMPLE_RATE = DOS_SAMPLE_RATE,
	DOS_OPL_CHANNELS = 9,
	DOS_OPL_OPERATORS = 18,
	DOS_SOUND_QUEUE_SIZE = 4096
};

// Where an operator's envelope is.
typedef enum dos_opl_envelope
{
	DOS_OPL_OFF = 0,
	DOS_OPL_ATTACK = 1,
	DOS_OPL_DECAY = 2,
	DOS_OPL_SUSTAIN = 3,
	DOS_OPL_RELEASE = 4
} dos_opl_envelope;

typedef struct dos_opl_operator
{
	double phase;
	double envelope; // attenuation in dB, 96 = silent; power-on 96
	dos_opl_envelope state;
	double output;
	double previous; // for feedback averaging
	bool key_on;
} dos_opl_operator;

typedef struct dos_opl_state
{
	uint8_t regs[256];
	uint8_t index;
	dos_opl_operator ops[DOS_OPL_OPERATORS];
	bool enabled; // set once a program writes a non-zero register

	// The detection sequence has to answer straight away, so the register
	// index and timer control are tracked outside the deferred replay.
	uint8_t live_index;
	uint8_t live_timer;
} dos_opl_state;

typedef struct dos_speaker_state
{
	bool timer_gate;
	bool data_bit;
	double phase;
	bool level;
} dos_speaker_state;

typedef struct dos_sound_event
{
	uint64_t cycle;
	uint16_t port;
	uint16_t value;
} dos_sound_event;

typedef struct dos_sound_state
{
	dos_opl_state opl;
	dos_speaker_state speaker;

	dos_sound_event queue[DOS_SOUND_QUEUE_SIZE];
	size_t queue_count;
	uint64_t last_cycle;
	bool enabled;
	uint32_t volume; // percent, power-on 100
} dos_sound_state;

void dos_sound_reset(dos_sound_state* s);

// Records a write to an audio-visible port (0x388/0x389 for the OPL, 0x61 and
// the timer for the speaker) so it can be replayed at the right sample.
void dos_sound_queue_write(dos_machine* s, uint16_t port, uint16_t value);

uint8_t dos_opl_read_status(dos_machine* s);

// Produces out.len 16-bit mono samples covering the span since the previous
// call, and drops the events it consumed.
void dos_sound_render(dos_machine* s, dd_slice_i16 out);

#ifdef __cplusplus
}
#endif

#endif
