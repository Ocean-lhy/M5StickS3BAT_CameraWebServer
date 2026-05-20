#pragma once

#include <esp_camera.h>
#include <stdbool.h>

// Set while esp_camera_deinit/init runs; stream/capture handlers must wait.
extern volatile bool g_camera_paused;

bool camera_is_ov3660(void);
bool camera_reconfigure(framesize_t frame_size, int jpeg_quality);
void camera_enter_low_power(void);
