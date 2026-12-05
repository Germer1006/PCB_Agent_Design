#include "boost.h"
#include "boost_params.h"

enum {
    PERIOD_COUNTS = PWM_ARR + 1u,
    RAMP_TICKS = CTRL_FREQ_HZ * SOFTSTART_MS / 1000u,
    OCP_TICKS = CTRL_FREQ_HZ * OCP_SW_DELAY_MS / 1000u,
    SELF_CHECK_FRAMES = 8
};

_Static_assert(RAMP_TICKS > 0 && OCP_TICKS > 0, "Control timing must be positive");
_Static_assert(PWM_CCR_MAX < PERIOD_COUNTS && PERIOD_COUNTS <= UINT16_MAX,
               "Invalid PWM compare range");
_Static_assert(CTRL_FREQ_HZ * SOFTSTART_MS % 1000u == 0
               && CTRL_FREQ_HZ * OCP_SW_DELAY_MS % 1000u == 0,
               "Ramp and OCP must be whole control ticks");

const BoostCalibration boost_nominal_calibration = {
    .vin_per_code = VIN_V_PER_CODE,
    .vout_per_code = VOUT_V_PER_CODE,
    .iout_per_code = IOUT_A_PER_CODE,
};

static bool valid_scale(float per_code, float offset)
{
    return __builtin_isfinite(per_code) && per_code > 0.0f && __builtin_isfinite(offset)
        && __builtin_isfinite(per_code * ADC_FULL_SCALE + offset);
}

void boost_init(Boost *boost, const BoostCalibration *calibration)
{
    *boost = (Boost){.state = BOOST_CALIB, .calibration = *calibration};
    boost->calibration_ok =
        valid_scale(calibration->vin_per_code, calibration->vin_offset)
        && valid_scale(calibration->vout_per_code, calibration->vout_offset)
        && valid_scale(calibration->iout_per_code, calibration->iout_offset);
    if (!boost->calibration_ok) {
        boost_trip(boost, BOOST_CALIB_INVALID);
    }
}

void boost_trip(Boost *boost, BoostFault fault)
{
    if (boost->fault == BOOST_OK) {
        boost->fault = fault;
    }
    boost->state = BOOST_FAULT;
    boost->mode = BOOST_IDLE;
    boost->ccr = 0;
}

static bool read_frame(Boost *boost, const BoostFrame *frame)
{
    if (!frame || frame->vin >= ADC_FULL_SCALE || frame->vout >= ADC_FULL_SCALE
        || frame->iout >= ADC_FULL_SCALE || !boost->calibration_ok) {
        return false;
    }
    const BoostCalibration *cal = &boost->calibration;
    boost->vin = frame->vin * cal->vin_per_code + cal->vin_offset;
    boost->vout = frame->vout * cal->vout_per_code + cal->vout_offset;
    boost->iout = frame->iout * cal->iout_per_code + cal->iout_offset;
    return true;
}

static void regulate(Boost *boost, uint16_t applied_ccr)
{
    const float cv_error = boost->reference_v - boost->vout;
    const float cc_error = IOUT_SET_A - boost->iout;
    const float next_cv = boost->cv_integral + CV_KI_TS * cv_error;
    const float next_cc = boost->cc_integral + CC_KI_TS * cc_error;
    const float cv = CV_KP * cv_error + next_cv;
    const float cc = CC_KP * cc_error + next_cc;
    const bool cv_active = cv <= cc;
    const float requested = cv_active ? cv : cc;
    const float max_duty = (float)PWM_CCR_MAX / PERIOD_COUNTS;
    float limited = requested;
    if (limited < DUTY_MIN) {
        limited = DUTY_MIN;
    }
    if (limited > max_duty) {
        limited = max_duty;
    }
    const bool clipped = limited != requested;
    const float actual = (float)applied_ccr / PERIOD_COUNTS;

    boost->ccr = (uint16_t)(limited * PERIOD_COUNTS + 0.5f);
    boost->mode = cv_active ? BOOST_CV : BOOST_CC;
    /* Inactive loop tracks applied duty. Active loop back-calculates on saturation. */
    boost->cv_integral = cv_active && !clipped
        ? next_cv : (cv_active ? limited : actual) - CV_KP * cv_error;
    boost->cc_integral = !cv_active && !clipped
        ? next_cc : (cv_active ? actual : limited) - CC_KP * cc_error;
}

void boost_step(Boost *boost, const BoostFrame *frame, BoostCommand command,
                uint16_t applied_ccr, bool board_ready, bool hardware_break)
{
    if (hardware_break) {
        boost_trip(boost, BOOST_BREAK);
        return;
    }
    if (!read_frame(boost, frame) || applied_ccr > PWM_CCR_MAX) {
        boost_trip(boost, BOOST_ADC_INVALID);
        return;
    }
    if (boost->state == BOOST_FAULT) {
        if (command == BOOST_RESET && boost->vin >= UVLO_ON_V
            && boost->vout < OVP_SW_V && boost->iout < OCP_SW_A) {
            boost_init(boost, &boost->calibration);
        }
        return;
    }
    if (boost->vout >= OVP_SW_V) {
        boost_trip(boost, BOOST_OVP);
        return;
    }
    boost->ocp_samples = boost->iout >= OCP_SW_A ? boost->ocp_samples + 1u : 0;
    /* First above-limit sample starts the timer, one tick later has elapsed 50 us. */
    if (boost->ocp_samples > OCP_TICKS) {
        boost_trip(boost, BOOST_OCP);
        return;
    }
    if (boost->state == BOOST_CALIB) {
        if (++boost->calib_samples == SELF_CHECK_FRAMES) {
            boost->state = BOOST_STANDBY;
        }
        return;
    }
    if (boost->state != BOOST_STANDBY && boost->vin < UVLO_OFF_V) {
        boost_trip(boost, BOOST_UVLO);
        return;
    }
    if (command == BOOST_STOP || !board_ready) {
        boost->state = BOOST_STANDBY;
        boost->mode = BOOST_IDLE;
        boost->ccr = 0;
        return;
    }
    if (boost->state == BOOST_STANDBY) {
        if (command != BOOST_ENABLE || boost->vin < UVLO_ON_V
            || boost->vout > VOUT_SET_V || boost->iout >= OCP_SW_A) {
            return;
        }
        boost->state = BOOST_SOFTSTART;
        boost->start_v = boost->vout;
        boost->reference_v = boost->start_v;
        boost->ramp_ticks = 0;
        boost->cv_integral = 0;
        boost->cc_integral = -CC_KP * (IOUT_SET_A - boost->iout);
        return;
    }
    if (boost->state == BOOST_SOFTSTART) {
        const float progress = (float)++boost->ramp_ticks / RAMP_TICKS;
        boost->reference_v = boost->start_v + (VOUT_SET_V - boost->start_v) * progress;
        if (boost->ramp_ticks == RAMP_TICKS) {
            boost->state = BOOST_RUN;
        }
    }
    regulate(boost, applied_ccr);
}
