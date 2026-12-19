"""Pure NumPy mathematical image comparison engine (SSIM, PSNR, MAE/RMSE, Heatmaps)."""

from __future__ import annotations

from dataclasses import dataclass
import math
import numpy as np

from . import constants as C


@dataclass(frozen=True)
class ComparisonMetrics:
    """Immutable pixel- and structure-level comparison metrics."""

    width: int
    height: int
    gravity_width: int
    gravity_height: int
    reference_width: int
    reference_height: int
    size_mismatch: bool
    exact_match: bool
    ssim: float
    ssim_luminance: float
    ssim_contrast: float
    ssim_structure: float
    psnr_db: float | None
    mae: float
    rmse: float
    mae_r: float
    mae_g: float
    mae_b: float
    mismatch_ratio_strict: float
    mismatch_ratio_tol: float
    channel_tolerance: int

    def to_dict(self) -> dict[str, object]:
        return {
            "width": self.width,
            "height": self.height,
            "gravity_width": self.gravity_width,
            "gravity_height": self.gravity_height,
            "reference_width": self.reference_width,
            "reference_height": self.reference_height,
            "size_mismatch": self.size_mismatch,
            "exact_match": self.exact_match,
            "ssim": round(self.ssim, 6),
            "ssim_luminance": round(self.ssim_luminance, 6),
            "ssim_contrast": round(self.ssim_contrast, 6),
            "ssim_structure": round(self.ssim_structure, 6),
            "psnr_db": None if self.psnr_db is None else round(self.psnr_db, 4),
            "mae": round(self.mae, 4),
            "rmse": round(self.rmse, 4),
            "mae_r": round(self.mae_r, 4),
            "mae_g": round(self.mae_g, 4),
            "mae_b": round(self.mae_b, 4),
            "mismatch_ratio_strict": round(self.mismatch_ratio_strict, 6),
            "mismatch_ratio_tol": round(self.mismatch_ratio_tol, 6),
            "channel_tolerance": self.channel_tolerance,
        }


def _validate_rgb_array(arr: np.ndarray) -> np.ndarray:
    if arr.ndim != 3 or arr.shape[2] < C.BYTES_PER_RGB_PIXEL:
        raise ValueError(f"Expected HxWx3+ image array, got shape {arr.shape}")
    return np.ascontiguousarray(arr[:, :, : C.BYTES_PER_RGB_PIXEL], dtype=np.float64)


def align_rgb_arrays(
    gravity_rgb: np.ndarray,
    reference_rgb: np.ndarray,
    pad_value: int = C.CANVAS_PAD_VALUE,
) -> tuple[np.ndarray, np.ndarray, bool]:
    """Align two RGB images onto a shared (max_h, max_w, 3) canvas without resampling."""
    a = _validate_rgb_array(gravity_rgb)
    b = _validate_rgb_array(reference_rgb)
    ha, wa, _ = a.shape
    hb, wb, _ = b.shape
    if ha == hb and wa == wb:
        return a, b, False
    out_h = max(ha, hb)
    out_w = max(wa, wb)
    ca = np.full((out_h, out_w, C.BYTES_PER_RGB_PIXEL), float(pad_value), dtype=np.float64)
    cb = np.full((out_h, out_w, C.BYTES_PER_RGB_PIXEL), float(pad_value), dtype=np.float64)
    ca[:ha, :wa, :] = a
    cb[:hb, :wb, :] = b
    return ca, cb, True


def rgb_to_luma_bt709(rgb: np.ndarray) -> np.ndarray:
    """Convert float64 RGB [0..255] image to ITU-R BT.709 relative luminance."""
    return C.LUMA_R * rgb[:, :, 0] + C.LUMA_G * rgb[:, :, 1] + C.LUMA_B * rgb[:, :, 2]


