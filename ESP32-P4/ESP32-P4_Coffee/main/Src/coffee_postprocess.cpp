#include "coffee_postprocess.hpp"

#include <algorithm>
#include <cmath>

namespace coffee
{

    namespace
    {

        inline float sigmoid(float x)
        {
            return 1.f / (1.f + std::exp(-x));
        }

        /** Khoảng cách DFL của một cạnh: kỳ vọng của softmax trên REG_MAX bin. */
        float dfl_distance(const int8_t *bins, float scale)
        {
            int8_t qmax = bins[0];
            for (int i = 1; i < REG_MAX; i++)
            {
                qmax = std::max(qmax, bins[i]);
            }
            const float vmax = qmax * scale;
            float sum = 0.f, weighted = 0.f;
            for (int i = 0; i < REG_MAX; i++)
            {
                float e = std::exp(bins[i] * scale - vmax);
                sum += e;
                weighted += e * i;
            }
            return weighted / sum;
        }

        float iou(const Detection &a, const Detection &b)
        {
            float iw = std::min(a.x2, b.x2) - std::max(a.x1, b.x1);
            float ih = std::min(a.y2, b.y2) - std::max(a.y1, b.y1);
            if (iw <= 0.f || ih <= 0.f)
            {
                return 0.f;
            }
            float inter = iw * ih;
            float area_a = (a.x2 - a.x1) * (a.y2 - a.y1);
            float area_b = (b.x2 - b.x1) * (b.y2 - b.y1);
            return inter / (area_a + area_b - inter);
        }

        void parse_head(const HeadOutput &head, float score_thr, std::vector<Detection> &cands)
        {
            const float box_scale = std::ldexp(1.f, head.box_exp);
            const float score_scale = std::ldexp(1.f, head.score_exp);
            // So ngưỡng trên logit nguyên: sigmoid(q * scale) >= thr  <=>  q >= logit(thr) / scale
            const float logit_thr = std::log(score_thr / (1.f - score_thr)) / score_scale;

            for (int y = 0; y < head.h; y++)
            {
                for (int x = 0; x < head.w; x++)
                {
                    const int cell = y * head.w + x;
                    const int8_t *s = head.score + cell * NUM_CLASSES;
                    if (std::max(s[CLASS_GOOD], s[CLASS_DEFECT]) < logit_thr)
                    {
                        continue;
                    }
                    Detection d;
                    d.p_good = sigmoid(s[CLASS_GOOD] * score_scale);
                    d.p_defect = sigmoid(s[CLASS_DEFECT] * score_scale);
                    d.score = std::max(d.p_good, d.p_defect);
                    if (d.score < score_thr)
                    { // chặn sai khác làm tròn ở ngay ngưỡng
                        continue;
                    }
                    const int8_t *b = head.box + cell * 4 * REG_MAX;
                    const float ax = x + 0.5f, ay = y + 0.5f;
                    d.x1 = (ax - dfl_distance(b, box_scale)) * head.stride;
                    d.y1 = (ay - dfl_distance(b + REG_MAX, box_scale)) * head.stride;
                    d.x2 = (ax + dfl_distance(b + 2 * REG_MAX, box_scale)) * head.stride;
                    d.y2 = (ay + dfl_distance(b + 3 * REG_MAX, box_scale)) * head.stride;
                    cands.push_back(d);
                }
            }
        }

    } // namespace

    Letterbox make_letterbox(int src_w, int src_h, int dst_w, int dst_h)
    {
        Letterbox lb;
        lb.src_w = src_w;
        lb.src_h = src_h;
        const float scale_x = (float)dst_w / src_w;
        const float scale_y = (float)dst_h / src_h;
        const float scale = std::min(scale_x, scale_y);
        int content_w = dst_w, content_h = dst_h;
        if (scale_x < scale_y)
        {
            content_h = (int)(scale * src_h);
            lb.border_top = (dst_h - content_h) / 2;
        }
        else
        {
            content_w = (int)(scale * src_w);
            lb.border_left = (dst_w - content_w) / 2;
        }
        lb.inv_scale_x = (float)src_w / content_w;
        lb.inv_scale_y = (float)src_h / content_h;
        return lb;
    }

    int decide_class(float p_good, float p_defect, float tau)
    {
        if (tau <= 0.f)
        {
            return p_defect > p_good ? CLASS_DEFECT : CLASS_GOOD;
        }
        return p_defect / (p_good + p_defect) >= tau ? CLASS_DEFECT : CLASS_GOOD;
    }

    void postprocess(const HeadOutput heads[NUM_HEADS],
                     const Letterbox &lb,
                     const PostprocessParams &params,
                     std::vector<Detection> &out)
    {
        std::vector<Detection> cands;
        for (int i = 0; i < NUM_HEADS; i++)
        {
            parse_head(heads[i], params.score_thr, cands);
        }
        std::stable_sort(cands.begin(), cands.end(), [](const Detection &a, const Detection &b)
                         { return a.score > b.score; });

        // NMS không phân biệt lớp, làm trên tọa độ letterbox như khi đánh giá bằng Python
        out.clear();
        std::vector<bool> removed(cands.size(), false);
        for (size_t i = 0; i < cands.size() && (int)out.size() < params.top_k; i++)
        {
            if (removed[i])
            {
                continue;
            }
            out.push_back(cands[i]);
            for (size_t j = i + 1; j < cands.size(); j++)
            {
                if (!removed[j] && iou(cands[i], cands[j]) > params.nms_thr)
                {
                    removed[j] = true;
                }
            }
        }

        for (Detection &d : out)
        {
            d.defect_share = d.p_defect / (d.p_good + d.p_defect);
            d.cls = decide_class(d.p_good, d.p_defect, params.tau);
            d.x1 = std::clamp((d.x1 - lb.border_left) * lb.inv_scale_x, 0.f, (float)lb.src_w);
            d.x2 = std::clamp((d.x2 - lb.border_left) * lb.inv_scale_x, 0.f, (float)lb.src_w);
            d.y1 = std::clamp((d.y1 - lb.border_top) * lb.inv_scale_y, 0.f, (float)lb.src_h);
            d.y2 = std::clamp((d.y2 - lb.border_top) * lb.inv_scale_y, 0.f, (float)lb.src_h);
        }
    }

} // namespace coffee
