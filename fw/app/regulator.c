/*
 * The plate's regulator, as the stock application V3.02 runs it (docs/mhp50.md 8). It keeps the rate of heating, not
 * the temperature: once a period of the subtype (3000 ms for BS50, AL50 and an unknown plate, 1500 ms for BS50_1 and
 * AL50_1, 500 ms for CP50; plate_vtable_init 0x0801C730, plate_control_tick 0x0801C620) it reads the plate, works out
 * the rate it wants (plate_rate_target 0x08014244) and the rate it got (plate_rate_measured 0x08026208), and a PID on
 * the difference (plate_rate_pid 0x0801C2AC, gains of plate_pid_gains 0x08022774) gives the next burst, 0-5000 ms.
 * The heater resistance is measured in idle before the first burst and after every burst (heater.c). Temperatures are
 * in 0.1 C, rates in 0.01 C/s.
 *
 * The stock computes the PID in float; here it is in integers, the gains times 100, and every term comes out as the
 * stock's truncation of its float product. The target is always reached on the stock's 5-s horizon: Heat sets no
 * deadline, and the setpoint of a profile already moves by time. The stock's reflow addition r* += r* (target - T) /
 * 1500 is not applied in a profile.
 *
 * The protections are checked every 200 ms, as app_status_200ms 0x08025884 does: those of plate_fault_flags
 * 0x0801DB7C, the tilt (tilt.c) and the supply dip below 4500 mV, which switches the heater off; the stock also drives
 * PC1 and restarts the application when VIN comes back, both left out. The stock's TIME OVER (HotOvrTim in Heat) is left out by the owner's choice: constant
 * temperature heats until it is stopped (docs/SPEC.md 1).
 */

#include "regulator.h"
#include "adc.h"
#include "heater.h"
#include "log.h"
#include "module.h"
#include "pd.h"
#include "settings.h"
#include "tilt.h"

#define TICK_MS             2u              /* the stock's task runs every 1.875 ms */
#define CHECK_MS            200u
#define BURST_MAX_MS        5000

#define HORIZON_MS          5000            /* the rate that reaches the target in 5 s */
#define RATE_MAX            2000            /* 20 C/s */

#define BOOST_RATE_MIN      80              /* the boost needs a wanted rate above 0.8 C/s */
#define BOOST_MARGIN_DC     120             /* and the plate 12.0 C below the boost limit */

#define RATE_TWO_CYCLES     20              /* below 0.2 C/s the rate is taken over two cycles */

#define I_BAND_LOW_DC       800             /* the integral counts from 80.0 C below the target */
#define I_BAND_HIGH_DC      80              /* to 8.0 C above it */
#define I_MIN               (-300)
#define I_MAX               2500

#define TC_OPEN_CODE        4000u
#define BODY_HOT_DC         800
#define VIN_DIP_MV          4500u           /* pwr_vin_below_4500 0x08016E74 */
#define R_OK_MIN_COHM       200u
#define R_OK_MAX_COHM       700u

struct gains {
    uint16_t period_ms;
    int16_t kp, ki, kd;                     /* times 100 */
};

/* plate_pid_gains, plate_vtable_init and the CP50 period of plate_control_tick, by subtype */
static const struct gains gains[] = {
    [PLATE_UNKNOWN] = { 3000, 3000, 100, 0 },
    [PLATE_BS50]    = { 3000, 3000, 100, 0 },
    [PLATE_AL50]    = { 3000, 3000, 100, 0 },
    [PLATE_BS50_1]  = { 1500, 200, 30, 0 },
    [PLATE_AL50_1]  = { 1500, 200, 30, 0 },
    [PLATE_CP50]    = { 500, 100, 15, 10 },
};

struct regulator {
    bool active, enabled, boost;
    uint8_t subtype;
    const struct gains *g;
    int16_t target_dc;                      /* 0x200009A6 */
    int16_t boost_dc;                       /* 0x200009A4, plate_boost_limit of the target */
    uint32_t last_ms;                       /* 0x200009BC, the last period */
    uint32_t tick_ms;

