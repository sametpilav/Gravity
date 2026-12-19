"""Named specification and configuration constants for visual browser comparison."""

from __future__ import annotations

import os
from typing import Final

# Default viewport & capture geometry (matches gravity_cli defaults)
DEFAULT_VIEWPORT_WIDTH: Final[int] = 1280
DEFAULT_VIEWPORT_HEIGHT: Final[int] = 720
DEFAULT_DEVICE_SCALE_FACTOR: Final[int] = 1
DEFAULT_WAIT_MS: Final[int] = 200
DEFAULT_JS_TIMEOUT_MS: Final[int] = 2000
DEFAULT_CONNECT_TIMEOUT_MS: Final[int] = 10000
DEFAULT_TRANSFER_TIMEOUT_MS: Final[int] = 20000
DEFAULT_VIRTUAL_TIME_BUDGET_MS: Final[int] = 5000
DEFAULT_SUBPROCESS_TIMEOUT_S: Final[int] = 45
DEFAULT_MAX_WORKERS: Final[int] = 6
MAX_ALLOWED_WORKERS: Final[int] = 28

# Wang et al. (2004), "Image Quality Assessment: From Error Visibility to Structural Similarity"
# IEEE Transactions on Image Processing, 13(4), 600-612.
SSIM_DYNAMIC_RANGE_L: Final[float] = 255.0
SSIM_K1: Final[float] = 0.01
SSIM_K2: Final[float] = 0.03
SSIM_WINDOW_SIZE: Final[int] = 11
SSIM_WINDOW_SIGMA: Final[float] = 1.5
SSIM_C1: Final[float] = (SSIM_K1 * SSIM_DYNAMIC_RANGE_L) ** 2
SSIM_C2: Final[float] = (SSIM_K2 * SSIM_DYNAMIC_RANGE_L) ** 2
SSIM_EPS: Final[float] = 1e-12

# ITU-R BT.709-6 relative luminance coefficients
LUMA_R: Final[float] = 0.2126
LUMA_G: Final[float] = 0.7152
LUMA_B: Final[float] = 0.0722

# Pixel mismatch tolerance (default accounts for minor sub-pixel anti-aliasing deltas)
DEFAULT_CHANNEL_TOLERANCE: Final[int] = 2
STRICT_CHANNEL_TOLERANCE: Final[int] = 0
PSNR_FACTOR: Final[float] = 20.0
BYTES_PER_RGB_PIXEL: Final[int] = 3
CANVAS_PAD_VALUE: Final[int] = 255

# Quality bands for reporting & badges
SSIM_BAND_EXCELLENT: Final[float] = 0.90
SSIM_BAND_GOOD: Final[float] = 0.75
SSIM_BAND_FAIR: Final[float] = 0.50

# Heatmap weighting: blend perceptual structural error (1 - SSIM) and normalized pixel L-inf delta
HEATMAP_SSIM_WEIGHT: Final[float] = 0.55
HEATMAP_DELTA_WEIGHT: Final[float] = 0.45

# Compositor layout constants (px)
COMPOSITOR_HEADER_HEIGHT: Final[int] = 56
COMPOSITOR_PANEL_LABEL_HEIGHT: Final[int] = 26
COMPOSITOR_GUTTER: Final[int] = 6
COMPOSITOR_BG_RGB: Final[tuple[int, int, int]] = (17, 24, 39)
COMPOSITOR_HEADER_BG_RGB: Final[tuple[int, int, int]] = (15, 23, 42)
COMPOSITOR_PANEL_BAR_RGB: Final[tuple[int, int, int]] = (30, 41, 59)
COMPOSITOR_TEXT_RGB: Final[tuple[int, int, int]] = (241, 245, 249)
COMPOSITOR_MUTED_RGB: Final[tuple[int, int, int]] = (148, 163, 184)
COMPOSITOR_BADGE_GOOD_RGB: Final[tuple[int, int, int]] = (34, 197, 94)
COMPOSITOR_BADGE_WARN_RGB: Final[tuple[int, int, int]] = (245, 158, 11)
COMPOSITOR_BADGE_BAD_RGB: Final[tuple[int, int, int]] = (239, 68, 68)

# 5-stop perceptual heatmap ramp (dark navy -> cyan -> green -> amber -> red)
HEATMAP_LUT_STOPS: Final[tuple[tuple[float, tuple[int, int, int]], ...]] = (
    (0.00, (12, 18, 36)),
    (0.25, (14, 116, 144)),
    (0.50, (34, 197, 94)),
    (0.75, (250, 204, 21)),
    (1.00, (239, 68, 68)),
)

# Default relative locations
DEFAULT_SITES_MANIFEST: Final[str] = "scripts/compare_sites.json"
DEFAULT_GRAVITY_CLI_WINDOWS: Final[str] = "build/windows-RelWithDebInfo/gravity_cli.exe"
DEFAULT_GRAVITY_CLI_POSIX: Final[str] = "build/linux/gravity_cli"
DEFAULT_OUTPUT_ROOT: Final[str] = "build/visual-diff"

# Browser discovery candidates (Chrome prioritized before Edge)
CHROME_WINDOWS_CANDIDATES: Final[tuple[str, ...]] = (
    r"C:\Program Files\Google\Chrome\Application\chrome.exe",
    r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
    os.path.join(os.environ.get("LOCALAPPDATA", ""), r"Google\Chrome\Application\chrome.exe"),
)
EDGE_WINDOWS_CANDIDATES: Final[tuple[str, ...]] = (
    r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
    r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
)
CHROME_POSIX_NAMES: Final[tuple[str, ...]] = (
    "google-chrome",
    "google-chrome-stable",
    "chromium",
    "chromium-browser",
)
EDGE_POSIX_NAMES: Final[tuple[str, ...]] = (
    "microsoft-edge",
    "microsoft-edge-stable",
)
