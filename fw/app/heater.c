/*
 * The power input and the heater, as the stock application V3.02 drives them (docs/mhp50.md 4, 7):
 *   - the input is chosen once at boot from the raw codes of PC3 (DC jack) and PA2 (USB-C), and PC6 or PC7 closes its
 *     switch (pwr_select_input 0x08016DF8);
 *   - the heater is PWM on PB1 from TIM3 channel 4, PWM mode 1, 96 MHz / 3 (PSC = 2) / 320 = 100 kHz (heater_hw_init
 *     0x0801C238, heater_tim3_init 0x0801DD68), on in bursts counted down in SysTick (heater_ontime_tick_1ms
 *     0x0801C3D8); PB13 is high from the start of a burst through the first half of the resistance measurement after
 *     it (plate_rmeas_after_pulse 0x08015CF0); PD4 toggles every 10 ms in SysTick, heating or not (SysTick_Handler
 *     0x080257F0);
 *   - before the first burst the resistance is measured in idle, after a short pulse at CCR4 = 5 (plate_rmeas
 *     0x08025320, heater_test_pulse 0x080168BC);
 *   - the duty holds the power to the input's limit (heater_calc_duty_limit 0x080164BC, plate_current_from_power
 *     0x0801DAB8, heater_set_pwm_percent 0x0801C39C), again after VIN has been sampled under load (plate_vin_sampling
 *     0x0801DC80, pwr_vin_peak_track 0x08016888, pwr_update_duty_limit 0x080168F8).
 * A soldering iron adapter (SA80 to SA245) heats the same way, with the tip's own resistance measurement
 * (adapter_rmeas 0x08025400), its own power model - the power of the tip is quadratic in the duty - and a power limit
 * of its class on top of the input's (heater_calc_duty_limit 0x080164BC, the adapter branch).
 * The limit of a plate's power comes from the input: the DC power setting on the jack
 * (36..150 W, 90 W by default, as the stock's DC_PwrMax), the USB-PD contract on USB-C, where the stock has no
 * limit of its own because it does not heat from PD at all. The stock's
 * float arithmetic of the duty limit is in integers with the same truncations, except Vref = peak * 1.005 (see
 * heater_vin_sampling).
 *
 * The stock leaves PB1 in its alternate function with CCR4 = 0 and PB13 high from boot on; here the heater is off
 * outside a burst and the measurements: CCR4 = 0, PB1 a GPIO output at 0, PB13 = 0.
 *
 * SysTick ends a burst on its own, so a burst keeps its length while the main loop waits; it reconfigures PB1 only in
 * HEATER_BURST, and the main loop only outside it, so the two never modify GPIOB->CFGLR at the same time.
 */

#include "heater.h"
#include "adc.h"
#include "board.h"
#include "log.h"
#include "module.h"
#include "pd.h"
#include "regulator.h"
#include "settings.h"

#define PIN_PWM             1               /* PB1, TIM3_CH4 */
#define PIN_ENABLE          13              /* PB13 */
#define PIN_TOGGLE          4               /* PD4 */
#define PIN_SWITCH_DC       6               /* PC6 */
#define PIN_SWITCH_USB      7               /* PC7 */

/* 96 MHz / (PWM_PSC + 1) / PWM_PERIOD = 100 kHz; the compare value is the duty times PWM_PERIOD / 100. */
#define PWM_PSC             2u
#define PWM_PERIOD          320u
#define DUTY_MAX_PCT        96u
#define DUTY_NO_R_PCT       20u             /* heater_calc_duty_limit with no resistance known */

#define TOGGLE_MS           10u

/*
 * mV = code * scale >> 16, and the DC jack has a zero of its own on top of that. The stock takes 3300 / 4096 * 10
 * for both inputs (0x80E80, 8.057 mV a code), but on the DC jack that reads 26.29 V where a lab supply gives
 * 23.99 V - 10 % high; the power of a plate goes as the square of the voltage, so a plate set to 90 W took 72 W of
 * it. Two points measured against an OWON SPM3103 on the owner's bench plate - 23.990 V at code 3279.5 and
 * 12.000 V at code 1636 - give 7.2954 mV a code and 65 mV at zero, and both points come back inside a millivolt.
 * The USB-C input has a divider of its own and no measurement yet, so it keeps the stock number.
 */
