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
 * A soldering iron adapter has a regulator of its own beside this (adapter_pid 0x080227D0, adapter_fault_flags
 * 0x08026644): a PID on the temperature, not on the rate, whose output is the burst in milliseconds, 0-500, in a loop
 * that times itself instead of keeping a period. See adapter_cycle() below.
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

/* The adapter's regulator, all in 0.1 C. The PID's integral is kept times 10, so that the stock's e * 0.1 per
 * iteration loses nothing. */
#define A_BURST_MAX_MS      500
#define A_PAUSE_MS          40u             /* between a burst and the next reading */
#define A_R_PERIOD_MS       30000u          /* the resistance is measured this often, in that pause */
#define A_LOG_MS            1000u           /* the loop runs several times a second; one line of the log a second */
#define A_DEAD_ZONE         30              /* Kp is off inside +-3.0 C */
#define A_COUNT_BAND        30              /* above the target by more than 3.0 C an iteration is counted ... */
#define A_COUNT_LIMIT       10              /* ... and from the eleventh the integral is zeroed */
#define A_COUNT_RESET_BAND  100             /* above the target by more than 10.0 C the count starts over */
#define A_I_OFF_E           400             /* with the target 40.0 C away or more the integral does not grow */
#define A_I_MAX             30000           /* 3000 */
#define A_I_NEG_MIN         (-50)           /* -5 */
#define A_I_ZERO_BAND       50              /* above the target by more than 5.0 C the integral is zeroed and off */
#define A_KD_E_POS          10              /* Kd is off for e above 1.0 C and falling ... */
#define A_KD_E_NEG          (-6)            /* ... and for e below -0.6 C and rising */
#define A_OPEN_RUN          2               /* readings of PC5 above 4000 in a row */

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

/* adapter_pid's gains, times 100, by module class. */
struct adapter_gains {
    int16_t kp, ki, kd;
};

static const struct adapter_gains adapter_gains[] = {
    [MODULE_SA80]  = { 200, 350,  40 },
    [MODULE_SA115] = {  10,  50,  30 },
    [MODULE_SA210] = {  50,  30,  10 },
    [MODULE_SA245] = {  80,  10, 200 },
};

struct adapter_pid {
    int32_t integral;                       /* times 10 */
    int32_t e_prev;
    uint8_t count;                          /* iterations in a row with the tip above the target by 3.0 C or more */
    bool primed;                            /* e_prev holds an error */
};

struct regulator {
    bool active, enabled, boost;
    uint8_t cls;                            /* enum module_class */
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

    /* An adapter: the tip as read at rest, the PID, the loop's clock. Its pc5_high above counts fresh readings, not
     * 200-ms checks; its bad_r is not used, one bad measurement of R is a fault at once. */
    struct tip_reading tip;
    struct adapter_pid apid;
    uint32_t next_ms;                       /* the next reading is not due before this */
    uint32_t r_ms;                          /* the last measurement of R */
    uint32_t cycle_ms;                      /* the last reading, and the burst it gave, for output_pct */
    uint32_t last_burst_ms;
    uint32_t log_ms;
    enum regulator_fault fault;             /* what the last reading or measurement found, for regulator_check */
};

static struct regulator reg;
static bool resample_vin = true;            /* 0x20000998: once after boot, VIN sampled again after a burst's R */

static int16_t boost_limit(int16_t target_dc)
{
    /* (target - 249.41) / 0.9474, truncated: the stock's doubles give the same for every target from -500.0 to 600.0 C */
    return (int16_t)(((int32_t)target_dc * 10000 - 2494100) / 9474);
}

enum regulator_fault regulator_start(const struct module *m, uint32_t now_ms)
{
    uint32_t vin = heater_vin_mv();
    uint32_t pd_mv = 0, pd_ma = 0;
    bool pd_live = pd_contract(&pd_mv, &pd_ma);
    bool adapter = m->cls >= MODULE_SA80;
    int16_t xyz[3];
    uint16_t r;

