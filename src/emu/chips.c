// libdos by Zac Walker
//
// 8253 timer, 8259 interrupt controllers and the 8042 keyboard controller.
// The timer is the important one: DOS games reprogram channel 0 to get a
// music or animation tick, so its rate has to drive IRQ 0 rather than a
// hard-coded 18.2 Hz.

#include "chips.h"

#include "machine-state.h"

#include <string.h>

void dos_pit_reset(dos_pit_state* p)
{
	memset(p, 0, sizeof *p);
	for (size_t i = 0; i < 3; ++i)
	{
		p->channel[i].reload = 0xffff;
		p->channel[i].mode = 3;
		p->channel[i].access = 3;
		p->channel[i].gate = true;
		p->channel[i].armed = true;
		p->channel[i].counter = 0x10000;
	}
}

static uint32_t channel_period(const dos_pit_channel* c)
{
	return c->reload == 0 ? 0x10000u : c->reload;
}

void dos_pit_step(dos_machine* s, uint64_t cycles)
{
	dos_pit_state* p = &s->pit;
	p->remainder += cycles * DOS_PIT_FREQUENCY;
	const uint64_t ticks = p->remainder / s->cpu_hz;
	if (ticks == 0)
	{
		return;
	}
	p->remainder -= ticks * s->cpu_hz;
	p->ticks += ticks;

	for (size_t i = 0; i < 3; ++i)
	{
		dos_pit_channel* c = &p->channel[i];
		if (i == 2 && !c->gate)
		{
			continue;
		}

		const bool one_shot = c->mode == 0 || c->mode == 1;
		const uint32_t period = channel_period(c);
		uint64_t remaining = ticks;
		while (remaining > 0)
		{
			if (remaining < c->counter)
			{
				c->counter -= (uint32_t)remaining;
				break;
			}
			remaining -= c->counter;
			if (one_shot)
			{
				// The terminal count signals once; the counter then wraps and keeps counting down from 65536
				// without reloading, until a new count is written.
				if (i == 0 && c->armed)
				{
					dos_pic_raise(s, 0);
				}
				c->armed = false;
				c->counter = 0x10000;
				remaining %= 0x10000;
				continue;
			}
			c->counter = period;
			if (i == 0)
			{
				dos_pic_raise(s, 0);
			}
		}
	}
}

void dos_pit_sync(dos_machine* s)
{
	dos_pit_state* p = &s->pit;
	if (p->pending != 0)
	{
		const uint64_t cycles = p->pending;
		p->pending = 0;
		dos_pit_step(s, cycles);
	}
	// Channel 0 reaches zero once `counter` more ticks have accumulated,
	// counting the fraction of a tick already in the remainder.
	const uint64_t needed = (uint64_t)p->channel[0].counter * s->cpu_hz - p->remainder;
	p->due = (needed + DOS_PIT_FREQUENCY - 1) / DOS_PIT_FREQUENCY;
}

uint8_t dos_pit_read(dos_machine* s, uint16_t port)
{
	dos_pit_sync(s);
	dos_pit_state* p = &s->pit;
	const uint32_t index = port & 3u;
	if (index > 2)
	{
		return 0xff;
	}
	dos_pit_channel* c = &p->channel[index];

	const uint16_t value = c->latch_pending ? c->latched : (uint16_t)c->counter;
	uint8_t result;
	switch (c->access)
	{
	case 1: result = (uint8_t)value; break;
	case 2: result = (uint8_t)(value >> 8); break;
	default:
		result = c->read_high ? (uint8_t)(value >> 8) : (uint8_t)value;
		c->read_high = !c->read_high;
		if (!c->read_high)
		{
			c->latch_pending = false;
		}
		return result;
	}
	c->latch_pending = false;
	return result;
}