#define VIN_SCALE_DC        0x74BA0u        /* 7.2954 mV a code */
#define VIN_ZERO_DC_MV      65u
#define VIN_SCALE_USB       0x80E80u
#define VIN_SAMPLES         5u
#define VIN_SAMPLE_MS       100u            /* a sample comes more than this long after the previous one */

#define RMEAS_WAIT_MS       30u
#define ADAPTER_V1_WAIT_MS  40u             /* the adapter's first wait: the pulse, then V1 */
#define R_MIN_COHM          200u
#define R_MAX_COHM          1000u
#define V1_OFFSET_MAX       100u            /* from this code on V1 is not taken off */
#define TEST_PULSE_COMPARE  5u              /* heater_test_pulse: CCR4 = 5, 1.6 % */
#define TEST_PULSE_US       10u             /* its busy loop of 10 x 19 counts, about 1000 cycles at 96 MHz */

static uint8_t source;
static volatile uint8_t phase;              /* enum heater_phase; HEATER_BURST -> HEATER_RMEAS in SysTick */
static volatile uint32_t ontime_ms;         /* what is left of the burst */
static volatile uint32_t clock_ms;          /* counted in heater_tick_1ms, for the waits of the idle measurement */
static uint8_t toggle_ms;
static bool toggle_high;

static uint8_t duty_pct;
static uint16_t compare;                    /* CCR4 of a burst, 0x20000880 */
static uint16_t resistance;                 /* 0.01 ohm, 0x2000087E */

static uint16_t vin_peak_mv;                /* 0x20000840: the highest VIN sampled since boot, it only grows */
static bool vin_sampling;                   /* 0x2000098E */
static uint8_t vin_samples;
static uint32_t vin_sample_ms;

static uint8_t run_cls;                     /* the module class of the run: an adapter's, or MODULE_PLATE */

static uint8_t rmeas_state;                 /* 0x20000876 */
static uint32_t rmeas_ms;
static uint16_t rmeas_v1;

/*
 * What differs between the adapters. The power of a tip is P = [(1 - k) d^2 + k d] V^2 / R at the duty d, 0 to 1 -
 * the stock's model, k the share that goes linear. The resistance is
 *   V1c = V1 * m1 - c1,  R = (V2 - V1c) * k2 - c2     in 0.01 ohm,
 * the multipliers and constants times 10000 so that it runs in integers; V2 is read on PC5, on PB0 for the SA245,
 * whose V1c is the constant 34 (m1 = 0 stands for it, and V1 is not read). r_min and r_max, 0.01 ohm, are the
 * window in which the stock accepts the tip at the start (docs/mhp50.md 5); the window of the protection during the
 * run is the wider 2.00-7.00 ohm of adapter_fault_flags, kept by the regulator.
 */
struct adapter_model {
    uint8_t k_pct;                          /* k, percent */
    uint16_t cap_w;                         /* what the class takes whatever the input gives */
    int32_t m1, c1, k2, c2;
    uint8_t v2_channel;
    uint16_t r_min_cohm, r_max_cohm;        /* accepted at the start */
};

static const struct adapter_model adapter_models[] = {
    [MODULE_SA80]  = { 50,  36, 6688, 3225100, 2822, 1075400, ADC_CH_PC5, 400, 650 },
    [MODULE_SA115] = { 40,  30, 5490, 4831800, 1575,  880210, ADC_CH_PC5, 200, 650 },
    [MODULE_SA210] = { 25,  60, 5490, 4831800, 1575,  880210, ADC_CH_PC5, 200, 650 },
    [MODULE_SA245] = { 30, 140,    0, -340000, 1275,   43361, ADC_CH_PB0, 200, 650 },
};

