#include "boost.h"
#include "boost_params.h"

#include <assert.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t sample_code(double value, double per_code)
{
    return (uint16_t)fmin(ADC_FULL_SCALE, fmax(0.0, value / per_code + 0.5));
}

static BoostFrame sample(float vin, float vout, float iout)
{
    return (BoostFrame){
        .vin = sample_code(vin, VIN_V_PER_CODE),
        .vout = sample_code(vout, VOUT_V_PER_CODE),
        .iout = sample_code(iout, IOUT_A_PER_CODE),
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
    return boost;
}

static void enables_only_after_checks(void)
{
    const BoostFrame normal = sample(5.0f, 4.6f, 0.25f);
    const BoostFrame low = sample(4.4f, 4.0f, 0.25f);
    const BoostFrame precharged = sample(5.0f, 12.5f, 0.25f);
    Boost boost = ready(normal);
    assert(boost.state == BOOST_STANDBY);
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

typedef struct {
    double voltage;
    double load_current;
    BoostMode mode;
    bool recorded;
} Observation;

static const double plant_input_v = 5.0;
static const double diode_drop_v = 0.49;
static const double series_ohm = 0.16;

static Plant derivative(Plant point, double duty, double load)
{
    const double off = 1.0 - duty;
    /* Illustrative averaged CCM plant. This omits switching ripple and sampling filters. */
    return (Plant){
        .current = (plant_input_v - off * (point.voltage + diode_drop_v)
                    - series_ohm * point.current) / 68e-6,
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

static BoostFault simulate_load_steps(const double loads[3], FILE *trace, Observation end[3])
{
    const double idle_current = (plant_input_v - diode_drop_v) / (loads[0] + series_ohm);
    Plant point = {.voltage = idle_current * loads[0], .current = idle_current};
    Boost boost = ready(sample((float)plant_input_v, (float)point.voltage, (float)idle_current));
    const unsigned phase_ticks = CTRL_FREQ_HZ / 10u;
    fprintf(trace, "time_s,load_ohm,vout_v,iout_a,ccr,mode,state\n");
    for (unsigned tick = 0; tick < 3u * phase_ticks; ++tick) {
        const unsigned phase = tick / phase_ticks;
        const double load = loads[phase];
        const double load_current = point.voltage / load;
        const uint16_t applied_ccr = boost.ccr;
        const BoostFrame frame = sample((float)plant_input_v, (float)point.voltage, (float)load_current);
        boost_step(&boost, &frame, tick == 0 ? BOOST_ENABLE : BOOST_NONE, applied_ccr, true, false);
        assert(boost.ccr <= PWM_CCR_MAX);
        if (tick % 10u == 0 || boost.fault != BOOST_OK) {
            fprintf(trace, "%.6f,%.9g,%.6f,%.6f,%u,%u,%u\n", tick / (double)CTRL_FREQ_HZ,
                    load, point.voltage, load_current, applied_ccr, boost.mode, boost.state);
        }
        if (boost.fault != BOOST_OK) {
            break;
        }
        if ((tick + 1u) % phase_ticks == 0) {
            end[phase] = (Observation){point.voltage, load_current, boost.mode, true};
        }
        for (unsigned cycle = 0; cycle < PWM_FSW_HZ / CTRL_FREQ_HZ; ++cycle) {
            /* The old compare applies for one control interval (A's delay assumption). */
            point = plant_step(point, applied_ccr / (double)(PWM_ARR + 1u), load);
        }
    }
    return boost.fault;
}

static void averaged_cv_cc_cv(void)
{
    const double loads[3] = {30.0, 22.0, 30.0};
    Observation end[3];
    FILE *trace = fopen("averaged.csv", "w");
    assert(trace);
    assert(simulate_load_steps(loads, trace, end) == BOOST_OK);
    assert(fclose(trace) == 0);
    assert(end[0].mode == BOOST_CV && end[1].mode == BOOST_CC && end[2].mode == BOOST_CV);
    assert(fabs(end[0].voltage - VOUT_SET_V) <= 0.05 * VOUT_SET_V);
    assert(fabs(end[1].load_current - IOUT_SET_A) <= 0.05 * IOUT_SET_A);
    assert(fabs(end[2].voltage - VOUT_SET_V) <= 0.05 * VOUT_SET_V);
    printf("averaged CV -> CC -> CV: %.4f V -> %.4f A -> %.4f V\n",
           end[0].voltage, end[1].load_current, end[2].voltage);
}

static int run_experiment(char *argv[])
{
    double loads[3];
    for (unsigned i = 0; i < 3; ++i) {
        const char *value = argv[i + 2];
        char *end;
        errno = 0;
        loads[i] = strtod(value, &end);
        if (errno || end == value || *end || !isfinite(loads[i]) || loads[i] < 1.0) {
            fprintf(stderr, "Invalid load %s. Use a finite resistance of at least 1 ohm.\n", value);
            return 1;
        }
    }
    FILE *trace = fopen(argv[5], "wx");
    if (!trace) {
        perror("Create experiment CSV (use a new file name)");
        return 1;
    }
    Observation observations[3] = {0};
    const BoostFault fault = simulate_load_steps(loads, trace, observations);
    if (fclose(trace) != 0) {
        perror("Write experiment CSV");
        return 1;
    }
    puts("Phase-end values from the averaged model:");
    for (unsigned i = 0; i < 3 && observations[i].recorded; ++i) {
        const Observation point = observations[i];
        const char *mode = point.mode == BOOST_CV ? "CV" : point.mode == BOOST_CC ? "CC" : "IDLE";
        printf("%u  %.9g ohm  %s  %.4f V  %.4f A\n",
               i + 1, loads[i], mode, point.voltage, point.load_current);
    }
    if (fault != BOOST_OK) {
        printf("Model stopped on firmware fault %u. Trace ends at the fault sample.\n", fault);
        return 2;
    }
    return 0;
}

int main(int argc, char *argv[])
{
    if (argc != 1) {
        if (argc == 6 && strcmp(argv[1], "--experiment") == 0) {
            return run_experiment(argv);
        }
        fprintf(stderr, "Usage: %s [--experiment R1 R2 R3 new-trace.csv]\n", argv[0]);
        return 1;
    }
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
