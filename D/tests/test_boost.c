#include "boost.h"
#include "boost_params.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

static BoostFrame sample(float vin, float vout, float iout)
{
    return (BoostFrame){
        .vin = (uint16_t)(vin / VIN_V_PER_CODE + 0.5f),
        .vout = (uint16_t)(vout / VOUT_V_PER_CODE + 0.5f),
        .iout = (uint16_t)(iout / IOUT_A_PER_CODE + 0.5f),
    };
}

static Boost ready(BoostFrame frame)
{
    Boost boost;
    boost_init(&boost, &boost_nominal_calibration);
    for (unsigned i = 0; i < 8; ++i) {
        boost_step(&boost, &frame, BOOST_ENABLE, 0, true, false);
        assert(boost.ccr == 0);
    }
    assert(boost.state == BOOST_STANDBY);
    return boost;
}

static void enables_only_after_checks(void)
{
    const BoostFrame normal = sample(5.0f, 4.6f, 0.25f);
    const BoostFrame low = sample(4.4f, 4.0f, 0.25f);
    const BoostFrame precharged = sample(5.0f, 12.5f, 0.25f);
    Boost boost = ready(normal);
    boost_step(&boost, &normal, BOOST_ENABLE, 0, false, false);
    boost_step(&boost, &low, BOOST_ENABLE, 0, true, false);
    boost_step(&boost, &precharged, BOOST_ENABLE, 0, true, false);
    assert(boost.state == BOOST_STANDBY && boost.ccr == 0);
    boost_step(&boost, &normal, BOOST_ENABLE, 0, true, false);
    assert(boost.state == BOOST_SOFTSTART && boost.ccr == 0);
    const unsigned ticks = SOFTSTART_MS * CTRL_FREQ_HZ / 1000u;
    for (unsigned i = 0; i < ticks; ++i) {
        const float previous = boost.reference_v;
        boost_step(&boost, &normal, BOOST_NONE, boost.ccr, true, false);
        assert(boost.reference_v >= previous && boost.reference_v <= VOUT_SET_V);
        assert(boost.ccr <= PWM_CCR_MAX);
    }
    assert(boost.state == BOOST_RUN && boost.reference_v == VOUT_SET_V);
    boost_step(&boost, &normal, BOOST_STOP, boost.ccr, true, false);
    assert(boost.state == BOOST_STANDBY && boost.ccr == 0);
}

static void faults_latch_and_recovery_requires_a_new_enable(void)
{
    const BoostFrame normal = sample(5.0f, 4.5f, 0.20f);
    const BoostFrame low = sample(4.2f, 4.0f, 0.20f);
    Boost boost = ready(normal);
    boost_step(&boost, &normal, BOOST_ENABLE, 0, true, false);
    boost_step(&boost, &low, BOOST_NONE, 0, true, false);
    assert(boost.fault == BOOST_UVLO && boost.ccr == 0);
    boost_step(&boost, &low, BOOST_RESET, 0, true, false);
    boost_step(&boost, &normal, BOOST_ENABLE, 0, true, false);
    assert(boost.state == BOOST_FAULT);
    boost_step(&boost, &normal, BOOST_RESET, 0, true, false);
    assert(boost.state == BOOST_CALIB && boost.fault == BOOST_OK);
    for (unsigned i = 0; i < 9; ++i) {
        boost_step(&boost, &normal, BOOST_NONE, 0, true, false);
    }
    assert(boost.state == BOOST_STANDBY && boost.ccr == 0);
    boost_step(&boost, &normal, BOOST_RESET, 0, true, true);
    assert(boost.fault == BOOST_BREAK && boost.state == BOOST_FAULT);
    boost_step(&boost, &normal, BOOST_RESET, 0, true, false);
    assert(boost.state == BOOST_CALIB);
}

static void sample_failures_and_analog_limits(void)
{
    const BoostFrame normal = sample(5.0f, 4.5f, 0.25f);
    const BoostFrame high_voltage = sample(5.0f, 13.3f, 0.25f);
    const BoostFrame high_current = sample(5.0f, 4.5f, 0.61f);
    const BoostFrame clipped = {.vin = 2000, .vout = ADC_FULL_SCALE, .iout = 0};
    Boost boost = ready(normal);
    boost_step(&boost, &high_voltage, BOOST_NONE, 0, true, false);
    assert(boost.fault == BOOST_OVP);
    boost = ready(normal);
    boost_step(&boost, NULL, BOOST_NONE, 0, true, false);
    assert(boost.fault == BOOST_ADC_INVALID);
    boost = ready(normal);
    boost_step(&boost, &clipped, BOOST_NONE, 0, true, false);
    assert(boost.fault == BOOST_ADC_INVALID);

    boost = ready(normal);
    const unsigned ocp_ticks = OCP_SW_DELAY_MS * CTRL_FREQ_HZ / 1000u;
    for (unsigned burst = 0; burst < 2; ++burst) {
        for (unsigned i = 0; i < ocp_ticks; ++i) {
            boost_step(&boost, &high_current, BOOST_NONE, 0, true, false);
            assert(boost.fault == BOOST_OK);
        }
        boost_step(&boost, &normal, BOOST_NONE, 0, true, false);
    }
    for (unsigned i = 0; i <= ocp_ticks; ++i) {
        boost_step(&boost, &high_current, BOOST_NONE, 0, true, false);
    }
    assert(boost.fault == BOOST_OCP && boost.ccr == 0);

    BoostCalibration calibration = boost_nominal_calibration;
    calibration.iout_per_code = NAN;
    boost_init(&boost, &calibration);
    boost_step(&boost, &normal, BOOST_RESET, 0, true, false);
    assert(boost.fault == BOOST_CALIB_INVALID && boost.ccr == 0);
}