static const struct adapter_model *model_of(uint8_t cls)
{
    return cls >= MODULE_SA80 && cls <= MODULE_SA245 ? &adapter_models[cls] : 0;
}

/* ---- Power input -------------------------------------------------------------------------------------------- */

/*
 * pwr_select_input: DC above USB closes PC6, USB above DC closes PC7, equal codes neither. force closes the switch
 * even when the comparison names the input already in use, which boot needs: the two pins come out of reset as
 * floating inputs, so the first call has to drive them whatever it decides.
 */
static void select_input(bool force)
{
    uint16_t dc = adc_read(ADC_CH_PC3);
    uint16_t usb = adc_read(ADC_CH_PA2);
    uint8_t want = dc > usb ? SOURCE_DC : usb > dc ? SOURCE_USB : SOURCE_NONE;

    if (!force && want == source) {
        return;
    }
    /* Both lines low before they become outputs: the two switches are never closed together, not even for an instant. */
    gpio_clear(GPIOC, PIN_SWITCH_DC);
    gpio_clear(GPIOC, PIN_SWITCH_USB);
    gpio_cfg(GPIOC, PIN_SWITCH_DC, GPIO_OUT_PP);
    gpio_cfg(GPIOC, PIN_SWITCH_USB, GPIO_OUT_PP);
    source = want;
    vin_peak_mv = 0;                        /* the peak belongs to the input that is going away */
    if (want == SOURCE_DC) {
        gpio_set(GPIOC, PIN_SWITCH_DC);
    } else if (want == SOURCE_USB) {
        gpio_set(GPIOC, PIN_SWITCH_USB);
    }
    log_printf("power: PC3 %u PA2 %u: %s, PC6 %lu PC7 %lu\n", dc, usb,
               source == SOURCE_DC ? "DC" : source == SOURCE_USB ? "USB-C" : "none",
               (GPIOC->OUTDR >> PIN_SWITCH_DC) & 1u, (GPIOC->OUTDR >> PIN_SWITCH_USB) & 1u);
}

/*
 * The stock chooses the input once in board_init and never again (docs/mhp50.md 4.1), so a DC jack switched on
 * afterwards does nothing until the plate is restarted. Here the same comparison runs again from the main loop and
 * an input that wins over the one in use takes over, break before make as above. The caller keeps it out of a run
 * and the phase is the second lock, so a burst and the measurement after it never lose their supply half way. The
 * idle measurement before the first burst is not covered by either: it runs in HEATER_IDLE and spins board_idle()
 * for 60 ms. What keeps it whole is that read_sensors() is the only caller of this and board_idle() never reaches
 * it, so do not call heater_check_input() from board_idle() or from a USB request.
 */
void heater_check_input(void)
{
    if (phase == HEATER_IDLE) {
        select_input(false);
    }
}

void heater_forget_vin_peak(void)
{
    vin_peak_mv = 0;
}

bool heater_input_can_heat(void)
{
    uint32_t mv, ma;

    if (source == SOURCE_DC) {
        return true;
    }
    return source == SOURCE_USB && pd_contract(&mv, &ma) && mv >= REGULATOR_VIN_MIN_MV;
}

unsigned heater_source(void)
{
    return source;
}

uint32_t heater_vin_mv(void)
{
    return source == SOURCE_DC ? ((uint32_t)adc_read(ADC_CH_PC3) * VIN_SCALE_DC >> 16) + VIN_ZERO_DC_MV
                               : (uint32_t)adc_read(ADC_CH_PA2) * VIN_SCALE_USB >> 16;
}

/*
 * The watts the input allows: the setting on the DC jack; on USB-C the power of the PD contract, which the PD
 * setting caps when it is not 0. Nothing at all on USB-C without a contract - the port gives 5 V at half an amp
 * there, and taking the DC setting for it would let a plate pull the power of a jack that is not plugged in.
 */
