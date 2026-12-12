#include "canny.h"
#include <vector>
#include <cstdint>
#include <cmath>
#include <algorithm>
#include "esp_log.h"

static const char *TAG = "CANNY";

// ---------------- Reflect101 ----------------
inline int reflect101(int i, int limit)
{
    if (i < 0)
        return -i;
    if (i >= limit)
        return (2 * limit - 2) - i;
    return i;
}

// ---------------- Gaussian blur 3x3 ----------------
static std::vector<std::vector<uint8_t>> gaussian_blur_3x3(const std::vector<std::vector<uint8_t>> &src)
{
    int H = src.size();
    int W = src[0].size();

    const int kernel[3][3] = {
        {1, 2, 1},
        {2, 4, 2},
        {1, 2, 1}};
    int norm = 16;

    std::vector<std::vector<uint8_t>> dst(H, std::vector<uint8_t>(W, 0));

    for (int y = 0; y < H; y++)
    {
        for (int x = 0; x < W; x++)
        {
            int sum = 0;
            for (int ky = -1; ky <= 1; ky++)
            {
                int yy = reflect101(y + ky, H);
                for (int kx = -1; kx <= 1; kx++)
                {
                    int xx = reflect101(x + kx, W);
                    sum += src[yy][xx] * kernel[ky + 1][kx + 1];
                }
            }
            dst[y][x] = static_cast<uint8_t>(std::clamp(sum / norm, 0, 255));
        }
    }
    return dst;
}

// ---------------- Sobel 3x3 ----------------
static void sobel3x3(const std::vector<std::vector<uint8_t>> &src,
                     std::vector<std::vector<int16_t>> &gx,
                     std::vector<std::vector<int16_t>> &gy)
{
    int H = src.size();
    int W = src[0].size();
    gx.assign(H, std::vector<int16_t>(W, 0));
    gy.assign(H, std::vector<int16_t>(W, 0));

    const int kx[3][3] = {
        {-1, 0, 1},
        {-2, 0, 2},
        {-1, 0, 1}};
    const int ky[3][3] = {
        {-1, -2, -1},
        {0, 0, 0},
        {1, 2, 1}};

    for (int y = 0; y < H; y++)
    {
        for (int x = 0; x < W; x++)
        {
            int sx = 0, sy = 0;
            for (int dy = -1; dy <= 1; dy++)
            {
                int yy = reflect101(y + dy, H);
                for (int dx = -1; dx <= 1; dx++)
                {
                    int xx = reflect101(x + dx, W);
                    int p = src[yy][xx];
                    sx += p * kx[dy + 1][dx + 1];
                    sy += p * ky[dy + 1][dx + 1];
                }
            }
            gx[y][x] = sx;
            gy[y][x] = sy;
        }
    }
}

// ---------------- NMS (không atan2f) ----------------
static std::vector<std::vector<int32_t>> nms_fast(
    const std::vector<std::vector<int16_t>> &gx,
    const std::vector<std::vector<int16_t>> &gy)
{
    int H = gx.size();
    int W = gx[0].size();

    std::vector<std::vector<int32_t>> mag(H, std::vector<int32_t>(W, 0));
    std::vector<std::vector<int32_t>> out(H, std::vector<int32_t>(W, 0));

    for (int y = 1; y < H - 1; y++)
    {
        for (int x = 1; x < W - 1; x++)
        {
            int gxx = gx[y][x];
            int gyy = gy[y][x];
            int m = abs(gxx) + abs(gyy);
            mag[y][x] = m;

            int ax = abs(gxx), ay = abs(gyy);
            int n1, n2;
            if (ay * 2 < ax)
            { // ~0°
                n1 = mag[y][x - 1];
                n2 = mag[y][x + 1];
            }
            else if (ax * 2 < ay)
            { // ~90°
                n1 = mag[y - 1][x];
                n2 = mag[y + 1][x];
            }
            else if ((gxx ^ gyy) >= 0)
            { // ~45°
                n1 = mag[y - 1][x + 1];
                n2 = mag[y + 1][x - 1];
            }
            else
            { // ~135°
                n1 = mag[y - 1][x - 1];
                n2 = mag[y + 1][x + 1];
            }

            if (m >= n1 && m >= n2)
                out[y][x] = m;
        }
    }
    return out;
}

