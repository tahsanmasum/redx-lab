// RedX device secrets — TEMPLATE
// 1. Copy this file to "secrets.h" in this same folder.
// 2. Change every value below.
// secrets.h is listed in .gitignore, so your real keys never reach GitHub.
#pragma once

// MQTT topic name: roboguard/<RGS_DEVICE_ID>/...
// Must match Dashboard > Settings > Device ID. Letters, numbers, - and _ (3-40 chars).
// Make it hard to guess, e.g. "redx-lab-7q4m2k".
#define RGS_DEVICE_ID   "rgs-lab-dz11v4"

// Encrypts everything the device sends and accepts (AES-256-GCM).
// You type this on the dashboard sign-in. It never leaves your browser.
// Use 12+ characters. Anyone who knows it AND the device ID can read your lab data.
#define RGS_DEVICE_KEY  "change-this-device-key"

// Password of the setup hotspot "Robotics Lab Safety System" (8-63 characters).
#define RGS_AP_PASS     "change-me-123"