static uint32_t power_limit_w(void)
{
    uint32_t mv, ma, w, set;

    if (source != SOURCE_USB) {
        return (uint32_t)settings_get(SETTING_DC_POWER_W);
    }
    if (!pd_contract(&mv, &ma)) {
        return 0;
    }
    w = mv * ma / 1000000u;                 /* at most 20000 mV x 5000 mA, which fits */
    set = (uint32_t)settings_get(SETTING_PD_POWER_W);
    return set != 0 && set < w ? set : w;
}

uint32_t heater_power_limit_w(uint8_t cls)
{
    const struct adapter_model *m = model_of(cls);
    uint32_t w = power_limit_w();

    return m != 0 && m->cap_w < w ? m->cap_w : w;
}

/*
 * What the plate takes while a burst is on: the full power of the input across it, V^2 / R, times the duty the
 * power limit allows. The regulator gives a burst for part of its period, so what the plate takes over a period is
 * this times regulator_output_pct() - that is the number the screen shows (show_power() in main.c), because this
 * one alone would read 0 for most of a second of holding a temperature. 0 while the resistance is not known.
 * V is at most 26 V here, so V^2 in mV^2 is 676e6 and fits.
 */
uint32_t heater_power_w(void)
{
    uint32_t vin_mv, p_full;
    const struct adapter_model *m = model_of(run_cls);

    if (duty_pct == 0 || resistance == 0) {
        return 0;
    }
    vin_mv = heater_vin_mv();
    p_full = vin_mv * vin_mv / (10000u * (uint32_t)resistance);     /* mV^2 is W: V in mV, R in 0.01 ohm */
    if (m != 0) {                           /* (1 - k) d^2 + k d, d in percent: (Q D^2 + 100 K D) / 10^6 */
        return p_full * ((100u - m->k_pct) * duty_pct * duty_pct + 100u * m->k_pct * duty_pct) / 1000000u;
    }
    return p_full * duty_pct / 100u;
}

/* floor(sqrt(n)) by Newton's iteration, from above. */
static uint32_t isqrt(uint64_t n)
{
    uint64_t x = n, y = (n + 1u) / 2u;

    while (y < x) {
        x = y;
        y = (x + n / x) / 2u;
    }
    return (uint32_t)x;
}

/*
 * The duty of an adapter's tip that keeps it inside p_lim watts, percent, not clipped. The model
 * P = [(1 - k) d^2 + k d] V^2 / R solved for d, with g = P / V^2 in 1/ohm:
 *   d = 50 (sqrt(k^2 + 4 (1 - k) R g) - k) / (1 - k)    percent.
 * In integers, k as K percent and Q = 100 - K: R g = r * P * 10^4 / Vref^2 for r in 0.01 ohm and Vref in mV, the
 * radicand in units of 10^-8 is K^2 10^4 + 400 Q r P 10^8 / Vref^2, its root s is in units of 10^-4, and
 * d = (s - 100 K) / (2 Q). The numerator is at most 400 * 75 * 1000 * 140 * 10^8, which fits 64 bits.
 */
static uint32_t adapter_duty_pct(uint32_t k, uint32_t r_cohm, uint32_t p_lim_w, uint32_t vref_mv)
{
    uint64_t radicand;
    uint32_t s;

    if (vref_mv == 0) {
        return 0;
    }
    radicand = (uint64_t)k * k * 10000u
             + 400ull * (100u - k) * r_cohm * p_lim_w * 100000000ull / ((uint64_t)vref_mv * vref_mv);
    s = isqrt(radicand);
    return s > 100u * k ? (s - 100u * k) / (2u * (100u - k)) : 0u;
}

/*
 * The duty that keeps the plate inside the power limit, with the input at vref_mv:
 *   P_full = Vref^2 / R                            the plate at full duty
 *   duty = P_lim * 100 / P_full                    percent, at most 96
 * and 20 % while no resistance is known. An adapter's tip takes the root of its own model instead
 * (adapter_duty_pct), under the power limit of its class.
 *
 * The stock computes this through a current instead, and with a margin: I1 = I_lim * 1.0418 + 13.4 (0.01 A), which
 * is about 4 % plus a constant above the current the limit allows - a plate set to 90 W takes some 95 W of it at
 * 26 V. The screen now says what goes into the plate, so the number beside it has to be the truth: the duty comes
 * straight from the watts, and a plate set to 90 W takes 90 W. A division by zero gives 0.
 */
