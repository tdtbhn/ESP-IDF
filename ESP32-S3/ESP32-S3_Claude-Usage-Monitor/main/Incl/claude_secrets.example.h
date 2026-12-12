/*
 * Only for the DIRECT mode (CLAUDE_BRIDGE_URL empty in claude_config.h): copy this file to
 * claude_secrets.h (git-ignored) and fill it from the Claude Code login on your PC.
 * Limits only, no token counts, and the device refreshes the OAuth tokens itself. Refresh tokens
 * rotate, so this can log Claude Code out on your PC; prefer the bridge.
 *
 *   ~/.claude/.credentials.json -> "claudeAiOauth": accessToken / refreshToken / expiresAt (ms)
 */
#pragma once

#define CLAUDE_ACCESS_TOKEN   "sk-ant-oat01-..."
#define CLAUDE_REFRESH_TOKEN  "sk-ant-ort01-..."
#define CLAUDE_EXPIRES_AT_MS  0LL
#define CLAUDE_PLAN           "PRO"   /* optional label for the top bar */