    /* plate_rate_measured: the last two points and whether there are two cycles behind */
    int16_t t1_dc, t0_dc;                   /* 0x200009AE, 0x200009AC */
    uint32_t t1_ms, t0_ms;                  /* 0x200009D0, 0x200009CC */
    bool two_cycles;                        /* 0x20000991 */

    /* plate_rate_pid */
    int32_t integral;                       /* 0x2000AA60 */
    int32_t e_prev;                         /* 0x2000AA4C */

    uint16_t pc5;                           /* 0x2000099E, the last mean code of PC5 */
    uint8_t output_pct;

    uint32_t check_ms;
    uint8_t bad_r, pc5_high, low_vin, body_hot; /* 0x20000993, 0x20000996, 0x20000994, 0x20000995 */
    uint8_t no_power;                       /* ours: checks in a row with an input that cannot heat */
};

static struct regulator reg;
static bool resample_vin = true;            /* 0x20000998: once after boot, VIN sampled again after a burst's R */

static int16_t boost_limit(int16_t target_dc)
{
    /* (target - 249.41) / 0.9474, truncated: the stock's doubles give the same for every target from -500.0 to 600.0 C */
    return (int16_t)(((int32_t)target_dc * 10000 - 2494100) / 9474);
}

enum regulator_fault regulator_start(uint8_t subtype, uint32_t now_ms)
{
    uint32_t vin = heater_vin_mv();
    uint32_t pd_mv = 0, pd_ma = 0;
    bool pd_live = pd_contract(&pd_mv, &pd_ma);
    int16_t xyz[3];
    uint16_t r;

    if (!heater_input_can_heat() || vin < REGULATOR_VIN_MIN_MV) {
        log_printf("heat refused: source %u, VIN %lu mV, PD contract %s, %lu mV\n", heater_source(),
                   (unsigned long)vin, pd_live ? "yes" : "no", (unsigned long)pd_mv);
        return REGULATOR_LOW_VOLTAGE;
    }
    /* With the tilt setting off the plate heats whatever the accelerometer says, or whether it answers at all. */
    if (settings_get(SETTING_TILT) != 0 && !tilt_read(xyz)) {
        log_printf("heat refused: the tilt sensor does not answer\n");
        return REGULATOR_NO_TILT;
    }
    heater_off();
    r = heater_rmeas_idle();
    if (r == 0) {
        log_printf("heat refused: no valid resistance in idle\n");
        return REGULATOR_NO_PLATE;
    }
    reg = (struct regulator){ 0 };
    reg.subtype = subtype <= PLATE_CP50 ? subtype : PLATE_UNKNOWN;
    reg.g = &gains[reg.subtype];
    reg.last_ms = now_ms - reg.g->period_ms;
    reg.tick_ms = now_ms - TICK_MS;
    reg.check_ms = now_ms;
    reg.enabled = true;
    reg.active = true;
    tilt_restart();
    heater_begin(vin);
    log_printf("heat: subtype %u, period %u ms, VIN %lu mV, R %u.%02u ohm, duty %u %%\n", reg.subtype,
               reg.g->period_ms, (unsigned long)vin, r / 100u, r % 100u, heater_duty_pct());
    return REGULATOR_OK;
}

void regulator_stop(void)
{
    heater_off();
    reg.active = false;
}

bool regulator_active(void)
{
    return reg.active;
}

void regulator_set_target(int16_t dc, bool boost, bool cut)
{
    reg.boost = boost;
    if (dc != reg.target_dc) {
        reg.target_dc = dc;
        reg.boost_dc = boost_limit(dc);
        if (cut) {
            heater_cut();
        }
    }
}

void regulator_enable(bool on)
{
    if (reg.enabled && !on) {
        heater_off();
        reg.output_pct = 0;
    }
    reg.enabled = on;
}

/* plate_rate_target after the deadline: (target - T) * 10000 / 5000, held to +-20 C/s. */
static int32_t rate_target(int32_t t_dc)
{
    int32_t r = (int16_t)((reg.target_dc - t_dc) * 10000 / HORIZON_MS);

    return r > RATE_MAX ? RATE_MAX : r < -RATE_MAX ? -RATE_MAX : r;
}

