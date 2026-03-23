#include "stride_pipeline.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

// --- Configuration ---

StrideConfig get_default_config(void) {
    return (StrideConfig){
        .max_stride = 6,
        .min_amdf_width = 100,
        .max_amdf_width = 8000,
        .num_samples = 500000,  // 500k samples per channel (not bytes)
        .sd_threshold = 3.0
    };
}

// --- Phase 1: Sample Extraction ---

const uint8_t* extract_sample(const uint8_t* full_buffer, size_t full_size,
                               const StrideConfig* config, size_t* out_sample_size) {
    // Need enough bytes to cover num_samples at the largest stride
    size_t target_bytes = config->num_samples * config->max_stride;

    if (full_size <= target_bytes) {
        *out_sample_size = full_size;
        return full_buffer;
    }

    // Start from the beginning of the file
    *out_sample_size = target_bytes;
    return full_buffer;
}

// --- Phase 2: Signal Metrics Calculation ---

void calculate_signal_metrics(const uint8_t* sample_buffer, size_t sample_size,
                               uint32_t stride, uint32_t offset, size_t num_samples,
                               SignalMetrics* out_metrics) {
    if (offset >= stride || stride == 0) {
        out_metrics->mean_squared_diff = INFINITY;
        out_metrics->is_constant = false;
        return;
    }

    // Verify we have enough bytes for the requested num_samples
    size_t bytes_needed = offset + (num_samples - 1) * stride + 1;
    if (sample_size < bytes_needed || num_samples < 2) {
        out_metrics->mean_squared_diff = INFINITY;
        out_metrics->is_constant = false;
        return;
    }

    // Calculate sum of squared differences and check for constant
    double sum_sq_diff = 0.0;
    uint8_t first_val = sample_buffer[offset];
    bool all_same = true;

    for (size_t i = 0; i < num_samples - 1; i++) {
        int16_t val_current = sample_buffer[offset + i * stride];
        int16_t val_next = sample_buffer[offset + (i + 1) * stride];
        int16_t diff = val_next - val_current;
        sum_sq_diff += (double)(diff * diff);

        if (val_current != first_val) {
            all_same = false;
        }
    }
    // Check last value too
    if (sample_buffer[offset + (num_samples - 1) * stride] != first_val) {
        all_same = false;
    }

    out_metrics->mean_squared_diff = sum_sq_diff / (double)num_samples;
    out_metrics->is_constant = all_same;
}

// --- Phase 3: Pixel Structure Classification ---

// Helper to find the smoothest non-constant offset
static uint32_t find_best_offset(const StrideAnalysis* analysis, uint32_t stride,
                                  double threshold) {
    uint32_t best = 0;
    double best_sd = INFINITY;

    for (uint32_t off = 0; off < stride; off++) {
        const SignalMetrics* m = &analysis->offsets[off];
        if (!m->is_constant && m->mean_squared_diff < best_sd &&
            m->mean_squared_diff >= threshold) {
            best_sd = m->mean_squared_diff;
            best = off;
        }
    }
    return best;
}

// Helper to count smooth and constant channels
static void count_channels(const StrideAnalysis* analysis, uint32_t stride,
                           double threshold, uint32_t* smooth, uint32_t* constant) {
    *smooth = 0;
    *constant = 0;

    for (uint32_t off = 0; off < stride; off++) {
        const SignalMetrics* m = &analysis->offsets[off];
        if (m->is_constant || m->mean_squared_diff < threshold) {
            (*constant)++;
        } else if (m->mean_squared_diff < 1000.0) { // Reasonable smoothness threshold
            (*smooth)++;
        }
    }
}

