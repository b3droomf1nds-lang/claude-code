// Depth-frame fusion engine for the face scanner. Plain C API so Swift can call it
// and so it can be tested off-device. All lengths are millimetres.
//
// Camera space: x right, y down, z forward (pinhole convention).
// Face space:   ARKit's face anchor axes (x sideways, y up, z out of the face).
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct FFScanner FFScanner;

typedef struct {
    float voxel_mm;        // size of the final grid; 1.0 is a good default
    int   refine_passes;   // re-alignment passes against the full model
    int   threads;
} FFParams;

typedef struct {
    int   ok;              // 1 = mesh ready
    int   frames_in, frames_used;
    int   vertices, triangles;
    float align_rmse_mm;   // typical distance between a frame and the model
    float repeat_p50_mm;   // half the frames vs the other half: median difference
    float repeat_p90_mm;
    char  message[160];
} FFResult;

typedef void (*FFProgress)(float fraction, void *user);

FFParams ff_default_params(void);
FFScanner *ff_create(void);
void ff_destroy(FFScanner *);
void ff_clear(FFScanner *);

// depth_m: w*h floats in metres (NaN/0 = no reading), row stride in bytes.
// luma/chroma: full-range 420 bi-planar image covering the same view (may be NULL).
// face_from_cam: column-major 4x4, translation in metres; NULL when tracking was lost.
void ff_add_frame(FFScanner *, const float *depth_m, int w, int h, int depth_stride,
                  float fx, float fy, float cx, float cy,
                  const uint8_t *luma, int luma_w, int luma_h, int luma_stride,
                  const uint8_t *chroma, int chroma_stride,
                  const float *face_from_cam);
int ff_frame_count(const FFScanner *);

FFResult ff_process(FFScanner *, FFParams, FFProgress, void *user);

void ff_mesh_size(const FFScanner *, long *vertices, long *triangles);
// Valid until the next ff_process / ff_clear.
const float    *ff_positions(const FFScanner *);  // xyz
const float    *ff_normals(const FFScanner *);    // xyz
const uint8_t  *ff_colors(const FFScanner *);     // rgb
const uint32_t *ff_indices(const FFScanner *);
// "frame, used, rmse, overlap" lines. Contains no image or shape data.
const char *ff_log(const FFScanner *);

int ff_write_ply(const FFScanner *, const char *path);
int ff_write_obj(const FFScanner *, const char *path);
int ff_write_stl(const FFScanner *, const char *path);

#ifdef __cplusplus
}
#endif
