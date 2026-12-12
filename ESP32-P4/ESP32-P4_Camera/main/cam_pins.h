/*
 * Board wiring for the camera link - check these against your board schematic.
 */

#pragma once

/* SCCB is plain I2C. On most ESP32-P4 boards the camera connector's SCL/SDA
 * land on GPIO8/GPIO7. If the scan fails, cam_check tries the alternates. */
#define CAM_SCCB_SCL_PIN        8
#define CAM_SCCB_SDA_PIN        7
#define CAM_SCCB_FREQ_HZ        100000      /* 100 kHz - safest over a long FPC */
#define CAM_SCCB_PORT           0

/* The Pi camera board has its own 25 MHz oscillator and its own LDOs, so it
 * needs no XCLK from the P4. It also has no RESET/PWDN line on the 15-pin FPC,
 * so these stay -1 unless your board wires them somewhere. */
#define CAM_RESET_PIN           -1
#define CAM_PWDN_PIN            -1

/* Try alternate pin pairs if the configured one finds nothing. Set to 0 once
 * you have confirmed the real pins. */
#define CAM_SCAN_ALTERNATE_PINS 1