ClassificationResult classify_pixel_structure(const StrideAnalysis* analyses,
                                               const StrideConfig* config) {
    ClassificationResult result = {
        .format = FORMAT_UNKNOWN,
        .best_stride = 1,
        .best_offset = 0
    };

    double best_smooth_sd = INFINITY;

    // Analyze each stride
    for (uint32_t s = 1; s <= config->max_stride; s++) {
        const StrideAnalysis* a = &analyses[s];
        uint32_t smooth_count, const_count;
        count_channels(a, s, config->sd_threshold, &smooth_count, &const_count);

        // Pattern matching for known formats
        PixelFormat detected = FORMAT_UNKNOWN;

        if (s == 1 && smooth_count >= 1) {
            detected = FORMAT_GRAY_8;
        }
        else if (s == 2) {
            if (smooth_count == 1 && const_count == 1) {
                detected = FORMAT_GRAY_ALPHA_8;
            }
            else if (smooth_count == 2) {
                // 16-bit grayscale - check which byte is smoother (high byte)
                if (a->offsets[0].mean_squared_diff < a->offsets[1].mean_squared_diff) {
                    detected = FORMAT_RGB_16_BE; // High byte at offset 0
                } else {
                    detected = FORMAT_RGB_16_LE; // High byte at offset 1
                }
            }
        }
        else if (s == 3 && smooth_count == 3) {
            detected = FORMAT_RGB_8;
        }
        else if (s == 4 && smooth_count == 3 && const_count == 1) {
            detected = FORMAT_RGBA_8;
        }
        else if (s == 6 && smooth_count >= 3) {
            // RGB 16-bit - check byte order by comparing variance of alternating bytes
            double even_sd = (a->offsets[0].mean_squared_diff +
                              a->offsets[2].mean_squared_diff +
                              a->offsets[4].mean_squared_diff) / 3.0;
            double odd_sd = (a->offsets[1].mean_squared_diff +
                             a->offsets[3].mean_squared_diff +
                             a->offsets[5].mean_squared_diff) / 3.0;
            if (even_sd < odd_sd) {
                detected = FORMAT_RGB_16_BE;
            } else {
                detected = FORMAT_RGB_16_LE;
            }
        }

        // If we found a format, check if it's better than previous
        if (detected != FORMAT_UNKNOWN) {
            uint32_t best_off = find_best_offset(a, s, config->sd_threshold);
            double this_sd = a->offsets[best_off].mean_squared_diff;

            // Prefer formats with smoother channels (but not too smooth/constant)
            if (this_sd < best_smooth_sd && this_sd >= config->sd_threshold) {
                best_smooth_sd = this_sd;
                result.format = detected;
                result.best_stride = s;
                result.best_offset = best_off;
            }
        }
    }

    // Fallback: find absolute smoothest non-constant channel
    if (result.format == FORMAT_UNKNOWN) {
        for (uint32_t s = 1; s <= config->max_stride; s++) {
            uint32_t best_off = find_best_offset(&analyses[s], s, config->sd_threshold);
            double this_sd = analyses[s].offsets[best_off].mean_squared_diff;
            if (this_sd < best_smooth_sd && this_sd >= config->sd_threshold) {
                best_smooth_sd = this_sd;
                result.best_stride = s;
                result.best_offset = best_off;
            }
        }
    }

    return result;
}

// --- Phase 4: Width Detection via AMDF ---

uint32_t detect_image_width_amdf(const uint8_t* sample_buffer, size_t sample_size,
                                  uint32_t best_stride, uint32_t best_offset,
                                  const StrideConfig* config) {
    // Use the configured num_samples (same as used in metrics calculation)
    size_t num_samples = config->num_samples;

    // Verify we have enough bytes
    size_t bytes_needed = best_offset + (num_samples - 1) * best_stride + 1;
    if (sample_size < bytes_needed || num_samples < config->max_amdf_width * 2) {
        // Not enough data - return a reasonable default
        return config->min_amdf_width;
    }

    // Allocate AMDF result array
    int64_t* amdf = calloc(config->max_amdf_width, sizeof(int64_t));
    if (!amdf) {
        return config->min_amdf_width;
    }

    // Pre-extract signal values for efficiency
    int16_t* signal = malloc(num_samples * sizeof(int16_t));
    if (!signal) {
        free(amdf);
        return config->min_amdf_width;
    }

    for (size_t i = 0; i < num_samples; i++) {
        signal[i] = sample_buffer[best_offset + i * best_stride];
    }

    // Compute AMDF for each lag
    for (uint32_t lag = config->min_amdf_width; lag < config->max_amdf_width; lag++) {
        int64_t sum = 0;
        size_t count = num_samples - lag;
        for (size_t i = 0; i < count; i++) {
            sum += abs(signal[i] - signal[i + lag]);
        }
        amdf[lag] = sum;
    }

    // Find minimum (excluding the beginning where AMDF tends toward 0)
    int64_t min_amdf = LLONG_MAX;
    uint32_t best_width = config->min_amdf_width;

    for (uint32_t lag = config->min_amdf_width; lag < config->max_amdf_width; lag++) {
        if (amdf[lag] < min_amdf) {
            min_amdf = amdf[lag];
            best_width = lag;
        }
    }

    free(signal);
    free(amdf);

    return best_width;
}

