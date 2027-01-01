#ifndef POCKETLUX_H
#define POCKETLUX_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int plx_open(uint32_t width, uint32_t height, uint32_t want, uint32_t video, const uint8_t *shader, size_t shader_len);
int64_t plx_mesh(const float *vertices, size_t floats, const uint32_t *indices, size_t index_count);
int64_t plx_texture(uint32_t w, uint32_t h, const uint8_t *rgba, size_t bytes, uint32_t is_color);
int64_t plx_material(uint32_t color, uint32_t bumps, uint32_t surface);
int plx_panorama(uint32_t w, uint32_t h, const float *rgba, size_t floats);
int plx_frame(const float *globals, size_t global_floats, const float *instances, size_t instance_floats, const uint32_t *draws, size_t draw_words);
uint32_t plx_waiting(void);
uint32_t plx_slots(void);
int plx_take(uint8_t *out, size_t room);
int plx_take_to_encoder(void);
uint32_t plx_error(uint8_t *out, size_t room);
uint32_t plx_gpu_info(uint8_t *out, size_t room);
void plx_close(void);

// Arguments are separated by NUL bytes, so nothing is ever parsed by a shell.
// The most memory this program has used so far, in bytes.
uint64_t plx_peak_memory(void);

int plx_run(const uint8_t *args, size_t len);
int plx_encoder_open(const uint8_t *args, size_t len);
int plx_encoder_write(const uint8_t *bytes, size_t len);
int plx_encoder_close(void);
#endif