/*
 * plate_rate_measured: the rate over the last cycle; over the last two when there are two behind and the three points
 * zigzag or the rate is below 0.2 C/s.
 */
static int32_t rate_measured(int32_t t_dc, uint32_t now_ms)
{
    uint32_t t1_ms = reg.t1_ms;
    int32_t t1 = reg.t1_dc, t0 = reg.t0_dc;
    uint32_t dt = now_ms < t1_ms ? now_ms + ~t1_ms : now_ms - t1_ms;
    int32_t r = (int16_t)((t_dc - t1) * 10000 / (int32_t)dt);

    if (reg.two_cycles && (((t1 < t0 || t_dc < t1) && (t0 < t1 || t1 < t_dc)) || r < RATE_TWO_CYCLES)) {
        r = (int16_t)((t_dc - t0) * 10000 / (int32_t)(now_ms - reg.t0_ms));
    }
    reg.t0_dc = reg.t1_dc;
    reg.t1_dc = (int16_t)t_dc;
    reg.t0_ms = reg.t1_ms;
    reg.t1_ms = now_ms;
    if (!reg.two_cycles && t1_ms != 0) {
        reg.two_cycles = true;
    }
    return r;
}

/*
 * plate_rate_pid: e = r* - r; the integral counts only from 80.0 C below the target to 8.0 C above it (zeroed
 * outside), a negative e twice, within -300..2500; out = Kp e + Ki I + Kd (e - e_prev), each term truncated, within
 * 0..5000 ms.
 */
static int32_t pid(int32_t want, int32_t got, int32_t t_dc)
{
    int32_t e = want - got;
    int32_t out;

    if (t_dc < reg.target_dc - I_BAND_LOW_DC || t_dc > reg.target_dc + I_BAND_HIGH_DC) {
        reg.integral = 0;
    } else {
        reg.integral += e < 0 ? 2 * e : e;
        reg.integral = reg.integral < I_MIN ? I_MIN : reg.integral > I_MAX ? I_MAX : reg.integral;
    }
    out = reg.g->kp * e / 100 + reg.g->ki * reg.integral / 100 + reg.g->kd * (e - reg.e_prev) / 100;
    reg.e_prev = e;
    return out < 0 ? 0 : out > BURST_MAX_MS ? BURST_MAX_MS : out;
}