// --- Phase 5: Image Reconstruction ---

// Helper to get bytes per pixel for each format
static uint32_t get_bytes_per_pixel(PixelFormat format) {
    switch (format) {
        case FORMAT_GRAY_8:       return 1;
        case FORMAT_GRAY_ALPHA_8: return 2;
        case FORMAT_RGB_8:        return 3;
        case FORMAT_RGBA_8:       return 4;
        case FORMAT_RGB_16_LE:
        case FORMAT_RGB_16_BE:    return 6;
        default:                  return 1;
    }
}

bool reconstruct_image(const uint8_t* raw_buffer, size_t raw_size, uint32_t width,
                        ClassificationResult class_result,
                        uint8_t** out_image_buffer, size_t* out_image_size) {
    uint32_t bpp = get_bytes_per_pixel(class_result.format);
    uint32_t height = (uint32_t)(raw_size / (width * bpp));

    if (height == 0 || width == 0) {
        return false;
    }

    // Determine output format (always RGB for color, grayscale for mono)
    bool is_color = (class_result.format == FORMAT_RGB_8 ||
                     class_result.format == FORMAT_RGBA_8 ||
                     class_result.format == FORMAT_RGB_16_LE ||
                     class_result.format == FORMAT_RGB_16_BE);

    size_t out_channels = is_color ? 3 : 1;
    size_t out_size = (size_t)width * height * out_channels;

    uint8_t* output = malloc(out_size);
    if (!output) {
        return false;
    }

    // Reconstruct based on format
    size_t src_idx = 0;
    size_t dst_idx = 0;

    switch (class_result.format) {
        case FORMAT_GRAY_8:
            for (size_t i = 0; i < width * height && src_idx < raw_size; i++) {
                output[dst_idx++] = raw_buffer[src_idx];
                src_idx += 1;
            }
            break;

        case FORMAT_GRAY_ALPHA_8:
            for (size_t i = 0; i < width * height && src_idx + 1 < raw_size; i++) {
                output[dst_idx++] = raw_buffer[src_idx]; // Gray channel
                src_idx += 2; // Skip alpha
            }
            break;

        case FORMAT_RGB_8:
            for (size_t i = 0; i < width * height && src_idx + 2 < raw_size; i++) {
                output[dst_idx++] = raw_buffer[src_idx];
                output[dst_idx++] = raw_buffer[src_idx + 1];
                output[dst_idx++] = raw_buffer[src_idx + 2];
                src_idx += 3;
            }
            break;

        case FORMAT_RGBA_8:
            for (size_t i = 0; i < width * height && src_idx + 3 < raw_size; i++) {
                output[dst_idx++] = raw_buffer[src_idx];
                output[dst_idx++] = raw_buffer[src_idx + 1];
                output[dst_idx++] = raw_buffer[src_idx + 2];
                src_idx += 4; // Skip alpha
            }
            break;

        case FORMAT_RGB_16_BE:
            // Big endian: high byte first, use high byte only for 8-bit output
            for (size_t i = 0; i < width * height && src_idx + 5 < raw_size; i++) {
                output[dst_idx++] = raw_buffer[src_idx];     // R high
                output[dst_idx++] = raw_buffer[src_idx + 2]; // G high
                output[dst_idx++] = raw_buffer[src_idx + 4]; // B high
                src_idx += 6;
            }
            break;

        case FORMAT_RGB_16_LE:
            // Little endian: low byte first, use high byte (offset 1) for 8-bit output
            for (size_t i = 0; i < width * height && src_idx + 5 < raw_size; i++) {
                output[dst_idx++] = raw_buffer[src_idx + 1]; // R high
                output[dst_idx++] = raw_buffer[src_idx + 3]; // G high
                output[dst_idx++] = raw_buffer[src_idx + 5]; // B high
                src_idx += 6;
            }
            break;

        case FORMAT_UNKNOWN:
        default:
            // Fallback: use the best offset channel as grayscale
            for (size_t i = 0; i < width * height; i++) {
                size_t idx = class_result.best_offset + i * class_result.best_stride;
                if (idx < raw_size) {
                    output[dst_idx++] = raw_buffer[idx];
                } else {
                    output[dst_idx++] = 0;
                }
            }
            break;
    }

    *out_image_buffer = output;
    *out_image_size = out_size;

    return true;
}
