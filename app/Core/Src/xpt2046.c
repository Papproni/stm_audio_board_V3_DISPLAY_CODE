/*
 * xpt2046.c
 *
 *  Created on: Jan 6, 2020
 *      Author: Kotetsu Yamamoto
 *      Copyright [Kotetsu Yamamoto]

I refer https://github.com/PaulStoffregen/XPT2046_Touchscreen/blob/master/XPT2046_Touchscreen.cpp

from Original source:

 * Copyright (c) 2015, Paul Stoffregen, paul@pjrc.com
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice, development funding notice, and this permission
 * notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#include "xpt2046.h"

#define T_IRQ XPT2046_ReadIRQ()
#define T_CS_ON XPT2046_SetCS()
#define T_CS_OFF XPT2046_ResetCS()

#define READ_TIMES 	5
#define LOST_VAL 	1
#define ERR_RANGE 50
#define Z_THRESHOLD     400   // pressure (Z) needed to count as "finger down". Raise if light/no-touch still triggers; lower if firm presses stop registering.
#define Z_THRESHOLD_INT	75
#define MSEC_THRESHOLD  3
#define PRESS_DEBOUNCE  2     // require this many consecutive "finger down" samples before reporting a touch (drops single-sample EMI/mechanical ghost taps)
// Spacing between two XPT2046 reads inside one sweep, in ms.
// 0 = the whole sweep runs inline inside a single XPT2046_Update call
// (~0.4 ms worst case, finger-down): touch state refreshes every GUI
// tick and nothing blocks. Any value > 0 tick-quantizes the sweep
// instead - each sampleTouch call completes at most one read because
// the conversion window spans the tick gap - so a finger-down sweep
// needs ~10 calls and press/release reporting gets several times
// slower. The old blocking code used 6 ms here (tuned empirically on
// this EMI-heavy board); raise it ONLY if reads prove noisy, and note
// that if spacing is truly needed, driving the stepper from a timer
// ISR beats a large value here.
#define XPT2046_CONV_DELAY_MS 0

extern SPI_HandleTypeDef hspi1;
extern void Error_Handler(void);
static uint8_t XPT2046_initilazed = 0;


static void XPT2046_SetCS(void)
{
	HAL_GPIO_WritePin(T_CS_GPIO_Port, T_CS_Pin, GPIO_PIN_SET);
}

static void XPT2046_ResetCS(void)
{
	HAL_GPIO_WritePin(T_CS_GPIO_Port, T_CS_Pin, GPIO_PIN_RESET);
}

static void XPT2046_Write_Byte(uint8_t num)
{
	hspi1.Instance->CR2 &= ~(SPI_DATASIZE_16BIT); // Set 8 bit mode
//	__HAL_SPI_ENABLE(&hspi1);
	if (HAL_SPI_Transmit(&hspi1, &num, 1, 1000) != HAL_OK) {
		Error_Handler();
	}
//	__HAL_SPI_DISABLE(&hspi1);
}

// --- Non-blocking touch sweep state machine -------------------------------
// A "sweep" is the sequence of XPT2046 reads producing one (x, y, z) sample.
// It used to run to completion inside XPT2046_Update with a HAL_Delay(6)
// between reads: up to ~54 ms of blocking per GUI tick. Now each tick
// advances the machine by the reads whose conversion window has elapsed;
// the individual SPI transfers are a few tens of us and stay inline.
// Between sweeps the last established touch state is re-reported every tick
// so TouchGFX never sees a spurious release (sampleTouch must stay true for
// every tick the finger is on the pad).

typedef enum {
	TS_PHASE_IDLE = 0,	// no sweep running
	TS_PHASE_SEND,		// CS low + command byte out; conversion window starts
	TS_PHASE_RECV,		// window elapsed: clock in 16 bits, CS high
	TS_PHASE_DECIDE,	// Z1/Z2 done: append axis reads or skip them
	TS_PHASE_DONE		// sweep finished; finalized outside the stepper
} TS_Phase_t;

static struct {
	TS_Phase_t phase;
	uint8_t  plan[10];		// command bytes of the current sweep
	uint8_t  plan_len;
	uint8_t  step;			// index of the next plan entry to send
	uint16_t vals[10];		// 12-bit result per plan entry
	uint32_t window_tick;	// earliest tick the pending read may be clocked in
	uint32_t ptime;			// tick of the last completed sweep (rate gate)
	uint8_t  press_count;	// consecutive-samples debounce counter
	uint8_t  report;		// last sweep established an active touch
	uint16_t last_x;		// held coordinates re-reported between sweeps
	uint16_t last_y;
} xpt;

// Clock in one 16-bit conversion result. Call with CS already low and the
// conversion window elapsed. Returns the 12-bit raw value (old Read_AD math).
static uint16_t XPT2046_ReceiveRaw(void)
{
	uint8_t num[2];

	hspi1.Instance->CR2 |= SPI_DATASIZE_16BIT; // Set 16 bit mode
	if (HAL_SPI_Receive(&hspi1, num, 1, 1000) != HAL_OK) {
		Error_Handler();
	}
	T_CS_ON;

	uint16_t ret = (uint16_t)num[0] << 8 | num[1];
	ret >>= 3;
	ret &= (1<<12)-1;

	return ret;
}

static int16_t besttwoavg( int16_t x , int16_t y , int16_t z ) {
  int16_t da, db, dc;
  int16_t reta = 0;
  if ( x > y ) da = x - y; else da = y - x;
  if ( x > z ) db = x - z; else db = z - x;
  if ( z > y ) dc = z - y; else dc = y - z;

  if ( da <= db && da <= dc ) reta = (x + y) >> 1;
  else if ( db <= da && db <= dc ) reta = (x + z) >> 1;
  else reta = (y + z) >> 1;   //    else if ( dc <= da && dc <= db ) reta = (x + y) >> 1;

  return (reta);
}

void XPT2046_Init(void)
{
	XPT2046_initilazed = 1;
}

// Re-report the established touch state on ticks where no sweep completed.
// TouchGFX requires sampleTouch to keep reporting an active touch (held
// coordinates) for every tick the finger stays on the pad, otherwise its
// debounce emits a spurious RELEASED mid-press.
static void XPT2046_ReportHeld(uint16_t *x, uint16_t *y)
{
	if (xpt.report) {
		*x = xpt.last_x;
		*y = xpt.last_y;
	}
}

// Finish a completed sweep: pressure debounce + axis averaging, same
// arithmetic as the old blocking implementation.
static void XPT2046_FinalizeSweep(uint16_t *x, uint16_t *y, uint32_t now)
{
	int16_t data[6];
	int32_t z = (int32_t)xpt.vals[0] + 4095 - (int32_t)xpt.vals[1];

	if (xpt.plan_len == 9) {
		// finger-down sweep: dummy + 4 axis samples, then the final X/Y
		data[0] = xpt.vals[3];
		data[1] = xpt.vals[4];
		data[2] = xpt.vals[5];
		data[3] = xpt.vals[6];
		data[4] = xpt.vals[7];
		data[5] = xpt.vals[8];
	} else {
		data[0] = data[1] = data[2] = data[3] = 0;
		data[4] = xpt.vals[2];
		data[5] = xpt.vals[3];
	}

	xpt.ptime = now;
	if (z < 0) z = 0;

	// Debounce the "finger down" decision: only report a touch once it has been
	// present for PRESS_DEBOUNCE consecutive samples. A single noisy sample (EMI
	// from the audio circuitry, or the top film briefly touching the bottom layer)
	// no longer becomes a phantom tap; a real finger stays down for many samples
	// so this only adds ~PRESS_DEBOUNCE sweeps of press latency. Decay (not full
	// reset): one glitchy sample mid-touch won't drop the state.
	if (z >= Z_THRESHOLD) {
		if (xpt.press_count < PRESS_DEBOUNCE) xpt.press_count++;
	} else {
		if (xpt.press_count > 0) xpt.press_count--;
	}

	xpt.last_x = (uint16_t)besttwoavg( data[0], data[2], data[4] );
	xpt.last_y = (uint16_t)besttwoavg( data[1], data[3], data[5] );

	if (xpt.press_count >= PRESS_DEBOUNCE) {
		xpt.report = 1;
		*x = xpt.last_x;
		*y = xpt.last_y;
	} else {
		xpt.report = 0;
	}

	xpt.phase = TS_PHASE_IDLE;
}

// Non-blocking: advances the touch sweep state machine as far as timing
// allows and returns. *x/*y are written only when an active touch is
// established; otherwise the caller's pre-filled sentinels stay, which
// XPT2046_IsReasonable() rejects as "no touch".
void XPT2046_Update(uint16_t *x, uint16_t *y)
{
	uint32_t now = HAL_GetTick();

	if (XPT2046_initilazed == 0) {
		return;
	}

	if (xpt.phase == TS_PHASE_IDLE) {
		if ((now - xpt.ptime) < MSEC_THRESHOLD) {
			XPT2046_ReportHeld(x, y);
			return;
		}
		// Start a new sweep: pressure samples Z1/Z2 first; the axis reads are
		// appended once Z is known (skipped entirely when no finger is down).
		xpt.plan[0] = 0xb1; // z1
		xpt.plan[1] = 0xc1; // z2
		xpt.plan_len = 2;
		xpt.step = 0;
		xpt.phase = TS_PHASE_SEND;
	}

	// Every inline SPI step is a few tens of us; anything waiting on a
	// conversion window returns and resumes on a later tick - no HAL_Delay.
	while (xpt.phase != TS_PHASE_DONE) {
		if (xpt.phase == TS_PHASE_SEND) {
			T_CS_OFF;
			XPT2046_Write_Byte(xpt.plan[xpt.step]);
			xpt.window_tick = HAL_GetTick() + XPT2046_CONV_DELAY_MS;
			xpt.phase = TS_PHASE_RECV;
			continue;
		}
		if (xpt.phase == TS_PHASE_RECV) {
			if ((int32_t)(HAL_GetTick() - xpt.window_tick) < 0) {
				break; // window not elapsed yet; resume on a later tick
			}
			xpt.vals[xpt.step] = XPT2046_ReceiveRaw();
			xpt.step++;
			if (xpt.step == 2 && xpt.plan_len == 2) {
				xpt.phase = TS_PHASE_DECIDE;
			} else if (xpt.step < xpt.plan_len) {
				xpt.phase = TS_PHASE_SEND;
			} else {
				xpt.phase = TS_PHASE_DONE;
			}
			continue;
		}
		if (xpt.phase == TS_PHASE_DECIDE) {
			int32_t z = (int32_t)xpt.vals[0] + 4095 - (int32_t)xpt.vals[1];
			if (z >= Z_THRESHOLD) {
				xpt.plan[2] = 0x91; // dummy 1st X measure
				xpt.plan[3] = 0x91;
				xpt.plan[4] = 0xd1;
				xpt.plan[5] = 0x91;
				xpt.plan[6] = 0xd1;
				xpt.plan[7] = 0x91;
				xpt.plan[8] = 0xd0;
				xpt.plan_len = 9;
			} else {
				// no finger: skip the axis burst, keep only the final X/Y
				xpt.plan[2] = 0x91;
				xpt.plan[3] = 0xd0;
				xpt.plan_len = 4;
			}
			xpt.phase = TS_PHASE_SEND;
			continue;
		}
		break; // defensive: unknown phase
	}

	if (xpt.phase == TS_PHASE_DONE) {
		XPT2046_FinalizeSweep(x, y, now);
		return;
	}

	XPT2046_ReportHeld(x, y);
}

uint8_t XPT2046_IsReasonable(uint16_t x, uint16_t y)
{
	if (x >= XPT_XMIN && x <= XPT_XMAX && y >= XPT_YMIN && y <= XPT_YMAX) {
		return 1;
	}
	return 0;
}