static void set_duty_limit(uint32_t vref_mv)
{
    const struct adapter_model *m = model_of(run_cls);
    uint32_t p_lim = heater_power_limit_w(run_cls);
    uint32_t pct = DUTY_NO_R_PCT;

    if (p_lim == 0) {
        pct = 0;                            /* the formula below floors at 13 %, and 0 W must mean off */
    } else if (resistance != 0 && m != 0) {
        pct = adapter_duty_pct(m->k_pct, resistance, p_lim, vref_mv);
    } else if (resistance != 0) {
        uint32_t v = vref_mv / 100u;        /* 0.1 V: v^2 is Vref^2 / 10000, against R in 0.01 ohm */
        uint32_t p_full = v * v / resistance;

        pct = p_full != 0 ? p_lim * 100u / p_full : 0u;
    }
    if (pct > DUTY_MAX_PCT) {
        pct = DUTY_MAX_PCT;
    }
    duty_pct = (uint8_t)pct;
    compare = (uint16_t)(pct * PWM_PERIOD / 100u);
}

void heater_begin(uint32_t vin_mv, uint8_t cls)
{
    run_cls = cls;
    set_duty_limit(vin_mv);
    heater_request_vin_sampling();
}

void heater_request_vin_sampling(void)
{
    vin_sampling = true;
    vin_samples = 0;
    vin_sample_ms = 0;
}

/*
 * plate_vin_sampling: the peak of 5 samples goes into the peak since boot, and the duty is set from that peak plus
 * 0.5 % (pwr_update_duty_limit), with the power the input allows. Vref = peak * 1005 / 1000:
 * the stock's double product peak * 1.005 truncates to 1 mV less when the peak is a multiple of 200 mV (312 of the
 * 327 such peaks from 200 to 65400 mV).
 */
void heater_vin_sampling(uint32_t now_ms)
{
    if (!vin_sampling || (vin_sample_ms != 0 && now_ms <= vin_sample_ms + VIN_SAMPLE_MS)) {
        return;
    }
    if (vin_samples < VIN_SAMPLES) {
        uint32_t vin = heater_vin_mv();

        vin_samples++;
        if (vin > vin_peak_mv) {
            vin_peak_mv = (uint16_t)vin;
        }
        vin_sample_ms = now_ms;
    } else {
        vin_sample_ms = 0;
        vin_samples = 0;
        vin_sampling = false;
        set_duty_limit((uint32_t)vin_peak_mv * 1005u / 1000u);
    }
}

/* ---- Heater ------------------------------------------------------------------------------------------------- */

static void pwm_on(void)
{
    gpio_cfg(GPIOB, PIN_PWM, GPIO_AF_PP);
    TIM3->CH4CVR = compare;
}

static void pwm_off(void)
{
    TIM3->CH4CVR = 0;
    gpio_clear(GPIOB, PIN_PWM);
    gpio_cfg(GPIOB, PIN_PWM, GPIO_OUT_PP);
}

void heater_init(void)
{
    RCC->APB2PCENR |= RCC_IOPBEN | RCC_IOPCEN | RCC_IOPDEN;
    RCC->APB1PCENR |= RCC_TIM3EN;

    select_input(true);

    gpio_clear(GPIOD, PIN_TOGGLE);
    gpio_cfg(GPIOD, PIN_TOGGLE, GPIO_OUT_PP);
    gpio_clear(GPIOB, PIN_ENABLE);
    gpio_cfg(GPIOB, PIN_ENABLE, GPIO_OUT_PP);
    gpio_clear(GPIOB, PIN_PWM);
    gpio_cfg(GPIOB, PIN_PWM, GPIO_OUT_PP);

    /* TIM3 from reset: counting up, PWM mode 1 on channel 4, active high, compare and period preloaded. */
    RCC->APB1PRSTR |= RCC_TIM3RST;
    RCC->APB1PRSTR &= ~RCC_TIM3RST;
    TIM3->PSC = PWM_PSC;
    TIM3->ATRLR = PWM_PERIOD - 1u;
    TIM3->CH4CVR = 0;
    TIM3->CHCTLR2 = TIM_OC4M_2 | TIM_OC4M_1 | TIM_OC4PE;
    TIM3->CCER = TIM_CC4E;
    TIM3->SWEVGR = TIM_UG;
    TIM3->CTLR1 = TIM_ARPE | TIM_CEN;
}

