#include "stride_pipeline.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// --- Logging Utilities ---

#define LOG_INFO(fmt, ...)  printf("[INFO]  " fmt "\n", ##__VA_ARGS__)
#define LOG_STEP(fmt, ...)  printf("[STEP]  " fmt "\n", ##__VA_ARGS__)
#define LOG_DATA(fmt, ...)  printf("[DATA]  " fmt "\n", ##__VA_ARGS__)
#define LOG_ERROR(fmt, ...) fprintf(stderr, "[ERROR] " fmt "\n", ##__VA_ARGS__)

static double get_time_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
}

// --- Format Helpers ---

static const char* format_name(PixelFormat fmt) {
    switch (fmt) {
        case FORMAT_UNKNOWN:      return "UNKNOWN (fallback grayscale)";
        case FORMAT_GRAY_8:       return "GRAY_8 (8-bit grayscale)";
        case FORMAT_GRAY_ALPHA_8: return "GRAY_ALPHA_8 (8-bit grayscale + alpha)";
        case FORMAT_RGB_8:        return "RGB_8 (24-bit color)";
        case FORMAT_RGBA_8:       return "RGBA_8 (32-bit color + alpha)";
        case FORMAT_RGB_16_LE:    return "RGB_16_LE (48-bit color, little endian)";
        case FORMAT_RGB_16_BE:    return "RGB_16_BE (48-bit color, big endian)";
        default:                  return "INVALID";
    }
}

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

