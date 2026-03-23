# STRIDE - Statistical Tool for Raw Image Depth and width Extraction

A statistical tool that automatically detects pixel format (depth) and image width from raw byte dumps.

## How It Works

1. **Stride Analysis** - Tests byte patterns (strides 1-6) to find pixel structure
2. **Format Detection** - Identifies pixel format (Grayscale, RGB, RGBA, 16-bit)
3. **Width Detection** - Uses AMDF (Average Magnitude Difference Function) to find image width
4. **Reconstruction** - Builds the final image from detected parameters

## Supported Formats

- `GRAY_8` - 8-bit grayscale
- `GRAY_ALPHA_8` - 8-bit grayscale + alpha
- `RGB_8` - 24-bit color
- `RGBA_8` - 32-bit color + alpha
- `RGB_16_LE` - 48-bit color, little endian
- `RGB_16_BE` - 48-bit color, big endian

## Build

```bash
gcc -o stride_decode src/main.c src/stride_pipeline.c -lm -Wall -Wextra -O2
```

## Usage

```bash
./stride_decode <input.btr> <output.ppm>
```

### Options

- `-q, --quiet` - Minimal output
- `-v, --verbose` - Show configuration details

### Example

```bash
./stride_decode dump.bin recovered.ppm
```

Output:
```
[STEP]  Loading input file: dump.bin
[DATA]    File size: 9.00 MB (9437184 bytes)

[STEP]  Analyzing stride patterns (testing strides 1-6)...
[INFO]  Stride Analysis Results:
  | Stride | Offset | Mean Squared Diff    | Constant | Smoothness  |
  |      3 |      0 |                17.61 |       no | very smooth |
  ...

[STEP]  Classifying pixel structure...
[DATA]    Detected format: RGB_8 (24-bit color)

[STEP]  Detecting image width via AMDF...
[DATA]    Detected width: 1920 pixels

[INFO]  DECODE COMPLETE
[DATA]    Dimensions: 1920 x 1638
```

## Library API

```c
#include "stride_pipeline.h"

// Get default configuration
StrideConfig config = get_default_config();

// Extract sample from buffer
const uint8_t* sample = extract_sample(buffer, size, &config, &sample_size);

// Calculate metrics for each stride/offset
calculate_signal_metrics(sample, sample_size, stride, offset, num_samples, &metrics);

// Classify pixel structure
ClassificationResult result = classify_pixel_structure(analyses, &config);

// Detect width
uint32_t width = detect_image_width_amdf(sample, sample_size, stride, offset, &config);

// Reconstruct image
reconstruct_image(buffer, size, width, result, &out_buffer, &out_size);
```