void heater_tick_1ms(void)
{
    clock_ms++;
    if (phase == HEATER_BURST) {
        if (ontime_ms == 0) {
            pwm_off();
            phase = HEATER_RMEAS;
        } else {
            ontime_ms--;
        }
    }
    if (++toggle_ms >= TOGGLE_MS) {
        toggle_ms = 0;
        if (toggle_high) {
            gpio_set(GPIOD, PIN_TOGGLE);
        } else {
            gpio_clear(GPIOD, PIN_TOGGLE);
        }
        toggle_high = !toggle_high;
    }
}

/* heater_off 0x0801731C: PB13 first, then the PWM. */
void heater_off(void)
{
    phase = HEATER_IDLE;
    ontime_ms = 0;
    gpio_clear(GPIOB, PIN_ENABLE);
    pwm_off();
    rmeas_state = 0;
}

/* plate_control_tick 0x0801C620, phase 0 with a burst to give. */
void heater_burst(uint32_t ms)
{
    rmeas_state = 0;
    ontime_ms = ms;
    pwm_on();
    gpio_set(GPIOB, PIN_ENABLE);
    phase = HEATER_BURST;
}

void heater_cut(void)
{
    ontime_ms = 0;
}

enum heater_phase heater_phase(void)
{
    return (enum heater_phase)phase;
}

/*
 * The resistance of both measurements, V1 the mean of 5 codes of PB0 with PB13 high, V2 with PB13 low:
 * R = (V2 - V1 + 8) * 100 / 771 in 0.01 ohm, or V2 * 100 / 771 when V1 is 100 or more. Valid is 2.00-10.00 ohm, as
 * plate_rmeas keeps it, anything else 0. The stock adds the previous V1 into the new one before dividing by 5; here V1
 * is the plain mean.
 */
static uint16_t resistance_of(int32_t v1, int32_t v2)
{
    int32_t r = v1 < (int32_t)V1_OFFSET_MAX ? (v2 - v1 + 8) * 100 / 771 : v2 * 100 / 771;

    return r >= (int32_t)R_MIN_COHM && r <= (int32_t)R_MAX_COHM ? (uint16_t)r : 0u;
}

/* At least ms milliseconds, serving the USB work in the meantime. */
static void wait_ms(uint32_t ms)
{
    uint32_t t0 = clock_ms;

    while (clock_ms - t0 < ms) {
        board_idle();
    }
}

/* heater_test_pulse: PB13 = 1, PB1 in its alternate function at CCR4 = 5 for about 10 us, PWM off. */
static void test_pulse(void)
{
    gpio_set(GPIOB, PIN_ENABLE);
    gpio_cfg(GPIOB, PIN_PWM, GPIO_AF_PP);
    TIM3->CH4CVR = TEST_PULSE_COMPARE;
    delay_us(TEST_PULSE_US);
    pwm_off();
}

/*
 * plate_rmeas with heater_test_pulse: the pulse, 30 ms later V1, PB13 = 0, 30 ms later V2. The stock steps through it
 * every 200 ms; here it is the 30 ms of each wait, longer only by what board_idle() takes. From HEATER_IDLE only.
 */
uint16_t heater_rmeas_idle(void)
{
    uint16_t v1;

    test_pulse();
    wait_ms(RMEAS_WAIT_MS);
    v1 = adc_read_avg5(ADC_CH_PB0);
    gpio_clear(GPIOB, PIN_ENABLE);
    wait_ms(RMEAS_WAIT_MS);
    resistance = resistance_of(v1, adc_read_avg5(ADC_CH_PB0));
    log_printf("heat: R in idle %u.%02u ohm (V1 %u)\n", resistance / 100u, resistance % 100u, v1);
    return resistance;
}

