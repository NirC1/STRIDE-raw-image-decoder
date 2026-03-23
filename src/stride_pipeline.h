#ifndef STRIDE_PIPELINE_H
#define STRIDE_PIPELINE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

// Defines the absolute maximum stride the memory can handle without reallocating
#define STRIDE_MAX_SUPPORTED 16

/**
 * Master configuration context for the pipeline.
 * Allows overriding defaults for rare file formats.
 */
typedef struct {
    uint32_t max_stride;       // e.g., Default 6, User can override to 8
    uint32_t min_amdf_width;   // e.g., Default 100
    uint32_t max_amdf_width;   // e.g., Default 8000
    size_t   num_samples;      // e.g., Default 100,000 samples per channel (not bytes)
    double   sd_threshold;     // e.g., Default 3.0
} StrideConfig;

/**
 * Represents the deduced layout and depth of the raw pixel data.
 */
typedef enum {
    FORMAT_UNKNOWN = 0, // Fallback to generic visual
    FORMAT_GRAY_8,
    FORMAT_GRAY_ALPHA_8, // Grayscale + Alpha (GA)
    FORMAT_RGB_8,
    FORMAT_RGBA_8,
    FORMAT_RGB_16_LE,   // Little Endian
    FORMAT_RGB_16_BE    // Big Endian
} PixelFormat;

/**
 * Statistical measures for a single extracted byte stream (stride + offset).
 */
typedef struct {
    double mean_squared_diff; // Core metric: smoothness
    bool   is_constant;       // True if min == max (e.g., an Alpha channel)
} SignalMetrics;

/**
 * Holds the complete statistical analysis for a specific stride across all its offsets.
 */
typedef struct {
    uint32_t stride;
    SignalMetrics offsets[STRIDE_MAX_SUPPORTED]; // Max offsets we care to track per stride
} StrideAnalysis;

/**
 * The final decision output from the classifier.
 */
typedef struct {
    PixelFormat format;
    uint32_t best_stride;
    uint32_t best_offset;      // The offset containing the cleanest "payload" channel
} ClassificationResult;

// --- Pipeline Function Prototypes ---

/**
 * @brief Returns a StrideConfig struct initialized with production-ready defaults.
 */
StrideConfig get_default_config(void);

/**
 * @brief Phase 1: Extracts a representative sample chunk from the file buffer.
 * Center extraction avoids missing data due to file headers or padded footers.
 * Returns enough bytes to cover num_samples * max_stride.
 * @param full_buffer Pointer to the complete mapped file.
 * @param full_size Total size of the file in bytes.
 * @param config Pointer to the configuration (provides num_samples and max_stride).
 * @param out_sample_size Populated with the actual extracted size in bytes.
 * @return Pointer to the start of the extracted sample region.
 */
const uint8_t* extract_sample(const uint8_t* full_buffer, size_t full_size, const StrideConfig* config, size_t* out_sample_size);

/**
 * @brief Phase 2: Generates metrics for a specific stride and offset.
 * @param sample_buffer Pointer to the data sample.
 * @param sample_size Size of the sample buffer in bytes.
 * @param stride The byte step.
 * @param offset The starting byte offset (0 to stride - 1).
 * @param num_samples Number of samples to analyze (same for all strides).
 * @param out_metrics Pointer to struct where the calculated statistics will be stored.
 */
void calculate_signal_metrics(const uint8_t* sample_buffer, size_t sample_size, uint32_t stride, uint32_t offset, size_t num_samples, SignalMetrics* out_metrics);

/**
 * @brief Phase 3: Evaluates the gathered metrics to determine the pixel structure.
 * Matches arrays of metrics against known format signatures (e.g., [Payload, Payload, Payload, Constant] -> RGBA).
 * * @param analyses Array of StrideAnalysis structs (size must be at least config->max_stride).
 * @param config Pointer to the configuration context.
 * @return The deduced format and the target offset for AMDF width detection.
 */
ClassificationResult classify_pixel_structure(const StrideAnalysis* analyses, const StrideConfig* config);

/**
 * @brief Phase 4: Calculates the image width by finding the fundamental period using AMDF.
 * * @param sample_buffer Pointer to the data sample.
 * @param sample_size Size of the sample buffer.
 * @param best_stride The stride deduced by the classifier.
 * @param best_offset The cleanest channel offset deduced by the classifier.
 * @param config Pointer to the configuration context (provides min/max width bounds).
 * @return The calculated width in pixels.
 */
uint32_t detect_image_width_amdf(const uint8_t* sample_buffer, size_t sample_size, uint32_t best_stride, uint32_t best_offset, const StrideConfig* config);

/**
 * @brief Phase 5: Reconstructs the final image based on the deduced format and width.
 * * @param raw_buffer Pointer to the entire raw file data.
 * @param raw_size Total size of the raw file.
 * @param width The width returned by Phase 4.
 * @param class_result The format specifications returned by Phase 3.
 * @param out_image_buffer Pointer to a pointer that will be dynamically allocated with the final RGB/Grayscale image data.
 * @param out_image_size Pointer to store the size of the dynamically allocated output buffer.
 * @return true on successful reconstruction, false on memory/parsing failure.
 */
bool reconstruct_image(const uint8_t* raw_buffer, size_t raw_size, uint32_t width, ClassificationResult class_result, uint8_t** out_image_buffer, size_t* out_image_size);







#endif