def _gaussian_kernel_1d(size: int = C.SSIM_WINDOW_SIZE, sigma: float = C.SSIM_WINDOW_SIGMA) -> np.ndarray:
    if size % 2 == 0 or size < 3:
        raise ValueError(f"Gaussian window size must be an odd integer >= 3, got {size}")
    radius = size // 2
    coords = np.arange(-radius, radius + 1, dtype=np.float64)
    kernel = np.exp(-0.5 * (coords / sigma) ** 2)
    kernel /= np.sum(kernel)
    return kernel


def _convolve_axis_edge(arr: np.ndarray, kernel: np.ndarray, axis: int) -> np.ndarray:
    radius = len(kernel) // 2
    pad_spec = [(0, 0), (0, 0)]
    pad_spec[axis] = (radius, radius)
    padded = np.pad(arr, pad_spec, mode="edge")
    out = np.zeros_like(arr, dtype=np.float64)
    length = arr.shape[axis]
    for idx, weight in enumerate(kernel):
        if axis == 0:
            out += weight * padded[idx : idx + length, :]
        else:
            out += weight * padded[:, idx : idx + length]
    return out


def _gaussian_filter_2d(img: np.ndarray, kernel: np.ndarray) -> np.ndarray:
    tmp = _convolve_axis_edge(img, kernel, axis=1)
    return _convolve_axis_edge(tmp, kernel, axis=0)


def compute_ssim_maps(
    luma_a: np.ndarray,
    luma_b: np.ndarray,
) -> tuple[np.ndarray, float, float, float, float]:
    """Compute Wang et al. (2004) SSIM spatial map and L/C/S component means."""
    kernel = _gaussian_kernel_1d(C.SSIM_WINDOW_SIZE, C.SSIM_WINDOW_SIGMA)
    mu_x = _gaussian_filter_2d(luma_a, kernel)
    mu_y = _gaussian_filter_2d(luma_b, kernel)

    mu_x_sq = mu_x * mu_x
    mu_y_sq = mu_y * mu_y
    mu_xy = mu_x * mu_y

    sigma_x_sq = np.maximum(0.0, _gaussian_filter_2d(luma_a * luma_a, kernel) - mu_x_sq)
    sigma_y_sq = np.maximum(0.0, _gaussian_filter_2d(luma_b * luma_b, kernel) - mu_y_sq)
    sigma_xy = _gaussian_filter_2d(luma_a * luma_b, kernel) - mu_xy

    sigma_x = np.sqrt(sigma_x_sq)
    sigma_y = np.sqrt(sigma_y_sq)
    c3 = 0.5 * C.SSIM_C2

    lum_map = (2.0 * mu_xy + C.SSIM_C1) / (mu_x_sq + mu_y_sq + C.SSIM_C1 + C.SSIM_EPS)
    con_map = (2.0 * sigma_x * sigma_y + C.SSIM_C2) / (sigma_x_sq + sigma_y_sq + C.SSIM_C2 + C.SSIM_EPS)
    str_map = (sigma_xy + c3) / (sigma_x * sigma_y + c3 + C.SSIM_EPS)

    ssim_map = ((2.0 * mu_xy + C.SSIM_C1) * (2.0 * sigma_xy + C.SSIM_C2)) / (
        (mu_x_sq + mu_y_sq + C.SSIM_C1) * (sigma_x_sq + sigma_y_sq + C.SSIM_C2) + C.SSIM_EPS
    )
    ssim_map = np.clip(ssim_map, -1.0, 1.0)
    return (
        ssim_map,
        float(np.mean(ssim_map)),
        float(np.mean(lum_map)),
        float(np.mean(con_map)),
        float(np.mean(str_map)),
    )


def _apply_colormap(norm_01: np.ndarray) -> np.ndarray:
    x = np.clip(norm_01, 0.0, 1.0)
    stops = C.HEATMAP_LUT_STOPS
    pos = np.array([s[0] for s in stops], dtype=np.float64)
    out = np.empty((x.shape[0], x.shape[1], C.BYTES_PER_RGB_PIXEL), dtype=np.uint8)
    for ch in range(C.BYTES_PER_RGB_PIXEL):
        vals = np.array([s[1][ch] for s in stops], dtype=np.float64)
        out[:, :, ch] = np.clip(np.round(np.interp(x, pos, vals)), 0.0, C.SSIM_DYNAMIC_RANGE_L).astype(np.uint8)
    return out