/*
 * adapter_rmeas, whole, as heater_rmeas_idle() does the plate's: V1 with the lines in LINES_TIP after the pulse, V2
 * with PB13 low and the lines in LINES_RES. The resistance of each class is a fit of V1 and V2 (adapter_models),
 * kept inside 2.00-10.00 ohm and with V2 below 4001, anything else 0; whether the tip is accepted to start is a
 * narrower question of its class, heater_adapter_r_accepted(). The idle, the pause
 * after a burst and the regulator's every-30-s measurement are all this one; it is not stepped, because the lines
 * must stay as it sets them, and the main loop's read_sensors() - the only other thing that sets them - is not
 * reached from board_idle().
 */
static uint16_t adapter_resistance_of(const struct adapter_model *m, uint16_t v1, uint16_t v2)
{
    int64_t v1c = (int64_t)v1 * m->m1 - m->c1;
    int64_t r = (((int64_t)v2 * 10000 - v1c) * m->k2 / 10000 - m->c2) / 10000;

    return v2 < 4001u && r >= (int64_t)R_MIN_COHM && r <= (int64_t)R_MAX_COHM ? (uint16_t)r : 0u;
}

bool heater_adapter_r_accepted(uint8_t cls, uint16_t r)
{
    const struct adapter_model *m = model_of(cls);

    return m != 0 && r >= m->r_min_cohm && r <= m->r_max_cohm;
}

uint16_t heater_rmeas_adapter(uint8_t cls)
{
    const struct adapter_model *m = model_of(cls);
    uint16_t v1 = 0, v2;

    if (m == 0) {
        resistance = 0;
        return 0;
    }
    /* SA245 has no V1 in its fit, so it gets no excitation either: whether the stock still pulses there is not
     * visible in its code (docs/mhp50.md 5.1), and this is our assumption. */
    if (m->m1 != 0) {
        module_lines_mode(LINES_TIP);
        test_pulse();
        wait_ms(ADAPTER_V1_WAIT_MS);
        v1 = adc_read_avg5(ADC_CH_PC5);
    }
    gpio_clear(GPIOB, PIN_ENABLE);
    module_lines_mode(LINES_RES);
    wait_ms(RMEAS_WAIT_MS);
    v2 = adc_read_avg5(m->v2_channel);
    resistance = adapter_resistance_of(m, v1, v2);
    rmeas_state = 0;
    phase = HEATER_IDLE;
    log_printf("heat: R of the tip %u.%02u ohm (V1 %u, V2 %u)\n", resistance / 100u, resistance % 100u, v1, v2);
    return resistance;
}

void heater_end_burst(void)
{
    gpio_clear(GPIOB, PIN_ENABLE);
    rmeas_state = 0;
    phase = HEATER_IDLE;
}

/* plate_rmeas_after_pulse: PB13 still high, 30 ms later V1; PB13 low, 30 ms later V2. */
bool heater_rmeas_step(uint32_t now_ms)
{
    if (rmeas_state == 0) {
        rmeas_ms = now_ms;
        rmeas_state = 1;
        return false;
    }
    if (now_ms - rmeas_ms < RMEAS_WAIT_MS) {
        return false;
    }
    if (rmeas_state == 1) {
        rmeas_v1 = adc_read_avg5(ADC_CH_PB0);
        gpio_clear(GPIOB, PIN_ENABLE);
        rmeas_ms = now_ms;
        rmeas_state = 2;
        return false;
    }

    resistance = resistance_of(rmeas_v1, adc_read_avg5(ADC_CH_PB0));
    rmeas_state = 0;
    phase = HEATER_IDLE;
    return true;
}

uint16_t heater_resistance(void)
{
    return resistance;
}

uint8_t heater_duty_pct(void)
{
    return duty_pct;
}