static const char* format_bytes(size_t bytes) {
    static char buf[64];
    if (bytes >= 1024 * 1024 * 1024) {
        snprintf(buf, sizeof(buf), "%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024 * 1024) {
        snprintf(buf, sizeof(buf), "%.2f MB", bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024) {
        snprintf(buf, sizeof(buf), "%.2f KB", bytes / 1024.0);
    } else {
        snprintf(buf, sizeof(buf), "%zu bytes", bytes);
    }
    return buf;
}

// --- File I/O ---

static uint8_t* load_file(const char* path, size_t* out_size) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (size <= 0) {
        fclose(f);
        return NULL;
    }

    uint8_t* buffer = malloc((size_t)size);
    if (!buffer) {
        fclose(f);
        return NULL;
    }

    size_t read = fread(buffer, 1, (size_t)size, f);
    fclose(f);

    if (read != (size_t)size) {
        free(buffer);
        return NULL;
    }

    *out_size = (size_t)size;
    return buffer;
}

static bool write_ppm(const char* filename, const uint8_t* data,
                      uint32_t width, uint32_t height, bool is_color) {
    FILE* f = fopen(filename, "wb");
    if (!f) return false;

    if (is_color) {
        fprintf(f, "P6\n%u %u\n255\n", width, height);
        fwrite(data, 1, (size_t)width * height * 3, f);
    } else {
        fprintf(f, "P5\n%u %u\n255\n", width, height);
        fwrite(data, 1, (size_t)width * height, f);
    }

    fclose(f);
    return true;
}

// --- Logging Functions ---

static void log_config(const StrideConfig* config) {
    LOG_INFO("Configuration:");
    LOG_DATA("  max_stride:     %u", config->max_stride);
    LOG_DATA("  min_amdf_width: %u", config->min_amdf_width);
    LOG_DATA("  max_amdf_width: %u", config->max_amdf_width);
    LOG_DATA("  num_samples:    %zu (per channel)", config->num_samples);
    LOG_DATA("  sd_threshold:   %.2f", config->sd_threshold);
}

static void log_metrics_table(const StrideAnalysis* analyses, uint32_t max_stride) {
    printf("\n");
    LOG_INFO("Stride Analysis Results:");
    printf("  +--------+--------+----------------------+----------+-------------+\n");
    printf("  | Stride | Offset | Mean Squared Diff    | Constant | Smoothness  |\n");
    printf("  +--------+--------+----------------------+----------+-------------+\n");

    for (uint32_t s = 1; s <= max_stride; s++) {
        for (uint32_t off = 0; off < s; off++) {
            const SignalMetrics* m = &analyses[s].offsets[off];

            const char* smoothness;
            if (m->is_constant) {
                smoothness = "CONSTANT";
            } else if (m->mean_squared_diff < 100) {
                smoothness = "very smooth";
            } else if (m->mean_squared_diff < 1000) {
                smoothness = "smooth";
            } else if (m->mean_squared_diff < 10000) {
                smoothness = "moderate";
            } else {
                smoothness = "noisy";
            }

            printf("  | %6u | %6u | %20.2f | %8s | %11s |\n",
                   s, off, m->mean_squared_diff,
                   m->is_constant ? "yes" : "no", smoothness);
        }
        if (s < max_stride) {
            printf("  +--------+--------+----------------------+----------+-------------+\n");
        }
    }
    printf("  +--------+--------+----------------------+----------+-------------+\n\n");
}

static void log_classification(const ClassificationResult* result) {
    LOG_INFO("Classification Result:");
    LOG_DATA("  Detected format: %s", format_name(result->format));
    LOG_DATA("  Best stride:     %u bytes/pixel", result->best_stride);
    LOG_DATA("  Best offset:     %u (cleanest channel for AMDF)", result->best_offset);

    // Explain what this means
    printf("\n");
    switch (result->format) {
        case FORMAT_RGBA_8:
            LOG_INFO("Interpretation: 4 bytes per pixel (R, G, B, Alpha)");
            LOG_INFO("  Offset 0-2: Color channels (varying values)");
            LOG_INFO("  Offset 3: Alpha channel (likely constant 255)");
            break;
        case FORMAT_RGB_8:
            LOG_INFO("Interpretation: 3 bytes per pixel (R, G, B)");
            break;
        case FORMAT_GRAY_8:
            LOG_INFO("Interpretation: 1 byte per pixel (grayscale)");
            break;
        case FORMAT_GRAY_ALPHA_8:
            LOG_INFO("Interpretation: 2 bytes per pixel (Gray, Alpha)");
            break;
        case FORMAT_RGB_16_BE:
            LOG_INFO("Interpretation: 6 bytes per pixel (16-bit RGB, big endian)");
            LOG_INFO("  High bytes at even offsets (0, 2, 4)");
            break;
        case FORMAT_RGB_16_LE:
            LOG_INFO("Interpretation: 6 bytes per pixel (16-bit RGB, little endian)");
            LOG_INFO("  High bytes at odd offsets (1, 3, 5)");
            break;
        default:
            LOG_INFO("Interpretation: Unknown format, using best channel as grayscale");
            break;
    }
}

static void log_amdf_result(uint32_t width, double elapsed_ms) {
    LOG_INFO("AMDF Width Detection:");
    LOG_DATA("  Detected width:  %u pixels", width);
    LOG_DATA("  Computation time: %.2f ms", elapsed_ms);
}

static void log_reconstruction(uint32_t width, uint32_t height,
                                PixelFormat format, size_t raw_size) {
    uint32_t bpp = get_bytes_per_pixel(format);
    size_t expected_size = (size_t)width * height * bpp;

    printf("\n");
    LOG_INFO("Image Reconstruction:");
    LOG_DATA("  Dimensions:      %u x %u pixels", width, height);
    LOG_DATA("  Bytes per pixel: %u", bpp);
    LOG_DATA("  Total pixels:    %zu", (size_t)width * height);
    LOG_DATA("  Expected size:   %s", format_bytes(expected_size));
    LOG_DATA("  Actual file:     %s", format_bytes(raw_size));

    if (raw_size > expected_size) {
        size_t extra = raw_size - expected_size;
        LOG_DATA("  Extra bytes:     %s (%.2f%% padding/truncated rows)",
                format_bytes(extra), 100.0 * extra / raw_size);
    } else if (raw_size < expected_size) {
        size_t missing = expected_size - raw_size;
        LOG_DATA("  Missing bytes:   %s (incomplete image)", format_bytes(missing));
    }
}

// --- Main ---

static void print_usage(const char* program) {
    fprintf(stderr, "STRIDE Image Decoder - Extract images from raw byte dumps\n\n");
    fprintf(stderr, "Usage: %s <input.btr> <output.ppm> [options]\n\n", program);
    fprintf(stderr, "Options:\n");
    fprintf(stderr, "  -q, --quiet     Minimal output\n");
    fprintf(stderr, "  -v, --verbose   Extra verbose output\n");
    fprintf(stderr, "  -h, --help      Show this help\n");
    fprintf(stderr, "\nSupported output: PPM (Netpbm) format\n");
}

int main(int argc, char* argv[]) {
    if (argc < 3) {
        print_usage(argv[0]);
        return 1;
    }

    // Parse arguments
    const char* input_path = NULL;
    const char* output_path = NULL;
    bool quiet = false;
    bool verbose = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-q") == 0 || strcmp(argv[i], "--quiet") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0) {
            verbose = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (!input_path) {
            input_path = argv[i];
        } else if (!output_path) {
            output_path = argv[i];
        }
    }

    if (!input_path || !output_path) {
        print_usage(argv[0]);
        return 1;
    }

    double total_start = get_time_ms();

    // ========== PHASE 0: Load File ==========
    if (!quiet) {
        printf("\n");
        LOG_STEP("Loading input file: %s", input_path);
    }

    double phase_start = get_time_ms();
    size_t raw_size;
    uint8_t* raw_buffer = load_file(input_path, &raw_size);
    if (!raw_buffer) {
        LOG_ERROR("Could not load file '%s'", input_path);
        return 1;
    }

    if (!quiet) {
        LOG_DATA("  File size: %s (%zu bytes)", format_bytes(raw_size), raw_size);
        LOG_DATA("  Load time: %.2f ms", get_time_ms() - phase_start);
    }

    // ========== PHASE 1: Configuration ==========
    StrideConfig config = get_default_config();
    if (verbose) {
        printf("\n");
        log_config(&config);
    }

    // ========== PHASE 2: Sample Extraction ==========
    if (!quiet) {
        printf("\n");
        LOG_STEP("Extracting sample for analysis...");
    }

    phase_start = get_time_ms();
    size_t sample_size;
    const uint8_t* sample = extract_sample(raw_buffer, raw_size,
                                            &config, &sample_size);

    if (!quiet) {
        LOG_DATA("  Sample size: %s (%zu samples/channel)", format_bytes(sample_size), config.num_samples);
        LOG_DATA("  Extract time: %.2f ms", get_time_ms() - phase_start);
    }

    // ========== PHASE 3: Stride Analysis ==========
    if (!quiet) {
        printf("\n");
        LOG_STEP("Analyzing stride patterns (testing strides 1-%u)...", config.max_stride);
    }

    phase_start = get_time_ms();
    StrideAnalysis analyses[STRIDE_MAX_SUPPORTED + 1] = {0};

    for (uint32_t stride = 1; stride <= config.max_stride; stride++) {
        analyses[stride].stride = stride;
        for (uint32_t offset = 0; offset < stride; offset++) {
            calculate_signal_metrics(sample, sample_size, stride, offset,
                                     config.num_samples, &analyses[stride].offsets[offset]);
        }
    }

    if (!quiet) {
        LOG_DATA("  Analysis time: %.2f ms", get_time_ms() - phase_start);
        log_metrics_table(analyses, config.max_stride);
    }

    // ========== PHASE 4: Classification ==========
    if (!quiet) {
        LOG_STEP("Classifying pixel structure...");
    }

    phase_start = get_time_ms();
    ClassificationResult result = classify_pixel_structure(analyses, &config);

    if (!quiet) {
        LOG_DATA("  Classification time: %.2f ms", get_time_ms() - phase_start);
        log_classification(&result);
    }

    // ========== PHASE 5: Width Detection ==========
    if (!quiet) {
        printf("\n");
        LOG_STEP("Detecting image width via AMDF (testing widths %u-%u)...",
                config.min_amdf_width, config.max_amdf_width);
    }

    phase_start = get_time_ms();
    uint32_t width = detect_image_width_amdf(sample, sample_size,
                                              result.best_stride, result.best_offset,
                                              &config);
    double amdf_time = get_time_ms() - phase_start;

    if (!quiet) {
        log_amdf_result(width, amdf_time);
    }

    // ========== PHASE 6: Reconstruction ==========
    if (!quiet) {
        printf("\n");
        LOG_STEP("Reconstructing image...");
    }

    phase_start = get_time_ms();
    uint8_t* image_buffer;
    size_t image_size;

    if (!reconstruct_image(raw_buffer, raw_size, width, result,
                           &image_buffer, &image_size)) {
        LOG_ERROR("Failed to reconstruct image");
        free(raw_buffer);
        return 1;
    }

    uint32_t bpp = get_bytes_per_pixel(result.format);
    uint32_t height = (uint32_t)(raw_size / (width * bpp));
    bool is_color = (result.format == FORMAT_RGB_8 ||
                     result.format == FORMAT_RGBA_8 ||
                     result.format == FORMAT_RGB_16_LE ||
                     result.format == FORMAT_RGB_16_BE);

    if (!quiet) {
        LOG_DATA("  Reconstruction time: %.2f ms", get_time_ms() - phase_start);
        log_reconstruction(width, height, result.format, raw_size);
    }

    // ========== PHASE 7: Write Output ==========
    if (!quiet) {
        printf("\n");
        LOG_STEP("Writing output: %s", output_path);
    }

    phase_start = get_time_ms();
    if (!write_ppm(output_path, image_buffer, width, height, is_color)) {
        LOG_ERROR("Failed to write output file '%s'", output_path);
        free(image_buffer);
        free(raw_buffer);
        return 1;
    }

    if (!quiet) {
        LOG_DATA("  Output size: %s", format_bytes(image_size + 20)); // +header
        LOG_DATA("  Write time: %.2f ms", get_time_ms() - phase_start);
    }

    // ========== Summary ==========
    double total_time = get_time_ms() - total_start;

    printf("\n");
    LOG_INFO("========================================");
    LOG_INFO("DECODE COMPLETE");
    LOG_INFO("========================================");
    LOG_DATA("  Input:      %s", input_path);
    LOG_DATA("  Output:     %s", output_path);
    LOG_DATA("  Format:     %s", format_name(result.format));
    LOG_DATA("  Dimensions: %u x %u", width, height);
    LOG_DATA("  Total time: %.2f ms", total_time);
    printf("\n");

    free(image_buffer);
    free(raw_buffer);
    return 0;
}
