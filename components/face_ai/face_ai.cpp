#include "face_ai.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "esp_log.h"
#include "esp_timer.h"
#include "human_face_detect.hpp"
#include "human_face_recognition.hpp"

static const char *TAG = "face_ai";

static HumanFaceDetect *s_detect;
static HumanFaceFeat *s_feat;

static dl::image::img_t make_img(const uint8_t *rgb565, int width, int height)
{
    dl::image::img_t img;
    img.data = const_cast<uint8_t *>(rgb565);
    img.width = (uint16_t)width;
    img.height = (uint16_t)height;
    img.pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565BE;  // esp32-camera byte order
    return img;
}

extern "C" esp_err_t face_ai_init(void)
{
    if (s_detect && s_feat) return ESP_OK;
    int64_t t0 = esp_timer_get_time();

    // lazy_load = false: load the models now, not on the first frame
    s_detect = new HumanFaceDetect(HumanFaceDetect::MSRMNP_S8_V1, false);
    s_feat = new HumanFaceFeat(HumanFaceFeat::MFN_S8_V1, false);
    if (!s_detect || !s_feat) {
        ESP_LOGE(TAG, "out of memory loading the face models");
        return ESP_ERR_NO_MEM;
    }

    int len = s_feat->get_feat_len();
    if (len != FACE_AI_EMB_LEN) {
        ESP_LOGE(TAG, "embedding model outputs %d numbers, firmware expects %d", len, FACE_AI_EMB_LEN);
        return ESP_ERR_INVALID_SIZE;
    }
    ESP_LOGI(TAG, "face models loaded in %lld ms (detect: MSR+MNP, embed: MobileFaceNet, %d-d)",
             (esp_timer_get_time() - t0) / 1000, len);
    return ESP_OK;
}

extern "C" int face_ai_detect(const uint8_t *rgb565, int width, int height,
                              face_ai_face_t *faces, int max_faces)
{
    if (!s_detect || !rgb565 || !faces || max_faces <= 0) return 0;

    dl::image::img_t img = make_img(rgb565, width, height);
    std::list<dl::detect::result_t> &res = s_detect->run(img);

    std::vector<const dl::detect::result_t *> sorted;
    for (const auto &r : res) {
        if (r.box.size() == 4) sorted.push_back(&r);
    }
    auto area = [](const dl::detect::result_t *r) {
        return (r->box[2] - r->box[0]) * (r->box[3] - r->box[1]);
    };
    std::sort(sorted.begin(), sorted.end(),
              [&](const dl::detect::result_t *a, const dl::detect::result_t *b) { return area(a) > area(b); });

    int n = 0;
    for (const auto *r : sorted) {
        if (n >= max_faces) break;
        face_ai_face_t &f = faces[n++];
        memset(&f, 0, sizeof(f));
        f.x0 = std::clamp(r->box[0], 0, width - 1);
        f.y0 = std::clamp(r->box[1], 0, height - 1);
        f.x1 = std::clamp(r->box[2], 0, width - 1);
        f.y1 = std::clamp(r->box[3], 0, height - 1);
        f.score = r->score;
        if (r->keypoint.size() == 10) {
            std::copy(r->keypoint.begin(), r->keypoint.end(), f.kp);
            f.has_kp = 1;
        }
    }
    return n;
}

extern "C" esp_err_t face_ai_embed(const uint8_t *rgb565, int width, int height,
                                   const face_ai_face_t *face, float *emb)
{
    if (!s_feat || !rgb565 || !face || !emb) return ESP_ERR_INVALID_ARG;
    if (!face->has_kp) return ESP_ERR_INVALID_STATE;  // alignment needs the landmarks

    dl::image::img_t img = make_img(rgb565, width, height);
    std::vector<int> landmarks(face->kp, face->kp + 10);
    dl::TensorBase *feat = s_feat->run(img, landmarks);
    if (!feat || feat->get_size() != FACE_AI_EMB_LEN) return ESP_FAIL;

    memcpy(emb, feat->get_element_ptr<float>(), FACE_AI_EMB_LEN * sizeof(float));  // already unit length
    return ESP_OK;
}

extern "C" float face_ai_similarity(const float *a, const float *b)
{
    float dot = 0;
    for (int i = 0; i < FACE_AI_EMB_LEN; i++) dot += a[i] * b[i];
    return dot;
}