void dos_pit_write(dos_machine* s, uint16_t port, uint8_t value)
{
	dos_pit_sync(s);
	dos_pit_state* p = &s->pit;
	const uint32_t index = port & 3u;

	if (index == 3)
	{
		const uint32_t channel = (value >> 6) & 3u;
		if (channel == 3)
		{
			return; // read-back command, not modelled
		}
		dos_pit_channel* c = &p->channel[channel];
		const uint8_t access = (uint8_t)((value >> 4) & 3);
		if (access == 0)
		{
			c->latched = (uint16_t)c->counter;
			c->latch_pending = true;
			c->read_high = false;
			return;
		}
		c->access = access;
		c->mode = (uint8_t)((value >> 1) & 7);
		c->bcd = (value & 1) != 0;
		c->write_high = false;
		c->read_high = false;
		c->latch_pending = false;
		// A one-shot mode waits for its count; the periodic ones carry on until it comes.
		c->armed = c->mode != 0 && c->mode != 1;
		return;
	}

	dos_pit_channel* c = &p->channel[index];
	switch (c->access)
	{
	case 1: c->reload = (uint16_t)((c->reload & 0xff00) | value); break;
	case 2: c->reload = (uint16_t)((c->reload & 0x00ff) | (value << 8)); break;
	default:
		if (!c->write_high)
		{
			c->reload = (uint16_t)((c->reload & 0xff00) | value);
			c->write_high = true;
			return;
		}
		c->reload = (uint16_t)((c->reload & 0x00ff) | (value << 8));
		c->write_high = false;
		break;
	}
	c->counter = channel_period(c);
	c->armed = true;
	dos_pit_sync(s); // a new count moves when channel 0 is next due
	if (index == 2)
	{
		dos_sound_queue_write(s, 0x42, c->reload);
	}
}

void dos_pic_reset(dos_pic_state* p)
{
	memset(p, 0, sizeof *p);
	p->master.imr = 0xff;
	p->slave.imr = 0xff;
	p->master.base = 0x08;
	p->slave.base = 0x70;
}

// On the AT the master's IRQ 2 input is the slave's output, and what the bus calls IRQ 2 arrives as IRQ 9.
static uint32_t routed_irq(uint32_t irq)
{
	return irq == 2 ? 9 : irq;
}

void dos_pic_raise(dos_machine* s, uint32_t irq)
{
	irq = routed_irq(irq);
	if (irq < 8)
	{
		s->pic.master.irr = (uint8_t)(s->pic.master.irr | (1u << irq));
	}
	else
	{
		s->pic.slave.irr = (uint8_t)(s->pic.slave.irr | (1u << ((irq - 8) & 7)));
	}
}

void dos_pic_lower(dos_machine* s, uint32_t irq)
{
	irq = routed_irq(irq);
	if (irq < 8)
	{
		s->pic.master.irr = (uint8_t)(s->pic.master.irr & ~(1u << irq));
	}
	else
	{
		s->pic.slave.irr = (uint8_t)(s->pic.slave.irr & ~(1u << ((irq - 8) & 7)));
	}
}

// The highest-priority request a chip has ready, in *irq: false when there is none, or one in service blocks it.
static bool highest_pending(const dos_pic_chip* chip, uint32_t* irq)
{
	const uint8_t ready = (uint8_t)(chip->irr & ~chip->imr);
	for (uint32_t i = 0; i < 8; ++i)
	{
		const uint8_t bit = (uint8_t)(1u << i);
		if ((chip->isr & bit) != 0)
		{
			return false; // in service blocks lower priority
		}
		if ((ready & bit) != 0)
		{
			*irq = i;
			return true;
		}
	}
	return false;
}

// The master's requests, with IRQ 2 raised while the slave, cascaded onto it, has a request of its own ready.
static uint8_t master_requests(const dos_pic_state* p)
{
	uint32_t slave = 0;
	return (uint8_t)((p->master.irr & ~0x04u) | (highest_pending(&p->slave, &slave) ? 0x04u : 0x00u));
}

bool dos_pic_pending_vector(dos_machine* s, uint8_t* vector)
{
	// IRQ 2 on the master is the slave's output: it is requested exactly when the slave has a request ready.
	dos_pic_chip master_chip = s->pic.master;
	master_chip.irr = master_requests(&s->pic);
	uint32_t master = 0;
	if (!highest_pending(&master_chip, &master))
	{
		return false;
	}
	if (master != 2)
	{
		*vector = (uint8_t)(s->pic.master.base + master);
		return true;
	}

	uint32_t slave = 0;
	(void)highest_pending(&s->pic.slave, &slave);
	*vector = (uint8_t)(s->pic.slave.base + slave);
	return true;
}

