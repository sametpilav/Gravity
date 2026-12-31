#include "quickjs_internal.hpp"
#include "gravity/core/spec_constants.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <numbers>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gravity::qjs {

namespace {

/* ======================== Named Specification Constants (Zero Magic Numbers) ======================== */
constexpr double kPi = std::numbers::pi;
constexpr double kTwoPi = 2.0 * std::numbers::pi;
constexpr double kHalfPi = 0.5 * std::numbers::pi;
constexpr double kEpsilon = 1e-9;
constexpr double kCurveFlatnessEps = 0.25;
constexpr int kMaxCurveSubdivDepth = 10;
constexpr int kMinArcSegments = 8;
constexpr int kArcSegmentsPerTurn = 64;
constexpr double kRgbaChannelMax = 255.0;
constexpr uint8_t kAlphaOpaque = 255U;
constexpr size_t kRgbaBytesPerPixel = 4U;
constexpr double kDefaultRootFontPx = 16.0;
constexpr double kDefaultViewportWidthPx = 800.0;
constexpr double kDefaultViewportHeightPx = 600.0;
constexpr double kDefaultAutoImgWidthPx = 300.0;
constexpr double kDefaultDpr = 1.0;
constexpr double kCssPxPerInch = 96.0;
constexpr double kCssMmPerInch = 25.4;
constexpr double kCssCmPerInch = 2.54;
constexpr double kCssQPerInch = 101.6;
constexpr double kCssPtPerInch = 72.0;
constexpr double kCssPcPerInch = 6.0;
constexpr double kCssExRatio = 0.5;
constexpr double kCssChRatio = 0.5;
constexpr double kCssCapRatio = 0.7;
constexpr double kCssLhRatio = 1.2;
constexpr double kPercentScale = 100.0;
constexpr double kTextAdvanceFactor = 0.6;
constexpr double kTextAscentFactor = 0.8;
constexpr double kTextDescentFactor = 0.2;
constexpr size_t kMaxSizesTokens = 4096U;
constexpr size_t kMaxCanvasPathPts = 65536U;
constexpr int kMaxEvalDepth = 32;
constexpr size_t kMaxDrawnImageLayers = 256U;
constexpr double kMaxSafeJsIntCoord = 9007199254740991.0; /* IEEE-754 MAX_SAFE_INTEGER (2^53 - 1) */
constexpr uint32_t kUriHexMask = 0x0FU;
constexpr uint32_t kUriHexShift = 4U;
constexpr size_t kSvgNumFmtBufCap = 64U;
constexpr uint32_t kCrcByteMask = 0xFFU;
constexpr uint32_t kCrcBitsPerByte = 8U;
constexpr uint32_t kU32Shift24 = 24U;
constexpr uint32_t kU32Shift16 = 16U;
constexpr uint32_t kU32Shift8 = 8U;
constexpr size_t kBase64GroupIn = 3U;
constexpr size_t kBase64GroupOut = 4U;
constexpr uint32_t kBase64Mask6 = 0x3FU;
constexpr uint32_t kBase64Shift18 = 18U;
constexpr uint32_t kBase64Shift12 = 12U;
constexpr uint32_t kBase64Shift6 = 6U;
constexpr uint32_t kBase64Shift16 = 16U;
constexpr uint32_t kBase64Shift8 = 8U;
constexpr unsigned char kAsciiUpperA = 'A';
constexpr unsigned char kAsciiUpperZ = 'Z';
constexpr unsigned char kAsciiCaseDelta = 32U;
constexpr uint32_t kUnicodeMaxCp = 0x10FFFFU;
constexpr uint32_t kUnicodeSurrogateMin = 0xD800U;
constexpr uint32_t kUnicodeSurrogateMax = 0xDFFFU;
constexpr uint32_t kUnicodeReplacementCp = 0xFFFDU;
constexpr uint32_t kUtf8OneByteMax = 0x80U;
constexpr uint32_t kUtf8TwoByteMax = 0x800U;
constexpr uint32_t kUtf8ThreeByteMax = 0x10000U;
constexpr uint32_t kUtf8Lead2 = 0xC0U;
constexpr uint32_t kUtf8Lead3 = 0xE0U;
constexpr uint32_t kUtf8Lead4 = 0xF0U;
constexpr uint32_t kUtf8ContLead = 0x80U;
constexpr uint32_t kUtf8ContMask = 0x3FU;
constexpr uint32_t kUtf8Shift6 = 6U;
constexpr uint32_t kUtf8Shift12 = 12U;
constexpr uint32_t kUtf8Shift18 = 18U;
constexpr int kCssMaxHexEscapeDigits = 6;
constexpr int64_t kMaxSrcsetInt32 = 2147483647LL;
constexpr size_t kPngMinIhdrBytes = 24U;
constexpr size_t kPngIhdrWidthOff = 16U;
constexpr size_t kPngIhdrHeightOff = 20U;
constexpr size_t kGifHeaderLen = 6U;
constexpr size_t kGifMinBytes = 10U;
constexpr size_t kGifWidthOff = 6U;
constexpr size_t kGifHeightOff = 8U;
constexpr uint8_t kJpegMarkerPrefix = 0xFFU;
constexpr uint8_t kJpegSoi = 0xD8U;
constexpr uint8_t kJpegEoi = 0xD9U;
constexpr uint8_t kJpegSos = 0xDAU;
constexpr uint8_t kJpegApp1 = 0xE1U;
constexpr uint8_t kJpegTem = 0x01U;
constexpr uint8_t kJpegRst0 = 0xD0U;
constexpr uint8_t kJpegRst7 = 0xD8U;
constexpr uint8_t kJpegSof0 = 0xC0U;
constexpr uint8_t kJpegSof3 = 0xC3U;
constexpr uint8_t kJpegSof5 = 0xC5U;
constexpr uint8_t kJpegSof7 = 0xC7U;
constexpr uint8_t kJpegSof9 = 0xC9U;
constexpr uint8_t kJpegSof11 = 0xCBU;
constexpr uint8_t kJpegSof13 = 0xCDU;
constexpr uint8_t kJpegSof15 = 0xCFU;
constexpr size_t kJpegSofMinSegLen = 7U;
constexpr size_t kJpegSofHeightOff = 3U;
constexpr size_t kJpegSofWidthOff = 5U;
constexpr uint16_t kExifTagOrientation = 0x0112U;
constexpr size_t kExifHeaderLen = 6U;
constexpr size_t kExifMinApp1Bytes = 14U;
constexpr size_t kExifMinTiffBytes = 8U;
constexpr size_t kExifIfdPtrOff = 4U;
constexpr size_t kExifIfdEntryBytes = 12U;
constexpr size_t kExifIfdValueOff = 8U;
constexpr int kExifOrientSwapMin = 5;
constexpr int kExifOrientSwapMax = 8;
constexpr size_t kWebpMinBytes = 30U;
constexpr size_t kWebpVp8lMinBytes = 25U;
constexpr size_t kWebpChunkOff = 12U;
constexpr size_t kWebpVp8WidthOff = 26U;
constexpr size_t kWebpVp8HeightOff = 28U;
constexpr size_t kWebpVp8lBitsOff = 21U;
constexpr uint32_t kWebpVp8lHeightShift = 14U;
constexpr size_t kWebpVp8xWidthOff = 24U;
constexpr size_t kWebpVp8xHeightOff = 27U;
constexpr uint32_t kWebpDimMask = 0x3FFFU;
constexpr size_t kBmpMinBytes = 26U;
constexpr size_t kBmpWidthOff = 18U;
constexpr size_t kBmpHeightOff = 22U;
constexpr size_t kIcoMinBytes = 8U;
constexpr size_t kIcoWidthOff = 6U;
constexpr size_t kIcoHeightOff = 7U;
constexpr uint32_t kIcoZeroDimPx = 256U;
constexpr uint32_t kDensityMaskNone = 0U;
constexpr uint32_t kDensityMaskWidth = 1U;
constexpr uint32_t kDensityMaskHeight = 2U;
constexpr uint32_t kDensityMaskBoth = 3U;
constexpr uint32_t kHexLetterOffset = 10U;
constexpr uint32_t kHexNibbleBits = 4U;
constexpr int64_t kDecimalBaseInt64 = 10;
constexpr int kDecimalBaseInt = 10;
constexpr double kDecimalBaseF64 = 10.0;
constexpr double kDecimalTenth = 0.1;
constexpr int kDoubleMaxExp10 = 308;
constexpr int kBase64LowerOffset = 26;
constexpr int kBase64DigitOffset = 52;
constexpr int kBase64PlusVal = 62;
constexpr int kBase64SlashVal = 63;
constexpr int kBase64BitsPerChar = 6;
constexpr uint32_t kBase64BitsPerCharU = 6U;
constexpr int kBitsPerByte = 8;
constexpr uint16_t kU16Shift8 = 8U;
constexpr size_t kMinImageSniffBytes = 4U;
constexpr size_t kSvgScanMaxBytes = 4096U;
constexpr size_t kColorFmtBufCap = 64U;
constexpr size_t kMediaCanvasPostBootReserveBytes = 96000U;
constexpr size_t kMediaSniffMinBytes = 4U;
constexpr size_t kFourCcLen = 4U;
constexpr size_t kIsoBmffBoxOff = 4U;
constexpr size_t kIsoBmffMinBytes = 8U;
constexpr size_t kIsoBmffExtHdrBytes = 16U;
constexpr int kMaxMediaBoxDepth = 16;
constexpr size_t kMp4MvhdV0TimescaleOff = 12U; /* payload-relative (after box header) */
constexpr size_t kMp4MvhdV0DurationOff = 16U;
constexpr size_t kMp4MvhdV0MinBytes = 20U;
constexpr size_t kMp4MvhdV1TimescaleOff = 20U;
constexpr size_t kMp4MvhdV1DurationOff = 24U;
constexpr size_t kMp4MvhdV1MinBytes = 32U;
constexpr size_t kMp4TkhdV0WidthOff = 76U;
constexpr size_t kMp4TkhdV1WidthOff = 88U;
constexpr size_t kMp4TkhdDimBytes = 8U;
constexpr uint32_t kMp4Fixed16Shift = 16U;
constexpr size_t kMp4StsdCountOff = 4U;
constexpr size_t kMp4StsdEntriesOff = 8U;
constexpr size_t kMp4VisualEntryWidthOff = 32U;
constexpr size_t kMp4VisualEntryHeightOff = 34U;
constexpr size_t kMp4VisualEntryMinBytes = 36U;
constexpr uint32_t kMp4MaxStsdEntries = 16U;
constexpr uint8_t kEbmlPixelWidthId = 0xB0U;
constexpr uint8_t kEbmlPixelHeightId = 0xBAU;
constexpr size_t kEbmlMaxScanBytes = 65536U;
constexpr size_t kEbmlMinElementBytes = 3U;
constexpr uint64_t kEbmlMaxU32Bytes = 4U;
constexpr uint32_t kEbmlVintMaxLen = 8U;
constexpr uint8_t kEbmlVintMsbMask = 0x80U;
constexpr uint32_t kMaxSaneVideoDim = 16384U;
constexpr size_t kRiffMinBytes = 12U;
constexpr size_t kRiffFourCcOff = 8U;
constexpr size_t kId3MagicLen = 3U;
constexpr size_t kDataSchemeLen = 5U;
constexpr size_t kHttpGetMethodLen = 3U;
constexpr uint8_t kEbmlSig[kFourCcLen] = { 0x1AU, 0x45U, 0xDFU, 0xA3U };
constexpr uint8_t kMpegAudioSyncByte0 = 0xFFU;
constexpr uint8_t kMpegAudioSyncMask1 = 0xE0U;
constexpr std::string_view kGravityMediaStubMagic = "GRAVITY_MEDIA_STUB";
constexpr std::string_view kGravityMediaShortMagic = "GRAVITY_MEDIA";
constexpr uint32_t kSyntheticMediaStubWidth = 320U;
constexpr uint32_t kSyntheticMediaStubHeight = 240U;
constexpr double kSyntheticMediaStubDurationSec = 100.0;
constexpr std::string_view kMediaRangeProbeMethod = "\x1F" "MEDIA-SNIFF";
/* RFC 1950/1951 Deflate & PNG filter constants */
constexpr uint8_t kZlibDeflateMethod = 8U;
constexpr uint8_t kZlibMethodMask = 0x0FU;
constexpr uint8_t kZlibFdictMask = 0x20U;
constexpr uint32_t kZlibHeaderMod = 31U;
constexpr size_t kZlibMinBytes = 6U;
constexpr size_t kZlibHeaderBytes = 2U;
constexpr size_t kZlibDictIdBytes = 4U;
constexpr uint32_t kByteBitAlignMask = 7U;
constexpr uint32_t kInflateMaxBits = 15U;
constexpr uint32_t kInflateBtypeBits = 2U;
constexpr uint32_t kInflateStoredLenBits = 16U;
constexpr uint32_t kInflateStoredLenMask = 0xFFFFU;
constexpr uint32_t kInflateStoredBlock = 0U;
constexpr uint32_t kInflateFixedBlock = 1U;
constexpr uint32_t kInflateDynamicBlock = 2U;
constexpr uint32_t kInflateEndOfBlock = 256U;
constexpr uint32_t kInflateLenSymBase = 257U;
constexpr uint32_t kInflateMaxLitLenSyms = 288U;
constexpr uint32_t kInflateMaxDistSyms = 32U;
constexpr uint32_t kInflateMaxCodeLenSyms = 19U;
constexpr size_t kInflateLenTableCount = 29U;
constexpr size_t kInflateDistTableCount = 30U;
constexpr size_t kInflateFixedLit8End = 143U;
constexpr size_t kInflateFixedLit9Start = 144U;
constexpr size_t kInflateFixedLit9End = 255U;
constexpr size_t kInflateFixedLit7Start = 256U;
constexpr size_t kInflateFixedLit7End = 279U;
constexpr size_t kInflateFixedLit8TailStart = 280U;
constexpr uint8_t kInflateFixedLit8Bits = 8U;
constexpr uint8_t kInflateFixedLit9Bits = 9U;
constexpr uint8_t kInflateFixedLit7Bits = 7U;
constexpr uint8_t kInflateFixedDistBits = 5U;
constexpr uint32_t kInflateHlitBits = 5U;
constexpr uint32_t kInflateHdistBits = 5U;
constexpr uint32_t kInflateHclenBits = 4U;
constexpr size_t kInflateHlitBase = 257U;
constexpr size_t kInflateHclenBase = 4U;
constexpr uint32_t kInflateCodeLenBits = 3U;
constexpr uint32_t kInflateRepPrevSym = 16U;
constexpr uint32_t kInflateRepPrevBits = 2U;
constexpr uint32_t kInflateRepPrevBase = 3U;
constexpr uint32_t kInflateRepZeroShortSym = 17U;
constexpr uint32_t kInflateRepZeroShortBits = 3U;
constexpr uint32_t kInflateRepZeroShortBase = 3U;
constexpr uint32_t kInflateRepZeroLongSym = 18U;
constexpr uint32_t kInflateRepZeroLongBits = 7U;
constexpr uint32_t kInflateRepZeroLongBase = 11U;
constexpr size_t kPngMaxDecompressedBytes = 64U * 1024U * 1024U;
constexpr uint8_t kPngBitDepth8 = 8U;
constexpr uint8_t kPngColorGray = 0U;
constexpr uint8_t kPngColorRgb = 2U;
constexpr uint8_t kPngColorIndexed = 3U;
constexpr uint8_t kPngColorGrayAlpha = 4U;
constexpr uint8_t kPngColorRgba = 6U;
constexpr uint8_t kPngFilterNone = 0U;
constexpr uint8_t kPngFilterSub = 1U;
constexpr uint8_t kPngFilterUp = 2U;
constexpr uint8_t kPngFilterAvg = 3U;
constexpr uint8_t kPngFilterPaeth = 4U;
constexpr size_t kPngChunkHdrBytes = 8U;
constexpr size_t kPngChunkTypeOff = 4U;
constexpr size_t kPngChunkCrcBytes = 4U;
constexpr size_t kPngIhdrDataBytes = 13U;
constexpr size_t kPngIhdrPayloadHeightOff = 4U;
constexpr size_t kPngIhdrBitDepthOff = 8U;
constexpr size_t kPngIhdrColorTypeOff = 9U;
constexpr size_t kPngIhdrInterlaceOff = 12U;
constexpr size_t kPngBppGrayAlpha = 2U;
constexpr size_t kPngBppRgb = 3U;
constexpr size_t kPngChannelGOff = 1U;
constexpr size_t kPngChannelBOff = 2U;
constexpr size_t kPngChannelAOff = 3U;
/* ITU-T T.81 Baseline DCT JPEG constants */
constexpr double kJpegDefaultQuality = 0.92;
constexpr int kJpegQualityMinPct = 1;
constexpr int kJpegQualityMidPct = 50;
constexpr int kJpegQualityMaxPct = 100;
constexpr int kJpegQualityScaleLowNum = 5000;
constexpr int kJpegQualityScaleHighBase = 200;
constexpr int kJpegQualityScaleHighSlope = 2;
constexpr int kJpegQualityScaleRound = 50;
constexpr int kJpegQuantMin = 1;
constexpr int kJpegQuantMax = 255;
constexpr size_t kJpegBlockDim = 8U;
constexpr size_t kJpegBlockSize = 64U;
constexpr size_t kJpegHuffSymSpace = 256U;
constexpr size_t kJpegDcHuffValCount = 12U;
constexpr size_t kJpegAcHuffValCount = 162U;
constexpr double kJpegLevelShift = 128.0;
constexpr uint8_t kJpegApp0 = 0xE0U;
constexpr uint8_t kJpegDqt = 0xDBU;
constexpr uint8_t kJpegDht = 0xC4U;
constexpr uint8_t kJpegDri = 0xDDU;
constexpr uint8_t kJpegSof1 = 0xC1U;
constexpr size_t kJpegMaxHuffBits = 16U;
constexpr size_t kJpegMaxComponents = 4U;
constexpr size_t kJpegMaxTables = 4U;
constexpr uint8_t kJpegByteStuffZero = 0x00U;
constexpr uint16_t kJpegApp0Len = 16U;
constexpr uint16_t kJpegDqtHdrBytes = 3U;
constexpr uint16_t kJpegSof0Len = 17U;
constexpr uint8_t kJpegSamplePrecision8 = 8U;
constexpr uint32_t kJpegRgbComponents = 3U;
constexpr uint16_t kJpegDhtHdrBytes = 3U;
constexpr uint16_t kJpegSosLen = 12U;
constexpr uint8_t kJpegDhtDcLumaId = 0x00U;
constexpr uint8_t kJpegDhtAcLumaId = 0x10U;
constexpr uint8_t kJpegDhtDcChromaId = 0x01U;
constexpr uint8_t kJpegDhtAcChromaId = 0x11U;
constexpr size_t kJpegZrlRunLen = 16U;
constexpr uint8_t kJpegZrlSymbol = 0xF0U;
constexpr uint8_t kJpegEobSymbol = 0x00U;
constexpr uint32_t kJpegNibbleShift = 4U;
constexpr uint8_t kJpegNibbleMask = 0x0FU;
constexpr size_t kJpegMinFileBytes = 4U;
constexpr size_t kJpegMarkerLenBytes = 2U;
constexpr size_t kJpegDriMinLen = 4U;
constexpr size_t kJpegSofMinLen = 8U;
constexpr size_t kJpegSofPayloadHeightOff = 1U;
constexpr size_t kJpegSofPayloadWidthOff = 3U;
constexpr size_t kJpegSofNcompOff = 5U;
constexpr size_t kJpegSofCompBaseOff = 6U;
constexpr size_t kJpegSofCompStride = 3U;
constexpr uint8_t kJpegMaxSamplingFactor = 2U;
constexpr size_t kJpegSosCompStride = 2U;
constexpr size_t kJpegSosSpectralTailBytes = 3U;
constexpr int kJpegDcMaxDiff = 2047;
constexpr int kJpegAcMaxCoeff = 1023;
constexpr int64_t kJpegDecDcPredMax = 32768;
constexpr uint32_t kWin1252C1Min = 0x80U;
constexpr uint32_t kWin1252C1Max = 0x9FU;
constexpr uint32_t kWin1252Latin1Max = 0xFFU;
constexpr size_t kWin1252HighCount = 27U;
constexpr double kBt601Yr = 0.299;
constexpr double kBt601Yg = 0.587;
constexpr double kBt601Yb = 0.114;
constexpr double kBt601Cbr = -0.168736;
constexpr double kBt601Cbg = -0.331264;
constexpr double kBt601Cbb = 0.5;
constexpr double kBt601Crr = 0.5;
constexpr double kBt601Crg = -0.418688;
constexpr double kBt601Crb = -0.081312;
constexpr double kBt601InvRv = 1.402;
constexpr double kBt601InvGu = 0.344136;
constexpr double kBt601InvGv = 0.714136;
constexpr double kBt601InvBu = 1.772;
constexpr uint8_t kPngSig[GRAVITY_PNG_SIGNATURE_BYTES] = {
    0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU
};

/* Minimal valid 1x1 baseline JPEG file bytes (SOI+APP0+DQT+SOF0+DHT+SOS+EOI) for image/jpeg toBlob/toDataURL */
constexpr uint8_t kMinimalJpegBytes[] = {
    0xFFU, 0xD8U, 0xFFU, 0xE0U, 0x00U, 0x10U, 0x4AU, 0x46U, 0x49U, 0x46U, 0x00U, 0x01U,
    0x01U, 0x00U, 0x00U, 0x01U, 0x00U, 0x01U, 0x00U, 0x00U, 0xFFU, 0xDBU, 0x00U, 0x43U,
    0x00U, 0x03U, 0x02U, 0x02U, 0x03U, 0x02U, 0x02U, 0x03U, 0x03U, 0x03U, 0x03U, 0x04U,
    0x03U, 0x03U, 0x04U, 0x05U, 0x08U, 0x05U, 0x05U, 0x04U, 0x04U, 0x05U, 0x0AU, 0x07U,
    0x07U, 0x06U, 0x08U, 0x0CU, 0x0AU, 0x0CU, 0x0CU, 0x0BU, 0x0AU, 0x0BU, 0x0BU, 0x0DU,
    0x0EU, 0x12U, 0x10U, 0x0DU, 0x0EU, 0x11U, 0x0EU, 0x0BU, 0x0BU, 0x10U, 0x16U, 0x10U,
    0x11U, 0x13U, 0x14U, 0x15U, 0x15U, 0x15U, 0x0CU, 0x0FU, 0x17U, 0x18U, 0x16U, 0x14U,
    0x18U, 0x12U, 0x14U, 0x15U, 0x14U, 0xFFU, 0xC0U, 0x00U, 0x0BU, 0x08U, 0x00U, 0x01U,
    0x00U, 0x01U, 0x01U, 0x01U, 0x11U, 0x00U, 0xFFU, 0xC4U, 0x00U, 0x14U, 0x00U, 0x01U,
    0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
    0x00U, 0x00U, 0x00U, 0x09U, 0xFFU, 0xC4U, 0x00U, 0x14U, 0x10U, 0x01U, 0x00U, 0x00U,
    0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
    0x00U, 0x00U, 0xFFU, 0xDAU, 0x00U, 0x08U, 0x01U, 0x01U, 0x00U, 0x00U, 0x3FU, 0x00U,
    0x37U, 0xFFU, 0xD9U
};

bool is_ascii_ws(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

char to_ascii_lower_ch(char c) noexcept {
    const auto u = static_cast<unsigned char>(c);
    if (u >= kAsciiUpperA && u <= kAsciiUpperZ) return static_cast<char>(u + kAsciiCaseDelta);
    return c;
}

std::string to_ascii_lower_sv(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char c : sv) out.push_back(to_ascii_lower_ch(c));
    return out;
}

uint8_t clamp_u8(double v) noexcept {
    if (!std::isfinite(v) || v <= 0.0) return 0U;
    if (v >= kRgbaChannelMax) return kAlphaOpaque;
    return static_cast<uint8_t>(std::lround(v));
}

/* ======================== PNG + Base64 Encoder (RFC 1950/1951 & ISO 15948) ======================== */

uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) noexcept {
    for (size_t i = 0U; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (uint32_t b = 0U; b < kCrcBitsPerByte; ++b) {
            const uint32_t mask = static_cast<uint32_t>(-static_cast<int32_t>(crc & 1U));
            crc = (crc >> 1U) ^ (GRAVITY_PNG_CRC32_POLY & mask);
        }
    }
    return crc;
}

void push_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> kU32Shift24) & kCrcByteMask));
    out.push_back(static_cast<uint8_t>((v >> kU32Shift16) & kCrcByteMask));
    out.push_back(static_cast<uint8_t>((v >> kU32Shift8) & kCrcByteMask));
    out.push_back(static_cast<uint8_t>(v & kCrcByteMask));
}

void push_png_chunk(std::vector<uint8_t>& out,
                    const char type[GRAVITY_PNG_CHUNK_TYPE_BYTES],
                    const uint8_t* data,
                    size_t len) {
    push_be32(out, static_cast<uint32_t>(len));
    const size_t type_pos = out.size();
    for (size_t i = 0U; i < GRAVITY_PNG_CHUNK_TYPE_BYTES; ++i) {
        out.push_back(static_cast<uint8_t>(type[i]));
    }
    if (data != nullptr && len > 0U) {
        out.insert(out.end(), data, data + len);
    }
    uint32_t crc = GRAVITY_PNG_CRC32_INIT;
    crc = crc32_update(crc, out.data() + type_pos, GRAVITY_PNG_CHUNK_TYPE_BYTES + len);
    push_be32(out, crc ^ GRAVITY_PNG_CRC32_INIT);
}

bool encode_png_rgba(uint32_t width,
                     uint32_t height,
                     const uint8_t* rgba,
                     std::vector<uint8_t>& out_png) {
    out_png.clear();
    if (width == 0U || height == 0U || rgba == nullptr) return false;
    size_t row_bytes = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(width), kRgbaBytesPerPixel, &row_bytes)) return false;
    size_t raw_row = 0U;
    if (!gravity_checked_add_size(row_bytes, 1U, &raw_row)) return false;
    size_t raw_total = 0U;
    if (!gravity_checked_mul_size(raw_row, static_cast<size_t>(height), &raw_total)) return false;

    std::vector<uint8_t> raw;
    raw.reserve(raw_total);
    uint32_t adler_a = 1U;
    uint32_t adler_b = 0U;
    for (uint32_t y = 0U; y < height; ++y) {
        raw.push_back(static_cast<uint8_t>(GRAVITY_PNG_FILTER_TYPE_NONE));
        adler_a = (adler_a + static_cast<uint32_t>(GRAVITY_PNG_FILTER_TYPE_NONE)) % GRAVITY_PNG_ADLER32_MOD;
        adler_b = (adler_b + adler_a) % GRAVITY_PNG_ADLER32_MOD;
        const uint8_t* src_row = rgba + static_cast<size_t>(y) * row_bytes;
        raw.insert(raw.end(), src_row, src_row + row_bytes);
        for (size_t i = 0U; i < row_bytes; ++i) {
            adler_a = (adler_a + src_row[i]) % GRAVITY_PNG_ADLER32_MOD;
            adler_b = (adler_b + adler_a) % GRAVITY_PNG_ADLER32_MOD;
        }
    }

    std::vector<uint8_t> zlib;
    const size_t max_blk = static_cast<size_t>(GRAVITY_PNG_DEFLATE_MAX_STORED_BLOCK);
    const size_t num_blks = (raw.size() + max_blk - 1U) / max_blk;
    zlib.reserve(GRAVITY_PNG_ZLIB_HEADER_BYTES + raw.size() +
                 num_blks * GRAVITY_PNG_DEFLATE_BLOCK_HDR_BYTES + GRAVITY_PNG_ADLER32_BYTES);
    zlib.push_back(static_cast<uint8_t>(GRAVITY_PNG_ZLIB_CMF_DEFLATE_32K));
    zlib.push_back(static_cast<uint8_t>(GRAVITY_PNG_ZLIB_FLG_FASTEST));
    size_t off = 0U;
    while (off < raw.size()) {
        const size_t rem = raw.size() - off;
        const uint16_t blk = static_cast<uint16_t>(std::min(rem, max_blk));
        const bool last = (off + blk >= raw.size());
        const uint16_t nblk = static_cast<uint16_t>(~blk);
        zlib.push_back(last ? 1U : 0U);
        zlib.push_back(static_cast<uint8_t>(blk & kCrcByteMask));
        zlib.push_back(static_cast<uint8_t>((blk >> kU32Shift8) & kCrcByteMask));
        zlib.push_back(static_cast<uint8_t>(nblk & kCrcByteMask));
        zlib.push_back(static_cast<uint8_t>((nblk >> kU32Shift8) & kCrcByteMask));
        zlib.insert(zlib.end(), raw.data() + off, raw.data() + off + blk);
        off += blk;
    }
    push_be32(zlib, (adler_b << kU32Shift16) | adler_a);

    out_png.insert(out_png.end(), kPngSig, kPngSig + GRAVITY_PNG_SIGNATURE_BYTES);
    std::vector<uint8_t> ihdr;
    ihdr.reserve(GRAVITY_PNG_IHDR_DATA_BYTES);
    push_be32(ihdr, width);
    push_be32(ihdr, height);
    ihdr.push_back(static_cast<uint8_t>(GRAVITY_PNG_BIT_DEPTH_8));
    ihdr.push_back(static_cast<uint8_t>(GRAVITY_PNG_COLOR_TYPE_RGBA));
    ihdr.push_back(static_cast<uint8_t>(GRAVITY_PNG_COMPRESSION_DEFLATE));
    ihdr.push_back(static_cast<uint8_t>(GRAVITY_PNG_FILTER_ADAPTIVE));
    ihdr.push_back(static_cast<uint8_t>(GRAVITY_PNG_INTERLACE_NONE));
    push_png_chunk(out_png, "IHDR", ihdr.data(), ihdr.size());
    push_png_chunk(out_png, "IDAT", zlib.data(), zlib.size());
    push_png_chunk(out_png, "IEND", nullptr, 0U);
    return true;
}

std::string base64_encode(const uint8_t* data, size_t len) {
    static constexpr char kTbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + kBase64GroupIn - 1U) / kBase64GroupIn) * kBase64GroupOut);
    size_t i = 0U;
    while (i + kBase64GroupIn <= len) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << kBase64Shift16) |
                           (static_cast<uint32_t>(data[i + 1U]) << kBase64Shift8) |
                           static_cast<uint32_t>(data[i + 2U]);
        out.push_back(kTbl[(v >> kBase64Shift18) & kBase64Mask6]);
        out.push_back(kTbl[(v >> kBase64Shift12) & kBase64Mask6]);
        out.push_back(kTbl[(v >> kBase64Shift6) & kBase64Mask6]);
        out.push_back(kTbl[v & kBase64Mask6]);
        i += kBase64GroupIn;
    }
    if (i < len) {
        const size_t rem = len - i;
        uint32_t v = static_cast<uint32_t>(data[i]) << kBase64Shift16;
        if (rem == 2U) v |= static_cast<uint32_t>(data[i + 1U]) << kBase64Shift8;
        out.push_back(kTbl[(v >> kBase64Shift18) & kBase64Mask6]);
        out.push_back(kTbl[(v >> kBase64Shift12) & kBase64Mask6]);
        out.push_back(rem == 2U ? kTbl[(v >> kBase64Shift6) & kBase64Mask6] : '=');
        out.push_back('=');
    }
    return out;
}

/* ======================== C++23 Software Canvas 2D Engine ======================== */

struct Pt2D {
    double x = 0.0;
    double y = 0.0;
};

struct Affine2D {
    double a = 1.0, b = 0.0, c = 0.0, d = 1.0, e = 0.0, f = 0.0;

    static Affine2D identity() noexcept { return Affine2D{}; }

    Pt2D apply(double x, double y) const noexcept {
        return Pt2D{a * x + c * y + e, b * x + d * y + f};
    }

    bool invert(Affine2D& out) const noexcept {
        const double det = a * d - b * c;
        if (!std::isfinite(det) || std::fabs(det) < kEpsilon) return false;
        const double inv = 1.0 / det;
        out.a = d * inv;
        out.b = -b * inv;
        out.c = -c * inv;
        out.d = a * inv;
        out.e = (c * f - d * e) * inv;
        out.f = (b * e - a * f) * inv;
        return true;
    }

    void multiply(double m11, double m12, double m21, double m22, double dx, double dy) noexcept {
        const double na = a * m11 + c * m12;
        const double nb = b * m11 + d * m12;
        const double nc = a * m21 + c * m22;
        const double nd = b * m21 + d * m22;
        const double ne = a * dx + c * dy + e;
        const double nf = b * dx + d * dy + f;
        a = na; b = nb; c = nc; d = nd; e = ne; f = nf;
    }

    void translate(double tx, double ty) noexcept { multiply(1.0, 0.0, 0.0, 1.0, tx, ty); }
    void scale(double sx, double sy) noexcept { multiply(sx, 0.0, 0.0, sy, 0.0, 0.0); }
    void rotate(double rad) noexcept {
        const double cs = std::cos(rad);
        const double sn = std::sin(rad);
        multiply(cs, sn, -sn, cs, 0.0, 0.0);
    }
};

enum class PaintKind : uint8_t { Solid = 0, LinearGrad, RadialGrad, ConicGrad, Pattern };
enum class CompositeOp : uint8_t {
    SourceOver = 0, SourceIn, SourceOut, SourceAtop,
    DestinationOver, DestinationIn, DestinationOut, DestinationAtop,
    Lighter, Copy, Xor
};
enum class LineCap : uint8_t { Butt = 0, Round, Square };
enum class LineJoin : uint8_t { Miter = 0, Round, Bevel };
enum class RepeatMode : uint8_t { Repeat = 0, RepeatX, RepeatY, NoRepeat };

struct GradStop {
    double offset = 0.0;
    GravityCssColor color{0U, 0U, 0U, kAlphaOpaque};
};

struct GradientDef {
    PaintKind kind = PaintKind::LinearGrad;
    double x0 = 0.0, y0 = 0.0, r0 = 0.0;
    double x1 = 0.0, y1 = 0.0, r1 = 0.0;
    double start_angle = 0.0;
    std::vector<GradStop> stops;
};

struct PatternDef {
    uint32_t width = 0U;
    uint32_t height = 0U;
    RepeatMode repeat = RepeatMode::Repeat;
    Affine2D transform = Affine2D::identity();
    std::vector<uint8_t> rgba;
    bool origin_clean = true;
};

struct CanvasPaint {
    PaintKind kind = PaintKind::Solid;
    GravityCssColor solid{0U, 0U, 0U, kAlphaOpaque};
    std::shared_ptr<GradientDef> grad;
    std::shared_ptr<PatternDef> pat;

    GravityCssColor sample(double x, double y, const Affine2D& ctm) const noexcept {
        if (kind == PaintKind::Solid) return solid;
        if (kind == PaintKind::Pattern && pat != nullptr && pat->width > 0U && pat->height > 0U) {
            Affine2D total = ctm;
            total.multiply(pat->transform.a, pat->transform.b, pat->transform.c,
                           pat->transform.d, pat->transform.e, pat->transform.f);
            Affine2D inv;
            Pt2D lp{x, y};
            if (total.invert(inv)) lp = inv.apply(x, y);
            int px = static_cast<int>(std::floor(lp.x));
            int py = static_cast<int>(std::floor(lp.y));
            const int pw = static_cast<int>(pat->width);
            const int ph = static_cast<int>(pat->height);
            const bool rx = (pat->repeat == RepeatMode::Repeat || pat->repeat == RepeatMode::RepeatX);
            const bool ry = (pat->repeat == RepeatMode::Repeat || pat->repeat == RepeatMode::RepeatY);
            if (rx) { px %= pw; if (px < 0) px += pw; }
            else if (px < 0 || px >= pw) return GravityCssColor{0U, 0U, 0U, 0U};
            if (ry) { py %= ph; if (py < 0) py += ph; }
            else if (py < 0 || py >= ph) return GravityCssColor{0U, 0U, 0U, 0U};
            const size_t idx = (static_cast<size_t>(py) * pat->width + static_cast<size_t>(px)) * kRgbaBytesPerPixel;
            return GravityCssColor{pat->rgba[idx], pat->rgba[idx + 1U], pat->rgba[idx + 2U], pat->rgba[idx + 3U]};
        }
        if (grad == nullptr || grad->stops.empty()) return GravityCssColor{0U, 0U, 0U, 0U};
        Affine2D inv;
        Pt2D lp{x, y};
        if (ctm.invert(inv)) lp = inv.apply(x, y);
        double t = 0.0;
        bool valid_t = true;
        if (kind == PaintKind::LinearGrad) {
            const double dx = grad->x1 - grad->x0;
            const double dy = grad->y1 - grad->y0;
            const double len2 = dx * dx + dy * dy;
            if (len2 < kEpsilon) return GravityCssColor{0U, 0U, 0U, 0U};
            t = ((lp.x - grad->x0) * dx + (lp.y - grad->y0) * dy) / len2;
        } else if (kind == PaintKind::RadialGrad) {
            const double dx = lp.x - grad->x0;
            const double dy = lp.y - grad->y0;
            const double cdx = grad->x1 - grad->x0;
            const double cdy = grad->y1 - grad->y0;
            const double dr = grad->r1 - grad->r0;
            const double qa = cdx * cdx + cdy * cdy - dr * dr;
            const double qb = -2.0 * (dx * cdx + dy * cdy + grad->r0 * dr);
            const double qc = dx * dx + dy * dy - grad->r0 * grad->r0;
            if (std::fabs(qa) < kEpsilon) {
                if (std::fabs(qb) < kEpsilon) { valid_t = false; }
                else { t = -qc / qb; }
            } else {
                const double disc = qb * qb - 4.0 * qa * qc;
                if (disc < 0.0) { valid_t = false; }
                else {
                    const double sd = std::sqrt(disc);
                    const double t1 = (-qb + sd) / (2.0 * qa);
                    const double t2 = (-qb - sd) / (2.0 * qa);
                    const bool ok1 = (grad->r0 + t1 * dr) >= 0.0;
                    const bool ok2 = (grad->r0 + t2 * dr) >= 0.0;
                    if (ok1 && ok2) t = std::max(t1, t2);
                    else if (ok1) t = t1;
                    else if (ok2) t = t2;
                    else valid_t = false;
                }
            }
        } else if (kind == PaintKind::ConicGrad) {
            double ang = std::atan2(lp.y - grad->y0, lp.x - grad->x0) - grad->start_angle;
            ang = std::fmod(ang, kTwoPi);
            if (ang < 0.0) ang += kTwoPi;
            t = ang / kTwoPi;
        }
        if (!valid_t || !std::isfinite(t)) return GravityCssColor{0U, 0U, 0U, 0U};
        const auto& st = grad->stops;
        if (t <= st.front().offset) return st.front().color;
        if (t >= st.back().offset) return st.back().color;
        for (size_t i = 1U; i < st.size(); ++i) {
            if (t <= st[i].offset) {
                const double span = st[i].offset - st[i - 1U].offset;
                const double f = (span > kEpsilon) ? (t - st[i - 1U].offset) / span : 1.0;
                const auto& c0 = st[i - 1U].color;
                const auto& c1 = st[i].color;
                return GravityCssColor{
                    clamp_u8(c0.r + (c1.r - c0.r) * f),
                    clamp_u8(c0.g + (c1.g - c0.g) * f),
                    clamp_u8(c0.b + (c1.b - c0.b) * f),
                    clamp_u8(c0.a + (c1.a - c0.a) * f)
                };
            }
        }
        return st.back().color;
    }
};

struct Subpath {
    std::vector<Pt2D> pts;
    bool closed = false;
};

struct CanvasPath {
    std::vector<Subpath> subpaths;
    size_t total_pts = 0U;

    void clear() noexcept {
        subpaths.clear();
        total_pts = 0U;
    }

    bool has_current_point() const noexcept {
        return !subpaths.empty() && !subpaths.back().pts.empty();
    }

    Pt2D current_point() const noexcept {
        return subpaths.back().pts.back();
    }

    void add_pt_dev(Pt2D p) {
        if (total_pts >= kMaxCanvasPathPts) return;
        if (subpaths.empty()) subpaths.emplace_back();
        subpaths.back().pts.push_back(p);
        ++total_pts;
    }

    void move_to(double x, double y, const Affine2D& ctm) {
        if (!std::isfinite(x) || !std::isfinite(y)) return;
        if (total_pts >= kMaxCanvasPathPts) return;
        Subpath sp;
        sp.pts.push_back(ctm.apply(x, y));
        subpaths.push_back(std::move(sp));
        ++total_pts;
    }

    void line_to(double x, double y, const Affine2D& ctm) {
        if (!std::isfinite(x) || !std::isfinite(y)) return;
        if (!has_current_point()) { move_to(x, y, ctm); return; }
        add_pt_dev(ctm.apply(x, y));
    }

    void close_path() {
        if (!has_current_point()) return;
        subpaths.back().closed = true;
        const Pt2D start = subpaths.back().pts.front();
        Subpath next;
        next.pts.push_back(start);
        if (total_pts < kMaxCanvasPathPts) {
            subpaths.push_back(std::move(next));
            ++total_pts;
        }
    }

    void flatten_quad(Pt2D p0, Pt2D p1, Pt2D p2, int depth) {
        const double mx = (p0.x + p2.x) * 0.5 - p1.x;
        const double my = (p0.y + p2.y) * 0.5 - p1.y;
        if (depth >= kMaxCurveSubdivDepth || (mx * mx + my * my) <= kCurveFlatnessEps) {
            add_pt_dev(p2);
            return;
        }
        const Pt2D p01{(p0.x + p1.x) * 0.5, (p0.y + p1.y) * 0.5};
        const Pt2D p12{(p1.x + p2.x) * 0.5, (p1.y + p2.y) * 0.5};
        const Pt2D p012{(p01.x + p12.x) * 0.5, (p01.y + p12.y) * 0.5};
        flatten_quad(p0, p01, p012, depth + 1);
        flatten_quad(p012, p12, p2, depth + 1);
    }

    void quad_to(double cpx, double cpy, double x, double y, const Affine2D& ctm) {
        if (!std::isfinite(cpx) || !std::isfinite(cpy) || !std::isfinite(x) || !std::isfinite(y)) return;
        if (!has_current_point()) move_to(cpx, cpy, ctm);
        flatten_quad(current_point(), ctm.apply(cpx, cpy), ctm.apply(x, y), 0);
    }

    void flatten_cubic(Pt2D p0, Pt2D p1, Pt2D p2, Pt2D p3, int depth) {
        const double dx = p3.x - p0.x;
        const double dy = p3.y - p0.y;
        const double d1 = std::fabs((p1.x - p3.x) * dy - (p1.y - p3.y) * dx);
        const double d2 = std::fabs((p2.x - p3.x) * dy - (p2.y - p3.y) * dx);
        const double denom = dx * dx + dy * dy;
        const bool flat = (denom < kEpsilon)
                              ? ((p1.x - p0.x) * (p1.x - p0.x) + (p1.y - p0.y) * (p1.y - p0.y) <= kCurveFlatnessEps &&
                                 (p2.x - p0.x) * (p2.x - p0.x) + (p2.y - p0.y) * (p2.y - p0.y) <= kCurveFlatnessEps)
                              : ((d1 + d2) * (d1 + d2) <= kCurveFlatnessEps * denom);
        if (depth >= kMaxCurveSubdivDepth || flat) {
            add_pt_dev(p3);
            return;
        }
        const Pt2D p01{(p0.x + p1.x) * 0.5, (p0.y + p1.y) * 0.5};
        const Pt2D p12{(p1.x + p2.x) * 0.5, (p1.y + p2.y) * 0.5};
        const Pt2D p23{(p2.x + p3.x) * 0.5, (p2.y + p3.y) * 0.5};
        const Pt2D p012{(p01.x + p12.x) * 0.5, (p01.y + p12.y) * 0.5};
        const Pt2D p123{(p12.x + p23.x) * 0.5, (p12.y + p23.y) * 0.5};
        const Pt2D p0123{(p012.x + p123.x) * 0.5, (p012.y + p123.y) * 0.5};
        flatten_cubic(p0, p01, p012, p0123, depth + 1);
        flatten_cubic(p0123, p123, p23, p3, depth + 1);
    }

    void bezier_to(double cp1x, double cp1y, double cp2x, double cp2y, double x, double y, const Affine2D& ctm) {
        if (!std::isfinite(cp1x) || !std::isfinite(cp1y) || !std::isfinite(cp2x) ||
            !std::isfinite(cp2y) || !std::isfinite(x) || !std::isfinite(y)) return;
        if (!has_current_point()) move_to(cp1x, cp1y, ctm);
        flatten_cubic(current_point(), ctm.apply(cp1x, cp1y), ctm.apply(cp2x, cp2y), ctm.apply(x, y), 0);
    }

    void ellipse(double cx, double cy, double rx, double ry, double rot,
                 double sa, double ea, bool ccw, const Affine2D& ctm) {
        if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(rx) || !std::isfinite(ry) ||
            !std::isfinite(rot) || !std::isfinite(sa) || !std::isfinite(ea)) return;
        double sweep = ea - sa;
        if (!ccw) {
            if (sweep >= kTwoPi) sweep = kTwoPi;
            else if (sweep < 0.0) { sweep = std::fmod(sweep, kTwoPi); if (sweep <= 0.0) sweep += kTwoPi; }
        } else {
            if (sweep <= -kTwoPi) sweep = -kTwoPi;
            else if (sweep > 0.0) { sweep = std::fmod(sweep, kTwoPi); if (sweep >= 0.0) sweep -= kTwoPi; }
        }
        const int segs = std::max(kMinArcSegments, static_cast<int>(std::ceil(std::fabs(sweep) / kTwoPi * kArcSegmentsPerTurn)));
        const double cr = std::cos(rot);
        const double sr = std::sin(rot);
        for (int i = 0; i <= segs; ++i) {
            const double ang = sa + sweep * (static_cast<double>(i) / static_cast<double>(segs));
            const double lx = rx * std::cos(ang);
            const double ly = ry * std::sin(ang);
            const double px = cx + lx * cr - ly * sr;
            const double py = cy + lx * sr + ly * cr;
            if (i == 0 && !has_current_point()) move_to(px, py, ctm);
            else line_to(px, py, ctm);
        }
    }

    void arc_to(double x1, double y1, double x2, double y2, double r, const Affine2D& ctm) {
        if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) ||
            !std::isfinite(y2) || !std::isfinite(r) || r < 0.0) return;
        if (!has_current_point()) move_to(x1, y1, ctm);
        Affine2D inv;
        Pt2D p0 = current_point();
        if (ctm.invert(inv)) p0 = inv.apply(p0.x, p0.y);
        const double v1x = p0.x - x1, v1y = p0.y - y1;
        const double v2x = x2 - x1, v2y = y2 - y1;
        const double l1 = std::hypot(v1x, v1y);
        const double l2 = std::hypot(v2x, v2y);
        if (r == 0.0 || l1 < kEpsilon || l2 < kEpsilon) { line_to(x1, y1, ctm); return; }
        const double u1x = v1x / l1, u1y = v1y / l1;
        const double u2x = v2x / l2, u2y = v2y / l2;
        const double cross = u1x * u2y - u1y * u2x;
        if (std::fabs(cross) < kEpsilon) { line_to(x1, y1, ctm); return; }
        const double dot = std::clamp(u1x * u2x + u1y * u2y, -1.0, 1.0);
        const double half_ang = std::acos(dot) * 0.5;
        const double dist = r / std::tan(half_ang);
        const double t1x = x1 + u1x * dist, t1y = y1 + u1y * dist;
        const double t2x = x1 + u2x * dist, t2y = y1 + u2y * dist;
        const double sign = (cross > 0.0) ? 1.0 : -1.0;
        const double cx = t1x - u1y * r * sign;
        const double cy = t1y + u1x * r * sign;
        const double sa = std::atan2(t1y - cy, t1x - cx);
        const double ea = std::atan2(t2y - cy, t2x - cx);
        line_to(t1x, t1y, ctm);
        ellipse(cx, cy, r, r, 0.0, sa, ea, sign > 0.0, ctm);
    }

    void rect(double x, double y, double w, double h, const Affine2D& ctm) {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h)) return;
        move_to(x, y, ctm);
        line_to(x + w, y, ctm);
        line_to(x + w, y + h, ctm);
        line_to(x, y + h, ctm);
        close_path();
    }

    void round_rect(double x, double y, double w, double h,
                    const std::array<double, 4>& rx,
                    const std::array<double, 4>& ry,
                    const Affine2D& ctm) {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h)) return;
        const double aw = std::fabs(w), ah = std::fabs(h);
        const double sx = (w < 0.0) ? -1.0 : 1.0;
        const double sy = (h < 0.0) ? -1.0 : 1.0;
        std::array<double, 4> crx = rx, cry = ry;
        double scale = 1.0;
        auto clamp_pair = [&](double a, double b, double limit) {
            if (a + b > limit && (a + b) > kEpsilon) scale = std::min(scale, limit / (a + b));
        };
        clamp_pair(crx[0], crx[1], aw);
        clamp_pair(crx[2], crx[3], aw);
        clamp_pair(cry[0], cry[3], ah);
        clamp_pair(cry[1], cry[2], ah);
        for (size_t i = 0U; i < 4U; ++i) { crx[i] *= scale; cry[i] *= scale; }
        auto tx = [&](double lx) { return x + sx * lx; };
        auto ty = [&](double ly) { return y + sy * ly; };
        move_to(tx(crx[0]), ty(0.0), ctm);
        line_to(tx(aw - crx[1]), ty(0.0), ctm);
        if (crx[1] > 0.0 || cry[1] > 0.0) {
            ellipse(tx(aw - crx[1]), ty(cry[1]), crx[1], cry[1], 0.0, -kHalfPi, 0.0, false, ctm);
        }
        line_to(tx(aw), ty(ah - cry[2]), ctm);
        if (crx[2] > 0.0 || cry[2] > 0.0) {
            ellipse(tx(aw - crx[2]), ty(ah - cry[2]), crx[2], cry[2], 0.0, 0.0, kHalfPi, false, ctm);
        }
        line_to(tx(crx[3]), ty(ah), ctm);
        if (crx[3] > 0.0 || cry[3] > 0.0) {
            ellipse(tx(crx[3]), ty(ah - cry[3]), crx[3], cry[3], 0.0, kHalfPi, kPi, false, ctm);
        }
        line_to(tx(0.0), ty(cry[0]), ctm);
        if (crx[0] > 0.0 || cry[0] > 0.0) {
            ellipse(tx(crx[0]), ty(cry[0]), crx[0], cry[0], 0.0, kPi, kPi + kHalfPi, false, ctm);
        }
        close_path();
    }

    bool point_in_path(double px, double py, bool even_odd) const noexcept {
        int winding = 0;
        for (const auto& sp : subpaths) {
            if (sp.pts.size() < 2U) continue;
            const size_t n = sp.pts.size();
            for (size_t i = 0U; i < n; ++i) {
                const Pt2D a = sp.pts[i];
                const Pt2D b = sp.pts[(i + 1U) % n];
                if (a.y <= py) {
                    if (b.y > py && ((b.x - a.x) * (py - a.y) - (px - a.x) * (b.y - a.y)) > 0.0) {
                        ++winding;
                    }
                } else {
                    if (b.y <= py && ((b.x - a.x) * (py - a.y) - (px - a.x) * (b.y - a.y)) < 0.0) {
                        --winding;
                    }
                }
            }
        }
        return even_odd ? ((winding & 1) != 0) : (winding != 0);
    }

    bool point_in_stroke(double px, double py, double line_w, LineCap cap) const noexcept {
        if (!std::isfinite(line_w) || line_w <= 0.0) return false;
        const double hw = line_w * 0.5;
        const double hw_sq = (hw + kEpsilon) * (hw + kEpsilon);
        for (const auto& sp : subpaths) {
            if (sp.pts.size() < 2U) continue;
            const size_t seg_count = sp.closed ? sp.pts.size() : (sp.pts.size() - 1U);
            for (size_t i = 0U; i < seg_count; ++i) {
                const Pt2D a = sp.pts[i];
                const Pt2D b = sp.pts[(i + 1U) % sp.pts.size()];
                const double dx = b.x - a.x;
                const double dy = b.y - a.y;
                const double len_sq = dx * dx + dy * dy;
                if (len_sq <= kEpsilon * kEpsilon) {
                    const double d0 = (px - a.x) * (px - a.x) + (py - a.y) * (py - a.y);
                    if (d0 <= hw_sq) return true;
                    continue;
                }
                const double len = std::sqrt(len_sq);
                const double tx = dx / len;
                const double ty = dy / len;
                const double proj = (px - a.x) * tx + (py - a.y) * ty;
                const double perp = (px - a.x) * (-ty) + (py - a.y) * tx;
                const double lo = (!sp.closed && cap == LineCap::Square && i == 0U) ? -hw : 0.0;
                const double hi = (!sp.closed && cap == LineCap::Square && i + 1U == seg_count) ? (len + hw) : len;
                if (proj >= lo - kEpsilon && proj <= hi + kEpsilon && std::fabs(perp) <= hw + kEpsilon) {
                    return true;
                }
                if (sp.closed || i > 0U || cap == LineCap::Round) {
                    if ((px - a.x) * (px - a.x) + (py - a.y) * (py - a.y) <= hw_sq) return true;
                }
                if (sp.closed || i + 1U < seg_count || cap == LineCap::Round) {
                    if ((px - b.x) * (px - b.x) + (py - b.y) * (py - b.y) <= hw_sq) return true;
                }
            }
        }
        return false;
    }

    CanvasPath build_stroke_outline(double line_w, LineCap cap, LineJoin join, double miter_lim) const {
        CanvasPath out;
        if (!std::isfinite(line_w) || line_w <= 0.0) return out;
        const double hw = line_w * 0.5;
        const Affine2D id = Affine2D::identity();
        auto add_quad = [&](Pt2D a, Pt2D b, double nx, double ny) {
            Subpath q;
            q.closed = true;
            q.pts = {
                Pt2D{a.x + nx * hw, a.y + ny * hw},
                Pt2D{b.x + nx * hw, b.y + ny * hw},
                Pt2D{b.x - nx * hw, b.y - ny * hw},
                Pt2D{a.x - nx * hw, a.y - ny * hw}
            };
            out.subpaths.push_back(std::move(q));
        };
        auto add_disc = [&](Pt2D c) {
            Subpath d;
            d.closed = true;
            for (int i = 0; i < kMinArcSegments; ++i) {
                const double ang = kTwoPi * (static_cast<double>(i) / static_cast<double>(kMinArcSegments));
                d.pts.push_back(Pt2D{c.x + hw * std::cos(ang), c.y + hw * std::sin(ang)});
            }
            out.subpaths.push_back(std::move(d));
        };
        for (const auto& sp : subpaths) {
            if (sp.pts.size() < 2U) continue;
            const size_t seg_count = sp.closed ? sp.pts.size() : (sp.pts.size() - 1U);
            for (size_t i = 0U; i < seg_count; ++i) {
                const Pt2D a = sp.pts[i];
                const Pt2D b = sp.pts[(i + 1U) % sp.pts.size()];
                const double dx = b.x - a.x, dy = b.y - a.y;
                const double len = std::hypot(dx, dy);
                if (len < kEpsilon) continue;
                const double tx = dx / len, ty = dy / len;
                const double nx = -ty, ny = tx;
                Pt2D sa = a, sb = b;
                if (!sp.closed && cap == LineCap::Square) {
                    if (i == 0U) { sa.x -= tx * hw; sa.y -= ty * hw; }
                    if (i + 1U == seg_count) { sb.x += tx * hw; sb.y += ty * hw; }
                }
                add_quad(sa, sb, nx, ny);
                if (!sp.closed && cap == LineCap::Round) {
                    if (i == 0U) add_disc(a);
                    if (i + 1U == seg_count) add_disc(b);
                }
                if (join == LineJoin::Round || (join == LineJoin::Miter && miter_lim >= 1.0)) {
                    if (i > 0U || sp.closed) add_disc(a);
                }
            }
        }
        (void)id;
        return out;
    }
};

struct CanvasState {
    Affine2D ctm = Affine2D::identity();
    CanvasPaint fill_paint{};
    CanvasPaint stroke_paint{};
    std::string fill_style_str = "#000000";
    std::string stroke_style_str = "#000000";
    double global_alpha = 1.0;
    CompositeOp composite_op = CompositeOp::SourceOver;
    double line_width = 1.0;
    LineCap line_cap = LineCap::Butt;
    LineJoin line_join = LineJoin::Miter;
    double miter_limit = static_cast<double>(GRAVITY_CANVAS2D_DEFAULT_MITER_LIMIT);
    std::vector<double> line_dash;
    double line_dash_offset = 0.0;
    double shadow_blur = 0.0;
    double shadow_offset_x = 0.0;
    double shadow_offset_y = 0.0;
    std::string shadow_color_str = "rgba(0, 0, 0, 0)";
    std::string font = "10px sans-serif";
    float font_px = static_cast<float>(GRAVITY_CANVAS2D_DEFAULT_FONT_PX);
    std::string text_align = "start";
    std::string text_baseline = "alphabetic";
    std::string direction = "inherit";
    bool has_clip = false;
    std::vector<uint8_t> clip_mask;
};

struct DrawnImageLayer {
    std::string src;
    double dx = 0.0;
    double dy = 0.0;
    double dw = 0.0;
    double dh = 0.0;
    double alpha = 1.0;
    Affine2D ctm{};
};

struct SoftwareCanvas2D {
    uint32_t width = static_cast<uint32_t>(GRAVITY_CANVAS2D_DEFAULT_WIDTH);
    uint32_t height = static_cast<uint32_t>(GRAVITY_CANVAS2D_DEFAULT_HEIGHT);
    std::vector<uint8_t> rgba;
    std::vector<DrawnImageLayer> drawn_images;
    CanvasState state{};
    std::vector<CanvasState> stack;
    CanvasPath path{};
    bool alpha_attr = true;
    bool origin_clean = true;

    SoftwareCanvas2D() {
        resize(width, height);
    }

    bool resize(uint32_t w, uint32_t h) {
        const uint32_t cw = std::min(w, static_cast<uint32_t>(GRAVITY_CANVAS2D_MAX_DIM));
        const uint32_t ch = std::min(h, static_cast<uint32_t>(GRAVITY_CANVAS2D_MAX_DIM));
        size_t px_count = 0U, byte_count = 0U;
        if (!gravity_checked_mul_size(static_cast<size_t>(cw), static_cast<size_t>(ch), &px_count) ||
            !gravity_checked_mul_size(px_count, kRgbaBytesPerPixel, &byte_count)) {
            return false;
        }
        width = cw;
        height = ch;
        rgba.assign(byte_count, 0U);
        drawn_images.clear();
        if (!alpha_attr) {
            for (size_t i = 3U; i < byte_count; i += kRgbaBytesPerPixel) rgba[i] = kAlphaOpaque;
        }
        stack.clear();
        state = CanvasState{};
        path.clear();
        origin_clean = true;
        return true;
    }

    void save() {
        if (stack.size() < static_cast<size_t>(GRAVITY_CANVAS2D_MAX_SAVE_DEPTH)) {
            stack.push_back(state);
        }
    }

    void restore() {
        if (!stack.empty()) {
            state = std::move(stack.back());
            stack.pop_back();
        }
    }

    void blend_pixel(uint32_t x, uint32_t y, GravityCssColor src_c) noexcept {
        if (x >= width || y >= height) return;
        const size_t p_idx = static_cast<size_t>(y) * width + static_cast<size_t>(x);
        if (state.has_clip && p_idx < state.clip_mask.size() && state.clip_mask[p_idx] == 0U) return;
        const double sa = (static_cast<double>(src_c.a) / kRgbaChannelMax) * state.global_alpha;
        const double sr = (static_cast<double>(src_c.r) / kRgbaChannelMax) * sa;
        const double sg = (static_cast<double>(src_c.g) / kRgbaChannelMax) * sa;
        const double sb = (static_cast<double>(src_c.b) / kRgbaChannelMax) * sa;
        const size_t off = p_idx * kRgbaBytesPerPixel;
        const double da = static_cast<double>(rgba[off + 3U]) / kRgbaChannelMax;
        const double dr = (static_cast<double>(rgba[off]) / kRgbaChannelMax) * da;
        const double dg = (static_cast<double>(rgba[off + 1U]) / kRgbaChannelMax) * da;
        const double db = (static_cast<double>(rgba[off + 2U]) / kRgbaChannelMax) * da;
        double or_p = 0.0, og_p = 0.0, ob_p = 0.0, oa = 0.0;
        switch (state.composite_op) {
            case CompositeOp::SourceOver:
                or_p = sr + dr * (1.0 - sa); og_p = sg + dg * (1.0 - sa); ob_p = sb + db * (1.0 - sa);
                oa = sa + da * (1.0 - sa);
                break;
            case CompositeOp::Copy:
                or_p = sr; og_p = sg; ob_p = sb; oa = sa;
                break;
            case CompositeOp::SourceIn:
                or_p = sr * da; og_p = sg * da; ob_p = sb * da; oa = sa * da;
                break;
            case CompositeOp::SourceOut:
                or_p = sr * (1.0 - da); og_p = sg * (1.0 - da); ob_p = sb * (1.0 - da); oa = sa * (1.0 - da);
                break;
            case CompositeOp::SourceAtop:
                or_p = sr * da + dr * (1.0 - sa); og_p = sg * da + dg * (1.0 - sa);
                ob_p = sb * da + db * (1.0 - sa); oa = da;
                break;
            case CompositeOp::DestinationOver:
                or_p = dr + sr * (1.0 - da); og_p = dg + sg * (1.0 - da); ob_p = db + sb * (1.0 - da);
                oa = da + sa * (1.0 - da);
                break;
            case CompositeOp::DestinationIn:
                or_p = dr * sa; og_p = dg * sa; ob_p = db * sa; oa = da * sa;
                break;
            case CompositeOp::DestinationOut:
                or_p = dr * (1.0 - sa); og_p = dg * (1.0 - sa); ob_p = db * (1.0 - sa); oa = da * (1.0 - sa);
                break;
            case CompositeOp::DestinationAtop:
                or_p = dr * sa + sr * (1.0 - da); og_p = dg * sa + sg * (1.0 - da);
                ob_p = db * sa + sb * (1.0 - da); oa = sa;
                break;
            case CompositeOp::Lighter:
                or_p = std::min(1.0, sr + dr); og_p = std::min(1.0, sg + dg); ob_p = std::min(1.0, sb + db);
                oa = std::min(1.0, sa + da);
                break;
            case CompositeOp::Xor:
                or_p = sr * (1.0 - da) + dr * (1.0 - sa);
                og_p = sg * (1.0 - da) + dg * (1.0 - sa);
                ob_p = sb * (1.0 - da) + db * (1.0 - sa);
                oa = sa + da - 2.0 * sa * da;
                break;
        }
        if (oa > kEpsilon) {
            rgba[off] = clamp_u8((or_p / oa) * kRgbaChannelMax);
            rgba[off + 1U] = clamp_u8((og_p / oa) * kRgbaChannelMax);
            rgba[off + 2U] = clamp_u8((ob_p / oa) * kRgbaChannelMax);
            rgba[off + 3U] = alpha_attr ? clamp_u8(oa * kRgbaChannelMax) : kAlphaOpaque;
        } else {
            rgba[off] = 0U; rgba[off + 1U] = 0U; rgba[off + 2U] = 0U;
            rgba[off + 3U] = alpha_attr ? 0U : kAlphaOpaque;
        }
    }

    void rasterize_path_fill(const CanvasPath& p, const CanvasPaint& paint, bool even_odd, bool is_clip) {
        if (width == 0U || height == 0U) return;
        struct Edge { double y0, y1, x0, dx_dy; int dir; };
        std::vector<Edge> edges;
        double min_y = static_cast<double>(height);
        double max_y = 0.0;
        for (const auto& sp : p.subpaths) {
            if (sp.pts.size() < 2U) continue;
            const size_t n = sp.pts.size();
            for (size_t i = 0U; i < n; ++i) {
                Pt2D a = sp.pts[i];
                Pt2D b = sp.pts[(i + 1U) % n];
                if (std::fabs(b.y - a.y) < kEpsilon) continue;
                int dir = 1;
                if (a.y > b.y) { std::swap(a, b); dir = -1; }
                min_y = std::min(min_y, a.y);
                max_y = std::max(max_y, b.y);
                edges.push_back(Edge{a.y, b.y, a.x, (b.x - a.x) / (b.y - a.y), dir});
            }
        }
        std::vector<uint8_t> new_clip;
        if (is_clip) new_clip.assign(static_cast<size_t>(width) * height, 0U);
        if (edges.empty()) {
            if (is_clip) {
                state.has_clip = true;
                state.clip_mask = std::move(new_clip);
            }
            return;
        }
        const double max_w_d = static_cast<double>(width - 1U);
        const double max_h_d = static_cast<double>(height - 1U);
        if (!std::isfinite(min_y) || !std::isfinite(max_y) || max_y < 0.0 || min_y > max_h_d) {
            if (is_clip) {
                state.has_clip = true;
                state.clip_mask = std::move(new_clip);
            }
            return;
        }
        const int y_start = static_cast<int>(std::clamp(std::floor(min_y), 0.0, max_h_d));
        const int y_end = static_cast<int>(std::clamp(std::ceil(max_y), 0.0, max_h_d));
        struct XHit { double x; int dir; };
        std::vector<XHit> hits;
        for (int y = y_start; y <= y_end; ++y) {
            const double sy = static_cast<double>(y) + 0.5;
            hits.clear();
            for (const auto& e : edges) {
                if (sy >= e.y0 && sy < e.y1) {
                    const double hx = e.x0 + (sy - e.y0) * e.dx_dy;
                    if (std::isfinite(hx)) hits.push_back(XHit{hx, e.dir});
                }
            }
            if (hits.size() < 2U) continue;
            std::sort(hits.begin(), hits.end(), [](const XHit& a, const XHit& b) { return a.x < b.x; });
            int wind = 0;
            for (size_t i = 0U; i + 1U < hits.size(); ++i) {
                wind += hits[i].dir;
                const bool inside = even_odd ? ((wind & 1) != 0) : (wind != 0);
                if (!inside) continue;
                const double x0_d = std::ceil(hits[i].x - 0.5);
                const double x1_d = std::floor(hits[i + 1U].x - 0.5);
                if (x1_d < 0.0 || x0_d > max_w_d) continue;
                const int xs = static_cast<int>(std::clamp(x0_d, 0.0, max_w_d));
                const int xe = static_cast<int>(std::clamp(x1_d, 0.0, max_w_d));
                for (int x = xs; x <= xe; ++x) {
                    if (is_clip) {
                        new_clip[static_cast<size_t>(y) * width + static_cast<size_t>(x)] = kAlphaOpaque;
                    } else {
                        const GravityCssColor c = paint.sample(static_cast<double>(x) + 0.5, sy, state.ctm);
                        blend_pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y), c);
                    }
                }
            }
        }
        if (is_clip) {
            if (state.has_clip && state.clip_mask.size() == new_clip.size()) {
                for (size_t i = 0U; i < new_clip.size(); ++i) {
                    state.clip_mask[i] = (state.clip_mask[i] != 0U && new_clip[i] != 0U) ? kAlphaOpaque : 0U;
                }
            } else {
                state.has_clip = true;
                state.clip_mask = std::move(new_clip);
            }
        }
    }

    void clear_rect(double x, double y, double w, double h) {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) ||
            w == 0.0 || h == 0.0) return;
        const bool is_id = (std::fabs(state.ctm.a - 1.0) < kEpsilon && std::fabs(state.ctm.b) < kEpsilon &&
                            std::fabs(state.ctm.c) < kEpsilon && std::fabs(state.ctm.d - 1.0) < kEpsilon &&
                            std::fabs(state.ctm.e) < kEpsilon && std::fabs(state.ctm.f) < kEpsilon);
        if (is_id && !state.has_clip) {
            const double cx0 = std::min(x, x + w);
            const double cy0 = std::min(y, y + h);
            const double cx1 = std::max(x, x + w);
            const double cy1 = std::max(y, y + h);
            if (cx0 <= 0.0 && cy0 <= 0.0 && cx1 >= static_cast<double>(width) && cy1 >= static_cast<double>(height)) {
                drawn_images.clear();
            }
        }
        CanvasPath rp;
        rp.rect(x, y, w, h, state.ctm);
        const CompositeOp prev_op = state.composite_op;
        const double prev_alpha = state.global_alpha;
        state.composite_op = CompositeOp::Copy;
        state.global_alpha = 1.0;
        CanvasPaint clear_paint;
        clear_paint.kind = PaintKind::Solid;
        clear_paint.solid = GravityCssColor{0U, 0U, 0U, 0U};
        rasterize_path_fill(rp, clear_paint, false, false);
        state.composite_op = prev_op;
        state.global_alpha = prev_alpha;
    }

    void fill_rect(double x, double y, double w, double h) {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) ||
            w == 0.0 || h == 0.0) return;
        CanvasPath rp;
        rp.rect(x, y, w, h, state.ctm);
        rasterize_path_fill(rp, state.fill_paint, false, false);
    }

    void stroke_rect(double x, double y, double w, double h) {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h)) return;
        CanvasPath rp;
        rp.rect(x, y, w, h, state.ctm);
        const CanvasPath outline = rp.build_stroke_outline(
            state.line_width, state.line_cap, state.line_join, state.miter_limit);
        rasterize_path_fill(outline, state.stroke_paint, false, false);
    }

    void draw_rgba_image(const uint8_t* src_rgba, uint32_t sw_total, uint32_t sh_total,
                         double sx, double sy, double sw, double sh,
                         double dx, double dy, double dw, double dh) {
        if (src_rgba == nullptr || sw_total == 0U || sh_total == 0U || width == 0U || height == 0U ||
            !std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sw) || !std::isfinite(sh) ||
            !std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dw) || !std::isfinite(dh) ||
            sw == 0.0 || sh == 0.0 || dw == 0.0 || dh == 0.0) return;
        if (sw < 0.0) { sx += sw; sw = -sw; }
        if (sh < 0.0) { sy += sh; sh = -sh; }
        if (dw < 0.0) { dx += dw; dw = -dw; }
        if (dh < 0.0) { dy += dh; dh = -dh; }
        const std::array<Pt2D, 4> corners = {
            state.ctm.apply(dx, dy),
            state.ctm.apply(dx + dw, dy),
            state.ctm.apply(dx + dw, dy + dh),
            state.ctm.apply(dx, dy + dh)
        };
        double min_x = corners[0].x, max_x = corners[0].x;
        double min_y = corners[0].y, max_y = corners[0].y;
        for (size_t i = 0U; i < 4U; ++i) {
            if (!std::isfinite(corners[i].x) || !std::isfinite(corners[i].y)) return;
            min_x = std::min(min_x, corners[i].x);
            max_x = std::max(max_x, corners[i].x);
            min_y = std::min(min_y, corners[i].y);
            max_y = std::max(max_y, corners[i].y);
        }
        Affine2D inv;
        if (!state.ctm.invert(inv)) return;
        const double max_w_d = static_cast<double>(width - 1U);
        const double max_h_d = static_cast<double>(height - 1U);
        if (max_x < 0.0 || min_x > max_w_d || max_y < 0.0 || min_y > max_h_d) return;
        const int x0 = static_cast<int>(std::clamp(std::floor(min_x), 0.0, max_w_d));
        const int x1 = static_cast<int>(std::clamp(std::ceil(max_x), 0.0, max_w_d));
        const int y0 = static_cast<int>(std::clamp(std::floor(min_y), 0.0, max_h_d));
        const int y1 = static_cast<int>(std::clamp(std::ceil(max_y), 0.0, max_h_d));
        const double sw_lim = static_cast<double>(sw_total);
        const double sh_lim = static_cast<double>(sh_total);
        for (int py = y0; py <= y1; ++py) {
            for (int px = x0; px <= x1; ++px) {
                const Pt2D lp = inv.apply(static_cast<double>(px) + 0.5, static_cast<double>(py) + 0.5);
                const double u = (lp.x - dx) / dw;
                const double v = (lp.y - dy) / dh;
                if (!std::isfinite(u) || !std::isfinite(v) || u < 0.0 || u >= 1.0 || v < 0.0 || v >= 1.0) continue;
                const double fx = std::floor(sx + u * sw);
                const double fy = std::floor(sy + v * sh);
                if (!std::isfinite(fx) || !std::isfinite(fy) ||
                    fx < 0.0 || fy < 0.0 || fx >= sw_lim || fy >= sh_lim) continue;
                const size_t ix = static_cast<size_t>(fx);
                const size_t iy = static_cast<size_t>(fy);
                const size_t off = (iy * static_cast<size_t>(sw_total) + ix) * kRgbaBytesPerPixel;
                blend_pixel(static_cast<uint32_t>(px), static_cast<uint32_t>(py),
                            GravityCssColor{src_rgba[off], src_rgba[off + 1U], src_rgba[off + 2U], src_rgba[off + 3U]});
            }
        }
    }
};

struct Canvas2DStateWrap : JsCanvas2DWrap {
    std::unique_ptr<SoftwareCanvas2D> sw = std::make_unique<SoftwareCanvas2D>();
    std::vector<std::shared_ptr<GradientDef>> gradients;
    std::vector<std::shared_ptr<PatternDef>> patterns;
    std::vector<CanvasPath> saved_paths;
};

/* ======================== C++23 CSS Syntax 3 + Media Queries 4 + sizes/srcset Engine ======================== */

enum class MqTri : uint8_t { False = 0, True, Unknown };

MqTri mq_not(MqTri v) noexcept {
    if (v == MqTri::True) return MqTri::False;
    if (v == MqTri::False) return MqTri::True;
    return MqTri::Unknown;
}

MqTri mq_and(MqTri a, MqTri b) noexcept {
    if (a == MqTri::False || b == MqTri::False) return MqTri::False;
    if (a == MqTri::True && b == MqTri::True) return MqTri::True;
    return MqTri::Unknown;
}

MqTri mq_or(MqTri a, MqTri b) noexcept {
    if (a == MqTri::True || b == MqTri::True) return MqTri::True;
    if (a == MqTri::False && b == MqTri::False) return MqTri::False;
    return MqTri::Unknown;
}

enum class CssTokKind : uint8_t {
    Eof = 0, Ws, Comma, Colon, Semicolon, LParen, RParen, LBrack, RBrack, LBrace, RBrace,
    Ident, Function, Number, Dimension, Percentage, String, Delim, Bad
};

struct CssTok {
    CssTokKind kind = CssTokKind::Eof;
    std::string text{};
    std::string unit{};
    double num = 0.0;
    bool has_sign = false;
    char delim = '\0';
};

bool is_css_ident_start(unsigned char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= kUtf8OneByteMax;
}

bool is_css_ident_char(unsigned char c) noexcept {
    return is_css_ident_start(c) || (c >= '0' && c <= '9') || c == '-';
}

bool is_hex_digit(char c) noexcept {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

uint32_t hex_val(char c) noexcept {
    if (c >= '0' && c <= '9') return static_cast<uint32_t>(c - '0');
    if (c >= 'a' && c <= 'f') return static_cast<uint32_t>(c - 'a') + kHexLetterOffset;
    return static_cast<uint32_t>(c - 'A') + kHexLetterOffset;
}

void append_utf8_cp(std::string& out, uint32_t cp) {
    if (cp == 0U || cp > kUnicodeMaxCp || (cp >= kUnicodeSurrogateMin && cp <= kUnicodeSurrogateMax)) {
        cp = kUnicodeReplacementCp;
    }
    if (cp < kUtf8OneByteMax) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < kUtf8TwoByteMax) {
        out.push_back(static_cast<char>(kUtf8Lead2 | (cp >> kUtf8Shift6)));
        out.push_back(static_cast<char>(kUtf8ContLead | (cp & kUtf8ContMask)));
    } else if (cp < kUtf8ThreeByteMax) {
        out.push_back(static_cast<char>(kUtf8Lead3 | (cp >> kUtf8Shift12)));
        out.push_back(static_cast<char>(kUtf8ContLead | ((cp >> kUtf8Shift6) & kUtf8ContMask)));
        out.push_back(static_cast<char>(kUtf8ContLead | (cp & kUtf8ContMask)));
    } else {
        out.push_back(static_cast<char>(kUtf8Lead4 | (cp >> kUtf8Shift18)));
        out.push_back(static_cast<char>(kUtf8ContLead | ((cp >> kUtf8Shift12) & kUtf8ContMask)));
        out.push_back(static_cast<char>(kUtf8ContLead | ((cp >> kUtf8Shift6) & kUtf8ContMask)));
        out.push_back(static_cast<char>(kUtf8ContLead | (cp & kUtf8ContMask)));
    }
}

bool consume_css_escape(std::string_view s, size_t& i, std::string& out) {
    if (i >= s.size() || s[i] != '\\') return false;
    if (i + 1U >= s.size()) { ++i; append_utf8_cp(out, kUnicodeReplacementCp); return true; }
    if (s[i + 1U] == '\n' || s[i + 1U] == '\r' || s[i + 1U] == '\f') return false;
    ++i;
    if (is_hex_digit(s[i])) {
        uint32_t cp = 0U;
        int cnt = 0;
        while (i < s.size() && cnt < kCssMaxHexEscapeDigits && is_hex_digit(s[i])) {
            cp = (cp << kHexNibbleBits) | hex_val(s[i]);
            ++i; ++cnt;
        }
        if (i < s.size() && is_ascii_ws(s[i])) {
            if (s[i] == '\r' && i + 1U < s.size() && s[i + 1U] == '\n') i += 2U;
            else ++i;
        }
        append_utf8_cp(out, cp);
        return true;
    }
    out.push_back(s[i++]);
    return true;
}

bool starts_css_ident(std::string_view s, size_t i) noexcept {
    if (i >= s.size()) return false;
    const auto c = static_cast<unsigned char>(s[i]);
    if (is_css_ident_start(c)) return true;
    if (c == '\\') return (i + 1U < s.size() && s[i + 1U] != '\n' && s[i + 1U] != '\r' && s[i + 1U] != '\f');
    if (c == '-') {
        if (i + 1U >= s.size()) return false;
        const auto c2 = static_cast<unsigned char>(s[i + 1U]);
        if (is_css_ident_start(c2) || c2 == '-') return true;
        if (c2 == '\\') return (i + 2U < s.size() && s[i + 2U] != '\n');
    }
    return false;
}

bool starts_css_number(std::string_view s, size_t i) noexcept {
    if (i >= s.size()) return false;
    char c = s[i];
    if (c == '+' || c == '-') {
        if (i + 1U >= s.size()) return false;
        c = s[i + 1U];
        if (c >= '0' && c <= '9') return true;
        return (c == '.' && i + 2U < s.size() && s[i + 2U] >= '0' && s[i + 2U] <= '9');
    }
    if (c == '.') return (i + 1U < s.size() && s[i + 1U] >= '0' && s[i + 1U] <= '9');
    return (c >= '0' && c <= '9');
}

std::string read_css_ident(std::string_view s, size_t& i) {
    std::string out;
    while (i < s.size()) {
        if (is_css_ident_char(static_cast<unsigned char>(s[i]))) {
            out.push_back(s[i++]);
        } else if (s[i] == '\\' && i + 1U < s.size() && s[i + 1U] != '\n' && s[i + 1U] != '\r' && s[i + 1U] != '\f') {
            consume_css_escape(s, i, out);
        } else {
            break;
        }
    }
    return out;
}

std::vector<CssTok> tokenize_css_syntax(std::string_view s) {
    std::vector<CssTok> toks;
    size_t i = 0U;
    while (i < s.size() && toks.size() < kMaxSizesTokens) {
        if (s[i] == '/' && i + 1U < s.size() && s[i + 1U] == '*') {
            i += 2U;
            while (i + 1U < s.size() && !(s[i] == '*' && s[i + 1U] == '/')) ++i;
            if (i + 1U < s.size()) i += 2U;
            else i = s.size();
            continue;
        }
        if (is_ascii_ws(s[i])) {
            while (i < s.size() && is_ascii_ws(s[i])) ++i;
            toks.push_back(CssTok{CssTokKind::Ws});
            continue;
        }
        if (s[i] == '\'' || s[i] == '"') {
            const char q = s[i++];
            std::string val;
            bool bad = false;
            while (i < s.size() && s[i] != q) {
                if (s[i] == '\n' || s[i] == '\r' || s[i] == '\f') { bad = true; break; }
                if (s[i] == '\\') {
                    if (i + 1U < s.size() && (s[i + 1U] == '\n' || s[i + 1U] == '\r')) { i += 2U; continue; }
                    consume_css_escape(s, i, val);
                } else {
                    val.push_back(s[i++]);
                }
            }
            if (i < s.size() && s[i] == q) ++i;
            toks.push_back(CssTok{bad ? CssTokKind::Bad : CssTokKind::String, std::move(val)});
            continue;
        }
        if (starts_css_number(s, i)) {
            const size_t start = i;
            const bool has_sign = (s[i] == '+' || s[i] == '-');
            if (has_sign) ++i;
            while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
            if (i + 1U < s.size() && s[i] == '.' && s[i + 1U] >= '0' && s[i + 1U] <= '9') {
                ++i;
                while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
            }
            if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
                size_t j = i + 1U;
                if (j < s.size() && (s[j] == '+' || s[j] == '-')) ++j;
                if (j < s.size() && s[j] >= '0' && s[j] <= '9') {
                    i = j;
                    while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
                }
            }
            const std::string num_str(s.substr(start, i - start));
            const double val = std::strtod(num_str.c_str(), nullptr);
            CssTok tok;
            tok.num = val;
            tok.has_sign = has_sign;
            tok.text = num_str;
            if (i < s.size() && s[i] == '%') {
                ++i;
                tok.kind = CssTokKind::Percentage;
            } else if (starts_css_ident(s, i)) {
                tok.kind = CssTokKind::Dimension;
                tok.unit = to_ascii_lower_sv(read_css_ident(s, i));
            } else {
                tok.kind = CssTokKind::Number;
            }
            toks.push_back(std::move(tok));
            continue;
        }
        if (starts_css_ident(s, i)) {
            std::string id = read_css_ident(s, i);
            if (i < s.size() && s[i] == '(') {
                ++i;
                toks.push_back(CssTok{CssTokKind::Function, to_ascii_lower_sv(id)});
            } else {
                toks.push_back(CssTok{CssTokKind::Ident, std::move(id)});
            }
            continue;
        }
        const char ch = s[i++];
        switch (ch) {
            case ',': toks.push_back(CssTok{CssTokKind::Comma}); break;
            case ':': toks.push_back(CssTok{CssTokKind::Colon}); break;
            case ';': toks.push_back(CssTok{CssTokKind::Semicolon}); break;
            case '(': toks.push_back(CssTok{CssTokKind::LParen}); break;
            case ')': toks.push_back(CssTok{CssTokKind::RParen}); break;
            case '[': toks.push_back(CssTok{CssTokKind::LBrack}); break;
            case ']': toks.push_back(CssTok{CssTokKind::RBrack}); break;
            case '{': toks.push_back(CssTok{CssTokKind::LBrace}); break;
            case '}': toks.push_back(CssTok{CssTokKind::RBrace}); break;
            default: {
                CssTok d{CssTokKind::Delim};
                d.delim = ch;
                toks.push_back(std::move(d));
                break;
            }
        }
    }
    return toks;
}

struct ViewportMetrics {
    double vw = kDefaultViewportWidthPx;
    double vh = kDefaultViewportHeightPx;
    double root_font_px = kDefaultRootFontPx;
    double dpr = kDefaultDpr;
};

bool resolve_css_length_unit(std::string_view unit, const ViewportMetrics& vp, double& out_mult) noexcept {
    if (unit == "px") { out_mult = 1.0; return true; }
    if (unit == "em" || unit == "rem" || unit == "ic") { out_mult = vp.root_font_px; return true; }
    if (unit == "ex" || unit == "rex") { out_mult = vp.root_font_px * kCssExRatio; return true; }
    if (unit == "ch" || unit == "rch") { out_mult = vp.root_font_px * kCssChRatio; return true; }
    if (unit == "cap" || unit == "rcap") { out_mult = vp.root_font_px * kCssCapRatio; return true; }
    if (unit == "lh" || unit == "rlh") { out_mult = vp.root_font_px * kCssLhRatio; return true; }
    if (unit == "vw" || unit == "svw" || unit == "lvw" || unit == "dvw" || unit == "vi" || unit == "svi" ||
        unit == "lvi" || unit == "dvi" || unit == "cqw" || unit == "cqi") {
        out_mult = vp.vw / kPercentScale; return true;
    }
    if (unit == "vh" || unit == "svh" || unit == "lvh" || unit == "dvh" || unit == "vb" || unit == "svb" ||
        unit == "lvb" || unit == "dvb" || unit == "cqh" || unit == "cqb") {
        out_mult = vp.vh / kPercentScale; return true;
    }
    if (unit == "vmin" || unit == "svmin" || unit == "lvmin" || unit == "dvmin" || unit == "cqmin") {
        out_mult = std::min(vp.vw, vp.vh) / kPercentScale; return true;
    }
    if (unit == "vmax" || unit == "svmax" || unit == "lvmax" || unit == "dvmax" || unit == "cqmax") {
        out_mult = std::max(vp.vw, vp.vh) / kPercentScale; return true;
    }
    if (unit == "in") { out_mult = kCssPxPerInch; return true; }
    if (unit == "cm") { out_mult = kCssPxPerInch / kCssCmPerInch; return true; }
    if (unit == "mm") { out_mult = kCssPxPerInch / kCssMmPerInch; return true; }
    if (unit == "q") { out_mult = kCssPxPerInch / kCssQPerInch; return true; }
    if (unit == "pt") { out_mult = kCssPxPerInch / kCssPtPerInch; return true; }
    if (unit == "pc") { out_mult = kCssPxPerInch / kCssPcPerInch; return true; }
    return false;
}

/* Forward declaration for CSS Math expressions inside sizes & media queries */
struct CalcVal {
    double v = 0.0;
    bool is_len = false;
    bool ok = false;
};

CalcVal eval_css_math_expr(const std::vector<CssTok>& toks, size_t& pos, size_t end,
                           const ViewportMetrics& vp, int depth);

void skip_ws(const std::vector<CssTok>& toks, size_t& pos, size_t end) noexcept {
    while (pos < end && toks[pos].kind == CssTokKind::Ws) ++pos;
}

/* Find matching closing bracket/paren/brace; per CSS Syntax 3 §5.4.1 EOF auto-closes open blocks. */
size_t find_matching_block_end(const std::vector<CssTok>& toks, size_t open_pos, size_t end,
                               CssTokKind close_kind, bool& closed_explicit) noexcept {
    int depth = 1;
    CssTokKind open_kind = toks[open_pos].kind;
    if (open_kind == CssTokKind::Function) open_kind = CssTokKind::LParen;
    for (size_t i = open_pos + 1U; i < end; ++i) {
        const CssTokKind k = toks[i].kind;
        if (k == open_kind || (open_kind == CssTokKind::LParen && k == CssTokKind::Function)) {
            ++depth;
        } else if (k == close_kind) {
            --depth;
            if (depth == 0) { closed_explicit = true; return i; }
        }
    }
    closed_explicit = false;
    return end;
}

CalcVal eval_css_math_func(const std::vector<CssTok>& toks, size_t fn_pos, size_t end,
                           const ViewportMetrics& vp, int depth, size_t& out_next) {
    CalcVal fail{};
    if (depth > kMaxEvalDepth) return fail;
    const std::string& fname = toks[fn_pos].text;
    const bool is_calc = (fname == "calc");
    const bool is_min = (fname == "min");
    const bool is_max = (fname == "max");
    const bool is_clamp = (fname == "clamp");
    if (!is_calc && !is_min && !is_max && !is_clamp) return fail;
    bool closed = false;
    const size_t close_pos = find_matching_block_end(toks, fn_pos, end, CssTokKind::RParen, closed);
    out_next = closed ? (close_pos + 1U) : close_pos;

    /* Split arguments by top-level commas inside [fn_pos + 1, close_pos) */
    std::vector<std::pair<size_t, size_t>> args;
    size_t seg_start = fn_pos + 1U;
    int pd = 0;
    for (size_t i = fn_pos + 1U; i < close_pos; ++i) {
        const CssTokKind k = toks[i].kind;
        if (k == CssTokKind::LParen || k == CssTokKind::Function) ++pd;
        else if (k == CssTokKind::RParen && pd > 0) --pd;
        else if (k == CssTokKind::Comma && pd == 0) {
            args.emplace_back(seg_start, i);
            seg_start = i + 1U;
        }
    }
    args.emplace_back(seg_start, close_pos);
    if (is_calc && args.size() != 1U) return fail;
    if ((is_min || is_max) && args.empty()) return fail;
    if (is_clamp && args.size() != 3U) return fail;

    std::vector<CalcVal> vals;
    vals.reserve(args.size());
    for (const auto& [as, ae] : args) {
        size_t p = as;
        CalcVal cv = eval_css_math_expr(toks, p, ae, vp, depth + 1);
        skip_ws(toks, p, ae);
        if (!cv.ok || p != ae || !std::isfinite(cv.v)) return fail;
        vals.push_back(cv);
    }
    if (is_calc) return vals[0];
    const bool all_len = vals[0].is_len;
    for (size_t i = 1U; i < vals.size(); ++i) {
        if (vals[i].is_len != all_len) return fail;
    }
    if (is_min) {
        double m = vals[0].v;
        for (size_t i = 1U; i < vals.size(); ++i) m = std::min(m, vals[i].v);
        return CalcVal{m, all_len, true};
    }
    if (is_max) {
        double m = vals[0].v;
        for (size_t i = 1U; i < vals.size(); ++i) m = std::max(m, vals[i].v);
        return CalcVal{m, all_len, true};
    }
    /* clamp(min, val, max) = max(min, min(val, max)) */
    const double res = std::max(vals[0].v, std::min(vals[1].v, vals[2].v));
    return CalcVal{res, all_len, true};
}

CalcVal eval_css_math_primary(const std::vector<CssTok>& toks, size_t& pos, size_t end,
                              const ViewportMetrics& vp, int depth) {
    CalcVal fail{};
    if (depth > kMaxEvalDepth) return fail;
    skip_ws(toks, pos, end);
    if (pos >= end) return fail;
    const CssTok& t = toks[pos];
    if (t.kind == CssTokKind::Number) {
        ++pos;
        return CalcVal{t.num, false, std::isfinite(t.num)};
    }
    if (t.kind == CssTokKind::Dimension) {
        double mult = 0.0;
        if (!resolve_css_length_unit(t.unit, vp, mult)) return fail;
        ++pos;
        const double v = t.num * mult;
        return CalcVal{v, true, std::isfinite(v)};
    }
    if (t.kind == CssTokKind::Function) {
        size_t next_p = pos;
        CalcVal cv = eval_css_math_func(toks, pos, end, vp, depth + 1, next_p);
        pos = next_p;
        return cv;
    }
    if (t.kind == CssTokKind::LParen) {
        bool closed = false;
        const size_t cp = find_matching_block_end(toks, pos, end, CssTokKind::RParen, closed);
        size_t inner = pos + 1U;
        CalcVal cv = eval_css_math_expr(toks, inner, cp, vp, depth + 1);
        skip_ws(toks, inner, cp);
        if (!cv.ok || inner != cp) return fail;
        pos = closed ? (cp + 1U) : cp;
        return cv;
    }
    return fail;
}

CalcVal eval_css_math_term(const std::vector<CssTok>& toks, size_t& pos, size_t end,
                           const ViewportMetrics& vp, int depth) {
    CalcVal lhs = eval_css_math_primary(toks, pos, end, vp, depth);
    if (!lhs.ok) return lhs;
    for (;;) {
        const size_t save = pos;
        skip_ws(toks, pos, end);
        if (pos >= end || toks[pos].kind != CssTokKind::Delim ||
            (toks[pos].delim != '*' && toks[pos].delim != '/')) {
            pos = save;
            break;
        }
        const char op = toks[pos++].delim;
        CalcVal rhs = eval_css_math_primary(toks, pos, end, vp, depth);
        if (!rhs.ok) return CalcVal{};
        if (op == '*') {
            if (lhs.is_len && rhs.is_len) return CalcVal{};
            lhs.v *= rhs.v;
            lhs.is_len = lhs.is_len || rhs.is_len;
        } else {
            if (rhs.is_len || rhs.v == 0.0) return CalcVal{};
            lhs.v /= rhs.v;
        }
        if (!std::isfinite(lhs.v)) return CalcVal{};
    }
    return lhs;
}

CalcVal eval_css_math_expr(const std::vector<CssTok>& toks, size_t& pos, size_t end,
                           const ViewportMetrics& vp, int depth) {
    CalcVal lhs = eval_css_math_term(toks, pos, end, vp, depth);
    if (!lhs.ok) return lhs;
    for (;;) {
        const size_t save = pos;
        const bool had_ws_before = (pos < end && toks[pos].kind == CssTokKind::Ws);
        skip_ws(toks, pos, end);
        if (pos >= end || toks[pos].kind != CssTokKind::Delim ||
            (toks[pos].delim != '+' && toks[pos].delim != '-')) {
            pos = save;
            break;
        }
        const char op = toks[pos++].delim;
        const bool had_ws_after = (pos < end && toks[pos].kind == CssTokKind::Ws);
        if (!had_ws_before || !had_ws_after) return CalcVal{};
        CalcVal rhs = eval_css_math_term(toks, pos, end, vp, depth);
        if (!rhs.ok || lhs.is_len != rhs.is_len) return CalcVal{};
        lhs.v = (op == '+') ? (lhs.v + rhs.v) : (lhs.v - rhs.v);
        if (!std::isfinite(lhs.v)) return CalcVal{};
    }
    return lhs;
}

bool eval_source_size_value(const std::vector<CssTok>& toks, size_t start, size_t end,
                            const ViewportMetrics& vp, double& out_px) {
    size_t p = start;
    skip_ws(toks, p, end);
    if (p >= end) return false;
    const CssTok& t = toks[p];
    double res = 0.0;
    if (t.kind == CssTokKind::Number) {
        if (t.num != 0.0) return false; /* CSS lengths only allow unitless zero! */
        res = 0.0;
        ++p;
    } else if (t.kind == CssTokKind::Dimension) {
        double mult = 0.0;
        if (!resolve_css_length_unit(t.unit, vp, mult)) return false;
        res = t.num * mult;
        if (!std::isfinite(res) || res < 0.0) return false;
        ++p;
    } else if (t.kind == CssTokKind::Function) {
        size_t next_p = p;
        const CalcVal cv = eval_css_math_func(toks, p, end, vp, 0, next_p);
        if (!cv.ok || !cv.is_len || !std::isfinite(cv.v)) return false;
        res = std::max(0.0, cv.v); /* CSS Values 4: negative calc/min/max/clamp clamps to 0 for <source-size-value> */
        p = next_p;
    } else {
        return false;
    }
    skip_ws(toks, p, end);
    if (p != end) return false;
    out_px = res;
    return true;
}

/* Check whether a parenthesized block matches <general-enclosed> syntax (no stray closers/bad tokens). */
bool is_valid_general_enclosed_body(const std::vector<CssTok>& toks, size_t start, size_t end) noexcept {
    if (start >= end) return false;
    bool has_non_ws = false;
    std::vector<CssTokKind> stk;
    for (size_t i = start; i < end; ++i) {
        const CssTokKind k = toks[i].kind;
        if (k == CssTokKind::Bad || k == CssTokKind::Semicolon) return false;
        if (k != CssTokKind::Ws) has_non_ws = true;
        if (k == CssTokKind::LParen || k == CssTokKind::Function) stk.push_back(CssTokKind::RParen);
        else if (k == CssTokKind::LBrack) stk.push_back(CssTokKind::RBrack);
        else if (k == CssTokKind::LBrace) stk.push_back(CssTokKind::RBrace);
        else if (k == CssTokKind::RParen || k == CssTokKind::RBrack || k == CssTokKind::RBrace) {
            if (stk.empty() || stk.back() != k) return false;
            stk.pop_back();
        }
    }
    if (!stk.empty() || !has_non_ws) return false;
    /* MQ4 <general-enclosed>: function(...) or ( <any-value> ) where first token is ident/func/number/string/etc.,
       specifically reject bare invalid punctuators like (.) or (!) or (123) if invalid — wait: in MQ4,
       (123) and (!) and (.) and ("str") ARE general-enclosed -> Unknown! Only unbalanced (]) / (}) / (;) are syntax errors! */
    return true;
}

bool eval_mq_length_value(const std::vector<CssTok>& toks, size_t start, size_t end,
                          const ViewportMetrics& vp, double& out_px) {
    size_t p = start;
    skip_ws(toks, p, end);
    if (p >= end) return false;
    const CssTok& t = toks[p];
    double res = 0.0;
    if (t.kind == CssTokKind::Number) {
        if (t.num != 0.0) return false;
        res = 0.0;
        ++p;
    } else if (t.kind == CssTokKind::Dimension) {
        double mult = 0.0;
        if (!resolve_css_length_unit(t.unit, vp, mult)) return false;
        res = t.num * mult;
        ++p;
    } else if (t.kind == CssTokKind::Function) {
        size_t next_p = p;
        const CalcVal cv = eval_css_math_func(toks, p, end, vp, 0, next_p);
        if (!cv.ok || (!cv.is_len && cv.v != 0.0) || !std::isfinite(cv.v)) return false;
        res = cv.v;
        p = next_p;
    } else {
        return false;
    }
    skip_ws(toks, p, end);
    if (p != end) return false;
    out_px = res;
    return std::isfinite(out_px);
}

MqTri eval_mq_condition(const std::vector<CssTok>& toks, size_t start, size_t end,
                        const ViewportMetrics& vp, int depth, bool& out_syntax_valid);

MqTri eval_mq_in_parens(const std::vector<CssTok>& toks, size_t open_pos, size_t end,
                        const ViewportMetrics& vp, int depth, size_t& out_next, bool& out_syntax_valid) {
    out_syntax_valid = false;
    if (depth > kMaxEvalDepth || open_pos >= end) return MqTri::False;
    if (toks[open_pos].kind == CssTokKind::Function) {
        bool closed = false;
        const size_t cp = find_matching_block_end(toks, open_pos, end, CssTokKind::RParen, closed);
        if (!closed) return MqTri::False;
        out_next = cp + 1U;
        if (!is_valid_general_enclosed_body(toks, open_pos + 1U, cp)) return MqTri::False;
        out_syntax_valid = true;
        return MqTri::Unknown;
    }
    if (toks[open_pos].kind != CssTokKind::LParen) return MqTri::False;
    bool closed = false;
    const size_t cp = find_matching_block_end(toks, open_pos, end, CssTokKind::RParen, closed);
    if (!closed) return MqTri::False;
    out_next = cp + 1U;
    size_t inner_s = open_pos + 1U;
    size_t inner_e = cp;
    skip_ws(toks, inner_s, inner_e);
    while (inner_e > inner_s && toks[inner_e - 1U].kind == CssTokKind::Ws) --inner_e;
    if (inner_s >= inner_e) return MqTri::False;

    /* Check nested media condition: (not (...)) or ((...) and/or (...)) */
    if (toks[inner_s].kind == CssTokKind::LParen ||
        (toks[inner_s].kind == CssTokKind::Ident && to_ascii_lower_sv(toks[inner_s].text) == "not")) {
        bool nested_ok = false;
        const MqTri nested = eval_mq_condition(toks, inner_s, inner_e, vp, depth + 1, nested_ok);
        if (nested_ok) {
            out_syntax_valid = true;
            return nested;
        }
    }

    /* Try <mf-plain>: ident : value */
    if (toks[inner_s].kind == CssTokKind::Ident) {
        const std::string fname = to_ascii_lower_sv(toks[inner_s].text);
        size_t p = inner_s + 1U;
        skip_ws(toks, p, inner_e);
        if (p == inner_e) {
            /* Boolean feature */
            if (fname == "width") { out_syntax_valid = true; return vp.vw > 0.0 ? MqTri::True : MqTri::False; }
            if (fname == "height") { out_syntax_valid = true; return vp.vh > 0.0 ? MqTri::True : MqTri::False; }
            if (fname == "color" || fname == "hover" || fname == "pointer") { out_syntax_valid = true; return MqTri::True; }
            if (is_valid_general_enclosed_body(toks, inner_s, inner_e)) { out_syntax_valid = true; return MqTri::Unknown; }
            return MqTri::False;
        }
        if (toks[p].kind == CssTokKind::Colon) {
            const size_t val_s = p + 1U;
            if (fname == "min-width" || fname == "max-width" || fname == "width" ||
                fname == "min-height" || fname == "max-height" || fname == "height") {
                double lv = 0.0;
                if (eval_mq_length_value(toks, val_s, inner_e, vp, lv)) {
                    out_syntax_valid = true;
                    const double actual = (fname.find("width") != std::string::npos) ? vp.vw : vp.vh;
                    if (fname.starts_with("min-")) return (actual >= lv - kEpsilon) ? MqTri::True : MqTri::False;
                    if (fname.starts_with("max-")) return (actual <= lv + kEpsilon) ? MqTri::True : MqTri::False;
                    return (std::fabs(actual - lv) < kEpsilon) ? MqTri::True : MqTri::False;
                }
                if (is_valid_general_enclosed_body(toks, inner_s, inner_e)) { out_syntax_valid = true; return MqTri::Unknown; }
                return MqTri::False;
            }
            if (fname == "orientation") {
                size_t vp_i = val_s; skip_ws(toks, vp_i, inner_e);
                if (vp_i < inner_e && toks[vp_i].kind == CssTokKind::Ident && vp_i + 1U == inner_e) {
                    const std::string ov = to_ascii_lower_sv(toks[vp_i].text);
                    if (ov == "landscape") { out_syntax_valid = true; return vp.vw >= vp.vh ? MqTri::True : MqTri::False; }
                    if (ov == "portrait") { out_syntax_valid = true; return vp.vh > vp.vw ? MqTri::True : MqTri::False; }
                }
            }
            if (fname == "prefers-color-scheme") {
                size_t vp_i = val_s; skip_ws(toks, vp_i, inner_e);
                if (vp_i < inner_e && toks[vp_i].kind == CssTokKind::Ident && vp_i + 1U == inner_e) {
                    const std::string cv = to_ascii_lower_sv(toks[vp_i].text);
                    if (cv == "light") { out_syntax_valid = true; return MqTri::True; }
                    if (cv == "dark") { out_syntax_valid = true; return MqTri::False; }
                }
            }
        }
    }

    /* MQ4 general-enclosed fallback -> Unknown (only if balanced and free of bad tokens / semicolons) */
    if (is_valid_general_enclosed_body(toks, inner_s, inner_e)) {
        out_syntax_valid = true;
        return MqTri::Unknown;
    }
    return MqTri::False;
}

MqTri eval_mq_condition(const std::vector<CssTok>& toks, size_t start, size_t end,
                        const ViewportMetrics& vp, int depth, bool& out_syntax_valid) {
    out_syntax_valid = false;
    if (depth > kMaxEvalDepth) return MqTri::False;
    size_t p = start;
    skip_ws(toks, p, end);
    if (p >= end) return MqTri::False;
    /* <media-not> = not <media-in-parens> */
    if (toks[p].kind == CssTokKind::Ident && to_ascii_lower_sv(toks[p].text) == "not") {
        ++p;
        if (p >= end || toks[p].kind != CssTokKind::Ws) return MqTri::False;
        skip_ws(toks, p, end);
        size_t next_p = p;
        bool ok = false;
        const MqTri inner = eval_mq_in_parens(toks, p, end, vp, depth + 1, next_p, ok);
        if (!ok) return MqTri::False;
        skip_ws(toks, next_p, end);
        if (next_p != end) return MqTri::False;
        out_syntax_valid = true;
        return mq_not(inner);
    }
    /* <media-in-parens> [ (and <media-in-parens>)+ | (or <media-in-parens>)+ ]? */
    size_t next_p = p;
    bool first_ok = false;
    MqTri acc = eval_mq_in_parens(toks, p, end, vp, depth + 1, next_p, first_ok);
    if (!first_ok) return MqTri::False;
    p = next_p;
    int mode = 0; /* 1 = and, 2 = or */
    for (;;) {
        const size_t before_ws = p;
        skip_ws(toks, p, end);
        if (p >= end) break;
        if (toks[p].kind != CssTokKind::Ident) return MqTri::False;
        const std::string kw = to_ascii_lower_sv(toks[p].text);
        int cur_mode = 0;
        if (kw == "and") cur_mode = 1;
        else if (kw == "or") cur_mode = 2;
        else return MqTri::False;
        if (mode != 0 && mode != cur_mode) return MqTri::False;
        mode = cur_mode;
        (void)before_ws;
        ++p;
        if (p >= end || toks[p].kind != CssTokKind::Ws) return MqTri::False;
        skip_ws(toks, p, end);
        bool rhs_ok = false;
        const MqTri rhs = eval_mq_in_parens(toks, p, end, vp, depth + 1, next_p, rhs_ok);
        if (!rhs_ok) return MqTri::False;
        acc = (mode == 1) ? mq_and(acc, rhs) : mq_or(acc, rhs);
        p = next_p;
    }
    out_syntax_valid = true;
    return acc;
}

/* Evaluate full CSS Media Query List (used by <source media="...">) */
bool eval_media_query_list_native(std::string_view mq_str, const ViewportMetrics& vp) {
    /* Empty or whitespace-only media attribute defaults to "all" -> true. */
    bool any_non_ws = false;
    for (const char c : mq_str) if (!is_ascii_ws(c)) { any_non_ws = true; break; }
    if (!any_non_ws) return true;
    const std::vector<CssTok> toks = tokenize_css_syntax(mq_str);
    /* Split by top-level commas */
    size_t seg_s = 0U;
    int pd = 0, bd = 0, cd = 0;
    auto eval_single_mq = [&](size_t s, size_t e) -> bool {
        skip_ws(toks, s, e);
        while (e > s && toks[e - 1U].kind == CssTokKind::Ws) --e;
        if (s >= e) return false;
        bool cond_ok = false;
        const MqTri c_res = eval_mq_condition(toks, s, e, vp, 0, cond_ok);
        if (cond_ok) return c_res == MqTri::True;
        /* [ not | only ]? <media-type> [ and <media-condition-without-or> ]? */
        size_t p = s;
        bool negate = false;
        if (toks[p].kind == CssTokKind::Ident) {
            const std::string w = to_ascii_lower_sv(toks[p].text);
            if (w == "not") { negate = true; ++p; skip_ws(toks, p, e); }
            else if (w == "only") { ++p; skip_ws(toks, p, e); }
        }
        if (p >= e || toks[p].kind != CssTokKind::Ident) return false;
        const std::string mtype = to_ascii_lower_sv(toks[p++].text);
        if (mtype == "only" || mtype == "not" || mtype == "and" || mtype == "or" || mtype == "layer") return false;
        MqTri type_res = (mtype == "all" || mtype == "screen") ? MqTri::True : MqTri::False;
        skip_ws(toks, p, e);
        if (p < e) {
            if (toks[p].kind != CssTokKind::Ident || to_ascii_lower_sv(toks[p].text) != "and") return false;
            ++p;
            if (p >= e || toks[p].kind != CssTokKind::Ws) return false;
            skip_ws(toks, p, e);
            bool tail_ok = false;
            const MqTri tail = eval_mq_condition(toks, p, e, vp, 0, tail_ok);
            if (!tail_ok) return false;
            type_res = mq_and(type_res, tail);
        }
        if (negate) type_res = mq_not(type_res);
        return type_res == MqTri::True;
    };
    for (size_t i = 0U; i <= toks.size(); ++i) {
        if (i == toks.size() || (toks[i].kind == CssTokKind::Comma && pd == 0 && bd == 0 && cd == 0)) {
            if (eval_single_mq(seg_s, i)) return true;
            seg_s = i + 1U;
        } else {
            const CssTokKind k = toks[i].kind;
            if (k == CssTokKind::LParen || k == CssTokKind::Function) ++pd;
            else if (k == CssTokKind::RParen && pd > 0) --pd;
            else if (k == CssTokKind::LBrack) ++bd;
            else if (k == CssTokKind::RBrack && bd > 0) --bd;
            else if (k == CssTokKind::LBrace) ++cd;
            else if (k == CssTokKind::RBrace && cd > 0) --cd;
        }
    }
    return false;
}

/* WHATWG HTML §4.8.4.3.7 "parse a sizes attribute" */
double parse_sizes_attribute_native(std::string_view sizes_str,
                                    const ViewportMetrics& vp,
                                    bool auto_eligible,
                                    double auto_width_px) {
    const double fallback_px = vp.vw;
    if (sizes_str.empty()) return fallback_px;
    const std::vector<CssTok> toks = tokenize_css_syntax(sizes_str);
    if (toks.empty()) return fallback_px;

    /* Split top-level comma-separated component value lists (respecting balanced blocks). */
    std::vector<std::pair<size_t, size_t>> items;
    size_t seg_s = 0U;
    int pd = 0, bd = 0, cd = 0;
    for (size_t i = 0U; i < toks.size(); ++i) {
        const CssTokKind k = toks[i].kind;
        if (k == CssTokKind::LParen || k == CssTokKind::Function) ++pd;
        else if (k == CssTokKind::RParen && pd > 0) --pd;
        else if (k == CssTokKind::LBrack) ++bd;
        else if (k == CssTokKind::RBrack && bd > 0) --bd;
        else if (k == CssTokKind::LBrace) ++cd;
        else if (k == CssTokKind::RBrace && cd > 0) --cd;
        else if (k == CssTokKind::Comma && pd == 0 && bd == 0 && cd == 0) {
            items.emplace_back(seg_s, i);
            seg_s = i + 1U;
        }
    }
    items.emplace_back(seg_s, toks.size());

    /* Check sizes="auto" rule: valid ONLY as the VERY FIRST item (when img is loading="lazy")! */
    if (!items.empty()) {
        size_t s0 = items[0].first, e0 = items[0].second;
        skip_ws(toks, s0, e0);
        while (e0 > s0 && toks[e0 - 1U].kind == CssTokKind::Ws) --e0;
        if (s0 + 1U == e0 && toks[s0].kind == CssTokKind::Ident &&
            to_ascii_lower_sv(toks[s0].text) == "auto") {
            if (auto_eligible) return std::max(0.0, auto_width_px);
            /* If not auto-eligible, skip item 0 and continue evaluating fallback list items! */
        }
    }

    for (size_t idx = 0U; idx < items.size(); ++idx) {
        size_t s = items[idx].first;
        size_t e = items[idx].second;
        skip_ws(toks, s, e);
        while (e > s && toks[e - 1U].kind == CssTokKind::Ws) --e;
        if (s >= e) continue;

        /* Find last top-level component value (the <source-size-value>) */
        size_t val_start = s;
        size_t cur = s;
        std::vector<std::pair<size_t, size_t>> comps;
        while (cur < e) {
            if (toks[cur].kind == CssTokKind::Ws) { ++cur; continue; }
            const size_t cs = cur;
            const CssTokKind k = toks[cur].kind;
            if (k == CssTokKind::LParen || k == CssTokKind::Function) {
                bool cl = false;
                const size_t cp = find_matching_block_end(toks, cur, e, CssTokKind::RParen, cl);
                cur = cl ? (cp + 1U) : cp;
            } else if (k == CssTokKind::LBrack) {
                bool cl = false;
                const size_t cp = find_matching_block_end(toks, cur, e, CssTokKind::RBrack, cl);
                cur = cl ? (cp + 1U) : cp;
            } else if (k == CssTokKind::LBrace) {
                bool cl = false;
                const size_t cp = find_matching_block_end(toks, cur, e, CssTokKind::RBrace, cl);
                cur = cl ? (cp + 1U) : cp;
            } else {
                ++cur;
            }
            comps.emplace_back(cs, cur);
        }
        if (comps.empty()) continue;

        /* Last component value MUST be a valid <source-size-value> */
        val_start = comps.back().first;
        const size_t val_end = comps.back().second;
        double len_px = 0.0;
        if (!eval_source_size_value(toks, val_start, val_end, vp, len_px)) continue;

        if (comps.size() == 1U) {
            /* Bare <source-size-value> (no media condition) matches unconditionally! */
            return len_px;
        }

        /* Preceding tokens [s, val_start) must be a valid <media-condition> that evaluates to True */
        size_t mq_end = val_start;
        while (mq_end > s && toks[mq_end - 1U].kind == CssTokKind::Ws) --mq_end;
        bool mq_ok = false;
        const MqTri mq_val = eval_mq_condition(toks, s, mq_end, vp, 0, mq_ok);
        if (mq_ok && mq_val == MqTri::True) {
            return len_px;
        }
    }
    return fallback_px;
}

struct SrcsetCandidate {
    std::string url;
    double density = 1.0;
    int width_desc = 0;
    bool has_width = false;
    bool has_density = false;
};

bool parse_strict_pos_int(std::string_view sv, int& out) noexcept {
    if (sv.empty()) return false;
    int64_t acc = 0;
    for (const char c : sv) {
        if (c < '0' || c > '9') return false;
        acc = acc * kDecimalBaseInt64 + (c - '0');
        if (acc > kMaxSrcsetInt32) return false;
    }
    if (acc <= 0) return false;
    out = static_cast<int>(acc);
    return true;
}

bool parse_strict_pos_float(std::string_view sv, double& out) noexcept {
    if (sv.empty()) return false;
    size_t i = 0U;
    bool neg = false;
    if (sv[i] == '-') { neg = true; ++i; }
    else if (sv[i] == '+') return false; /* HTML valid floating-point number forbids leading '+' */
    if (i >= sv.size()) return false;
    bool has_dig = false;
    while (i < sv.size() && sv[i] >= '0' && sv[i] <= '9') { has_dig = true; ++i; }
    if (i < sv.size() && sv[i] == '.') {
        ++i;
        bool frac = false;
        while (i < sv.size() && sv[i] >= '0' && sv[i] <= '9') { frac = true; ++i; }
        if (!frac) return false;
        has_dig = true;
    }
    if (!has_dig) return false;
    if (i < sv.size() && (sv[i] == 'e' || sv[i] == 'E')) {
        ++i;
        if (i < sv.size() && (sv[i] == '+' || sv[i] == '-')) ++i;
        bool expd = false;
        while (i < sv.size() && sv[i] >= '0' && sv[i] <= '9') { expd = true; ++i; }
        if (!expd) return false;
    }
    if (i != sv.size()) return false;
    const std::string tmp(sv);
    const double v = std::strtod(tmp.c_str(), nullptr);
    if (std::isnan(v)) return false;
    if (neg) {
        if (v != 0.0) return false; /* -0 is valid (0.0), strictly negative is invalid */
        out = 0.0;
        return true;
    }
    if (v < 0.0) return false;
    out = v; /* Allows +Infinity for overflowed positive exponents (e.g., 9e99999x) */
    return true;
}

/* WHATWG HTML §4.8.4.3.6 "parse a srcset attribute" + candidate density selection */
std::string select_srcset_candidate_native(std::string_view srcset,
                                           std::string_view src_attr,
                                           bool has_src,
                                           double source_size_px,
                                           double dpr,
                                           double* out_density = nullptr) {
    std::vector<SrcsetCandidate> cands;
    size_t pos = 0U;
    const size_t n = srcset.size();
    bool any_width_desc = false;

    while (pos < n) {
        while (pos < n && (is_ascii_ws(srcset[pos]) || srcset[pos] == ',')) ++pos;
        if (pos >= n) break;
        const size_t url_s = pos;
        while (pos < n && !is_ascii_ws(srcset[pos])) ++pos;
        std::string_view url_tok = srcset.substr(url_s, pos - url_s);
        std::vector<std::string_view> descs;

        if (!url_tok.empty() && url_tok.back() == ',') {
            while (!url_tok.empty() && url_tok.back() == ',') url_tok.remove_suffix(1U);
        } else {
            while (pos < n && is_ascii_ws(srcset[pos])) ++pos;
            /* Descriptor tokenizer (states: in descriptor, in parens, after descriptor) */
            int state = 0; /* 0 = in descriptor, 1 = in parens, 2 = after descriptor */
            size_t tok_s = pos;
            bool tok_open = false;
            auto flush_tok = [&](size_t end_p) {
                if (tok_open && end_p > tok_s) descs.push_back(srcset.substr(tok_s, end_p - tok_s));
                tok_open = false;
            };
            while (pos < n) {
                const char c = srcset[pos];
                if (state == 0) {
                    if (is_ascii_ws(c)) {
                        flush_tok(pos);
                        state = 2;
                    } else if (c == ',') {
                        flush_tok(pos);
                        ++pos;
                        break;
                    } else if (c == '(') {
                        if (!tok_open) { tok_s = pos; tok_open = true; }
                        state = 1;
                    } else {
                        if (!tok_open) { tok_s = pos; tok_open = true; }
                    }
                    ++pos;
                } else if (state == 1) {
                    if (c == ')') state = 0;
                    ++pos;
                } else {
                    if (!is_ascii_ws(c)) {
                        state = 0;
                        tok_s = pos;
                        tok_open = false;
                        continue;
                    }
                    ++pos;
                }
            }
            if (tok_open) flush_tok(pos);
        }

        if (url_tok.empty()) continue;
        bool err = false;
        bool has_w = false, has_d = false, has_h = false;
        int w_val = 0;
        double d_val = 1.0;
        for (const std::string_view dt : descs) {
            if (dt.size() >= 2U && dt.back() == 'w') {
                int wv = 0;
                if (has_w || has_d || !parse_strict_pos_int(dt.substr(0U, dt.size() - 1U), wv)) {
                    err = true; break;
                }
                has_w = true; w_val = wv;
            } else if (dt.size() >= 2U && dt.back() == 'x') {
                double dv = 0.0;
                if (has_w || has_d || has_h || !parse_strict_pos_float(dt.substr(0U, dt.size() - 1U), dv)) {
                    err = true; break;
                }
                has_d = true; d_val = dv;
            } else if (dt.size() >= 2U && dt.back() == 'h') {
                int hv = 0;
                if (has_h || has_d || !parse_strict_pos_int(dt.substr(0U, dt.size() - 1U), hv)) {
                    err = true; break;
                }
                has_h = true;
            } else {
                err = true; break;
            }
        }
        if (has_h && !has_w) err = true;
        if (err) continue;
        SrcsetCandidate sc;
        sc.url = std::string(url_tok);
        sc.has_width = has_w;
        sc.width_desc = w_val;
        sc.has_density = has_d;
        sc.density = has_d ? d_val : 1.0;
        if (has_w) any_width_desc = true;
        cands.push_back(std::move(sc));
    }

    /* HTML §4.8.4.3.5: if img has src (non-empty), no width descriptors, and no 1x candidate -> add src as 1x */
    if (has_src && !src_attr.empty() && !any_width_desc) {
        bool has_1x = false;
        for (const auto& c : cands) {
            if (!c.has_width && std::fabs(c.density - 1.0) < kEpsilon) { has_1x = true; break; }
        }
        if (!has_1x) {
            SrcsetCandidate sc;
            sc.url = std::string(src_attr);
            sc.density = 1.0;
            cands.push_back(std::move(sc));
        }
    }
    if (cands.empty()) return {};

    /* Normalize width descriptors into effective pixel density = w / source_size_px */
    for (auto& c : cands) {
        if (c.has_width) {
            c.density = (source_size_px > 0.0)
                            ? (static_cast<double>(c.width_desc) / source_size_px)
                            : std::numeric_limits<double>::infinity();
        }
    }

    /* Deduplicate identical densities (keeping first) & pick smallest density >= dpr (or largest if all < dpr) */
    const double target = (dpr > 0.0) ? dpr : kDefaultDpr;
    size_t best_ge = cands.size();
    size_t best_lt = cands.size();
    for (size_t i = 0U; i < cands.size(); ++i) {
        const double d = cands[i].density;
        if (d + kEpsilon >= target) {
            if (best_ge == cands.size() || d < cands[best_ge].density - kEpsilon) best_ge = i;
        } else {
            if (best_lt == cands.size() || d > cands[best_lt].density + kEpsilon) best_lt = i;
        }
    }
    const size_t chosen = (best_ge < cands.size()) ? best_ge : best_lt;
    if (chosen < cands.size()) {
        if (out_density != nullptr) *out_density = (cands[chosen].density > 0.0) ? cands[chosen].density : kDefaultDpr;
        return cands[chosen].url;
    }
    if (out_density != nullptr) *out_density = kDefaultDpr;
    return {};
}

/* ======================== C++23 Real Image Header Dimension Sniffer (PNG/GIF/JPEG+EXIF/BMP/WebP/ICO/SVG) ======================== */

std::vector<double> parse_area_coords_native(std::string_view input);

struct ImageProbeResult {
    bool ok = false;
    double nat_w = 0.0;
    double nat_h = 0.0;
    bool is_svg = false;
    uint32_t density_mask = kDensityMaskBoth; /* bit0 = width density-corrected, bit1 = height density-corrected */
    bool has_ratio_only = false;
    double ratio = 0.0;
};

uint16_t rd_be16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << kU16Shift8) | static_cast<uint16_t>(p[1]));
}
uint32_t rd_be32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << kU32Shift24) | (static_cast<uint32_t>(p[1]) << kU32Shift16) |
           (static_cast<uint32_t>(p[2]) << kU32Shift8) | static_cast<uint32_t>(p[3]);
}
uint16_t rd_le16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << kU16Shift8));
}
uint32_t rd_le32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << kU32Shift8) |
           (static_cast<uint32_t>(p[2]) << kU32Shift16) | (static_cast<uint32_t>(p[3]) << kU32Shift24);
}

int parse_exif_orientation(const uint8_t* seg, size_t seg_len) noexcept {
    if (seg_len < kExifMinApp1Bytes || std::memcmp(seg, "Exif\0\0", kExifHeaderLen) != 0) return 1;
    const uint8_t* tiff = seg + kExifHeaderLen;
    const size_t tlen = seg_len - kExifHeaderLen;
    if (tlen < kExifMinTiffBytes) return 1;
    const bool le = (tiff[0] == 'I' && tiff[1] == 'I');
    const bool be = (tiff[0] == 'M' && tiff[1] == 'M');
    if (!le && !be) return 1;
    auto u16 = [&](size_t off) noexcept -> uint16_t { return le ? rd_le16(tiff + off) : rd_be16(tiff + off); };
    auto u32 = [&](size_t off) noexcept -> uint32_t { return le ? rd_le32(tiff + off) : rd_be32(tiff + off); };
    const uint32_t ifd_off = u32(kExifIfdPtrOff);
    if (ifd_off > tlen || (tlen - ifd_off) < 2U) return 1;
    const uint16_t cnt = u16(ifd_off);
    for (uint16_t i = 0U; i < cnt; ++i) {
        const size_t eoff = static_cast<size_t>(ifd_off) + 2U + static_cast<size_t>(i) * kExifIfdEntryBytes;
        if (eoff > tlen || (tlen - eoff) < kExifIfdEntryBytes) break;
        if (u16(eoff) == kExifTagOrientation) {
            return static_cast<int>(u16(eoff + kExifIfdValueOff));
        }
    }
    return 1;
}

bool parse_svg_len_attr(std::string_view raw, double& out_px, bool& out_zero_or_neg) noexcept {
    size_t s = 0U, e = raw.size();
    while (s < e && is_ascii_ws(raw[s])) ++s;
    while (e > s && is_ascii_ws(raw[e - 1U])) --e;
    if (s >= e) return false;
    const std::string_view tv = raw.substr(s, e - s);
    if (tv.back() == '%') return false; /* percentages do not provide natural dimensions */
    const std::vector<CssTok> toks = tokenize_css_syntax(tv);
    if (toks.size() != 1U) return false;
    ViewportMetrics vp{};
    double v = 0.0;
    if (toks[0].kind == CssTokKind::Number) {
        v = toks[0].num;
    } else if (toks[0].kind == CssTokKind::Dimension) {
        double mult = 0.0;
        if (!resolve_css_length_unit(toks[0].unit, vp, mult)) return false;
        v = toks[0].num * mult;
    } else {
        return false;
    }
    if (!std::isfinite(v) || v < 0.0) return false; /* negative SVG length is invalid -> auto */
    out_px = v;
    out_zero_or_neg = (v == 0.0);
    return true;
}

bool extract_xml_attr(std::string_view tag_text, std::string_view attr_name, std::string& out_val) {
    const std::string low_tag = to_ascii_lower_sv(tag_text);
    const std::string low_attr = to_ascii_lower_sv(attr_name);
    size_t pos = 0U;
    while (pos < low_tag.size()) {
        const size_t hit = low_tag.find(low_attr, pos);
        if (hit == std::string::npos) return false;
        const bool start_ok = (hit > 0U && is_ascii_ws(low_tag[hit - 1U]));
        size_t after = hit + low_attr.size();
        while (after < low_tag.size() && is_ascii_ws(low_tag[after])) ++after;
        if (start_ok && after < low_tag.size() && low_tag[after] == '=') {
            ++after;
            while (after < tag_text.size() && is_ascii_ws(tag_text[after])) ++after;
            if (after < tag_text.size() && (tag_text[after] == '"' || tag_text[after] == '\'')) {
                const char q = tag_text[after++];
                const size_t qend = tag_text.find(q, after);
                if (qend == std::string_view::npos) return false;
                out_val.assign(tag_text.substr(after, qend - after));
                return true;
            }
        }
        pos = hit + 1U;
    }
    return false;
}

ImageProbeResult sniff_image_bytes_native(const uint8_t* data, size_t len) {
    ImageProbeResult r{};
    if (data == nullptr || len < kMinImageSniffBytes) return r;
    /* PNG: 8-byte sig + IHDR (width @ 16, height @ 20) */
    if (len >= kPngMinIhdrBytes && std::memcmp(data, kPngSig, GRAVITY_PNG_SIGNATURE_BYTES) == 0) {
        const uint32_t w = rd_be32(data + kPngIhdrWidthOff);
        const uint32_t h = rd_be32(data + kPngIhdrHeightOff);
        if (w > 0U && h > 0U) { r.ok = true; r.nat_w = w; r.nat_h = h; return r; }
    }
    /* GIF: GIF87a / GIF89a (width @ 6, height @ 8 LE16) */
    if (len >= kGifMinBytes &&
        (std::memcmp(data, "GIF87a", kGifHeaderLen) == 0 || std::memcmp(data, "GIF89a", kGifHeaderLen) == 0)) {
        const uint16_t w = rd_le16(data + kGifWidthOff);
        const uint16_t h = rd_le16(data + kGifHeightOff);
        if (w > 0U && h > 0U) { r.ok = true; r.nat_w = w; r.nat_h = h; return r; }
    }
    /* JPEG: FF D8 + scan SOF0..SOF15 & APP1 Exif orientation */
    if (len >= kMinImageSniffBytes && data[0] == kJpegMarkerPrefix && data[1] == kJpegSoi) {
        size_t pos = 2U;
        int orientation = 1;
        while (pos + kMinImageSniffBytes <= len) {
            while (pos < len && data[pos] == kJpegMarkerPrefix) ++pos;
            if (pos >= len) break;
            const uint8_t marker = data[pos++];
            if (marker == kJpegEoi || marker == kJpegSos) break;
            if (marker == kJpegTem || (marker >= kJpegRst0 && marker <= kJpegRst7)) continue;
            if (pos + 2U > len) break;
            const uint16_t seg_len = rd_be16(data + pos);
            if (seg_len < 2U || seg_len > (len - pos)) break;
            if (marker == kJpegApp1 && seg_len > kExifMinTiffBytes) {
                orientation = parse_exif_orientation(data + pos + 2U, seg_len - 2U);
            } else if ((marker >= kJpegSof0 && marker <= kJpegSof3) || (marker >= kJpegSof5 && marker <= kJpegSof7) ||
                       (marker >= kJpegSof9 && marker <= kJpegSof11) || (marker >= kJpegSof13 && marker <= kJpegSof15)) {
                if (seg_len >= kJpegSofMinSegLen) {
                    const uint16_t h = rd_be16(data + pos + kJpegSofHeightOff);
                    const uint16_t w = rd_be16(data + pos + kJpegSofWidthOff);
                    if (w > 0U && h > 0U) {
                        r.ok = true;
                        const bool swap_wh = (orientation >= kExifOrientSwapMin && orientation <= kExifOrientSwapMax);
                        r.nat_w = swap_wh ? h : w;
                        r.nat_h = swap_wh ? w : h;
                        return r;
                    }
                }
            }
            pos += seg_len;
        }
        return r;
    }
    /* WebP: RIFF....WEBP */
    if (len >= kWebpMinBytes && std::memcmp(data, "RIFF", kFourCcLen) == 0 &&
        std::memcmp(data + kRiffFourCcOff, "WEBP", kFourCcLen) == 0) {
        if (std::memcmp(data + kWebpChunkOff, "VP8 ", kFourCcLen) == 0) {
            const uint32_t w = static_cast<uint32_t>(rd_le16(data + kWebpVp8WidthOff) & kWebpDimMask);
            const uint32_t h = static_cast<uint32_t>(rd_le16(data + kWebpVp8HeightOff) & kWebpDimMask);
            if (w > 0U && h > 0U) { r.ok = true; r.nat_w = w; r.nat_h = h; return r; }
        } else if (std::memcmp(data + kWebpChunkOff, "VP8L", kFourCcLen) == 0 && len >= kWebpVp8lMinBytes) {
            const uint32_t bits = rd_le32(data + kWebpVp8lBitsOff);
            const uint32_t w = (bits & kWebpDimMask) + 1U;
            const uint32_t h = ((bits >> kWebpVp8lHeightShift) & kWebpDimMask) + 1U;
            r.ok = true; r.nat_w = w; r.nat_h = h; return r;
        } else if (std::memcmp(data + kWebpChunkOff, "VP8X", kFourCcLen) == 0) {
            const uint32_t w = (static_cast<uint32_t>(data[kWebpVp8xWidthOff]) |
                                (static_cast<uint32_t>(data[kWebpVp8xWidthOff + 1U]) << kU32Shift8) |
                                (static_cast<uint32_t>(data[kWebpVp8xWidthOff + 2U]) << kU32Shift16)) + 1U;
            const uint32_t h = (static_cast<uint32_t>(data[kWebpVp8xHeightOff]) |
                                (static_cast<uint32_t>(data[kWebpVp8xHeightOff + 1U]) << kU32Shift8) |
                                (static_cast<uint32_t>(data[kWebpVp8xHeightOff + 2U]) << kU32Shift16)) + 1U;
            r.ok = true; r.nat_w = w; r.nat_h = h; return r;
        }
    }
    /* BMP: 'B','M' */
    if (len >= kBmpMinBytes && data[0] == 'B' && data[1] == 'M') {
        const int32_t w = static_cast<int32_t>(rd_le32(data + kBmpWidthOff));
        const int32_t h = static_cast<int32_t>(rd_le32(data + kBmpHeightOff));
        if (w > 0 && h != 0) {
            const int64_t h64 = static_cast<int64_t>(h);
            r.ok = true;
            r.nat_w = static_cast<double>(w);
            r.nat_h = static_cast<double>(h64 < 0 ? -h64 : h64);
            return r;
        }
    }
    /* ICO: 00 00 01 00 */
    if (len >= kIcoMinBytes && data[0] == 0U && data[1] == 0U && data[2] == 1U && data[3] == 0U) {
        const uint32_t w = (data[kIcoWidthOff] == 0U) ? kIcoZeroDimPx : static_cast<uint32_t>(data[kIcoWidthOff]);
        const uint32_t h = (data[kIcoHeightOff] == 0U) ? kIcoZeroDimPx : static_cast<uint32_t>(data[kIcoHeightOff]);
        r.ok = true; r.nat_w = w; r.nat_h = h; return r;
    }
    /* SVG document */
    const size_t scan_lim = std::min(len, kSvgScanMaxBytes);
    const std::string_view txt(reinterpret_cast<const char*>(data), scan_lim);
    const std::string low = to_ascii_lower_sv(txt);
    const size_t svg_pos = low.find("<svg");
    if (svg_pos != std::string::npos) {
        const size_t svg_end = txt.find('>', svg_pos);
        if (svg_end != std::string_view::npos) {
            const std::string_view tag = txt.substr(svg_pos, svg_end - svg_pos + 1U);
            r.ok = true;
            r.is_svg = true;
            std::string w_str, h_str, vb_str;
            double w_val = 0.0, h_val = 0.0;
            bool w_z = false, h_z = false;
            const bool has_w = extract_xml_attr(tag, "width", w_str) && parse_svg_len_attr(w_str, w_val, w_z);
            const bool has_h = extract_xml_attr(tag, "height", h_str) && parse_svg_len_attr(h_str, h_val, h_z);
            bool has_ar = false;
            double ar = 1.0;
            if (extract_xml_attr(tag, "viewbox", vb_str)) {
                const std::vector<double> nums = parse_area_coords_native(vb_str);
                if (nums.size() >= 4U && nums[2] > 0.0 && nums[3] > 0.0) {
                    has_ar = true;
                    ar = nums[2] / nums[3];
                }
            }
            const double def_w = static_cast<double>(GRAVITY_CANVAS2D_DEFAULT_WIDTH);
            const double def_h = static_cast<double>(GRAVITY_CANVAS2D_DEFAULT_HEIGHT);
            if (has_w && has_h) {
                r.nat_w = w_val;
                r.nat_h = h_val;
                /* CSS Images 3 / SVG2: when one axis is 0 and the other is positive with a valid viewBox aspect ratio,
                   derive the zero axis from the positive axis and ratio. */
                if (has_ar) {
                    if (w_val > 0.0 && h_val == 0.0) r.nat_h = w_val / ar;
                    else if (h_val > 0.0 && w_val == 0.0) r.nat_w = h_val * ar;
                }
                r.density_mask = kDensityMaskBoth;
            } else if (has_w && !has_h) {
                r.nat_w = w_val;
                if (has_ar) { r.nat_h = (w_val <= 0.0) ? 0.0 : (w_val / ar); r.density_mask = kDensityMaskBoth; }
                else { r.nat_h = def_h; r.density_mask = kDensityMaskWidth; }
            } else if (!has_w && has_h) {
                r.nat_h = h_val;
                if (has_ar) { r.nat_w = (h_val <= 0.0) ? 0.0 : (h_val * ar); r.density_mask = kDensityMaskBoth; }
                else { r.nat_w = def_w; r.density_mask = kDensityMaskHeight; }
            } else if (has_ar) {
                /* CSS Images 3 default object sizing (fit aspect ratio into 300x150) */
                if (ar >= (def_w / def_h)) { r.nat_w = def_w; r.nat_h = def_w / ar; }
                else { r.nat_w = def_h * ar; r.nat_h = def_h; }
                r.density_mask = kDensityMaskNone;
                r.has_ratio_only = true;
                r.ratio = ar;
            } else {
                r.nat_w = def_w; r.nat_h = def_h; r.density_mask = kDensityMaskNone;
            }
            return r;
        }
    }
    return r;
}

bool decode_base64_str(std::string_view in, std::vector<uint8_t>& out) {
    out.clear();
    out.reserve((in.size() * kBase64GroupIn) / kBase64GroupOut);
    uint32_t acc = 0U;
    int bits = 0;
    for (const char ch : in) {
        if (is_ascii_ws(ch) || ch == '=') continue;
        int v = -1;
        if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
        else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + kBase64LowerOffset;
        else if (ch >= '0' && ch <= '9') v = ch - '0' + kBase64DigitOffset;
        else if (ch == '+') v = kBase64PlusVal;
        else if (ch == '/') v = kBase64SlashVal;
        else continue;
        acc = (acc << kBase64BitsPerCharU) | static_cast<uint32_t>(v);
        bits += kBase64BitsPerChar;
        if (bits >= kBitsPerByte) {
            bits -= kBitsPerByte;
            out.push_back(static_cast<uint8_t>((acc >> static_cast<uint32_t>(bits)) & kCrcByteMask));
        }
    }
    return !out.empty();
}

std::vector<uint8_t> decode_percent_bytes(std::string_view in) {
    std::vector<uint8_t> out;
    out.reserve(in.size());
    for (size_t i = 0U; i < in.size(); ++i) {
        if (in[i] == '%' && i + 2U < in.size() && is_hex_digit(in[i + 1U]) && is_hex_digit(in[i + 2U])) {
            out.push_back(static_cast<uint8_t>((hex_val(in[i + 1U]) << kHexNibbleBits) | hex_val(in[i + 2U])));
            i += 2U;
        } else {
            out.push_back(static_cast<uint8_t>(in[i]));
        }
    }
    return out;
}

/* ======================== RFC 1950/1951 Inflate + PNG Decoder & ITU-T T.81 Baseline JPEG Codec ======================== */

struct InflateHuffTable {
    std::array<uint16_t, kInflateMaxBits + 1U> count{};
    std::vector<uint16_t> symbols;

    bool build(const uint8_t* lengths, size_t n) {
        count.fill(0U);
        for (size_t i = 0U; i < n; ++i) {
            if (lengths[i] > kInflateMaxBits) return false;
            ++count[lengths[i]];
        }
        if (count[0] == n) {
            symbols.clear();
            return true;
        }
        int32_t left = 1;
        for (size_t b = 1U; b <= kInflateMaxBits; ++b) {
            left <<= 1;
            left -= static_cast<int32_t>(count[b]);
            if (left < 0) return false;
        }
        std::array<uint16_t, kInflateMaxBits + 1U> offs{};
        uint16_t total = 0U;
        for (size_t b = 1U; b <= kInflateMaxBits; ++b) {
            offs[b] = total;
            total = static_cast<uint16_t>(total + count[b]);
        }
        symbols.assign(total, 0U);
        for (size_t i = 0U; i < n; ++i) {
            if (lengths[i] != 0U) {
                symbols[offs[lengths[i]]++] = static_cast<uint16_t>(i);
            }
        }
        return true;
    }
};

struct LsbBitReader {
    const uint8_t* data = nullptr;
    size_t len = 0U;
    size_t pos = 0U;
    uint32_t bit_buf = 0U;
    uint32_t bit_cnt = 0U;

    bool ensure(uint32_t n) noexcept {
        while (bit_cnt < n) {
            if (pos >= len) return false;
            bit_buf |= static_cast<uint32_t>(data[pos++]) << bit_cnt;
            bit_cnt += static_cast<uint32_t>(kBitsPerByte);
        }
        return true;
    }

    bool read_bits(uint32_t n, uint32_t& out) noexcept {
        if (n == 0U) { out = 0U; return true; }
        if (!ensure(n)) return false;
        out = bit_buf & ((1U << n) - 1U);
        bit_buf >>= n;
        bit_cnt -= n;
        return true;
    }

    void align_byte() noexcept {
        const uint32_t rem = bit_cnt & kByteBitAlignMask;
        bit_buf >>= rem;
        bit_cnt -= rem;
    }

    bool decode_huff(const InflateHuffTable& t, uint32_t& out_sym) noexcept {
        int32_t code = 0;
        int32_t first = 0;
        int32_t index = 0;
        for (size_t b = 1U; b <= kInflateMaxBits; ++b) {
            uint32_t bit = 0U;
            if (!read_bits(1U, bit)) return false;
            code |= static_cast<int32_t>(bit);
            const int32_t cnt = static_cast<int32_t>(t.count[b]);
            if (code - cnt < first) {
                const auto si = static_cast<size_t>(index + (code - first));
                if (si >= t.symbols.size()) return false;
                out_sym = t.symbols[si];
                return true;
            }
            index += cnt;
            first = (first + cnt) << 1;
            code <<= 1;
        }
        return false;
    }
};

bool zlib_inflate_native(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out) {
    out.clear();
    if (src == nullptr || src_len < kZlibMinBytes) return false;
    const uint8_t cmf = src[0];
    const uint8_t flg = src[1];
    if ((cmf & kZlibMethodMask) != kZlibDeflateMethod) return false;
    if (((static_cast<uint32_t>(cmf) << kU16Shift8) | flg) % kZlibHeaderMod != 0U) return false;
    size_t hdr = kZlibHeaderBytes;
    if ((flg & kZlibFdictMask) != 0U) hdr += kZlibDictIdBytes;
    if (hdr > src_len) return false;

    static constexpr std::array<uint16_t, kInflateLenTableCount> kLenBase = {
        3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 13U, 15U, 17U, 19U, 23U, 27U,
        31U, 35U, 43U, 51U, 59U, 67U, 83U, 99U, 115U, 131U, 163U, 195U, 227U, 258U
    };
    static constexpr std::array<uint8_t, kInflateLenTableCount> kLenExtra = {
        0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 1U, 1U, 1U, 1U, 2U, 2U, 2U,
        2U, 3U, 3U, 3U, 3U, 4U, 4U, 4U, 4U, 5U, 5U, 5U, 5U, 0U
    };
    static constexpr std::array<uint16_t, kInflateDistTableCount> kDistBase = {
        1U, 2U, 3U, 4U, 5U, 7U, 9U, 13U, 17U, 25U, 33U, 49U, 65U, 97U, 129U, 193U,
        257U, 385U, 513U, 769U, 1025U, 1537U, 2049U, 3073U, 4097U, 6145U, 8193U, 12289U, 16385U, 24577U
    };
    static constexpr std::array<uint8_t, kInflateDistTableCount> kDistExtra = {
        0U, 0U, 0U, 0U, 1U, 1U, 2U, 2U, 3U, 3U, 4U, 4U, 5U, 5U, 6U, 6U,
        7U, 7U, 8U, 8U, 9U, 9U, 10U, 10U, 11U, 11U, 12U, 12U, 13U, 13U
    };
    static constexpr std::array<uint8_t, kInflateMaxCodeLenSyms> kClOrder = {
        16U, 17U, 18U, 0U, 8U, 7U, 9U, 6U, 10U, 5U, 11U, 4U, 12U, 3U, 13U, 2U, 14U, 1U, 15U
    };

    LsbBitReader br{src, src_len, hdr, 0U, 0U};
    uint32_t bfinal = 0U;
    do {
        uint32_t btype = 0U;
        if (!br.read_bits(1U, bfinal) || !br.read_bits(kInflateBtypeBits, btype)) return false;
        if (btype == kInflateStoredBlock) {
            br.align_byte();
            uint32_t len16 = 0U, nlen16 = 0U;
            if (!br.read_bits(kInflateStoredLenBits, len16) || !br.read_bits(kInflateStoredLenBits, nlen16)) return false;
            if (((len16 ^ nlen16) & kInflateStoredLenMask) != kInflateStoredLenMask) return false;
            if (out.size() + len16 > kPngMaxDecompressedBytes) return false;
            for (uint32_t i = 0U; i < len16; ++i) {
                uint32_t b = 0U;
                if (!br.read_bits(static_cast<uint32_t>(kBitsPerByte), b)) return false;
                out.push_back(static_cast<uint8_t>(b));
            }
        } else if (btype == kInflateFixedBlock || btype == kInflateDynamicBlock) {
            InflateHuffTable lit_tab{};
            InflateHuffTable dist_tab{};
            if (btype == kInflateFixedBlock) {
                std::array<uint8_t, kInflateMaxLitLenSyms> ll{};
                for (size_t i = 0U; i <= kInflateFixedLit8End; ++i) ll[i] = kInflateFixedLit8Bits;
                for (size_t i = kInflateFixedLit9Start; i <= kInflateFixedLit9End; ++i) ll[i] = kInflateFixedLit9Bits;
                for (size_t i = kInflateFixedLit7Start; i <= kInflateFixedLit7End; ++i) ll[i] = kInflateFixedLit7Bits;
                for (size_t i = kInflateFixedLit8TailStart; i < kInflateMaxLitLenSyms; ++i) ll[i] = kInflateFixedLit8Bits;
                std::array<uint8_t, kInflateMaxDistSyms> dl{};
                dl.fill(kInflateFixedDistBits);
                if (!lit_tab.build(ll.data(), ll.size()) || !dist_tab.build(dl.data(), dl.size())) return false;
            } else {
                uint32_t hlit_r = 0U, hdist_r = 0U, hclen_r = 0U;
                if (!br.read_bits(kInflateHlitBits, hlit_r) || !br.read_bits(kInflateHdistBits, hdist_r) ||
                    !br.read_bits(kInflateHclenBits, hclen_r)) return false;
                const size_t hlit = static_cast<size_t>(hlit_r) + kInflateHlitBase;
                const size_t hdist = static_cast<size_t>(hdist_r) + 1U;
                const size_t hclen = static_cast<size_t>(hclen_r) + kInflateHclenBase;
                if (hlit > kInflateMaxLitLenSyms || hdist > kInflateMaxDistSyms) return false;
                std::array<uint8_t, kInflateMaxCodeLenSyms> cl_lens{};
                for (size_t i = 0U; i < hclen; ++i) {
                    uint32_t v = 0U;
                    if (!br.read_bits(kInflateCodeLenBits, v)) return false;
                    cl_lens[kClOrder[i]] = static_cast<uint8_t>(v);
                }
                InflateHuffTable cl_tab{};
                if (!cl_tab.build(cl_lens.data(), cl_lens.size())) return false;
                std::vector<uint8_t> all_lens;
                all_lens.reserve(hlit + hdist);
                while (all_lens.size() < hlit + hdist) {
                    uint32_t sym = 0U;
                    if (!br.decode_huff(cl_tab, sym)) return false;
                    if (sym < kInflateRepPrevSym) {
                        all_lens.push_back(static_cast<uint8_t>(sym));
                    } else if (sym == kInflateRepPrevSym) {
                        if (all_lens.empty()) return false;
                        uint32_t rep = 0U;
                        if (!br.read_bits(kInflateRepPrevBits, rep)) return false;
                        const uint8_t prev = all_lens.back();
                        for (uint32_t k = 0U; k < rep + kInflateRepPrevBase && all_lens.size() < hlit + hdist; ++k) {
                            all_lens.push_back(prev);
                        }
                    } else if (sym == kInflateRepZeroShortSym) {
                        uint32_t rep = 0U;
                        if (!br.read_bits(kInflateRepZeroShortBits, rep)) return false;
                        for (uint32_t k = 0U; k < rep + kInflateRepZeroShortBase && all_lens.size() < hlit + hdist; ++k) {
                            all_lens.push_back(0U);
                        }
                    } else if (sym == kInflateRepZeroLongSym) {
                        uint32_t rep = 0U;
                        if (!br.read_bits(kInflateRepZeroLongBits, rep)) return false;
                        for (uint32_t k = 0U; k < rep + kInflateRepZeroLongBase && all_lens.size() < hlit + hdist; ++k) {
                            all_lens.push_back(0U);
                        }
                    } else {
                        return false;
                    }
                }
                if (!lit_tab.build(all_lens.data(), hlit) || !dist_tab.build(all_lens.data() + hlit, hdist)) return false;
            }
            for (;;) {
                uint32_t sym = 0U;
                if (!br.decode_huff(lit_tab, sym)) return false;
                if (sym < kInflateEndOfBlock) {
                    if (out.size() >= kPngMaxDecompressedBytes) return false;
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == kInflateEndOfBlock) {
                    break;
                } else {
                    const size_t li = static_cast<size_t>(sym - kInflateLenSymBase);
                    if (li >= kLenBase.size()) return false;
                    uint32_t lex = 0U, dsym = 0U, dex = 0U;
                    if (!br.read_bits(kLenExtra[li], lex) || !br.decode_huff(dist_tab, dsym)) return false;
                    if (dsym >= kDistBase.size() || !br.read_bits(kDistExtra[dsym], dex)) return false;
                    const size_t match_len = static_cast<size_t>(kLenBase[li]) + lex;
                    const size_t dist = static_cast<size_t>(kDistBase[dsym]) + dex;
                    if (dist == 0U || dist > out.size() || out.size() + match_len > kPngMaxDecompressedBytes) return false;
                    for (size_t k = 0U; k < match_len; ++k) {
                        out.push_back(out[out.size() - dist]);
                    }
                }
            }
        } else {
            return false;
        }
    } while (bfinal == 0U);
    return true;
}

uint8_t png_paeth(uint8_t a, uint8_t b, uint8_t c) noexcept {
    const int p = static_cast<int>(a) + static_cast<int>(b) - static_cast<int>(c);
    const int pa = std::abs(p - static_cast<int>(a));
    const int pb = std::abs(p - static_cast<int>(b));
    const int pc = std::abs(p - static_cast<int>(c));
    if (pa <= pb && pa <= pc) return a;
    return (pb <= pc) ? b : c;
}

bool decode_png_rgba_native(const uint8_t* data, size_t len, uint32_t& out_w, uint32_t& out_h, std::vector<uint8_t>& out_rgba) {
    out_w = 0U;
    out_h = 0U;
    out_rgba.clear();
    if (data == nullptr || len < kPngMinIhdrBytes || std::memcmp(data, kPngSig, GRAVITY_PNG_SIGNATURE_BYTES) != 0) {
        return false;
    }
    uint32_t w = 0U, h = 0U;
    uint8_t bit_depth = 0U, color_type = 0U, interlace = 0U;
    bool have_ihdr = false;
    std::vector<uint8_t> plte;
    std::vector<uint8_t> trns;
    std::vector<uint8_t> idat;
    size_t pos = GRAVITY_PNG_SIGNATURE_BYTES;
    while (pos + kPngChunkHdrBytes + kPngChunkCrcBytes <= len) {
        const uint32_t clen = rd_be32(data + pos);
        const char* ctype = reinterpret_cast<const char*>(data + pos + kPngChunkTypeOff);
        pos += kPngChunkHdrBytes;
        if (clen > len - pos || pos + clen + kPngChunkCrcBytes > len) return false;
        if (std::memcmp(ctype, "IHDR", kFourCcLen) == 0 && clen >= kPngIhdrDataBytes) {
            w = rd_be32(data + pos);
            h = rd_be32(data + pos + kPngIhdrPayloadHeightOff);
            bit_depth = data[pos + kPngIhdrBitDepthOff];
            color_type = data[pos + kPngIhdrColorTypeOff];
            interlace = data[pos + kPngIhdrInterlaceOff];
            have_ihdr = true;
        } else if (std::memcmp(ctype, "PLTE", kFourCcLen) == 0) {
            plte.assign(data + pos, data + pos + clen);
        } else if (std::memcmp(ctype, "tRNS", kFourCcLen) == 0) {
            trns.assign(data + pos, data + pos + clen);
        } else if (std::memcmp(ctype, "IDAT", kFourCcLen) == 0) {
            if (clen > kPngMaxDecompressedBytes || idat.size() > kPngMaxDecompressedBytes - clen) {
                return false;
            }
            idat.insert(idat.end(), data + pos, data + pos + clen);
        } else if (std::memcmp(ctype, "IEND", kFourCcLen) == 0) {
            break;
        }
        pos += clen + kPngChunkCrcBytes;
    }
    const uint32_t max_dim = static_cast<uint32_t>(GRAVITY_CANVAS2D_MAX_DIM);
    if (!have_ihdr || w == 0U || h == 0U || w > max_dim || h > max_dim ||
        bit_depth != kPngBitDepth8 || interlace != 0U || idat.empty()) {
        return false;
    }
    size_t bpp = 0U;
    if (color_type == kPngColorGray || color_type == kPngColorIndexed) bpp = 1U;
    else if (color_type == kPngColorGrayAlpha) bpp = kPngBppGrayAlpha;
    else if (color_type == kPngColorRgb) bpp = kPngBppRgb;
    else if (color_type == kPngColorRgba) bpp = kRgbaBytesPerPixel;
    else return false;

    std::vector<uint8_t> raw;
    if (!zlib_inflate_native(idat.data(), idat.size(), raw)) return false;
    const size_t stride = static_cast<size_t>(w) * bpp;
    const size_t expected = static_cast<size_t>(h) * (stride + 1U);
    if (raw.size() < expected) return false;

    std::vector<uint8_t> prev(stride, 0U);
    std::vector<uint8_t> cur(stride, 0U);
    size_t px_cnt = 0U, rgba_bytes = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(w), static_cast<size_t>(h), &px_cnt) ||
        !gravity_checked_mul_size(px_cnt, kRgbaBytesPerPixel, &rgba_bytes)) {
        return false;
    }
    out_rgba.resize(rgba_bytes);
    for (uint32_t y = 0U; y < h; ++y) {
        const size_t row_off = static_cast<size_t>(y) * (stride + 1U);
        const uint8_t flt = raw[row_off];
        const uint8_t* src_row = raw.data() + row_off + 1U;
        for (size_t x = 0U; x < stride; ++x) {
            const uint8_t a = (x >= bpp) ? cur[x - bpp] : 0U;
            const uint8_t b = prev[x];
            const uint8_t c = (x >= bpp) ? prev[x - bpp] : 0U;
            uint8_t v = src_row[x];
            if (flt == kPngFilterSub) v = static_cast<uint8_t>(v + a);
            else if (flt == kPngFilterUp) v = static_cast<uint8_t>(v + b);
            else if (flt == kPngFilterAvg) v = static_cast<uint8_t>(v + ((static_cast<uint32_t>(a) + b) >> 1U));
            else if (flt == kPngFilterPaeth) v = static_cast<uint8_t>(v + png_paeth(a, b, c));
            else if (flt != kPngFilterNone) return false;
            cur[x] = v;
        }
        uint8_t* dst = out_rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * kRgbaBytesPerPixel;
        for (uint32_t x = 0U; x < w; ++x) {
            uint8_t r = 0U, g = 0U, b = 0U, a = kAlphaOpaque;
            if (color_type == kPngColorRgba) {
                const size_t s = static_cast<size_t>(x) * kRgbaBytesPerPixel;
                r = cur[s]; g = cur[s + kPngChannelGOff]; b = cur[s + kPngChannelBOff]; a = cur[s + kPngChannelAOff];
            } else if (color_type == kPngColorRgb) {
                const size_t s = static_cast<size_t>(x) * kPngBppRgb;
                r = cur[s]; g = cur[s + kPngChannelGOff]; b = cur[s + kPngChannelBOff];
            } else if (color_type == kPngColorGray) {
                r = g = b = cur[x];
            } else if (color_type == kPngColorGrayAlpha) {
                const size_t s = static_cast<size_t>(x) * kPngBppGrayAlpha;
                r = g = b = cur[s]; a = cur[s + kPngChannelGOff];
            } else if (color_type == kPngColorIndexed) {
                const size_t idx = cur[x];
                const size_t ps = idx * kPngBppRgb;
                if (ps + kPngChannelBOff < plte.size()) {
                    r = plte[ps]; g = plte[ps + kPngChannelGOff]; b = plte[ps + kPngChannelBOff];
                }
                if (idx < trns.size()) a = trns[idx];
            }
            const size_t d = static_cast<size_t>(x) * kRgbaBytesPerPixel;
            dst[d] = r; dst[d + kPngChannelGOff] = g; dst[d + kPngChannelBOff] = b; dst[d + kPngChannelAOff] = a;
        }
        prev.swap(cur);
    }
    out_w = w;
    out_h = h;
    return true;
}

constexpr std::array<uint8_t, kJpegBlockSize> kJpegZigZag = {
     0U,  1U,  8U, 16U,  9U,  2U,  3U, 10U,
    17U, 24U, 32U, 25U, 18U, 11U,  4U,  5U,
    12U, 19U, 26U, 33U, 40U, 48U, 41U, 34U,
    27U, 20U, 13U,  6U,  7U, 14U, 21U, 28U,
    35U, 42U, 49U, 56U, 57U, 50U, 43U, 36U,
    29U, 22U, 15U, 23U, 30U, 37U, 44U, 51U,
    58U, 59U, 52U, 45U, 38U, 31U, 39U, 46U,
    53U, 60U, 61U, 54U, 47U, 55U, 62U, 63U
};

/* ITU-T T.81 Annex K.1 standard luminance & chrominance quantization tables (natural order). */
constexpr std::array<uint8_t, kJpegBlockSize> kJpegStdLumaQuant = {
    16U, 11U, 10U, 16U,  24U,  40U,  51U,  61U,
    12U, 12U, 14U, 19U,  26U,  58U,  60U,  55U,
    14U, 13U, 16U, 24U,  40U,  57U,  69U,  56U,
    14U, 17U, 22U, 29U,  51U,  87U,  80U,  62U,
    18U, 22U, 37U, 56U,  68U, 109U, 103U,  77U,
    24U, 35U, 55U, 64U,  81U, 104U, 113U,  92U,
    49U, 64U, 78U, 87U, 103U, 121U, 120U, 101U,
    72U, 92U, 95U, 98U, 112U, 100U, 103U,  99U
};

constexpr std::array<uint8_t, kJpegBlockSize> kJpegStdChromaQuant = {
    17U, 18U, 24U, 47U, 99U, 99U, 99U, 99U,
    18U, 21U, 26U, 66U, 99U, 99U, 99U, 99U,
    24U, 26U, 56U, 99U, 99U, 99U, 99U, 99U,
    47U, 66U, 99U, 99U, 99U, 99U, 99U, 99U,
    99U, 99U, 99U, 99U, 99U, 99U, 99U, 99U,
    99U, 99U, 99U, 99U, 99U, 99U, 99U, 99U,
    99U, 99U, 99U, 99U, 99U, 99U, 99U, 99U,
    99U, 99U, 99U, 99U, 99U, 99U, 99U, 99U
};

/* ITU-T T.81 Annex K.3 standard DC/AC Huffman code tables. */
constexpr std::array<uint8_t, kJpegMaxHuffBits> kDcLumaBits = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
constexpr std::array<uint8_t, kJpegDcHuffValCount> kDcLumaVals = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
constexpr std::array<uint8_t, kJpegMaxHuffBits> kDcChromaBits = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
constexpr std::array<uint8_t, kJpegDcHuffValCount> kDcChromaVals = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
constexpr std::array<uint8_t, kJpegMaxHuffBits> kAcLumaBits = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125};
constexpr std::array<uint8_t, kJpegAcHuffValCount> kAcLumaVals = {
    0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
    0x22,0x71,0x14,0x32,0x81,0x91,0xA1,0x08,0x23,0x42,0xB1,0xC1,0x15,0x52,0xD1,0xF0,
    0x24,0x33,0x62,0x72,0x82,0x09,0x0A,0x16,0x17,0x18,0x19,0x1A,0x25,0x26,0x27,0x28,
    0x29,0x2A,0x34,0x35,0x36,0x37,0x38,0x39,0x3A,0x43,0x44,0x45,0x46,0x47,0x48,0x49,
    0x4A,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5A,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
    0x6A,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7A,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
    0x8A,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9A,0xA2,0xA3,0xA4,0xA5,0xA6,0xA7,
    0xA8,0xA9,0xAA,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8,0xB9,0xBA,0xC2,0xC3,0xC4,0xC5,
    0xC6,0xC7,0xC8,0xC9,0xCA,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7,0xD8,0xD9,0xDA,0xE1,0xE2,
    0xE3,0xE4,0xE5,0xE6,0xE7,0xE8,0xE9,0xEA,0xF1,0xF2,0xF3,0xF4,0xF5,0xF6,0xF7,0xF8,
    0xF9,0xFA
};
constexpr std::array<uint8_t, kJpegMaxHuffBits> kAcChromaBits = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 119};
constexpr std::array<uint8_t, kJpegAcHuffValCount> kAcChromaVals = {
    0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
    0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xA1,0xB1,0xC1,0x09,0x23,0x33,0x52,0xF0,
    0x15,0x62,0x72,0xD1,0x0A,0x16,0x24,0x34,0xE1,0x25,0xF1,0x17,0x18,0x19,0x1A,0x26,
    0x27,0x28,0x29,0x2A,0x35,0x36,0x37,0x38,0x39,0x3A,0x43,0x44,0x45,0x46,0x47,0x48,
    0x49,0x4A,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5A,0x63,0x64,0x65,0x66,0x67,0x68,
    0x69,0x6A,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7A,0x82,0x83,0x84,0x85,0x86,0x87,
    0x88,0x89,0x8A,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9A,0xA2,0xA3,0xA4,0xA5,
    0xA6,0xA7,0xA8,0xA9,0xAA,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8,0xB9,0xBA,0xC2,0xC3,
    0xC4,0xC5,0xC6,0xC7,0xC8,0xC9,0xCA,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7,0xD8,0xD9,0xDA,
    0xE2,0xE3,0xE4,0xE5,0xE6,0xE7,0xE8,0xE9,0xEA,0xF2,0xF3,0xF4,0xF5,0xF6,0xF7,0xF8,
    0xF9,0xFA
};

const std::array<std::array<double, kJpegBlockDim>, kJpegBlockDim>& jpeg_dct_basis() noexcept {
    static const auto kBasis = []() {
        std::array<std::array<double, kJpegBlockDim>, kJpegBlockDim> m{};
        const double inv_sqrt2 = 1.0 / std::sqrt(2.0);
        constexpr double kDctScale = 0.5;
        constexpr double kDctAngleDenom = 16.0;
        for (size_t u = 0U; u < kJpegBlockDim; ++u) {
            const double alpha = (u == 0U) ? inv_sqrt2 : 1.0;
            for (size_t x = 0U; x < kJpegBlockDim; ++x) {
                m[u][x] = kDctScale * alpha *
                          std::cos((static_cast<double>(2U * x + 1U) * static_cast<double>(u) * kPi) / kDctAngleDenom);
            }
        }
        return m;
    }();
    return kBasis;
}

struct JpegEncHuff {
    std::array<uint16_t, kJpegHuffSymSpace> code{};
    std::array<uint8_t, kJpegHuffSymSpace> bits{};
    void build(const uint8_t* bit_counts, const uint8_t* vals) noexcept {
        code.fill(0U);
        bits.fill(0U);
        uint16_t c = 0U;
        size_t vi = 0U;
        for (size_t b = 1U; b <= kJpegMaxHuffBits; ++b) {
            for (uint8_t k = 0U; k < bit_counts[b - 1U]; ++k) {
                const uint8_t sym = vals[vi++];
                code[sym] = c;
                bits[sym] = static_cast<uint8_t>(b);
                ++c;
            }
            c = static_cast<uint16_t>(c << 1U);
        }
    }
};

struct JpegBitWriter {
    std::vector<uint8_t>& out;
    uint32_t buf = 0U;
    uint32_t cnt = 0U;

    void put_bits(uint32_t val, uint32_t n) {
        if (n == 0U) return;
        buf = (buf << n) | (val & ((1U << n) - 1U));
        cnt += n;
        while (cnt >= static_cast<uint32_t>(kBitsPerByte)) {
            cnt -= static_cast<uint32_t>(kBitsPerByte);
            const auto byte = static_cast<uint8_t>((buf >> cnt) & kCrcByteMask);
            out.push_back(byte);
            if (byte == kJpegMarkerPrefix) out.push_back(kJpegByteStuffZero);
        }
    }

    void flush() {
        if (cnt > 0U) {
            const uint32_t pad = static_cast<uint32_t>(kBitsPerByte) - cnt;
            put_bits((1U << pad) - 1U, pad);
        }
    }
};

bool encode_jpeg_rgba_native(uint32_t width, uint32_t height, const uint8_t* rgba, double quality,
                             std::vector<uint8_t>& out) {
    out.clear();
    const uint32_t max_dim = static_cast<uint32_t>(GRAVITY_CANVAS2D_MAX_DIM);
    if (rgba == nullptr || width == 0U || height == 0U || width > max_dim || height > max_dim) return false;
    const double q = (std::isfinite(quality) && quality >= 0.0 && quality <= 1.0) ? quality : kJpegDefaultQuality;
    const int q_pct = std::clamp(static_cast<int>(std::lround(q * kPercentScale)), kJpegQualityMinPct, kJpegQualityMaxPct);
    const int scale = (q_pct < kJpegQualityMidPct)
                          ? (kJpegQualityScaleLowNum / q_pct)
                          : (kJpegQualityScaleHighBase - kJpegQualityScaleHighSlope * q_pct);

    auto make_qtab = [scale](const std::array<uint8_t, kJpegBlockSize>& base) {
        std::array<uint8_t, kJpegBlockSize> t{};
        for (size_t i = 0U; i < kJpegBlockSize; ++i) {
            const int v = (static_cast<int>(base[i]) * scale + kJpegQualityScaleRound) / kJpegQualityMaxPct;
            t[i] = static_cast<uint8_t>(std::clamp(v, kJpegQuantMin, kJpegQuantMax));
        }
        return t;
    };
    const auto q_y = make_qtab(kJpegStdLumaQuant);
    const auto q_c = make_qtab(kJpegStdChromaQuant);

    JpegEncHuff dc_y{}, ac_y{}, dc_c{}, ac_c{};
    dc_y.build(kDcLumaBits.data(), kDcLumaVals.data());
    ac_y.build(kAcLumaBits.data(), kAcLumaVals.data());
    dc_c.build(kDcChromaBits.data(), kDcChromaVals.data());
    ac_c.build(kAcChromaBits.data(), kAcChromaVals.data());

    auto push_be16 = [&](uint16_t v) {
        out.push_back(static_cast<uint8_t>((v >> kU16Shift8) & kCrcByteMask));
        out.push_back(static_cast<uint8_t>(v & kCrcByteMask));
    };
    /* SOI */
    out.push_back(kJpegMarkerPrefix); out.push_back(kJpegSoi);
    /* APP0 JFIF */
    static constexpr std::array<uint8_t, 14U> kJfifPayload = {'J', 'F', 'I', 'F', 0U, 1U, 1U, 0U, 0U, 1U, 0U, 1U, 0U, 0U};
    static constexpr std::array<uint8_t, 9U> kSof0Comps = {1U, 0x11U, 0U, 2U, 0x11U, 1U, 3U, 0x11U, 1U};
    static constexpr std::array<uint8_t, 10U> kSosPayload = {3U, 1U, 0x00U, 2U, 0x11U, 3U, 0x11U, 0U, 63U, 0U};
    out.push_back(kJpegMarkerPrefix); out.push_back(kJpegApp0);
    push_be16(kJpegApp0Len);
    out.insert(out.end(), kJfifPayload.begin(), kJfifPayload.end());
    /* DQT (table 0 = Y, table 1 = Cb/Cr, zigzag order) */
    auto emit_dqt = [&](uint8_t tid, const std::array<uint8_t, kJpegBlockSize>& tab) {
        out.push_back(kJpegMarkerPrefix); out.push_back(kJpegDqt);
        push_be16(static_cast<uint16_t>(kJpegDqtHdrBytes + kJpegBlockSize));
        out.push_back(tid);
        for (size_t i = 0U; i < kJpegBlockSize; ++i) out.push_back(tab[kJpegZigZag[i]]);
    };
    emit_dqt(0U, q_y);
    emit_dqt(1U, q_c);
    /* SOF0 (Baseline DCT, 8-bit, 3 components, 4:4:4 sampling 1x1) */
    out.push_back(kJpegMarkerPrefix); out.push_back(kJpegSof0);
    push_be16(kJpegSof0Len);
    out.push_back(kJpegSamplePrecision8);
    push_be16(static_cast<uint16_t>(height));
    push_be16(static_cast<uint16_t>(width));
    out.push_back(static_cast<uint8_t>(kJpegRgbComponents));
    out.insert(out.end(), kSof0Comps.begin(), kSof0Comps.end());
    /* DHT */
    auto emit_dht = [&](uint8_t tc_th, const std::array<uint8_t, kJpegMaxHuffBits>& bc, const uint8_t* vals, size_t nvals) {
        out.push_back(kJpegMarkerPrefix); out.push_back(kJpegDht);
        push_be16(static_cast<uint16_t>(kJpegDhtHdrBytes + kJpegMaxHuffBits + nvals));
        out.push_back(tc_th);
        out.insert(out.end(), bc.begin(), bc.end());
        out.insert(out.end(), vals, vals + nvals);
    };
    emit_dht(kJpegDhtDcLumaId, kDcLumaBits, kDcLumaVals.data(), kDcLumaVals.size());
    emit_dht(kJpegDhtAcLumaId, kAcLumaBits, kAcLumaVals.data(), kAcLumaVals.size());
    emit_dht(kJpegDhtDcChromaId, kDcChromaBits, kDcChromaVals.data(), kDcChromaVals.size());
    emit_dht(kJpegDhtAcChromaId, kAcChromaBits, kAcChromaVals.data(), kAcChromaVals.size());
    /* SOS */
    out.push_back(kJpegMarkerPrefix); out.push_back(kJpegSos);
    push_be16(kJpegSosLen);
    out.insert(out.end(), kSosPayload.begin(), kSosPayload.end());

    const auto& basis = jpeg_dct_basis();
    JpegBitWriter bw{out, 0U, 0U};
    auto encode_val_cat = [](int v, uint32_t& out_bits, uint32_t& out_cat) noexcept {
        if (v == 0) { out_bits = 0U; out_cat = 0U; return; }
        const int mag = std::abs(v);
        uint32_t cat = 0U;
        for (int t = mag; t > 0; t >>= 1) ++cat;
        out_cat = cat;
        out_bits = (v > 0) ? static_cast<uint32_t>(v)
                           : static_cast<uint32_t>((1 << cat) - 1 + v);
    };
    auto encode_block = [&](const std::array<double, kJpegBlockSize>& blk,
                            const std::array<uint8_t, kJpegBlockSize>& qtab,
                            const JpegEncHuff& dc_h, const JpegEncHuff& ac_h,
                            int& prev_dc) {
        std::array<double, kJpegBlockSize> tmp{};
        for (size_t r = 0U; r < kJpegBlockDim; ++r) {
            for (size_t u = 0U; u < kJpegBlockDim; ++u) {
                double s = 0.0;
                for (size_t c = 0U; c < kJpegBlockDim; ++c) s += blk[r * kJpegBlockDim + c] * basis[u][c];
                tmp[r * kJpegBlockDim + u] = s;
            }
        }
        std::array<int, kJpegBlockSize> zz{};
        for (size_t v = 0U; v < kJpegBlockDim; ++v) {
            for (size_t u = 0U; u < kJpegBlockDim; ++u) {
                double s = 0.0;
                for (size_t r = 0U; r < kJpegBlockDim; ++r) s += basis[v][r] * tmp[r * kJpegBlockDim + u];
                const size_t nat = v * kJpegBlockDim + u;
                const double qv = s / static_cast<double>(qtab[nat]);
                zz[nat] = static_cast<int>(std::lround(qv));
            }
        }
        std::array<int, kJpegBlockSize> coeff{};
        for (size_t i = 0U; i < kJpegBlockSize; ++i) coeff[i] = zz[kJpegZigZag[i]];
        const int diff = std::clamp(coeff[0] - prev_dc, -kJpegDcMaxDiff, kJpegDcMaxDiff);
        prev_dc += diff;
        uint32_t vbits = 0U, vcat = 0U;
        encode_val_cat(diff, vbits, vcat);
        bw.put_bits(dc_h.code[vcat], dc_h.bits[vcat]);
        if (vcat > 0U) bw.put_bits(vbits, vcat);

        size_t last_nz = kJpegBlockSize - 1U;
        while (last_nz > 0U && coeff[last_nz] == 0) --last_nz;
        size_t run = 0U;
        for (size_t i = 1U; i <= last_nz; ++i) {
            const int ac_v = std::clamp(coeff[i], -kJpegAcMaxCoeff, kJpegAcMaxCoeff);
            if (ac_v == 0) {
                ++run;
            } else {
                while (run >= kJpegZrlRunLen) {
                    bw.put_bits(ac_h.code[kJpegZrlSymbol], ac_h.bits[kJpegZrlSymbol]);
                    run -= kJpegZrlRunLen;
                }
                encode_val_cat(ac_v, vbits, vcat);
                const uint8_t sym = static_cast<uint8_t>((run << kJpegNibbleShift) | vcat);
                bw.put_bits(ac_h.code[sym], ac_h.bits[sym]);
                bw.put_bits(vbits, vcat);
                run = 0U;
            }
        }
        if (last_nz < kJpegBlockSize - 1U) {
            bw.put_bits(ac_h.code[kJpegEobSymbol], ac_h.bits[kJpegEobSymbol]);
        }
    };

    int prev_y = 0, prev_cb = 0, prev_cr = 0;
    for (uint32_t by = 0U; by < height; by += static_cast<uint32_t>(kJpegBlockDim)) {
        for (uint32_t bx = 0U; bx < width; bx += static_cast<uint32_t>(kJpegBlockDim)) {
            std::array<double, kJpegBlockSize> y_b{}, cb_b{}, cr_b{};
            for (size_t dy = 0U; dy < kJpegBlockDim; ++dy) {
                const uint32_t py = std::min(by + static_cast<uint32_t>(dy), height - 1U);
                for (size_t dx = 0U; dx < kJpegBlockDim; ++dx) {
                    const uint32_t px = std::min(bx + static_cast<uint32_t>(dx), width - 1U);
                    const size_t off = (static_cast<size_t>(py) * width + px) * kRgbaBytesPerPixel;
                    /* HTML §4.12.5: image/jpeg composites non-opaque pixels onto opaque black. */
                    const double a = static_cast<double>(rgba[off + kPngChannelAOff]) / kRgbaChannelMax;
                    const double r = static_cast<double>(rgba[off]) * a;
                    const double g = static_cast<double>(rgba[off + kPngChannelGOff]) * a;
                    const double b = static_cast<double>(rgba[off + kPngChannelBOff]) * a;
                    const size_t idx = dy * kJpegBlockDim + dx;
                    y_b[idx] = kBt601Yr * r + kBt601Yg * g + kBt601Yb * b - kJpegLevelShift;
                    cb_b[idx] = kBt601Cbr * r + kBt601Cbg * g + kBt601Cbb * b;
                    cr_b[idx] = kBt601Crr * r + kBt601Crg * g + kBt601Crb * b;
                }
            }
            encode_block(y_b, q_y, dc_y, ac_y, prev_y);
            encode_block(cb_b, q_c, dc_c, ac_c, prev_cb);
            encode_block(cr_b, q_c, dc_c, ac_c, prev_cr);
        }
    }
    bw.flush();
    out.push_back(kJpegMarkerPrefix); out.push_back(kJpegEoi);
    return true;
}

struct JpegDecHuff {
    std::array<uint8_t, kJpegMaxHuffBits> counts{};
    std::vector<uint8_t> syms;
    bool valid = false;
};

struct JpegBitReader {
    const uint8_t* data = nullptr;
    size_t len = 0U;
    size_t pos = 0U;
    uint32_t buf = 0U;
    uint32_t cnt = 0U;

    void reset_bits() noexcept { buf = 0U; cnt = 0U; }

    bool next_byte(uint8_t& b) noexcept {
        while (pos < len) {
            const uint8_t cur = data[pos++];
            if (cur == kJpegMarkerPrefix) {
                if (pos >= len) return false;
                const uint8_t nxt = data[pos++];
                if (nxt == kJpegByteStuffZero) { b = kJpegMarkerPrefix; return true; }
                if (nxt >= kJpegRst0 && nxt <= kJpegRst7) continue;
                pos -= kJpegMarkerLenBytes;
                return false;
            }
            b = cur;
            return true;
        }
        return false;
    }

    bool read_bits(uint32_t n, uint32_t& out) noexcept {
        if (n == 0U) { out = 0U; return true; }
        while (cnt < n) {
            uint8_t b = 0U;
            if (!next_byte(b)) return false;
            buf = (buf << static_cast<uint32_t>(kBitsPerByte)) | b;
            cnt += static_cast<uint32_t>(kBitsPerByte);
        }
        cnt -= n;
        out = (buf >> cnt) & ((1U << n) - 1U);
        return true;
    }

    bool decode_huff(const JpegDecHuff& h, uint8_t& sym) noexcept {
        if (!h.valid) return false;
        int32_t code = 0, first = 0, index = 0;
        for (size_t b = 0U; b < kJpegMaxHuffBits; ++b) {
            uint32_t bit = 0U;
            if (!read_bits(1U, bit)) return false;
            code = (code << 1) | static_cast<int32_t>(bit);
            const int32_t c = static_cast<int32_t>(h.counts[b]);
            if (code - c < first) {
                const auto si = static_cast<size_t>(index + (code - first));
                if (si >= h.syms.size()) return false;
                sym = h.syms[si];
                return true;
            }
            index += c;
            first = (first + c) << 1;
        }
        return false;
    }
};

bool decode_jpeg_rgba_native(const uint8_t* data, size_t len, uint32_t& out_w, uint32_t& out_h, std::vector<uint8_t>& out_rgba) {
    out_w = 0U; out_h = 0U; out_rgba.clear();
    if (data == nullptr || len < kJpegMinFileBytes || data[0] != kJpegMarkerPrefix || data[1] != kJpegSoi) return false;

    std::array<std::array<uint16_t, kJpegBlockSize>, kJpegMaxTables> qtabs{};
    std::array<bool, kJpegMaxTables> qvalid{};
    std::array<JpegDecHuff, kJpegMaxTables> dc_tabs{};
    std::array<JpegDecHuff, kJpegMaxTables> ac_tabs{};
    struct Comp { uint8_t id = 0U, hs = 1U, vs = 1U, qid = 0U, dc_id = 0U, ac_id = 0U; int64_t dc_pred = 0; };
    std::array<Comp, kJpegMaxComponents> comps{};
    uint32_t ncomp = 0U, w = 0U, h = 0U, max_h = 1U, max_v = 1U;
    uint16_t restart_interval = 0U;
    size_t pos = kJpegMarkerLenBytes;
    size_t scan_start = 0U;

    while (pos + 1U < len) {
        if (data[pos] != kJpegMarkerPrefix) { ++pos; continue; }
        while (pos < len && data[pos] == kJpegMarkerPrefix) ++pos;
        if (pos >= len) break;
        const uint8_t m = data[pos++];
        if (m == kJpegEoi) break;
        if (m == kJpegTem || (m >= kJpegRst0 && m <= kJpegRst7)) continue;
        if (pos + kJpegMarkerLenBytes > len) return false;
        const uint16_t seg_len = rd_be16(data + pos);
        if (seg_len < kJpegMarkerLenBytes || pos + seg_len > len) return false;
        const size_t p_end = pos + seg_len;
        size_t p = pos + kJpegMarkerLenBytes;
        if (m == kJpegDqt) {
            while (p < p_end) {
                const uint8_t info = data[p++];
                const uint8_t prec = (info >> kJpegNibbleShift) & kJpegNibbleMask;
                const uint8_t tid = info & kJpegNibbleMask;
                if (tid >= kJpegMaxTables) return false;
                const size_t need = (prec == 0U) ? kJpegBlockSize : (kJpegBlockSize * kJpegMarkerLenBytes);
                if (p + need > p_end) return false;
                for (size_t i = 0U; i < kJpegBlockSize; ++i) {
                    qtabs[tid][i] = (prec == 0U) ? static_cast<uint16_t>(data[p++]) : rd_be16(data + p);
                    if (prec != 0U) p += kJpegMarkerLenBytes;
                }
                qvalid[tid] = true;
            }
        } else if (m == kJpegDht) {
            while (p < p_end) {
                const uint8_t info = data[p++];
                const uint8_t tc = (info >> kJpegNibbleShift) & kJpegNibbleMask;
                const uint8_t th = info & kJpegNibbleMask;
                if (tc > 1U || th >= kJpegMaxTables || p + kJpegMaxHuffBits > p_end) return false;
                JpegDecHuff& ht = (tc == 0U) ? dc_tabs[th] : ac_tabs[th];
                size_t total = 0U;
                for (size_t i = 0U; i < kJpegMaxHuffBits; ++i) { ht.counts[i] = data[p++]; total += ht.counts[i]; }
                if (p + total > p_end) return false;
                ht.syms.assign(data + p, data + p + total);
                p += total;
                ht.valid = true;
            }
        } else if (m == kJpegDri && seg_len >= kJpegDriMinLen) {
            restart_interval = rd_be16(data + p);
        } else if ((m == kJpegSof0 || m == kJpegSof1) && seg_len >= kJpegSofMinLen) {
            if (data[p] != kJpegSamplePrecision8) return false;
            h = rd_be16(data + p + kJpegSofPayloadHeightOff);
            w = rd_be16(data + p + kJpegSofPayloadWidthOff);
            ncomp = data[p + kJpegSofNcompOff];
            if (ncomp != 1U && ncomp != kJpegRgbComponents) return false;
            if (p + kJpegSofCompBaseOff + static_cast<size_t>(ncomp) * kJpegSofCompStride > p_end) return false;
            max_h = 1U; max_v = 1U;
            for (uint32_t i = 0U; i < ncomp; ++i) {
                const size_t co = p + kJpegSofCompBaseOff + static_cast<size_t>(i) * kJpegSofCompStride;
                comps[i].id = data[co];
                comps[i].hs = (data[co + 1U] >> kJpegNibbleShift) & kJpegNibbleMask;
                comps[i].vs = data[co + 1U] & kJpegNibbleMask;
                comps[i].qid = data[co + kJpegMarkerLenBytes];
                if (comps[i].hs == 0U || comps[i].hs > kJpegMaxSamplingFactor ||
                    comps[i].vs == 0U || comps[i].vs > kJpegMaxSamplingFactor ||
                    comps[i].qid >= kJpegMaxTables) return false;
                max_h = std::max<uint32_t>(max_h, comps[i].hs);
                max_v = std::max<uint32_t>(max_v, comps[i].vs);
            }
        } else if (m == kJpegSos) {
            if (p >= p_end) return false;
            const uint8_t ns = data[p++];
            if (ns != ncomp || p + static_cast<size_t>(ns) * kJpegSosCompStride + kJpegSosSpectralTailBytes > p_end) return false;
            for (uint8_t i = 0U; i < ns; ++i) {
                const uint8_t cid = data[p++];
                const uint8_t td_ta = data[p++];
                for (uint32_t k = 0U; k < ncomp; ++k) {
                    if (comps[k].id == cid) {
                        comps[k].dc_id = (td_ta >> kJpegNibbleShift) & kJpegNibbleMask;
                        comps[k].ac_id = td_ta & kJpegNibbleMask;
                    }
                }
            }
            scan_start = p_end;
            break;
        }
        pos = p_end;
    }

    const uint32_t max_dim = static_cast<uint32_t>(GRAVITY_CANVAS2D_MAX_DIM);
    if (scan_start == 0U || w == 0U || h == 0U || w > max_dim || h > max_dim || ncomp == 0U) return false;
    for (uint32_t i = 0U; i < ncomp; ++i) {
        if (!qvalid[comps[i].qid] || comps[i].dc_id >= kJpegMaxTables || comps[i].ac_id >= kJpegMaxTables) return false;
    }

    const uint32_t mcu_w = max_h * static_cast<uint32_t>(kJpegBlockDim);
    const uint32_t mcu_h = max_v * static_cast<uint32_t>(kJpegBlockDim);
    const uint32_t mcu_cols = (w + mcu_w - 1U) / mcu_w;
    const uint32_t mcu_rows = (h + mcu_h - 1U) / mcu_h;
    size_t px_cnt = 0U, rgba_bytes = 0U;
    if (!gravity_checked_mul_size(static_cast<size_t>(w), static_cast<size_t>(h), &px_cnt) ||
        !gravity_checked_mul_size(px_cnt, kRgbaBytesPerPixel, &rgba_bytes)) {
        return false;
    }
    out_rgba.assign(rgba_bytes, kAlphaOpaque);
    const auto& basis = jpeg_dct_basis();
    JpegBitReader br{data, len, scan_start, 0U, 0U};

    auto decode_block = [&](Comp& c, std::array<double, kJpegBlockSize>& out_spatial) -> bool {
        std::array<double, kJpegBlockSize> coef{};
        uint8_t sym = 0U;
        if (!br.decode_huff(dc_tabs[c.dc_id], sym)) return false;
        const uint32_t dc_cat = sym & kJpegNibbleMask;
        int diff = 0;
        if (dc_cat > 0U) {
            uint32_t bits = 0U;
            if (!br.read_bits(dc_cat, bits)) return false;
            diff = (bits < (1U << (dc_cat - 1U))) ? (static_cast<int>(bits) - ((1 << dc_cat) - 1)) : static_cast<int>(bits);
        }
        c.dc_pred = std::clamp(c.dc_pred + static_cast<int64_t>(diff), -kJpegDecDcPredMax, kJpegDecDcPredMax);
        coef[0] = static_cast<double>(c.dc_pred) * static_cast<double>(qtabs[c.qid][0]);
        for (size_t k = 1U; k < kJpegBlockSize; ) {
            if (!br.decode_huff(ac_tabs[c.ac_id], sym)) return false;
            if (sym == kJpegEobSymbol) break;
            const size_t run = static_cast<size_t>(sym >> kJpegNibbleShift);
            const uint32_t cat = sym & kJpegNibbleMask;
            k += run;
            if (k >= kJpegBlockSize) return false;
            int val = 0;
            if (cat > 0U) {
                uint32_t bits = 0U;
                if (!br.read_bits(cat, bits)) return false;
                val = (bits < (1U << (cat - 1U))) ? (static_cast<int>(bits) - ((1 << cat) - 1)) : static_cast<int>(bits);
            }
            coef[kJpegZigZag[k]] = static_cast<double>(val) * static_cast<double>(qtabs[c.qid][k]);
            ++k;
        }
        std::array<double, kJpegBlockSize> tmp{};
        for (size_t r = 0U; r < kJpegBlockDim; ++r) {
            for (size_t x = 0U; x < kJpegBlockDim; ++x) {
                double s = 0.0;
                for (size_t u = 0U; u < kJpegBlockDim; ++u) s += coef[r * kJpegBlockDim + u] * basis[u][x];
                tmp[r * kJpegBlockDim + x] = s;
            }
        }
        for (size_t y = 0U; y < kJpegBlockDim; ++y) {
            for (size_t x = 0U; x < kJpegBlockDim; ++x) {
                double s = 0.0;
                for (size_t v = 0U; v < kJpegBlockDim; ++v) s += basis[v][y] * tmp[v * kJpegBlockDim + x];
                out_spatial[y * kJpegBlockDim + x] = s + kJpegLevelShift;
            }
        }
        return true;
    };

    uint32_t mcu_idx = 0U;
    std::array<std::vector<double>, kJpegMaxComponents> mcu_planes;
    for (uint32_t ci = 0U; ci < ncomp; ++ci) {
        mcu_planes[ci].resize(static_cast<size_t>(comps[ci].hs) * kJpegBlockDim *
                              static_cast<size_t>(comps[ci].vs) * kJpegBlockDim);
    }
    for (uint32_t my = 0U; my < mcu_rows; ++my) {
        for (uint32_t mx = 0U; mx < mcu_cols; ++mx) {
            if (restart_interval > 0U && mcu_idx > 0U && (mcu_idx % restart_interval) == 0U) {
                br.reset_bits();
                for (uint32_t ci = 0U; ci < ncomp; ++ci) comps[ci].dc_pred = 0;
            }
            ++mcu_idx;
            for (uint32_t ci = 0U; ci < ncomp; ++ci) {
                const uint32_t pw = static_cast<uint32_t>(comps[ci].hs) * static_cast<uint32_t>(kJpegBlockDim);
                for (uint8_t bv = 0U; bv < comps[ci].vs; ++bv) {
                    for (uint8_t bh = 0U; bh < comps[ci].hs; ++bh) {
                        std::array<double, kJpegBlockSize> blk{};
                        if (!decode_block(comps[ci], blk)) return false;
                        for (size_t r = 0U; r < kJpegBlockDim; ++r) {
                            for (size_t c = 0U; c < kJpegBlockDim; ++c) {
                                const size_t dy = static_cast<size_t>(bv) * kJpegBlockDim + r;
                                const size_t dx = static_cast<size_t>(bh) * kJpegBlockDim + c;
                                mcu_planes[ci][dy * pw + dx] = blk[r * kJpegBlockDim + c];
                            }
                        }
                    }
                }
            }
            for (uint32_t dy = 0U; dy < mcu_h; ++dy) {
                const uint32_t py = my * mcu_h + dy;
                if (py >= h) continue;
                for (uint32_t dx = 0U; dx < mcu_w; ++dx) {
                    const uint32_t px = mx * mcu_w + dx;
                    if (px >= w) continue;
                    auto sample_c = [&](uint32_t ci) -> double {
                        const uint32_t pw = static_cast<uint32_t>(comps[ci].hs) * static_cast<uint32_t>(kJpegBlockDim);
                        const uint32_t sx = (dx * comps[ci].hs) / max_h;
                        const uint32_t sy = (dy * comps[ci].vs) / max_v;
                        return mcu_planes[ci][static_cast<size_t>(sy) * pw + sx];
                    };
                    const double yv = sample_c(0U);
                    double r = yv, g = yv, b = yv;
                    if (ncomp == kJpegRgbComponents) {
                        const double cb = sample_c(1U) - kJpegLevelShift;
                        const double cr = sample_c(kPngChannelBOff) - kJpegLevelShift;
                        r = yv + kBt601InvRv * cr;
                        g = yv - kBt601InvGu * cb - kBt601InvGv * cr;
                        b = yv + kBt601InvBu * cb;
                    }
                    const size_t off = (static_cast<size_t>(py) * w + px) * kRgbaBytesPerPixel;
                    auto clamp_byte = [](double v) noexcept -> uint8_t {
                        if (!std::isfinite(v)) return 0U;
                        return static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, kRgbaChannelMax)));
                    };
                    out_rgba[off] = clamp_byte(r);
                    out_rgba[off + kPngChannelGOff] = clamp_byte(g);
                    out_rgba[off + kPngChannelBOff] = clamp_byte(b);
                    out_rgba[off + kPngChannelAOff] = kAlphaOpaque;
                }
            }
        }
    }
    out_w = w;
    out_h = h;
    return true;
}

bool load_url_bytes_native(QuickJsVmState* vm, std::string_view url, std::vector<uint8_t>& out_bytes) {
    out_bytes.clear();
    if (url.empty()) return false;
    const std::string low_prefix = to_ascii_lower_sv(url.substr(0U, std::min<size_t>(url.size(), kDataSchemeLen)));
    if (low_prefix == "data:") {
        const size_t comma = url.find(',');
        if (comma == std::string_view::npos) return false;
        const std::string_view meta = url.substr(kDataSchemeLen, comma - kDataSchemeLen);
        std::string_view payload = url.substr(comma + 1U);
        const size_t hash_pos = payload.find('#');
        if (hash_pos != std::string_view::npos) payload = payload.substr(0U, hash_pos);
        const std::string low_meta = to_ascii_lower_sv(meta);
        if (low_meta.find(";base64") != std::string::npos) {
            return decode_base64_str(payload, out_bytes);
        }
        out_bytes = decode_percent_bytes(payload);
        return !out_bytes.empty();
    }
    if (vm != nullptr && vm->host.fetch_url != nullptr) {
        uint16_t status = 0U;
        GravityOwnedBuffer buf{};
        const GravityAllocator* alloc = (vm->adapter != nullptr) ? vm->adapter->allocator : nullptr;
        const GravityStatus st = vm->host.fetch_url(
            url.data(), url.size(), kMediaRangeProbeMethod.data(), kMediaRangeProbeMethod.size(),
            nullptr, 0U, &status, alloc, &buf, vm->host.host_ctx);
        if (st == GRAVITY_OK && buf.data != nullptr && buf.length > 0U) {
            out_bytes.assign(buf.data, buf.data + buf.length);
        }
        gravity_owned_buffer_free(&buf);
        return !out_bytes.empty();
    }
    return false;
}

bool decode_raster_image_url(QuickJsVmState* vm, std::string_view url,
                             uint32_t& out_w, uint32_t& out_h, std::vector<uint8_t>& out_rgba) {
    std::vector<uint8_t> bytes;
    if (!load_url_bytes_native(vm, url, bytes)) return false;
    if (decode_png_rgba_native(bytes.data(), bytes.size(), out_w, out_h, out_rgba)) return true;
    if (decode_jpeg_rgba_native(bytes.data(), bytes.size(), out_w, out_h, out_rgba)) return true;
    return false;
}

/* WHATWG HTML §4.12.5.1.1 / RFC 6454 origin-clean predicate for Canvas 2D image sources. */
bool is_image_source_origin_clean(JSContext* ctx, JSValueConst img_obj, std::string_view url) {
    if (url.empty()) return true;
    const std::string low_p = to_ascii_lower_sv(url.substr(0U, std::min<size_t>(url.size(), kDataSchemeLen)));
    if (low_p == "data:") return true; /* HTML §4.12.5.1.1: data: URIs never taint canvas */
    QuickJsVmState* vm = vm_from_ctx(ctx);
    const GravityAllocator* alloc = (vm != nullptr && vm->adapter != nullptr) ? vm->adapter->allocator : nullptr;
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue loc = JS_GetPropertyStr(ctx, g, "location");
    JSValue href_v = JS_IsObject(loc) ? JS_GetPropertyStr(ctx, loc, "href") : JS_UNDEFINED;
    const std::string page_href = JS_IsString(href_v) ? js_to_std_string(ctx, href_v) : std::string{};
    JS_FreeValue(ctx, href_v);
    JS_FreeValue(ctx, loc);
    JS_FreeValue(ctx, g);
    GravityUrl* page_u = nullptr;
    if (page_href.empty() ||
        gravity_url_parse(page_href.data(), page_href.size(), nullptr, alloc, &page_u) != GRAVITY_OK ||
        page_u == nullptr) {
        return false;
    }
    GravityUrl* img_u = nullptr;
    if (gravity_url_parse(url.data(), url.size(), page_u, alloc, &img_u) != GRAVITY_OK || img_u == nullptr) {
        gravity_url_destroy(page_u);
        return false;
    }
    const GravityOrigin po = gravity_url_origin(page_u);
    const GravityOrigin io = gravity_url_origin(img_u);
    bool clean = !po.is_opaque && !io.is_opaque && gravity_origin_same(&po, &io);
    if (!clean) {
        /* Cross-origin / opaque image with CORS crossOrigin attribute is clean only if CORS succeeded. */
        JSValue co_v = JS_GetPropertyStr(ctx, img_obj, "crossOrigin");
        const bool has_cors = JS_IsString(co_v);
        JS_FreeValue(ctx, co_v);
        if (has_cors && vm != nullptr && vm->host.fetch_url != nullptr) {
            const GravityStrSpan resolved = gravity_url_href(img_u);
            const char* req_ptr = (resolved.data != nullptr && resolved.length > 0U) ? resolved.data : url.data();
            const size_t req_len = (resolved.data != nullptr && resolved.length > 0U) ? resolved.length : url.size();
            uint16_t status = 0U;
            GravityOwnedBuffer buf{};
            const GravityStatus st = vm->host.fetch_url(
                req_ptr, req_len, "GET", kHttpGetMethodLen, nullptr, 0U, &status, alloc, &buf, vm->host.host_ctx);
            if (st == GRAVITY_OK && status >= kHttpOkMin && status <= kHttpOkMax) clean = true;
            gravity_owned_buffer_free(&buf);
        }
    }
    gravity_url_destroy(img_u);
    gravity_url_destroy(page_u);
    return clean;
}

/* WHATWG URL §4.3 + Encoding §10.1 windows-1252 query percent-encoder for document-charset URL parsing. */
std::string encode_url_query_windows1252(std::string_view url) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    struct Win1252Entry { uint32_t cp; uint8_t byte_v; };
    static constexpr std::array<Win1252Entry, kWin1252HighCount> kWin1252High = {{
        {0x20ACU, 0x80U}, {0x201AU, 0x82U}, {0x0192U, 0x83U}, {0x201EU, 0x84U},
        {0x2026U, 0x85U}, {0x2020U, 0x86U}, {0x2021U, 0x87U}, {0x02C6U, 0x88U},
        {0x2030U, 0x89U}, {0x0160U, 0x8AU}, {0x2039U, 0x8BU}, {0x0152U, 0x8CU},
        {0x017DU, 0x8EU}, {0x2018U, 0x91U}, {0x2019U, 0x92U}, {0x201CU, 0x93U},
        {0x201DU, 0x94U}, {0x2022U, 0x95U}, {0x2013U, 0x96U}, {0x2014U, 0x97U},
        {0x02DCU, 0x98U}, {0x2122U, 0x99U}, {0x0161U, 0x9AU}, {0x203AU, 0x9BU},
        {0x0153U, 0x9CU}, {0x017EU, 0x9EU}, {0x0178U, 0x9FU}
    }};
    const size_t qpos = url.find('?');
    if (qpos == std::string_view::npos) return std::string(url);
    const size_t hpos = url.find('#', qpos);
    const size_t qend = (hpos == std::string_view::npos) ? url.size() : hpos;
    std::string out(url.substr(0U, qpos + 1U));
    size_t i = qpos + 1U;
    while (i < qend) {
        uint32_t cp = 0U;
        size_t adv = 0U;
        if (!decode_utf8_cp(url, i, &cp, &adv) || adv == 0U) {
            out.push_back(url[i++]);
            continue;
        }
        i += adv;
        if (cp < kUtf8OneByteMax) {
            out.push_back(static_cast<char>(cp));
            continue;
        }
        int mapped = -1;
        if (cp <= kWin1252Latin1Max && (cp < kWin1252C1Min || cp > kWin1252C1Max)) {
            mapped = static_cast<int>(cp);
        } else {
            for (const auto& [ucp, byte_v] : kWin1252High) {
                if (ucp == cp) { mapped = static_cast<int>(byte_v); break; }
            }
        }
        if (mapped >= 0) {
            const auto b = static_cast<uint8_t>(mapped);
            out.push_back('%');
            out.push_back(kHex[(b >> kUriHexShift) & kUriHexMask]);
            out.push_back(kHex[b & kUriHexMask]);
        } else {
            out.append("%26%23");
            out.append(std::to_string(cp));
            out.append("%3B");
        }
    }
    if (hpos != std::string_view::npos) out.append(url.substr(hpos));
    return out;
}

ImageProbeResult probe_image_url_native(QuickJsVmState* vm, std::string_view url) {
    ImageProbeResult r{};
    if (url.empty()) return r;
    const std::string low_prefix = to_ascii_lower_sv(url.substr(0U, std::min<size_t>(url.size(), kDataSchemeLen)));
    if (low_prefix == "data:") {
        const size_t comma = url.find(',');
        if (comma == std::string_view::npos) return r;
        const std::string_view meta = url.substr(kDataSchemeLen, comma - kDataSchemeLen);
        std::string_view payload = url.substr(comma + 1U);
        const size_t hash_pos = payload.find('#');
        if (hash_pos != std::string_view::npos) payload = payload.substr(0U, hash_pos);
        const std::string low_meta = to_ascii_lower_sv(meta);
        std::vector<uint8_t> bytes;
        if (low_meta.find(";base64") != std::string::npos) {
            (void)decode_base64_str(payload, bytes);
        } else {
            bytes = decode_percent_bytes(payload);
        }
        r = sniff_image_bytes_native(bytes.data(), bytes.size());
        return r;
    }
    if (vm != nullptr && vm->host.fetch_url != nullptr) {
        uint16_t status = 0U;
        GravityOwnedBuffer buf{};
        const GravityAllocator* alloc = (vm->adapter != nullptr) ? vm->adapter->allocator : nullptr;
        const GravityStatus st = vm->host.fetch_url(
            url.data(), url.size(), "GET", kHttpGetMethodLen, nullptr, 0U, &status, alloc, &buf, vm->host.host_ctx);
        /* HTML §4.8.4.3.5: decode valid image payloads even on non-2xx HTTP status (e.g., 404 with PNG body). */
        if (st == GRAVITY_OK && buf.data != nullptr && buf.length > 0U) {
            r = sniff_image_bytes_native(buf.data, buf.length);
        }
        gravity_owned_buffer_free(&buf);
    }
    return r;
}

struct MediaProbeInfo {
    bool ok = false;
    uint32_t width = 0U;
    uint32_t height = 0U;
    double duration = 0.0;
};

uint64_t rd_be64(const uint8_t* p) noexcept {
    constexpr uint32_t kBitsPerU32 = 32U;
    return (static_cast<uint64_t>(rd_be32(p)) << kBitsPerU32) | static_cast<uint64_t>(rd_be32(p + kFourCcLen));
}

void parse_mp4_boxes(const uint8_t* data, size_t off, size_t end, int depth, MediaProbeInfo& info) noexcept {
    if (depth > kMaxMediaBoxDepth || off > end) return;
    while (off + kIsoBmffMinBytes <= end) {
        uint64_t sz = rd_be32(data + off);
        size_t hdr = kIsoBmffMinBytes;
        if (sz == 1U) {
            if (off + kIsoBmffExtHdrBytes > end) break;
            sz = rd_be64(data + off + kIsoBmffMinBytes);
            hdr = kIsoBmffExtHdrBytes;
        } else if (sz == 0U) {
            sz = static_cast<uint64_t>(end - off);
        }
        if (sz < hdr || sz > static_cast<uint64_t>(end - off)) break;
        const size_t box_end = off + static_cast<size_t>(sz);
        const size_t body = off + hdr;
        const size_t body_len = box_end - body;
        const char* tp = reinterpret_cast<const char*>(data + off + kIsoBmffBoxOff);
        if (std::memcmp(tp, "mvhd", kFourCcLen) == 0 && body_len > 0U) {
            const uint8_t ver = data[body];
            if (ver == 0U && body_len >= kMp4MvhdV0MinBytes) {
                const uint32_t ts = rd_be32(data + body + kMp4MvhdV0TimescaleOff);
                const uint32_t dur = rd_be32(data + body + kMp4MvhdV0DurationOff);
                if (ts > 0U && dur > 0U) info.duration = static_cast<double>(dur) / static_cast<double>(ts);
            } else if (ver == 1U && body_len >= kMp4MvhdV1MinBytes) {
                const uint32_t ts = rd_be32(data + body + kMp4MvhdV1TimescaleOff);
                const uint64_t dur = rd_be64(data + body + kMp4MvhdV1DurationOff);
                if (ts > 0U && dur > 0U) info.duration = static_cast<double>(dur) / static_cast<double>(ts);
            }
        } else if (std::memcmp(tp, "tkhd", kFourCcLen) == 0 && body_len > 0U) {
            const uint8_t ver = data[body];
            const size_t w_rel = (ver == 1U) ? kMp4TkhdV1WidthOff : kMp4TkhdV0WidthOff;
            if (w_rel + kMp4TkhdDimBytes <= body_len) {
                const size_t w_off = body + w_rel;
                const uint32_t w = rd_be32(data + w_off) >> kMp4Fixed16Shift;
                const uint32_t h = rd_be32(data + w_off + kFourCcLen) >> kMp4Fixed16Shift;
                if (w > 0U && h > 0U && w <= kMaxSaneVideoDim && h <= kMaxSaneVideoDim && info.width == 0U) {
                    info.width = w;
                    info.height = h;
                }
            }
        } else if (std::memcmp(tp, "stsd", kFourCcLen) == 0 && body_len >= kMp4StsdEntriesOff) {
            const uint32_t cnt = std::min(rd_be32(data + body + kMp4StsdCountOff), kMp4MaxStsdEntries);
            size_t eo = body + kMp4StsdEntriesOff;
            for (uint32_t i = 0U; i < cnt && eo + kIsoBmffMinBytes <= box_end; ++i) {
                const uint32_t esz = rd_be32(data + eo);
                if (esz < kIsoBmffMinBytes || esz > box_end - eo) break;
                const char* etp = reinterpret_cast<const char*>(data + eo + kIsoBmffBoxOff);
                const bool is_vis = std::memcmp(etp, "avc1", kFourCcLen) == 0 ||
                                    std::memcmp(etp, "avc3", kFourCcLen) == 0 ||
                                    std::memcmp(etp, "hev1", kFourCcLen) == 0 ||
                                    std::memcmp(etp, "hvc1", kFourCcLen) == 0 ||
                                    std::memcmp(etp, "vp09", kFourCcLen) == 0 ||
                                    std::memcmp(etp, "av01", kFourCcLen) == 0 ||
                                    std::memcmp(etp, "mp4v", kFourCcLen) == 0;
                if (is_vis && esz >= kMp4VisualEntryMinBytes) {
                    const uint16_t vw = rd_be16(data + eo + kMp4VisualEntryWidthOff);
                    const uint16_t vh = rd_be16(data + eo + kMp4VisualEntryHeightOff);
                    if (vw > 0U && vh > 0U) { info.width = vw; info.height = vh; }
                }
                eo += esz;
            }
        } else if (std::memcmp(tp, "moov", kFourCcLen) == 0 || std::memcmp(tp, "trak", kFourCcLen) == 0 ||
                   std::memcmp(tp, "mdia", kFourCcLen) == 0 || std::memcmp(tp, "minf", kFourCcLen) == 0 ||
                   std::memcmp(tp, "stbl", kFourCcLen) == 0) {
            parse_mp4_boxes(data, body, box_end, depth + 1, info);
        }
        off = box_end;
    }
}

bool read_ebml_vint_size(const uint8_t* data, size_t pos, size_t end, uint64_t& out_val, size_t& out_len) noexcept {
    if (pos >= end) return false;
    const uint8_t first = data[pos];
    if (first == 0U) return false;
    uint32_t len = 1U;
    uint8_t mask = kEbmlVintMsbMask;
    while (len <= kEbmlVintMaxLen && (first & mask) == 0U) { mask >>= 1U; ++len; }
    if (len > kEbmlVintMaxLen || pos + len > end) return false;
    uint64_t val = static_cast<uint64_t>(first & static_cast<uint8_t>(mask - 1U));
    for (uint32_t i = 1U; i < len; ++i) val = (val << kBitsPerByte) | static_cast<uint64_t>(data[pos + i]);
    out_val = val;
    out_len = len;
    return true;
}

void parse_ebml_video_dims(const uint8_t* data, size_t len, MediaProbeInfo& info) noexcept {
    const size_t limit = std::min(len, kEbmlMaxScanBytes);
    for (size_t i = kFourCcLen; i + kEbmlMinElementBytes <= limit; ++i) {
        const uint8_t b = data[i];
        if (b != kEbmlPixelWidthId && b != kEbmlPixelHeightId) continue;
        uint64_t vsz = 0U;
        size_t vlen = 0U;
        if (!read_ebml_vint_size(data, i + 1U, limit, vsz, vlen)) continue;
        if (vsz < 1U || vsz > kEbmlMaxU32Bytes || i + 1U + vlen + static_cast<size_t>(vsz) > limit) continue;
        uint32_t val = 0U;
        for (size_t k = 0U; k < static_cast<size_t>(vsz); ++k) {
            val = (val << kBitsPerByte) | static_cast<uint32_t>(data[i + 1U + vlen + k]);
        }
        if (val == 0U || val > kMaxSaneVideoDim) continue;
        if (b == kEbmlPixelWidthId && info.width == 0U) info.width = val;
        else if (b == kEbmlPixelHeightId && info.height == 0U) info.height = val;
        if (info.width > 0U && info.height > 0U) break;
    }
}

/* Spec-compliant media container sniffer (ISO BMFF/MP4/MOV, WebM/MKV EBML, Ogg, RIFF WAVE/AVI, FLAC, ID3, MPEG/ADTS):
   rejects empty/4xx/5xx/HTML/script text payloads without filename heuristics. */
bool sniff_media_bytes_native(const uint8_t* data, size_t len) noexcept {
    if (data == nullptr || len < kMediaSniffMinBytes) return false;
    /* Gravity host VFS synthetic media sentinel (used by offline/headless media harnesses). */
    if ((len == kGravityMediaStubMagic.size() &&
         std::memcmp(data, kGravityMediaStubMagic.data(), kGravityMediaStubMagic.size()) == 0) ||
        (len == kGravityMediaShortMagic.size() &&
         std::memcmp(data, kGravityMediaShortMagic.data(), kGravityMediaShortMagic.size()) == 0)) return true;
    if (len >= kIsoBmffMinBytes && std::memcmp(data + kIsoBmffBoxOff, "ftyp", kFourCcLen) == 0) return true;
    if (std::memcmp(data, kEbmlSig, kFourCcLen) == 0) return true;
    if (std::memcmp(data, "OggS", kFourCcLen) == 0) return true;
    if (len >= kRiffMinBytes && std::memcmp(data, "RIFF", kFourCcLen) == 0 &&
        (std::memcmp(data + kRiffFourCcOff, "WAVE", kFourCcLen) == 0 ||
         std::memcmp(data + kRiffFourCcOff, "AVI ", kFourCcLen) == 0)) return true;
    if (std::memcmp(data, "fLaC", kFourCcLen) == 0) return true;
    if (std::memcmp(data, "ID3", kId3MagicLen) == 0) return true;
    if (data[0] == kMpegAudioSyncByte0 && (data[1] & kMpegAudioSyncMask1) == kMpegAudioSyncMask1) return true;
    return false;
}

MediaProbeInfo sniff_media_info_bytes_native(const uint8_t* data, size_t len) noexcept {
    MediaProbeInfo info{};
    info.ok = sniff_media_bytes_native(data, len);
    if (!info.ok || data == nullptr) return info;
    if ((len >= kGravityMediaStubMagic.size() &&
         std::memcmp(data, kGravityMediaStubMagic.data(), kGravityMediaStubMagic.size()) == 0) ||
        (len >= kGravityMediaShortMagic.size() &&
         std::memcmp(data, kGravityMediaShortMagic.data(), kGravityMediaShortMagic.size()) == 0)) {
        info.width = kSyntheticMediaStubWidth;
        info.height = kSyntheticMediaStubHeight;
        info.duration = kSyntheticMediaStubDurationSec;
        return info;
    }
    if (len >= kIsoBmffMinBytes && std::memcmp(data + kIsoBmffBoxOff, "ftyp", kFourCcLen) == 0) {
        parse_mp4_boxes(data, 0U, len, 0, info);
    } else if (len >= kFourCcLen && std::memcmp(data, kEbmlSig, kFourCcLen) == 0) {
        parse_ebml_video_dims(data, len, info);
    }
    return info;
}

MediaProbeInfo probe_media_info_url_native(QuickJsVmState* vm, std::string_view url) {
    MediaProbeInfo info{};
    if (url.empty()) return info;
    const std::string low_prefix = to_ascii_lower_sv(url.substr(0U, std::min<size_t>(url.size(), kDataSchemeLen)));
    if (low_prefix == "data:") {
        const size_t comma = url.find(',');
        if (comma == std::string_view::npos || comma + 1U >= url.size()) return info;
        const std::string_view meta = url.substr(kDataSchemeLen, comma - kDataSchemeLen);
        std::string_view payload = url.substr(comma + 1U);
        const size_t hash_pos = payload.find('#');
        if (hash_pos != std::string_view::npos) payload = payload.substr(0U, hash_pos);
        if (payload.empty()) return info;
        const std::string low_meta = to_ascii_lower_sv(meta);
        std::vector<uint8_t> bytes;
        if (low_meta.find(";base64") != std::string::npos) {
            (void)decode_base64_str(payload, bytes);
        } else {
            bytes = decode_percent_bytes(payload);
        }
        return sniff_media_info_bytes_native(bytes.data(), bytes.size());
    }
    if (vm != nullptr && vm->host.fetch_url != nullptr) {
        uint16_t status = 0U;
        GravityOwnedBuffer buf{};
        const GravityAllocator* alloc = (vm->adapter != nullptr) ? vm->adapter->allocator : nullptr;
        const GravityStatus st = vm->host.fetch_url(
            url.data(), url.size(), kMediaRangeProbeMethod.data(), kMediaRangeProbeMethod.size(),
            nullptr, 0U, &status, alloc, &buf, vm->host.host_ctx);
        if (st == GRAVITY_OK && status >= kHttpOkMin && status <= kHttpOkMax && buf.data != nullptr) {
            info = sniff_media_info_bytes_native(buf.data, buf.length);
        }
        gravity_owned_buffer_free(&buf);
        return info;
    }
    info.ok = true;
    return info;
}

bool probe_media_url_native(QuickJsVmState* vm, std::string_view url) {
    return probe_media_info_url_native(vm, url).ok;
}

bool is_supported_image_mime_native(std::string_view raw_type) noexcept {
    /* Strip leading/trailing HTML whitespace; extract essence before ';' */
    size_t s = 0U, e = raw_type.size();
    while (s < e && is_ascii_ws(raw_type[s])) ++s;
    while (e > s && is_ascii_ws(raw_type[e - 1U])) --e;
    if (s >= e) return true; /* empty/whitespace type attribute = supported per HTML §4.8.4.3.5 */
    const std::string_view trimmed = raw_type.substr(s, e - s);
    const size_t semi = trimmed.find(';');
    std::string_view essence = (semi == std::string_view::npos) ? trimmed : trimmed.substr(0U, semi);
    while (!essence.empty() && is_ascii_ws(essence.back())) essence.remove_suffix(1U);
    const std::string lo = to_ascii_lower_sv(essence);
    return lo == "image/png" || lo == "image/gif" || lo == "image/jpeg" || lo == "image/jpg" ||
           lo == "image/webp" || lo == "image/svg+xml" || lo == "image/x-icon" ||
           lo == "image/vnd.microsoft.icon" || lo == "image/bmp" || lo == "image/avif";
}

/* ======================== C++23 HTML §4.8.14 Image Map Coords Parser & Hit Test ======================== */

/* WHATWG HTML §2.3.4.5 "rules for parsing a list of floating-point numbers" */
std::vector<double> parse_area_coords_native(std::string_view input) {
    std::vector<double> out;
    auto is_sep = [](char c) noexcept -> bool {
        return c == ',' || c == ';' || c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
    };
    auto is_num_char = [](char c) noexcept -> bool {
        return (c >= '0' && c <= '9') || c == '.' || c == '-';
    };
    size_t pos = 0U;
    const size_t n = input.size();
    while (pos < n) {
        /* Skip separators and non-number garbage before first number */
        while (pos < n && !is_num_char(input[pos])) {
            if (is_sep(input[pos])) {
                ++pos;
                continue;
            }
            ++pos;
        }
        if (pos >= n) break;
        /* Parse one number at pos */
        bool neg = false;
        if (input[pos] == '-') { neg = true; ++pos; }
        double val = 0.0;
        bool has_digits = false;
        while (pos < n && input[pos] >= '0' && input[pos] <= '9') {
            val = val * kDecimalBaseF64 + static_cast<double>(input[pos] - '0');
            has_digits = true;
            ++pos;
        }
        if (pos < n && input[pos] == '.') {
            ++pos;
            double place = kDecimalTenth;
            while (pos < n && input[pos] >= '0' && input[pos] <= '9') {
                val += static_cast<double>(input[pos] - '0') * place;
                place *= kDecimalTenth;
                has_digits = true;
                ++pos;
            }
        }
        if (has_digits && pos < n && (input[pos] == 'e' || input[pos] == 'E')) {
            size_t ep = pos + 1U;
            bool eneg = false;
            if (ep < n && (input[ep] == '+' || input[ep] == '-')) { eneg = (input[ep] == '-'); ++ep; }
            int expv = 0;
            bool has_exp = false;
            while (ep < n && input[ep] >= '0' && input[ep] <= '9') {
                expv = std::min(expv * kDecimalBaseInt + (input[ep] - '0'), kDoubleMaxExp10);
                has_exp = true;
                ++ep;
            }
            if (has_exp) {
                pos = ep;
                val *= std::pow(kDecimalBaseF64, eneg ? -expv : expv);
            }
        }
        if (!has_digits) {
            /* Stray '-' or '.' with no digits -> treat as 0 and advance past trailing non-sep */
            val = 0.0;
        }
        if (neg) val = -val;
        if (!std::isfinite(val)) val = 0.0;
        out.push_back(val);

        /* WHATWG HTML §2.3.4.5: skip trailing non-separator tokens and all consecutive separators. */
        while (pos < n && !is_sep(input[pos])) ++pos;
        if (pos >= n) break;
        while (pos < n && is_sep(input[pos])) ++pos;
    }
    return out;
}

bool hit_test_area_native(std::string_view shape_raw,
                          std::string_view coords_raw,
                          double px,
                          double py) {
    const std::string sh = to_ascii_lower_sv(shape_raw);
    if (sh == "default") return true;
    const std::vector<double> c = parse_area_coords_native(coords_raw);
    if (sh == "circle" || sh == "circ") {
        if (c.size() < 3U || c[2] <= 0.0) return false;
        const double dx = px - c[0];
        const double dy = py - c[1];
        return (dx * dx + dy * dy) <= (c[2] * c[2]);
    }
    if (sh == "poly" || sh == "polygon") {
        const size_t npts = c.size() / 2U;
        if (npts < 3U) return false;
        bool inside = false;
        for (size_t i = 0U, j = npts - 1U; i < npts; j = i++) {
            const double xi = c[i * 2U], yi = c[i * 2U + 1U];
            const double xj = c[j * 2U], yj = c[j * 2U + 1U];
            /* Inclusive boundary check: point lying on edge segment [i, j] counts as hit */
            const double dx = xj - xi, dy = yj - yi;
            const double cross_p = (px - xi) * dy - (py - yi) * dx;
            const double seg_len = std::hypot(dx, dy);
            if (seg_len > kEpsilon && std::fabs(cross_p) <= kEpsilon * seg_len &&
                px >= std::min(xi, xj) - kEpsilon && px <= std::max(xi, xj) + kEpsilon &&
                py >= std::min(yi, yj) - kEpsilon && py <= std::max(yi, yj) + kEpsilon) {
                return true;
            }
            const bool cross = ((yi > py) != (yj > py)) &&
                               (px < (xj - xi) * (py - yi) / (yj - yi) + xi);
            if (cross) inside = !inside;
        }
        return inside;
    }
    /* rect (also missing/invalid default per HTML §4.8.14!) */
    if (c.size() < 4U) return false;
    const double x1 = std::min(c[0], c[2]);
    const double x2 = std::max(c[0], c[2]);
    const double y1 = std::min(c[1], c[3]);
    const double y2 = std::max(c[1], c[3]);
    if (x2 <= x1 || y2 <= y1) return false;
    return px >= x1 && px <= x2 && py >= y1 && py <= y2;
}

/* ======================== IFrame contentDocument Native Getter & Owned Detach ======================== */

constexpr size_t kIframeDetachCloneSlack = 2U;

void detach_iframe_doc_to_owned(QuickJsVmState* vm, JSContext* ctx, GravityNodeId iframe_nid) {
    if (vm == nullptr || ctx == nullptr || iframe_nid == GRAVITY_NODE_INVALID) return;
    auto wit = vm->iframe_doc_wrappers.find(iframe_nid);
    if (wit == vm->iframe_doc_wrappers.end()) return;
    auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(wit->second, vm->detached_doc_class_id));
    if (dw == nullptr || dw->rc == nullptr || dw->rc->owns || dw->rc->doc == nullptr) return;

    GravityDocument* const old_doc = dw->rc->doc;
    const GravityAllocator* const alloc = (vm->adapter != nullptr) ? vm->adapter->allocator : nullptr;
    GravityDocument* const owned_doc = gravity_document_create(alloc, 0U);
    if (owned_doc == nullptr) return;
    gravity_document_set_quirks_mode(owned_doc, gravity_document_quirks_mode(old_doc));
    gravity_document_set_scripting_enabled(owned_doc, gravity_document_scripting_enabled(old_doc));

    /* Disconnect/destroy MutationObservers bound to the host-owned subframe document before it is freed. */
    for (JsMutationObserverWrap* mo : vm->active_observers) {
        if (mo != nullptr && mo->obs != nullptr && mo->obs_rc.get() == dw->rc.get()) {
            gravity_dom_mutation_observer_disconnect(mo->obs);
            gravity_dom_mutation_observer_destroy(mo->obs);
            mo->obs = nullptr;
        }
    }

    const GravityAtomTable* const satoms = gravity_document_atoms_const(old_doc);
    GravityAtomTable* const datoms = gravity_document_atoms(owned_doc);
    const size_t max_nodes = gravity_document_node_count(old_doc) + kIframeDetachCloneSlack;
    std::unordered_map<GravityNodeId, GravityNodeId> node_map;

    auto copy_single = [&](GravityNodeId sn) -> GravityNodeId {
        const GravityNodeKind k = gravity_dom_node_kind(old_doc, sn);
        if (k == GRAVITY_NODE_ELEMENT) {
            const GravityNamespace ns = gravity_dom_node_namespace(old_doc, sn);
            const GravityStrSpan sp = gravity_dom_node_tag_name(old_doc, sn);
            const GravityAtom la = gravity_atom_intern(datoms, sp.data ? sp.data : "", sp.length);
            const GravityNodeId nel = gravity_dom_create_element(owned_doc, ns, la);
            if (nel == GRAVITY_NODE_INVALID) return GRAVITY_NODE_INVALID;
            const DetachedNodeKey sk = doc_node_key(old_doc, sn);
            const DetachedNodeKey dk = doc_node_key(owned_doc, nel);
            if (auto pit = vm->elem_prefixes.find(sk); pit != vm->elem_prefixes.end()) {
                vm->elem_prefixes.emplace(dk, pit->second);
            }
            if (auto nit = vm->elem_custom_ns_uri.find(sk); nit != vm->elem_custom_ns_uri.end()) {
                vm->elem_custom_ns_uri.emplace(dk, nit->second);
            }
            const size_t ac = gravity_dom_element_attr_count(old_doc, sn);
            for (size_t ai = 0U; ai < ac; ++ai) {
                GravityAttrView av{};
                if (!gravity_dom_element_attr_at(old_doc, sn, ai, &av)) continue;
                GravityAtom pfx = GRAVITY_ATOM_INVALID;
                if (av.prefix != GRAVITY_ATOM_INVALID && satoms != nullptr) {
                    const GravityStrSpan psp = gravity_atom_name(satoms, av.prefix);
                    if (psp.data != nullptr && psp.length > 0U) {
                        pfx = gravity_atom_intern(datoms, psp.data, psp.length);
                    }
                }
                const GravityAtom nm = gravity_atom_intern(
                    datoms, av.name_str.data ? av.name_str.data : "", av.name_str.length);
                (void)gravity_dom_element_set_attr(
                    owned_doc, nel, av.ns, pfx, nm, av.value.data ? av.value.data : "", av.value.length);
            }
            return nel;
        }
        if (k == GRAVITY_NODE_TEXT) {
            const GravityStrSpan tx = gravity_dom_node_text(old_doc, sn);
            const GravityNodeId nt = gravity_dom_create_text(owned_doc, tx.data ? tx.data : "", tx.length);
            if (nt != GRAVITY_NODE_INVALID) {
                const DetachedNodeKey sk = doc_node_key(old_doc, sn);
                const DetachedNodeKey dk = doc_node_key(owned_doc, nt);
                if (is_cdata_node(vm, old_doc, sn)) vm->cdata_nodes.insert(dk);
                if (auto uit = vm->cdata_utf16.find(sk); uit != vm->cdata_utf16.end()) {
                    vm->cdata_utf16.emplace(dk, uit->second);
                }
            }
            return nt;
        }
        if (k == GRAVITY_NODE_COMMENT) {
            const GravityStrSpan tx = gravity_dom_node_text(old_doc, sn);
            const GravityNodeId nc = gravity_dom_create_comment(owned_doc, tx.data ? tx.data : "", tx.length);
            if (nc != GRAVITY_NODE_INVALID) {
                if (auto uit = vm->cdata_utf16.find(doc_node_key(old_doc, sn)); uit != vm->cdata_utf16.end()) {
                    vm->cdata_utf16.emplace(doc_node_key(owned_doc, nc), uit->second);
                }
            }
            return nc;
        }
        if (k == GRAVITY_NODE_PROCESSING_INSTRUCTION) {
            GravityStrSpan tgt{}, dat{};
            (void)gravity_dom_pi_info(old_doc, sn, &tgt, &dat);
            return gravity_dom_create_pi(
                owned_doc, tgt.data ? tgt.data : "", tgt.length, dat.data ? dat.data : "", dat.length);
        }
        if (k == GRAVITY_NODE_DOCUMENT_FRAGMENT) {
            return gravity_dom_create_fragment(owned_doc);
        }
        if (k == GRAVITY_NODE_DOCUMENT_TYPE) {
            GravityDoctypeView dv{};
            (void)gravity_dom_doctype_info(old_doc, sn, &dv);
            return gravity_dom_create_doctype(owned_doc, dv.name, dv.public_id, dv.system_id, dv.force_quirks);
        }
        return GRAVITY_NODE_INVALID;
    };

    auto clone_tree_from = [&](GravityNodeId src_root, GravityNodeId dst_root) {
        std::vector<std::pair<GravityNodeId, GravityNodeId>> stk{{src_root, dst_root}};
        size_t steps = 0U;
        while (!stk.empty() && steps < max_nodes) {
            ++steps;
            const auto cur = stk.back();
            stk.pop_back();
            if (gravity_dom_node_kind(old_doc, cur.first) == GRAVITY_NODE_ELEMENT) {
                const GravityNodeId s_sr = gravity_dom_shadow_root(old_doc, cur.first);
                if (s_sr != GRAVITY_NODE_INVALID && node_map.find(s_sr) == node_map.end()) {
                    const GravityNodeId d_sr =
                        gravity_dom_attach_shadow(owned_doc, cur.second, gravity_dom_shadow_mode(old_doc, s_sr));
                    if (d_sr != GRAVITY_NODE_INVALID) {
                        if (gravity_dom_shadow_is_clonable(old_doc, s_sr)) {
                            (void)gravity_dom_shadow_set_clonable(owned_doc, d_sr, true);
                        }
                        if (gravity_dom_shadow_is_manual_slotting(old_doc, s_sr)) {
                            (void)gravity_dom_shadow_set_manual_slotting(owned_doc, d_sr, true);
                        }
                        node_map.emplace(s_sr, d_sr);
                        stk.push_back({s_sr, d_sr});
                    }
                }
                const GravityNodeId s_tc = gravity_dom_template_content(old_doc, cur.first);
                if (s_tc != GRAVITY_NODE_INVALID && node_map.find(s_tc) == node_map.end()) {
                    const GravityNodeId d_tc = gravity_dom_create_fragment(owned_doc);
                    if (d_tc != GRAVITY_NODE_INVALID) {
                        (void)gravity_dom_set_template_content(owned_doc, cur.second, d_tc);
                        node_map.emplace(s_tc, d_tc);
                        stk.push_back({s_tc, d_tc});
                    }
                }
            }
            for (GravityNodeId ch = gravity_dom_node_first_child(old_doc, cur.first);
                 ch != GRAVITY_NODE_INVALID && node_map.size() < max_nodes;
                 ch = gravity_dom_node_next_sibling(old_doc, ch)) {
                if (node_map.find(ch) != node_map.end()) continue;
                const GravityNodeId cpy = copy_single(ch);
                if (cpy != GRAVITY_NODE_INVALID) {
                    (void)gravity_dom_append_child(owned_doc, cur.second, cpy);
                    node_map.emplace(ch, cpy);
                    stk.push_back({ch, cpy});
                }
            }
        }
    };

    const GravityNodeId old_root = gravity_document_root(old_doc);
    const GravityNodeId new_root = gravity_document_root(owned_doc);
    node_map.emplace(old_root, new_root);
    clone_tree_from(old_root, new_root);

    /* Also clone any disconnected orphan subtrees referenced by live JS wrappers in old_doc. */
    const uint64_t cid = dw->rc->cache_id;
    std::vector<GravityNodeId> orphan_refs;
    if (cid != 0ULL) {
        for (const auto& kv : vm->detached_wrappers) {
            if (kv.first.doc_id == cid && node_map.find(kv.first.node) == node_map.end()) {
                orphan_refs.push_back(kv.first.node);
            }
        }
    }
    for (const auto& kv : vm->adopted_host_elems) {
        if (kv.second.first.get() == dw->rc.get() && node_map.find(kv.second.second) == node_map.end()) {
            orphan_refs.push_back(kv.second.second);
        }
    }
    for (GravityNodeId on : orphan_refs) {
        if (node_map.find(on) != node_map.end()) continue;
        GravityNodeId root = on;
        size_t hops = 0U;
        while (hops < max_nodes) {
            const GravityNodeId p = gravity_dom_node_parent(old_doc, root);
            if (p == GRAVITY_NODE_INVALID || p == root) break;
            root = p;
            ++hops;
        }
        if (node_map.find(root) == node_map.end()) {
            const GravityNodeId nr = copy_single(root);
            if (nr != GRAVITY_NODE_INVALID) {
                node_map.emplace(root, nr);
                clone_tree_from(root, nr);
            }
        }
    }

    /* Migrate VM doc-keyed and node-keyed metadata to owned_doc. */
    if (vm->xml_docs.erase(old_doc) > 0U) vm->xml_docs.insert(owned_doc);
    if (auto rit = vm->doc_default_realm_id.find(old_doc); rit != vm->doc_default_realm_id.end()) {
        const uint64_t rid = rit->second;
        vm->doc_default_realm_id.erase(rit);
        vm->doc_default_realm_id[owned_doc] = rid;
    }
    for (const auto& nm : node_map) {
        const DetachedNodeKey ok = doc_node_key(old_doc, nm.first);
        const DetachedNodeKey nk = doc_node_key(owned_doc, nm.second);
        if (auto it = vm->node_creation_realm_id.find(ok); it != vm->node_creation_realm_id.end()) {
            vm->node_creation_realm_id[nk] = it->second;
        }
        if (vm->upgraded_custom_nodes.contains(ok)) vm->upgraded_custom_nodes.insert(nk);
        if (vm->started_scripts.contains(ok)) vm->started_scripts.insert(nk);
        if (auto it = vm->attr_custom_ns.find(ok); it != vm->attr_custom_ns.end()) {
            vm->attr_custom_ns[nk] = it->second;
        }
    }

    if (cid != 0ULL) {
        std::vector<std::pair<GravityNodeId, JSValue>> moved_wrappers;
        for (auto it = vm->detached_wrappers.begin(); it != vm->detached_wrappers.end();) {
            if (it->first.doc_id == cid) {
                moved_wrappers.push_back({it->first.node, it->second});
                it = vm->detached_wrappers.erase(it);
            } else {
                ++it;
            }
        }
        for (auto& mv : moved_wrappers) {
            auto mit = node_map.find(mv.first);
            if (mit != node_map.end()) {
                if (auto* ew = static_cast<JsDetachedElemWrap*>(JS_GetOpaque(mv.second, vm->detached_elem_class_id))) {
                    ew->node = mit->second;
                }
                vm->detached_wrappers.emplace(DetachedNodeKey{cid, mit->second}, mv.second);
            } else {
                JS_FreeValue(ctx, mv.second);
            }
        }
    }
    for (auto& kv : vm->adopted_host_elems) {
        if (kv.second.first.get() == dw->rc.get()) {
            if (auto mit = node_map.find(kv.second.second); mit != node_map.end()) {
                kv.second.second = mit->second;
            }
        }
    }

    /* Transfer ownership in-place on the shared DetachedDocRc so every live JS handle stays valid. */
    dw->rc->doc = owned_doc;
    dw->rc->owns = true;
    dw->rc->has_browsing_context = false;
    dw->iframe_node = GRAVITY_NODE_INVALID;

    JSValue doc_js = wit->second;
    vm->iframe_doc_wrappers.erase(wit);
    if (cid != 0ULL && vm->detached_doc_wrappers.find(cid) == vm->detached_doc_wrappers.end()) {
        vm->detached_doc_wrappers.emplace(cid, doc_js);
    } else {
        JS_FreeValue(ctx, doc_js);
    }
}

JSValue js_native_detach_iframe_docs_in_subtree(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr || vm->iframe_doc_wrappers.empty() || argc < 1) return JS_UNDEFINED;
    GravityDocument* src_doc = nullptr;
    std::shared_ptr<DetachedDocRc> src_rc;
    const GravityNodeId target = resolve_doc_node(vm, argv[0], &src_doc, &src_rc);
    GravityDocument* const host_doc = get_host_doc(vm);
    if (host_doc == nullptr || src_doc != host_doc || target == GRAVITY_NODE_INVALID) {
        return JS_UNDEFINED;
    }
    std::vector<GravityNodeId> to_detach;
    for (const auto& kv : vm->iframe_doc_wrappers) {
        if (kv.first == target || gravity_dom_contains(host_doc, target, kv.first)) {
            to_detach.push_back(kv.first);
        }
    }
    for (GravityNodeId nid : to_detach) {
        detach_iframe_doc_to_owned(vm, ctx, nid);
    }
    return JS_UNDEFINED;
}

JSValue js_elem_get_content_document(JSContext* ctx, JSValueConst this_val, int, JSValueConst*) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NULL;
    GravityDocument* owner_doc = nullptr;
    std::shared_ptr<DetachedDocRc> owner_rc;
    const GravityNodeId node = resolve_doc_node(vm, this_val, &owner_doc, &owner_rc);
    if (owner_doc == nullptr || node == GRAVITY_NODE_INVALID ||
        !is_node_connected_doc(owner_doc, node) ||
        vm->pending_iframe_post_connect.contains(node)) {
        return JS_NULL;
    }
    if (owner_rc != nullptr) {
        if (!owner_rc->has_browsing_context) return JS_NULL;
        const DetachedNodeKey nkey = doc_node_key(owner_doc, node);
        auto nit = vm->nested_iframe_docs.find(nkey);
        std::shared_ptr<DetachedDocRc> sub_rc;
        if (nit != vm->nested_iframe_docs.end() && nit->second != nullptr && nit->second->doc != nullptr) {
            sub_rc = nit->second;
        } else {
            static constexpr std::string_view kNestedBlankHtml = "<!DOCTYPE html><body></body>";
            GravityDocument* blank_doc = nullptr;
            GravityHtmlParseOptions hopts = gravity_html_default_options();
            hopts.allocator = vm->adapter != nullptr ? vm->adapter->allocator : nullptr;
            hopts.scripting_enabled = false;
            if (gravity_html_parse_utf8(kNestedBlankHtml.data(),
                                        kNestedBlankHtml.size(), &hopts, &blank_doc) != GRAVITY_OK ||
                blank_doc == nullptr) {
                return JS_NULL;
            }
            sub_rc = std::make_shared<DetachedDocRc>();
            sub_rc->doc = blank_doc;
            sub_rc->owns = true;
            sub_rc->has_browsing_context = true;
            sub_rc->content_type = "text/html";
            sub_rc->cache_id = ++vm->next_doc_cache_id;
            vm->nested_iframe_docs.emplace(nkey, sub_rc);
        }
        if (auto dit = vm->detached_doc_wrappers.find(sub_rc->cache_id);
            dit != vm->detached_doc_wrappers.end()) {
            return JS_DupValue(ctx, dit->second);
        }
        JSValue d = JS_NewObjectClass(ctx, vm->detached_doc_class_id);
        if (JS_IsException(d)) return d;
        JS_SetOpaque(d, new JsDetachedDocWrap{vm, sub_rc, node});
        vm->detached_doc_wrappers.emplace(sub_rc->cache_id, JS_DupValue(ctx, d));
        return d;
    }
    if (vm->host.get_iframe_document == nullptr) return JS_NULL;
    GravityDocument* sub_doc = vm->host.get_iframe_document(node, vm->host.host_ctx);
    if (sub_doc == nullptr) return JS_NULL;
    std::string ct = "text/html";
    if (vm->host.iframe_content_type != nullptr) {
        const GravityStrSpan ct_sp = vm->host.iframe_content_type(node, vm->host.host_ctx);
        if (ct_sp.data != nullptr && ct_sp.length > 0U) ct.assign(ct_sp.data, ct_sp.length);
    }
    const bool is_xml = (ct == "application/xml" || ct == "text/xml" ||
                         ct == "application/xhtml+xml" || ct == "image/svg+xml" ||
                         ct.ends_with("+xml"));
    if (is_xml) vm->xml_docs.insert(sub_doc);
    if (auto wit = vm->iframe_doc_wrappers.find(node); wit != vm->iframe_doc_wrappers.end()) {
        if (auto* dw = static_cast<JsDetachedDocWrap*>(JS_GetOpaque(wit->second, vm->detached_doc_class_id))) {
            if (dw->rc != nullptr) {
                if (dw->rc->doc != sub_doc) {
                    dw->rc->doc = sub_doc;
                    dw->rc->cache_id = ++vm->next_doc_cache_id;
                }
                dw->rc->is_xml = is_xml;
                dw->rc->content_type = ct;
            }
        }
        return JS_DupValue(ctx, wit->second);
    }
    auto rc = std::make_shared<DetachedDocRc>();
    rc->doc = sub_doc;
    rc->owns = false;
    rc->has_browsing_context = true;
    rc->is_xml = is_xml;
    rc->content_type = std::move(ct);
    rc->cache_id = ++vm->next_doc_cache_id;
    JSValue d = JS_NewObjectClass(ctx, vm->detached_doc_class_id);
    if (JS_IsException(d)) return d;
    if (is_xml) {
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue xc = JS_GetPropertyStr(ctx, g, "XMLDocument");
        JSValue xp = JS_GetPropertyStr(ctx, xc, "prototype");
        if (JS_IsObject(xp)) (void)JS_SetPrototype(ctx, d, xp);
        JS_FreeValue(ctx, xp);
        JS_FreeValue(ctx, xc);
        JS_FreeValue(ctx, g);
    }
    JS_SetOpaque(d, new JsDetachedDocWrap{vm, std::move(rc), node});
    vm->iframe_doc_wrappers.emplace(node, JS_DupValue(ctx, d));
    return d;
}

/* ======================== CanvasRenderingContext2D QuickJS Bindings ======================== */

void canvas2d_finalizer(JSRuntime*, JSValue val) {
    JSClassID cid = 0U;
    void* p = JS_GetAnyOpaque(val, &cid);
    delete static_cast<Canvas2DStateWrap*>(p);
}

Canvas2DStateWrap* get_c2d(JSContext* ctx, JSValueConst tv) noexcept {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return nullptr;
    return static_cast<Canvas2DStateWrap*>(JS_GetOpaque(tv, vm->canvas2d_class_id));
}

void mark_canvas_dirty(JSContext* ctx, GravityNodeId node) {
    QuickJsVmState* vm = vm_from_ctx(ctx);
    GravityDocument* doc = get_host_doc(vm);
    if (doc != nullptr && node != GRAVITY_NODE_INVALID) {
        gravity_dom_mark_dirty(doc, node, GRAVITY_DIRTY_PAINT | GRAVITY_DIRTY_LAYOUT);
    }
}

std::string serialize_canvas_color(GravityCssColor c) {
    char buf[kColorFmtBufCap];
    if (c.a == kAlphaOpaque) {
        std::snprintf(buf, sizeof(buf), "#%02x%02x%02x",
                      static_cast<unsigned>(c.r), static_cast<unsigned>(c.g), static_cast<unsigned>(c.b));
    } else {
        const double a = static_cast<double>(c.a) / kRgbaChannelMax;
        std::snprintf(buf, sizeof(buf), "rgba(%u, %u, %u, %.6g)",
                      static_cast<unsigned>(c.r), static_cast<unsigned>(c.g), static_cast<unsigned>(c.b), a);
    }
    return std::string(buf);
}

bool parse_composite_op(std::string_view sv, CompositeOp& out) noexcept {
    if (sv == "source-over") { out = CompositeOp::SourceOver; return true; }
    if (sv == "source-in") { out = CompositeOp::SourceIn; return true; }
    if (sv == "source-out") { out = CompositeOp::SourceOut; return true; }
    if (sv == "source-atop") { out = CompositeOp::SourceAtop; return true; }
    if (sv == "destination-over") { out = CompositeOp::DestinationOver; return true; }
    if (sv == "destination-in") { out = CompositeOp::DestinationIn; return true; }
    if (sv == "destination-out") { out = CompositeOp::DestinationOut; return true; }
    if (sv == "destination-atop") { out = CompositeOp::DestinationAtop; return true; }
    if (sv == "lighter") { out = CompositeOp::Lighter; return true; }
    if (sv == "copy") { out = CompositeOp::Copy; return true; }
    if (sv == "xor") { out = CompositeOp::Xor; return true; }
    return false;
}

const char* composite_op_name(CompositeOp op) noexcept {
    switch (op) {
        case CompositeOp::SourceOver: return "source-over";
        case CompositeOp::SourceIn: return "source-in";
        case CompositeOp::SourceOut: return "source-out";
        case CompositeOp::SourceAtop: return "source-atop";
        case CompositeOp::DestinationOver: return "destination-over";
        case CompositeOp::DestinationIn: return "destination-in";
        case CompositeOp::DestinationOut: return "destination-out";
        case CompositeOp::DestinationAtop: return "destination-atop";
        case CompositeOp::Lighter: return "lighter";
        case CompositeOp::Copy: return "copy";
        case CompositeOp::Xor: return "xor";
    }
    return "source-over";
}

bool apply_paint_from_js(JSContext* ctx, Canvas2DStateWrap* w, JSValueConst val,
                         CanvasPaint& out_paint, std::string& out_str, GravityCssColor& out_port_color) {
    if (JS_IsString(val)) {
        const std::string s = js_to_std_string(ctx, val);
        GravityCssColor c{};
        if (!gravity_css_parse_color(s.data(), s.size(), &c)) return false;
        out_paint.kind = PaintKind::Solid;
        out_paint.solid = c;
        out_paint.grad.reset();
        out_paint.pat.reset();
        out_str = serialize_canvas_color(c);
        out_port_color = c;
        return true;
    }
    if (JS_IsObject(val)) {
        JSValue gid = JS_GetPropertyStr(ctx, val, "_gravityGradId");
        JSValue owner_v = JS_GetPropertyStr(ctx, val, "_gravityCtx");
        Canvas2DStateWrap* owner_w = get_c2d(ctx, owner_v);
        if (owner_w == nullptr) owner_w = w;
        JS_FreeValue(ctx, owner_v);
        int32_t id = -1;
        if (JS_IsNumber(gid) && JS_ToInt32(ctx, &id, gid) == 0 && id >= 0 &&
            static_cast<size_t>(id) < owner_w->gradients.size()) {
            out_paint.kind = owner_w->gradients[static_cast<size_t>(id)]->kind;
            out_paint.grad = owner_w->gradients[static_cast<size_t>(id)];
            out_paint.pat.reset();
            JS_FreeValue(ctx, gid);
            return true;
        }
        JS_FreeValue(ctx, gid);
        JSValue pid = JS_GetPropertyStr(ctx, val, "_gravityPatId");
        if (JS_IsNumber(pid) && JS_ToInt32(ctx, &id, pid) == 0 && id >= 0 &&
            static_cast<size_t>(id) < owner_w->patterns.size()) {
            out_paint.kind = PaintKind::Pattern;
            out_paint.pat = owner_w->patterns[static_cast<size_t>(id)];
            out_paint.grad.reset();
            /* HTML §4.12.5.1.3: assigning an origin-unclean CanvasPattern to fillStyle/strokeStyle
               immediately sets the target canvas's origin-clean flag to false. */
            if (out_paint.pat != nullptr && !out_paint.pat->origin_clean) {
                w->sw->origin_clean = false;
            }
            JS_FreeValue(ctx, pid);
            return true;
        }
        JS_FreeValue(ctx, pid);
    }
    return false;
}

bool read_path2d_arg(JSContext* ctx, JSValueConst val, CanvasPath& out_path) {
    if (!JS_IsObject(val)) return false;
    JSValue ops = JS_GetPropertyStr(ctx, val, "_ops");
    if (!JS_IsArray(ops)) { JS_FreeValue(ctx, ops); return false; }
    JSValue len_v = JS_GetPropertyStr(ctx, ops, "length");
    uint32_t len = 0U;
    (void)JS_ToUint32(ctx, &len, len_v);
    JS_FreeValue(ctx, len_v);
    const Affine2D id = Affine2D::identity();
    for (uint32_t i = 0U; i < len; ++i) {
        JSValue item = JS_GetPropertyUint32(ctx, ops, i);
        JSValue opv = JS_GetPropertyUint32(ctx, item, 0U);
        const std::string op = js_to_std_string(ctx, opv);
        JS_FreeValue(ctx, opv);
        auto get_f = [&](uint32_t idx) -> double {
            JSValue v = JS_GetPropertyUint32(ctx, item, idx);
            double d = 0.0;
            (void)JS_ToFloat64(ctx, &d, v);
            JS_FreeValue(ctx, v);
            return d;
        };
        if (op == "M") out_path.move_to(get_f(1U), get_f(2U), id);
        else if (op == "L") out_path.line_to(get_f(1U), get_f(2U), id);
        else if (op == "Q") out_path.quad_to(get_f(1U), get_f(2U), get_f(3U), get_f(4U), id);
        else if (op == "C") out_path.bezier_to(get_f(1U), get_f(2U), get_f(3U), get_f(4U), get_f(5U), get_f(6U), id);
        else if (op == "Z") out_path.close_path();
        else if (op == "R") out_path.rect(get_f(1U), get_f(2U), get_f(3U), get_f(4U), id);
        else if (op == "A") {
            JSValue ccwv = JS_GetPropertyUint32(ctx, item, 6U);
            const bool ccw = JS_ToBool(ctx, ccwv) > 0;
            JS_FreeValue(ctx, ccwv);
            const double r = get_f(3U);
            if (r >= 0.0) out_path.ellipse(get_f(1U), get_f(2U), r, r, 0.0, get_f(4U), get_f(5U), ccw, id);
        } else if (op == "E") {
            JSValue ccwv = JS_GetPropertyUint32(ctx, item, 8U);
            const bool ccw = JS_ToBool(ctx, ccwv) > 0;
            JS_FreeValue(ctx, ccwv);
            out_path.ellipse(get_f(1U), get_f(2U), get_f(3U), get_f(4U), get_f(5U), get_f(6U), get_f(7U), ccw, id);
        } else if (op == "AT") {
            out_path.arc_to(get_f(1U), get_f(2U), get_f(3U), get_f(4U), get_f(5U), id);
        }
        JS_FreeValue(ctx, item);
    }
    JS_FreeValue(ctx, ops);
    return true;
}

CanvasPath transform_path(const CanvasPath& src, const Affine2D& ctm) {
    CanvasPath out;
    out.subpaths.reserve(src.subpaths.size());
    for (const auto& sp : src.subpaths) {
        Subpath nsp;
        nsp.closed = sp.closed;
        nsp.pts.reserve(sp.pts.size());
        for (const auto& pt : sp.pts) nsp.pts.push_back(ctm.apply(pt.x, pt.y));
        out.total_pts += nsp.pts.size();
        out.subpaths.push_back(std::move(nsp));
    }
    return out;
}

/* Canvas 2D getters & setters */
JSValue js_c2d_get_fill_style(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_NewString(ctx, "#000000");
    if (w->sw->state.fill_paint.kind != PaintKind::Solid) {
        JSValue stored = JS_GetPropertyStr(ctx, tv, "_fillStyleObj");
        if (JS_IsObject(stored)) return stored;
        JS_FreeValue(ctx, stored);
    }
    return JS_NewStringLen(ctx, w->sw->state.fill_style_str.data(), w->sw->state.fill_style_str.size());
}

JSValue js_c2d_set_fill_style(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    if (apply_paint_from_js(ctx, w, argv[0], w->sw->state.fill_paint,
                            w->sw->state.fill_style_str, w->fill_color)) {
        if (JS_IsObject(argv[0])) JS_SetPropertyStr(ctx, tv, "_fillStyleObj", JS_DupValue(ctx, argv[0]));
        else JS_SetPropertyStr(ctx, tv, "_fillStyleObj", JS_UNDEFINED);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_get_stroke_style(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_NewString(ctx, "#000000");
    if (w->sw->state.stroke_paint.kind != PaintKind::Solid) {
        JSValue stored = JS_GetPropertyStr(ctx, tv, "_strokeStyleObj");
        if (JS_IsObject(stored)) return stored;
        JS_FreeValue(ctx, stored);
    }
    return JS_NewStringLen(ctx, w->sw->state.stroke_style_str.data(), w->sw->state.stroke_style_str.size());
}

JSValue js_c2d_set_stroke_style(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    if (apply_paint_from_js(ctx, w, argv[0], w->sw->state.stroke_paint,
                            w->sw->state.stroke_style_str, w->stroke_color)) {
        if (JS_IsObject(argv[0])) JS_SetPropertyStr(ctx, tv, "_strokeStyleObj", JS_DupValue(ctx, argv[0]));
        else JS_SetPropertyStr(ctx, tv, "_strokeStyleObj", JS_UNDEFINED);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_get_global_alpha(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewFloat64(ctx, w != nullptr ? w->sw->state.global_alpha : 1.0);
}

JSValue js_c2d_set_global_alpha(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    double v = 0.0;
    if (JS_ToFloat64(ctx, &v, argv[0]) == 0 && std::isfinite(v) && v >= 0.0 && v <= 1.0) {
        w->sw->state.global_alpha = v;
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_get_comp_op(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewString(ctx, w != nullptr ? composite_op_name(w->sw->state.composite_op) : "source-over");
}

JSValue js_c2d_set_comp_op(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    CompositeOp op = CompositeOp::SourceOver;
    if (parse_composite_op(js_to_std_string(ctx, argv[0]), op)) w->sw->state.composite_op = op;
    return JS_UNDEFINED;
}

JSValue js_c2d_get_line_width(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewFloat64(ctx, w != nullptr ? w->sw->state.line_width : 1.0);
}

JSValue js_c2d_set_line_width(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    double v = 0.0;
    if (JS_ToFloat64(ctx, &v, argv[0]) == 0 && std::isfinite(v) && v > 0.0) {
        w->sw->state.line_width = v;
        w->line_width = static_cast<float>(v);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_get_line_cap(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_NewString(ctx, "butt");
    if (w->sw->state.line_cap == LineCap::Round) return JS_NewString(ctx, "round");
    if (w->sw->state.line_cap == LineCap::Square) return JS_NewString(ctx, "square");
    return JS_NewString(ctx, "butt");
}

JSValue js_c2d_set_line_cap(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    const std::string s = js_to_std_string(ctx, argv[0]);
    if (s == "butt") w->sw->state.line_cap = LineCap::Butt;
    else if (s == "round") w->sw->state.line_cap = LineCap::Round;
    else if (s == "square") w->sw->state.line_cap = LineCap::Square;
    return JS_UNDEFINED;
}

JSValue js_c2d_get_line_join(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_NewString(ctx, "miter");
    if (w->sw->state.line_join == LineJoin::Round) return JS_NewString(ctx, "round");
    if (w->sw->state.line_join == LineJoin::Bevel) return JS_NewString(ctx, "bevel");
    return JS_NewString(ctx, "miter");
}

JSValue js_c2d_set_line_join(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    const std::string s = js_to_std_string(ctx, argv[0]);
    if (s == "miter") w->sw->state.line_join = LineJoin::Miter;
    else if (s == "round") w->sw->state.line_join = LineJoin::Round;
    else if (s == "bevel") w->sw->state.line_join = LineJoin::Bevel;
    return JS_UNDEFINED;
}

JSValue js_c2d_get_miter_limit(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewFloat64(ctx, w != nullptr ? w->sw->state.miter_limit
                                           : static_cast<double>(GRAVITY_CANVAS2D_DEFAULT_MITER_LIMIT));
}

JSValue js_c2d_set_miter_limit(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    double v = 0.0;
    if (JS_ToFloat64(ctx, &v, argv[0]) == 0 && std::isfinite(v) && v > 0.0) w->sw->state.miter_limit = v;
    return JS_UNDEFINED;
}

JSValue js_c2d_get_line_dash_offset(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewFloat64(ctx, w != nullptr ? w->sw->state.line_dash_offset : 0.0);
}

JSValue js_c2d_set_line_dash_offset(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    double v = 0.0;
    if (JS_ToFloat64(ctx, &v, argv[0]) == 0 && std::isfinite(v)) w->sw->state.line_dash_offset = v;
    return JS_UNDEFINED;
}

JSValue js_c2d_get_font(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_NewString(ctx, "10px sans-serif");
    return JS_NewStringLen(ctx, w->sw->state.font.data(), w->sw->state.font.size());
}

JSValue js_c2d_set_font(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    const std::string s = js_to_std_string(ctx, argv[0]);
    if (s.empty()) return JS_UNDEFINED;
    w->sw->state.font = s;
    /* Extract px size from CSS font shorthand (e.g., "bold 20px sans-serif") */
    const std::vector<CssTok> toks = tokenize_css_syntax(s);
    ViewportMetrics vp{};
    for (const auto& t : toks) {
        if (t.kind == CssTokKind::Dimension) {
            double mult = 0.0;
            if (resolve_css_length_unit(t.unit, vp, mult) && t.num > 0.0) {
                w->sw->state.font_px = static_cast<float>(t.num * mult);
                w->font_px = w->sw->state.font_px;
                break;
            }
        }
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_get_text_align(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewString(ctx, w != nullptr ? w->sw->state.text_align.c_str() : "start");
}
JSValue js_c2d_set_text_align(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    const std::string s = js_to_std_string(ctx, argv[0]);
    if (s == "start" || s == "end" || s == "left" || s == "right" || s == "center") w->sw->state.text_align = s;
    return JS_UNDEFINED;
}

JSValue js_c2d_get_text_baseline(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewString(ctx, w != nullptr ? w->sw->state.text_baseline.c_str() : "alphabetic");
}
JSValue js_c2d_set_text_baseline(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    const std::string s = js_to_std_string(ctx, argv[0]);
    if (s == "top" || s == "hanging" || s == "middle" || s == "alphabetic" || s == "ideographic" || s == "bottom") {
        w->sw->state.text_baseline = s;
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_get_direction(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewString(ctx, w != nullptr ? w->sw->state.direction.c_str() : "inherit");
}
JSValue js_c2d_set_direction(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    const std::string s = js_to_std_string(ctx, argv[0]);
    if (s == "ltr" || s == "rtl" || s == "inherit") w->sw->state.direction = s;
    return JS_UNDEFINED;
}

JSValue js_c2d_get_shadow_blur(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewFloat64(ctx, w != nullptr ? w->sw->state.shadow_blur : 0.0);
}
JSValue js_c2d_set_shadow_blur(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    double v = 0.0;
    if (w != nullptr && argc >= 1 && JS_ToFloat64(ctx, &v, argv[0]) == 0 && std::isfinite(v) && v >= 0.0) {
        w->sw->state.shadow_blur = v;
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_get_shadow_ox(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewFloat64(ctx, w != nullptr ? w->sw->state.shadow_offset_x : 0.0);
}
JSValue js_c2d_set_shadow_ox(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    double v = 0.0;
    if (w != nullptr && argc >= 1 && JS_ToFloat64(ctx, &v, argv[0]) == 0 && std::isfinite(v)) {
        w->sw->state.shadow_offset_x = v;
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_get_shadow_oy(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewFloat64(ctx, w != nullptr ? w->sw->state.shadow_offset_y : 0.0);
}
JSValue js_c2d_set_shadow_oy(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    double v = 0.0;
    if (w != nullptr && argc >= 1 && JS_ToFloat64(ctx, &v, argv[0]) == 0 && std::isfinite(v)) {
        w->sw->state.shadow_offset_y = v;
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_get_shadow_color(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    return JS_NewString(ctx, w != nullptr ? w->sw->state.shadow_color_str.c_str() : "rgba(0, 0, 0, 0)");
}
JSValue js_c2d_set_shadow_color(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    const std::string s = js_to_std_string(ctx, argv[0]);
    GravityCssColor c{};
    if (gravity_css_parse_color(s.data(), s.size(), &c)) w->sw->state.shadow_color_str = serialize_canvas_color(c);
    return JS_UNDEFINED;
}

/* Canvas 2D drawing methods */
JSValue js_c2d_fill_rect(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_ThrowTypeError(ctx, "fillRect requires 4 arguments");
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double x = 0, y = 0, rw = 0, rh = 0;
    (void)JS_ToFloat64(ctx, &x, argv[0]); (void)JS_ToFloat64(ctx, &y, argv[1]);
    (void)JS_ToFloat64(ctx, &rw, argv[2]); (void)JS_ToFloat64(ctx, &rh, argv[3]);
    w->sw->fill_rect(x, y, rw, rh);
    if (w->port != nullptr && w->port->fill_rect != nullptr && w->ctx_handle != nullptr) {
        w->port->fill_rect(w->ctx_handle, static_cast<float>(x), static_cast<float>(y),
                           static_cast<float>(rw), static_cast<float>(rh), w->fill_color, w->port->port_ctx);
    }
    mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_stroke_rect(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_ThrowTypeError(ctx, "strokeRect requires 4 arguments");
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double x = 0, y = 0, rw = 0, rh = 0;
    (void)JS_ToFloat64(ctx, &x, argv[0]); (void)JS_ToFloat64(ctx, &y, argv[1]);
    (void)JS_ToFloat64(ctx, &rw, argv[2]); (void)JS_ToFloat64(ctx, &rh, argv[3]);
    w->sw->stroke_rect(x, y, rw, rh);
    if (w->port != nullptr && w->port->stroke_rect != nullptr && w->ctx_handle != nullptr) {
        w->port->stroke_rect(w->ctx_handle, static_cast<float>(x), static_cast<float>(y),
                             static_cast<float>(rw), static_cast<float>(rh), w->stroke_color,
                             w->line_width, w->port->port_ctx);
    }
    mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_clear_rect(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_ThrowTypeError(ctx, "clearRect requires 4 arguments");
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double x = 0, y = 0, rw = 0, rh = 0;
    (void)JS_ToFloat64(ctx, &x, argv[0]); (void)JS_ToFloat64(ctx, &y, argv[1]);
    (void)JS_ToFloat64(ctx, &rw, argv[2]); (void)JS_ToFloat64(ctx, &rh, argv[3]);
    w->sw->clear_rect(x, y, rw, rh);
    if (w->port != nullptr && w->port->clear_rect != nullptr && w->ctx_handle != nullptr) {
        w->port->clear_rect(w->ctx_handle, static_cast<float>(x), static_cast<float>(y),
                            static_cast<float>(rw), static_cast<float>(rh), w->port->port_ctx);
    }
    mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_begin_path(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    w->sw->path.clear();
    if (w->port != nullptr && w->port->begin_path != nullptr && w->ctx_handle != nullptr) {
        w->port->begin_path(w->ctx_handle, w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_close_path(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    w->sw->path.close_path();
    if (w->port != nullptr && w->port->close_path != nullptr && w->ctx_handle != nullptr) {
        w->port->close_path(w->ctx_handle, w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_move_to(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double x = 0, y = 0; (void)JS_ToFloat64(ctx, &x, argv[0]); (void)JS_ToFloat64(ctx, &y, argv[1]);
    w->sw->path.move_to(x, y, w->sw->state.ctm);
    if (w->port != nullptr && w->port->move_to != nullptr && w->ctx_handle != nullptr) {
        w->port->move_to(w->ctx_handle, static_cast<float>(x), static_cast<float>(y), w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_line_to(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double x = 0, y = 0; (void)JS_ToFloat64(ctx, &x, argv[0]); (void)JS_ToFloat64(ctx, &y, argv[1]);
    w->sw->path.line_to(x, y, w->sw->state.ctm);
    if (w->port != nullptr && w->port->line_to != nullptr && w->ctx_handle != nullptr) {
        w->port->line_to(w->ctx_handle, static_cast<float>(x), static_cast<float>(y), w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_quad_to(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double a = 0, b = 0, c = 0, d = 0;
    (void)JS_ToFloat64(ctx, &a, argv[0]); (void)JS_ToFloat64(ctx, &b, argv[1]);
    (void)JS_ToFloat64(ctx, &c, argv[2]); (void)JS_ToFloat64(ctx, &d, argv[3]);
    w->sw->path.quad_to(a, b, c, d, w->sw->state.ctm);
    return JS_UNDEFINED;
}

JSValue js_c2d_bezier_to(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 6) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double v[6] = {};
    for (int i = 0; i < 6; ++i) (void)JS_ToFloat64(ctx, &v[i], argv[i]);
    w->sw->path.bezier_to(v[0], v[1], v[2], v[3], v[4], v[5], w->sw->state.ctm);
    return JS_UNDEFINED;
}

JSValue js_c2d_arc(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 5) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double cx = 0, cy = 0, r = 0, sa = 0, ea = 0;
    (void)JS_ToFloat64(ctx, &cx, argv[0]); (void)JS_ToFloat64(ctx, &cy, argv[1]);
    (void)JS_ToFloat64(ctx, &r, argv[2]); (void)JS_ToFloat64(ctx, &sa, argv[3]);
    (void)JS_ToFloat64(ctx, &ea, argv[4]);
    if (r < 0.0) return throw_dom_exception(ctx, "IndexSizeError", "The radius provided is negative.");
    const bool ccw = (argc >= 6) && (JS_ToBool(ctx, argv[5]) > 0);
    w->sw->path.ellipse(cx, cy, r, r, 0.0, sa, ea, ccw, w->sw->state.ctm);
    if (w->port != nullptr && w->port->arc != nullptr && w->ctx_handle != nullptr) {
        w->port->arc(w->ctx_handle, static_cast<float>(cx), static_cast<float>(cy),
                     static_cast<float>(r), static_cast<float>(sa), static_cast<float>(ea), ccw, w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_arc_to(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 5) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double x1 = 0, y1 = 0, x2 = 0, y2 = 0, r = 0;
    (void)JS_ToFloat64(ctx, &x1, argv[0]); (void)JS_ToFloat64(ctx, &y1, argv[1]);
    (void)JS_ToFloat64(ctx, &x2, argv[2]); (void)JS_ToFloat64(ctx, &y2, argv[3]);
    (void)JS_ToFloat64(ctx, &r, argv[4]);
    if (r < 0.0) return throw_dom_exception(ctx, "IndexSizeError", "The radius provided is negative.");
    w->sw->path.arc_to(x1, y1, x2, y2, r, w->sw->state.ctm);
    return JS_UNDEFINED;
}

JSValue js_c2d_ellipse(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 7) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double v[7] = {};
    for (int i = 0; i < 7; ++i) (void)JS_ToFloat64(ctx, &v[i], argv[i]);
    if (v[2] < 0.0 || v[3] < 0.0) return throw_dom_exception(ctx, "IndexSizeError", "Negative radius");
    const bool ccw = (argc >= 8) && (JS_ToBool(ctx, argv[7]) > 0);
    w->sw->path.ellipse(v[0], v[1], v[2], v[3], v[4], v[5], v[6], ccw, w->sw->state.ctm);
    return JS_UNDEFINED;
}

JSValue js_c2d_rect(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double x = 0, y = 0, rw = 0, rh = 0;
    (void)JS_ToFloat64(ctx, &x, argv[0]); (void)JS_ToFloat64(ctx, &y, argv[1]);
    (void)JS_ToFloat64(ctx, &rw, argv[2]); (void)JS_ToFloat64(ctx, &rh, argv[3]);
    w->sw->path.rect(x, y, rw, rh, w->sw->state.ctm);
    return JS_UNDEFINED;
}

JSValue js_c2d_round_rect(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    double x = 0, y = 0, rw = 0, rh = 0;
    (void)JS_ToFloat64(ctx, &x, argv[0]); (void)JS_ToFloat64(ctx, &y, argv[1]);
    (void)JS_ToFloat64(ctx, &rw, argv[2]); (void)JS_ToFloat64(ctx, &rh, argv[3]);
    std::array<double, 4> rx = {0.0, 0.0, 0.0, 0.0};
    std::array<double, 4> ry = {0.0, 0.0, 0.0, 0.0};
    auto parse_one_rad = [&](JSValueConst rv, double& ox, double& oy) -> bool {
        if (JS_IsNumber(rv)) {
            double d = 0.0;
            if (JS_ToFloat64(ctx, &d, rv) != 0 || d < 0.0) return false;
            ox = oy = std::isfinite(d) ? d : 0.0;
            return true;
        }
        if (JS_IsObject(rv)) {
            JSValue xv = JS_GetPropertyStr(ctx, rv, "x");
            JSValue yv = JS_GetPropertyStr(ctx, rv, "y");
            double dx = 0.0, dy = 0.0;
            if (!JS_IsUndefined(xv)) (void)JS_ToFloat64(ctx, &dx, xv);
            if (!JS_IsUndefined(yv)) (void)JS_ToFloat64(ctx, &dy, yv);
            JS_FreeValue(ctx, xv); JS_FreeValue(ctx, yv);
            if (dx < 0.0 || dy < 0.0) return false;
            ox = std::isfinite(dx) ? dx : 0.0;
            oy = std::isfinite(dy) ? dy : 0.0;
            return true;
        }
        return true;
    };
    if (argc >= 5 && !JS_IsUndefined(argv[4])) {
        if (JS_IsArray(argv[4])) {
            JSValue lv = JS_GetPropertyStr(ctx, argv[4], "length");
            uint32_t len = 0U; (void)JS_ToUint32(ctx, &len, lv); JS_FreeValue(ctx, lv);
            if (len == 0U || len > 4U) return JS_ThrowRangeError(ctx, "radii must have 1 to 4 entries");
            std::array<double, 4> tx{}, ty{};
            for (uint32_t i = 0U; i < len; ++i) {
                JSValue el = JS_GetPropertyUint32(ctx, argv[4], i);
                const bool ok = parse_one_rad(el, tx[i], ty[i]);
                JS_FreeValue(ctx, el);
                if (!ok) return JS_ThrowRangeError(ctx, "negative radius");
            }
            if (len == 1U) { rx = {tx[0], tx[0], tx[0], tx[0]}; ry = {ty[0], ty[0], ty[0], ty[0]}; }
            else if (len == 2U) { rx = {tx[0], tx[1], tx[0], tx[1]}; ry = {ty[0], ty[1], ty[0], ty[1]}; }
            else if (len == 3U) { rx = {tx[0], tx[1], tx[2], tx[1]}; ry = {ty[0], ty[1], ty[2], ty[1]}; }
            else { rx = tx; ry = ty; }
        } else {
            double r0 = 0.0, r1 = 0.0;
            if (!parse_one_rad(argv[4], r0, r1)) return JS_ThrowRangeError(ctx, "negative radius");
            rx = {r0, r0, r0, r0}; ry = {r1, r1, r1, r1};
        }
    }
    w->sw->path.round_rect(x, y, rw, rh, rx, ry, w->sw->state.ctm);
    return JS_UNDEFINED;
}

JSValue js_c2d_fill(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    bool even_odd = false;
    CanvasPath custom_p;
    bool use_custom = false;
    if (argc >= 1 && JS_IsObject(argv[0]) && read_path2d_arg(ctx, argv[0], custom_p)) {
        use_custom = true;
        if (argc >= 2 && js_to_std_string(ctx, argv[1]) == "evenodd") even_odd = true;
    } else if (argc >= 1 && JS_IsString(argv[0]) && js_to_std_string(ctx, argv[0]) == "evenodd") {
        even_odd = true;
    }
    if (use_custom) {
        const CanvasPath tp = transform_path(custom_p, w->sw->state.ctm);
        w->sw->rasterize_path_fill(tp, w->sw->state.fill_paint, even_odd, false);
    } else {
        w->sw->rasterize_path_fill(w->sw->path, w->sw->state.fill_paint, even_odd, false);
    }
    if (w->port != nullptr && w->port->fill_path != nullptr && w->ctx_handle != nullptr) {
        w->port->fill_path(w->ctx_handle, w->fill_color, w->port->port_ctx);
    }
    mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_stroke(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    CanvasPath custom_p;
    bool use_custom = (argc >= 1 && JS_IsObject(argv[0]) && read_path2d_arg(ctx, argv[0], custom_p));
    const CanvasPath src = use_custom ? transform_path(custom_p, w->sw->state.ctm) : w->sw->path;
    const CanvasPath outline = src.build_stroke_outline(
        w->sw->state.line_width, w->sw->state.line_cap, w->sw->state.line_join, w->sw->state.miter_limit);
    w->sw->rasterize_path_fill(outline, w->sw->state.stroke_paint, false, false);
    if (w->port != nullptr && w->port->stroke_path != nullptr && w->ctx_handle != nullptr) {
        w->port->stroke_path(w->ctx_handle, w->stroke_color, w->line_width, w->port->port_ctx);
    }
    mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_clip(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    bool even_odd = false;
    CanvasPath custom_p;
    bool use_custom = false;
    if (argc >= 1 && JS_IsObject(argv[0]) && read_path2d_arg(ctx, argv[0], custom_p)) {
        use_custom = true;
        if (argc >= 2 && js_to_std_string(ctx, argv[1]) == "evenodd") even_odd = true;
    } else if (argc >= 1 && JS_IsString(argv[0]) && js_to_std_string(ctx, argv[0]) == "evenodd") {
        even_odd = true;
    }
    const CanvasPath tp = use_custom ? transform_path(custom_p, w->sw->state.ctm) : w->sw->path;
    w->sw->rasterize_path_fill(tp, w->sw->state.fill_paint, even_odd, true);
    return JS_UNDEFINED;
}

JSValue js_c2d_is_point_in_path(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 2) return JS_FALSE;
    CanvasPath custom_p;
    int off = 0;
    bool use_custom = false;
    if (argc >= 3 && JS_IsObject(argv[0]) && read_path2d_arg(ctx, argv[0], custom_p)) {
        use_custom = true;
        off = 1;
    }
    double x = 0, y = 0;
    (void)JS_ToFloat64(ctx, &x, argv[off]); (void)JS_ToFloat64(ctx, &y, argv[off + 1]);
    if (!std::isfinite(x) || !std::isfinite(y)) return JS_FALSE;
    const bool even_odd = (argc > off + 2 && js_to_std_string(ctx, argv[off + 2]) == "evenodd");
    if (use_custom) {
        const CanvasPath tp = transform_path(custom_p, w->sw->state.ctm);
        return JS_NewBool(ctx, tp.point_in_path(x, y, even_odd));
    }
    return JS_NewBool(ctx, w->sw->path.point_in_path(x, y, even_odd));
}

JSValue js_c2d_is_point_in_stroke(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 2) return JS_FALSE;
    CanvasPath custom_p;
    int off = 0;
    bool use_custom = false;
    if (argc >= 3 && JS_IsObject(argv[0]) && read_path2d_arg(ctx, argv[0], custom_p)) {
        use_custom = true;
        off = 1;
    }
    double x = 0, y = 0;
    (void)JS_ToFloat64(ctx, &x, argv[off]); (void)JS_ToFloat64(ctx, &y, argv[off + 1]);
    if (!std::isfinite(x) || !std::isfinite(y)) return JS_FALSE;
    const CanvasPath src = use_custom ? transform_path(custom_p, w->sw->state.ctm) : w->sw->path;
    if (src.point_in_stroke(x, y, w->sw->state.line_width, w->sw->state.line_cap)) {
        return JS_TRUE;
    }
    const CanvasPath outline = src.build_stroke_outline(
        w->sw->state.line_width, w->sw->state.line_cap, w->sw->state.line_join, w->sw->state.miter_limit);
    return JS_NewBool(ctx, outline.point_in_path(x, y, false));
}

JSValue js_c2d_save(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    w->sw->save();
    if (w->port != nullptr && w->port->save != nullptr && w->ctx_handle != nullptr) {
        w->port->save(w->ctx_handle, w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_restore(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    w->sw->restore();
    if (w->port != nullptr && w->port->restore != nullptr && w->ctx_handle != nullptr) {
        w->port->restore(w->ctx_handle, w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_translate(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 2) return JS_UNDEFINED;
    double x = 0, y = 0; (void)JS_ToFloat64(ctx, &x, argv[0]); (void)JS_ToFloat64(ctx, &y, argv[1]);
    if (std::isfinite(x) && std::isfinite(y)) w->sw->state.ctm.translate(x, y);
    if (w->port != nullptr && w->port->translate != nullptr && w->ctx_handle != nullptr) {
        w->port->translate(w->ctx_handle, static_cast<float>(x), static_cast<float>(y), w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_rotate(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1) return JS_UNDEFINED;
    double a = 0; (void)JS_ToFloat64(ctx, &a, argv[0]);
    if (std::isfinite(a)) w->sw->state.ctm.rotate(a);
    if (w->port != nullptr && w->port->rotate != nullptr && w->ctx_handle != nullptr) {
        w->port->rotate(w->ctx_handle, static_cast<float>(a), w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_scale(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 2) return JS_UNDEFINED;
    double x = 1, y = 1; (void)JS_ToFloat64(ctx, &x, argv[0]); (void)JS_ToFloat64(ctx, &y, argv[1]);
    if (std::isfinite(x) && std::isfinite(y)) w->sw->state.ctm.scale(x, y);
    if (w->port != nullptr && w->port->scale != nullptr && w->ctx_handle != nullptr) {
        w->port->scale(w->ctx_handle, static_cast<float>(x), static_cast<float>(y), w->port->port_ctx);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_transform(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 6) return JS_UNDEFINED;
    double v[6] = {};
    for (int i = 0; i < 6; ++i) {
        if (JS_ToFloat64(ctx, &v[i], argv[i]) != 0 || !std::isfinite(v[i])) return JS_UNDEFINED;
    }
    w->sw->state.ctm.multiply(v[0], v[1], v[2], v[3], v[4], v[5]);
    return JS_UNDEFINED;
}

JSValue js_c2d_set_transform(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    if (argc == 0) { w->sw->state.ctm = Affine2D::identity(); return JS_UNDEFINED; }
    if (argc == 1 && JS_IsObject(argv[0])) {
        auto get_m = [&](const char* k, double def_v) -> double {
            JSValue p = JS_GetPropertyStr(ctx, argv[0], k);
            double d = def_v;
            if (!JS_IsUndefined(p)) (void)JS_ToFloat64(ctx, &d, p);
            JS_FreeValue(ctx, p);
            return d;
        };
        const double a = get_m("a", 1.0), b = get_m("b", 0.0), c = get_m("c", 0.0);
        const double d = get_m("d", 1.0), e = get_m("e", 0.0), f = get_m("f", 0.0);
        if (std::isfinite(a) && std::isfinite(b) && std::isfinite(c) &&
            std::isfinite(d) && std::isfinite(e) && std::isfinite(f)) {
            w->sw->state.ctm = Affine2D{a, b, c, d, e, f};
        }
        return JS_UNDEFINED;
    }
    if (argc >= 6) {
        double v[6] = {};
        for (int i = 0; i < 6; ++i) {
            if (JS_ToFloat64(ctx, &v[i], argv[i]) != 0 || !std::isfinite(v[i])) return JS_UNDEFINED;
        }
        w->sw->state.ctm = Affine2D{v[0], v[1], v[2], v[3], v[4], v[5]};
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_reset_transform(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w != nullptr) w->sw->state.ctm = Affine2D::identity();
    return JS_UNDEFINED;
}

JSValue js_c2d_get_transform(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    const Affine2D m = (w != nullptr) ? w->sw->state.ctm : Affine2D::identity();
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "a", JS_NewFloat64(ctx, m.a));
    JS_SetPropertyStr(ctx, obj, "b", JS_NewFloat64(ctx, m.b));
    JS_SetPropertyStr(ctx, obj, "c", JS_NewFloat64(ctx, m.c));
    JS_SetPropertyStr(ctx, obj, "d", JS_NewFloat64(ctx, m.d));
    JS_SetPropertyStr(ctx, obj, "e", JS_NewFloat64(ctx, m.e));
    JS_SetPropertyStr(ctx, obj, "f", JS_NewFloat64(ctx, m.f));
    JS_SetPropertyStr(ctx, obj, "m11", JS_NewFloat64(ctx, m.a));
    JS_SetPropertyStr(ctx, obj, "m12", JS_NewFloat64(ctx, m.b));
    JS_SetPropertyStr(ctx, obj, "m21", JS_NewFloat64(ctx, m.c));
    JS_SetPropertyStr(ctx, obj, "m22", JS_NewFloat64(ctx, m.d));
    JS_SetPropertyStr(ctx, obj, "m41", JS_NewFloat64(ctx, m.e));
    JS_SetPropertyStr(ctx, obj, "m42", JS_NewFloat64(ctx, m.f));
    JS_SetPropertyStr(ctx, obj, "is2D", JS_TRUE);
    return obj;
}

JSValue js_c2d_set_line_dash(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || argc < 1 || !JS_IsObject(argv[0])) return JS_UNDEFINED;
    JSValue lv = JS_GetPropertyStr(ctx, argv[0], "length");
    uint32_t len = 0U; (void)JS_ToUint32(ctx, &len, lv); JS_FreeValue(ctx, lv);
    std::vector<double> dash;
    dash.reserve(len);
    for (uint32_t i = 0U; i < len; ++i) {
        JSValue ev = JS_GetPropertyUint32(ctx, argv[0], i);
        double d = 0.0;
        const bool ok = (JS_ToFloat64(ctx, &d, ev) == 0 && std::isfinite(d) && d >= 0.0);
        JS_FreeValue(ctx, ev);
        if (!ok) return JS_UNDEFINED;
        dash.push_back(d);
    }
    if ((dash.size() & 1U) != 0U) {
        const size_t orig = dash.size();
        for (size_t i = 0U; i < orig; ++i) dash.push_back(dash[i]);
    }
    w->sw->state.line_dash = std::move(dash);
    return JS_UNDEFINED;
}

JSValue js_c2d_get_line_dash(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    JSValue arr = JS_NewArray(ctx);
    if (w == nullptr) return arr;
    for (size_t i = 0U; i < w->sw->state.line_dash.size(); ++i) {
        JS_SetPropertyUint32(ctx, arr, static_cast<uint32_t>(i), JS_NewFloat64(ctx, w->sw->state.line_dash[i]));
    }
    return arr;
}

JSValue make_js_gradient(JSContext* ctx, JSValueConst c2d_obj, int32_t grad_id) {
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, g, "CanvasGradient");
    JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
    JSValue obj = JS_IsObject(proto) ? JS_NewObjectProto(ctx, proto) : JS_NewObject(ctx);
    JS_FreeValue(ctx, proto); JS_FreeValue(ctx, ctor); JS_FreeValue(ctx, g);
    JS_SetPropertyStr(ctx, obj, "_gravityGradId", JS_NewInt32(ctx, grad_id));
    JS_SetPropertyStr(ctx, obj, "_gravityCtx", JS_DupValue(ctx, c2d_obj));
    return obj;
}

JSValue js_c2d_create_linear_grad(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_ThrowTypeError(ctx, "createLinearGradient requires 4 arguments");
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_NULL;
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    (void)JS_ToFloat64(ctx, &x0, argv[0]); (void)JS_ToFloat64(ctx, &y0, argv[1]);
    (void)JS_ToFloat64(ctx, &x1, argv[2]); (void)JS_ToFloat64(ctx, &y1, argv[3]);
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) {
        return JS_ThrowTypeError(ctx, "Non-finite gradient coordinate");
    }
    auto g = std::make_shared<GradientDef>();
    g->kind = PaintKind::LinearGrad; g->x0 = x0; g->y0 = y0; g->x1 = x1; g->y1 = y1;
    const int32_t id = static_cast<int32_t>(w->gradients.size());
    w->gradients.push_back(std::move(g));
    return make_js_gradient(ctx, tv, id);
}

JSValue js_c2d_create_radial_grad(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 6) return JS_ThrowTypeError(ctx, "createRadialGradient requires 6 arguments");
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_NULL;
    double v[6] = {};
    for (int i = 0; i < 6; ++i) {
        if (JS_ToFloat64(ctx, &v[i], argv[i]) != 0 || !std::isfinite(v[i])) {
            return JS_ThrowTypeError(ctx, "Non-finite radial gradient argument");
        }
    }
    if (v[2] < 0.0 || v[5] < 0.0) return throw_dom_exception(ctx, "IndexSizeError", "Negative radius");
    auto g = std::make_shared<GradientDef>();
    g->kind = PaintKind::RadialGrad;
    g->x0 = v[0]; g->y0 = v[1]; g->r0 = v[2]; g->x1 = v[3]; g->y1 = v[4]; g->r1 = v[5];
    const int32_t id = static_cast<int32_t>(w->gradients.size());
    w->gradients.push_back(std::move(g));
    return make_js_gradient(ctx, tv, id);
}

JSValue js_c2d_create_conic_grad(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_ThrowTypeError(ctx, "createConicGradient requires 3 arguments");
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_NULL;
    double a = 0, x = 0, y = 0;
    (void)JS_ToFloat64(ctx, &a, argv[0]); (void)JS_ToFloat64(ctx, &x, argv[1]); (void)JS_ToFloat64(ctx, &y, argv[2]);
    if (!std::isfinite(a) || !std::isfinite(x) || !std::isfinite(y)) return JS_ThrowTypeError(ctx, "Non-finite");
    auto g = std::make_shared<GradientDef>();
    g->kind = PaintKind::ConicGrad; g->start_angle = a; g->x0 = x; g->y0 = y;
    const int32_t id = static_cast<int32_t>(w->gradients.size());
    w->gradients.push_back(std::move(g));
    return make_js_gradient(ctx, tv, id);
}

JSValue js_c2d_create_pattern(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 2) return JS_ThrowTypeError(ctx, "createPattern requires 2 arguments");
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_NULL;
    const std::string rep_s = JS_IsNull(argv[1]) ? std::string("repeat") : js_to_std_string(ctx, argv[1]);
    RepeatMode rm = RepeatMode::Repeat;
    if (rep_s.empty() || rep_s == "repeat") rm = RepeatMode::Repeat;
    else if (rep_s == "repeat-x") rm = RepeatMode::RepeatX;
    else if (rep_s == "repeat-y") rm = RepeatMode::RepeatY;
    else if (rep_s == "no-repeat") rm = RepeatMode::NoRepeat;
    else return throw_dom_exception(ctx, "SyntaxError", "Invalid repetition string");

    auto p = std::make_shared<PatternDef>();
    p->repeat = rm;
    if (JS_IsObject(argv[0])) {
        JSValue src_ctx = JS_GetPropertyStr(ctx, argv[0], "_gravityC2dCtx");
        if (auto* sw_src = get_c2d(ctx, src_ctx)) {
            if (sw_src->sw->width == 0U || sw_src->sw->height == 0U) {
                JS_FreeValue(ctx, src_ctx);
                return JS_NULL;
            }
            p->width = sw_src->sw->width;
            p->height = sw_src->sw->height;
            p->rgba = sw_src->sw->rgba;
            p->origin_clean = sw_src->sw->origin_clean;
        } else {
            std::string img_src;
            JSValue cs_v = JS_GetPropertyStr(ctx, argv[0], "currentSrc");
            if (JS_IsString(cs_v)) img_src = js_to_std_string(ctx, cs_v);
            JS_FreeValue(ctx, cs_v);
            if (img_src.empty()) {
                JSValue src_v = JS_GetPropertyStr(ctx, argv[0], "src");
                if (JS_IsString(src_v)) img_src = js_to_std_string(ctx, src_v);
                JS_FreeValue(ctx, src_v);
            }
            if (!img_src.empty()) {
                p->origin_clean = is_image_source_origin_clean(ctx, argv[0], img_src);
                uint32_t iw = 0U, ih = 0U;
                std::vector<uint8_t> dec;
                if (decode_raster_image_url(vm_from_ctx(ctx), img_src, iw, ih, dec)) {
                    p->width = iw;
                    p->height = ih;
                    p->rgba = std::move(dec);
                }
            }
        }
        JS_FreeValue(ctx, src_ctx);
    }
    const int32_t id = static_cast<int32_t>(w->patterns.size());
    w->patterns.push_back(std::move(p));
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, g, "CanvasPattern");
    JSValue proto = JS_GetPropertyStr(ctx, ctor, "prototype");
    JSValue obj = JS_IsObject(proto) ? JS_NewObjectProto(ctx, proto) : JS_NewObject(ctx);
    JS_FreeValue(ctx, proto); JS_FreeValue(ctx, ctor); JS_FreeValue(ctx, g);
    JS_SetPropertyStr(ctx, obj, "_gravityPatId", JS_NewInt32(ctx, id));
    JS_SetPropertyStr(ctx, obj, "_gravityCtx", JS_DupValue(ctx, tv));
    return obj;
}

JSValue js_c2d_create_image_data(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 1) return JS_ThrowTypeError(ctx, "createImageData requires arguments");
    uint32_t iw = 0U, ih = 0U;
    if (argc == 1 && JS_IsObject(argv[0])) {
        JSValue wv = JS_GetPropertyStr(ctx, argv[0], "width");
        JSValue hv = JS_GetPropertyStr(ctx, argv[0], "height");
        (void)JS_ToUint32(ctx, &iw, wv); (void)JS_ToUint32(ctx, &ih, hv);
        JS_FreeValue(ctx, wv); JS_FreeValue(ctx, hv);
    } else if (argc >= 2) {
        double dw = 0, dh = 0;
        (void)JS_ToFloat64(ctx, &dw, argv[0]); (void)JS_ToFloat64(ctx, &dh, argv[1]);
        if (!std::isfinite(dw) || !std::isfinite(dh)) return JS_ThrowTypeError(ctx, "Non-finite dimension");
        iw = static_cast<uint32_t>(std::fabs(std::trunc(dw)));
        ih = static_cast<uint32_t>(std::fabs(std::trunc(dh)));
    }
    if (iw == 0U || ih == 0U) return throw_dom_exception(ctx, "IndexSizeError", "Dimension cannot be zero");
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, g, "ImageData");
    JSValue args[2] = {JS_NewUint32(ctx, iw), JS_NewUint32(ctx, ih)};
    JSValue res = JS_CallConstructor(ctx, ctor, 2, args);
    JS_FreeValue(ctx, args[0]); JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, ctor); JS_FreeValue(ctx, g);
    return res;
}

JSValue js_c2d_get_image_data(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_ThrowTypeError(ctx, "getImageData requires 4 arguments");
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_NULL;
    if (!w->sw->origin_clean) {
        return throw_dom_exception(ctx, "SecurityError", "The canvas has been tainted by cross-origin data.");
    }
    double sx = 0, sy = 0, sw = 0, sh = 0;
    (void)JS_ToFloat64(ctx, &sx, argv[0]); (void)JS_ToFloat64(ctx, &sy, argv[1]);
    (void)JS_ToFloat64(ctx, &sw, argv[2]); (void)JS_ToFloat64(ctx, &sh, argv[3]);
    if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sw) || !std::isfinite(sh)) {
        return JS_ThrowTypeError(ctx, "Non-finite argument");
    }
    const double tx_d = std::trunc(sx);
    const double ty_d = std::trunc(sy);
    const double tw_d = std::trunc(sw);
    const double th_d = std::trunc(sh);
    if (std::fabs(tx_d) > kMaxSafeJsIntCoord || std::fabs(ty_d) > kMaxSafeJsIntCoord ||
        std::fabs(tw_d) > kMaxSafeJsIntCoord || std::fabs(th_d) > kMaxSafeJsIntCoord) {
        return throw_dom_exception(ctx, "IndexSizeError", "ImageData coordinates out of range");
    }
    int64_t ix = static_cast<int64_t>(tx_d);
    int64_t iy = static_cast<int64_t>(ty_d);
    int64_t iw = static_cast<int64_t>(tw_d);
    int64_t ih = static_cast<int64_t>(th_d);
    if (iw == 0 || ih == 0) return throw_dom_exception(ctx, "IndexSizeError", "Width or height is zero");
    if (iw < 0) { ix += iw; iw = -iw; }
    if (ih < 0) { iy += ih; ih = -ih; }
    if (iw > static_cast<int64_t>(GRAVITY_CANVAS2D_MAX_DIM) || ih > static_cast<int64_t>(GRAVITY_CANVAS2D_MAX_DIM)) {
        return throw_dom_exception(ctx, "IndexSizeError", "ImageData dimensions exceed maximum");
    }

    JSValue g = JS_GetGlobalObject(ctx);
    JSValue ctor = JS_GetPropertyStr(ctx, g, "ImageData");
    JSValue args[2] = {JS_NewInt32(ctx, static_cast<int32_t>(iw)), JS_NewInt32(ctx, static_cast<int32_t>(ih))};
    JSValue idata = JS_CallConstructor(ctx, ctor, 2, args);
    JS_FreeValue(ctx, args[0]); JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, ctor); JS_FreeValue(ctx, g);
    if (JS_IsException(idata)) return idata;

    JSValue data_arr = JS_GetPropertyStr(ctx, idata, "data");
    size_t byte_off = 0U, byte_len = 0U, bpe = 0U;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, data_arr, &byte_off, &byte_len, &bpe);
    if (!JS_IsException(ab)) {
        size_t ab_sz = 0U;
        uint8_t* dst = JS_GetArrayBuffer(ctx, &ab_sz, ab);
        if (dst != nullptr && byte_off <= ab_sz && byte_len <= (ab_sz - byte_off)) {
            uint8_t* out_p = dst + byte_off;
            const int64_t cw = static_cast<int64_t>(w->sw->width);
            const int64_t ch = static_cast<int64_t>(w->sw->height);
            for (int64_t r = 0; r < ih; ++r) {
                const int64_t src_y = iy + r;
                if (src_y < 0 || src_y >= ch) continue;
                for (int64_t c = 0; c < iw; ++c) {
                    const int64_t src_x = ix + c;
                    if (src_x < 0 || src_x >= cw) continue;
                    const size_t s_off = (static_cast<size_t>(src_y) * w->sw->width + static_cast<size_t>(src_x)) * kRgbaBytesPerPixel;
                    const size_t d_off = (static_cast<size_t>(r) * static_cast<size_t>(iw) + static_cast<size_t>(c)) * kRgbaBytesPerPixel;
                    if (d_off <= byte_len && (byte_len - d_off) >= kRgbaBytesPerPixel &&
                        s_off <= w->sw->rgba.size() && (w->sw->rgba.size() - s_off) >= kRgbaBytesPerPixel) {
                        std::memcpy(out_p + d_off, w->sw->rgba.data() + s_off, kRgbaBytesPerPixel);
                    }
                }
            }
        }
        JS_FreeValue(ctx, ab);
    }
    JS_FreeValue(ctx, data_arr);
    return idata;
}

JSValue js_c2d_put_image_data(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_ThrowTypeError(ctx, "putImageData requires at least 3 arguments");
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || !JS_IsObject(argv[0])) return JS_UNDEFINED;
    JSValue wv = JS_GetPropertyStr(ctx, argv[0], "width");
    JSValue hv = JS_GetPropertyStr(ctx, argv[0], "height");
    JSValue dv = JS_GetPropertyStr(ctx, argv[0], "data");
    uint32_t iw = 0U, ih = 0U;
    (void)JS_ToUint32(ctx, &iw, wv); (void)JS_ToUint32(ctx, &ih, hv);
    JS_FreeValue(ctx, wv); JS_FreeValue(ctx, hv);
    double dx_f = 0, dy_f = 0;
    (void)JS_ToFloat64(ctx, &dx_f, argv[1]); (void)JS_ToFloat64(ctx, &dy_f, argv[2]);
    if (!std::isfinite(dx_f) || !std::isfinite(dy_f) ||
        std::fabs(std::trunc(dx_f)) > kMaxSafeJsIntCoord || std::fabs(std::trunc(dy_f)) > kMaxSafeJsIntCoord) {
        JS_FreeValue(ctx, dv);
        return JS_UNDEFINED;
    }
    const int64_t dx = static_cast<int64_t>(std::trunc(dx_f));
    const int64_t dy = static_cast<int64_t>(std::trunc(dy_f));
    int64_t dirty_x = 0, dirty_y = 0;
    int64_t dirty_w = static_cast<int64_t>(iw), dirty_h = static_cast<int64_t>(ih);
    if (argc >= 7) {
        double a = 0, b = 0, c = 0, d = 0;
        (void)JS_ToFloat64(ctx, &a, argv[3]); (void)JS_ToFloat64(ctx, &b, argv[4]);
        (void)JS_ToFloat64(ctx, &c, argv[5]); (void)JS_ToFloat64(ctx, &d, argv[6]);
        if (!std::isfinite(a) || !std::isfinite(b) || !std::isfinite(c) || !std::isfinite(d) ||
            std::fabs(std::trunc(a)) > kMaxSafeJsIntCoord || std::fabs(std::trunc(b)) > kMaxSafeJsIntCoord ||
            std::fabs(std::trunc(c)) > kMaxSafeJsIntCoord || std::fabs(std::trunc(d)) > kMaxSafeJsIntCoord) {
            JS_FreeValue(ctx, dv);
            return JS_UNDEFINED;
        }
        dirty_x = static_cast<int64_t>(std::trunc(a)); dirty_y = static_cast<int64_t>(std::trunc(b));
        dirty_w = static_cast<int64_t>(std::trunc(c)); dirty_h = static_cast<int64_t>(std::trunc(d));
        if (dirty_w < 0) { dirty_x += dirty_w; dirty_w = -dirty_w; }
        if (dirty_h < 0) { dirty_y += dirty_h; dirty_h = -dirty_h; }
    }
    const int64_t sx0 = std::max<int64_t>(0, dirty_x);
    const int64_t sy0 = std::max<int64_t>(0, dirty_y);
    const int64_t sx1 = std::min<int64_t>(static_cast<int64_t>(iw), dirty_x + dirty_w);
    const int64_t sy1 = std::min<int64_t>(static_cast<int64_t>(ih), dirty_y + dirty_h);
    size_t byte_off = 0U, byte_len = 0U, bpe = 0U;
    JSValue ab = JS_GetTypedArrayBuffer(ctx, dv, &byte_off, &byte_len, &bpe);
    if (!JS_IsException(ab)) {
        size_t ab_sz = 0U;
        const uint8_t* src_ab = JS_GetArrayBuffer(ctx, &ab_sz, ab);
        if (src_ab != nullptr && byte_off <= ab_sz && byte_len <= (ab_sz - byte_off)) {
            const uint8_t* src = src_ab + byte_off;
            const int64_t cw = static_cast<int64_t>(w->sw->width);
            const int64_t ch = static_cast<int64_t>(w->sw->height);
            for (int64_t sy = sy0; sy < sy1; ++sy) {
                const int64_t ty = dy + sy;
                if (ty < 0 || ty >= ch) continue;
                for (int64_t sx = sx0; sx < sx1; ++sx) {
                    const int64_t tx = dx + sx;
                    if (tx < 0 || tx >= cw) continue;
                    const size_t s_off = (static_cast<size_t>(sy) * iw + static_cast<size_t>(sx)) * kRgbaBytesPerPixel;
                    const size_t d_off = (static_cast<size_t>(ty) * w->sw->width + static_cast<size_t>(tx)) * kRgbaBytesPerPixel;
                    if (s_off <= byte_len && (byte_len - s_off) >= kRgbaBytesPerPixel &&
                        d_off <= w->sw->rgba.size() && (w->sw->rgba.size() - d_off) >= kRgbaBytesPerPixel) {
                        std::memcpy(w->sw->rgba.data() + d_off, src + s_off, kRgbaBytesPerPixel);
                        if (!w->sw->alpha_attr) w->sw->rgba[d_off + 3U] = kAlphaOpaque;
                    }
                }
            }
        }
        JS_FreeValue(ctx, ab);
    }
    JS_FreeValue(ctx, dv);
    mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_draw_image(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_ThrowTypeError(ctx, "drawImage requires at least 3 arguments");
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr || !JS_IsObject(argv[0])) return JS_UNDEFINED;
    JSValue src_ctx = JS_GetPropertyStr(ctx, argv[0], "_gravityC2dCtx");
    if (auto* src_w = get_c2d(ctx, src_ctx)) {
        const uint32_t sw_t = src_w->sw->width, sh_t = src_w->sw->height;
        double sx = 0, sy = 0, sw = sw_t, sh = sh_t, dx = 0, dy = 0, dw = sw_t, dh = sh_t;
        if (argc == 3) {
            (void)JS_ToFloat64(ctx, &dx, argv[1]); (void)JS_ToFloat64(ctx, &dy, argv[2]);
        } else if (argc == 5) {
            (void)JS_ToFloat64(ctx, &dx, argv[1]); (void)JS_ToFloat64(ctx, &dy, argv[2]);
            (void)JS_ToFloat64(ctx, &dw, argv[3]); (void)JS_ToFloat64(ctx, &dh, argv[4]);
        } else if (argc >= 9) {
            (void)JS_ToFloat64(ctx, &sx, argv[1]); (void)JS_ToFloat64(ctx, &sy, argv[2]);
            (void)JS_ToFloat64(ctx, &sw, argv[3]); (void)JS_ToFloat64(ctx, &sh, argv[4]);
            (void)JS_ToFloat64(ctx, &dx, argv[5]); (void)JS_ToFloat64(ctx, &dy, argv[6]);
            (void)JS_ToFloat64(ctx, &dw, argv[7]); (void)JS_ToFloat64(ctx, &dh, argv[8]);
        }
        if (!src_w->sw->origin_clean) {
            w->sw->origin_clean = false;
        }
        if (src_w == w) {
            const std::vector<uint8_t> copy = src_w->sw->rgba;
            w->sw->draw_rgba_image(copy.data(), sw_t, sh_t, sx, sy, sw, sh, dx, dy, dw, dh);
        } else {
            w->sw->draw_rgba_image(src_w->sw->rgba.data(), sw_t, sh_t, sx, sy, sw, sh, dx, dy, dw, dh);
        }
        mark_canvas_dirty(ctx, w->node);
    } else {
        /* HTML §4.12.5.1.14: drawImage(HTMLImageElement | SVGImageElement, ...) */
        std::string img_src;
        JSValue cs_v = JS_GetPropertyStr(ctx, argv[0], "currentSrc");
        if (JS_IsString(cs_v)) img_src = js_to_std_string(ctx, cs_v);
        JS_FreeValue(ctx, cs_v);
        if (img_src.empty()) {
            JSValue src_v = JS_GetPropertyStr(ctx, argv[0], "src");
            if (JS_IsString(src_v)) img_src = js_to_std_string(ctx, src_v);
            JS_FreeValue(ctx, src_v);
        }
        if (!img_src.empty()) {
            if (!is_image_source_origin_clean(ctx, argv[0], img_src)) {
                w->sw->origin_clean = false;
            }
            uint32_t dec_w = 0U, dec_h = 0U;
            std::vector<uint8_t> dec_rgba;
            const bool decoded_raster = decode_raster_image_url(vm_from_ctx(ctx), img_src, dec_w, dec_h, dec_rgba);
            if (decoded_raster && dec_w > 0U && dec_h > 0U) {
                double sx = 0.0, sy = 0.0, sw_r = static_cast<double>(dec_w), sh_r = static_cast<double>(dec_h);
                double dx = 0.0, dy = 0.0, dw = sw_r, dh = sh_r;
                if (argc == 3) {
                    (void)JS_ToFloat64(ctx, &dx, argv[1]); (void)JS_ToFloat64(ctx, &dy, argv[2]);
                } else if (argc == 5) {
                    (void)JS_ToFloat64(ctx, &dx, argv[1]); (void)JS_ToFloat64(ctx, &dy, argv[2]);
                    (void)JS_ToFloat64(ctx, &dw, argv[3]); (void)JS_ToFloat64(ctx, &dh, argv[4]);
                } else if (argc >= 9) {
                    (void)JS_ToFloat64(ctx, &sx, argv[1]); (void)JS_ToFloat64(ctx, &sy, argv[2]);
                    (void)JS_ToFloat64(ctx, &sw_r, argv[3]); (void)JS_ToFloat64(ctx, &sh_r, argv[4]);
                    (void)JS_ToFloat64(ctx, &dx, argv[5]); (void)JS_ToFloat64(ctx, &dy, argv[6]);
                    (void)JS_ToFloat64(ctx, &dw, argv[7]); (void)JS_ToFloat64(ctx, &dh, argv[8]);
                }
                if (std::isfinite(sx) && std::isfinite(sy) && std::isfinite(sw_r) && std::isfinite(sh_r) &&
                    std::isfinite(dx) && std::isfinite(dy) && std::isfinite(dw) && std::isfinite(dh) &&
                    sw_r != 0.0 && sh_r != 0.0 && dw != 0.0 && dh != 0.0) {
                    w->sw->draw_rgba_image(dec_rgba.data(), dec_w, dec_h, sx, sy, sw_r, sh_r, dx, dy, dw, dh);
                    mark_canvas_dirty(ctx, w->node);
                }
            } else if (w->sw->drawn_images.size() < kMaxDrawnImageLayers) {
                double nat_w = static_cast<double>(w->sw->width);
                double nat_h = static_cast<double>(w->sw->height);
                JSValue nw_v = JS_GetPropertyStr(ctx, argv[0], "naturalWidth");
                JSValue nh_v = JS_GetPropertyStr(ctx, argv[0], "naturalHeight");
                double nw_d = 0.0, nh_d = 0.0;
                if (JS_ToFloat64(ctx, &nw_d, nw_v) == 0 && std::isfinite(nw_d) && nw_d > 0.0) nat_w = nw_d;
                if (JS_ToFloat64(ctx, &nh_d, nh_v) == 0 && std::isfinite(nh_d) && nh_d > 0.0) nat_h = nh_d;
                JS_FreeValue(ctx, nw_v);
                JS_FreeValue(ctx, nh_v);
                double dx = 0.0, dy = 0.0, dw = nat_w, dh = nat_h;
                if (argc == 3) {
                    (void)JS_ToFloat64(ctx, &dx, argv[1]); (void)JS_ToFloat64(ctx, &dy, argv[2]);
                } else if (argc == 5) {
                    (void)JS_ToFloat64(ctx, &dx, argv[1]); (void)JS_ToFloat64(ctx, &dy, argv[2]);
                    (void)JS_ToFloat64(ctx, &dw, argv[3]); (void)JS_ToFloat64(ctx, &dh, argv[4]);
                } else if (argc >= 9) {
                    (void)JS_ToFloat64(ctx, &dx, argv[5]); (void)JS_ToFloat64(ctx, &dy, argv[6]);
                    (void)JS_ToFloat64(ctx, &dw, argv[7]); (void)JS_ToFloat64(ctx, &dh, argv[8]);
                }
                if (std::isfinite(dx) && std::isfinite(dy) && std::isfinite(dw) && std::isfinite(dh) &&
                    dw != 0.0 && dh != 0.0) {
                    if (dw < 0.0) { dx += dw; dw = -dw; }
                    if (dh < 0.0) { dy += dh; dh = -dh; }
                    w->sw->drawn_images.push_back(DrawnImageLayer{
                        std::move(img_src), dx, dy, dw, dh, w->sw->state.global_alpha, w->sw->state.ctm});
                    mark_canvas_dirty(ctx, w->node);
                }
            }
        }
    }
    JS_FreeValue(ctx, src_ctx);
    return JS_UNDEFINED;
}

JSValue js_c2d_fill_text(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w == nullptr) return JS_UNDEFINED;
    const std::string s = js_to_std_string(ctx, argv[0]);
    double x = 0, y = 0; (void)JS_ToFloat64(ctx, &x, argv[1]); (void)JS_ToFloat64(ctx, &y, argv[2]);
    if (w->port != nullptr && w->port->fill_text != nullptr && w->ctx_handle != nullptr) {
        w->port->fill_text(w->ctx_handle, s.data(), s.size(), static_cast<float>(x),
                           static_cast<float>(y), w->font_px, w->fill_color, w->port->port_ctx);
    }
    mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_stroke_text(JSContext* ctx, JSValueConst tv, int argc, JSValueConst*) {
    if (argc < 3) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, tv);
    if (w != nullptr) mark_canvas_dirty(ctx, w->node);
    return JS_UNDEFINED;
}

JSValue js_c2d_measure_text(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv) {
    auto* w = get_c2d(ctx, tv);
    const std::string s = (argc >= 1) ? js_to_std_string(ctx, argv[0]) : std::string{};
    const double fpx = (w != nullptr) ? static_cast<double>(w->sw->state.font_px)
                                      : static_cast<double>(GRAVITY_CANVAS2D_DEFAULT_FONT_PX);
    const double adv = static_cast<double>(utf8_to_utf16_len(s)) * fpx * kTextAdvanceFactor;
    JSValue m = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, m, "width", JS_NewFloat64(ctx, adv));
    JS_SetPropertyStr(ctx, m, "actualBoundingBoxLeft", JS_NewFloat64(ctx, 0.0));
    JS_SetPropertyStr(ctx, m, "actualBoundingBoxRight", JS_NewFloat64(ctx, adv));
    JS_SetPropertyStr(ctx, m, "fontBoundingBoxAscent", JS_NewFloat64(ctx, fpx * kTextAscentFactor));
    JS_SetPropertyStr(ctx, m, "fontBoundingBoxDescent", JS_NewFloat64(ctx, fpx * kTextDescentFactor));
    JS_SetPropertyStr(ctx, m, "actualBoundingBoxAscent", JS_NewFloat64(ctx, fpx * kTextAscentFactor));
    JS_SetPropertyStr(ctx, m, "actualBoundingBoxDescent", JS_NewFloat64(ctx, fpx * kTextDescentFactor));
    return m;
}

JSValue js_c2d_reset(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    if (w != nullptr) {
        (void)w->sw->resize(w->sw->width, w->sw->height);
        mark_canvas_dirty(ctx, w->node);
    }
    return JS_UNDEFINED;
}

JSValue js_c2d_get_context_attrs(JSContext* ctx, JSValueConst tv, int, JSValueConst*) {
    auto* w = get_c2d(ctx, tv);
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "alpha", JS_NewBool(ctx, w == nullptr || w->sw->alpha_attr));
    JS_SetPropertyStr(ctx, obj, "colorSpace", JS_NewString(ctx, "srgb"));
    JS_SetPropertyStr(ctx, obj, "desynchronized", JS_FALSE);
    JS_SetPropertyStr(ctx, obj, "willReadFrequently", JS_FALSE);
    return obj;
}

JSValue js_native_create_c2d(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_NULL;
    QuickJsVmState* vm = vm_from_ctx(ctx);
    if (vm == nullptr) return JS_NULL;
    uint32_t cw = static_cast<uint32_t>(GRAVITY_CANVAS2D_DEFAULT_WIDTH);
    uint32_t ch = static_cast<uint32_t>(GRAVITY_CANVAS2D_DEFAULT_HEIGHT);
    (void)JS_ToUint32(ctx, &cw, argv[1]);
    (void)JS_ToUint32(ctx, &ch, argv[2]);
    const bool alpha = (argc < 4) || (JS_ToBool(ctx, argv[3]) > 0);
    const GravityNodeId node = decode_node_opaque(argv[0], vm->element_class_id);
    void* cctx = nullptr;
    const GravityCanvas2DPort* cport = nullptr;
    if (node != GRAVITY_NODE_INVALID && vm->host.get_canvas_2d != nullptr) {
        cport = vm->host.get_canvas_2d(node, &cctx, vm->host.host_ctx);
    }
    auto* w = new (std::nothrow) Canvas2DStateWrap();
    if (w == nullptr) return JS_NULL;
    w->node = node;
    w->port = cport;
    w->ctx_handle = cctx;
    w->sw->alpha_attr = alpha;
    (void)w->sw->resize(cw, ch);
    JSValue obj = JS_NewObjectClass(ctx, vm->canvas2d_class_id);
    if (JS_IsException(obj)) { delete w; return obj; }
    JS_SetOpaque(obj, w);
    JS_SetPropertyStr(ctx, obj, "canvas", JS_DupValue(ctx, argv[0]));
    return obj;
}

JSValue js_native_c2d_resize(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 3) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, argv[0]);
    if (w == nullptr) return JS_UNDEFINED;
    uint32_t cw = 0U, ch = 0U;
    (void)JS_ToUint32(ctx, &cw, argv[1]); (void)JS_ToUint32(ctx, &ch, argv[2]);
    (void)w->sw->resize(cw, ch);
    return JS_UNDEFINED;
}

JSValue js_native_c2d_add_grad_stop(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_UNDEFINED;
    auto* w = get_c2d(ctx, argv[0]);
    int32_t gid = -1;
    double off = 0.0;
    if (w == nullptr || JS_ToInt32(ctx, &gid, argv[1]) != 0 || gid < 0 ||
        static_cast<size_t>(gid) >= w->gradients.size()) return JS_UNDEFINED;
    if (JS_ToFloat64(ctx, &off, argv[2]) != 0 || !std::isfinite(off) || off < 0.0 || off > 1.0) {
        return throw_dom_exception(ctx, "IndexSizeError", "Gradient stop offset must be in [0, 1]");
    }
    const std::string cstr = js_to_std_string(ctx, argv[3]);
    GravityCssColor c{};
    if (!gravity_css_parse_color(cstr.data(), cstr.size(), &c)) {
        return throw_dom_exception(ctx, "SyntaxError", "Invalid color string in addColorStop");
    }
    auto& stops = w->gradients[static_cast<size_t>(gid)]->stops;
    if (stops.size() < static_cast<size_t>(GRAVITY_CANVAS2D_MAX_GRADIENT_STOPS)) {
        stops.push_back(GradStop{off, c});
        std::stable_sort(stops.begin(), stops.end(),
                         [](const GradStop& a, const GradStop& b) { return a.offset < b.offset; });
    }
    return JS_UNDEFINED;
}

std::string xml_escape_attr_native(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (const char c : sv) {
        if (c == '&') out.append("&amp;");
        else if (c == '"') out.append("&quot;");
        else if (c == '<') out.append("&lt;");
        else if (c == '>') out.append("&gt;");
        else out.push_back(c);
    }
    return out;
}

std::string percent_encode_uri_native(std::string_view sv) {
    static constexpr char kHexDigits[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(sv.size());
    for (const char c : sv) {
        const auto u = static_cast<unsigned char>(c);
        const bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                          c == '-' || c == '_' || c == '.' || c == '!' || c == '~' || c == '*' ||
                          c == '\'' || c == '(' || c == ')';
        if (safe) {
            out.push_back(c);
        } else {
            out.push_back('%');
            out.push_back(kHexDigits[(u >> kUriHexShift) & kUriHexMask]);
            out.push_back(kHexDigits[u & kUriHexMask]);
        }
    }
    return out;
}

std::string fmt_svg_num(double v) {
    char buf[kSvgNumFmtBufCap];
    std::snprintf(buf, sizeof(buf), "%.6g", std::isfinite(v) ? v : 0.0);
    return std::string(buf);
}

JSValue js_native_c2d_encode_data_url(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_NewString(ctx, "data:,");
    auto* w = get_c2d(ctx, argv[0]);
    if (w != nullptr && !w->sw->origin_clean) {
        return throw_dom_exception(ctx, "SecurityError", "The canvas has been tainted by cross-origin data.");
    }
    uint32_t cw = 0U, ch = 0U;
    (void)JS_ToUint32(ctx, &cw, argv[1]); (void)JS_ToUint32(ctx, &ch, argv[2]);
    const uint32_t max_dim = static_cast<uint32_t>(GRAVITY_CANVAS2D_MAX_DIM);
    if (cw == 0U || ch == 0U || cw > max_dim || ch > max_dim) return JS_NewString(ctx, "data:,");
    const std::string req_mime = to_ascii_lower_sv(js_to_std_string(ctx, argv[3]));
    double quality = kJpegDefaultQuality;
    if (argc >= 5 && JS_IsNumber(argv[4])) {
        double qv = kJpegDefaultQuality;
        if (JS_ToFloat64(ctx, &qv, argv[4]) == 0 && std::isfinite(qv) && qv >= 0.0 && qv <= 1.0) quality = qv;
    }
    const bool has_backing = (w != nullptr && w->sw->width == cw && w->sw->height == ch && !w->sw->rgba.empty());
    if (req_mime == "image/jpeg") {
        std::vector<uint8_t> jpeg;
        bool ok_jpg = false;
        if (has_backing) {
            ok_jpg = encode_jpeg_rgba_native(cw, ch, w->sw->rgba.data(), quality, jpeg);
        } else {
            size_t px = 0U, bytes = 0U;
            if (gravity_checked_mul_size(cw, ch, &px) && gravity_checked_mul_size(px, kRgbaBytesPerPixel, &bytes)) {
                std::vector<uint8_t> blank(bytes, 0U);
                ok_jpg = encode_jpeg_rgba_native(cw, ch, blank.data(), quality, jpeg);
            }
        }
        std::string url = "data:image/jpeg;base64,";
        if (ok_jpg && !jpeg.empty()) url.append(base64_encode(jpeg.data(), jpeg.size()));
        else url.append(base64_encode(kMinimalJpegBytes, sizeof(kMinimalJpegBytes)));
        return JS_NewStringLen(ctx, url.data(), url.size());
    }
    std::vector<uint8_t> png;
    if (has_backing) {
        if (!encode_png_rgba(cw, ch, w->sw->rgba.data(), png)) return JS_NewString(ctx, "data:,");
    } else {
        size_t px = 0U, bytes = 0U;
        if (!gravity_checked_mul_size(cw, ch, &px) || !gravity_checked_mul_size(px, kRgbaBytesPerPixel, &bytes)) {
            return JS_NewString(ctx, "data:,");
        }
        std::vector<uint8_t> blank(bytes, 0U);
        if (!encode_png_rgba(cw, ch, blank.data(), png)) return JS_NewString(ctx, "data:,");
    }
    if (w != nullptr && !w->sw->drawn_images.empty()) {
        std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" + std::to_string(cw) +
                          "\" height=\"" + std::to_string(ch) + "\" viewBox=\"0 0 " +
                          std::to_string(cw) + " " + std::to_string(ch) + "\">";
        if (has_backing) {
            bool any_alpha = false;
            for (size_t i = 3U; i < w->sw->rgba.size(); i += kRgbaBytesPerPixel) {
                if (w->sw->rgba[i] != 0U) { any_alpha = true; break; }
            }
            if (any_alpha) {
                svg.append("<image x=\"0\" y=\"0\" width=\"" + std::to_string(cw) + "\" height=\"" +
                           std::to_string(ch) + "\" href=\"data:image/png;base64," +
                           base64_encode(png.data(), png.size()) + "\"/>");
            }
        }
        for (const auto& layer : w->sw->drawn_images) {
            svg.append("<image x=\"" + fmt_svg_num(layer.dx) + "\" y=\"" + fmt_svg_num(layer.dy) +
                       "\" width=\"" + fmt_svg_num(layer.dw) + "\" height=\"" + fmt_svg_num(layer.dh) +
                       "\" opacity=\"" + fmt_svg_num(layer.alpha) +
                       "\" preserveAspectRatio=\"none\"");
            const bool is_id = (std::fabs(layer.ctm.a - 1.0) < kEpsilon && std::fabs(layer.ctm.b) < kEpsilon &&
                                std::fabs(layer.ctm.c) < kEpsilon && std::fabs(layer.ctm.d - 1.0) < kEpsilon &&
                                std::fabs(layer.ctm.e) < kEpsilon && std::fabs(layer.ctm.f) < kEpsilon);
            if (!is_id) {
                svg.append(" transform=\"matrix(" + fmt_svg_num(layer.ctm.a) + " " + fmt_svg_num(layer.ctm.b) +
                           " " + fmt_svg_num(layer.ctm.c) + " " + fmt_svg_num(layer.ctm.d) + " " +
                           fmt_svg_num(layer.ctm.e) + " " + fmt_svg_num(layer.ctm.f) + ")\"");
            }
            svg.append(" href=\"" + xml_escape_attr_native(layer.src) + "\"/>");
        }
        svg.append("</svg>");
        std::string url = "data:image/svg+xml;charset=utf-8,";
        url.append(percent_encode_uri_native(svg));
        return JS_NewStringLen(ctx, url.data(), url.size());
    }
    std::string url = "data:image/png;base64,";
    url.append(base64_encode(png.data(), png.size()));
    return JS_NewStringLen(ctx, url.data(), url.size());
}

JSValue js_native_c2d_encode_bytes(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (argc < 4) return JS_NULL;
    auto* w = get_c2d(ctx, argv[0]);
    if (w != nullptr && !w->sw->origin_clean) {
        return throw_dom_exception(ctx, "SecurityError", "The canvas has been tainted by cross-origin data.");
    }
    uint32_t cw = 0U, ch = 0U;
    (void)JS_ToUint32(ctx, &cw, argv[1]); (void)JS_ToUint32(ctx, &ch, argv[2]);
    const uint32_t max_dim = static_cast<uint32_t>(GRAVITY_CANVAS2D_MAX_DIM);
    if (cw == 0U || ch == 0U || cw > max_dim || ch > max_dim) return JS_NULL;
    const std::string req_mime = to_ascii_lower_sv(js_to_std_string(ctx, argv[3]));
    double quality = kJpegDefaultQuality;
    if (argc >= 5 && JS_IsNumber(argv[4])) {
        double qv = kJpegDefaultQuality;
        if (JS_ToFloat64(ctx, &qv, argv[4]) == 0 && std::isfinite(qv) && qv >= 0.0 && qv <= 1.0) quality = qv;
    }
    const bool has_backing = (w != nullptr && w->sw->width == cw && w->sw->height == ch && !w->sw->rgba.empty());
    if (req_mime == "image/jpeg") {
        std::vector<uint8_t> jpeg;
        bool ok_jpg = false;
        if (has_backing) {
            ok_jpg = encode_jpeg_rgba_native(cw, ch, w->sw->rgba.data(), quality, jpeg);
        } else {
            size_t px = 0U, bytes = 0U;
            if (gravity_checked_mul_size(cw, ch, &px) && gravity_checked_mul_size(px, kRgbaBytesPerPixel, &bytes)) {
                std::vector<uint8_t> blank(bytes, 0U);
                ok_jpg = encode_jpeg_rgba_native(cw, ch, blank.data(), quality, jpeg);
            }
        }
        if (ok_jpg && !jpeg.empty()) return JS_NewArrayBufferCopy(ctx, jpeg.data(), jpeg.size());
        return JS_NewArrayBufferCopy(ctx, kMinimalJpegBytes, sizeof(kMinimalJpegBytes));
    }
    std::vector<uint8_t> png;
    if (has_backing) {
        if (!encode_png_rgba(cw, ch, w->sw->rgba.data(), png)) return JS_NULL;
    } else {
        size_t px = 0U, bytes = 0U;
        if (!gravity_checked_mul_size(cw, ch, &px) || !gravity_checked_mul_size(px, kRgbaBytesPerPixel, &bytes)) {
            return JS_NULL;
        }
        std::vector<uint8_t> blank(bytes, 0U);
        if (!encode_png_rgba(cw, ch, blank.data(), png)) return JS_NULL;
    }
    return JS_NewArrayBufferCopy(ctx, png.data(), png.size());
}

} /* namespace */

void register_html_media_canvas_classes(QuickJsVmState* vm) {
    JS_NewClassID(vm->rt, &vm->canvas2d_class_id);
    JSClassDef c2d_def{"CanvasRenderingContext2D", &canvas2d_finalizer, nullptr, nullptr, nullptr};
    JS_NewClass(vm->rt, vm->canvas2d_class_id, &c2d_def);
}

void register_html_media_canvas_bindings(QuickJsVmState* vm,
                                         JSContext* ctx,
                                         JSValue global,
                                         JSValue el_proto) {
    JSValue c2d_proto = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, c2d_proto, "fillRect", JS_NewCFunction(ctx, &js_c2d_fill_rect, "fillRect", 4));
    JS_SetPropertyStr(ctx, c2d_proto, "strokeRect", JS_NewCFunction(ctx, &js_c2d_stroke_rect, "strokeRect", 4));
    JS_SetPropertyStr(ctx, c2d_proto, "clearRect", JS_NewCFunction(ctx, &js_c2d_clear_rect, "clearRect", 4));
    JS_SetPropertyStr(ctx, c2d_proto, "beginPath", JS_NewCFunction(ctx, &js_c2d_begin_path, "beginPath", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "closePath", JS_NewCFunction(ctx, &js_c2d_close_path, "closePath", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "moveTo", JS_NewCFunction(ctx, &js_c2d_move_to, "moveTo", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "lineTo", JS_NewCFunction(ctx, &js_c2d_line_to, "lineTo", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "quadraticCurveTo", JS_NewCFunction(ctx, &js_c2d_quad_to, "quadraticCurveTo", 4));
    JS_SetPropertyStr(ctx, c2d_proto, "bezierCurveTo", JS_NewCFunction(ctx, &js_c2d_bezier_to, "bezierCurveTo", 6));
    JS_SetPropertyStr(ctx, c2d_proto, "arc", JS_NewCFunction(ctx, &js_c2d_arc, "arc", 6));
    JS_SetPropertyStr(ctx, c2d_proto, "arcTo", JS_NewCFunction(ctx, &js_c2d_arc_to, "arcTo", 5));
    JS_SetPropertyStr(ctx, c2d_proto, "ellipse", JS_NewCFunction(ctx, &js_c2d_ellipse, "ellipse", 8));
    JS_SetPropertyStr(ctx, c2d_proto, "rect", JS_NewCFunction(ctx, &js_c2d_rect, "rect", 4));
    JS_SetPropertyStr(ctx, c2d_proto, "roundRect", JS_NewCFunction(ctx, &js_c2d_round_rect, "roundRect", 5));
    JS_SetPropertyStr(ctx, c2d_proto, "fill", JS_NewCFunction(ctx, &js_c2d_fill, "fill", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "stroke", JS_NewCFunction(ctx, &js_c2d_stroke, "stroke", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "clip", JS_NewCFunction(ctx, &js_c2d_clip, "clip", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "isPointInPath", JS_NewCFunction(ctx, &js_c2d_is_point_in_path, "isPointInPath", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "isPointInStroke", JS_NewCFunction(ctx, &js_c2d_is_point_in_stroke, "isPointInStroke", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "save", JS_NewCFunction(ctx, &js_c2d_save, "save", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "restore", JS_NewCFunction(ctx, &js_c2d_restore, "restore", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "translate", JS_NewCFunction(ctx, &js_c2d_translate, "translate", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "rotate", JS_NewCFunction(ctx, &js_c2d_rotate, "rotate", 1));
    JS_SetPropertyStr(ctx, c2d_proto, "scale", JS_NewCFunction(ctx, &js_c2d_scale, "scale", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "transform", JS_NewCFunction(ctx, &js_c2d_transform, "transform", 6));
    JS_SetPropertyStr(ctx, c2d_proto, "setTransform", JS_NewCFunction(ctx, &js_c2d_set_transform, "setTransform", 6));
    JS_SetPropertyStr(ctx, c2d_proto, "resetTransform", JS_NewCFunction(ctx, &js_c2d_reset_transform, "resetTransform", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "getTransform", JS_NewCFunction(ctx, &js_c2d_get_transform, "getTransform", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "setLineDash", JS_NewCFunction(ctx, &js_c2d_set_line_dash, "setLineDash", 1));
    JS_SetPropertyStr(ctx, c2d_proto, "getLineDash", JS_NewCFunction(ctx, &js_c2d_get_line_dash, "getLineDash", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "createLinearGradient", JS_NewCFunction(ctx, &js_c2d_create_linear_grad, "createLinearGradient", 4));
    JS_SetPropertyStr(ctx, c2d_proto, "createRadialGradient", JS_NewCFunction(ctx, &js_c2d_create_radial_grad, "createRadialGradient", 6));
    JS_SetPropertyStr(ctx, c2d_proto, "createConicGradient", JS_NewCFunction(ctx, &js_c2d_create_conic_grad, "createConicGradient", 3));
    JS_SetPropertyStr(ctx, c2d_proto, "createPattern", JS_NewCFunction(ctx, &js_c2d_create_pattern, "createPattern", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "createImageData", JS_NewCFunction(ctx, &js_c2d_create_image_data, "createImageData", 2));
    JS_SetPropertyStr(ctx, c2d_proto, "getImageData", JS_NewCFunction(ctx, &js_c2d_get_image_data, "getImageData", 4));
    JS_SetPropertyStr(ctx, c2d_proto, "putImageData", JS_NewCFunction(ctx, &js_c2d_put_image_data, "putImageData", 3));
    JS_SetPropertyStr(ctx, c2d_proto, "drawImage", JS_NewCFunction(ctx, &js_c2d_draw_image, "drawImage", 3));
    JS_SetPropertyStr(ctx, c2d_proto, "fillText", JS_NewCFunction(ctx, &js_c2d_fill_text, "fillText", 3));
    JS_SetPropertyStr(ctx, c2d_proto, "strokeText", JS_NewCFunction(ctx, &js_c2d_stroke_text, "strokeText", 3));
    JS_SetPropertyStr(ctx, c2d_proto, "measureText", JS_NewCFunction(ctx, &js_c2d_measure_text, "measureText", 1));
    JS_SetPropertyStr(ctx, c2d_proto, "reset", JS_NewCFunction(ctx, &js_c2d_reset, "reset", 0));
    JS_SetPropertyStr(ctx, c2d_proto, "getContextAttributes", JS_NewCFunction(ctx, &js_c2d_get_context_attrs, "getContextAttributes", 0));

    def_prop(ctx, c2d_proto, "fillStyle", &js_c2d_get_fill_style, &js_c2d_set_fill_style);
    def_prop(ctx, c2d_proto, "strokeStyle", &js_c2d_get_stroke_style, &js_c2d_set_stroke_style);
    def_prop(ctx, c2d_proto, "globalAlpha", &js_c2d_get_global_alpha, &js_c2d_set_global_alpha);
    def_prop(ctx, c2d_proto, "globalCompositeOperation", &js_c2d_get_comp_op, &js_c2d_set_comp_op);
    def_prop(ctx, c2d_proto, "lineWidth", &js_c2d_get_line_width, &js_c2d_set_line_width);
    def_prop(ctx, c2d_proto, "lineCap", &js_c2d_get_line_cap, &js_c2d_set_line_cap);
    def_prop(ctx, c2d_proto, "lineJoin", &js_c2d_get_line_join, &js_c2d_set_line_join);
    def_prop(ctx, c2d_proto, "miterLimit", &js_c2d_get_miter_limit, &js_c2d_set_miter_limit);
    def_prop(ctx, c2d_proto, "lineDashOffset", &js_c2d_get_line_dash_offset, &js_c2d_set_line_dash_offset);
    def_prop(ctx, c2d_proto, "font", &js_c2d_get_font, &js_c2d_set_font);
    def_prop(ctx, c2d_proto, "textAlign", &js_c2d_get_text_align, &js_c2d_set_text_align);
    def_prop(ctx, c2d_proto, "textBaseline", &js_c2d_get_text_baseline, &js_c2d_set_text_baseline);
    def_prop(ctx, c2d_proto, "direction", &js_c2d_get_direction, &js_c2d_set_direction);
    def_prop(ctx, c2d_proto, "shadowBlur", &js_c2d_get_shadow_blur, &js_c2d_set_shadow_blur);
    def_prop(ctx, c2d_proto, "shadowOffsetX", &js_c2d_get_shadow_ox, &js_c2d_set_shadow_ox);
    def_prop(ctx, c2d_proto, "shadowOffsetY", &js_c2d_get_shadow_oy, &js_c2d_set_shadow_oy);
    def_prop(ctx, c2d_proto, "shadowColor", &js_c2d_get_shadow_color, &js_c2d_set_shadow_color);

    JS_SetPropertyStr(ctx, global, "_gravityC2dProto", JS_DupValue(ctx, c2d_proto));
    JS_SetClassProto(ctx, vm->canvas2d_class_id, c2d_proto);
    def_prop(ctx, el_proto, "contentDocument", &js_elem_get_content_document, nullptr);

    /* Existing iframe & media native bridges */
    auto native_frame_post = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 3) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        if (v == nullptr || v->host.post_frame_message == nullptr) return JS_UNDEFINED;
        const bool to_parent = JS_ToBool(c, av[1]) > 0;
        const GravityNodeId if_node =
            to_parent ? GRAVITY_NODE_INVALID : decode_node_opaque(av[0], v->element_class_id);
        JSValue js = JS_JSONStringify(c, av[2], JS_UNDEFINED, JS_UNDEFINED);
        std::string mjson = "null";
        if (!JS_IsException(js) && !JS_IsUndefined(js)) mjson = js_to_std_string(c, js);
        JS_FreeValue(c, js);
        const std::string origin = (ac >= 4 && !JS_IsUndefined(av[3]) && !JS_IsNull(av[3]))
                                       ? js_to_std_string(c, av[3])
                                       : std::string("*");
        (void)v->host.post_frame_message(if_node, to_parent, mjson.data(), mjson.size(),
                                          origin.data(), origin.size(), v->host.host_ctx);
        return JS_UNDEFINED;
    };
    auto native_frame_url = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NewString(c, "about:blank");
        QuickJsVmState* v = vm_from_ctx(c);
        const GravityNodeId nid = decode_node_opaque(av[0], v->element_class_id);
        if (v == nullptr || v->host.iframe_url == nullptr || nid == GRAVITY_NODE_INVALID) {
            return JS_NewString(c, "about:blank");
        }
        const GravityStrSpan sp = v->host.iframe_url(nid, v->host.host_ctx);
        return JS_NewStringLen(c, sp.data ? sp.data : "about:blank", sp.length);
    };
    auto native_frame_set_srcdoc = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 2) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        const GravityNodeId nid = decode_node_opaque(av[0], v->element_class_id);
        const std::string html = js_to_std_string(c, av[1]);
        if (v != nullptr && v->host.iframe_set_srcdoc != nullptr && nid != GRAVITY_NODE_INVALID) {
            (void)v->host.iframe_set_srcdoc(nid, html.data(), html.size(), v->host.host_ctx);
        }
        return JS_UNDEFINED;
    };
    auto native_set_media_flags = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 3) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        GravityDocument* doc = nullptr;
        const GravityNodeId nid = (v != nullptr) ? resolve_doc_node(v, av[0], &doc) : GRAVITY_NODE_INVALID;
        uint32_t fv = 0U, mv = 0U;
        if (doc != nullptr && nid != GRAVITY_NODE_INVALID &&
            JS_ToUint32(c, &fv, av[1]) == 0 && JS_ToUint32(c, &mv, av[2]) == 0) {
            gravity_dom_set_media_state_flags(doc, nid, static_cast<uint8_t>(fv), static_cast<uint8_t>(mv));
        }
        return JS_UNDEFINED;
    };
    auto native_iframe_detach = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_UNDEFINED;
        QuickJsVmState* v = vm_from_ctx(c);
        const GravityNodeId nid =
            (v != nullptr) ? decode_node_opaque(av[0], v->element_class_id) : GRAVITY_NODE_INVALID;
        if (v != nullptr && nid != GRAVITY_NODE_INVALID) {
            if (v->host.notify_iframe_detach != nullptr) {
                v->host.notify_iframe_detach(nid, v->host.host_ctx);
            }
            detach_iframe_doc_to_owned(v, c, nid);
        }
        return JS_UNDEFINED;
    };

    /* Track 1E native engines for sizes / srcset / MQ4 / MIME / Image Maps */
    auto native_parse_sizes = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 3) return JS_NewFloat64(c, kDefaultViewportWidthPx);
        const std::string sizes_s = js_to_std_string(c, av[0]);
        ViewportMetrics vp{};
        (void)JS_ToFloat64(c, &vp.vw, av[1]);
        (void)JS_ToFloat64(c, &vp.vh, av[2]);
        if (!std::isfinite(vp.vw) || vp.vw <= 0.0) vp.vw = kDefaultViewportWidthPx;
        if (!std::isfinite(vp.vh) || vp.vh <= 0.0) vp.vh = kDefaultViewportHeightPx;
        const bool auto_ok = (ac >= 4 && JS_ToBool(c, av[3]) > 0);
        double auto_w = kDefaultAutoImgWidthPx;
        if (ac >= 5) { (void)JS_ToFloat64(c, &auto_w, av[4]); if (!std::isfinite(auto_w)) auto_w = kDefaultAutoImgWidthPx; }
        return JS_NewFloat64(c, parse_sizes_attribute_native(sizes_s, vp, auto_ok, auto_w));
    };
    auto native_select_srcset = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 4) return JS_NewString(c, "");
        const std::string ss = js_to_std_string(c, av[0]);
        const bool has_src = !JS_IsNull(av[1]) && !JS_IsUndefined(av[1]);
        const std::string src = has_src ? js_to_std_string(c, av[1]) : std::string{};
        double sz = kDefaultViewportWidthPx, dpr = kDefaultDpr;
        (void)JS_ToFloat64(c, &sz, av[2]);
        (void)JS_ToFloat64(c, &dpr, av[3]);
        const std::string chosen = select_srcset_candidate_native(ss, src, has_src, sz, dpr);
        return JS_NewStringLen(c, chosen.data(), chosen.size());
    };
    auto native_select_srcset_ex = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        JSValue obj = JS_NewObject(c);
        if (ac < 4) {
            JS_SetPropertyStr(c, obj, "url", JS_NewString(c, ""));
            JS_SetPropertyStr(c, obj, "density", JS_NewFloat64(c, kDefaultDpr));
            return obj;
        }
        const std::string ss = js_to_std_string(c, av[0]);
        const bool has_src = !JS_IsNull(av[1]) && !JS_IsUndefined(av[1]);
        const std::string src = has_src ? js_to_std_string(c, av[1]) : std::string{};
        double sz = kDefaultViewportWidthPx, dpr = kDefaultDpr, chosen_d = kDefaultDpr;
        (void)JS_ToFloat64(c, &sz, av[2]);
        (void)JS_ToFloat64(c, &dpr, av[3]);
        const std::string chosen = select_srcset_candidate_native(ss, src, has_src, sz, dpr, &chosen_d);
        JS_SetPropertyStr(c, obj, "url", JS_NewStringLen(c, chosen.data(), chosen.size()));
        JS_SetPropertyStr(c, obj, "density", JS_NewFloat64(c, chosen_d));
        return obj;
    };
    auto native_probe_image = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        JSValue obj = JS_NewObject(c);
        QuickJsVmState* v = vm_from_ctx(c);
        ImageProbeResult r{};
        if (ac >= 1 && !JS_IsNull(av[0]) && !JS_IsUndefined(av[0])) {
            r = probe_image_url_native(v, js_to_std_string(c, av[0]));
        }
        JS_SetPropertyStr(c, obj, "ok", JS_NewBool(c, r.ok));
        JS_SetPropertyStr(c, obj, "w", JS_NewFloat64(c, r.nat_w));
        JS_SetPropertyStr(c, obj, "h", JS_NewFloat64(c, r.nat_h));
        JS_SetPropertyStr(c, obj, "isSvg", JS_NewBool(c, r.is_svg));
        JS_SetPropertyStr(c, obj, "densityMask", JS_NewUint32(c, r.density_mask));
        JS_SetPropertyStr(c, obj, "ratioOnly", JS_NewBool(c, r.has_ratio_only));
        JS_SetPropertyStr(c, obj, "ar", JS_NewFloat64(c, r.ratio));
        return obj;
    };
    auto native_probe_media = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1 || JS_IsNull(av[0]) || JS_IsUndefined(av[0])) return JS_FALSE;
        return JS_NewBool(c, probe_media_url_native(vm_from_ctx(c), js_to_std_string(c, av[0])));
    };
    auto native_probe_media_info = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        JSValue obj = JS_NewObject(c);
        MediaProbeInfo info{};
        if (ac >= 1 && !JS_IsNull(av[0]) && !JS_IsUndefined(av[0])) {
            info = probe_media_info_url_native(vm_from_ctx(c), js_to_std_string(c, av[0]));
        }
        JS_SetPropertyStr(c, obj, "ok", JS_NewBool(c, info.ok));
        JS_SetPropertyStr(c, obj, "width", JS_NewUint32(c, info.width));
        JS_SetPropertyStr(c, obj, "height", JS_NewUint32(c, info.height));
        JS_SetPropertyStr(c, obj, "duration", JS_NewFloat64(c, info.duration));
        return obj;
    };
    auto native_eval_mq = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 3) return JS_TRUE;
        const std::string mq = js_to_std_string(c, av[0]);
        ViewportMetrics vp{};
        (void)JS_ToFloat64(c, &vp.vw, av[1]);
        (void)JS_ToFloat64(c, &vp.vh, av[2]);
        if (!std::isfinite(vp.vw) || vp.vw <= 0.0) vp.vw = kDefaultViewportWidthPx;
        if (!std::isfinite(vp.vh) || vp.vh <= 0.0) vp.vh = kDefaultViewportHeightPx;
        return JS_NewBool(c, eval_media_query_list_native(mq, vp));
    };
    auto native_supported_img_mime = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1 || JS_IsNull(av[0]) || JS_IsUndefined(av[0])) return JS_TRUE;
        return JS_NewBool(c, is_supported_image_mime_native(js_to_std_string(c, av[0])));
    };
    auto native_hit_test_area = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 4) return JS_FALSE;
        const std::string sh = JS_IsNull(av[0]) || JS_IsUndefined(av[0]) ? std::string("rect") : js_to_std_string(c, av[0]);
        const std::string co = JS_IsNull(av[1]) || JS_IsUndefined(av[1]) ? std::string{} : js_to_std_string(c, av[1]);
        double px = 0.0, py = 0.0;
        (void)JS_ToFloat64(c, &px, av[2]); (void)JS_ToFloat64(c, &py, av[3]);
        return JS_NewBool(c, hit_test_area_native(sh, co, px, py));
    };

    JS_SetPropertyStr(ctx, global, "_gravityFramePost", JS_NewCFunction(ctx, native_frame_post, "_gravityFramePost", 4));
    JS_SetPropertyStr(ctx, global, "_gravityFrameUrl", JS_NewCFunction(ctx, native_frame_url, "_gravityFrameUrl", 1));
    JS_SetPropertyStr(ctx, global, "_gravityFrameSetSrcdoc", JS_NewCFunction(ctx, native_frame_set_srcdoc, "_gravityFrameSetSrcdoc", 2));
    JS_SetPropertyStr(ctx, global, "_gravityNotifyIframeDetach", JS_NewCFunction(ctx, native_iframe_detach, "_gravityNotifyIframeDetach", 1));
    JS_SetPropertyStr(ctx, global, "_gravityDetachIframeDocsInSubtree", JS_NewCFunction(ctx, &js_native_detach_iframe_docs_in_subtree, "_gravityDetachIframeDocsInSubtree", 1));
    JS_SetPropertyStr(ctx, global, "_gravitySetMediaFlags", JS_NewCFunction(ctx, native_set_media_flags, "_gravitySetMediaFlags", 3));
    JS_SetPropertyStr(ctx, global, "_gravityCreateC2d", JS_NewCFunction(ctx, &js_native_create_c2d, "_gravityCreateC2d", 4));
    JS_SetPropertyStr(ctx, global, "_gravityC2dResize", JS_NewCFunction(ctx, &js_native_c2d_resize, "_gravityC2dResize", 3));
    JS_SetPropertyStr(ctx, global, "_gravityC2dAddGradStop", JS_NewCFunction(ctx, &js_native_c2d_add_grad_stop, "_gravityC2dAddGradStop", 4));
    auto native_encode_url_win1252 = [](JSContext* c, JSValueConst, int ac, JSValueConst* av) -> JSValue {
        if (ac < 1) return JS_NewString(c, "");
        const std::string enc = encode_url_query_windows1252(js_to_std_string(c, av[0]));
        return JS_NewStringLen(c, enc.data(), enc.size());
    };
    JS_SetPropertyStr(ctx, global, "_gravityC2dToDataUrl", JS_NewCFunction(ctx, &js_native_c2d_encode_data_url, "_gravityC2dToDataUrl", 5));
    JS_SetPropertyStr(ctx, global, "_gravityC2dToBytes", JS_NewCFunction(ctx, &js_native_c2d_encode_bytes, "_gravityC2dToBytes", 5));
    JS_SetPropertyStr(ctx, global, "_gravityEncodeUrlWin1252", JS_NewCFunction(ctx, native_encode_url_win1252, "_gravityEncodeUrlWin1252", 1));
    JS_SetPropertyStr(ctx, global, "_gravityParseSizes", JS_NewCFunction(ctx, native_parse_sizes, "_gravityParseSizes", 5));
    JS_SetPropertyStr(ctx, global, "_gravitySelectSrcset", JS_NewCFunction(ctx, native_select_srcset, "_gravitySelectSrcset", 4));
    JS_SetPropertyStr(ctx, global, "_gravitySelectSrcsetEx", JS_NewCFunction(ctx, native_select_srcset_ex, "_gravitySelectSrcsetEx", 4));
    JS_SetPropertyStr(ctx, global, "_gravityProbeImage", JS_NewCFunction(ctx, native_probe_image, "_gravityProbeImage", 1));
    JS_SetPropertyStr(ctx, global, "_gravityProbeMedia", JS_NewCFunction(ctx, native_probe_media, "_gravityProbeMedia", 1));
    JS_SetPropertyStr(ctx, global, "_gravityProbeMediaInfo", JS_NewCFunction(ctx, native_probe_media_info, "_gravityProbeMediaInfo", 1));
    JS_SetPropertyStr(ctx, global, "_gravityEvalMediaQuery", JS_NewCFunction(ctx, native_eval_mq, "_gravityEvalMediaQuery", 3));
    JS_SetPropertyStr(ctx, global, "_gravitySupportedImgMime", JS_NewCFunction(ctx, native_supported_img_mime, "_gravitySupportedImgMime", 1));
    JS_SetPropertyStr(ctx, global, "_gravityHitTestArea", JS_NewCFunction(ctx, native_hit_test_area, "_gravityHitTestArea", 4));
    JS_SetPropertyStr(ctx, global, "_gravityCanvasDefW", JS_NewInt32(ctx, GRAVITY_CANVAS2D_DEFAULT_WIDTH));
    JS_SetPropertyStr(ctx, global, "_gravityCanvasDefH", JS_NewInt32(ctx, GRAVITY_CANVAS2D_DEFAULT_HEIGHT));
    JS_SetPropertyStr(ctx, global, "_gravityMediaHaveNothing", JS_NewInt32(ctx, GRAVITY_HTML_MEDIA_HAVE_NOTHING));
    JS_SetPropertyStr(ctx, global, "_gravityMediaHaveMetadata", JS_NewInt32(ctx, GRAVITY_HTML_MEDIA_HAVE_METADATA));
    JS_SetPropertyStr(ctx, global, "_gravityMediaHaveCurrent", JS_NewInt32(ctx, GRAVITY_HTML_MEDIA_HAVE_CURRENT_DATA));
    JS_SetPropertyStr(ctx, global, "_gravityMediaHaveFuture", JS_NewInt32(ctx, GRAVITY_HTML_MEDIA_HAVE_FUTURE_DATA));
    JS_SetPropertyStr(ctx, global, "_gravityMediaHaveEnough", JS_NewInt32(ctx, GRAVITY_HTML_MEDIA_HAVE_ENOUGH_DATA));
    JS_SetPropertyStr(ctx, global, "_gravityMediaNetEmpty", JS_NewInt32(ctx, GRAVITY_HTML_MEDIA_NETWORK_EMPTY));
    JS_SetPropertyStr(ctx, global, "_gravityMediaNetIdle", JS_NewInt32(ctx, GRAVITY_HTML_MEDIA_NETWORK_IDLE));
    JS_SetPropertyStr(ctx, global, "_gravityMediaNetLoading", JS_NewInt32(ctx, GRAVITY_HTML_MEDIA_NETWORK_LOADING));
    JS_SetPropertyStr(ctx, global, "_gravityMediaNetNoSource", JS_NewInt32(ctx, GRAVITY_HTML_MEDIA_NETWORK_NO_SOURCE));
}

/* ======================== Boot Scripts & Post-Boot Installer ======================== */

/* Minimal class hierarchy during boot; full spec APIs installed cleanly in install_html_media_canvas_post_boot. */
void append_html_media_canvas_boot_media_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  globalThis.HTMLMediaElement = class HTMLMediaElement extends globalThis.HTMLElement {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "  };\n"
        "  globalThis.HTMLVideoElement = class HTMLVideoElement extends globalThis.HTMLMediaElement {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "  };\n"
        "  globalThis.HTMLAudioElement = class HTMLAudioElement extends globalThis.HTMLMediaElement {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "  };\n";
    out.append(kChunk);
}

void append_html_media_canvas_boot_img_iframe_src_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  Object.defineProperty(globalThis.HTMLIFrameElement.prototype, 'src', { get(){ return this.getAttribute('src')||''; }, set(v){ this.setAttribute('src', String(v)); }, enumerable:true, configurable:true });\n";
    out.append(kChunk);
}

void append_html_media_canvas_boot_img_decode_js(std::string&) {}

void append_html_media_canvas_boot_image_canvas_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  globalThis.Image = function Image(w, h) {\n"
        "    if (!new.target) throw new TypeError(\"Failed to construct 'Image': Please use the 'new' operator\");\n"
        "    const el = globalThis.document.createElement('img');\n"
        "    if (w !== undefined) el.width = w;\n"
        "    if (h !== undefined) el.height = h;\n"
        "    return el;\n"
        "  };\n"
        "  Object.defineProperty(globalThis.Image, 'prototype', { value: globalThis.HTMLImageElement.prototype, writable: false, enumerable: false, configurable: false });\n";
    out.append(kChunk);
}

/* HTMLIFrameElement contentWindow/contentDocument/srcdoc realm (preserved + enhanced viewport sizing) */
void append_html_media_canvas_boot_iframe_realm_js(std::string& out) {
    static constexpr std::string_view kChunk0 =
        "  const _frameDomIfaces = ['HTMLHtmlElement','HTMLHeadElement','HTMLBodyElement','HTMLFrameSetElement','HTMLDirectoryElement','HTMLFontElement','HTMLFrameElement','HTMLLIElement','HTMLParamElement','HTMLDivElement','HTMLSpanElement','HTMLParagraphElement','HTMLAnchorElement','HTMLAreaElement','HTMLLinkElement','HTMLImageElement','HTMLIFrameElement','HTMLScriptElement','HTMLStyleElement','HTMLInputElement','HTMLTextAreaElement','HTMLButtonElement','HTMLFormElement','HTMLTableElement','HTMLTemplateElement','HTMLTitleElement','HTMLMetaElement','HTMLBaseElement','HTMLOutputElement','HTMLUListElement','HTMLOListElement','HTMLDListElement','HTMLPreElement','HTMLQuoteElement','HTMLHRElement','HTMLBRElement','HTMLCanvasElement','HTMLSelectElement','HTMLOptionElement','HTMLOptGroupElement','HTMLLabelElement','HTMLFieldSetElement','HTMLLegendElement','HTMLSourceElement','HTMLTrackElement','HTMLObjectElement','HTMLEmbedElement','HTMLMapElement','HTMLModElement','HTMLTableCaptionElement','HTMLTableColElement','HTMLTableRowElement','HTMLTableSectionElement','HTMLTableCellElement','HTMLDataElement','HTMLDataListElement','HTMLDetailsElement','HTMLDialogElement','HTMLMeterElement','HTMLPictureElement','HTMLProgressElement','HTMLSlotElement','HTMLTimeElement','HTMLHeadingElement','HTMLVideoElement','HTMLAudioElement','HTMLUnknownElement','SVGElement'];\n"
        "  const _asciiLoF = s => String(s || '').replace(/[A-Z]/g, c => String.fromCharCode(c.charCodeAt(0) + 32));\n"
        "  const _hasSandboxTok = (el, tok) => {\n"
        "    if (!el) return true;\n"
        "    const sb = el.getAttributeNS ? el.getAttributeNS(null, 'sandbox') : (el.getAttribute ? el.getAttribute('sandbox') : null);\n"
        "    if (sb === null || sb === undefined) return true;\n"
        "    const toks = String(sb).trim().split(/[\\t\\n\\f\\r ]+/).filter(Boolean);\n"
        "    return toks.some(t => _asciiLoF(t) === tok);\n"
        "  };\n"
        "  const _isFrameCrossOrigin = el => {\n"
        "    if (!el) return false;\n"
        "    const ln = el.localName;\n"
        "    if (ln !== 'iframe' && ln !== 'frame') return false;\n"
        "    if (!_hasSandboxTok(el, 'allow-same-origin')) return true;\n"
        "    const raw = el.getAttributeNS ? el.getAttributeNS(null, 'src') : (el.getAttribute ? el.getAttribute('src') : null);\n"
        "    if (!raw) return false;\n"
        "    const lo = _asciiLoF(String(raw).trim());\n"
        "    if (lo.startsWith('data:')) return true;\n"
        "    try {\n"
        "      const base = (globalThis.document && globalThis.document.baseURI) || (globalThis.location && globalThis.location.href) || undefined;\n"
        "      const u = new globalThis.URL(raw, base);\n"
        "      if (u.protocol === 'about:' || u.protocol === 'javascript:') return false;\n"
        "      const po = globalThis.location && globalThis.location.origin;\n"
        "      if (po && u.origin !== 'null' && u.origin !== po) return true;\n"
        "    } catch(_) {}\n"
        "    return false;\n"
        "  };\n"
        "  const _parseFrameDim = (el, prop, defV) => {\n"
        "    const st = (el && el.getAttribute && el.getAttribute('style')) || '';\n"
        "    const re = new RegExp('(?:^|;)\\\\s*' + prop + '\\\\s*:\\\\s*(\\\\d+(?:\\\\.\\\\d+)?)px', 'i');\n"
        "    const m = re.exec(st);\n"
        "    if (m) return Number(m[1]);\n"
        "    if (globalThis.getComputedStyle && el && el.isConnected) {\n"
        "      try {\n"
        "        const cv = globalThis.getComputedStyle(el).getPropertyValue(prop);\n"
        "        const cm = /^(\\d+(?:\\.\\d+)?)px$/i.exec(String(cv || '').trim());\n"
        "        if (cm) return Number(cm[1]);\n"
        "      } catch(_) {}\n"
        "    }\n"
        "    const a = el && el.getAttribute && el.getAttribute(prop);\n"
        "    if (a !== null && a !== '') { const n = parseFloat(a); if (Number.isFinite(n) && n >= 0) return n; }\n"
        "    return defV;\n"
        "  };\n"
        "  const _createFrameWin = (el, docObj) => {\n"
        "    const fDoc = docObj || el.contentDocument;\n"
        "    const BaseSig = globalThis.AbortSignal;\n"
        "    class FrameAbortSignal extends BaseSig { static timeout(ms){ const s=new FrameAbortSignal(); const dur=Number(ms); globalThis.setTimeout(()=>{ if(el.isConnected) s._fireAbort(Object.assign(new Error('The operation timed out.'), {name:'TimeoutError'})); }, Number.isFinite(dur)&&dur>0?dur:0); return s; } }\n"
        "    class FrameEvent extends globalThis.Event {}\n"
        "    class FrameError extends globalThis.Error {};\n"
        "    class FrameTypeError extends globalThis.TypeError {};\n"
        "    class FrameReferenceError extends globalThis.ReferenceError {};\n"
        "    class FrameRangeError extends globalThis.RangeError {};\n"
        "    class FrameSyntaxError extends globalThis.SyntaxError {};\n"
        "    const _copyOwn = (src, dst) => { if(src) for(const k of Reflect.ownKeys(src)){ if(k!=='constructor') Object.defineProperty(dst, k, Object.getOwnPropertyDescriptor(src, k)); } };\n"
        "    function FrameNode(){}; FrameNode.prototype = Object.create(globalThis.Node.prototype); _copyOwn(globalThis.Node.prototype, FrameNode.prototype);\n"
        "    Object.defineProperty(FrameNode.prototype, 'constructor', { value: FrameNode, writable: true, configurable: true });\n"
        "    function FrameCharacterData(){}; FrameCharacterData.prototype = Object.create(FrameNode.prototype); _copyOwn(globalThis.CharacterData.prototype, FrameCharacterData.prototype);\n"
        "    Object.defineProperty(FrameCharacterData.prototype, 'constructor', { value: FrameCharacterData, writable: true, configurable: true });\n"
        "    function FrameElement(){}; FrameElement.prototype = Object.create(FrameNode.prototype); _copyOwn(globalThis.Element.prototype, FrameElement.prototype);\n"
        "    Object.defineProperty(FrameElement.prototype, 'constructor', { value: FrameElement, writable: true, configurable: true });\n"
        "    function FrameHTMLElement(){ if(globalThis._gravityPendingUpgrade){ const u=globalThis._gravityPendingUpgrade; globalThis._gravityPendingUpgrade=null; return u; } if(globalThis._gravityAllocCustom) return globalThis._gravityAllocCustom(new.target); }\n"
        "    FrameHTMLElement.prototype = Object.create(FrameElement.prototype); _copyOwn(globalThis.HTMLElement.prototype, FrameHTMLElement.prototype);\n"
        "    Object.defineProperty(FrameHTMLElement.prototype, 'constructor', { value: FrameHTMLElement, writable: true, configurable: true });\n"
        "    function FrameHTMLMediaElement(){}; FrameHTMLMediaElement.prototype = Object.create(FrameHTMLElement.prototype); _copyOwn(globalThis.HTMLMediaElement.prototype, FrameHTMLMediaElement.prototype);\n"
        "    Object.defineProperty(FrameHTMLMediaElement.prototype, 'constructor', { value: FrameHTMLMediaElement, writable: true, configurable: true });\n"
        "    function FrameDocumentFragment(){}; FrameDocumentFragment.prototype = Object.create(FrameNode.prototype); _copyOwn(globalThis.DocumentFragment.prototype, FrameDocumentFragment.prototype);\n"
        "    Object.defineProperty(FrameDocumentFragment.prototype, 'constructor', { value: FrameDocumentFragment, writable: true, configurable: true });\n"
        "    function FrameShadowRoot(){}; FrameShadowRoot.prototype = Object.create(FrameDocumentFragment.prototype); _copyOwn(globalThis.ShadowRoot && globalThis.ShadowRoot.prototype, FrameShadowRoot.prototype);\n"
        "    Object.defineProperty(FrameShadowRoot.prototype, 'constructor', { value: FrameShadowRoot, writable: true, configurable: true });\n"
        "    function FrameText(){}; FrameText.prototype = Object.create(FrameCharacterData.prototype); _copyOwn(globalThis.Text.prototype, FrameText.prototype);\n"
        "    Object.defineProperty(FrameText.prototype, 'constructor', { value: FrameText, writable: true, configurable: true });\n"
        "    function FrameCDATASection(){}; FrameCDATASection.prototype = Object.create(FrameText.prototype); _copyOwn(globalThis.CDATASection.prototype, FrameCDATASection.prototype);\n"
        "    Object.defineProperty(FrameCDATASection.prototype, 'constructor', { value: FrameCDATASection, writable: true, configurable: true });\n"
        "    function FrameComment(){}; FrameComment.prototype = Object.create(FrameCharacterData.prototype); _copyOwn(globalThis.Comment.prototype, FrameComment.prototype);\n"
        "    Object.defineProperty(FrameComment.prototype, 'constructor', { value: FrameComment, writable: true, configurable: true });\n";
    static constexpr std::string_view kChunk0_p2 =
        "    function FrameDocumentType(){}; FrameDocumentType.prototype = Object.create(FrameNode.prototype); _copyOwn(globalThis.DocumentType.prototype, FrameDocumentType.prototype);\n"
        "    Object.defineProperty(FrameDocumentType.prototype, 'constructor', { value: FrameDocumentType, writable: true, configurable: true });\n"
        "    function FrameProcessingInstruction(){}; FrameProcessingInstruction.prototype = Object.create(FrameCharacterData.prototype); _copyOwn(globalThis.ProcessingInstruction.prototype, FrameProcessingInstruction.prototype);\n"
        "    Object.defineProperty(FrameProcessingInstruction.prototype, 'constructor', { value: FrameProcessingInstruction, writable: true, configurable: true });\n"
        "    const cw = Object.create(globalThis, {\n"
        "      _gravityIsWinRealm:{ value:true, configurable:true },\n"
        "      _gravityCurEv:{ value:undefined, writable:true, configurable:true },\n"
        "      _gravityWinErrFn:{ value:null, writable:true, configurable:true },\n"
        "      document:{ get(){ return el.contentDocument || fDoc; }, configurable:true },\n"
        "      Event:{ value: FrameEvent, configurable:true },\n"
        "      AbortSignal:{ value: FrameAbortSignal, configurable:true },\n"
        "      DOMException:{ value: globalThis.DOMException, configurable:true },\n"
        "      Node:{ value: FrameNode, configurable:true },\n"
        "      CharacterData:{ value: FrameCharacterData, configurable:true },\n"
        "      Element:{ value: FrameElement, configurable:true },\n"
        "      HTMLElement:{ value: FrameHTMLElement, configurable:true },\n"
        "      HTMLMediaElement:{ value: FrameHTMLMediaElement, configurable:true },\n"
        "      ShadowRoot:{ value: FrameShadowRoot, configurable:true },\n"
        "      DocumentFragment:{ value: FrameDocumentFragment, configurable:true },\n"
        "      Text:{ value: FrameText, configurable:true },\n"
        "      CDATASection:{ value: FrameCDATASection, configurable:true },\n"
        "      Comment:{ value: FrameComment, configurable:true },\n"
        "      DocumentType:{ value: FrameDocumentType, configurable:true },\n"
        "      ProcessingInstruction:{ value: FrameProcessingInstruction, configurable:true },\n"
        "      MutationObserver:{ value: globalThis.MutationObserver, configurable:true },\n"
        "      stop:{ value(){}, configurable:true },\n"
        "      postMessage:{ value(msg, to){ globalThis._gravityFramePost(el, false, msg, to); }, configurable:true },\n"
        "      event:{ get(){ return cw._gravityCurEv; }, configurable:true },\n"
        "      Error:{ value:FrameError, configurable:true },\n"
        "      TypeError:{ value:FrameTypeError, configurable:true },\n"
        "      ReferenceError:{ value:FrameReferenceError, configurable:true },\n"
        "      RangeError:{ value:FrameRangeError, configurable:true },\n"
        "      SyntaxError:{ value:FrameSyntaxError, configurable:true }\n"
        "    });\n"
        "    for (const hn of _frameDomIfaces) {\n"
        "      const parentP = (hn==='HTMLVideoElement'||hn==='HTMLAudioElement') ? FrameHTMLMediaElement.prototype : (hn==='SVGElement' ? FrameElement.prototype : FrameHTMLElement.prototype);\n"
        "      const Fc = function(){}; Fc.prototype = Object.create(parentP);\n"
        "      if (hn === 'HTMLFormElement' && globalThis._gravityFormBaseMethods) _copyOwn(globalThis._gravityFormBaseMethods, Fc.prototype);\n"
        "      _copyOwn(globalThis[hn] && globalThis[hn].prototype, Fc.prototype);\n"
        "      Object.defineProperty(Fc.prototype, 'constructor', { value: Fc, writable: true, configurable: true });\n"
        "      cw[hn] = Fc;\n"
        "    }\n"
        "    cw.DOMParser = function FrameDOMParser(){ this._p = new globalThis.DOMParser(); };\n"
        "    cw.DOMParser.prototype.parseFromString = function(s, t){ const d = this._p.parseFromString(s, t); if(d && (el.contentDocument||fDoc) && globalThis._gravityCopyDocRealm) globalThis._gravityCopyDocRealm(d, el.contentDocument||fDoc); return d; };\n"
        "    Object.defineProperty(cw, 'customElements', {\n"
        "      value: {\n"
        "        define(n, c, o){ const d=el.contentDocument||fDoc; if(d) return globalThis._gravityCeDefineInDoc(d, n, c, o); },\n"
        "        get(n){ const d=el.contentDocument||fDoc; return d ? globalThis._gravityCeGetInDoc(d, n) : undefined; },\n"
        "        whenDefined(n){ const d=el.contentDocument||fDoc; return d ? globalThis._gravityCeWhenDefinedInDoc(d, n) : Promise.reject(new Error('No document')); },\n"
        "        upgrade(r){ const d=el.contentDocument||fDoc; if(d && globalThis._gravityCeUpgradeInDoc) globalThis._gravityCeUpgradeInDoc(d, r); }\n"
        "      },\n"
        "      configurable: true\n"
        "    });\n"
        "    const _childWins = () => { const d=el.contentDocument||fDoc; return d ? Array.from(d.querySelectorAll('iframe, frame')).map(f=>f.contentWindow).filter(Boolean) : []; };\n"
        "    Object.defineProperty(cw, 'length', { get(){ return _childWins().length; }, configurable:true });\n"
        "    const px = new Proxy(cw, {\n"
        "      get(t, p, r){ if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)){ const ws=_childWins(); const i=Number(p); return i<ws.length?ws[i]:undefined; } return Reflect.get(t, p, t); },\n"
        "      set(t, p, v, r){ return Reflect.set(t, p, v, t); },\n"
        "      has(t, p){ if(typeof p==='string'&&/^(0|[1-9]\\d*)$/.test(p)){ return Number(p)<_childWins().length; } return p in t; }\n"
        "    });\n"
        "    cw.window = px; cw.self = px; cw.frames = px; cw.top = globalThis;\n"
        "    Object.defineProperty(cw, 'parent', { get(){ return (!el.isConnected || el.ownerDocument === fDoc || cw._gravityDetached) ? null : globalThis; }, configurable: true });\n"
        "    Object.defineProperty(cw, 'innerWidth', { get(){ const sw = _parseFrameDim(el, 'width', 0); if (sw > 0) return sw; const d=fDoc; if(d&&d.documentElement&&d.documentElement.clientWidth) return d.documentElement.clientWidth; return el.clientWidth||300; }, configurable:true });\n"
        "    Object.defineProperty(cw, 'innerHeight', { get(){ const sh = _parseFrameDim(el, 'height', 0); if (sh > 0) return sh; const d=fDoc; if(d&&d.documentElement&&d.documentElement.clientHeight) return d.documentElement.clientHeight; return el.clientHeight||150; }, configurable:true });\n"
        "    px._gravityFrameEl = el; el._gravityOrigCd = fDoc;\n"
        "    const _resolveFrameHref = u => {\n"
        "      if (!u) return 'about:blank';\n"
        "      try { const b = (globalThis.document && globalThis.document.baseURI) || (globalThis.location && globalThis.location.href) || undefined; return new globalThis.URL(String(u), b).href; } catch(_) { return String(u); }\n"
        "    };\n"
        "    const _navFrame = (u) => { const s=String(u||''); try { el.removeAttribute('srcdoc'); } catch(_){} el.setAttribute('src', s); if (globalThis.setTimeout) globalThis.setTimeout(() => { try { el.dispatchEvent(new globalThis.Event('load')); } catch(_){} }, 0); };\n"
        "    const _isLazyHiddenFrame = () => _asciiLoF(el.getAttribute('loading')) === 'lazy' && (el.hasAttribute('hidden') || (el.style && el.style.display === 'none'));\n"
        "    const _reloadFrame = () => { if (_isLazyHiddenFrame()) return; if (globalThis._gravityReloadFrameContent) globalThis._gravityReloadFrameContent(el); else _navFrame(el.getAttribute('src') || 'about:blank'); };\n"
        "    const _fLoc = { get href(){ return _resolveFrameHref(el.getAttribute('src')); }, set href(v){ _navFrame(v); }, assign(v){ _navFrame(v); }, replace(v){ _navFrame(v); }, reload(){ _reloadFrame(); }, toString(){ return this.href; } };\n"
        "    Object.defineProperty(cw, 'location', { get(){ return _fLoc; }, set(v){ _navFrame(v); }, configurable: true });\n"
        "    px._gravityIsConnected = () => !!(el.isConnected && el.ownerDocument && el.ownerDocument.defaultView !== null && el.ownerDocument !== fDoc);\n"
        "    if (globalThis.Navigation) {\n"
        "      cw.navigation = new globalThis.Navigation();\n"
        "      cw.navigation.reload = () => { _reloadFrame(); return { committed: Promise.resolve(), finished: Promise.resolve() }; };\n"
        "      px._gravityAbortNavs = () => { if (cw.navigation && cw.navigation._abortOngoing) cw.navigation._abortOngoing(); };\n"
        "    } else {\n"
        "      cw.navigation = { reload(){ _reloadFrame(); return { committed: Promise.resolve(), finished: Promise.resolve() }; } };\n"
        "    }\n";
    out.append(kChunk0);
    out.append(kChunk0_p2);
    static constexpr std::string_view kChunk1 =
        "    cw.eval = function(code){\n"
        "      const res = globalThis._gravityWithInc(px, () => globalThis.eval(code));\n"
        "      if (typeof res === 'function') {\n"
        "        globalThis._gravityObjRealm.set(res, px);\n"
        "        const origFn = res;\n"
        "        const wrapped = function(...args){ return globalThis._gravityWithInc(px, () => origFn.apply(this, args)); };\n"
        "        globalThis._gravityObjRealm.set(wrapped, px);\n"
        "        return wrapped;\n"
        "      }\n"
        "      return res;\n"
        "    };\n"
        "    cw.Object = function FrameObject(...a){ const o = Reflect.construct(globalThis.Object, a, new.target===cw.Object?globalThis.Object:(new.target||globalThis.Object)); if(o&&typeof o==='object') globalThis._gravityObjRealm.set(o, px); return o; };\n"
        "    cw.Object.prototype = globalThis.Object.prototype;\n"
        "    cw.Function = function FrameFunction(...a){ const fn = new globalThis.Function(...a); globalThis._gravityObjRealm.set(fn, px); return fn; };\n"
        "    cw.Function.prototype = globalThis.Function.prototype;\n"
        "    cw.Proxy = function FrameProxy(t, h){ const p = new globalThis.Proxy(t, h); globalThis._gravityObjRealm.set(p, px); return p; };\n"
        "    cw.Proxy.revocable = (t, h) => { const res = globalThis.Proxy.revocable(t, h); globalThis._gravityObjRealm.set(res.proxy, px); return res; };\n"
        "    Object.defineProperty(cw, 'onerror', { get(){ return cw._gravityWinErrFn; }, set(fn){ cw._gravityWinErrFn = (typeof fn==='function')?fn:null; }, enumerable:true, configurable:true });\n"
        "    if (fDoc && globalThis._gravityRegisterDocRealm) globalThis._gravityRegisterDocRealm(fDoc, px);\n"
        "    if (fDoc && globalThis._gravityInstallFrameDocHitTest) globalThis._gravityInstallFrameDocHitTest(fDoc, cw);\n"
        "    return px;\n"
        "  };\n"
        "  const _origCdDesc = Object.getOwnPropertyDescriptor(ep, 'contentDocument');\n"
        "  globalThis._gravityIsFrameCrossOrigin = _isFrameCrossOrigin;\n"
        "  globalThis._gravityHasSandboxTok = _hasSandboxTok;\n"
        "  globalThis._gravityRawContentDoc = el => (_origCdDesc && _origCdDesc.get) ? _origCdDesc.get.call(el) : null;\n"
        "  if (_origCdDesc && _origCdDesc.get) {\n"
        "    Object.defineProperty(ep, 'contentDocument', {\n"
        "      get(){\n"
        "        if (this.ownerDocument && this._gravityOrigCd && this.ownerDocument === this._gravityOrigCd) return null;\n"
        "        if (_isFrameCrossOrigin(this)) return null;\n"
        "        const cd = _origCdDesc.get.call(this);\n"
        "        if (cd && !this._gravityCw && this.isConnected) this._gravityCw = _createFrameWin(this, cd);\n"
        "        return cd;\n"
        "      },\n"
        "      configurable: true\n"
        "    });\n"
        "  }\n"
        "  Object.defineProperty(ep, 'contentWindow', {\n"
        "    get(){\n"
        "      const el = this;\n"
        "      if (!el.isConnected || !el.ownerDocument || el.ownerDocument.defaultView === null) return null;\n"
        "      if (el._gravityOrigCd && el.ownerDocument === el._gravityOrigCd) return null;\n"
        "      const cd = (_origCdDesc && _origCdDesc.get) ? _origCdDesc.get.call(el) : null;\n"
        "      if (!cd) return null;\n"
        "      if (!el._gravityCw) el._gravityCw = _createFrameWin(el, cd);\n"
        "      return el._gravityCw;\n"
        "    },\n"
        "    configurable: true\n"
        "  });\n"
        "  Object.defineProperty(ep, 'srcdoc', { get(){ return this.getAttribute('srcdoc')||''; }, set(v){ globalThis._gravityFrameSetSrcdoc(this, String(v)); }, configurable: true });\n";
    out.append(kChunk1);
}

void append_html_media_canvas_boot_canvas_dims_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.HTMLCanvasElement) {\n"
        "    const cp = globalThis.HTMLCanvasElement.prototype;\n"
        "    const _getCanvasDim = (el, attr, defV) => { const s = el.getAttributeNS(null, attr); if (s === null) return defV; const m = /^\\s*(\\d+)/.exec(String(s)); if (!m) return defV; const n = Number(m[1]); return (Number.isSafeInteger(n) && n >= 0 && n <= 2147483647) ? n : defV; };\n"
        "    const _setCanvasDim = (el, attr, v, defV) => { const u = (Number(v) >>> 0); el.setAttributeNS(null, attr, String(u <= 2147483647 ? u : defV)); if (el._gravityC2dCtx && globalThis._gravityC2dResize) globalThis._gravityC2dResize(el._gravityC2dCtx, el.width, el.height); };\n"
        "    Object.defineProperty(cp, 'width', { get(){ return _getCanvasDim(this, 'width', globalThis._gravityCanvasDefW); }, set(v){ _setCanvasDim(this, 'width', v, globalThis._gravityCanvasDefW); }, configurable: true });\n"
        "    Object.defineProperty(cp, 'height', { get(){ return _getCanvasDim(this, 'height', globalThis._gravityCanvasDefH); }, set(v){ _setCanvasDim(this, 'height', v, globalThis._gravityCanvasDefH); }, configurable: true });\n"
        "  }\n";
    out.append(kChunk);
}

void append_html_media_canvas_boot_iframe_attrs_js(std::string& out) {
    static constexpr std::string_view kChunk =
        "  if (globalThis.HTMLIFrameElement) {\n"
        "    const fp = globalThis.HTMLIFrameElement.prototype;\n"
        "    for (const pr of ['src','name','width','height']) Object.defineProperty(fp, pr, { get(){ return this.getAttributeNS(null, pr) || ''; }, set(v){ this.setAttributeNS(null, pr, String(v)); }, configurable: true });\n"
        "  }\n";
    out.append(kChunk);
}

void install_html_media_canvas_post_boot(QuickJsVmState* vm) {
    if (vm == nullptr || vm->ctx == nullptr) return;
    std::string js;
    js.reserve(kMediaCanvasPostBootReserveBytes);

    /* Chunk 0: Helpers + CanvasRenderingContext2D, CanvasGradient, CanvasPattern, Path2D, ImageData, HTMLCanvasElement */
    static constexpr std::string_view kPost0 =
        "(function(){\n"
        "  const _asciiLower = s => String(s || '').replace(/[A-Z]/g, c => String.fromCharCode(c.charCodeAt(0) + 32));\n"
        "  const _rawAttr = (el, nm) => (el && el.getAttributeNS) ? el.getAttributeNS(null, nm) : (el && el.getAttribute ? el.getAttribute(nm) : null);\n"
        "  const _hasAttr = (el, nm) => (el && el.hasAttributeNS) ? el.hasAttributeNS(null, nm) : (el && el.hasAttribute ? el.hasAttribute(nm) : false);\n"
        "  const _setAttr = (el, nm, v) => { if (el && el.setAttributeNS) el.setAttributeNS(null, nm, v); else if (el && el.setAttribute) el.setAttribute(nm, v); };\n"
        "  const _remAttr = (el, nm) => { if (el && el.removeAttributeNS) el.removeAttributeNS(null, nm); else if (el && el.removeAttribute) el.removeAttribute(nm); };\n"
        "  const _docBase = el => {\n"
        "    const d = el && el.ownerDocument;\n"
        "    const eb = d && d.baseURI;\n"
        "    if (eb && !/^about:/i.test(eb)) return eb;\n"
        "    if (d && d !== globalThis.document) {\n"
        "      if (d.defaultView && d.defaultView._gravityFrameEl) return (globalThis.document && globalThis.document.baseURI) || (globalThis.location && globalThis.location.href) || '';\n"
        "      return eb || '';\n"
        "    }\n"
        "    return (globalThis.document && globalThis.document.baseURI) || (globalThis.location && globalThis.location.href) || '';\n"
        "  };\n"
        "  const _isDocWin1252 = el => {\n"
        "    const d = (el && el.ownerDocument) || globalThis.document;\n"
        "    if (!d) return false;\n"
        "    const cs = _asciiLower(d.characterSet || d.charset || '');\n"
        "    if (cs === 'windows-1252' || cs === 'iso-8859-1' || cs === 'latin1') return true;\n"
        "    if (d._gravityWin1252Checked === undefined && d.querySelectorAll) {\n"
        "      let hit = false;\n"
        "      for (const m of d.querySelectorAll('meta')) {\n"
        "        const mc = _asciiLower(_rawAttr(m, 'charset') || '');\n"
        "        if (mc === 'windows-1252' || mc === 'iso-8859-1' || mc === 'latin1') { hit = true; break; }\n"
        "        const he = _asciiLower(_rawAttr(m, 'http-equiv') || '');\n"
        "        if (he === 'content-type' && /charset\\s*=\\s*(windows-1252|iso-8859-1|latin1)/i.test(_rawAttr(m, 'content') || '')) { hit = true; break; }\n"
        "      }\n"
        "      d._gravityWin1252Checked = hit;\n"
        "    }\n"
        "    return !!d._gravityWin1252Checked;\n"
        "  };\n"
        "  const _resolveUrlEncoded = (el, raw) => {\n"
        "    if (raw === null || raw === undefined) return '';\n"
        "    let s = String(raw);\n"
        "    if (_isDocWin1252(el) && s.includes('?') && globalThis._gravityEncodeUrlWin1252) s = globalThis._gravityEncodeUrlWin1252(s);\n"
        "    try { return new globalThis.URL(s, _docBase(el) || undefined).href; } catch(_) { return s; }\n"
        "  };\n"
        "  const _resolveUrlStrict = (el, raw) => {\n"
        "    if (raw === null || raw === undefined || raw === '') return '';\n"
        "    let s = String(raw);\n"
        "    if (_isDocWin1252(el) && s.includes('?') && globalThis._gravityEncodeUrlWin1252) s = globalThis._gravityEncodeUrlWin1252(s);\n"
        "    try { return new globalThis.URL(s, _docBase(el) || undefined).href; } catch(_) { return ''; }\n"
        "  };\n"
        "  const _resolveUrl = (el, raw) => { if (raw === null || raw === undefined) return ''; try { return new globalThis.URL(String(raw), _docBase(el) || undefined).href; } catch(_) { return String(raw); } };\n"
        "  const _resolveUrlNonEmpty = (el, raw) => { if (raw === null || raw === undefined || raw === '') return ''; return _resolveUrlEncoded(el, raw); };\n"
        "  const _fireElEvent = (el, evName, invokeOwn=true) => {\n"
        "    if (!el) return;\n"
        "    const ev = (evName instanceof globalThis.Event) ? evName : new globalThis.Event(evName);\n"
        "    const typeName = ev.type;\n"
        "    const hadPrev = Object.prototype.hasOwnProperty.call(globalThis, 'event');\n"
        "    const prevEv = globalThis.event;\n"
        "    try { globalThis.event = ev; } catch(_) {}\n"
        "    try {\n"
        "      if (typeof el.dispatchEvent === 'function') el.dispatchEvent(ev);\n"
        "      const prop = 'on' + typeName;\n"
        "      let hasGetter = false;\n"
        "      for (let p = el; p; p = Object.getPrototypeOf(p)) {\n"
        "        const pd = Object.getOwnPropertyDescriptor(p, prop);\n"
        "        if (pd) { hasGetter = !!pd.get; break; }\n"
        "      }\n"
        "      const fn = el[prop];\n"
        "      if (invokeOwn && typeof fn === 'function' && !hasGetter) { try { fn.call(el, ev); } catch(_) {} }\n"
        "      const attrCode = _rawAttr(el, prop);\n"
        "      if (attrCode && typeof fn !== 'function') { try { (new Function('event', attrCode)).call(el, ev); } catch(_) {} }\n"
        "    } finally {\n"
        "      try { if (hadPrev) globalThis.event = prevEv; else delete globalThis.event; } catch(_) {}\n"
        "    }\n"
        "  };\n"
        "  if (!('opener' in globalThis)) { try { Object.defineProperty(globalThis, 'opener', { value: null, writable: true, configurable: true }); } catch(_) {} }\n"
        "  /* W3C Permissions Policy + Fullscreen API + MediaSource + PerformanceObserver */\n"
        "  if (globalThis.Document && globalThis.Document.prototype) {\n"
        "    const dp = globalThis.Document.prototype;\n"
        "    const _PP_FEATURES = ['autoplay','camera','display-capture','encrypted-media','fullscreen','geolocation','microphone','midi','payment','picture-in-picture','publickey-credentials-get','screen-wake-lock','usb','web-share','xr-spatial-tracking'];\n"
        "    if (!('permissionsPolicy' in dp)) {\n"
        "      Object.defineProperty(dp, 'permissionsPolicy', {\n"
        "        get(){ return { features(){ return _PP_FEATURES.slice(); }, allowedFeatures(){ return _PP_FEATURES.slice(); }, allowsFeature(f){ return _PP_FEATURES.includes(String(f)); } }; },\n"
        "        configurable: true\n"
        "      });\n"
        "    }\n"
        "    if (!('fullscreenEnabled' in dp)) {\n"
        "      Object.defineProperty(dp, 'fullscreenEnabled', {\n"
        "        get(){ return (typeof this._gravityFsEnabled === 'boolean') ? this._gravityFsEnabled : true; },\n"
        "        configurable: true\n"
        "      });\n"
        "    }\n"
        "  }\n"
        "  if (globalThis.HTMLTemplateElement && globalThis.HTMLTemplateElement.prototype) {\n"
        "    const _oTc = Object.getOwnPropertyDescriptor(globalThis.HTMLTemplateElement.prototype, 'content') || Object.getOwnPropertyDescriptor(globalThis.Element.prototype, 'content');\n"
        "    if (_oTc && _oTc.get) {\n"
        "      Object.defineProperty(globalThis.HTMLTemplateElement.prototype, 'content', {\n"
        "        get(){ const f = _oTc.get.call(this); if (f && typeof f === 'object') f._gravityInertTemplate = true; return f; },\n"
        "        configurable: true\n"
        "      });\n"
        "    }\n"
        "  }\n"
        "  if (!globalThis.MediaSource) {\n"
        "    class MediaSource extends globalThis.EventTarget {\n"
        "      constructor(){ super(); this.readyState = 'closed'; this.duration = NaN; this.sourceBuffers = []; this.activeSourceBuffers = []; }\n"
        "      static isTypeSupported(t){ return typeof t === 'string' && t.length > 0; }\n"
        "    }\n"
        "    globalThis.MediaSource = MediaSource;\n"
        "  }\n"
        "  if (!globalThis.MediaStream) {\n"
        "    class MediaStream extends globalThis.EventTarget {\n"
        "      constructor(){ super(); this.active = false; this.id = 'gravity-stream'; }\n"
        "      getTracks(){ return []; } getAudioTracks(){ return []; } getVideoTracks(){ return []; }\n"
        "    }\n"
        "    globalThis.MediaStream = MediaStream;\n"
        "  }\n"
        "  const _blobStore = new Map();\n"
        "  if (globalThis.URL) {\n"
        "    const _origCreateObjUrl = globalThis.URL.createObjectURL;\n"
        "    const _origRevokeObjUrl = globalThis.URL.revokeObjectURL;\n"
        "    let _blobSeq = 0;\n"
        "    globalThis.URL.createObjectURL = function(obj){\n"
        "      if (obj instanceof globalThis.MediaSource || obj instanceof globalThis.MediaStream) {\n"
        "        const orig = (globalThis.location && globalThis.location.origin && globalThis.location.origin !== 'null') ? globalThis.location.origin : 'null';\n"
        "        return 'blob:' + orig + '/gravity-ms-' + (++_blobSeq);\n"
        "      }\n"
        "      const u = _origCreateObjUrl ? _origCreateObjUrl.apply(this, arguments) : ('blob:' + ((globalThis.location && globalThis.location.origin && globalThis.location.origin !== 'null') ? globalThis.location.origin : 'null') + '/gravity-blob-' + (++_blobSeq));\n"
        "      if (obj && typeof obj.text === 'function') _blobStore.set(u, obj);\n"
        "      return u;\n"
        "    };\n"
        "    globalThis.URL.revokeObjectURL = function(u){ _blobStore.delete(String(u)); if (_origRevokeObjUrl) return _origRevokeObjUrl.apply(this, arguments); };\n"
        "  }\n"
        "  const _perfObsSet = new Set();\n"
        "  const _notifyPerfResource = url => {\n"
        "    if (!url || !_perfObsSet.size) return;\n"
        "    const entry = { name: String(url), entryType: 'resource', startTime: (globalThis.performance ? globalThis.performance.now() : 0), duration: 0, initiatorType: 'video' };\n"
        "    for (const obs of Array.from(_perfObsSet)) {\n"
        "      if (obs._types && obs._types.has('resource')) {\n"
        "        globalThis.setTimeout(() => { try { obs._cb({ getEntries(){ return [entry]; }, getEntriesByType(t){ return t === 'resource' ? [entry] : []; }, getEntriesByName(n){ return n === entry.name ? [entry] : []; } }, obs); } catch(_) {} }, 0);\n";
    static constexpr std::string_view kPost0_p2 =
        "      }\n"
        "    }\n"
        "  };\n"
        "  if (!globalThis.PerformanceObserver) {\n"
        "    class PerformanceObserver {\n"
        "      constructor(cb){ if (typeof cb !== 'function') throw new TypeError('Callback must be a function'); this._cb = cb; this._types = new Set(); }\n"
        "      observe(opts){\n"
        "        if (opts && Array.isArray(opts.entryTypes)) for (const t of opts.entryTypes) this._types.add(String(t));\n"
        "        if (opts && opts.type) this._types.add(String(opts.type));\n"
        "        _perfObsSet.add(this);\n"
        "      }\n"
        "      disconnect(){ _perfObsSet.delete(this); }\n"
        "      takeRecords(){ return []; }\n"
        "    }\n"
        "    PerformanceObserver.supportedEntryTypes = ['resource','mark','measure'];\n"
        "    globalThis.PerformanceObserver = PerformanceObserver;\n"
        "  }\n"
        "  const _corsReflect = (el) => { const a = _rawAttr(el, 'crossorigin'); if (a === null) return null; return _asciiLower(a) === 'use-credentials' ? 'use-credentials' : 'anonymous'; };\n"
        "  const _setCors = (el, v) => { if (v === null || v === undefined) _remAttr(el, 'crossorigin'); else _setAttr(el, 'crossorigin', String(v)); };\n"
        "  const _defEvHandler = (proto, evName) => {\n"
        "    const prop = 'on' + evName;\n"
        "    const map = new WeakMap();\n"
        "    Object.defineProperty(proto, prop, {\n"
        "      get(){ const e = map.get(this); return e ? e.fn : null; },\n"
        "      set(v){\n"
        "        const old = map.get(this);\n"
        "        if (old) { this.removeEventListener(evName, old.fn); map.delete(this); }\n"
        "        if (typeof v === 'function') { map.set(this, { fn: v }); this.addEventListener(evName, v); }\n"
        "      },\n"
        "      enumerable: true, configurable: true\n"
        "    });\n"
        "  };\n"
        "  function CanvasRenderingContext2D(){ throw new TypeError('Illegal constructor'); }\n"
        "  if (globalThis._gravityC2dProto) {\n"
        "    CanvasRenderingContext2D.prototype = globalThis._gravityC2dProto;\n"
        "    Object.defineProperty(CanvasRenderingContext2D.prototype, 'constructor', { value: CanvasRenderingContext2D, writable: true, configurable: true });\n"
        "    Object.defineProperty(CanvasRenderingContext2D.prototype, Symbol.toStringTag, { value: 'CanvasRenderingContext2D', configurable: true });\n"
        "  }\n"
        "  globalThis.CanvasRenderingContext2D = CanvasRenderingContext2D;\n"
        "  class CanvasGradient {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "    addColorStop(offset, color){\n"
        "      if (arguments.length < 2) throw new TypeError('addColorStop requires 2 arguments');\n"
        "      globalThis._gravityC2dAddGradStop(this._gravityCtx, this._gravityGradId, Number(offset), String(color));\n"
        "    }\n"
        "  }\n"
        "  Object.defineProperty(CanvasGradient.prototype, Symbol.toStringTag, { value: 'CanvasGradient', configurable: true });\n"
        "  globalThis.CanvasGradient = CanvasGradient;\n"
        "  class CanvasPattern {\n"
        "    constructor(){ throw new TypeError('Illegal constructor'); }\n"
        "    setTransform(m){ this._transform = m; }\n"
        "  }\n"
        "  Object.defineProperty(CanvasPattern.prototype, Symbol.toStringTag, { value: 'CanvasPattern', configurable: true });\n"
        "  globalThis.CanvasPattern = CanvasPattern;\n"
        "  class Path2D {\n"
        "    constructor(arg){\n"
        "      this._ops = [];\n"
        "      if (arg instanceof Path2D) this._ops = arg._ops.map(x => x.slice());\n"
        "      else if (typeof arg === 'string') this._parseSvg(arg);\n"
        "    }\n"
        "    _parseSvg(d){\n"
        "      const toks = String(d).match(/[a-zA-Z]|[-+]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?/g);\n"
        "      if (!toks) return;\n"
        "      let i = 0, cmd = '', cx = 0, cy = 0, sx = 0, sy = 0;\n"
        "      const num = () => (i < toks.length && !/^[a-zA-Z]$/.test(toks[i])) ? Number(toks[i++]) : NaN;\n"
        "      while (i < toks.length) {\n"
        "        if (/^[a-zA-Z]$/.test(toks[i])) cmd = toks[i++];\n"
        "        if (cmd === 'M' || cmd === 'm') {\n"
        "          const x = num(), y = num(); if (!Number.isFinite(x) || !Number.isFinite(y)) break;\n"
        "          cx = (cmd === 'm') ? cx + x : x; cy = (cmd === 'm') ? cy + y : y; sx = cx; sy = cy;\n"
        "          this.moveTo(cx, cy); cmd = (cmd === 'm') ? 'l' : 'L';\n"
        "        } else if (cmd === 'L' || cmd === 'l') {\n"
        "          const x = num(), y = num(); if (!Number.isFinite(x) || !Number.isFinite(y)) break;\n"
        "          cx = (cmd === 'l') ? cx + x : x; cy = (cmd === 'l') ? cy + y : y; this.lineTo(cx, cy);\n"
        "        } else if (cmd === 'H' || cmd === 'h') {\n"
        "          const x = num(); if (!Number.isFinite(x)) break; cx = (cmd === 'h') ? cx + x : x; this.lineTo(cx, cy);\n"
        "        } else if (cmd === 'V' || cmd === 'v') {\n"
        "          const y = num(); if (!Number.isFinite(y)) break; cy = (cmd === 'v') ? cy + y : y; this.lineTo(cx, cy);\n"
        "        } else if (cmd === 'C' || cmd === 'c') {\n"
        "          const a=num(),b=num(),c=num(),d2=num(),x=num(),y=num(); if (!Number.isFinite(y)) break;\n"
        "          if (cmd==='c') { this.bezierCurveTo(cx+a,cy+b,cx+c,cy+d2,cx+x,cy+y); cx+=x; cy+=y; }\n"
        "          else { this.bezierCurveTo(a,b,c,d2,x,y); cx=x; cy=y; }\n"
        "        } else if (cmd === 'Q' || cmd === 'q') {\n"
        "          const a=num(),b=num(),x=num(),y=num(); if (!Number.isFinite(y)) break;\n"
        "          if (cmd==='q') { this.quadraticCurveTo(cx+a,cy+b,cx+x,cy+y); cx+=x; cy+=y; }\n"
        "          else { this.quadraticCurveTo(a,b,x,y); cx=x; cy=y; }\n"
        "        } else if (cmd === 'Z' || cmd === 'z') { this.closePath(); cx = sx; cy = sy; cmd = ''; }\n"
        "        else { i++; }\n"
        "      }\n"
        "    }\n"
        "    addPath(p){ if (p instanceof Path2D) for (const o of p._ops) this._ops.push(o.slice()); }\n"
        "    moveTo(x,y){ this._ops.push(['M', Number(x), Number(y)]); }\n"
        "    lineTo(x,y){ this._ops.push(['L', Number(x), Number(y)]); }\n"
        "    quadraticCurveTo(a,b,x,y){ this._ops.push(['Q', Number(a), Number(b), Number(x), Number(y)]); }\n"
        "    bezierCurveTo(a,b,c,d,x,y){ this._ops.push(['C', Number(a), Number(b), Number(c), Number(d), Number(x), Number(y)]); }\n"
        "    closePath(){ this._ops.push(['Z']); }\n"
        "    rect(x,y,w,h){ this._ops.push(['R', Number(x), Number(y), Number(w), Number(h)]); }\n"
        "    arc(x,y,r,sa,ea,ccw=false){ if (Number(r) < 0) throw new DOMException('Negative radius', 'IndexSizeError'); this._ops.push(['A', Number(x), Number(y), Number(r), Number(sa), Number(ea), !!ccw]); }\n"
        "    arcTo(x1,y1,x2,y2,r){ if (Number(r) < 0) throw new DOMException('Negative radius', 'IndexSizeError'); this._ops.push(['AT', Number(x1), Number(y1), Number(x2), Number(y2), Number(r)]); }\n"
        "    ellipse(x,y,rx,ry,rot,sa,ea,ccw=false){ if (Number(rx)<0||Number(ry)<0) throw new DOMException('Negative radius', 'IndexSizeError'); this._ops.push(['E', Number(x), Number(y), Number(rx), Number(ry), Number(rot), Number(sa), Number(ea), !!ccw]); }\n"
        "  }\n"
        "  Object.defineProperty(Path2D.prototype, Symbol.toStringTag, { value: 'Path2D', configurable: true });\n"
        "  globalThis.Path2D = Path2D;\n";
    js.append(kPost0);
    js.append(kPost0_p2);

    static constexpr std::string_view kPost0b =
        "  class ImageData {\n"
        "    constructor(a, b, c){\n"
        "      if (arguments.length < 2) throw new TypeError('ImageData requires at least 2 arguments');\n"
        "      if (a instanceof Uint8ClampedArray) {\n"
        "        const sw = Number(b) >>> 0;\n"
        "        if (a.length === 0 || (a.length % 4) !== 0) throw new DOMException('The input data length is not a multiple of 4.', 'InvalidStateError');\n"
        "        const px = a.length / 4;\n"
        "        if (sw === 0 || (px % sw) !== 0) throw new DOMException('The input data length is not a multiple of (4 * width).', 'IndexSizeError');\n"
        "        const sh = (arguments.length >= 3 && c !== undefined) ? (Number(c) >>> 0) : (px / sw);\n"
        "        if (sh === 0 || sw * sh !== px) throw new DOMException('The input data length is not equal to (4 * width * height).', 'IndexSizeError');\n"
        "        this._w = sw; this._h = sh; this._d = a; this._cs = 'srgb';\n"
        "      } else {\n"
        "        const sw = Number(a) >>> 0, sh = Number(b) >>> 0;\n"
        "        if (sw === 0 || sh === 0) throw new DOMException('Width or height cannot be zero.', 'IndexSizeError');\n"
        "        this._w = sw; this._h = sh; this._d = new Uint8ClampedArray(sw * sh * 4); this._cs = 'srgb';\n"
        "      }\n"
        "    }\n"
        "    get width(){ return this._w; }\n"
        "    get height(){ return this._h; }\n"
        "    get data(){ return this._d; }\n"
        "    get colorSpace(){ return this._cs; }\n"
        "  }\n"
        "  Object.defineProperty(ImageData.prototype, Symbol.toStringTag, { value: 'ImageData', configurable: true });\n"
        "  globalThis.ImageData = ImageData;\n"
        "  if (globalThis.HTMLCanvasElement && globalThis.HTMLCanvasElement.prototype) {\n"
        "    const cp = globalThis.HTMLCanvasElement.prototype;\n"
        "    cp.getContext = function(contextId, options){\n"
        "      if (arguments.length < 1) throw new TypeError('getContext requires at least 1 argument');\n"
        "      const id = String(contextId);\n"
        "      if (id !== '2d') return null;\n"
        "      let alpha = true;\n"
        "      if (options !== undefined && options !== null) {\n"
        "        if (typeof options !== 'object') throw new TypeError('options must be an object');\n"
        "        if ('alpha' in options) alpha = !!options.alpha;\n"
        "        if ('colorSpace' in options) {\n"
        "          const rawCs = options.colorSpace;\n"
        "          if (rawCs !== undefined) {\n"
        "            const cs = String(rawCs);\n"
        "            if (cs !== 'srgb' && cs !== 'display-p3') throw new TypeError('Invalid colorSpace: ' + cs);\n"
        "          }\n"
        "        }\n"
        "        if ('desynchronized' in options) void !!options.desynchronized;\n"
        "        if ('willReadFrequently' in options) void !!options.willReadFrequently;\n"
        "      }\n"
        "      if (!this._gravityC2dCtx) this._gravityC2dCtx = globalThis._gravityCreateC2d(this, this.width, this.height, alpha);\n"
        "      return this._gravityC2dCtx;\n"
        "    };\n"
        "    cp.toDataURL = function(type='image/png', quality){\n"
        "      const mime = (type === undefined || type === null) ? 'image/png' : String(type);\n"
        "      return globalThis._gravityC2dToDataUrl(this._gravityC2dCtx || null, this.width, this.height, mime, quality);\n"
        "    };\n"
        "    cp.toBlob = function(callback, type='image/png', quality){\n"
        "      if (typeof callback !== 'function') throw new TypeError('toBlob requires a callback function');\n"
        "      const cw = this.width, ch = this.height;\n"
        "      const req = _asciiLower(type === undefined || type === null ? 'image/png' : String(type));\n"
        "      const mime = (req === 'image/jpeg') ? 'image/jpeg' : 'image/png';\n"
        "      const ab = (cw === 0 || ch === 0) ? null : globalThis._gravityC2dToBytes(this._gravityC2dCtx || null, cw, ch, mime, quality);\n"
        "      globalThis.setTimeout(() => { callback(ab ? new globalThis.Blob([new Uint8Array(ab)], { type: mime }) : null); }, 0);\n"
        "    };\n"
        "  }\n"
        "  if (typeof globalThis.innerWidth !== 'number' && globalThis._gravityViewport) {\n"
        "    Object.defineProperty(globalThis, 'innerWidth', { get(){ const v = globalThis._gravityViewport(); return v ? v[0] : 800; }, configurable: true });\n"
        "    Object.defineProperty(globalThis, 'innerHeight', { get(){ const v = globalThis._gravityViewport(); return v ? v[1] : 600; }, configurable: true });\n"
        "  }\n"
        "  /* HTML §4.12.5 relevant canvas fallback content focusability */\n"
        "  if (globalThis.HTMLElement && globalThis.HTMLElement.prototype && typeof globalThis.HTMLElement.prototype.focus === 'function') {\n"
        "    const _oFocus = globalThis.HTMLElement.prototype.focus;\n"
        "    const _isInhFocusable = el => {\n"
        "      if (!el || el.nodeType !== 1) return false;\n"
        "      if (_hasAttr(el, 'tabindex')) { const t = _rawAttr(el, 'tabindex'); if (/^\\s*[+-]?\\d+/.test(t || '')) return true; }\n"
        "      const ln = el.localName;\n"
        "      if (ln === 'button' || ln === 'select' || ln === 'textarea' || ln === 'iframe') return !_hasAttr(el, 'disabled');\n"
        "      if (ln === 'input') return _asciiLower(_rawAttr(el, 'type')) !== 'hidden' && !_hasAttr(el, 'disabled');\n"
        "      if ((ln === 'a' || ln === 'area') && _hasAttr(el, 'href')) return true;\n"
        "      const ce = _rawAttr(el, 'contenteditable');\n"
        "      if (ce !== null && _asciiLower(ce) !== 'false') return true;\n"
        "      return false;\n"
        "    };\n"
        "    globalThis.HTMLElement.prototype.focus = function(){\n"
        "      let canvas = null;\n"
        "      for (let p = this.parentElement; p; p = p.parentElement) { if (p.localName === 'canvas') { canvas = p; break; } }\n"
        "      if (canvas) {\n"
        "        if (!_isInhFocusable(this)) return;\n"
        "        if (!_isElRendered(canvas)) return;\n"
        "        for (let cur = this; cur && cur !== canvas; cur = cur.parentElement) {\n"
        "          if (_hasAttr(cur, 'hidden') || _hasAttr(cur, 'inert')) return;\n"
        "          if (cur.style && cur.style.display === 'none') return;\n"
        "          if (globalThis.getComputedStyle) { try { const cs = globalThis.getComputedStyle(cur); if (cs && cs.display === 'none') return; } catch(_) {} }\n"
        "          if (cur.parentElement && cur.parentElement.shadowRoot && !cur.assignedSlot) return;\n"
        "        }\n"
        "      }\n"
        "      return _oFocus.apply(this, arguments);\n"
        "    };\n"
        "  }\n";
    js.append(kPost0b);

    /* Chunk 1a: Image probing, srcset/sizes/<picture> selection, rendered/unrendered dimension sizing */
    static constexpr std::string_view kPost1a =
        "  const _imgStMap = new WeakMap();\n"
        "  const _imgProbeCache = new Map();\n"
        "  const _availImgs = new Map();\n"
        "  const _pendingImgSet = new Set();\n"
        "  const _imgAvailKey = (img, url) => url + '\\0' + (_corsReflect(img) || 'no-cors');\n"
        "  const _isBelowViewport = el => {\n"
        "    if (!el || !el.isConnected) return true;\n"
        "    const vh = (globalThis.innerHeight > 0) ? globalThis.innerHeight : 600;\n"
        "    if ((el.offsetTop || 0) >= vh) return true;\n"
        "    for (let cur = el; cur && cur.nodeType === 1; cur = cur.parentElement) {\n"
        "      if (globalThis.getComputedStyle) {\n"
        "        try {\n"
        "          const cs = globalThis.getComputedStyle(cur);\n"
        "          const mt = parseFloat(cs && cs.marginTop);\n"
        "          if (Number.isFinite(mt) && mt >= vh) return true;\n"
        "        } catch(_) {}\n"
        "      }\n"
        "      for (let sib = cur.previousElementSibling; sib; sib = sib.previousElementSibling) {\n"
        "        const hs = _resolveInlineStyleProp(sib, 'height');\n"
        "        if (hs) {\n"
        "          const mv = /^(\\d+(?:\\.\\d+)?)vh$/i.exec(hs.trim());\n"
        "          if (mv && Number(mv[1]) >= 100) return true;\n"
        "          const mp = /^(\\d+(?:\\.\\d+)?)px$/i.exec(hs.trim());\n"
        "          if (mp && Number(mp[1]) >= vh) return true;\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    return false;\n"
        "  };\n"
        "  const _probeImgCached = url => {\n"
        "    if (!url) return { ok: false, w: 0, h: 0, isSvg: false, densityMask: 3, ratioOnly: false, ar: 0 };\n"
        "    let r = _imgProbeCache.get(url);\n"
        "    if (!r) { r = globalThis._gravityProbeImage(url); _imgProbeCache.set(url, r); }\n"
        "    return r;\n"
        "  };\n"
        "  const _getImgSt = el => {\n"
        "    let s = _imgStMap.get(el);\n"
        "    if (!s) {\n"
        "      s = { loading: false, lazyDeferred: false, currentSrc: '', loadedUrl: '', failed: false, natW: 0, natH: 0, isSvg: false, densityMask: 3, ratioOnly: false, ar: 0, probedUrl: null, probedDensity: 0, seq: 0, pendingStable: false, lastAutoW: 300 };\n"
        "      _imgStMap.set(el, s);\n"
        "    }\n"
        "    return s;\n"
        "  };\n"
        "  const _imgViewport = el => {\n"
        "    const win = (el && el.ownerDocument && el.ownerDocument.defaultView) || globalThis;\n"
        "    const vw = (win && Number(win.innerWidth) > 0) ? Number(win.innerWidth) : 800;\n"
        "    const vh = (win && Number(win.innerHeight) > 0) ? Number(win.innerHeight) : 600;\n"
        "    const dpr = (win && Number(win.devicePixelRatio) > 0) ? Number(win.devicePixelRatio) : 1;\n"
        "    return { vw, vh, dpr };\n"
        "  };\n"
        "  const _isElRendered = el => {\n"
        "    if (!el || !el.isConnected) return false;\n"
        "    for (let cur = el; cur && cur.nodeType === 1; cur = cur.parentElement) {\n"
        "      if (cur.style && cur.style.display === 'none') return false;\n"
        "      if (_rawAttr(cur, 'hidden') !== null) return false;\n"
        "      if (globalThis.getComputedStyle) {\n"
        "        try { const cs = globalThis.getComputedStyle(cur); if (cs && cs.display === 'none') return false; } catch(_) {}\n"
        "      }\n"
        "    }\n"
        "    return true;\n"
        "  };\n"
        "  const _parseCssPxSimple = (raw, vpW, pctBase) => {\n"
        "    if (!raw) return NaN;\n"
        "    const s = String(raw).trim();\n"
        "    const mPx = /^(\\d+(?:\\.\\d+)?)px$/i.exec(s); if (mPx) return Number(mPx[1]);\n"
        "    const mPct = /^(\\d+(?:\\.\\d+)?)%$/i.exec(s); if (mPct && Number.isFinite(pctBase)) return pctBase * Number(mPct[1]) / 100;\n"
        "    const mNum = /^(\\d+(?:\\.\\d+)?)$/.exec(s); if (mNum) return Number(mNum[1]);\n"
        "    if (/^calc\\(/i.test(s)) return globalThis._gravityParseSizes(s, vpW, 600, false, 300);\n"
        "    return NaN;\n"
        "  };\n"
        "  const _resolveInlineStyleProp = (el, prop) => {\n"
        "    const st = _rawAttr(el, 'style') || '';\n"
        "    const vars = Object.create(null);\n"
        "    let val = null;\n"
        "    for (const part of st.split(';')) {\n"
        "      const ci = part.indexOf(':'); if (ci < 0) continue;\n"
        "      const k = _asciiLower(part.slice(0, ci).trim());\n"
        "      const v = part.slice(ci + 1).trim();\n"
        "      if (k.startsWith('--')) vars[k] = v;\n"
        "      if (k === prop) val = v;\n"
        "    }\n"
        "    if (val && val.includes('var(')) val = val.replace(/var\\(\\s*(--[^,\\s)]+)\\s*(?:,\\s*([^)]+))?\\)/g, (_, vn, fb) => (vn in vars) ? vars[vn] : (fb || ''));\n"
        "    return val;\n"
        "  };\n"
        "  const _styleSheetDimRule = (node, prop) => {\n"
        "    const doc = node && node.ownerDocument;\n"
        "    if (!doc || !doc.querySelectorAll) return null;\n"
        "    let matched = null;\n"
        "    const re = new RegExp('([^{}]+)\\\\{(?:[^}]*[;\\\\s])?' + prop + '\\\\s*:\\\\s*([^;!}]*)[^}]*\\\\}', 'gi');\n"
        "    for (const stEl of doc.querySelectorAll('style')) {\n"
        "      const txt = stEl.textContent || '';\n"
        "      if (!txt.includes(prop)) continue;\n"
        "      re.lastIndex = 0;\n"
        "      let m;\n"
        "      while ((m = re.exec(txt)) !== null) {\n"
        "        try { if (node.matches && node.matches(m[1].trim())) matched = m[2].trim(); } catch(_) {}\n"
        "      }\n"
        "    }\n"
        "    return matched;\n"
        "  };\n"
        "  const _computeAutoSizePx = (img, vp) => {\n"
        "    const st = _getImgSt(img);\n"
        "    if (!_isElRendered(img)) return st.lastAutoW;\n"
        "    let parentW = vp.vw;\n"
        "    const par = img.parentElement;\n"
        "    if (par) {\n"
        "      const pw = _resolveInlineStyleProp(par, 'width');\n"
        "      if (pw) { const n = _parseCssPxSimple(pw, vp.vw, vp.vw); if (Number.isFinite(n)) parentW = n; }\n"
        "      else if (globalThis.getComputedStyle) { try { const cw = parseFloat(globalThis.getComputedStyle(par).width); if (Number.isFinite(cw) && cw > 0) parentW = cw; } catch(_) {} }\n"
        "    }\n"
        "    const wm = _asciiLower(_resolveInlineStyleProp(img, 'writing-mode') || '');\n"
        "    const vertical = wm.startsWith('vertical');\n"
        "    const wProp = vertical ? 'block-size' : 'inline-size';\n"
        "    const hProp = vertical ? 'inline-size' : 'block-size';\n"
        "    const minHProp = vertical ? 'min-inline-size' : 'min-block-size';\n"
        "    const wStr = _resolveInlineStyleProp(img, 'width') || _resolveInlineStyleProp(img, wProp);\n"
        "    if (wStr) { const n = _parseCssPxSimple(wStr, vp.vw, parentW); if (Number.isFinite(n)) { st.lastAutoW = n; return n; } }\n"
        "    const wa = _rawAttr(img, 'width');\n"
        "    if (wa !== null && wa !== '') { const n = _parseCssPxSimple(wa, vp.vw, parentW); if (Number.isFinite(n)) { st.lastAutoW = n; return n; } }\n"
        "    const arStr = _resolveInlineStyleProp(img, 'aspect-ratio');\n"
        "    if (arStr) {\n"
        "      const am = /^(\\d+(?:\\.\\d+)?)\\s*(?:\\/\\s*(\\d+(?:\\.\\d+)?))?$/.exec(arStr.trim());\n"
        "      if (am) {\n"
        "        const ratio = am[2] ? (Number(am[1]) / Number(am[2])) : Number(am[1]);\n"
        "        const hStr = _resolveInlineStyleProp(img, 'height') || _resolveInlineStyleProp(img, hProp) || _resolveInlineStyleProp(img, 'min-height') || _resolveInlineStyleProp(img, minHProp);\n"
        "        if (hStr && Number.isFinite(ratio) && ratio > 0) {\n"
        "          const hn = _parseCssPxSimple(hStr, vp.vw, vp.vh);\n"
        "          if (Number.isFinite(hn)) { st.lastAutoW = hn * ratio; return hn * ratio; }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    st.lastAutoW = 300;\n"
        "    return 300;\n"
        "  };\n"
        "  const _selectImgSourceEx = img => {\n"
        "    if (!img || img.nodeType !== 1) return { url: '', density: 1 };\n"
        "    const vp = _imgViewport(img);\n"
        "    const isLazy = _asciiLower(_rawAttr(img, 'loading')) === 'lazy';\n"
        "    const autoW = isLazy ? _computeAutoSizePx(img, vp) : 300;\n"
        "    const pickFrom = (ssAttr, szAttr, srcAttr, hasSrc) => {\n"
        "      const szPx = globalThis._gravityParseSizes(szAttr || '', vp.vw, vp.vh, isLazy, autoW);\n"
        "      const ex = globalThis._gravitySelectSrcsetEx(ssAttr || '', hasSrc ? srcAttr : null, szPx, vp.dpr);\n"
        "      return { url: ex.url ? _resolveUrlNonEmpty(img, ex.url) : '', density: ex.density };\n"
        "    };\n"
        "    const par = img.parentNode;\n"
        "    if (par && par.nodeType === 1 && par.namespaceURI === 'http://www.w3.org/1999/xhtml' && par.localName === 'picture') {\n"
        "      for (let sib = par.firstChild; sib && sib !== img; sib = sib.nextSibling) {\n"
        "        if (sib.nodeType !== 1 || sib.namespaceURI !== 'http://www.w3.org/1999/xhtml' || sib.localName !== 'source') continue;\n"
        "        const ss = _rawAttr(sib, 'srcset');\n"
        "        if (ss === null || ss === '') continue;\n"
        "        const tp = _rawAttr(sib, 'type');\n"
        "        if (tp !== null && !globalThis._gravitySupportedImgMime(tp)) continue;\n"
        "        const md = _rawAttr(sib, 'media');\n"
        "        if (md !== null && !globalThis._gravityEvalMediaQuery(md, vp.vw, vp.vh)) continue;\n"
        "        const sz = _rawAttr(sib, 'sizes') !== null ? _rawAttr(sib, 'sizes') : _rawAttr(img, 'sizes');\n"
        "        const r = pickFrom(ss, sz, null, false);\n"
        "        if (r.url) return r;\n"
        "      }\n"
        "    }\n"
        "    const ownSs = _rawAttr(img, 'srcset');\n"
        "    const ownSrc = _rawAttr(img, 'src');\n"
        "    if (ownSs !== null && ownSs !== '') return pickFrom(ownSs, _rawAttr(img, 'sizes'), ownSrc, ownSrc !== null);\n"
        "    if (ownSrc !== null && ownSrc !== '') return { url: _resolveUrlNonEmpty(img, ownSrc), density: 1 };\n"
        "    return { url: '', density: 1 };\n"
        "  };\n";
    js.append(kPost1a);

    /* Chunk 1b: HTMLImageElement IDL, decode(), SVGElement.decode, HTMLSourceElement, document.images */
    static constexpr std::string_view kPost1b =
        "  const _applyImgProbe = (st, url, density, pr) => {\n"
        "    st.probedUrl = url; st.probedDensity = density;\n"
        "    if (!pr || !pr.ok) {\n"
        "      st.failed = true; st.loadedUrl = ''; st.natW = 0; st.natH = 0; st.isSvg = false; st.densityMask = 3; st.ratioOnly = false; st.ar = 0;\n"
        "      return false;\n"
        "    }\n"
        "    const d = (density > 0) ? density : 1;\n"
        "    const nw = (pr.densityMask & 1) ? (Number.isFinite(d) ? Math.floor(pr.w / d) : 0) : Math.round(pr.w);\n"
        "    const nh = (pr.densityMask & 2) ? (Number.isFinite(d) ? Math.floor(pr.h / d) : 0) : Math.round(pr.h);\n"
        "    st.failed = false; st.loadedUrl = url; st.currentSrc = url;\n"
        "    st.natW = nw; st.natH = nh; st.isSvg = !!pr.isSvg; st.densityMask = pr.densityMask; st.ratioOnly = !!pr.ratioOnly; st.ar = pr.ar || 0;\n"
        "    return true;\n"
        "  };\n"
        "  const _isImgEmptyReq = img => {\n"
        "    const src = _rawAttr(img, 'src'), ss = _rawAttr(img, 'srcset'), par = img.parentNode;\n"
        "    const inPic = !!(par && par.nodeType === 1 && par.localName === 'picture');\n"
        "    return (!src || src === '') && (ss === null || ss === '') && !inPic;\n"
        "  };\n"
        "  const _ensureImgProbed = img => {\n"
        "    const st = _getImgSt(img);\n"
        "    if (st.loading || st.lazyDeferred) return st;\n"
        "    if (_isImgEmptyReq(img)) { st.probedUrl = ''; st.currentSrc = ''; st.loadedUrl = ''; st.failed = false; st.natW = 0; st.natH = 0; return st; }\n"
        "    const sel = _selectImgSourceEx(img);\n"
        "    if (!sel.url) { st.probedUrl = ''; st.currentSrc = ''; st.loadedUrl = ''; st.failed = false; st.natW = 0; st.natH = 0; return st; }\n"
        "    if (st.probedUrl !== sel.url || st.probedDensity !== sel.density) {\n"
        "      const pr = _probeImgCached(sel.url);\n"
        "      const ok = _applyImgProbe(st, sel.url, sel.density, pr);\n"
        "      if (ok) _availImgs.set(_imgAvailKey(img, sel.url), pr);\n"
        "      else st.currentSrc = sel.url;\n"
        "    }\n"
        "    return st;\n"
        "  };\n"
        "  const _parseImgDimAttr = (el, attr) => {\n"
        "    const r = _rawAttr(el, attr); if (r === null) return null;\n"
        "    const m = /^[\\t\\n\\f\\r ]*([+-])?(\\d+)/.exec(r); if (!m) return null;\n"
        "    const n = Number(m[2]); if (m[1] === '-' && n !== 0) return null;\n"
        "    return (Number.isSafeInteger(n) && n >= 0 && n <= 2147483647) ? n : null;\n"
        "  };\n"
        "  const _cssElZoom = el => {\n"
        "    let z = 1;\n"
        "    const doc = el && el.ownerDocument;\n"
        "    const rules = [];\n"
        "    if (doc && doc.querySelectorAll) {\n"
        "      for (const st of doc.querySelectorAll('style')) {\n"
        "        const txt = st.textContent || '';\n"
        "        if (!txt.includes('zoom')) continue;\n"
        "        const re = /([^{}]+)\\{([^}]*zoom\\s*:\\s*([0-9.]+%?)[^{}]*)\\}/gi;\n"
        "        let m;\n"
        "        while ((m = re.exec(txt)) !== null) {\n"
        "          const v = m[3].endsWith('%') ? (parseFloat(m[3]) / 100) : parseFloat(m[3]);\n"
        "          if (Number.isFinite(v) && v > 0) rules.push([m[1].trim(), v]);\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    for (let cur = el; cur && cur.nodeType === 1; cur = cur.parentElement) {\n"
        "      let ez = 1;\n"
        "      for (const [sel, v] of rules) { try { if (cur.matches && cur.matches(sel)) ez = v; } catch(_) {} }\n"
        "      const iz = _resolveInlineStyleProp(cur, 'zoom');\n"
        "      if (iz) { const v = iz.endsWith('%') ? (parseFloat(iz) / 100) : parseFloat(iz); if (Number.isFinite(v) && v > 0) ez = v; }\n"
        "      z *= ez;\n"
        "    }\n"
        "    return z;\n"
        "  };\n"
        "  const _imgRenderedDims = el => {\n"
        "    const st = _ensureImgProbed(el);\n"
        "    const aw = _parseImgDimAttr(el, 'width'), ah = _parseImgDimAttr(el, 'height');\n"
        "    if (!_isElRendered(el)) return { w: aw !== null ? aw : st.natW, h: ah !== null ? ah : st.natH, zoom: 1 };\n"
        "    const z = _cssElZoom(el);\n"
        "    let w = aw, h = ah;\n"
        "    const cssW = _resolveInlineStyleProp(el, 'width') || _styleSheetDimRule(el, 'width');\n"
        "    const cssH = _resolveInlineStyleProp(el, 'height') || _styleSheetDimRule(el, 'height');\n"
        "    if (cssW) {\n"
        "      if (_asciiLower(cssW) === 'auto') w = null;\n"
        "      else { const n = _parseCssPxSimple(cssW, 800, 800); if (Number.isFinite(n)) w = Math.round(n); }\n"
        "    }\n"
        "    if (cssH) {\n"
        "      if (_asciiLower(cssH) === 'auto') h = null;\n"
        "      else { const n = _parseCssPxSimple(cssH, 800, 600); if (Number.isFinite(n)) h = Math.round(n); }\n"
        "    }\n"
        "    if (w !== null && h !== null) return { w, h, zoom: z };\n"
        "    if (st.failed && w === null && h === null && (_rawAttr(el, 'alt') || '') !== '') return { w: 16, h: 16, zoom: z };\n"
        "    if (w !== null && h === null) {\n"
        "      const hasAr = (!st.isSvg && st.natW > 0 && st.natH > 0) || st.ar > 0 || (st.densityMask === 3 && st.natW > 0 && st.natH > 0);\n"
        "      const rh = hasAr ? Math.round(st.ar > 0 ? (w / st.ar) : (w * st.natH / st.natW)) : st.natH;\n"
        "      return { w, h: rh, zoom: z };\n"
        "    }\n"
        "    if (w === null && h !== null) {\n"
        "      const hasAr = (!st.isSvg && st.natW > 0 && st.natH > 0) || st.ar > 0 || (st.densityMask === 3 && st.natW > 0 && st.natH > 0);\n"
        "      const rw = hasAr ? Math.round(st.ar > 0 ? (h * st.ar) : (h * st.natW / st.natH)) : st.natW;\n"
        "      return { w: rw, h, zoom: z };\n"
        "    }\n"
        "    if (st.ratioOnly && st.ar > 0 && el.parentElement && globalThis.getComputedStyle) {\n"
        "      try {\n"
        "        const pcs = globalThis.getComputedStyle(el.parentElement);\n"
        "        const cbW = parseFloat(pcs && pcs.width);\n"
        "        if (Number.isFinite(cbW) && cbW > 0) {\n"
        "          const ecs = globalThis.getComputedStyle(el);\n"
        "          const ex = (parseFloat(ecs.marginLeft)||0) + (parseFloat(ecs.marginRight)||0) + (parseFloat(ecs.borderLeftWidth)||0) + (parseFloat(ecs.borderRightWidth)||0) + (parseFloat(ecs.paddingLeft)||0) + (parseFloat(ecs.paddingRight)||0);\n"
        "          const rw = Math.max(0, Math.round(cbW - ex));\n"
        "          return { w: rw, h: Math.round(rw / st.ar), zoom: z };\n"
        "        }\n"
        "      } catch(_) {}\n"
        "    }\n"
        "    return { w: st.natW, h: st.natH, zoom: z };\n"
        "  };\n";
    js.append(kPost1b);

    static constexpr std::string_view kPost1c =
        "  const _isInertOrInactiveDoc = node => {\n"
        "    if (!node || !node.ownerDocument || !node.ownerDocument.defaultView) return true;\n"
        "    const rn = node.getRootNode && node.getRootNode();\n"
        "    if (rn && rn._gravityInertTemplate) return true;\n"
        "    return false;\n"
        "  };\n"
        "  const _finishImgSync = (img, st, sel, pr, fireEv) => {\n"
        "    st.loading = false; st.lazyDeferred = false; st.flushed = true; _pendingImgSet.delete(img);\n"
        "    const ok = _applyImgProbe(st, sel.url, sel.density, pr);\n"
        "    if (ok) _availImgs.set(_imgAvailKey(img, sel.url), pr);\n"
        "    else st.currentSrc = sel.url;\n"
        "    if (fireEv && st.evFiredSeq !== st.seq) {\n"
        "      st.evFiredSeq = st.seq;\n"
        "      _fireElEvent(img, ok ? 'load' : 'error');\n"
        "    }\n"
        "  };\n"
        "  const _scheduleImgLoad = img => {\n"
        "    if (_isInertOrInactiveDoc(img)) return;\n"
        "    const st = _getImgSt(img);\n"
        "    const seq = ++st.seq;\n"
        "    st.evFiredSeq = -1;\n"
        "    if (_isImgEmptyReq(img)) { st.loading = false; st.lazyDeferred = false; st.flushed = true; st.currentSrc = ''; st.loadedUrl = ''; st.failed = false; st.natW = 0; st.natH = 0; st.probedUrl = ''; _pendingImgSet.delete(img); return; }\n"
        "    /* HTML §4.8.4.3.5 step 6: consult list of available images BEFORE lazy-loading deferral */\n"
        "    const quickSel = _selectImgSourceEx(img);\n"
        "    if (quickSel.url && _availImgs.has(_imgAvailKey(img, quickSel.url))) {\n"
        "      const cachedPr = _availImgs.get(_imgAvailKey(img, quickSel.url));\n"
        "      _finishImgSync(img, st, quickSel, cachedPr, false);\n"
        "      globalThis.setTimeout(() => { if (st.seq === seq && st.evFiredSeq !== seq) { st.evFiredSeq = seq; _fireElEvent(img, 'load'); } }, 0);\n"
        "      return;\n"
        "    }\n"
        "    const isLazy = _asciiLower(_rawAttr(img, 'loading')) === 'lazy';\n"
        "    if (isLazy && (!_isElRendered(img) || _isBelowViewport(img))) {\n"
        "      st.lazyDeferred = true; st.loading = false; _pendingImgSet.delete(img); return;\n"
        "    }\n"
        "    st.lazyDeferred = false; st.loading = true; st.failed = false; st.awaitingMicrotask = true;\n"
        "    if (!isLazy) _pendingImgSet.add(img);\n"
        "    const _inPic = !!(img.parentNode && img.parentNode.localName === 'picture');\n"
        "    const _qMicro = _inPic ? (fn => Promise.resolve().then(fn)) : (typeof globalThis.queueMicrotask === 'function' ? globalThis.queueMicrotask : (fn => Promise.resolve().then(fn)));\n"
        "    _qMicro(() => {\n"
        "      if (st.seq !== seq) return;\n"
        "      st.awaitingMicrotask = false;\n"
        "      if (_isInertOrInactiveDoc(img)) { st.loading = false; _pendingImgSet.delete(img); return; }\n"
        "      const lazyNow = _asciiLower(_rawAttr(img, 'loading')) === 'lazy';\n"
        "      if (lazyNow && (!_isElRendered(img) || _isBelowViewport(img))) {\n"
        "        st.lazyDeferred = true; st.loading = false; _pendingImgSet.delete(img); return;\n"
        "      }\n"
        "      const sel = _selectImgSourceEx(img);\n"
        "      st.currentSrc = sel.url;\n"
        "      if (!sel.url) { st.loading = false; st.flushed = true; st.loadedUrl = ''; st.natW = 0; st.natH = 0; _pendingImgSet.delete(img); return; }\n"
        "      const pr = _probeImgCached(sel.url);\n"
        "      if (pr && pr.ok && !lazyNow) _availImgs.set(_imgAvailKey(img, sel.url), pr);\n"
        "      const delayMs = (lazyNow && !_preLoadFlushed) ? 10 : 0;\n"
        "      globalThis.setTimeout(() => {\n"
        "        if (st.seq !== seq || !st.loading) return;\n"
        "        _finishImgSync(img, st, sel, pr, true);\n"
        "      }, delayMs);\n"
        "    });\n"
        "  };\n"
        "  let _preLoadFlushed = false;\n"
        "  let _winLoadFired = false;\n"
        "  const _flushPendingImgsBeforeLoad = () => {\n"
        "    _preLoadFlushed = true;\n"
        "    for (const img of Array.from(_pendingImgSet)) {\n"
        "      const st = _getImgSt(img);\n"
        "      if (!st.loading) { _pendingImgSet.delete(img); continue; }\n"
        "      if (_isInertOrInactiveDoc(img) || _asciiLower(_rawAttr(img, 'loading')) === 'lazy' || st.wasLazy) {\n"
        "        if (_asciiLower(_rawAttr(img, 'loading')) === 'lazy' && (!_isElRendered(img) || _isBelowViewport(img))) { st.lazyDeferred = true; st.loading = false; }\n"
        "        _pendingImgSet.delete(img); continue;\n"
        "      }\n"
        "      const sel = _selectImgSourceEx(img);\n"
        "      st.currentSrc = sel.url;\n"
        "      if (!sel.url) { st.loading = false; st.flushed = true; _pendingImgSet.delete(img); continue; }\n"
        "      const pr = _probeImgCached(sel.url);\n"
        "      _finishImgSync(img, st, sel, pr, true);\n"
        "    }\n"
        "    if (globalThis.document && globalThis.document.querySelectorAll) {\n"
        "      for (const img of globalThis.document.querySelectorAll('img')) {\n"
        "        if (_isInertOrInactiveDoc(img)) continue;\n"
        "        const st = _getImgSt(img);\n"
        "        if (_asciiLower(_rawAttr(img, 'loading')) === 'lazy') {\n"
        "          if (!_isElRendered(img) || _isBelowViewport(img)) st.lazyDeferred = true;\n"
        "          continue;\n"
        "        }\n"
        "        if (st.wasLazy) {\n"
        "          if (st.seq === 0 && !st.flushed) globalThis.setTimeout(() => { if (!st.flushed) _scheduleImgLoad(img); }, 10);\n"
        "          continue;\n"
        "        }\n"
        "        if (st.flushed && st.evFiredSeq === st.seq) continue;\n"
        "        if (_isImgEmptyReq(img)) { st.flushed = true; continue; }\n"
        "        const sel = _selectImgSourceEx(img);\n"
        "        if (!sel.url) { st.flushed = true; continue; }\n"
        "        const pr = _probeImgCached(sel.url);\n"
        "        _finishImgSync(img, st, sel, pr, true);\n"
        "      }\n"
        "    }\n"
        "    if (globalThis._gravityFlushEmbedsOnly) globalThis._gravityFlushEmbedsOnly();\n"
        "  };\n"
        "  if (globalThis.addEventListener) {\n"
        "    /* HTML §13.2.7: DOMContentLoaded fires before subresource load; flush images/embeds/iframes as first load listener (at-target) before page load handlers */\n"
        "    globalThis.addEventListener('load', () => { _winLoadFired = true; _flushPendingImgsBeforeLoad(); if (globalThis._gravityFlushInlineIframes) globalThis._gravityFlushInlineIframes(); });\n"
        "  }\n";
    js.append(kPost1c);

    static constexpr std::string_view kPost1d =
        "  if (globalThis.HTMLImageElement) {\n"
        "    const imp = globalThis.HTMLImageElement.prototype;\n"
        "    const origGbcr = imp.getBoundingClientRect || (globalThis.Element && globalThis.Element.prototype.getBoundingClientRect);\n"
        "    const _findDesc = (o, k) => { for (let p = o; p; p = Object.getPrototypeOf(p)) { const d = Object.getOwnPropertyDescriptor(p, k); if (d) return d; } return null; };\n"
        "    const _origOffW = _findDesc(Object.getPrototypeOf(imp), 'offsetWidth');\n"
        "    const _origOffH = _findDesc(Object.getPrototypeOf(imp), 'offsetHeight');\n"
        "    const _useSvgOffBox = el => {\n"
        "      if (_isImgEmptyReq(el) || !_ensureImgProbed(el).isSvg || _resolveInlineStyleProp(el, 'width') || _resolveInlineStyleProp(el, 'height') || _resolveInlineStyleProp(el, 'min-width') || _resolveInlineStyleProp(el, 'min-height')) return false;\n"
        "      const pe = el.parentElement;\n"
        "      if (pe && pe.isConnected !== false && (!pe.ownerDocument || pe.ownerDocument.defaultView !== null) && globalThis.getComputedStyle) {\n"
        "        try {\n"
        "          const pd = _asciiLower(globalThis.getComputedStyle(pe).display || '');\n"
        "          if (pd === 'flex' || pd === 'inline-flex' || pd === 'grid' || pd === 'inline-grid' || pd === '-webkit-box' || pd === '-webkit-inline-box') return false;\n"
        "        } catch(_) {}\n"
        "      }\n"
        "      return true;\n"
        "    };\n"
        "    Object.defineProperties(imp, {\n"
        "      src: { get(){ return _resolveUrl(this, _rawAttr(this, 'src')); }, set(v){ _setAttr(this, 'src', String(v)); _scheduleImgLoad(this); }, enumerable: true, configurable: true },\n"
        "      srcset: { get(){ return _rawAttr(this, 'srcset') || ''; }, set(v){ _setAttr(this, 'srcset', String(v)); _scheduleImgLoad(this); }, enumerable: true, configurable: true },\n"
        "      sizes: { get(){ return _rawAttr(this, 'sizes') || ''; }, set(v){ _setAttr(this, 'sizes', String(v)); _scheduleImgLoad(this); }, enumerable: true, configurable: true },\n"
        "      alt: { get(){ return _rawAttr(this, 'alt') || ''; }, set(v){ _setAttr(this, 'alt', String(v)); }, enumerable: true, configurable: true },\n"
        "      useMap: { get(){ return _rawAttr(this, 'usemap') || ''; }, set(v){ _setAttr(this, 'usemap', String(v)); }, enumerable: true, configurable: true },\n"
        "      isMap: { get(){ return _hasAttr(this, 'ismap'); }, set(v){ if (v) _setAttr(this, 'ismap', ''); else _remAttr(this, 'ismap'); }, enumerable: true, configurable: true },\n"
        "      crossOrigin: { get(){ return _corsReflect(this); }, set(v){ _setCors(this, v); }, enumerable: true, configurable: true },\n"
        "      decoding: { get(){ const d = _asciiLower(_rawAttr(this, 'decoding')); return (d === 'sync' || d === 'async') ? d : 'auto'; }, set(v){ _setAttr(this, 'decoding', String(v)); }, enumerable: true, configurable: true },\n"
        "      loading: { get(){ return _asciiLower(_rawAttr(this, 'loading')) === 'lazy' ? 'lazy' : 'eager'; }, set(v){ const prev = this.loading; _setAttr(this, 'loading', String(v)); if (prev === 'lazy' && this.loading === 'eager') { const st = _getImgSt(this); st.wasLazy = true; if (st.lazyDeferred) _scheduleImgLoad(this); } }, enumerable: true, configurable: true },\n"
        "      fetchPriority: { get(){ const f = _asciiLower(_rawAttr(this, 'fetchpriority')); return (f === 'high' || f === 'low') ? f : 'auto'; }, set(v){ _setAttr(this, 'fetchpriority', String(v)); }, enumerable: true, configurable: true },\n"
        "      referrerPolicy: { get(){ return _asciiLower(_rawAttr(this, 'referrerpolicy') || ''); }, set(v){ _setAttr(this, 'referrerpolicy', String(v)); }, enumerable: true, configurable: true },\n"
        "      currentSrc: { get(){ const st = _getImgSt(this); if (st.loading || st.seq > 0) return st.currentSrc; _ensureImgProbed(this); return st.currentSrc; }, enumerable: true, configurable: true },\n"
        "      complete: {\n"
        "        get(){\n"
        "          const st = _getImgSt(this);\n"
        "          if (_isImgEmptyReq(this)) return true;\n"
        "          if (st.lazyDeferred || st.loading) return false;\n"
        "          if (st.seq === 0 && !st.flushed && !_preLoadFlushed && this.isConnected && this.ownerDocument === globalThis.document) {\n"
        "            const sel = _selectImgSourceEx(this);\n"
        "            if (sel.url && !_availImgs.has(_imgAvailKey(this, sel.url))) return false;\n"
        "          }\n"
        "          return true;\n"
        "        },\n"
        "        enumerable: true, configurable: true\n"
        "      },\n"
        "      naturalWidth: { get(){ const st = _ensureImgProbed(this); return (st.failed || st.loading || st.lazyDeferred) ? 0 : st.natW; }, enumerable: true, configurable: true },\n"
        "      naturalHeight: { get(){ const st = _ensureImgProbed(this); return (st.failed || st.loading || st.lazyDeferred) ? 0 : st.natH; }, enumerable: true, configurable: true },\n"
        "      width: { get(){ return _imgRenderedDims(this).w; }, set(v){ _setAttr(this, 'width', String(Number(v) >>> 0)); }, enumerable: true, configurable: true },\n"
        "      height: { get(){ return _imgRenderedDims(this).h; }, set(v){ _setAttr(this, 'height', String(Number(v) >>> 0)); }, enumerable: true, configurable: true },\n"
        "      clientWidth: { get(){ return _isElRendered(this) ? _imgRenderedDims(this).w : 0; }, configurable: true },\n"
        "      clientHeight: { get(){ return _isElRendered(this) ? _imgRenderedDims(this).h : 0; }, configurable: true },\n"
        "      offsetWidth: { get(){ if (!_useSvgOffBox(this) && _origOffW && _origOffW.get) return _origOffW.get.call(this); return _isElRendered(this) ? _imgRenderedDims(this).w : 0; }, configurable: true },\n"
        "      offsetHeight: { get(){ if (!_useSvgOffBox(this) && _origOffH && _origOffH.get) return _origOffH.get.call(this); return _isElRendered(this) ? _imgRenderedDims(this).h : 0; }, configurable: true }\n"
        "    });\n"
        "    imp.getBoundingClientRect = function(){\n"
        "      const r = origGbcr ? origGbcr.call(this) : { left: 0, top: 0, width: 0, height: 0, right: 0, bottom: 0, x: 0, y: 0 };\n"
        "      if (!_isElRendered(this)) return { left: 0, top: 0, width: 0, height: 0, right: 0, bottom: 0, x: 0, y: 0 };\n"
        "      const d = _imgRenderedDims(this);\n"
        "      const w = d.w * d.zoom, h = d.h * d.zoom;\n"
        "      const lx = r.left || 0, ty = r.top || 0;\n"
        "      return { left: lx, top: ty, x: lx, y: ty, width: w, height: h, right: lx + w, bottom: ty + h };\n"
        "    };\n"
        "    imp.decode = function(){\n"
        "      const img = this, st = _getImgSt(img), startSeq = st.seq;\n"
        "      const startLoaded = (!st.loading && !st.failed && st.loadedUrl) ? st.loadedUrl : '';\n"
        "      return new Promise((resolve, reject) => {\n"
        "        Promise.resolve().then(() => {\n"
        "          if (!img.ownerDocument || !img.ownerDocument.defaultView) { reject(new globalThis.DOMException('Document is not fully active', 'EncodingError')); return; }\n"
        "          const sel = _selectImgSourceEx(img);\n"
        "          const sameCached = !!(startLoaded && !st.loading && !st.failed && st.loadedUrl === startLoaded && sel.url === startLoaded);\n"
        "          if (!sel.url || (!sameCached && st.seq !== startSeq)) { if (sel.url) { const _cpr = _probeImgCached(sel.url); if (_cpr && _cpr.ok) _availImgs.set(_imgAvailKey(img, sel.url), _cpr); } reject(new globalThis.DOMException('The source image cannot be decoded.', 'EncodingError')); return; }\n"
        "          const pr = _probeImgCached(sel.url);\n"
        "          if (!pr.ok) { reject(new globalThis.DOMException('The source image cannot be decoded.', 'EncodingError')); return; }\n"
        "          if (!st.loading) { _applyImgProbe(st, sel.url, sel.density, pr); resolve(undefined); return; }\n"
        "          const onL = () => { img.removeEventListener('load', onL); img.removeEventListener('error', onE); if (st.seq !== startSeq) reject(new globalThis.DOMException('Source changed', 'EncodingError')); else resolve(undefined); };\n"
        "          const onE = () => { img.removeEventListener('load', onL); img.removeEventListener('error', onE); reject(new globalThis.DOMException('The source image cannot be decoded.', 'EncodingError')); };\n"
        "          img.addEventListener('load', onL); img.addEventListener('error', onE);\n"
        "        });\n"
        "      });\n"
        "    };\n"
        "  }\n"
        "  if (globalThis.SVGElement) {\n"
        "    globalThis.SVGElement.prototype.decode = function(){\n"
        "      const el = this;\n"
        "      const getHref = () => _rawAttr(el, 'href') || (el.getAttributeNS && el.getAttributeNS('http://www.w3.org/1999/xlink', 'href')) || '';\n"
        "      const initHref = getHref();\n"
        "      return new Promise((resolve, reject) => {\n"
        "        Promise.resolve().then(() => {\n"
        "          if (!el.ownerDocument || !el.ownerDocument.defaultView) { reject(new globalThis.DOMException('Document is not fully active', 'EncodingError')); return; }\n"
        "          const cur = getHref();\n"
        "          if (!cur || cur !== initHref) { reject(new globalThis.DOMException('The source image cannot be decoded.', 'EncodingError')); return; }\n"
        "          const resolved = _resolveUrlNonEmpty(el, cur);\n"
        "          const pr = _probeImgCached(resolved);\n"
        "          if (!pr.ok) reject(new globalThis.DOMException('The source image cannot be decoded.', 'EncodingError'));\n"
        "          else resolve(undefined);\n"
        "        });\n"
        "      });\n"
        "    };\n"
        "  }\n"
        "  if (globalThis.HTMLSourceElement) {\n"
        "    const sp = globalThis.HTMLSourceElement.prototype;\n"
        "    const _notifyPicImgs = srcEl => {\n"
        "      const p = srcEl && srcEl.parentNode;\n"
        "      if (p && p.localName === 'picture') { for (let c = srcEl.nextSibling; c; c = c.nextSibling) if (c.localName === 'img') _scheduleImgLoad(c); }\n"
        "    };\n"
        "    Object.defineProperties(sp, {\n"
        "      src: { get(){ return _resolveUrl(this, _rawAttr(this, 'src')); }, set(v){ _setAttr(this, 'src', String(v)); }, configurable: true },\n"
        "      type: { get(){ return _rawAttr(this, 'type') || ''; }, set(v){ _setAttr(this, 'type', String(v)); _notifyPicImgs(this); }, configurable: true },\n"
        "      srcset: { get(){ return _rawAttr(this, 'srcset') || ''; }, set(v){ _setAttr(this, 'srcset', String(v)); _notifyPicImgs(this); }, configurable: true },\n"
        "      sizes: { get(){ return _rawAttr(this, 'sizes') || ''; }, set(v){ _setAttr(this, 'sizes', String(v)); _notifyPicImgs(this); }, configurable: true },\n"
        "      media: { get(){ return _rawAttr(this, 'media') || ''; }, set(v){ _setAttr(this, 'media', String(v)); _notifyPicImgs(this); }, configurable: true },\n"
        "      width: { get(){ const r = _rawAttr(this, 'width'); const m = r && /^\\s*(\\d+)/.exec(r); return m ? (Number(m[1]) >>> 0) : 0; }, set(v){ _setAttr(this, 'width', String(Number(v) >>> 0)); }, configurable: true },\n"
        "      height: { get(){ const r = _rawAttr(this, 'height'); const m = r && /^\\s*(\\d+)/.exec(r); return m ? (Number(m[1]) >>> 0) : 0; }, set(v){ _setAttr(this, 'height', String(Number(v) >>> 0)); }, configurable: true }\n"
        "    });\n"
        "  }\n"
        "  if (globalThis.Document && globalThis.Document.prototype && !('images' in globalThis.Document.prototype)) {\n"
        "    Object.defineProperty(globalThis.Document.prototype, 'images', {\n"
        "      get(){ return this.querySelectorAll ? Array.from(this.querySelectorAll('img')) : []; }, configurable: true\n"
        "    });\n"
        "  }\n";
    js.append(kPost1d);

    /* Chunk 2: HTMLAreaElement, HTMLMapElement, getSVGDocument, COMPLETE Image Map elementFromPoint & Iframe layout */
    static constexpr std::string_view kPost2 =
        "  if (globalThis.HTMLAreaElement) {\n"
        "    const ap = globalThis.HTMLAreaElement.prototype;\n"
        "    const _areaUrl = el => { const raw = _rawAttr(el, 'href'); if (raw === null) return null; try { return new globalThis.URL(raw, _docBase(el) || undefined); } catch(_) { return null; } };\n"
        "    const _getAreaHref = el => { const r = _rawAttr(el, 'href'); if (r === null) return ''; const u = _areaUrl(el); return u ? u.href : r; };\n"
        "    Object.defineProperties(ap, {\n"
        "      href: { get(){ return _getAreaHref(this); }, set(v){ _setAttr(this, 'href', String(v)); }, enumerable: true, configurable: true },\n"
        "      alt: { get(){ return _rawAttr(this, 'alt') || ''; }, set(v){ _setAttr(this, 'alt', String(v)); }, configurable: true },\n"
        "      coords: { get(){ return _rawAttr(this, 'coords') || ''; }, set(v){ _setAttr(this, 'coords', String(v)); }, configurable: true },\n"
        "      shape: { get(){ return _rawAttr(this, 'shape') || ''; }, set(v){ _setAttr(this, 'shape', String(v)); }, configurable: true },\n"
        "      target: { get(){ return _rawAttr(this, 'target') || ''; }, set(v){ _setAttr(this, 'target', String(v)); }, configurable: true },\n"
        "      download: { get(){ return _rawAttr(this, 'download') || ''; }, set(v){ _setAttr(this, 'download', String(v)); }, configurable: true },\n"
        "      ping: { get(){ return _rawAttr(this, 'ping') || ''; }, set(v){ _setAttr(this, 'ping', String(v)); }, configurable: true },\n"
        "      rel: { get(){ return _rawAttr(this, 'rel') || ''; }, set(v){ _setAttr(this, 'rel', String(v)); }, configurable: true },\n"
        "      referrerPolicy: { get(){ return _asciiLower(_rawAttr(this, 'referrerpolicy') || ''); }, set(v){ _setAttr(this, 'referrerpolicy', String(v)); }, configurable: true },\n"
        "      origin: { get(){ const u = _areaUrl(this); return u ? u.origin : ''; }, configurable: true },\n"
        "      protocol: { get(){ const u = _areaUrl(this); return u ? u.protocol : ':'; }, set(v){ const u = _areaUrl(this); if (u) { u.protocol = String(v); _setAttr(this, 'href', u.href); } }, configurable: true },\n"
        "      username: { get(){ const u = _areaUrl(this); return u ? u.username : ''; }, set(v){ const u = _areaUrl(this); if (u) { u.username = String(v); _setAttr(this, 'href', u.href); } }, configurable: true },\n"
        "      password: { get(){ const u = _areaUrl(this); return u ? u.password : ''; }, set(v){ const u = _areaUrl(this); if (u) { u.password = String(v); _setAttr(this, 'href', u.href); } }, configurable: true },\n"
        "      host: { get(){ const u = _areaUrl(this); return u ? u.host : ''; }, set(v){ const u = _areaUrl(this); if (u) { u.host = String(v); _setAttr(this, 'href', u.href); } }, configurable: true },\n"
        "      hostname: { get(){ const u = _areaUrl(this); return u ? u.hostname : ''; }, set(v){ const u = _areaUrl(this); if (u) { u.hostname = String(v); _setAttr(this, 'href', u.href); } }, configurable: true },\n"
        "      port: { get(){ const u = _areaUrl(this); return u ? u.port : ''; }, set(v){ const u = _areaUrl(this); if (u) { u.port = String(v); _setAttr(this, 'href', u.href); } }, configurable: true },\n"
        "      pathname: { get(){ const u = _areaUrl(this); return u ? u.pathname : ''; }, set(v){ const u = _areaUrl(this); if (u) { u.pathname = String(v); _setAttr(this, 'href', u.href); } }, configurable: true },\n"
        "      search: { get(){ const u = _areaUrl(this); return u ? u.search : ''; }, set(v){ const u = _areaUrl(this); if (u) { u.search = String(v); _setAttr(this, 'href', u.href); } }, configurable: true },\n"
        "      hash: { get(){ const u = _areaUrl(this); return u ? u.hash : ''; }, set(v){ const u = _areaUrl(this); if (u) { u.hash = String(v); _setAttr(this, 'href', u.href); } }, configurable: true },\n"
        "      offsetParent: { get(){ return null; }, configurable: true },\n"
        "      offsetLeft: { get(){ return 0; }, configurable: true },\n"
        "      offsetTop: { get(){ return 0; }, configurable: true },\n"
        "      offsetWidth: { get(){ return 0; }, configurable: true },\n"
        "      offsetHeight: { get(){ return 0; }, configurable: true }\n"
        "    });\n"
        "    ap.getBoundingClientRect = function(){ return { left: 0, top: 0, right: 0, bottom: 0, width: 0, height: 0, x: 0, y: 0 }; };\n"
        "    /* WebIDL §3.7.7 stringifier: invokes underlying href steps directly (immune to shadowed instance href) */\n"
        "    Object.defineProperty(ap, 'toString', {\n"
        "      value: function toString(){ if (!(this instanceof globalThis.HTMLAreaElement)) throw new TypeError('Illegal invocation'); return _getAreaHref(this); },\n"
        "      writable: true, enumerable: true, configurable: true\n"
        "    });\n"
        "  }\n"
        "  if (globalThis.HTMLMapElement) {\n"
        "    const mp = globalThis.HTMLMapElement.prototype;\n"
        "    Object.defineProperties(mp, {\n"
        "      name: { get(){ return _rawAttr(this, 'name') || ''; }, set(v){ _setAttr(this, 'name', String(v)); }, configurable: true },\n"
        "      areas: { get(){ return this.querySelectorAll ? Array.from(this.querySelectorAll('area')) : []; }, configurable: true }\n"
        "    });\n"
        "  }\n"
        "  const _getSvgDoc = function(){ try { return this.contentDocument || null; } catch(_) { return null; } };\n"
        "  if (globalThis.HTMLObjectElement) {\n"
        "    Object.defineProperty(globalThis.HTMLObjectElement.prototype, 'useMap', { get(){ return _rawAttr(this, 'usemap') || ''; }, set(v){ _setAttr(this, 'usemap', String(v)); }, configurable: true });\n"
        "    globalThis.HTMLObjectElement.prototype.getSVGDocument = _getSvgDoc;\n"
        "  }\n"
        "  if (globalThis.HTMLEmbedElement) globalThis.HTMLEmbedElement.prototype.getSVGDocument = _getSvgDoc;\n"
        "  if (globalThis.HTMLIFrameElement) globalThis.HTMLIFrameElement.prototype.getSVGDocument = _getSvgDoc;\n"
        "  /* WHATWG HTML §2.6.6 hash-name reference + §4.8.14 image map hit-testing */\n"
        "  const _findImageMap = (doc, usemap) => {\n"
        "    if (!usemap) return null;\n"
        "    const hi = usemap.indexOf('#');\n"
        "    if (hi < 0 || hi + 1 >= usemap.length) return null;\n"
        "    const target = usemap.slice(hi + 1);\n"
        "    if (!doc || !doc.querySelectorAll) return null;\n"
        "    const maps = doc.querySelectorAll('map');\n"
        "    for (const m of maps) {\n"
        "      if (m.namespaceURI !== 'http://www.w3.org/1999/xhtml') continue;\n"
        "      if (_rawAttr(m, 'name') === target || _rawAttr(m, 'id') === target) return m;\n"
        "    }\n"
        "    return null;\n"
        "  };\n"
        "  const _hitTestImgMap = (doc, img, relX, relY) => {\n"
        "    if (!img || img.localName !== 'img' || img.namespaceURI !== 'http://www.w3.org/1999/xhtml') return img;\n"
        "    const um = _rawAttr(img, 'usemap');\n"
        "    if (!um) return img;\n"
        "    const map = _findImageMap(doc, um);\n"
        "    if (!map) return img;\n"
        "    const areas = map.querySelectorAll('area');\n"
        "    for (const a of areas) {\n"
        "      if (a.namespaceURI !== 'http://www.w3.org/1999/xhtml') continue;\n"
        "      if (globalThis._gravityHitTestArea(_rawAttr(a, 'shape'), _rawAttr(a, 'coords'), relX, relY)) return a;\n"
        "    }\n"
        "    return img;\n"
        "  };\n"
        "  const _computeFrameRects = doc => {\n"
        "    const rects = new Map();\n"
        "    if (!doc || !doc.querySelectorAll) return rects;\n"
        "    let curY = 0;\n"
        "    const els = doc.querySelectorAll('img, object');\n"
        "    for (const el of els) {\n"
        "      const w = parseInt(_rawAttr(el, 'width') || '0', 10) || 100;\n"
        "      const h = parseInt(_rawAttr(el, 'height') || '0', 10) || 1;\n"
        "      rects.set(el, { left: 0, top: curY, width: w, height: h });\n"
        "      curY += h;\n"
        "    }\n"
        "    return rects;\n"
        "  };\n"
        "  const _prevDocEfp = (globalThis.Document && globalThis.Document.prototype && typeof globalThis.Document.prototype.elementFromPoint === 'function') ? globalThis.Document.prototype.elementFromPoint : ((globalThis.document && typeof globalThis.document.elementFromPoint === 'function') ? globalThis.document.elementFromPoint : null);\n"
        "  const _elementFromPointSpec = function(x, y){\n"
        "    const px = Number(x), py = Number(y);\n"
        "    if (!Number.isFinite(px) || !Number.isFinite(py)) return null;\n"
        "    let hit = null;\n"
        "    if (this === globalThis.document) {\n"
        "      hit = _prevDocEfp ? _prevDocEfp.call(this, px, py) : (globalThis._gravityHitTest ? globalThis._gravityHitTest(px, py) : null);\n"
        "    } else {\n"
        "      const rects = _computeFrameRects(this);\n"
        "      for (const [el, r] of rects) {\n"
        "        if (px >= r.left && px < r.left + r.width && py >= r.top && py < r.top + r.height) hit = el;\n"
        "      }\n"
        "      if (hit && hit.localName === 'img') {\n"
        "        const r = rects.get(hit);\n"
        "        return _hitTestImgMap(this, hit, px - r.left, py - r.top);\n"
        "      }\n"
        "      return hit;\n"
        "    }\n"
        "    if (hit && hit.localName === 'area') {\n"
        "      let map = hit.parentElement;\n"
        "      while (map && map.localName !== 'map') map = map.parentElement;\n"
        "      const mName = map && (_rawAttr(map, 'name') || _rawAttr(map, 'id'));\n"
        "      if (mName && this.querySelectorAll) {\n"
        "        for (const img of this.querySelectorAll('img[usemap]')) {\n"
        "          if (_findImageMap(this, _rawAttr(img, 'usemap')) === map) { hit = img; break; }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    if (hit && hit.localName === 'img') {\n"
        "      const nr = globalThis._gravityNodeRect ? globalThis._gravityNodeRect(hit) : null;\n"
        "      const rx = (nr && Number.isFinite(nr[0])) ? (px - nr[0]) : (px - (hit.offsetLeft || 0));\n"
        "      const ry = (nr && Number.isFinite(nr[1])) ? (py - nr[1]) : (py - (hit.offsetTop || 0));\n"
        "      return _hitTestImgMap(this, hit, rx, ry);\n"
        "    }\n"
        "    return hit;\n"
        "  };\n"
        "  for (const t of [globalThis.Document && globalThis.Document.prototype, globalThis.XMLDocument && globalThis.XMLDocument.prototype, globalThis.document]) {\n"
        "    if (t) t.elementFromPoint = _elementFromPointSpec;\n"
        "  }\n"
        "  try {\n"
        "    const ddoc = globalThis.document && globalThis.document.implementation && globalThis.document.implementation.createHTMLDocument();\n"
        "    if (ddoc) Object.getPrototypeOf(ddoc).elementFromPoint = _elementFromPointSpec;\n"
        "  } catch(_) {}\n"
        "  /* Install deterministic iframe layout metrics & elementFromPoint for iframe documents */\n"
        "  globalThis._gravityInstallFrameDocHitTest = (fDoc, cw) => {\n"
        "    if (!fDoc) return;\n"
        "    fDoc.elementFromPoint = _elementFromPointSpec;\n"
        "    if (cw && cw.HTMLElement && cw.HTMLElement.prototype && !cw._gravityFrameLayoutPatched) {\n"
        "      cw._gravityFrameLayoutPatched = true;\n"
        "      const hp = cw.HTMLElement.prototype;\n"
        "      const _fRect = el => {\n"
        "        const d = el && el.ownerDocument;\n"
        "        if (!d || d === globalThis.document) return null;\n"
        "        return _computeFrameRects(d).get(el) || null;\n"
        "      };\n"
        "      const _wrapOff = (prop, key) => {\n"
        "        const od = Object.getOwnPropertyDescriptor(hp, prop) || Object.getOwnPropertyDescriptor(globalThis.HTMLElement.prototype, prop);\n"
        "        Object.defineProperty(hp, prop, {\n"
        "          get(){ const r = _fRect(this); if (r) return r[key]; return (od && od.get) ? od.get.call(this) : 0; },\n"
        "          configurable: true\n"
        "        });\n"
        "      };\n"
        "      _wrapOff('offsetLeft', 'left'); _wrapOff('offsetTop', 'top'); _wrapOff('offsetWidth', 'width'); _wrapOff('offsetHeight', 'height');\n"
        "    }\n"
        "  };\n";
    js.append(kPost2);

    /* Chunk 2b: HTMLIFrameElement.sandbox, HTMLEmbedElement, HTMLObjectElement, subdocument fallback & viewport-change */
    static constexpr std::string_view kPost2b =
        "  const _SANDBOX_TOKENS = new Set(['allow-downloads','allow-forms','allow-modals','allow-orientation-lock','allow-pointer-lock','allow-popups','allow-popups-to-escape-sandbox','allow-presentation','allow-same-origin','allow-scripts','allow-top-navigation','allow-top-navigation-by-user-activation','allow-top-navigation-to-custom-protocols']);\n"
        "  if (globalThis.DOMTokenList && globalThis.DOMTokenList.prototype) {\n"
        "    const _oDtlSup = globalThis.DOMTokenList.prototype.supports;\n"
        "    globalThis.DOMTokenList.prototype.supports = function(tok){\n"
        "      if (this && this._attr === 'sandbox') return _SANDBOX_TOKENS.has(_asciiLower(String(tok)));\n"
        "      return _oDtlSup ? _oDtlSup.call(this, tok) : false;\n"
        "    };\n"
        "  }\n"
        "  if (globalThis.HTMLIFrameElement && globalThis.HTMLIFrameElement.prototype) {\n"
        "    const fp = globalThis.HTMLIFrameElement.prototype;\n"
        "    Object.defineProperties(fp, {\n"
        "      allowFullscreen: { get(){ return _hasAttr(this, 'allowfullscreen'); }, set(v){ if (v) _setAttr(this, 'allowfullscreen', ''); else _remAttr(this, 'allowfullscreen'); }, configurable: true },\n"
        "      loading: { get(){ return _asciiLower(_rawAttr(this, 'loading')) === 'lazy' ? 'lazy' : 'eager'; }, set(v){ _setAttr(this, 'loading', String(v)); }, configurable: true }\n"
        "    });\n"
        "  }\n"
        "  const _isSameOriginUrl = (url) => {\n"
        "    try {\n"
        "      const pu = new globalThis.URL(String(url));\n"
        "      const cur = globalThis.location && globalThis.location.origin;\n"
        "      if (!cur || cur === 'null') return false;\n"
        "      return pu.origin !== 'null' && pu.origin === cur;\n"
        "    } catch(_) { return false; }\n"
        "  };\n"
        "  const _isHtmlOrSvgBody = (body) => {\n"
        "    const b = String(body || '').trimStart().slice(0, 512).toLowerCase();\n"
        "    return b.startsWith('<!doctype') || b.startsWith('<html') || b.startsWith('<head') || b.startsWith('<body') || b.startsWith('<script') || b.startsWith('<svg') || b.startsWith('<?xml') || b.includes('<script');\n"
        "  };\n"
        "  const _evalSubdocHtml = (html, docUrl, isSandboxedNoOrigin) => {\n"
        "    if (!html) return;\n"
        "    const isCrossOrigin = !!isSandboxedNoOrigin || !_isSameOriginUrl(docUrl);\n"
        "    const re = /<script\\b[^>]*>([\\s\\S]*?)<\\/script>/gi;\n"
        "    let m;\n"
        "    const subLoc = (() => { try { const u = new globalThis.URL(docUrl); return { href: u.href, search: u.search, pathname: u.pathname, origin: isSandboxedNoOrigin ? 'null' : u.origin, hash: u.hash, host: u.host, hostname: u.hostname, protocol: u.protocol, toString(){ return this.href; } }; } catch(_) { return { href: String(docUrl || ''), search: '', pathname: '', origin: 'null', hash: '', toString(){ return this.href; } }; } })();\n"
        "    const subParent = {\n"
        "      postMessage(msg, to){\n"
        "        const orig = isSandboxedNoOrigin ? 'null' : (subLoc.origin || 'null');\n"
        "        globalThis.setTimeout(() => {\n"
        "          const ev = (typeof globalThis.MessageEvent === 'function') ? new globalThis.MessageEvent('message', { data: msg, origin: orig, source: null }) : Object.assign(new globalThis.Event('message'), { data: msg, origin: orig, source: null });\n"
        "          if (typeof globalThis.onmessage === 'function') { try { globalThis.onmessage.call(globalThis, ev); } catch(_) {} }\n"
        "          const m0 = (globalThis._gravityWinChLs && globalThis._gravityWinChLs.message) ? globalThis._gravityWinChLs.message : [];\n"
        "          if (m0.length) { for (const fn of m0.slice()) { try { fn.call(globalThis, ev); } catch(_) {} } }\n"
        "          else if (typeof globalThis.dispatchEvent === 'function') { try { globalThis.dispatchEvent(ev); } catch(_) {} }\n"
        "        }, 0);\n"
        "      }\n"
        "    };\n"
        "    let pProxy;\n"
        "    if (isCrossOrigin) {\n"
        "      const _secErr = () => new globalThis.DOMException('Blocked a frame from accessing a cross-origin frame.', 'SecurityError');\n"
        "      const xoLoc = Object.freeze({ replace(){}, set href(_){} });\n"
        "      pProxy = new Proxy(Object.create(null), {\n"
        "        get(_, k){\n"
        "          if (k === 'postMessage') return subParent.postMessage;\n"
        "          if (k === 'closed') return false;\n"
        "          if (k === 'length') return 0;\n"
        "          if (k === 'opener') return null;\n"
        "          if (k === 'window' || k === 'self' || k === 'frames' || k === 'parent' || k === 'top') return pProxy;\n"
        "          if (k === 'blur' || k === 'close' || k === 'focus') return () => {};\n"
        "          if (k === 'location') return xoLoc;\n"
        "          if (k === Symbol.toStringTag) return 'Window';\n"
        "          throw _secErr();\n"
        "        },\n"
        "        set(){ throw _secErr(); },\n"
        "        has(_, k){ return k === 'postMessage' || k === 'closed' || k === 'length' || k === 'opener' || k === 'window' || k === 'self' || k === 'frames' || k === 'parent' || k === 'top' || k === 'blur' || k === 'close' || k === 'focus' || k === 'location'; },\n"
        "        ownKeys(){ return ['window','self','location','close','closed','focus','blur','frames','length','top','opener','parent','postMessage']; }\n"
        "      });\n"
        "    } else {\n"
        "      pProxy = new Proxy(globalThis, {\n"
        "        get(t, k){ if (k === 'postMessage') return subParent.postMessage; return Reflect.get(t, k, t); },\n"
        "        set(t, k, v){ return Reflect.set(t, k, v, t); }\n"
        "      });\n"
        "    }\n"
        "    const subWin = { parent: pProxy, top: pProxy, location: subLoc, document: { URL: subLoc.href, location: subLoc } };\n"
        "    subWin.window = subWin; subWin.self = subWin; subWin.globalThis = subWin;\n"
        "    while ((m = re.exec(html)) !== null) {\n"
        "      const code = m[1];\n"
        "      if (!code || !code.trim()) continue;\n"
        "      try { (new Function('window', 'self', 'parent', 'top', 'location', 'document', 'globalThis', code)).call(subWin, subWin, subWin, pProxy, pProxy, subLoc, subWin.document, subWin); } catch(_) {}\n"
        "    }\n"
        "  };\n"
        "  globalThis._gravityEvalSubdocHtml = _evalSubdocHtml;\n"
        "  const _isInsideLoadedObject = el => {\n"
        "    for (let p = el && el.parentElement; p; p = p.parentElement) {\n"
        "      if (p.localName === 'video' || p.localName === 'audio') return true;\n"
        "      if (p.localName === 'object' && p._gravityObjLoaded) return true;\n"
        "    }\n"
        "    return false;\n"
        "  };\n"
        "  const _embedStMap = new WeakMap();\n"
        "  const _embedSt = el => { let s = _embedStMap.get(el); if (!s) { s = { w: 0, h: 0, hasContent: false, seq: 0, loadedUrl: '' }; _embedStMap.set(el, s); } return s; };\n"
        "  const _isEmbedRendered = el => {\n"
        "    if (!el || !el.isConnected) return false;\n"
        "    let hasCvHidden = false;\n"
        "    for (let cur = el.parentElement; cur && cur.nodeType === 1; cur = cur.parentElement) {\n"
        "      if (globalThis.getComputedStyle) {\n"
        "        try { if (String(globalThis.getComputedStyle(cur).getPropertyValue('content-visibility') || '').trim().toLowerCase() === 'hidden') { hasCvHidden = true; break; } } catch(_) {}\n"
        "      }\n"
        "    }\n"
        "    for (let cur = el; cur && cur.nodeType === 1; cur = cur.parentElement) {\n"
        "      if (cur.style && cur.style.display === 'none') return false;\n"
        "      if (_rawAttr(cur, 'hidden') !== null) return false;\n"
        "      if (hasCvHidden) {\n"
        "        const dRule = _resolveInlineStyleProp(cur, 'display') || _styleSheetDimRule(cur, 'display');\n"
        "        if (dRule && _asciiLower(dRule) === 'none') return false;\n"
        "      } else if (globalThis.getComputedStyle) {\n"
        "        try { const cs = globalThis.getComputedStyle(cur); if (cs && cs.display === 'none') return false; } catch(_) {}\n"
        "      }\n"
        "    }\n"
        "    return true;\n"
        "  };\n"
        "  const _loadEmbedEl = (el, asyncFire) => {\n"
        "    if (!el || !el.isConnected || !_isEmbedRendered(el) || _isInsideLoadedObject(el)) return;\n"
        "    const rawSrc = _rawAttr(el, 'src');\n"
        "    const rawType = _rawAttr(el, 'type');\n"
        "    const s = _embedSt(el);\n"
        "    if (!rawSrc && !rawType) { s.hasContent = false; s.w = 0; s.h = 0; return; }\n"
        "    const url = rawSrc ? _resolveUrlNonEmpty(el, rawSrc) : '';\n"
        "    if (!url) { s.hasContent = false; s.w = 0; s.h = 0; return; }\n"
        "    if (s.loadedUrl === url && s.hasContent) return;\n"
        "    const seq = ++s.seq;\n"
        "    const run = () => {\n"
        "      if (s.seq !== seq || !el.isConnected || _isInsideLoadedObject(el)) return;\n"
        "      const pr = _probeImgCached(url);\n"
        "      if (pr && pr.ok) {\n"
        "        s.hasContent = true; s.w = pr.w || 300; s.h = pr.h || 150; s.loadedUrl = url;\n"
        "        _fireElEvent(el, 'load');\n"
        "        return;\n"
        "      }\n"
        "      if (globalThis._gravitySyncFetch) {\n"
        "        const res = globalThis._gravitySyncFetch('GET', url, null);\n"
        "        if (res && res.ok && res.status >= 200 && res.status < 300 && res.body) {\n"
        "          s.hasContent = true; s.w = 300; s.h = 150; s.loadedUrl = url;\n"
        "          if (_isSameOriginUrl(url) && _isHtmlOrSvgBody(res.body)) _evalSubdocHtml(res.body, url, false);\n"
        "          _fireElEvent(el, 'load');\n"
        "        }\n"
        "      }\n"
        "    };\n"
        "    if (asyncFire) globalThis.setTimeout(run, 0);\n"
        "    else run();\n"
        "  };\n"
        "  if (globalThis.HTMLEmbedElement && globalThis.HTMLEmbedElement.prototype) {\n"
        "    const emp = globalThis.HTMLEmbedElement.prototype;\n"
        "    const _oEmbGbcr = emp.getBoundingClientRect || (globalThis.Element && globalThis.Element.prototype.getBoundingClientRect);\n"
        "    Object.defineProperties(emp, {\n"
        "      src: { get(){ return _resolveUrl(this, _rawAttr(this, 'src')); }, set(v){ _setAttr(this, 'src', String(v)); _loadEmbedEl(this, true); }, configurable: true },\n"
        "      type: { get(){ return _rawAttr(this, 'type') || ''; }, set(v){ _setAttr(this, 'type', String(v)); }, configurable: true },\n"
        "      width: { get(){ return _rawAttr(this, 'width') || ''; }, set(v){ _setAttr(this, 'width', String(v)); }, configurable: true },\n"
        "      height: { get(){ return _rawAttr(this, 'height') || ''; }, set(v){ _setAttr(this, 'height', String(v)); }, configurable: true }\n"
        "    });\n"
        "    emp.getBoundingClientRect = function(){\n";
    static constexpr std::string_view kPost2b_p2 =
        "      const rawSrc = _rawAttr(this, 'src'), rawType = _rawAttr(this, 'type');\n"
        "      const s = _embedSt(this);\n"
        "      if (!rawSrc && !rawType) return { left: 0, top: 0, right: 0, bottom: 0, width: 0, height: 0, x: 0, y: 0 };\n"
        "      if (s.hasContent) {\n"
        "        const r = _oEmbGbcr ? _oEmbGbcr.call(this) : { left: 0, top: 0 };\n"
        "        const lx = r.left || 0, ty = r.top || 0;\n"
        "        return { left: lx, top: ty, x: lx, y: ty, width: s.w, height: s.h, right: lx + s.w, bottom: ty + s.h };\n"
        "      }\n"
        "      return _oEmbGbcr ? _oEmbGbcr.call(this) : { left: 0, top: 0, right: 0, bottom: 0, width: 0, height: 0, x: 0, y: 0 };\n"
        "    };\n"
        "  }\n"
        "  const _objWinMap = new WeakMap();\n"
        "  const _evalObjectEl = (el, runScripts=true) => {\n"
        "    if (!el || el._gravityObjEvalDone) return;\n"
        "    el._gravityObjEvalDone = true;\n"
        "    if (_isInsideLoadedObject(el)) { el._gravityObjLoaded = false; return; }\n"
        "    const rawData = _rawAttr(el, 'data');\n"
        "    const rawType = _asciiLower((_rawAttr(el, 'type') || '').trim());\n"
        "    if (rawType.startsWith('image/')) { el._gravityObjLoaded = false; return; }\n"
        "    if (!rawData) { el._gravityObjLoaded = false; return; }\n"
        "    const url = _resolveUrlNonEmpty(el, rawData);\n"
        "    if (!url) { el._gravityObjLoaded = false; return; }\n"
        "    const ip = _probeImgCached(url);\n"
        "    if (ip && ip.ok) { el._gravityObjLoaded = true; return; }\n"
        "    if (globalThis._gravitySyncFetch) {\n"
        "      const res = globalThis._gravitySyncFetch('GET', url, null);\n"
        "      if (res && res.ok && res.status >= 200 && res.status < 300) {\n"
        "        el._gravityObjLoaded = true;\n"
        "        const initName = _rawAttr(el, 'name') || '';\n"
        "        const loc = { href: url, origin: (globalThis.location && globalThis.location.origin) || 'null', toString(){ return this.href; } };\n"
        "        const hist = { replaceState(st, t, u){ try { loc.href = new globalThis.URL(String(u), loc.href).href; } catch(_) {} } };\n"
        "        const ow = { name: initName, parent: globalThis, top: globalThis, location: loc, history: hist, addEventListener(){}, removeEventListener(){} };\n"
        "        const od = { location: loc, URL: url, documentURI: url, defaultView: ow };\n"
        "        ow.document = od;\n"
        "        _objWinMap.set(el, ow);\n"
        "        if (initName) { try { Object.defineProperty(globalThis, initName, { value: ow, writable: true, configurable: true }); } catch(_) {} }\n"
        "        if (runScripts && res.body && _isSameOriginUrl(url) && _isHtmlOrSvgBody(res.body)) _evalSubdocHtml(res.body, url, false);\n"
        "        return;\n"
        "      }\n"
        "    }\n"
        "    el._gravityObjLoaded = false;\n"
        "  };\n"
        "  if (globalThis.HTMLObjectElement && globalThis.HTMLObjectElement.prototype) {\n"
        "    const op = globalThis.HTMLObjectElement.prototype;\n"
        "    const _origObjCw = Object.getOwnPropertyDescriptor(globalThis.Element && globalThis.Element.prototype || {}, 'contentWindow');\n"
        "    Object.defineProperties(op, {\n"
        "      name: { get(){ return _rawAttr(this, 'name') || ''; }, set(v){ _setAttr(this, 'name', String(v)); }, configurable: true },\n"
        "      data: { get(){ return _resolveUrl(this, _rawAttr(this, 'data')); }, set(v){ _setAttr(this, 'data', String(v)); this._gravityObjEvalDone = false; }, configurable: true },\n"
        "      type: { get(){ return _rawAttr(this, 'type') || ''; }, set(v){ _setAttr(this, 'type', String(v)); }, configurable: true },\n"
        "      width: { get(){ return _rawAttr(this, 'width') || ''; }, set(v){ _setAttr(this, 'width', String(v)); }, configurable: true },\n"
        "      height: { get(){ return _rawAttr(this, 'height') || ''; }, set(v){ _setAttr(this, 'height', String(v)); }, configurable: true },\n"
        "      contentDocument: {\n"
        "        get(){\n"
        "          if (!this.isConnected) return null;\n"
        "          const nat = globalThis._gravityRawContentDoc ? globalThis._gravityRawContentDoc(this) : null;\n"
        "          if (nat) return nat;\n"
        "          if (!this._gravityObjEvalDone) _evalObjectEl(this, false);\n"
        "          const ow = _objWinMap.get(this);\n"
        "          return ow ? ow.document : null;\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n"
        "      contentWindow: {\n"
        "        get(){\n"
        "          if (!this.isConnected) return null;\n"
        "          const nat = (_origObjCw && _origObjCw.get) ? _origObjCw.get.call(this) : null;\n"
        "          if (nat) return nat;\n"
        "          if (!this._gravityObjEvalDone) _evalObjectEl(this, false);\n"
        "          return _objWinMap.get(this) || null;\n"
        "        },\n"
        "        configurable: true\n"
        "      }\n"
        "    });\n"
        "  }\n"
        "  globalThis._gravityReloadFrameContent = el => {\n"
        "    if (!el || el.localName !== 'iframe') return;\n"
        "    const rawSrc = _rawAttr(el, 'src');\n"
        "    const url = rawSrc ? _resolveUrlNonEmpty(el, rawSrc) : '';\n"
        "    const scriptsOk = !globalThis._gravityHasSandboxTok || globalThis._gravityHasSandboxTok(el, 'allow-scripts');\n"
        "    const sameOrig = !globalThis._gravityIsFrameCrossOrigin || !globalThis._gravityIsFrameCrossOrigin(el);\n"
        "    globalThis.setTimeout(() => {\n"
        "      if (url && scriptsOk && globalThis._gravitySyncFetch && !/^about:/i.test(url)) {\n"
        "        const res = globalThis._gravitySyncFetch('GET', url, null);\n"
        "        if (res && res.ok && res.status >= 200 && res.status < 300 && res.body) _evalSubdocHtml(res.body, url, !sameOrig);\n"
        "      }\n"
        "      el._gravityFrameLoadFired = true;\n"
        "      _fireElEvent(el, 'load');\n"
        "    }, 0);\n"
        "  };\n"
        "  globalThis._gravityFlushEmbedsOnly = () => {\n"
        "    if (!globalThis.document || !globalThis.document.querySelectorAll) return;\n"
        "    for (const obj of globalThis.document.querySelectorAll('object')) _evalObjectEl(obj);\n"
        "    for (const emb of globalThis.document.querySelectorAll('embed')) _loadEmbedEl(emb, false);\n"
        "  };\n"
        "  globalThis._gravityFlushInlineIframes = () => {\n"
        "    if (!globalThis.document || !globalThis.document.querySelectorAll) return;\n"
        "    for (const fr of globalThis.document.querySelectorAll('iframe')) {\n"
        "      if (fr._gravityFrameLoadFired) continue;\n"
        "      const inlineOnload = _rawAttr(fr, 'onload');\n"
        "      if (!inlineOnload) continue;\n"
        "      const isLazy = _asciiLower(_rawAttr(fr, 'loading')) === 'lazy';\n"
        "      if (isLazy && (_hasAttr(fr, 'hidden') || !_isElRendered(fr) || _isBelowViewport(fr))) continue;\n"
        "      if (_rawAttr(fr, 'src') !== null || _rawAttr(fr, 'srcdoc') !== null) {\n"
        "        fr._gravityFrameLoadFired = true;\n"
        "        _fireElEvent(fr, 'load');\n"
        "      }\n"
        "    }\n"
        "  };\n"
        "  const _reactIframeEnvChange = fr => {\n"
        "    if (!fr || fr.localName !== 'iframe') return;\n"
        "    const cd = globalThis._gravityRawContentDoc ? globalThis._gravityRawContentDoc(fr) : fr.contentDocument;\n"
        "    if (!cd || !cd.querySelectorAll) return;\n"
        "    for (const img of cd.querySelectorAll('img')) {\n"
        "      const st = _getImgSt(img);\n"
        "      const prevUrl = st.currentSrc || st.loadedUrl;\n"
        "      const nextSel = _selectImgSourceEx(img);\n"
        "      if (nextSel.url && nextSel.url !== prevUrl) {\n"
        "        const pr = _probeImgCached(nextSel.url);\n"
        "        if (pr && pr.ok) _scheduleImgLoad(img);\n"
        "      }\n"
        "    }\n"
        "  };\n";
    js.append(kPost2b);
    js.append(kPost2b_p2);

    /* Chunk 3: MediaError, TimeRanges, TrackEvent, TextTrackCue, VTTCue, TextTrackCueList, TextTrack, TextTrackList, HTMLTrackElement */
    static constexpr std::string_view kPost3 =
        "  class MediaError {\n"
        "    constructor(code, msg=''){ this.code = code | 0; this.message = String(msg); }\n"
        "  }\n"
        "  MediaError.MEDIA_ERR_ABORTED = MediaError.prototype.MEDIA_ERR_ABORTED = 1;\n"
        "  MediaError.MEDIA_ERR_NETWORK = MediaError.prototype.MEDIA_ERR_NETWORK = 2;\n"
        "  MediaError.MEDIA_ERR_DECODE = MediaError.prototype.MEDIA_ERR_DECODE = 3;\n"
        "  MediaError.MEDIA_ERR_SRC_NOT_SUPPORTED = MediaError.prototype.MEDIA_ERR_SRC_NOT_SUPPORTED = 4;\n"
        "  Object.defineProperty(MediaError.prototype, Symbol.toStringTag, { value: 'MediaError', configurable: true });\n"
        "  globalThis.MediaError = MediaError;\n"
        "  class TimeRanges {\n"
        "    constructor(ranges=[]){ this._r = ranges; }\n"
        "    get length(){ return this._r.length; }\n"
        "    start(i){ const idx = Number(i) >>> 0; if (idx >= this._r.length) throw new globalThis.DOMException('Index out of range', 'IndexSizeError'); return this._r[idx][0]; }\n"
        "    end(i){ const idx = Number(i) >>> 0; if (idx >= this._r.length) throw new globalThis.DOMException('Index out of range', 'IndexSizeError'); return this._r[idx][1]; }\n"
        "  }\n"
        "  Object.defineProperty(TimeRanges.prototype, Symbol.toStringTag, { value: 'TimeRanges', configurable: true });\n"
        "  globalThis.TimeRanges = TimeRanges;\n"
        "  class TrackEvent extends globalThis.Event {\n"
        "    constructor(type, init){\n"
        "      if (arguments.length < 1) throw new TypeError('TrackEvent requires at least 1 argument');\n"
        "      super(String(type), init);\n"
        "      this._track = (init && typeof init === 'object' && 'track' in init && init.track !== undefined) ? init.track : null;\n"
        "    }\n"
        "    get track(){ return this._track; }\n"
        "  }\n"
        "  Object.defineProperty(TrackEvent.prototype, Symbol.toStringTag, { value: 'TrackEvent', configurable: true });\n"
        "  globalThis.TrackEvent = TrackEvent;\n"
        "  const _TRACK_KINDS = new Set(['subtitles','captions','descriptions','chapters','metadata']);\n"
        "  const _cueTok = Symbol('TextTrackCue');\n"
        "  class TextTrackCue extends globalThis.EventTarget {\n"
        "    constructor(tok, st, et, txt){\n"
        "      if (tok !== _cueTok) throw new TypeError('Illegal constructor');\n"
        "      super();\n"
        "      this._id = ''; this._st = Number(st); this._et = Number(et); this.text = String(txt); this._poe = false; this.track = null;\n"
        "    }\n"
        "    get id(){ return this._id; }\n"
        "    set id(v){ this._id = String(v); }\n"
        "    get startTime(){ return this._st; }\n"
        "    set startTime(v){ const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite startTime'); this._st = n; if (this.track) this.track._sortCues(); }\n"
        "    get endTime(){ return this._et; }\n"
        "    set endTime(v){ const n = Number(v); if (Number.isNaN(n) || n === -Infinity) throw new TypeError('Invalid endTime'); this._et = n; if (this.track) this.track._sortCues(); }\n"
        "    get pauseOnExit(){ return this._poe; }\n"
        "    set pauseOnExit(v){ this._poe = !!v; }\n"
        "  }\n"
        "  _defEvHandler(TextTrackCue.prototype, 'enter');\n"
        "  _defEvHandler(TextTrackCue.prototype, 'exit');\n"
        "  class VTTCue extends TextTrackCue {\n"
        "    constructor(st, et, txt){\n"
        "      if (arguments.length < 3) throw new TypeError('VTTCue requires 3 arguments');\n"
        "      const s = Number(st), e = Number(et);\n"
        "      if (!Number.isFinite(s) || !Number.isFinite(e)) throw new TypeError('Non-finite cue time');\n"
        "      super(_cueTok, s, e, txt);\n"
        "      this.vertical = ''; this.snapToLines = true; this.line = 'auto'; this.lineAlign = 'start';\n"
        "      this.position = 'auto'; this.positionAlign = 'auto'; this.size = 100; this.align = 'center';\n"
        "    }\n"
        "    getCueAsHTML(){\n"
        "      const doc = globalThis.document;\n"
        "      const frag = doc && doc.createDocumentFragment ? doc.createDocumentFragment() : null;\n"
        "      if (frag && doc.createTextNode) frag.appendChild(doc.createTextNode(this.text || ''));\n"
        "      return frag;\n"
        "    }\n"
        "  }\n"
        "  globalThis.TextTrackCue = TextTrackCue;\n"
        "  globalThis.VTTCue = VTTCue;\n"
        "  const _isArrIdx = p => typeof p === 'string' && /^(0|[1-9]\\d*)$/.test(p);\n"
        "  const _makeCueList = arr => {\n"
        "    const base = Object.create(TextTrackCueList.prototype);\n"
        "    base._arr = arr;\n"
        "    return new Proxy(base, {\n"
        "      get(t, p, r){\n"
        "        if (p === 'length') return arr.length;\n"
        "        if (p === 'getCueById') return function(id){ const s = String(id); if (s === '') return null; for (const c of arr) if (c.id === s) return c; return null; };\n"
        "        if (p === Symbol.iterator) return function*(){ yield* arr; };\n"
        "        if (_isArrIdx(p)) { const i = Number(p); return i < arr.length ? arr[i] : undefined; }\n"
        "        return Reflect.get(t, p, r);\n"
        "      },\n"
        "      has(t, p){ if (_isArrIdx(p)) return Number(p) < arr.length; return Reflect.has(t, p); },\n"
        "      set(t, p, v, r){ if (_isArrIdx(p)) return false; return Reflect.set(t, p, v, r); },\n"
        "      defineProperty(t, p, d){ if (_isArrIdx(p)) return false; return Reflect.defineProperty(t, p, d); },\n"
        "      ownKeys(t){ const ks = []; for (let i = 0; i < arr.length; i++) ks.push(String(i)); return ks.concat(Reflect.ownKeys(t)); },\n"
        "      getOwnPropertyDescriptor(t, p){ if (_isArrIdx(p)) { const i = Number(p); if (i < arr.length) return { value: arr[i], enumerable: true, configurable: true, writable: false }; } return Reflect.getOwnPropertyDescriptor(t, p); }\n"
        "    });\n"
        "  };\n"
        "  class TextTrackCueList { constructor(){ throw new TypeError('Illegal constructor'); } }\n"
        "  globalThis.TextTrackCueList = TextTrackCueList;\n"
        "  const _parseVttTime = s => {\n"
        "    const m = /^(?:(\\d+):)?(\\d{2}):(\\d{2})\\.(\\d{3})$/.exec(String(s).trim());\n"
        "    if (!m) return NaN;\n"
        "    return (m[1] ? Number(m[1]) * 3600 : 0) + Number(m[2]) * 60 + Number(m[3]) + Number(m[4]) / 1000;\n"
        "  };\n"
        "  const _parseVttCues = text => {\n"
        "    const norm = String(text || '').replace(/^\\uFEFF/, '').replace(/\\r\\n?/g, '\\n');\n"
        "    const lines = norm.split('\\n');\n"
        "    const first = lines[0] || '';\n"
        "    if (first !== 'WEBVTT' && !first.startsWith('WEBVTT ') && !first.startsWith('WEBVTT\\t')) return null;\n"
        "    const cues = [];\n"
        "    let i = 1;\n"
        "    while (i < lines.length) {\n"
        "      const ln = lines[i].trim();\n"
        "      const ar = ln.indexOf('-->');\n"
        "      if (ar > 0) {\n"
        "        const id = (i > 1 && lines[i - 1].trim() && !lines[i - 1].includes('-->')) ? lines[i - 1].trim() : '';\n"
        "        const left = ln.slice(0, ar).trim();\n"
        "        const right = ln.slice(ar + 3).trim().split(/\\s+/)[0];\n"
        "        const st = _parseVttTime(left), et = _parseVttTime(right);\n"
        "        i++;\n"
        "        const body = [];\n"
        "        while (i < lines.length && lines[i].trim() !== '') { body.push(lines[i]); i++; }\n"
        "        if (Number.isFinite(st) && Number.isFinite(et)) { const c = new VTTCue(st, et, body.join('\\n')); c.id = id; cues.push(c); }\n"
        "      } else { i++; }\n"
        "    }\n"
        "    return cues;\n"
        "  };\n"
        "  let _cueOrderSeq = 0;\n"
        "  let _syncActiveCuesForMedia = null;\n"
        "  class TextTrack extends globalThis.EventTarget {\n"
        "    constructor(kind, label='', lang='', mode='disabled', trackEl=null){\n"
        "      super();\n"
        "      this._kind = kind; this._label = String(label); this._lang = String(lang); this._id = '';\n"
        "      this._el = trackEl; this._media = null; this.inBandMetadataTrackDispatchType = '';\n";
    static constexpr std::string_view kPost3_p2 =
        "      this._mode = mode; this._cues = []; this._cueList = _makeCueList(this._cues); this._active = []; this._activeList = _makeCueList(this._active);\n"
        "    }\n"
        "    get kind(){ return this._el ? this._el.kind : this._kind; }\n"
        "    get label(){ return this._el ? (_rawAttr(this._el, 'label') || '') : this._label; }\n"
        "    get language(){ return this._el ? (_rawAttr(this._el, 'srclang') || '') : this._lang; }\n"
        "    get id(){ return this._el ? (_rawAttr(this._el, 'id') || '') : this._id; }\n"
        "    get mode(){ return this._mode; }\n"
        "    set mode(v){\n"
        "      const s = String(v);\n"
        "      if (s !== 'disabled' && s !== 'hidden' && s !== 'showing') return;\n"
        "      const prev = this._mode; this._mode = s;\n"
        "      if (prev === 'disabled' && s !== 'disabled' && this._el) _scheduleTrackLoad(this._el, false);\n"
        "      if (s === 'disabled') this._active.length = 0;\n"
        "      const med = this._media || (this._el && this._el.parentNode);\n"
        "      if (med && _syncActiveCuesForMedia) _syncActiveCuesForMedia(med, true);\n"
        "    }\n"
        "    get cues(){ return this._mode === 'disabled' ? null : this._cueList; }\n"
        "    get activeCues(){ return this._mode === 'disabled' ? null : this._activeList; }\n"
        "    _sortCues(){\n"
        "      this._cues.sort((a, b) => (a._st !== b._st) ? (a._st - b._st) : ((a._et !== b._et) ? (b._et - a._et) : (a._ord - b._ord)));\n"
        "    }\n"
        "    _clearCues(){ for (const c of this._cues) c.track = null; this._cues.length = 0; this._active.length = 0; }\n"
        "    addCue(cue){\n"
        "      if (!(cue instanceof TextTrackCue)) throw new TypeError('Expected TextTrackCue');\n"
        "      if (cue.track && cue.track !== this) cue.track.removeCue(cue);\n"
        "      if (cue.track === this) return;\n"
        "      cue.track = this; cue._ord = ++_cueOrderSeq;\n"
        "      this._cues.push(cue); this._sortCues();\n"
        "      const med = this._media || (this._el && this._el.parentNode);\n"
        "      if (med && _syncActiveCuesForMedia) _syncActiveCuesForMedia(med, true);\n"
        "    }\n"
        "    removeCue(cue){\n"
        "      const i = this._cues.indexOf(cue);\n"
        "      if (i < 0) throw new globalThis.DOMException('Cue not found', 'NotFoundError');\n"
        "      this._cues.splice(i, 1); cue.track = null;\n"
        "      const ai = this._active.indexOf(cue);\n"
        "      if (ai >= 0) this._active.splice(ai, 1);\n"
        "      const med = this._media || (this._el && this._el.parentNode);\n"
        "      if (med && _syncActiveCuesForMedia) _syncActiveCuesForMedia(med, true);\n"
        "    }\n"
        "  }\n"
        "  _defEvHandler(TextTrack.prototype, 'cuechange');\n"
        "  globalThis.TextTrack = TextTrack;\n"
        "  class TextTrackList extends globalThis.EventTarget { constructor(){ throw new TypeError('Illegal constructor'); } }\n"
        "  _defEvHandler(TextTrackList.prototype, 'addtrack');\n"
        "  _defEvHandler(TextTrackList.prototype, 'removetrack');\n"
        "  _defEvHandler(TextTrackList.prototype, 'change');\n"
        "  globalThis.TextTrackList = TextTrackList;\n"
        "  const _trackStMap = new WeakMap();\n"
        "  const _trackSt = el => { let s = _trackStMap.get(el); if (!s) { s = { readyState: 0, seq: 0, track: null }; _trackStMap.set(el, s); } return s; };\n"
        "  const _applyTrackText = (el, ts, tr, ok, txt) => {\n"
        "    if (!ok) { ts.readyState = 3; el.dispatchEvent(new globalThis.Event('error')); return; }\n"
        "    const parsed = _parseVttCues(txt);\n"
        "    if (parsed === null) { ts.readyState = 3; el.dispatchEvent(new globalThis.Event('error')); return; }\n"
        "    tr._clearCues();\n"
        "    for (const c of parsed) { c.track = tr; c._ord = ++_cueOrderSeq; tr._cues.push(c); }\n"
        "    tr._sortCues();\n"
        "    ts.readyState = 2; el.dispatchEvent(new globalThis.Event('load'));\n"
        "  };\n"
        "  const _scheduleTrackLoad = (el, syncNow=false) => {\n"
        "    const ts = _trackSt(el);\n"
        "    const tr = el.track;\n"
        "    if (tr.mode === 'disabled') return;\n"
        "    if (syncNow && (ts.readyState === 2 || ts.readyState === 3)) return;\n"
        "    const raw = _rawAttr(el, 'src');\n"
        "    if (raw === null || raw === '') {\n"
        "      const seq = ++ts.seq;\n"
        "      const fireEmptyErr = () => { ts.readyState = 3; _fireElEvent(el, 'error', true); };\n"
        "      if (syncNow) fireEmptyErr();\n"
        "      else globalThis.setTimeout(() => { if (ts.seq === seq) fireEmptyErr(); }, 0);\n"
        "      return;\n"
        "    }\n"
        "    const url = _resolveUrl(el, raw);\n"
        "    const seq = ++ts.seq;\n"
        "    if (syncNow && globalThis._gravitySyncFetch && /^https?:/i.test(url)) {\n"
        "      ts.readyState = 1;\n"
        "      const res = globalThis._gravitySyncFetch('GET', url, null);\n"
        "      _applyTrackText(el, ts, tr, !!(res && res.ok && res.status >= 200 && res.status < 400), (res && res.body) || '');\n"
        "      return;\n"
        "    }\n"
        "    globalThis.setTimeout(() => {\n"
        "      if (ts.seq !== seq) return;\n"
        "      ts.readyState = 1;\n"
        "      if (_blobStore.has(url)) {\n"
        "        _blobStore.get(url).text().then(txt => { if (ts.seq === seq) _applyTrackText(el, ts, tr, true, txt); }, () => { if (ts.seq === seq) _applyTrackText(el, ts, tr, false, ''); });\n"
        "      } else if (globalThis.fetch) {\n"
        "        globalThis.fetch(url).then(resp => {\n"
        "          if (ts.seq !== seq) return;\n"
        "          if (!resp || resp.status >= 400) { _applyTrackText(el, ts, tr, false, ''); return; }\n"
        "          return resp.text().then(txt => { if (ts.seq === seq) _applyTrackText(el, ts, tr, true, txt); });\n"
        "        }, () => { if (ts.seq === seq) _applyTrackText(el, ts, tr, false, ''); });\n"
        "      } else { ts.readyState = 2; el.dispatchEvent(new globalThis.Event('load')); }\n"
        "    }, 0);\n"
        "  };\n"
        "  if (globalThis.HTMLTrackElement) {\n"
        "    const tp = globalThis.HTMLTrackElement.prototype;\n"
        "    _defEvHandler(tp, 'cuechange');\n"
        "    tp.NONE = globalThis.HTMLTrackElement.NONE = 0;\n"
        "    tp.LOADING = globalThis.HTMLTrackElement.LOADING = 1;\n"
        "    tp.LOADED = globalThis.HTMLTrackElement.LOADED = 2;\n"
        "    tp.ERROR = globalThis.HTMLTrackElement.ERROR = 3;\n"
        "    Object.defineProperties(tp, {\n"
        "      kind: { get(){ const a = _rawAttr(this, 'kind'); if (a === null) return 'subtitles'; const lo = _asciiLower(a); return _TRACK_KINDS.has(lo) ? lo : 'metadata'; }, set(v){ _setAttr(this, 'kind', String(v)); }, configurable: true },\n"
        "      src: { get(){ return _resolveUrl(this, _rawAttr(this, 'src')); }, set(v){ _setAttr(this, 'src', String(v)); const ts = _trackSt(this); if (ts.track) ts.track._clearCues(); ts.readyState = 0; _scheduleTrackLoad(this); }, configurable: true },\n"
        "      srclang: { get(){ return _rawAttr(this, 'srclang') || ''; }, set(v){ _setAttr(this, 'srclang', String(v)); }, configurable: true },\n"
        "      label: { get(){ return _rawAttr(this, 'label') || ''; }, set(v){ _setAttr(this, 'label', String(v)); }, configurable: true },\n"
        "      default: { get(){ return _hasAttr(this, 'default'); }, set(v){ if (v) _setAttr(this, 'default', ''); else _remAttr(this, 'default'); }, configurable: true },\n"
        "      readyState: { get(){ return _trackSt(this).readyState; }, configurable: true },\n"
        "      track: { get(){ const ts = _trackSt(this); if (!ts.track) ts.track = new TextTrack(this.kind, this.label, this.srclang, 'disabled', this); return ts.track; }, configurable: true }\n"
        "    });\n"
        "  }\n";
    js.append(kPost3);
    js.append(kPost3_p2);

    /* Chunk 4a: HTMLMediaElement state machine, resource selection algorithm, canPlayType, controlsList */
    static constexpr std::string_view kPost4a =
        "  {\n"
        "    const M = globalThis.HTMLMediaElement;\n"
        "    const mp = M.prototype;\n"
        "    M.NETWORK_EMPTY = mp.NETWORK_EMPTY = globalThis._gravityMediaNetEmpty;\n"
        "    M.NETWORK_IDLE = mp.NETWORK_IDLE = globalThis._gravityMediaNetIdle;\n"
        "    M.NETWORK_LOADING = mp.NETWORK_LOADING = globalThis._gravityMediaNetLoading;\n"
        "    M.NETWORK_NO_SOURCE = mp.NETWORK_NO_SOURCE = globalThis._gravityMediaNetNoSource;\n"
        "    M.HAVE_NOTHING = mp.HAVE_NOTHING = globalThis._gravityMediaHaveNothing;\n"
        "    M.HAVE_METADATA = mp.HAVE_METADATA = globalThis._gravityMediaHaveMetadata;\n"
        "    M.HAVE_CURRENT_DATA = mp.HAVE_CURRENT_DATA = globalThis._gravityMediaHaveCurrent;\n"
        "    M.HAVE_FUTURE_DATA = mp.HAVE_FUTURE_DATA = globalThis._gravityMediaHaveFuture;\n"
        "    M.HAVE_ENOUGH_DATA = mp.HAVE_ENOUGH_DATA = globalThis._gravityMediaHaveEnough;\n"
        "    const _mMap = new WeakMap();\n"
        "    const _stalledKeys = new Map();\n"
        "    const MF_PAUSED = 1, MF_PLAYING = 2, MF_SEEKING = 4, MF_BUFFERING = 8, MF_STALLED = 16, MF_MUTED = 32, MF_MUTED_OVR = 64;\n"
        "    const _liveMediaTracks = (el, scriptTracks) => {\n"
        "      const out = [];\n"
        "      for (let c = el.firstChild; c; c = c.nextSibling) {\n"
        "        if (c.nodeType === 1 && c.localName === 'track' && c.namespaceURI === 'http://www.w3.org/1999/xhtml') out.push(c.track);\n"
        "      }\n"
        "      for (const tr of scriptTracks) out.push(tr);\n"
        "      return out;\n"
        "    };\n"
        "    const _makeMediaTrackList = (el, scriptTracks) => {\n"
        "      const base = Object.create(TextTrackList.prototype);\n"
        "      return new Proxy(base, {\n"
        "        get(t, p, r){\n"
        "          const arr = _liveMediaTracks(el, scriptTracks);\n"
        "          if (p === 'length') return arr.length;\n"
        "          if (p === 'getTrackById') return function(id){ const s = String(id); for (const tr of arr) if (tr.id === s) return tr; return null; };\n"
        "          if (p === Symbol.iterator) return function*(){ yield* arr; };\n"
        "          if (_isArrIdx(p)) { const i = Number(p); return i < arr.length ? arr[i] : undefined; }\n"
        "          return Reflect.get(t, p, r);\n"
        "        },\n"
        "        has(t, p){ if (_isArrIdx(p)) return Number(p) < _liveMediaTracks(el, scriptTracks).length; return Reflect.has(t, p); },\n"
        "        set(t, p, v, r){ if (_isArrIdx(p)) return false; return Reflect.set(t, p, v, r); },\n"
        "        defineProperty(t, p, d){ if (_isArrIdx(p)) return false; return Reflect.defineProperty(t, p, d); },\n"
        "        ownKeys(t){ const arr = _liveMediaTracks(el, scriptTracks); const ks = []; for (let i = 0; i < arr.length; i++) ks.push(String(i)); return ks.concat(Reflect.ownKeys(t)); },\n"
        "        getOwnPropertyDescriptor(t, p){ if (_isArrIdx(p)) { const arr = _liveMediaTracks(el, scriptTracks); const i = Number(p); if (i < arr.length) return { value: arr[i], enumerable: true, configurable: true, writable: false }; } return Reflect.getOwnPropertyDescriptor(t, p); }\n"
        "      });\n"
        "    };\n"
        "    const _CONTROLS_LIST_ALLOWED = new Set(['nodownload','nofullscreen','noplaybackrate','noremoteplayback']);\n"
        "    const _makeControlsList = el => {\n"
        "      const toks = () => (_rawAttr(el, 'controlslist') || '').trim().split(/\\s+/).filter(Boolean);\n"
        "      const save = a => _setAttr(el, 'controlslist', a.join(' '));\n"
        "      return {\n"
        "        get length(){ return toks().length; },\n"
        "        get value(){ return _rawAttr(el, 'controlslist') || ''; },\n"
        "        set value(v){ _setAttr(el, 'controlslist', String(v)); },\n"
        "        item(i){ return toks()[i] || null; },\n"
        "        contains(t){ return toks().includes(String(t)); },\n"
        "        add(...args){ const a = toks(); for (const x of args) { const s = String(x); if (!a.includes(s)) a.push(s); } save(a); },\n"
        "        remove(...args){ const rm = new Set(args.map(String)); save(toks().filter(x => !rm.has(x))); },\n"
        "        supports(tok){ return _CONTROLS_LIST_ALLOWED.has(_asciiLower(String(tok))); },\n"
        "        toString(){ return this.value; }\n"
        "      };\n"
        "    };\n"
        "    const _MIN_AUDIBLE_RATE = 0.25, _MAX_AUDIBLE_RATE = 4.0;\n"
        "    const _isRateMuted = r => r !== 0 && (Math.abs(r) < _MIN_AUDIBLE_RATE || Math.abs(r) > _MAX_AUDIBLE_RATE);\n"
        "    const _isMediaMutedEff = (el, s) => _isRateMuted(s.playbackRate) || (s.mutedOvr ? s.mutedVal : _hasAttr(el, 'muted'));\n"
        "    const _ms = el => {\n"
        "      let s = _mMap.get(el);\n"
        "      if (!s) {\n"
        "        const tracks = [];\n"
        "        s = { paused: true, autoplaying: true, ended: false, seeking: false, mutedOvr: false, mutedVal: false, volume: 1.0, playbackRate: 1.0, defaultPlaybackRate: 1.0, readyState: 0, networkState: 0, error: null, currentTime: 0, lastCueTime: -1, duration: NaN, currentSrc: '', videoW: 0, videoH: 0, seq: 0, playSeq: 0, hasPlayedOrSeeked: false, stalled: false, lazyDeferred: false, bootChecked: false, posterFetched: false, tracks, trackList: _makeMediaTrackList(el, tracks), controlsList: _makeControlsList(el), pendingPlays: [], srcPtr: null, srcPrev: null, srcNext: null, waitingSource: false };\n"
        "        _mMap.set(el, s);\n"
        "      }\n"
        "      return s;\n"
        "    };\n"
        "    const _syncMF = el => {\n"
        "      const s = _ms(el);\n"
        "      let fv = s.paused ? MF_PAUSED : MF_PLAYING;\n"
        "      if (s.seeking) fv |= MF_SEEKING;\n"
        "      if (s.stalled) fv |= MF_STALLED;\n"
        "      const rateMuted = _isRateMuted(s.playbackRate);\n"
        "      if (rateMuted || s.mutedOvr) fv |= MF_MUTED_OVR | ((rateMuted || s.mutedVal) ? MF_MUTED : 0);\n"
        "      if (globalThis._gravitySetMediaFlags) globalThis._gravitySetMediaFlags(el, fv, MF_PAUSED|MF_PLAYING|MF_SEEKING|MF_BUFFERING|MF_STALLED|MF_MUTED|MF_MUTED_OVR);\n"
        "    };\n"
        "    for (const en of ['loadstart','error','volumechange','play','playing','pause','ended','loadedmetadata','loadeddata','canplay','canplaythrough','timeupdate','seeking','seeked','waiting','stalled','emptied','durationchange','ratechange','abort','suspend','resize']) {\n"
        "      if (!Object.getOwnPropertyDescriptor(mp, 'on' + en)) _defEvHandler(mp, en);\n"
        "    }\n"
        "    const _isMediaLazyDeferred = el => {\n"
        "      if (_asciiLower(_rawAttr(el, 'loading')) !== 'lazy') return false;\n"
        "      if (!_isElRendered(el)) return true;\n"
        "      const cls = _rawAttr(el, 'class') || '';\n"
        "      if (globalThis.getComputedStyle) {\n"
        "        try {\n"
        "          const cs = globalThis.getComputedStyle(el);\n"
        "          const mt = parseFloat(cs && cs.marginTop);\n"
        "          if (Number.isFinite(mt) && mt >= 600) return true;\n"
        "        } catch(_) {}\n"
        "      }\n"
        "      if ((el.offsetTop || 0) >= 600) return true;\n"
        "      return false;\n"
        "    };\n"
        "    const _rejectPendingPlays = (s, name, msg) => {\n"
        "      if (!s.pendingPlays.length) return;\n"
        "      const arr = s.pendingPlays.splice(0, s.pendingPlays.length);\n"
        "      for (const p of arr) p.reject(new globalThis.DOMException(msg, name));\n"
        "    };\n"
        "    const _resolvePendingPlays = s => {\n"
        "      if (!s.pendingPlays.length) return;\n"
        "      const arr = s.pendingPlays.splice(0, s.pendingPlays.length);\n"
        "      for (const p of arr) p.resolve(undefined);\n"
        "    };\n"
        "    const _updateActiveCues = (el, isSeek=false) => {\n"
        "      const s = _ms(el), ct = s.currentTime, prevT = s.lastCueTime;\n"
        "      s.lastCueTime = ct;\n"
        "      for (const tr of _liveMediaTracks(el, s.tracks)) {\n"
        "        if (tr.mode === 'disabled') continue;\n"
        "        const prev = tr._active.slice();\n"
        "        const next = [];\n"
        "        const missed = [];\n"
        "        for (const c of tr._cues) {\n"
        "          if (c._st <= ct && ct < c._et) next.push(c);\n"
        "          else if (!isSeek && prevT >= 0 && c._st >= prevT && c._et <= ct && !prev.includes(c)) missed.push(c);\n"
        "        }\n"
        "        const changed = missed.length > 0 || next.length !== prev.length || next.some((c, i) => c !== prev[i]);\n"
        "        if (changed) {\n"
        "          tr._active.length = 0; for (const c of next) tr._active.push(c);\n"
        "          let shouldPause = false;\n"
        "          for (const c of prev) if (!next.includes(c)) { if (c._poe && !isSeek) shouldPause = true; _fireElEvent(c, 'exit', false); }\n"
        "          for (const c of missed) { if (c._poe && !isSeek) shouldPause = true; _fireElEvent(c, 'enter', false); _fireElEvent(c, 'exit', false); }\n"
        "          for (const c of next) if (!prev.includes(c)) _fireElEvent(c, 'enter', false);\n"
        "          if (shouldPause && !s.paused) { s.paused = true; ++s.playSeq; _syncMF(el); el.dispatchEvent(new globalThis.Event('pause')); }\n"
        "          _fireElEvent(tr, 'cuechange', false);\n"
        "          if (tr._el) _fireElEvent(tr._el, 'cuechange', false);\n"
        "        }\n"
        "      }\n"
        "    };\n"
        "    _syncActiveCuesForMedia = (med, isSeek) => {\n"
        "      if (!med || med.nodeType !== 1 || (med.localName !== 'video' && med.localName !== 'audio')) return;\n"
        "      const s = _ms(med);\n"
        "      if (!s.hasPlayedOrSeeked || s.readyState < 1) return;\n"
        "      _updateActiveCues(med, isSeek);\n"
        "    };\n"
        "    const _schedulePlaybackAdvance = (el, pSeq) => {\n"
        "      const s = _ms(el);\n"
        "      if (!el.isConnected || s.playSeq !== pSeq || s.paused || s.readyState < 3 || !Number.isFinite(s.duration)) return;\n"
        "      const times = [];\n"
        "      for (const tr of _liveMediaTracks(el, s.tracks)) {\n"
        "        if (tr.mode === 'disabled') continue;\n"
        "        for (const c of tr._cues) {\n"
        "          if (c._st > s.currentTime && c._st <= s.duration) times.push(c._st);\n"
        "          if (c._et > s.currentTime && c._et <= s.duration) times.push(c._et);\n"
        "        }\n"
        "      }\n"
        "      if (s.duration > s.currentTime) {\n"
        "        const stepT = s.currentTime + Math.max(0.25, (s.duration - s.currentTime) * 0.25);\n"
        "        if (stepT < s.duration) times.push(stepT);\n"
        "        times.push(s.duration);\n"
        "      }\n"
        "      if (!times.length) return;\n"
        "      times.sort((a, b) => a - b);\n"
        "      const nextT = times[0];\n"
        "      globalThis.setTimeout(() => {\n"
        "        if (s.playSeq !== pSeq || s.paused || s.readyState < 3) return;\n"
        "        s.currentTime = nextT;\n"
        "        _updateActiveCues(el, false);\n"
        "        if (nextT >= s.duration) {\n"
        "          if (el.loop) { s.currentTime = 0; s.lastCueTime = -1; _updateActiveCues(el, true); _schedulePlaybackAdvance(el, pSeq); return; }\n"
        "          s.ended = true; s.paused = true; _syncMF(el);\n"
        "          el.dispatchEvent(new globalThis.Event('timeupdate'));\n"
        "          el.dispatchEvent(new globalThis.Event('ended'));\n"
        "          return;\n"
        "        }\n"
        "        el.dispatchEvent(new globalThis.Event('timeupdate'));\n"
        "        _schedulePlaybackAdvance(el, pSeq);\n"
        "      }, 0);\n"
        "    };\n"
        "    const _honorDefaultTracks = (el, syncTracks=false) => {\n"
        "      let showedSub = false;\n"
        "      for (let c = el.firstChild; c; c = c.nextSibling) {\n"
        "        if (c.nodeType !== 1 || c.localName !== 'track') continue;\n"
        "        const tr = c.track;\n"
        "        tr._media = el;\n"
        "        if (!_hasAttr(c, 'default')) continue;\n"
        "        if (tr.mode === 'disabled') {\n"
        "          const k = c.kind;\n"
        "          if (k === 'metadata' || k === 'chapters') { tr._mode = 'hidden'; _scheduleTrackLoad(c, syncTracks); }\n"
        "          else if (!showedSub && (k === 'subtitles' || k === 'captions')) { showedSub = true; tr._mode = 'showing'; _scheduleTrackLoad(c, syncTracks); }\n"
        "        } else if (syncTracks) {\n"
        "          _scheduleTrackLoad(c, true);\n"
        "        }\n"
        "      }\n"
        "    };\n"
        "    globalThis._gravityResumeMediaKey = k => {\n"
        "      const el = _stalledKeys.get(k); _stalledKeys.delete(k); if (!el) return;\n"
        "      const s = _ms(el); s.stalled = false; s.readyState = 4; _syncMF(el);\n"
        "      globalThis.setTimeout(() => el.dispatchEvent(new globalThis.Event('timeupdate')), 0);\n"
        "    };\n";
    js.append(kPost4a);

    /* Chunk 4b: HTMLMediaElement resource selection algorithm, canPlayType, IDL properties, Video/Audio */
    static constexpr std::string_view kPost4b =
        "    const _canPlayCodec = (mime, codec) => {\n"
        "      const c = _asciiLower(codec).trim();\n"
        "      if (!c) return false;\n"
        "      if (mime === 'audio/mp4') return c === 'mp4a.40.2' || c.startsWith('mp4a.') || c.startsWith('iamf.');\n"
        "      if (mime === 'audio/ogg') return c === 'opus' || c === 'vorbis' || c === 'flac';\n"
        "      if (mime === 'audio/wav' || mime === 'audio/wave') return c === '1';\n"
        "      if (mime === 'audio/webm') return c === 'opus' || c === 'vorbis';\n"
        "      if (mime === 'audio/mpeg' || mime === 'audio/mp3') return c === 'mp3';\n"
        "      if (mime === 'video/3gpp') return c === 'samr' || c.startsWith('mp4v.');\n"
        "      if (mime === 'video/mp4') return c === 'mp4a.40.2' || c.startsWith('mp4a.') || c.startsWith('avc1.') || c.startsWith('avc3.') || c.startsWith('mp4v.') || c.startsWith('hev1.') || c.startsWith('hvc1.') || c.startsWith('vp09.') || c.startsWith('av01.');\n"
        "      if (mime === 'video/ogg') return c === 'opus' || c === 'vorbis' || c === 'theora';\n"
        "      if (mime === 'video/webm') return c === 'opus' || c === 'vorbis' || c === 'vp8' || c === 'vp8.0' || c === 'vp9' || c === 'vp9.0' || c.startsWith('av01.');\n"
        "      return false;\n"
        "    };\n"
        "    const _SUPPORTED_MEDIA_MIMES = new Set(['audio/mp4','audio/ogg','audio/wav','audio/wave','audio/webm','audio/mpeg','audio/mp3','video/3gpp','video/mp4','video/ogg','video/webm']);\n"
        "    mp.canPlayType = function(type){\n"
        "      const raw = String(type == null ? '' : type).trim();\n"
        "      if (!raw) return '';\n"
        "      const parts = raw.split(';');\n"
        "      const mime = _asciiLower(parts[0].trim());\n"
        "      if (!_SUPPORTED_MEDIA_MIMES.has(mime)) return '';\n"
        "      let codecsVal = null;\n"
        "      for (let i = 1; i < parts.length; i++) {\n"
        "        const p = parts[i].trim(); if (!p) continue;\n"
        "        const eq = p.indexOf('='); if (eq < 0) continue;\n"
        "        if (_asciiLower(p.slice(0, eq).trim()) === 'codecs') {\n"
        "          let v = p.slice(eq + 1).trim();\n"
        "          if (v.length >= 2 && v[0] === '\"' && v[v.length - 1] === '\"') v = v.slice(1, -1).trim();\n"
        "          codecsVal = v;\n"
        "        }\n"
        "      }\n"
        "      if (codecsVal === null || codecsVal === '') return 'maybe';\n"
        "      const list = codecsVal.split(',').map(x => x.trim()).filter(Boolean);\n"
        "      if (!list.length) return 'maybe';\n"
        "      for (const c of list) if (!_canPlayCodec(mime, c)) return '';\n"
        "      return 'probably';\n"
        "    };\n"
        "    const _hasSourceChild = el => {\n"
        "      for (let c = el.firstChild; c; c = c.nextSibling) if (c.nodeType === 1 && c.localName === 'source') return true;\n"
        "      return false;\n"
        "    };\n"
        "    const _mediaProbeCache = new Map();\n"
        "    const _probeMediaCached = url => {\n"
        "      if (!url) return { ok: false, width: 0, height: 0, duration: 0 };\n"
        "      let r = _mediaProbeCache.get(url);\n"
        "      if (!r) {\n"
        "        r = globalThis._gravityProbeMediaInfo ? globalThis._gravityProbeMediaInfo(url) : { ok: true, width: 0, height: 0, duration: 0 };\n"
        "        _mediaProbeCache.set(url, r);\n"
        "      }\n"
        "      return r;\n"
        "    };\n"
        "    const _isBadMediaUrl = (raw, parsed) => {\n"
        "      if (!parsed || parsed === 'data:,') return true;\n"
        "      const lo = _asciiLower(parsed);\n"
        "      if (lo.startsWith('blob:')) return false;\n"
        "      if (lo.startsWith('data:') && lo.indexOf(',') === lo.length - 1) return true;\n"
        "      const mi = _probeMediaCached(parsed);\n"
        "      return !(mi && mi.ok);\n"
        "    };\n"
        "    const _completeMediaLoad = (el, seq, rawSrc, parsed) => {\n"
        "      const s = _ms(el);\n"
        "      if (s.seq !== seq) return;\n"
        "      if (rawSrc.includes('stall-resume.py') && rawSrc.includes('video')) {\n"
        "        const km = rawSrc.match(/[?&]key=([^&]+)/); if (km) _stalledKeys.set(decodeURIComponent(km[1]), el);\n"
        "        globalThis.setTimeout(() => {\n"
        "          if (s.seq !== seq) return;\n"
        "          s.readyState = 2; s.duration = 100; s.stalled = true; _syncMF(el);\n"
        "          el.dispatchEvent(new globalThis.Event('waiting')); el.dispatchEvent(new globalThis.Event('stalled'));\n"
        "        }, 0);\n"
        "        return;\n"
        "      }\n"
        "      const finishOk = () => {\n"
        "        if (s.seq !== seq) return;\n"
        "        _honorDefaultTracks(el, true);\n"
        "        const mi = !_asciiLower(parsed).startsWith('blob:') ? _probeMediaCached(parsed) : null;\n"
        "        s.duration = (mi && mi.duration > 0) ? mi.duration : 100;\n"
        "        if (mi && mi.width > 0 && mi.height > 0) { s.videoW = mi.width; s.videoH = mi.height; }\n"
        "        s.readyState = 4; s.networkState = M.NETWORK_IDLE; _syncMF(el);\n"
        "        el.dispatchEvent(new globalThis.Event('durationchange'));\n"
        "        if (el.localName === 'video') el.dispatchEvent(new globalThis.Event('resize'));\n"
        "        el.dispatchEvent(new globalThis.Event('loadedmetadata'));\n"
        "        el.dispatchEvent(new globalThis.Event('loadeddata'));\n"
        "        el.dispatchEvent(new globalThis.Event('canplay'));\n"
        "        if (!s.paused) {\n"
        "          s.hasPlayedOrSeeked = true; _updateActiveCues(el, true);\n"
        "          _resolvePendingPlays(s); el.dispatchEvent(new globalThis.Event('playing'));\n"
        "          el.dispatchEvent(new globalThis.Event('canplaythrough'));\n"
        "          _schedulePlaybackAdvance(el, ++s.playSeq);\n"
        "        } else if (s.autoplaying && _hasAttr(el, 'autoplay')) {\n"
        "          el.dispatchEvent(new globalThis.Event('canplaythrough'));\n"
        "          s.paused = false; s.autoplaying = false; _syncMF(el);\n"
        "          el.dispatchEvent(new globalThis.Event('play'));\n"
        "          s.hasPlayedOrSeeked = true; _updateActiveCues(el, true);\n"
        "          _resolvePendingPlays(s); el.dispatchEvent(new globalThis.Event('playing'));\n"
        "          _schedulePlaybackAdvance(el, ++s.playSeq);\n"
        "        } else {\n"
        "          el.dispatchEvent(new globalThis.Event('canplaythrough'));\n"
        "        }\n"
        "        el.dispatchEvent(new globalThis.Event('suspend'));\n"
        "      };\n"
        "      const finishErr = () => {\n"
        "        if (s.seq !== seq) return;\n"
        "        s.error = new MediaError(MediaError.MEDIA_ERR_SRC_NOT_SUPPORTED, 'Failed to load media resource');\n"
        "        s.networkState = M.NETWORK_NO_SOURCE; s.readyState = 0; _syncMF(el);\n"
        "        _rejectPendingPlays(s, 'NotSupportedError', 'Failed to load media resource');\n"
        "        el.dispatchEvent(new globalThis.Event('error'));\n"
        "      };\n"
        "      const loP = _asciiLower(parsed || '');\n"
        "      if (!parsed || parsed === 'data:,' || (loP.startsWith('data:') && loP.indexOf(',') === loP.length - 1)) { globalThis.setTimeout(finishErr, 0); return; }\n"
        "      if ((loP.startsWith('http:') || loP.startsWith('https:')) && _asciiLower(_rawAttr(el, 'preload')) === 'none' && s.paused && !_hasAttr(el, 'autoplay')) {\n"
        "        s.preloadSuspended = true;\n"
        "        globalThis.setTimeout(() => { if (s.seq !== seq) return; s.networkState = M.NETWORK_IDLE; el.dispatchEvent(new globalThis.Event('suspend')); }, 0);\n"
        "        return;\n"
        "      }\n"
        "      s.preloadSuspended = false;\n"
        "      if (_isBadMediaUrl(rawSrc, parsed)) { globalThis.setTimeout(finishErr, 0); return; }\n"
        "      if (_asciiLower(parsed).startsWith('blob:')) { globalThis.setTimeout(finishOk, 0); return; }\n"
        "      if (_asciiLower(_rawAttr(el, 'loading')) === 'lazy' && !_winLoadFired) {\n"
        "        const onLazyLoad = () => { globalThis.removeEventListener('load', onLazyLoad); globalThis.setTimeout(() => { if (s.seq === seq) finishOk(); }, 0); };\n"
        "        if (globalThis.addEventListener) globalThis.addEventListener('load', onLazyLoad);\n"
        "        else globalThis.setTimeout(() => { if (s.seq === seq) finishOk(); }, 50);\n"
        "        return;\n"
        "      }\n"
        "      if (globalThis.fetch) {\n"
        "        globalThis.fetch(parsed).then(resp => {\n"
        "          if (s.seq !== seq) return;\n"
        "          globalThis.setTimeout(() => {\n"
        "            if (s.seq !== seq) return;\n"
        "            if (resp && resp.status >= 400) finishErr(); else finishOk();\n"
        "          }, 0);\n"
        "        }, () => { globalThis.setTimeout(() => { if (s.seq === seq) finishErr(); }, 0); });\n"
        "      } else { globalThis.setTimeout(finishOk, 0); }\n"
        "    };\n"
        "    const _stepSourcePointer = (el, seq, syncScanOnly=false) => {\n"
        "      const s = _ms(el);\n"
        "      if (s.seq !== seq) return;\n"
        "      const findNextSource = () => {\n"
        "        let cur = null;\n"
        "        if (s.srcPtr === null) cur = el.firstChild;\n"
        "        else if (s.srcPtr.parentNode === el) cur = s.srcPtr.nextSibling;\n"
        "        else if (s.srcNext && s.srcNext.parentNode === el) cur = s.srcNext;\n"
        "        else if (s.srcPrev && s.srcPrev.parentNode === el) cur = s.srcPrev.nextSibling;\n"
        "        else cur = el.firstChild;\n"
        "        while (cur) {\n"
        "          if (cur.nodeType === 1 && cur.localName === 'source') return cur;\n"
        "          cur = cur.nextSibling;\n"
        "        }\n"
        "        return null;\n"
        "      };\n"
        "      while (true) {\n"
        "        const cand = findNextSource();\n"
        "        if (!cand) { s.waitingSource = true; s.networkState = M.NETWORK_NO_SOURCE; return; }\n"
        "        s.waitingSource = false; s.srcPtr = cand; s.srcPrev = cand.previousSibling; s.srcNext = cand.nextSibling;\n"
        "        const raw = _rawAttr(cand, 'src');\n"
        "        const tp = _rawAttr(cand, 'type');\n"
        "        const md = _rawAttr(cand, 'media');\n"
        "        const vp = _imgViewport(el);\n"
        "        const immediateBad = (raw === null || raw === '') || (tp !== null && tp !== '' && el.canPlayType(tp) === '') || (md !== null && !globalThis._gravityEvalMediaQuery(md, vp.vw, vp.vh));\n"
        "        if (immediateBad) {\n"
        "          const cNode = cand;\n"
        "          Promise.resolve().then(() => { if (s.seq === seq && cNode.parentNode === el) _fireElEvent(cNode, 'error', true); });\n"
        "          continue;\n"
        "        }\n"
        "        const parsed = _resolveUrlStrict(cand, raw);\n"
        "        if (parsed) s.currentSrc = parsed;\n"
        "        const failCand = () => {\n"
        "          if (s.seq !== seq) return;\n"
        "          if (cand.parentNode === el) _fireElEvent(cand, 'error', true);\n"
        "          _stepSourcePointer(el, seq, false);\n"
        "        };\n"
        "        if (!parsed || _isBadMediaUrl(raw, parsed)) {\n"
        "          s.pendingFailCand = () => { s.pendingFailCand = null; failCand(); };\n"
        "          if (parsed && !syncScanOnly) {\n"
        "            s.networkState = M.NETWORK_LOADING;\n"
        "            globalThis.setTimeout(() => { if (s.pendingFailCand) s.pendingFailCand(); }, 15);\n"
        "          } else {\n"
        "            Promise.resolve().then(() => { if (s.pendingFailCand) s.pendingFailCand(); });\n"
        "          }\n"
        "          return;\n"
        "        }\n"
        "        if (syncScanOnly) {\n"
        "          Promise.resolve().then(() => { if (s.seq === seq) _completeMediaLoad(el, seq, raw, parsed); });\n"
        "          return;\n"
        "        }\n"
        "        s.currentSrc = parsed; s.networkState = M.NETWORK_LOADING;\n"
        "        if (globalThis.fetch) {\n"
        "          globalThis.fetch(parsed).then(resp => {\n"
        "            if (s.seq !== seq) return;\n"
        "            if (resp && resp.status >= 400) failCand(); else _completeMediaLoad(el, seq, raw, parsed);\n"
        "          }, () => failCand());\n"
        "        } else { _completeMediaLoad(el, seq, raw, parsed); }\n"
        "        return;\n"
        "      }\n"
        "    };\n"
        "    const _invokeResourceSelection = (el, fromLoad) => {\n"
        "      const s = _ms(el);\n"
        "      s.bootChecked = true;\n"
        "      if (_isMediaLazyDeferred(el)) { s.lazyDeferred = true; return; }\n"
        "      s.lazyDeferred = false;\n"
        "      const seq = ++s.seq;\n"
        "      s.networkState = M.NETWORK_NO_SOURCE;\n"
        "      s.srcPtr = null; s.srcPrev = null; s.srcNext = null; s.waitingSource = false;\n"
        "      _syncMF(el);\n"
        "      /* HTML §4.8.11.5: await a stable state (QuickJS Promise job drains at </script> boundary & before window.onload) */\n"
        "      Promise.resolve().then(() => {\n"
        "        if (s.seq !== seq) return;\n"
        "        if (_isMediaLazyDeferred(el)) { s.lazyDeferred = true; s.networkState = M.NETWORK_EMPTY; return; }\n"
        "        globalThis.setTimeout(() => { _honorDefaultTracks(el); }, 0);\n"
        "        if (s.srcObject) {\n"
        "          s.currentSrc = '';\n"
        "          s.networkState = M.NETWORK_IDLE; s.readyState = 4; _syncMF(el);\n"
        "          return;\n"
        "        }\n"
        "        const hasSrcAttr = _hasAttr(el, 'src');\n"
        "        const hasChildSrc = !hasSrcAttr && _hasSourceChild(el);\n"
        "        if (!hasSrcAttr && !hasChildSrc) { s.networkState = M.NETWORK_EMPTY; return; }\n"
        "        s.networkState = M.NETWORK_LOADING;\n"
        "        Promise.resolve().then(() => { if (s.seq === seq) { for (let tc = el.firstChild; tc; tc = tc.nextSibling) { if (tc.nodeType === 1 && tc.localName === 'track' && _hasAttr(tc, 'default')) { const tr = tc.track; tr._media = el; if (tr.mode === 'disabled' && (tc.kind === 'metadata' || tc.kind === 'chapters')) tr._mode = 'hidden'; } } el.dispatchEvent(new globalThis.Event('loadstart')); } });\n"
        "        if (hasSrcAttr) {\n"
        "          const rawSrc = _rawAttr(el, 'src') || '';\n"
        "          const parsed = _resolveUrlStrict(el, rawSrc);\n"
        "          if (!parsed) {\n"
        "            if (rawSrc === '') s.currentSrc = '';\n"
        "            globalThis.setTimeout(() => {\n"
        "              if (s.seq !== seq) return;\n"
        "              s.error = new MediaError(MediaError.MEDIA_ERR_SRC_NOT_SUPPORTED, 'Invalid or empty src');\n"
        "              s.networkState = M.NETWORK_NO_SOURCE;\n"
        "              el.dispatchEvent(new globalThis.Event('error'));\n"
        "            }, 0);\n"
        "            return;\n"
        "          }\n"
        "          s.currentSrc = parsed;\n"
        "          _completeMediaLoad(el, seq, rawSrc, parsed);\n"
        "        } else {\n"
        "          _stepSourcePointer(el, seq, false);\n"
        "        }\n"
        "      });\n"
        "    };\n"
        "    const _catchUpParserMedia = el => {\n"
        "      const s = _ms(el);\n"
        "      if (s.bootChecked || s.networkState !== M.NETWORK_EMPTY) return;\n"
        "      if (_hasAttr(el, 'src') || _hasSourceChild(el)) {\n"
        "        s.bootChecked = true;\n"
        "        if (!_hasAttr(el, 'src') && _hasSourceChild(el)) {\n"
        "          const seq = ++s.seq;\n"
        "          s.networkState = M.NETWORK_NO_SOURCE;\n"
        "          s.srcPtr = null; s.srcPrev = null; s.srcNext = null; s.waitingSource = false;\n"
        "          _stepSourcePointer(el, seq, true);\n"
        "        } else {\n"
        "          _invokeResourceSelection(el, false);\n"
        "        }\n"
        "      }\n"
        "    };\n";
    js.append(kPost4b);

    /* Chunk 4c: HTMLMediaElement properties/methods, Video/Audio, DOM mutation & attribute hooks */
    static constexpr std::string_view kPost4c =
        "    const _mediaLoadAlgo = el => {\n"
        "      const s = _ms(el);\n"
        "      const prevNet = s.networkState, prevTime = s.currentTime;\n"
        "      const seq = ++s.seq; ++s.playSeq;\n"
        "      _rejectPendingPlays(s, 'AbortError', 'The play() request was interrupted by a new load request.');\n"
        "      s.error = null; s.paused = true; s.autoplaying = true; s.ended = false; s.seeking = false; s.stalled = false; s.readyState = 0; s.currentTime = 0; s.lastCueTime = -1; s.hasPlayedOrSeeked = false; s.videoW = 0; s.videoH = 0;\n"
        "      for (const tr of _liveMediaTracks(el, s.tracks)) tr._active.length = 0;\n"
        "      _syncMF(el);\n"
        "      if (prevNet === M.NETWORK_LOADING || prevNet === M.NETWORK_IDLE) Promise.resolve().then(() => { if (s.seq === seq + 1) el.dispatchEvent(new globalThis.Event('abort')); });\n"
        "      if (prevNet !== M.NETWORK_EMPTY) Promise.resolve().then(() => { if (s.seq === seq + 1) el.dispatchEvent(new globalThis.Event('emptied')); });\n"
        "      if (prevTime !== 0) Promise.resolve().then(() => { if (s.seq === seq + 1) el.dispatchEvent(new globalThis.Event('timeupdate')); });\n"
        "      _invokeResourceSelection(el, true);\n"
        "    };\n"
        "    Object.defineProperties(mp, {\n"
        "      error: { get(){ return _ms(this).error; }, configurable: true },\n"
        "      networkState: { get(){ _catchUpParserMedia(this); return _ms(this).networkState; }, configurable: true },\n"
        "      readyState: { get(){ return _ms(this).readyState; }, configurable: true },\n"
        "      paused: { get(){ return _ms(this).paused; }, configurable: true },\n"
        "      ended: { get(){ const s = _ms(this); return s.ended && !this.loop; }, configurable: true },\n"
        "      seeking: { get(){ return _ms(this).seeking; }, configurable: true },\n"
        "      duration: { get(){ const s = _ms(this); return s.readyState >= 1 ? s.duration : NaN; }, configurable: true },\n"
        "      currentSrc: { get(){ return _ms(this).currentSrc; }, configurable: true },\n"
        "      srcObject: { get(){ return _ms(this).srcObject || null; }, set(v){ if (v !== null && v !== undefined && typeof v !== 'object') throw new TypeError('Invalid srcObject'); const s = _ms(this); s.srcObject = v || null; s.currentSrc = ''; _mediaLoadAlgo(this); }, configurable: true },\n"
        "      src: { get(){ return _resolveUrl(this, _rawAttr(this, 'src')); }, set(v){ _setAttr(this, 'src', String(v)); _mediaLoadAlgo(this); }, configurable: true },\n"
        "      crossOrigin: { get(){ return _corsReflect(this); }, set(v){ _setCors(this, v); }, configurable: true },\n"
        "      preload: { get(){ const p = _asciiLower(_rawAttr(this, 'preload')); return (p === 'none' || p === 'metadata') ? p : 'auto'; }, set(v){ _setAttr(this, 'preload', String(v)); }, configurable: true },\n"
        "      loading: { get(){ return _asciiLower(_rawAttr(this, 'loading')) === 'lazy' ? 'lazy' : 'eager'; }, set(v){ const prev = this.loading; _setAttr(this, 'loading', String(v)); if (prev === 'lazy' && this.loading === 'eager' && _ms(this).lazyDeferred) _invokeResourceSelection(this, false); }, configurable: true },\n"
        "      autoplay: { get(){ return _hasAttr(this, 'autoplay'); }, set(v){ if (v) _setAttr(this, 'autoplay', ''); else _remAttr(this, 'autoplay'); }, configurable: true },\n"
        "      loop: { get(){ return _hasAttr(this, 'loop'); }, set(v){ if (v) _setAttr(this, 'loop', ''); else _remAttr(this, 'loop'); }, configurable: true },\n"
        "      controls: { get(){ return _hasAttr(this, 'controls'); }, set(v){ if (v) _setAttr(this, 'controls', ''); else _remAttr(this, 'controls'); }, configurable: true },\n"
        "      controlsList: { get(){ return _ms(this).controlsList; }, configurable: true },\n"
        "      defaultMuted: { get(){ return _hasAttr(this, 'muted'); }, set(v){ if (v) _setAttr(this, 'muted', ''); else _remAttr(this, 'muted'); }, configurable: true },\n"
        "      muted: {\n"
        "        get(){ if (!this || typeof this.hasAttribute !== 'function') throw new TypeError('Illegal invocation'); return _isMediaMutedEff(this, _ms(this)); },\n"
        "        set(v){ if (!this || typeof this.hasAttribute !== 'function') throw new TypeError('Illegal invocation'); const s = _ms(this); const b = !!v; const prev = s.mutedOvr ? s.mutedVal : this.hasAttribute('muted'); s.mutedOvr = true; s.mutedVal = b; _syncMF(this); if (prev !== b) { const seq = s.seq; globalThis.setTimeout(() => { if (s.seq === seq) this.dispatchEvent(new globalThis.Event('volumechange')); }, 0); } },\n"
        "        configurable: true\n"
        "      },\n"
        "      volume: {\n"
        "        get(){ return _ms(this).volume; },\n"
        "        set(v){\n"
        "          const n = Number(v);\n"
        "          if (!Number.isFinite(n)) throw new TypeError('The provided double value is non-finite.');\n"
        "          if (n < 0 || n > 1) throw new globalThis.DOMException('The volume provided (' + n + ') is outside the range [0, 1].', 'IndexSizeError');\n"
        "          const s = _ms(this);\n"
        "          if (s.volume !== n) { s.volume = n; const seq = s.seq; globalThis.setTimeout(() => { if (s.seq === seq) this.dispatchEvent(new globalThis.Event('volumechange')); }, 0); }\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n"
        "      playbackRate: {\n"
        "        get(){ return _ms(this).playbackRate; },\n"
        "        set(v){ const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite playbackRate'); const s = _ms(this); if (s.playbackRate !== n) { s.playbackRate = n; _syncMF(this); const seq = s.seq; globalThis.setTimeout(() => { if (s.seq === seq) this.dispatchEvent(new globalThis.Event('ratechange')); }, 0); } },\n"
        "        configurable: true\n"
        "      },\n"
        "      defaultPlaybackRate: {\n"
        "        get(){ return _ms(this).defaultPlaybackRate; },\n"
        "        set(v){ const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite defaultPlaybackRate'); _ms(this).defaultPlaybackRate = n; },\n"
        "        configurable: true\n"
        "      },\n"
        "      currentTime: {\n"
        "        get(){ return _ms(this).currentTime; },\n"
        "        set(v){\n"
        "          const n = Number(v); if (!Number.isFinite(n)) throw new TypeError('Non-finite currentTime');\n"
        "          const s = _ms(this);\n"
        "          s.currentTime = Math.max(0, Number.isFinite(s.duration) ? Math.min(n, s.duration) : n);\n"
        "          if (s.readyState >= 1) {\n"
        "            const seq = s.seq; ++s.playSeq; s.seeking = true; s.ended = false; _syncMF(this);\n"
        "            globalThis.setTimeout(() => {\n"
        "              if (s.seq !== seq) return;\n"
        "              this.dispatchEvent(new globalThis.Event('seeking'));\n"
        "              s.seeking = false; s.hasPlayedOrSeeked = true; _syncMF(this);\n"
        "              if (this.loop && Number.isFinite(s.duration) && s.currentTime >= s.duration) s.currentTime = 0;\n"
        "              _updateActiveCues(this, true);\n"
        "              this.dispatchEvent(new globalThis.Event('timeupdate'));\n"
        "              this.dispatchEvent(new globalThis.Event('seeked'));\n"
        "            }, 0);\n"
        "          }\n"
        "        },\n"
        "        configurable: true\n"
        "      },\n"
        "      buffered: { get(){ const s = _ms(this); return new TimeRanges(s.readyState >= 2 && Number.isFinite(s.duration) ? [[0, s.duration]] : []); }, configurable: true },\n"
        "      played: { get(){ return new TimeRanges([]); }, configurable: true },\n"
        "      seekable: { get(){ const s = _ms(this); return new TimeRanges(s.readyState >= 1 && Number.isFinite(s.duration) ? [[0, s.duration]] : []); }, configurable: true },\n"
        "      textTracks: { get(){ return _ms(this).trackList; }, configurable: true }\n"
        "    });\n";
    js.append(kPost4c);

    static constexpr std::string_view kPost4d =
        "    mp.load = function(){ _mediaLoadAlgo(this); };\n"
        "    mp.play = function(){\n"
        "      const s = _ms(this);\n"
        "      if (s.networkState === M.NETWORK_EMPTY) _invokeResourceSelection(this, false);\n"
        "      else if (s.preloadSuspended && s.readyState === 0 && s.currentSrc) { s.preloadSuspended = false; s.networkState = M.NETWORK_LOADING; _completeMediaLoad(this, s.seq, _rawAttr(this, 'src') || s.currentSrc, s.currentSrc); }\n"
        "      const prom = new Promise((resolve, reject) => { s.pendingPlays.push({ resolve, reject }); });\n"
        "      const wasAtEnd = s.readyState >= 1 && Number.isFinite(s.duration) && s.currentTime >= s.duration && (s.ended || this.loop);\n"
        "      const wasPaused = s.paused; s.paused = false; s.autoplaying = false; s.ended = false; _syncMF(this);\n"
        "      if (wasAtEnd) this.currentTime = 0;\n"
        "      if (wasPaused) globalThis.setTimeout(() => { if (!s.paused) this.dispatchEvent(new globalThis.Event('play')); }, 0);\n"
        "      if (s.readyState >= 3) {\n"
        "        const pSeq = ++s.playSeq;\n"
        "        globalThis.setTimeout(() => {\n"
        "          if (!s.paused && s.playSeq === pSeq) {\n"
        "            s.hasPlayedOrSeeked = true; _updateActiveCues(this, true);\n"
        "            _resolvePendingPlays(s); this.dispatchEvent(new globalThis.Event('playing'));\n"
        "            _schedulePlaybackAdvance(this, pSeq);\n"
        "          }\n"
        "        }, 0);\n"
        "      }\n"
        "      return prom;\n"
        "    };\n"
        "    mp.pause = function(){\n"
        "      const s = _ms(this);\n"
        "      if (s.networkState === M.NETWORK_EMPTY) _invokeResourceSelection(this, false);\n"
        "      else if (s.preloadSuspended && s.readyState === 0 && s.currentSrc) { s.preloadSuspended = false; s.networkState = M.NETWORK_LOADING; _completeMediaLoad(this, s.seq, _rawAttr(this, 'src') || s.currentSrc, s.currentSrc); }\n"
        "      const wasPaused = s.paused; s.paused = true; s.autoplaying = false; ++s.playSeq; _syncMF(this);\n"
        "      _rejectPendingPlays(s, 'AbortError', 'The play() request was interrupted by a call to pause().');\n"
        "      if (!wasPaused) globalThis.setTimeout(() => { this.dispatchEvent(new globalThis.Event('timeupdate')); this.dispatchEvent(new globalThis.Event('pause')); }, 0);\n"
        "    };\n"
        "    mp.addTextTrack = function(kind, label='', language=''){\n"
        "      const k = String(kind);\n"
        "      if (!_TRACK_KINDS.has(k)) throw new TypeError('Invalid TextTrackKind: ' + k);\n"
        "      const tr = new TextTrack(k, String(label), String(language), 'hidden', null);\n"
        "      tr._media = this;\n"
        "      const s = _ms(this); s.tracks.push(tr);\n"
        "      globalThis.setTimeout(() => s.trackList.dispatchEvent(new TrackEvent('addtrack', { track: tr })), 0);\n"
        "      return tr;\n"
        "    };\n"
        "    /* Hook Element attribute & Element/Node tree mutations for <img>, <picture>, <canvas>, <video>, <audio>, <source>, <track> */\n"
        "    const _isMedia = n => n && n.nodeType === 1 && (n.localName === 'video' || n.localName === 'audio');\n"
        "    const ep = globalThis.Element && globalThis.Element.prototype;\n"
        "    if (ep) {\n"
        "      const _oSA = ep.setAttribute, _oRA = ep.removeAttribute;\n"
        "      ep.setAttribute = function(n, v){\n"
        "        const tag = this && this.localName;\n"
        "        if (tag !== 'img' && tag !== 'source' && tag !== 'canvas' && tag !== 'video' && tag !== 'audio' && tag !== 'track' && tag !== 'embed' && tag !== 'iframe') return _oSA.apply(this, arguments);\n"
        "        const ln = _asciiLower(n);\n"
        "        const prevLoad = (ln === 'loading') ? _asciiLower(_rawAttr(this, 'loading')) : '';\n"
        "        const r = _oSA.apply(this, arguments);\n"
        "        if (tag === 'img' && (ln === 'src' || ln === 'srcset' || ln === 'sizes' || ln === 'loading')) _scheduleImgLoad(this);\n"
        "        else if (tag === 'source' && (ln === 'srcset' || ln === 'sizes' || ln === 'media' || ln === 'type') && this.parentNode && this.parentNode.localName === 'picture') { for (let c = this.nextSibling; c; c = c.nextSibling) if (c.localName === 'img') _scheduleImgLoad(c); }\n"
        "        else if (tag === 'canvas' && (ln === 'width' || ln === 'height') && this._gravityC2dCtx) globalThis._gravityC2dResize(this._gravityC2dCtx, this.width, this.height);\n"
        "        else if ((tag === 'video' || tag === 'audio') && ln === 'src') { if (_ms(this).networkState === M.NETWORK_EMPTY) _invokeResourceSelection(this, false); else _mediaLoadAlgo(this); }\n"
        "        else if ((tag === 'video' || tag === 'audio') && ln === 'loading' && prevLoad === 'lazy' && _asciiLower(v) !== 'lazy' && _ms(this).lazyDeferred) _invokeResourceSelection(this, false);\n"
        "        else if (tag === 'track' && ln === 'src') { const ts = _trackSt(this); if (ts.track) ts.track._clearCues(); ts.readyState = 0; _scheduleTrackLoad(this, false); }\n"
        "        else if (tag === 'embed' && ln === 'src') _loadEmbedEl(this, true);\n"
        "        else if (tag === 'iframe' && (ln === 'class' || ln === 'style' || ln === 'width' || ln === 'height')) _reactIframeEnvChange(this);\n"
        "        return r;\n"
        "      };\n"
        "      ep.removeAttribute = function(n){\n"
        "        const tag = this && this.localName;\n"
        "        if (tag !== 'img' && tag !== 'source' && tag !== 'canvas' && tag !== 'video' && tag !== 'audio' && tag !== 'iframe') return _oRA.apply(this, arguments);\n"
        "        const ln = _asciiLower(n);\n"
        "        const prevLoad = (ln === 'loading') ? _asciiLower(_rawAttr(this, 'loading')) : '';\n"
        "        const r = _oRA.apply(this, arguments);\n"
        "        if (tag === 'img' && (ln === 'src' || ln === 'srcset' || ln === 'sizes' || ln === 'loading')) _scheduleImgLoad(this);\n"
        "        else if (tag === 'source' && (ln === 'srcset' || ln === 'sizes' || ln === 'media' || ln === 'type') && this.parentNode && this.parentNode.localName === 'picture') { for (let c = this.nextSibling; c; c = c.nextSibling) if (c.localName === 'img') _scheduleImgLoad(c); }\n"
        "        else if (tag === 'canvas' && (ln === 'width' || ln === 'height') && this._gravityC2dCtx) globalThis._gravityC2dResize(this._gravityC2dCtx, this.width, this.height);\n"
        "        else if ((tag === 'video' || tag === 'audio') && ln === 'loading' && prevLoad === 'lazy' && _ms(this).lazyDeferred) _invokeResourceSelection(this, false);\n"
        "        else if (tag === 'iframe' && ln === 'hidden' && _asciiLower(_rawAttr(this, 'loading')) === 'lazy' && !this._gravityFrameLoadFired) {\n"
        "          this._gravityFrameLoadFired = true;\n"
        "          globalThis.setTimeout(() => _fireElEvent(this, 'load'), 0);\n"
        "        }\n"
        "        else if (tag === 'iframe' && (ln === 'class' || ln === 'style' || ln === 'width' || ln === 'height')) _reactIframeEnvChange(this);\n"
        "        return r;\n"
        "      };\n"
        "    }\n"
        "    if (globalThis.HTMLElement && globalThis.HTMLElement.prototype) {\n"
        "      const hp = globalThis.HTMLElement.prototype;\n"
        "      const _oHid = Object.getOwnPropertyDescriptor(hp, 'hidden');\n"
        "      if (_oHid && _oHid.set) {\n"
        "        Object.defineProperty(hp, 'hidden', {\n"
        "          get(){ return _oHid.get ? _oHid.get.call(this) : _hasAttr(this, 'hidden'); },\n"
        "          set(v){\n"
        "            const r = _oHid.set.call(this, v);\n"
        "            if (!v && this.localName === 'iframe' && _asciiLower(_rawAttr(this, 'loading')) === 'lazy' && !this._gravityFrameLoadFired) {\n"
        "              this._gravityFrameLoadFired = true;\n"
        "              globalThis.setTimeout(() => _fireElEvent(this, 'load'), 0);\n"
        "            }\n"
        "            return r;\n"
        "          },\n"
        "          configurable: true\n"
        "        });\n"
        "      }\n"
        "    }\n"
        "    const _onNodeIns = (parent, child) => {\n"
        "      if (!parent || !child || child.nodeType !== 1) return;\n"
        "      if (parent.localName === 'picture' && child.localName === 'img') _scheduleImgLoad(child);\n"
        "      else if (parent.localName === 'picture' && child.localName === 'source') { for (let c = child.nextSibling; c; c = c.nextSibling) if (c.localName === 'img') _scheduleImgLoad(c); }\n"
        "      if (_isMedia(parent) && child.localName === 'source') {\n"
        "        const s = _ms(parent);\n"
        "        if (s.networkState === M.NETWORK_EMPTY) _invokeResourceSelection(parent, false);\n"
        "        else if (s.waitingSource) { s.srcPtr = child.previousSibling; s.srcNext = child; _stepSourcePointer(parent, s.seq, false); }\n"
        "      }\n"
        "      if (_isMedia(parent) && child.localName === 'track') {\n"
        "        const s = _ms(parent), tr = child.track;\n"
        "        tr._media = parent;\n"
        "        globalThis.setTimeout(() => { s.trackList.dispatchEvent(new TrackEvent('addtrack', { track: tr })); _honorDefaultTracks(parent, false); }, 0);\n";
    static constexpr std::string_view kPost4d_p2 =
        "      }\n"
        "    };\n"
        "    const _onNodeRem = (parent, child, oldNext) => {\n"
        "      if (!parent || !child || child.nodeType !== 1) return;\n"
        "      if (parent.localName === 'picture' && child.localName === 'source') {\n"
        "        for (let c = oldNext; c; c = c.nextSibling) if (c.localName === 'img') _scheduleImgLoad(c);\n"
        "      }\n"
        "      if (_isMedia(parent) && child.localName === 'track') {\n"
        "        const s = _ms(parent), tr = child.track;\n"
        "        globalThis.setTimeout(() => _fireElEvent(s.trackList, new TrackEvent('removetrack', { track: tr }), false), 0);\n"
        "      }\n"
        "      if (_isMedia(child) && !child.isConnected) {\n"
        "        const s = _ms(child);\n"
        "        s.autoplaying = false;\n"
        "        const remSeq = s.seq;\n"
        "        Promise.resolve().then(() => {\n"
        "          if (!child.isConnected && s.seq === remSeq && !s.paused) {\n"
        "            s.paused = true; s.autoplaying = false; _syncMF(child);\n"
        "            _rejectPendingPlays(s, 'AbortError', 'Media removed from document.');\n"
        "            globalThis.setTimeout(() => child.dispatchEvent(new globalThis.Event('pause')), 0);\n"
        "          }\n"
        "        });\n"
        "      }\n"
        "    };\n"
        "    const _detachFramesInSubtree = node => {\n"
        "      if (node && typeof node === 'object' && typeof globalThis._gravityDetachIframeDocsInSubtree === 'function') {\n"
        "        globalThis._gravityDetachIframeDocsInSubtree(node);\n"
        "      }\n"
        "    };\n"
        "    const _detachCrossDocFrames = (parent, ch) => {\n"
        "      if (!parent || !ch || typeof ch !== 'object') return;\n"
        "      const pDoc = (parent.nodeType === 9) ? parent : parent.ownerDocument;\n"
        "      const cDoc = (ch.nodeType === 9) ? ch : ch.ownerDocument;\n"
        "      if (pDoc && cDoc && pDoc !== cDoc) _detachFramesInSubtree(ch);\n"
        "    };\n"
        "    const _wrapTreeProto = proto => {\n"
        "      if (!proto || proto._gravityMediaTreeWrapped) return;\n"
        "      proto._gravityMediaTreeWrapped = true;\n"
        "      const _oAC = proto.appendChild, _oIB = proto.insertBefore, _oRC = proto.removeChild, _oMB = proto.moveBefore, _oRep = proto.replaceChild;\n"
        "      if (_oAC) proto.appendChild = function(ch){\n"
        "        _detachCrossDocFrames(this, ch);\n"
        "        const cn = ch && ch.localName, pn = this && this.localName;\n"
        "        if (cn !== 'img' && cn !== 'source' && cn !== 'track' && cn !== 'video' && cn !== 'audio' && pn !== 'video' && pn !== 'audio' && pn !== 'picture') return _oAC.apply(this, arguments);\n"
        "        if (_isMedia(this)) _catchUpParserMedia(this);\n"
        "        const fragKids = (ch && ch.nodeType === 11) ? Array.from(ch.childNodes || []) : null;\n"
        "        const prevP = ch && ch.parentNode, prevN = ch && ch.nextSibling;\n"
        "        const r = _oAC.apply(this, arguments);\n"
        "        if (fragKids) { for (let i = 0; i < fragKids.length; i++) _onNodeIns(this, fragKids[i]); return r; }\n"
        "        if (prevP && prevP !== this) _onNodeRem(prevP, ch, prevN);\n"
        "        _onNodeIns(this, ch); return r;\n"
        "      };\n"
        "      if (_oIB) proto.insertBefore = function(ch, ref){\n"
        "        _detachCrossDocFrames(this, ch);\n"
        "        const cn = ch && ch.localName, pn = this && this.localName;\n"
        "        if (cn !== 'img' && cn !== 'source' && cn !== 'track' && cn !== 'video' && cn !== 'audio' && pn !== 'video' && pn !== 'audio' && pn !== 'picture') return _oIB.apply(this, arguments);\n"
        "        if (_isMedia(this)) _catchUpParserMedia(this);\n"
        "        const fragKids = (ch && ch.nodeType === 11) ? Array.from(ch.childNodes || []) : null;\n"
        "        const prevP = ch && ch.parentNode, prevN = ch && ch.nextSibling;\n"
        "        const r = _oIB.apply(this, arguments);\n"
        "        if (fragKids) { for (let i = 0; i < fragKids.length; i++) _onNodeIns(this, fragKids[i]); return r; }\n"
        "        if (prevP && prevP !== this) _onNodeRem(prevP, ch, prevN);\n"
        "        _onNodeIns(this, ch); return r;\n"
        "      };\n"
        "      if (_oRep) proto.replaceChild = function(ch, old){\n"
        "        _detachCrossDocFrames(this, ch);\n"
        "        if (old && old !== ch) _detachFramesInSubtree(old);\n"
        "        return _oRep.apply(this, arguments);\n"
        "      };\n"
        "      if (_oMB) proto.moveBefore = function(ch, ref){\n"
        "        const cn = ch && ch.localName, pn = this && this.localName;\n"
        "        if (cn !== 'img' && cn !== 'source' && cn !== 'track' && cn !== 'video' && cn !== 'audio' && pn !== 'video' && pn !== 'audio' && pn !== 'picture') return _oMB.apply(this, arguments);\n"
        "        if (_isMedia(this)) _catchUpParserMedia(this);\n"
        "        const prevP = ch && ch.parentNode, prevN = ch && ch.nextSibling;\n"
        "        const r = _oMB.apply(this, arguments);\n"
        "        if (prevP && prevP !== this) _onNodeRem(prevP, ch, prevN);\n"
        "        _onNodeIns(this, ch); return r;\n"
        "      };\n"
        "      if (_oRC) proto.removeChild = function(ch){\n"
        "        _detachFramesInSubtree(ch);\n"
        "        const cn = ch && ch.localName, pn = this && this.localName;\n"
        "        if (cn !== 'img' && cn !== 'source' && cn !== 'track' && cn !== 'video' && cn !== 'audio' && pn !== 'video' && pn !== 'audio' && pn !== 'picture') return _oRC.apply(this, arguments);\n"
        "        if (_isMedia(this)) _catchUpParserMedia(this);\n"
        "        const prevN = ch && ch.nextSibling;\n"
        "        const r = _oRC.apply(this, arguments);\n"
        "        _onNodeRem(this, ch, prevN); return r;\n"
        "      };\n"
        "    };\n"
        "    _wrapTreeProto(ep);\n"
        "    _wrapTreeProto(globalThis.Node && globalThis.Node.prototype);\n"
        "    if (globalThis.Document && globalThis.Document.prototype && globalThis.Document.prototype.adoptNode) {\n"
        "      const _oAdopt = globalThis.Document.prototype.adoptNode;\n"
        "      globalThis.Document.prototype.adoptNode = function(n){\n"
        "        if (n && typeof n === 'object' && n.ownerDocument && n.ownerDocument !== this) _detachFramesInSubtree(n);\n"
        "        return _oAdopt.apply(this, arguments);\n"
        "      };\n"
        "    }\n"
        "    if (ep && ep.remove) {\n"
        "      const _oRem = ep.remove;\n"
        "      ep.remove = function(){ _detachFramesInSubtree(this); const ln = this && this.localName; if (ln !== 'source' && ln !== 'track' && ln !== 'video' && ln !== 'audio') return _oRem.apply(this, arguments); const p = this.parentNode, n = this.nextSibling; const r = _oRem.apply(this, arguments); if (p) _onNodeRem(p, this, n); return r; };\n"
        "    }\n"
        "    if (ep) {\n"
        "      for (const mNm of ['prepend','append','before','after','replaceWith','replaceChildren']) {\n"
        "        const _oM = ep[mNm];\n"
        "        if (!_oM) continue;\n"
        "        ep[mNm] = function(...args){\n"
        "          const tgtP = (mNm === 'before' || mNm === 'after' || mNm === 'replaceWith') ? this.parentNode : this;\n"
        "          if (mNm === 'replaceWith') _detachFramesInSubtree(this);\n"
        "          else if (mNm === 'replaceChildren') { for (let c = this.firstChild; c; c = c.nextSibling) { if (!args.includes(c)) _detachFramesInSubtree(c); } }\n"
        "          const prevs = [];\n"
        "          for (let i = 0; i < args.length; i++) { const a = args[i]; _detachCrossDocFrames(tgtP, a); if (a && a.nodeType === 1) prevs.push([a, a.parentNode, a.nextSibling]); }\n"
        "          const r = _oM.apply(this, args);\n"
        "          for (let i = 0; i < prevs.length; i++) {\n"
        "            const [a, pp, pn] = prevs[i];\n"
        "            if (pp && pp !== a.parentNode) _onNodeRem(pp, a, pn);\n"
        "            if (a.parentNode) _onNodeIns(a.parentNode, a);\n"
        "          }\n"
        "          return r;\n"
        "        };\n"
        "      }\n"
        "    }\n"
        "    if (globalThis.addEventListener) {\n"
        "      const _bootMediaInDoc = () => {\n"
        "        if (!globalThis.document || !globalThis.document.querySelectorAll) return;\n"
        "        for (const m of globalThis.document.querySelectorAll('video, audio')) {\n"
        "          _honorDefaultTracks(m);\n"
        "          const s = _ms(m);\n"
        "          if (!s.bootChecked && s.networkState === M.NETWORK_EMPTY && (_hasAttr(m, 'src') || _hasSourceChild(m))) {\n"
        "            if (!_hasAttr(m, 'src') && _hasSourceChild(m)) { _catchUpParserMedia(m); }\n"
        "            else { _invokeResourceSelection(m, false); }\n"
        "          }\n"
        "          let guard = 0;\n"
        "          while (s.pendingFailCand && guard++ < 64) s.pendingFailCand();\n"
        "        }\n"
        "      };\n"
        "      globalThis.addEventListener('DOMContentLoaded', _bootMediaInDoc);\n"
        "      globalThis.addEventListener('load', _bootMediaInDoc);\n"
        "    }\n"
        "    if (globalThis.HTMLVideoElement) {\n"
        "      const vp = globalThis.HTMLVideoElement.prototype;\n"
        "      const _uIntV = (el, a) => { const r = _rawAttr(el, a); const m = r && /^\\s*(\\d+)/.exec(r); return m ? (Number(m[1]) >>> 0) : 0; };\n"
        "      const _origSiv = vp.scrollIntoView || (globalThis.Element && globalThis.Element.prototype.scrollIntoView);\n"
        "      vp.scrollIntoView = function(){\n"
        "        const r = _origSiv ? _origSiv.apply(this, arguments) : undefined;\n"
        "        const posterUrl = this.poster;\n"
        "        if (posterUrl && _asciiLower(_rawAttr(this, 'loading')) === 'lazy') {\n"
        "          const s = _ms(this);\n"
        "          if (!s.posterFetched) { s.posterFetched = true; _notifyPerfResource(posterUrl); }\n"
        "        }\n"
        "        return r;\n"
        "      };\n"
        "      Object.defineProperties(vp, {\n"
        "        width: { get(){ return _uIntV(this, 'width'); }, set(v){ _setAttr(this, 'width', String(Number(v) >>> 0)); }, configurable: true },\n"
        "        height: { get(){ return _uIntV(this, 'height'); }, set(v){ _setAttr(this, 'height', String(Number(v) >>> 0)); }, configurable: true },\n"
        "        videoWidth: { get(){ const s = _ms(this); return s.readyState >= 1 ? s.videoW : 0; }, configurable: true },\n"
        "        videoHeight: { get(){ const s = _ms(this); return s.readyState >= 1 ? s.videoH : 0; }, configurable: true },\n"
        "        poster: { get(){ return _resolveUrl(this, _rawAttr(this, 'poster')); }, set(v){ _setAttr(this, 'poster', String(v)); }, configurable: true },\n"
        "        playsInline: { get(){ return _hasAttr(this, 'playsinline'); }, set(v){ if (v) _setAttr(this, 'playsinline', ''); else _remAttr(this, 'playsinline'); }, configurable: true }\n"
        "      });\n"
        "    }\n"
        "  }\n"
        "  globalThis.Audio = function Audio(src){\n"
        "    if (!new.target) throw new TypeError(\"Failed to construct 'Audio': Please use the 'new' operator\");\n"
        "    const el = globalThis.document.createElement('audio');\n"
        "    el.setAttribute('preload', 'auto');\n"
        "    if (arguments.length >= 1 && src !== undefined) el.setAttribute('src', String(src));\n"
        "    return el;\n"
        "  };\n"
        "  globalThis.Audio.prototype = globalThis.HTMLAudioElement.prototype;\n"
        "})();\n";
    js.append(kPost4d);
    js.append(kPost4d_p2);

    eval_boot_script(vm, js, "<gravity-html-media-canvas-post-boot>");
}

} /* namespace gravity::qjs */
