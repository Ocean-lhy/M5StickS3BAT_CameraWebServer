/*
  M5StackCoreS3_CameraWebServer
  Porting of espressif/arduino-esp32 example to M5Stack CoreS3
  See also https://github.com/espressif/arduino-esp32/tree/master/libraries/ESP32/examples/Camera/CameraWebServer

  OV3660 / GC0308 are detected at runtime (use env:release for both).

  Author GOB https://twitter.com/gob_52_gob (*^○^*)
*/
#include <esp_camera.h>
#include <esp_sleep.h>
#include <WiFi.h>
#include <gob_GC0308.hpp>
#include "camera_api.h"
#include "driver/rtc_io.h"

volatile bool g_camera_paused = false;

extern void startCameraServer(); // app_httpd.cpp

// CoreS3 camera bus (current module wiring)
#define CAM_PIN_PWDN    39
#define CAM_PIN_RESET   41
#define CAM_PIN_XCLK    46
#define CAM_PIN_SIOD    48
#define CAM_PIN_SIOC    47
#define CAM_PIN_D7      40
#define CAM_PIN_D6      38
#define CAM_PIN_D5      12
#define CAM_PIN_D4      14
#define CAM_PIN_D3      15
#define CAM_PIN_D2      16
#define CAM_PIN_D1      18
#define CAM_PIN_D0      21
#define CAM_PIN_VSYNC   42
#define CAM_PIN_HREF    17
#define CAM_PIN_PCLK    13

static const char *kApSsid = "M5_WEBCAM";

static camera_config_t camera_config = {
    .pin_pwdn     = CAM_PIN_PWDN,
    .pin_reset    = CAM_PIN_RESET,
    .pin_xclk     = CAM_PIN_XCLK,
    .pin_sscb_sda = CAM_PIN_SIOD,
    .pin_sscb_scl = CAM_PIN_SIOC,
    .pin_d7       = CAM_PIN_D7,
    .pin_d6       = CAM_PIN_D6,
    .pin_d5       = CAM_PIN_D5,
    .pin_d4       = CAM_PIN_D4,
    .pin_d3       = CAM_PIN_D3,
    .pin_d2       = CAM_PIN_D2,
    .pin_d1       = CAM_PIN_D1,
    .pin_d0       = CAM_PIN_D0,
    .pin_vsync    = CAM_PIN_VSYNC,
    .pin_href     = CAM_PIN_HREF,
    .pin_pclk     = CAM_PIN_PCLK,
    .xclk_freq_hz = 20000000,
    .ledc_timer   = LEDC_TIMER_0,
    .ledc_channel = LEDC_CHANNEL_0,
    .pixel_format = PIXFORMAT_RGB565,
    .frame_size   = FRAMESIZE_QVGA,
    .jpeg_quality = 0,
    .fb_count     = 2,
    .fb_location  = CAMERA_FB_IN_PSRAM,
    .grab_mode    = CAMERA_GRAB_WHEN_EMPTY,
    .sccb_i2c_port = -1,
};

static constexpr framesize_t kOv3660MaxFrameSize = FRAMESIZE_HD;

static int g_camera_pin_pwdn = -1;

static int jpegQualityForFrameSize(framesize_t fs)
{
    if (fs >= FRAMESIZE_HD) {
        return 18;
    }
    if (fs >= FRAMESIZE_SVGA) {
        return 16;
    }
    if (fs >= FRAMESIZE_VGA) {
        return 14;
    }
    return 12;
}

static void applyOv3660JpegConfig(camera_config_t *cfg, framesize_t frame_size, int jpeg_quality)
{
    cfg->pixel_format = PIXFORMAT_JPEG;
    cfg->frame_size   = frame_size;
    cfg->jpeg_quality = jpeg_quality;
    cfg->fb_count     = 2;
    cfg->fb_location  = CAMERA_FB_IN_PSRAM;
    cfg->grab_mode    = CAMERA_GRAB_LATEST;
}

static void tuneOv3660Sensor(sensor_t *sensor)
{
    sensor->set_hmirror(sensor, 1);
    sensor->set_vflip(sensor, 1);
    sensor->set_brightness(sensor, 1);
    sensor->set_saturation(sensor, -2);
}