// ---------------- Hysteresis (stack tĩnh) ----------------
static std::vector<std::vector<uint8_t>> hysteresis_fast(
    const std::vector<std::vector<int32_t>> &nms_map,
    int low, int high)
{
    int H = nms_map.size();
    int W = nms_map[0].size();
    std::vector<std::vector<uint8_t>> edges(H, std::vector<uint8_t>(W, 0));

    struct Point
    {
        int y, x;
    };
    std::vector<Point> stack;

    for (int y = 0; y < H; y++)
    {
        for (int x = 0; x < W; x++)
        {
            if (nms_map[y][x] >= high)
            {
                edges[y][x] = 255;
                stack.push_back({y, x});
            }
        }
    }

    const int dx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
    const int dy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
    while (!stack.empty())
    {
        auto [y, x] = stack.back();
        stack.pop_back();
        for (int k = 0; k < 8; k++)
        {
            int ny = y + dy[k], nx = x + dx[k];
            if (ny >= 0 && ny < H && nx >= 0 && nx < W && edges[ny][nx] == 0)
            {
                if (nms_map[ny][nx] >= low)
                {
                    edges[ny][nx] = 255;
                    stack.push_back({ny, nx});
                }
            }
        }
    }
    return edges;
}

// ---------------- Pipeline ----------------
std::vector<uint8_t> canny_pipeline(const uint8_t *input, int W, int H,
                                    int low_thr, int high_thr)
{
    std::vector<std::vector<uint8_t>> img2d(H, std::vector<uint8_t>(W));
    for (int y = 0; y < H; y++)
    {
        for (int x = 0; x < W; x++)
        {
            img2d[y][x] = input[y * W + x];
        }
    }

    auto blur_c = gaussian_blur_3x3(img2d);
    std::vector<std::vector<int16_t>> gx, gy;
    sobel3x3(blur_c, gx, gy);
    auto nms_c = nms_fast(gx, gy);
    auto edges_c = hysteresis_fast(nms_c, low_thr, high_thr);

    std::vector<uint8_t> out(W * H);
    for (int y = 0; y < H; y++)
    {
        for (int x = 0; x < W; x++)
        {
            out[y * W + x] = edges_c[y][x];
        }
    }
    return out;
}

// ---------------- Scanline ----------------
ScanlineResult find_left_right_points(const std::vector<uint8_t> &edges,
                                      int W, int H,
                                      float y_ratio,
                                      int lane_width)
{
    int y = static_cast<int>(H * y_ratio);
    int cx = W / 2;
    int left_x = -1, right_x = -1;

    for (int x = cx; x >= 0; x--)
    {
        if (edges[y * W + x] > 0)
        {
            left_x = x;
            break;
        }
    }
    for (int x = cx; x < W; x++)
    {
        if (edges[y * W + x] > 0)
        {
            right_x = x;
            break;
        }
    }

    if (left_x == -1 && right_x != -1)
        left_x = std::max(0, right_x - lane_width);
    if (right_x == -1 && left_x != -1)
        right_x = std::min(W - 1, left_x + lane_width);

    float center_x = W / 2.0f;
    float err_norm = 0.0f;
    bool valid = false;
    if (left_x != -1 && right_x != -1)
    {
        float mid_x = (left_x + right_x) / 2.0f;
        err_norm = (mid_x - center_x) / (W / 2.0f);
        valid = true;
        ESP_LOGI(TAG, "Scanline y=%d | left=%d, right=%d, err_norm=%.3f",
                 y, left_x, right_x, err_norm);
    }
    else
    {
        ESP_LOGW(TAG, "Scanline y=%d | Can't find edges (left=%d, right=%d)", y, left_x, right_x);
    }

    return {left_x, right_x, y, err_norm, valid};
}