/* dc in tenths as text, "-12.3". */
static void put_dc(char *p, int32_t dc)
{
    char digits[12];
    unsigned n = 0;
    uint32_t u = dc < 0 ? 0u - (uint32_t)dc : (uint32_t)dc;

    digits[n++] = (char)('0' + u % 10u);
    digits[n++] = '.';
    u /= 10u;
    do {
        digits[n++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u != 0);
    if (dc < 0) {
        *p++ = '-';
    }
    while (n != 0) {
        *p++ = digits[--n];
    }
    *p = '\0';
}

/* plate_control_tick, phase 0, once the period is over: the plate read here, never during a burst. */
static void period(uint32_t now_ms)
{
    if (now_ms - reg.last_ms < reg.g->period_ms) {
        return;
    }

    int32_t ntc_dc = module_ntc_dc(adc_read_avg5(ADC_CH_PA3));
    uint16_t pc5 = adc_read_avg5(ADC_CH_PC5);
    int32_t t_dc = module_plate_dc(reg.subtype, pc5, ntc_dc);
    int32_t want = rate_target(t_dc);
    int32_t got;
    int32_t out;
    char t_text[12], target_text[12];

    reg.pc5 = pc5;
    if (reg.boost && want > BOOST_RATE_MIN && t_dc + BOOST_MARGIN_DC < reg.boost_dc) {
        want = RATE_MAX;
    }
    got = rate_measured(t_dc, now_ms);
    out = pid(want, got, t_dc);
    reg.last_ms = now_ms;
    reg.output_pct = (uint8_t)(out >= reg.g->period_ms ? 100 : out * 100 / reg.g->period_ms);

    put_dc(t_text, t_dc);
    put_dc(target_text, reg.target_dc);
    log_printf("reg: T %s set %s r* %ld r %ld burst %ld ms R %u.%02u VIN %lu\n", t_text, target_text, (long)want,
               (long)got, (long)out, heater_resistance() / 100u, heater_resistance() % 100u,
               (unsigned long)heater_vin_mv());
    if (out >= 1) {
        heater_burst((uint32_t)out);
    }
}

void regulator_tick(uint32_t now_ms)
{
    if (!reg.active || !reg.enabled || now_ms - reg.tick_ms < TICK_MS) {
        return;
    }
    reg.tick_ms = now_ms;
    switch (heater_phase()) {
    case HEATER_IDLE:
        period(now_ms);
        break;
    case HEATER_BURST:
        heater_vin_sampling(now_ms);
        reg.pc5 = adc_read_avg5(ADC_CH_PC5);
        break;
    case HEATER_RMEAS:
        if (heater_rmeas_step(now_ms) && resample_vin) {
            resample_vin = false;
            heater_request_vin_sampling();
        }
        break;
    }
}

/*
 * app_status_200ms with plate_fault_flags and tilt_check: VIN below 4500 mV switches the heater off at once; else every
 * counter moves on every check, and the first fault in the stock's order is reported.
 */
enum regulator_fault regulator_check(uint32_t now_ms)
{
    bool no_plate = false, low = false, hot = false;
    uint32_t vin;
    uint16_t r;
    enum tilt_state tilt;

    if (!reg.active || now_ms - reg.check_ms < CHECK_MS) {
        return REGULATOR_OK;
    }
    reg.check_ms = now_ms;

    vin = heater_vin_mv();
    if (vin < VIN_DIP_MV) {
        heater_off();
        log_printf("reg: VIN %lu mV below 4500, heater off\n", (unsigned long)vin);
        return REGULATOR_LOW_VOLTAGE;
    }
    tilt = settings_get(SETTING_TILT) != 0 ? tilt_check() : TILT_OK;
    r = heater_resistance();
    if (r >= R_OK_MIN_COHM && r <= R_OK_MAX_COHM) {
        reg.bad_r = 0;
    } else if (reg.bad_r < 2u) {
        reg.bad_r++;
    } else {
        no_plate = true;
    }
    if (reg.pc5 <= TC_OPEN_CODE) {
        reg.pc5_high = 0;
    } else if (reg.pc5_high == 0) {
        reg.pc5_high = 1;
    } else {
        reg.pc5_high = 0;
        reg.pc5 = 0;
        no_plate = true;
    }
    if (vin >= REGULATOR_VIN_MIN_MV) {
        reg.low_vin = 0;
    } else if (reg.low_vin == 0) {
        reg.low_vin = 1;
    } else {
        low = true;
    }
    /*
     * The input itself can stop being able to heat while VBUS still stands: a PD contract lost mid-run leaves the
     * charger at its voltage, and the heater would quietly get a limit of zero watts while the screen says the run
     * goes on. Four checks in a row, which is 800 ms, so that a charger renegotiating its profile - up to
     * tPSTransition, 550 ms, with no contract in the meantime - does not stop the run.
     */
    if (heater_input_can_heat()) {
        reg.no_power = 0;
    } else if (reg.no_power < 3u) {
        reg.no_power++;
    } else {
        log_printf("reg: the input cannot heat any more, source %u\n", heater_source());
        low = true;
    }
    if (module_ntc_dc(adc_read_avg5(ADC_CH_PA3)) <= BODY_HOT_DC) {
        reg.body_hot = 0;
    } else if (reg.body_hot == 0) {
        reg.body_hot = 1;
    } else {
        hot = true;
    }
    return no_plate ? REGULATOR_NO_PLATE
         : tilt == TILT_OVER ? REGULATOR_OVER_TURN
         : hot ? REGULATOR_BODY_HOT
         : low ? REGULATOR_LOW_VOLTAGE
         : tilt == TILT_NO_SENSOR ? REGULATOR_NO_TILT
         : REGULATOR_OK;
}

uint8_t regulator_output_pct(void)
{
    return reg.output_pct;
}
