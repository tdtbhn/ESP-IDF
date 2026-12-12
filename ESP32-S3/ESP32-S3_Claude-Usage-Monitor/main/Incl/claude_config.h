/*
 * Where the monitor gets the Claude usage numbers.
 *
 * Bridge (recommended): run `python tools/claude_bridge.py` on the PC that is logged in to Claude
 * Code and put that PC's LAN address here. Nothing secret is stored on the ESP32. Give the PC a
 * fixed IP (DHCP reservation on the router), otherwise this has to be edited when it changes.
 *
 * Leave CLAUDE_BRIDGE_URL empty to talk to Anthropic directly instead; that needs the OAuth
 * tokens in claude_secrets.h (see claude_secrets.example.h).
 */
#pragma once

#define CLAUDE_BRIDGE_URL   "http://192.168.100.53:8787/usage"
