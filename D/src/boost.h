#ifndef D_BOOST_H
#define D_BOOST_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { BOOST_CALIB, BOOST_STANDBY, BOOST_SOFTSTART, BOOST_RUN, BOOST_FAULT } BoostState;
typedef enum { BOOST_NONE, BOOST_ENABLE, BOOST_STOP, BOOST_RESET } BoostCommand;
typedef enum { BOOST_IDLE, BOOST_CV, BOOST_CC } BoostMode;
typedef enum {
    BOOST_OK, BOOST_ADC_INVALID, BOOST_OVP, BOOST_OCP, BOOST_UVLO,
    BOOST_BREAK, BOOST_CALIB_INVALID
} BoostFault;

typedef struct {
    uint16_t vin;
    uint16_t vout;
    uint16_t iout;
} BoostFrame;

typedef struct {
    float vin_per_code;
    float vout_per_code;
    float iout_per_code;
    float vin_offset;
    float vout_offset;
    float iout_offset;
} BoostCalibration;

typedef struct {
    BoostState state;
    BoostMode mode;
    BoostFault fault;
    BoostCalibration calibration;
    bool calibration_ok;
    float vin;
    float vout;
    float iout;
    float reference_v;
    float start_v;
    float cv_integral;
    float cc_integral;
    uint16_t ccr;
    uint32_t ramp_ticks;
    uint32_t ocp_samples;
    uint8_t calib_samples;
} Boost;

extern const BoostCalibration boost_nominal_calibration;

void boost_init(Boost *boost, const BoostCalibration *calibration);
void boost_trip(Boost *boost, BoostFault fault);

/* Exactly one call per control tick. NULL frame means missing or stale data.
 * applied_ccr is the compare value in effect during the measured PWM cycle.
 * hardware_break must reflect the inputs, independently of the software latch.
 */
void boost_step(Boost *boost, const BoostFrame *frame, BoostCommand command,
                uint16_t applied_ccr, bool board_ready, bool hardware_break);

#endif