def build_diff_heatmap(
    aligned_a: np.ndarray,
    aligned_b: np.ndarray,
    ssim_map: np.ndarray,
) -> np.ndarray:
    """Build perceptual RGB heatmap combining structural error (1-SSIM) and L-inf pixel delta."""
    l_inf_norm = np.max(np.abs(aligned_a - aligned_b), axis=2) / C.SSIM_DYNAMIC_RANGE_L
    struct_err = np.clip((1.0 - ssim_map) * 0.5, 0.0, 1.0)
    combined = C.HEATMAP_SSIM_WEIGHT * struct_err + C.HEATMAP_DELTA_WEIGHT * l_inf_norm
    # Boost subtle non-zero differences smoothly so minor layout shifts remain readable
    perceptual = np.sqrt(np.clip(combined, 0.0, 1.0))
    return _apply_colormap(perceptual)


def build_ssim_map(ssim_map: np.ndarray) -> np.ndarray:
    """Render raw SSIM map as grayscale uint8 RGB (white = identical, dark = divergent)."""
    gray = np.clip(np.round(np.clip(ssim_map, 0.0, 1.0) * C.SSIM_DYNAMIC_RANGE_L), 0.0, C.SSIM_DYNAMIC_RANGE_L).astype(
        np.uint8
    )
    return np.stack([gray, gray, gray], axis=2)


def compute_metrics(
    gravity_rgb: np.ndarray,
    reference_rgb: np.ndarray,
    channel_tolerance: int = C.DEFAULT_CHANNEL_TOLERANCE,
) -> tuple[ComparisonMetrics, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Compute full visual metrics and aligned buffers + SSIM map for compositing."""
    gh, gw = int(gravity_rgb.shape[0]), int(gravity_rgb.shape[1])
    rh, rw = int(reference_rgb.shape[0]), int(reference_rgb.shape[1])
    ca, cb, size_mismatch = align_rgb_arrays(gravity_rgb, reference_rgb)
    h, w = int(ca.shape[0]), int(ca.shape[1])

    diff = np.abs(ca - cb)
    max_ch_diff = np.max(diff, axis=2)
    mae = float(np.mean(diff))
    mse = float(np.mean(diff * diff))
    rmse = math.sqrt(mse)
    mae_r = float(np.mean(diff[:, :, 0]))
    mae_g = float(np.mean(diff[:, :, 1]))
    mae_b = float(np.mean(diff[:, :, 2]))
    mismatch_strict = float(np.mean(max_ch_diff > C.STRICT_CHANNEL_TOLERANCE))
    mismatch_tol = float(np.mean(max_ch_diff > float(channel_tolerance)))
    exact_match = (not size_mismatch) and (mse == 0.0)
    psnr_db = None if mse == 0.0 else C.PSNR_FACTOR * math.log10(C.SSIM_DYNAMIC_RANGE_L / rmse)

    luma_a = rgb_to_luma_bt709(ca)
    luma_b = rgb_to_luma_bt709(cb)
    ssim_map, ssim_val, ssim_l, ssim_c, ssim_s = compute_ssim_maps(luma_a, luma_b)

    metrics = ComparisonMetrics(
        width=w,
        height=h,
        gravity_width=gw,
        gravity_height=gh,
        reference_width=rw,
        reference_height=rh,
        size_mismatch=size_mismatch,
        exact_match=exact_match,
        ssim=ssim_val,
        ssim_luminance=ssim_l,
        ssim_contrast=ssim_c,
        ssim_structure=ssim_s,
        psnr_db=psnr_db,
        mae=mae,
        rmse=rmse,
        mae_r=mae_r,
        mae_g=mae_g,
        mae_b=mae_b,
        mismatch_ratio_strict=mismatch_strict,
        mismatch_ratio_tol=mismatch_tol,
        channel_tolerance=channel_tolerance,
    )
    return metrics, ca, cb, ssim_map, max_ch_diff