static void saturated_loop_tracks_applied_duty_and_recovers(void)
{
    const BoostFrame below = sample(5.0f, 10.0f, 0.25f);
    const BoostFrame above = sample(5.0f, 12.3f, 0.25f);
    Boost boost = ready(below);
    boost.state = BOOST_RUN;
    boost.reference_v = VOUT_SET_V;
    boost.cv_integral = 1.0f;
    boost.cc_integral = 2.0f;
    const uint16_t applied = PWM_CCR_MAX / 2u;
    boost_step(&boost, &below, BOOST_NONE, applied, true, false);
    assert(boost.ccr == PWM_CCR_MAX && boost.mode == BOOST_CV);
    assert(fabsf(boost.cc_integral + CC_KP * (IOUT_SET_A - boost.iout)
                 - (float)applied / (PWM_ARR + 1u)) < 1e-6f);
    boost_step(&boost, &above, BOOST_NONE, boost.ccr, true, false);
    assert(boost.ccr < PWM_CCR_MAX);
}

typedef struct {
    double voltage;
    double current;
} Plant;

static Plant derivative(Plant point, double duty, double load)
{
    const double off = 1.0 - duty;
    /* Illustrative averaged CCM plant. This omits switching ripple and sampling filters. */
    return (Plant){
        .current = (5.0 - off * (point.voltage + 0.49) - 0.16 * point.current) / 68e-6,
        .voltage = (off * point.current - point.voltage / load) / 100e-6,
    };
}

static Plant plant_step(Plant point, double duty, double load)
{
    const double dt = 1.0 / PWM_FSW_HZ;
    const Plant a = derivative(point, duty, load);
    const Plant midpoint = {point.voltage + dt * a.voltage / 2, point.current + dt * a.current / 2};
    const Plant b = derivative(midpoint, duty, load);
    return (Plant){point.voltage + dt * b.voltage, fmax(0.0, point.current + dt * b.current)};
}

static void averaged_cv_cc_cv(void)
{
    Plant point = {.voltage = 4.486, .current = 0.1495};
    Boost boost = ready(sample(5.0f, (float)point.voltage, (float)(point.voltage / 30.0)));
    FILE *trace = fopen("averaged.csv", "w");
    assert(trace);
    fprintf(trace, "time_s,load_ohm,vout_v,iout_a,ccr,mode,state\n");
    double steady_cv = 0.0;
    double steady_cc = 0.0;
    double recovered_cv = 0.0;
    for (unsigned tick = 0; tick < 6000; ++tick) {
        const double load = tick < 2000 || tick >= 4000 ? 30.0 : 22.0;
        const uint16_t applied_ccr = boost.ccr;
        const BoostFrame frame = sample(5.0f, (float)point.voltage, (float)(point.voltage / load));
        boost_step(&boost, &frame, tick == 0 ? BOOST_ENABLE : BOOST_NONE, applied_ccr, true, false);
        assert(boost.fault == BOOST_OK && boost.ccr <= PWM_CCR_MAX);
        if (tick % 10u == 0) {
            fprintf(trace, "%.6f,%.0f,%.6f,%.6f,%u,%u,%u\n", tick / (double)CTRL_FREQ_HZ,
                    load, point.voltage, point.voltage / load, applied_ccr, boost.mode, boost.state);
        }
        if (tick == 1999) {
            assert(boost.mode == BOOST_CV);
            steady_cv = point.voltage;
        }
        if (tick == 3999) {
            assert(boost.mode == BOOST_CC);
            steady_cc = point.voltage / load;
        }
        if (tick == 5999) {
            assert(boost.mode == BOOST_CV);
            recovered_cv = point.voltage;
        }
        for (unsigned cycle = 0; cycle < PWM_FSW_HZ / CTRL_FREQ_HZ; ++cycle) {
            /* The old compare applies for one control interval (A's delay assumption). */
            point = plant_step(point, applied_ccr / (double)(PWM_ARR + 1u), load);
        }
    }
    assert(fclose(trace) == 0);
    assert(fabs(steady_cv - VOUT_SET_V) <= 0.05 * VOUT_SET_V);
    assert(fabs(steady_cc - IOUT_SET_A) <= 0.05 * IOUT_SET_A);
    assert(fabs(recovered_cv - VOUT_SET_V) <= 0.05 * VOUT_SET_V);
    printf("averaged CV -> CC -> CV: %.4f V -> %.4f A -> %.4f V\n",
           steady_cv, steady_cc, recovered_cv);
}

int main(void)
{
    enables_only_after_checks();
    puts("PASS startup, output interlock, ramp, limits and stop");
    faults_latch_and_recovery_requires_a_new_enable();
    puts("PASS UVLO, hardware-break input, fault latch and explicit recovery");
    sample_failures_and_analog_limits();
    puts("PASS OVP, OCP dwell/reset, missing/saturated ADC and calibration checks");
    saturated_loop_tracks_applied_duty_and_recovers();
    puts("PASS PI anti-windup and inactive-loop applied-duty tracking");
    averaged_cv_cc_cv();
    return 0;
}