    if (!heater_input_can_heat() || vin < REGULATOR_VIN_MIN_MV) {
        log_printf("heat refused: source %u, VIN %lu mV, PD contract %s, %lu mV\n", heater_source(),
                   (unsigned long)vin, pd_live ? "yes" : "no", (unsigned long)pd_mv);
        return REGULATOR_LOW_VOLTAGE;
    }
    /* With the tilt setting off the plate heats whatever the accelerometer says, or whether it answers at all. An
     * adapter has no tilt check. */
    if (!adapter && settings_get(SETTING_TILT) != 0 && !tilt_read(xyz)) {
        log_printf("heat refused: the tilt sensor does not answer\n");
        return REGULATOR_NO_TILT;
    }
    heater_off();
    r = adapter ? heater_rmeas_adapter(m->cls) : heater_rmeas_idle();
    if (adapter && !heater_adapter_r_accepted(m->cls, r)) {
        r = 0;                              /* outside the window of its class */
    }
    if (r == 0) {
        log_printf("heat refused: no valid resistance in idle\n");
        return adapter ? REGULATOR_NO_TIP : REGULATOR_NO_PLATE;
    }
    reg = (struct regulator){ 0 };
    reg.cls = m->cls;
    reg.subtype = m->subtype <= PLATE_CP50 ? m->subtype : PLATE_UNKNOWN;
    reg.g = &gains[reg.subtype];
    reg.last_ms = now_ms - reg.g->period_ms;
    reg.tick_ms = now_ms - TICK_MS;
    reg.check_ms = now_ms;
    reg.next_ms = now_ms;
    reg.r_ms = now_ms;
    reg.cycle_ms = now_ms;
    reg.log_ms = now_ms - A_LOG_MS;
    reg.enabled = true;
    reg.active = true;
    if (adapter) {
        module_adapter_read(reg.cls, &reg.tip);
    } else {
        tilt_restart();
    }
    heater_begin(vin, m->cls);
    if (adapter) {
        log_printf("heat: %s, VIN %lu mV, R %u.%02u ohm, duty %u %%\n", module_adapter_name(reg.cls),
                   (unsigned long)vin, r / 100u, r % 100u, heater_duty_pct());
    } else {
        log_printf("heat: subtype %u, period %u ms, VIN %lu mV, R %u.%02u ohm, duty %u %%\n", reg.subtype,
                   reg.g->period_ms, (unsigned long)vin, r / 100u, r % 100u, heater_duty_pct());
    }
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

/*
 * adapter_pid 0x080227D0: a PID on the temperature, e = target - T, in 0.1 C. The integral is kept for the iteration,
 * not for the time - as the stock's is - so a loop that runs faster winds it up faster. The gates, in the stock's
 * order:
 *   - above the target by more than 3.0 C an iteration is counted, and from the eleventh the integral is zeroed; above
 *     it by more than 10.0 C, or below it, the count starts over;
 *   - with e at 40.0 C or more the integral is off for this iteration; otherwise, with the count at 0, it takes
 *     e * 0.1 and stops at 3000;
 *   - above the target the integral is zeroed and off when it is by more than 5.0 C, else kept from below -5;
 *   - Kd is off for e above 1.0 C and falling, and for e below -0.6 C and rising; Kp inside +-3.0 C.
 * out = Kp e + Ki I + Kd (e - e_prev) in ms, held to 0-500; the sum comes out of one truncation, as the stock's float
 * sum is cast once. e_prev starts as the first error, so the first iteration has no step to differentiate.
 */
static int32_t adapter_pid(struct adapter_pid *p, const struct adapter_gains *g, int32_t target_dc, int32_t t_dc)
{
    int32_t e = target_dc - t_dc;
    bool kp_on = e > A_DEAD_ZONE || e < -A_DEAD_ZONE;
    bool ki_on = true, kd_on = true;
    int32_t out;

    if (!p->primed) {
        p->primed = true;
        p->e_prev = e;
    }
    if (t_dc > target_dc + A_COUNT_BAND) {
        if (p->count < 255u) {
            p->count++;
        }
        if (p->count > A_COUNT_LIMIT) {
            p->integral = 0;
        }
    }
    if (t_dc > target_dc + A_COUNT_RESET_BAND || t_dc < target_dc) {
        p->count = 0;
    }
    if (e >= A_I_OFF_E) {
        ki_on = false;
    } else if (p->count == 0) {
        p->integral += e;
        p->integral = p->integral > A_I_MAX ? A_I_MAX : p->integral;
    }
    if (t_dc > target_dc) {
        if (t_dc - target_dc > A_I_ZERO_BAND) {
            ki_on = false;
            p->integral = 0;
        } else if (p->integral < A_I_NEG_MIN) {
            p->integral = A_I_NEG_MIN;
        }
    }
    if ((e > A_KD_E_POS && e < p->e_prev) || (e < A_KD_E_NEG && e > p->e_prev)) {
        kd_on = false;
    }
    /* times 1000: Kp, Kd times 100 against e in 0.1 C, which is 10 of 1 C; Ki against the integral times 10 */
    out = ((kp_on ? g->kp * e * 10 : 0) + (ki_on ? g->ki * p->integral : 0)
           + (kd_on ? g->kd * (e - p->e_prev) * 10 : 0)) / 1000;
    p->e_prev = e;
    return out < 0 ? 0 : out > A_BURST_MAX_MS ? A_BURST_MAX_MS : out;
}

/*
 * What the loop does when a burst is over, or when there was none to give: the resistance, if 30 s have passed since
 * the last measurement of it, in place of the 40-ms pause; the pause otherwise. The stock reads the same R in three
 * checks 200 ms apart, so that one bad measurement of the 30 s stops the heating in 600 ms. Here the first bad one
 * does, at the next check: counting three measurements would keep heating on a power worked out from an old R for 90 s.
 * A good one asks for the duty limit to be worked out again from the new R, in the next burst, as the plate's path does
 * after its first measurement.
 */
static void adapter_pause(uint32_t now_ms)
{
    if (now_ms - reg.r_ms >= A_R_PERIOD_MS) {
        uint16_t r = heater_rmeas_adapter(reg.cls);

        reg.r_ms = now_ms;
        if (r >= R_OK_MIN_COHM && r <= R_OK_MAX_COHM) {
            heater_request_vin_sampling();
        } else if (reg.fault == REGULATOR_OK) {
            reg.fault = REGULATOR_NO_TIP;
        }
    } else {
        heater_end_burst();
    }
    reg.next_ms = now_ms + A_PAUSE_MS;
}

/*
 * One reading, one PID, one burst: the loop of adapter_pid's caller, from HEATER_IDLE. The tip is read at rest, and
 * the burst runs with the lines as the reading leaves them, in LINES_NTC. What the reading is is judged on the spot, one reading at a time, because the 200-ms checks would see the same
 * number several times between two readings:
 *   - PC5 above 4000 twice in a row is the open sensor of the stock, REGULATOR_TIP_OPEN;
 *   - ours, a tip below -40.0 C (TIP_SHORT: a shorted sensor reads far below any real temperature, and with no thermal
 *     mass to wait out the PID would give full bursts for ever) is the same REGULATOR_TIP_OPEN, at the first reading;
 *   - ours, a code above the top of the class's polynomial is REGULATOR_TIP_PEAK at once: the SA115 and the SA210 read
 *     lower above their code 2659 and 2783, so a tip running away would look like one cooling down and be given more
 *     power. 476 C and more, far above the 400 C of the setting, so no noise of the reading gets there.
 * A reading that is not a temperature gives no burst. regulator_check() takes the fault from here.
 */
static void adapter_cycle(uint32_t now_ms)
{
    int32_t out = 0;
    uint32_t span = now_ms - reg.cycle_ms;

    if ((int32_t)(now_ms - reg.next_ms) < 0 || reg.fault != REGULATOR_OK) {
        return;
    }
    module_adapter_read(reg.cls, &reg.tip);
    reg.pc5_high = reg.tip.state == TIP_FAULT ? reg.pc5_high + 1u : 0u;
    if (reg.pc5_high >= A_OPEN_RUN) {
        reg.fault = REGULATOR_TIP_OPEN;
    } else if (reg.tip.state == TIP_SHORT) {
        reg.fault = REGULATOR_TIP_OPEN;
    } else if (reg.tip.state == TIP_ABOVE_PEAK) {
        reg.fault = REGULATOR_TIP_PEAK;
    } else if (reg.tip.state == TIP_OK) {
        out = adapter_pid(&reg.apid, &adapter_gains[reg.cls], reg.target_dc, reg.tip.dc);
    }
    /* What the heater did over the cycle that ends now, for the watts on the screen; none before the first one. */
    reg.output_pct = span == 0 ? 0u : reg.last_burst_ms < span ? (uint8_t)(reg.last_burst_ms * 100u / span) : 100u;
    reg.cycle_ms = now_ms;
    reg.last_burst_ms = (uint32_t)out;

    if (now_ms - reg.log_ms >= A_LOG_MS) {
        char t_text[12], target_text[12], i_text[12];

        reg.log_ms = now_ms;
        put_dc(t_text, reg.tip.dc);
        put_dc(target_text, reg.target_dc);
        put_dc(i_text, reg.apid.integral);
        log_printf("reg: T %s set %s e %ld I %s n %u burst %ld ms R %u.%02u VIN %lu\n", t_text, target_text,
                   (long)(reg.target_dc - reg.tip.dc), i_text, reg.apid.count, (long)out,
                   heater_resistance() / 100u, heater_resistance() % 100u, (unsigned long)heater_vin_mv());
    }
    if (out >= 1 && reg.fault == REGULATOR_OK) {
        heater_burst((uint32_t)out);
    } else {
        adapter_pause(now_ms);
    }
}

static void adapter_tick(uint32_t now_ms)
{
    switch (heater_phase()) {
    case HEATER_IDLE:
        adapter_cycle(now_ms);
        break;
    case HEATER_BURST:
        heater_vin_sampling(now_ms);
        break;
    case HEATER_RMEAS:
        adapter_pause(now_ms);
        break;
    }
}

void regulator_tick(uint32_t now_ms)
{
    if (!reg.active || !reg.enabled || now_ms - reg.tick_ms < TICK_MS) {
        return;
    }
    reg.tick_ms = now_ms;
    if (reg.cls >= MODULE_SA80) {
        adapter_tick(now_ms);
        return;
    }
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
 * counter moves on every check, and the first fault in the stock's order is reported. An adapter has the supply
 * checks only, no tilt and no module NTC; what its tip and its R say was judged when they were read (adapter_cycle,
 * adapter_pause) and comes out here as reg.fault.
 */
enum regulator_fault regulator_check(uint32_t now_ms)
{
    bool no_plate = false, low = false, hot = false;
    bool adapter;
    uint32_t vin;
    uint16_t r;
    enum tilt_state tilt = TILT_OK;

    if (!reg.active || now_ms - reg.check_ms < CHECK_MS) {
        return REGULATOR_OK;
    }
    reg.check_ms = now_ms;
    adapter = reg.cls >= MODULE_SA80;

    vin = heater_vin_mv();
    if (vin < VIN_DIP_MV) {
        heater_off();
        log_printf("reg: VIN %lu mV below 4500, heater off\n", (unsigned long)vin);
        return REGULATOR_LOW_VOLTAGE;
    }
    if (!adapter) {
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
        if (module_ntc_dc(adc_read_avg5(ADC_CH_PA3)) <= BODY_HOT_DC) {
            reg.body_hot = 0;
        } else if (reg.body_hot == 0) {
            reg.body_hot = 1;
        } else {
            hot = true;
        }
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
    if (adapter && reg.fault != REGULATOR_OK) {
        heater_off();
        log_printf("reg: adapter fault %u, heater off\n", reg.fault);
        return reg.fault;
    }
    return no_plate ? REGULATOR_NO_PLATE
         : tilt == TILT_OVER ? REGULATOR_OVER_TURN
         : hot ? REGULATOR_BODY_HOT
         : low ? REGULATOR_LOW_VOLTAGE
         : tilt == TILT_NO_SENSOR ? REGULATOR_NO_TILT
         : REGULATOR_OK;
}

bool regulator_tip(struct tip_reading *r)
{
    if (!reg.active || reg.cls < MODULE_SA80) {
        return false;
    }
    *r = reg.tip;
    return true;
}

uint8_t regulator_output_pct(void)
{
    return reg.output_pct;
}
