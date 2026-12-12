#pragma once
#include <stdbool.h>

// Simple audio prompt helpers (blocking playback via short pipeline)

// Play a local URI (spiffs) or HTTP (HTTP disabled here but can be enabled later)
bool audio_prompt_play_uri(const char *uri);

// Speak battery percentage using digit prompts
void audio_prompt_speak_battery_percent(int percent);

// Speak a non-negative integer by digits
void audio_prompt_speak_number_digits(int value);

// Speak a transaction amount (try combined AMR, else fallback)
void audio_prompt_speak_transaction_amount(int amount);
