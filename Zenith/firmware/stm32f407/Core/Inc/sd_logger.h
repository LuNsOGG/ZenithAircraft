#ifndef ZENITH_SD_LOGGER_H
#define ZENITH_SD_LOGGER_H

#include "bmi160.h"
#include "bmp388.h"
#include <stdbool.h>

typedef enum {
    SD_LOGGER_WAITING,
    SD_LOGGER_OPENING,
    SD_LOGGER_RECORDING,
    SD_LOGGER_FAILED,
    SD_LOGGER_FINISHING,
    SD_LOGGER_FINISHED
} sd_logger_state_t;

typedef struct {
    double relative_m;
    double estimated_m;
    bool relative_valid;
    bool estimated_valid;
} sd_log_altitudes_t;

/* Foreground only. Enqueue functions can run during an SD wait. */
uint32_t SdLogger_Sample(uint32_t time_us, const bmp388_sample_t *sample,
                         bmp388_result_t result, uint32_t flags, sd_log_altitudes_t altitudes);
void SdLogger_ImuSample(uint32_t time_us, const bmi160_sample_t *sample);
void SdLogger_ReferenceSet(uint32_t time_us, uint32_t sequence, double pressure_pa);
void SdLogger_ReferenceClear(uint32_t time_us);
void SdLogger_Poll(void);
bool SdLogger_RequestFinish(void);

extern volatile sd_logger_state_t g_sd_logger_state;
extern volatile uint32_t g_sd_logger_fs_result; /* FatFs FRESULT. */
extern volatile uint32_t g_sd_logger_session_number;
extern volatile uint32_t g_sd_logger_queue_high_water;
extern volatile uint32_t g_sd_logger_sample_drops;
extern volatile uint32_t g_sd_logger_imu_sample_drops;
extern volatile uint32_t g_sd_logger_event_drops;
extern volatile uint32_t g_sd_logger_rows_written;
extern volatile uint32_t g_sd_logger_rows_synced;
extern volatile uint32_t g_sd_logger_unconfirmed_rows;

#endif