static void cameraFlushFrames()
{
    for (int i = 0; i < 4; i++) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) {
            break;
        }
        esp_camera_fb_return(fb);
    }
}

bool camera_is_ov3660(void)
{
    sensor_t *s = esp_camera_sensor_get();
    return s && s->id.PID == OV3660_PID;
}

bool camera_reconfigure(framesize_t frame_size, int jpeg_quality)
{
    if (!camera_is_ov3660()) {
        return false;
    }
    if (frame_size > kOv3660MaxFrameSize) {
        frame_size = kOv3660MaxFrameSize;
    }
    if (jpeg_quality < 0) {
        jpeg_quality = jpegQualityForFrameSize(frame_size);
    }

    g_camera_paused = true;
    delay(250);

    esp_camera_deinit();
    delay(50);

    applyOv3660JpegConfig(&camera_config, frame_size, jpeg_quality);
    esp_err_t err = esp_camera_init(&camera_config);
    if (err != ESP_OK) {
        ESP_LOGE("camera", "reinit framesize=%d failed:%d", (int)frame_size, err);
        g_camera_paused = false;
        return false;
    }

    tuneOv3660Sensor(esp_camera_sensor_get());

    delay(150);
    cameraFlushFrames();

    g_camera_paused = false;
    ESP_LOGI("camera", "reconfigured framesize=%d jpeg_quality=%d", (int)frame_size, jpeg_quality);
    return true;
}

static bool initCamera()
{
    g_camera_pin_pwdn = camera_config.pin_pwdn;

    esp_err_t err = esp_camera_init(&camera_config);
    if (err != ESP_OK) {
        ESP_LOGE("setup", "Failed to init camera:%d", err);
        return false;
    }

    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor && sensor->id.PID == OV3660_PID) {
        if (camera_config.pixel_format != PIXFORMAT_JPEG) {
            esp_camera_deinit();
            applyOv3660JpegConfig(&camera_config, FRAMESIZE_QVGA, 12);
            err = esp_camera_init(&camera_config);
            if (err != ESP_OK) {
                ESP_LOGE("setup", "OV3660 JPEG re-init failed:%d", err);
                return false;
            }
            sensor = esp_camera_sensor_get();
        }
        tuneOv3660Sensor(sensor);
        cameraFlushFrames();
        ESP_LOGI("setup", "OV3660 (PID 0x%04x) JPEG QVGA", sensor->id.PID);
    } else {
        if (!goblib::camera::GC0308::complementDriver()) {
            ESP_LOGE("setup", "Failed to complement GC0308");
        }
        ESP_LOGI("setup", "GC0308 (PID 0x%04x)", sensor ? sensor->id.PID : 0);
    }
    return true;
}

static void startWifiAp()
{
    WiFi.mode(WIFI_AP);
    WiFi.setSleep(false);
    IPAddress ap_ip(192, 168, 4, 1);
    IPAddress ap_gw(192, 168, 4, 1);
    IPAddress ap_mask(255, 255, 255, 0);
    if (!WiFi.softAPConfig(ap_ip, ap_gw, ap_mask)) {
        ESP_LOGE("setup", "softAPConfig failed");
    }
    if (!WiFi.softAP(kApSsid)) {
        ESP_LOGE("setup", "softAP failed");
        delay(1000);
        abort();
    }
}

void camera_enter_low_power(void)
{
    g_camera_paused = true;
    delay(300);

    esp_camera_deinit();

    int pwdn = g_camera_pin_pwdn;
    if (pwdn < 0) {
        pwdn = CAM_PIN_PWDN;
    }
    gpio_reset_pin((gpio_num_t)pwdn);
    pinMode(pwdn, OUTPUT);
    digitalWrite(pwdn, LOW);
    gpio_hold_en((gpio_num_t)pwdn);

    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);

    ESP_LOGI("camera", "Deep sleep: PWDN GPIO%d=HIGH", pwdn);
    esp_deep_sleep_start();
}

void setup()
{
    gpio_hold_dis(GPIO_NUM_39);
    if (!initCamera()) {
        delay(1000 * 10);
        abort();
    }

    startWifiAp();
    startCameraServer();
    ESP_LOGI("setup", "Camera AP \"%s\" — open http://%s/", kApSsid,
             WiFi.softAPIP().toString().c_str());
}

void loop()
{
    delay(10000);
}