void dos_pic_acknowledge(dos_machine* s, uint8_t vector)
{
	if (vector >= s->pic.slave.base && vector < s->pic.slave.base + 8)
	{
		const uint32_t irq = (uint32_t)(vector - s->pic.slave.base);
		s->pic.slave.irr = (uint8_t)(s->pic.slave.irr & ~(1u << irq));
		if (!s->pic.slave.auto_eoi)
		{
			s->pic.slave.isr = (uint8_t)(s->pic.slave.isr | (1u << irq));
		}
		if (!s->pic.master.auto_eoi)
		{
			s->pic.master.isr = (uint8_t)(s->pic.master.isr | 0x04);
		}
		return;
	}
	if (vector < s->pic.master.base || vector > s->pic.master.base + 7)
	{
		return;
	}
	const uint32_t irq = (uint32_t)(vector - s->pic.master.base);
	s->pic.master.irr = (uint8_t)(s->pic.master.irr & ~(1u << irq));
	if (!s->pic.master.auto_eoi)
	{
		s->pic.master.isr = (uint8_t)(s->pic.master.isr | (1u << irq));
	}
}

// An end of interrupt: for the level given when it is specific, else for the highest in service.
static void end_of_interrupt(dos_pic_chip* chip, bool specific, uint32_t level)
{
	if (specific)
	{
		chip->isr = (uint8_t)(chip->isr & ~(1u << (level & 7)));
		return;
	}
	for (uint32_t i = 0; i < 8; ++i)
	{
		const uint8_t bit = (uint8_t)(1u << i);
		if ((chip->isr & bit) != 0)
		{
			chip->isr = (uint8_t)(chip->isr & ~bit);
			return;
		}
	}
}

static void write_chip(dos_pic_chip* chip, uint16_t port, uint8_t value)
{
	if ((port & 1) == 0)
	{
		if ((value & 0x10) != 0)
		{
			chip->init_step = 1;
			chip->imr = 0;
			chip->isr = 0;
			return;
		}
		if ((value & 0x08) != 0)
		{
			chip->read_isr = (value & 0x03) == 0x03;
			return;
		}
		if ((value & 0x20) != 0)
		{
			end_of_interrupt(chip, (value & 0x40) != 0, value & 7u);
		}
		return;
	}

	switch (chip->init_step)
	{
	case 1:
		chip->base = (uint8_t)(value & 0xf8);
		chip->init_step = 2;
		break;
	case 2: chip->init_step = 3; break;
	case 3:
		chip->auto_eoi = (value & 0x02) != 0;
		chip->init_step = 0;
		break;
	default: chip->imr = value; break;
	}
}

uint8_t dos_pic_read(dos_machine* s, uint16_t port)
{
	const bool master = port < 0xa0;
	const dos_pic_chip* chip = master ? &s->pic.master : &s->pic.slave;
	if ((port & 1) != 0)
	{
		return chip->imr;
	}
	if (chip->read_isr)
	{
		return chip->isr;
	}
	return master ? master_requests(&s->pic) : chip->irr;
}

void dos_pic_write(dos_machine* s, uint16_t port, uint8_t value)
{
	write_chip(port < 0xa0 ? &s->pic.master : &s->pic.slave, port, value);
}

void dos_kbd_push_scancode(dos_machine* s, uint8_t code)
{
	dos_keyboard_controller* k = &s->kbd;
	if (k->queue_count >= sizeof k->queue)
	{
		return;
	}
	k->queue[k->queue_count++] = code;
	k->status = (uint8_t)(k->status | 0x01);
	dos_pic_raise(s, 1);
}

uint8_t dos_kbd_read(dos_machine* s, uint16_t port)
{
	dos_keyboard_controller* k = &s->kbd;
	if (port == 0x64)
	{
		return k->status;
	}

	if (k->queue_count > 0)
	{
		k->output = k->queue[0];
		--k->queue_count;
		memmove(k->queue, k->queue + 1, k->queue_count);
		if (k->queue_count == 0)
		{
			// The controller drops IRQ 1 once its output buffer is empty.
			k->status = (uint8_t)(k->status & ~0x01);
			dos_pic_lower(s, 1);
		}
		else
		{
			dos_pic_raise(s, 1);
		}
	}
	return k->output;
}

void dos_kbd_write(dos_machine* s, uint16_t port, uint8_t value)
{
	dos_keyboard_controller* k = &s->kbd;
	if (port == 0x64)
	{
		k->command = value;
		k->command_pending = true;
		return;
	}
	if (k->command_pending)
	{
		k->command_pending = false;
		return;
	}
	// Commands the keyboard itself answers: acknowledge everything.
	if (value == 0xff || value == 0xf4 || value == 0xf5 || value == 0xed)
	{
		k->queue_count = 0;
		dos_kbd_push_scancode(s, 0xfa);
	}
}
