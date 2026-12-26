/*
 * Software H.264 ('avc1') VideoToolbox encoder backed by OpenH264 (BSD-2-Clause).
 *
 * iOS 16.5 ships no software H.264 encoder (H264SW.videocodec's _VCPAVCRegisterEncoder
 * is an empty stub). This implements a CoreMedia derived object for VTVideoEncoderGetClassID()
 * and registers it with VTRegisterVideoEncoderWithInfo('avc1', ...) inside mediaserverd,
 * enabling stock Camera.app / AVAssetWriter / BWVideoCompressorNode to record H.264 .MOV video.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
void hakios_register_h264_encoder(void);
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "codec_api.h"


static void
hsay(const char *fmt, ...)
{
	char line[320];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 1) {
		n = (int)sizeof(line) - 1;
	}
	write(2, line, (size_t)n);
}

/* ---- CoreMedia / VideoToolbox SPI resolved from VideoToolbox ---- */

typedef struct OpaqueCMBaseObject *VTCMBaseObjectRef;
typedef void *VTEncoderSessionRef;
typedef void *VTVideoEncoderRef;

typedef struct {
	size_t version;
	size_t derived_storage_size;
	void *reserved;
	void (*invalidate)(VTCMBaseObjectRef obj);
	void (*finalize)(VTCMBaseObjectRef obj);
	CFStringRef (*copy_debug_description)(VTCMBaseObjectRef obj);
	OSStatus (*copy_property)(VTCMBaseObjectRef obj, CFStringRef key, CFAllocatorRef allocator, void *value_out);
	OSStatus (*set_property)(VTCMBaseObjectRef obj, CFStringRef key, CFTypeRef value);
	void *reserved_a;
	void *reserved_b;
	void *reserved_c;
} VTBaseClassVTable;

/* Verified against iOS 16.5 (20F66) VideoToolbox & VCPHEVC.videocodec:
 * version = 3 tells VideoToolbox optional slots through +0x80 exist (e.g.
 * PrepareToEncodeFrames reads +0x28/+0x38, CopySerializableProperties +0x30,
 * DistributedCompression +0x78/+0x80), so unused slots MUST be zero-padded! */
typedef struct {
	size_t version; /* 3 */
	OSStatus (*begin_session)(VTVideoEncoderRef enc, VTEncoderSessionRef session,
	    CMVideoDimensions dimensions, CFDictionaryRef source_attrs);      /* +0x08 */
	OSStatus (*encode_frame)(VTVideoEncoderRef enc, void *source_frame_refcon,
	    CVPixelBufferRef image_buffer, CMTime pts, CMTime duration,
	    CFDictionaryRef frame_properties, uint32_t *info_flags_out);        /* +0x10 */
	OSStatus (*complete_frames)(VTVideoEncoderRef enc, CMTime complete_until_pts); /* +0x18 */
	OSStatus (*copy_supported_properties)(VTVideoEncoderRef enc, CFDictionaryRef *out_dict); /* +0x20 */
	void *reserved_28; /* +0x28 */
	void *reserved_30; /* +0x30 */
	void *reserved_38; /* +0x38 */
	void *reserved_40; /* +0x40 */
	void *reserved_48; /* +0x48 */
	void *reserved_50; /* +0x50 */
	void *reserved_58; /* +0x58 */
	void *reserved_60; /* +0x60 */
	void *reserved_68; /* +0x68 */
	void *reserved_70; /* +0x70 */
	void *reserved_78; /* +0x78 */
	void *reserved_80; /* +0x80 */
	void *reserved_88; /* +0x88 */
} VTEncoderDerivedVTable;

typedef struct {
	void *reserved;
	const VTBaseClassVTable *base;
	const VTEncoderDerivedVTable *derived;
} VTVideoEncoderVTable;

static OSStatus (*fn_derived_create)(CFAllocatorRef alloc, const VTVideoEncoderVTable *vtab,
    uintptr_t class_id, void **out);
static void *(*fn_derived_storage)(VTCMBaseObjectRef obj);
static uintptr_t (*fn_enc_class_id)(void);
static OSStatus (*fn_set_pb_attrs)(VTEncoderSessionRef session, CFDictionaryRef attrs);
static OSStatus (*fn_create_fmt_desc)(VTEncoderSessionRef session, uint32_t codec_type,
    int32_t width, int32_t height, CFDictionaryRef extensions, CMFormatDescriptionRef *out);
static OSStatus (*fn_enqueue_pts)(VTEncoderSessionRef session, CMTime pts);
static OSStatus (*fn_dequeue_dts)(VTEncoderSessionRef session, CMTime *dts_out);
static OSStatus (*fn_emit_frame)(VTEncoderSessionRef session, void *source_frame_refcon,
    OSStatus status, uint32_t info_flags, CMSampleBufferRef sample_buffer);
static int (*fn_register_encoder)(uint32_t codec_type, CFDictionaryRef info, void *create_fn);

static CFStringRef *sym_enc_id_key;
static CFStringRef *sym_enc_name_key;
static CFStringRef *sym_enc_hw_key;
static CFStringRef *sym_enc_reorder_key;
static CFStringRef *sym_enc_codec_name_key;

static CFStringRef *sym_att_not_sync;
static CFStringRef *sym_att_depends;
static CFStringRef *sym_att_is_depended;
static CFStringRef *sym_att_earlier_display;

static CFStringRef *sym_prop_bitrate;
static CFStringRef *sym_prop_realtime;
static CFStringRef *sym_prop_profile;
static CFStringRef *sym_prop_allow_reorder;
static CFStringRef *sym_prop_expected_fps;
static CFStringRef *sym_prop_max_gop;
static CFStringRef *sym_prop_using_hw;
static CFStringRef *sym_prop_data_rate_limits;
static CFStringRef *sym_prop_force_keyframe;

static CFStringRef *sym_ext_atoms;
static CFStringRef *sym_ext_primaries;
static CFStringRef *sym_ext_transfer;
static CFStringRef *sym_ext_matrix;
static CFStringRef *sym_color_709;

static bool vt_syms_ready;

#define kVTPropertyNotSupportedErr ((OSStatus)-12900)
#define kVTParameterErr ((OSStatus)-12902)
#define kVTEncoderMalformedErr ((OSStatus)-12909)
#define kVTEncodeInfo_FrameDropped (1u << 1)

/* ---- Encoder instance storage ---- */

typedef struct {
	VTEncoderSessionRef session;
	int32_t width;
	int32_t height;
	int32_t bitrate;
	float fps;
	uint32_t gop;
	bool realtime;
	bool allow_reorder;
	bool initialized;

	ISVCEncoder *wels;
	CMFormatDescriptionRef format_desc;
	uint8_t *sps;
	size_t sps_len;
	uint8_t *pps;
	size_t pps_len;

	uint8_t *y_buf;
	uint8_t *u_buf;
	uint8_t *v_buf;
	size_t y_cap;
	size_t uv_cap;

	uint8_t *avcc_buf;
	size_t avcc_cap;

	uint32_t frame_count;
	uint64_t total_enc_ns;
	mach_timebase_info_data_t tb;
	bool logged_bad_fmt;
} HakiosH264Encoder;

static HakiosH264Encoder *
get_enc(VTCMBaseObjectRef obj)
{
	return (HakiosH264Encoder *)fn_derived_storage(obj);
}


static bool
resolve_vt_symbols(void)
{
	void *vt;

	if (vt_syms_ready) {
		return true;
	}
	vt = dlopen("/System/Library/Frameworks/VideoToolbox.framework/VideoToolbox", RTLD_NOW | RTLD_GLOBAL);
	if (vt == NULL) {
		hsay("hakios: h264enc: dlopen VideoToolbox failed\n");
		return false;
	}
	fn_derived_create = dlsym(RTLD_DEFAULT, "CMDerivedObjectCreate");
	fn_derived_storage = dlsym(RTLD_DEFAULT, "CMBaseObjectGetDerivedStorage");
	fn_enc_class_id = dlsym(vt, "VTVideoEncoderGetClassID");
	fn_set_pb_attrs = dlsym(vt, "VTEncoderSessionSetPixelBufferAttributes");
	fn_create_fmt_desc = dlsym(vt, "VTEncoderSessionCreateVideoFormatDescription");
	fn_enqueue_pts = dlsym(vt, "VTEncoderSessionEnqueuePresentationTimeStamp");
	fn_dequeue_dts = dlsym(vt, "VTEncoderSessionDequeueDecodeTimeStamp");
	fn_emit_frame = dlsym(vt, "VTEncoderSessionEmitEncodedFrame");
	fn_register_encoder = dlsym(vt, "VTRegisterVideoEncoderWithInfo");

	sym_enc_id_key = dlsym(vt, "kVTVideoEncoderList_EncoderID");
	sym_enc_name_key = dlsym(vt, "kVTVideoEncoderList_EncoderName");
	sym_enc_hw_key = dlsym(vt, "kVTVideoEncoderList_IsHardwareAccelerated");
	sym_enc_reorder_key = dlsym(vt, "kVTVideoEncoderList_SupportsFrameReordering");
	sym_enc_codec_name_key = dlsym(vt, "kVTVideoEncoderList_CodecName");

	sym_att_not_sync = dlsym(RTLD_DEFAULT, "kCMSampleAttachmentKey_NotSync");
	sym_att_depends = dlsym(RTLD_DEFAULT, "kCMSampleAttachmentKey_DependsOnOthers");
	sym_att_is_depended = dlsym(RTLD_DEFAULT, "kCMSampleAttachmentKey_IsDependedOnByOthers");
	sym_att_earlier_display = dlsym(RTLD_DEFAULT, "kCMSampleAttachmentKey_EarlierDisplayTimesAllowed");

	sym_prop_bitrate = dlsym(vt, "kVTCompressionPropertyKey_AverageBitRate");
	sym_prop_realtime = dlsym(vt, "kVTCompressionPropertyKey_RealTime");
	sym_prop_profile = dlsym(vt, "kVTCompressionPropertyKey_ProfileLevel");
	sym_prop_allow_reorder = dlsym(vt, "kVTCompressionPropertyKey_AllowFrameReordering");
	sym_prop_expected_fps = dlsym(vt, "kVTCompressionPropertyKey_ExpectedFrameRate");
	sym_prop_max_gop = dlsym(vt, "kVTCompressionPropertyKey_MaxKeyFrameInterval");
	sym_prop_using_hw = dlsym(vt, "kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder");
	sym_prop_data_rate_limits = dlsym(vt, "kVTCompressionPropertyKey_DataRateLimits");
	sym_prop_force_keyframe = dlsym(vt, "kVTEncodeFrameOptionKey_ForceKeyFrame");

	sym_ext_atoms = dlsym(RTLD_DEFAULT, "kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms");
	sym_ext_primaries = dlsym(RTLD_DEFAULT, "kCMFormatDescriptionExtension_ColorPrimaries");
	sym_ext_transfer = dlsym(RTLD_DEFAULT, "kCMFormatDescriptionExtension_TransferFunction");
	sym_ext_matrix = dlsym(RTLD_DEFAULT, "kCMFormatDescriptionExtension_YCbCrMatrix");
	sym_color_709 = dlsym(RTLD_DEFAULT, "kCVImageBufferColorPrimaries_ITU_R_709_2");

	if (!fn_derived_create || !fn_derived_storage || !fn_enc_class_id ||
	    !fn_set_pb_attrs || !fn_create_fmt_desc || !fn_emit_frame ||
	    !fn_register_encoder || !sym_enc_id_key || !sym_enc_name_key || !sym_enc_hw_key) {
		hsay("hakios: h264enc: missing VideoToolbox SPI symbols\n");
		return false;
	}
	vt_syms_ready = true;
	return true;
}

/* ---- Annex-B / AVCC helpers ---- */

static size_t
start_code_len(const uint8_t *p, size_t n)
{
	if (n >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) {
		return 4;
	}
	if (n >= 3 && p[0] == 0 && p[1] == 0 && p[2] == 1) {
		return 3;
	}
	return 0;
}

static bool
ensure_avcc_cap(HakiosH264Encoder *e, size_t need)
{
	uint8_t *p;
	size_t cap;

	if (need <= e->avcc_cap) {
		return true;
	}
	cap = need < 65536 ? 65536 : need + (need >> 1);
	p = realloc(e->avcc_buf, cap);
	if (p == NULL) {
		return false;
	}
	e->avcc_buf = p;
	e->avcc_cap = cap;
	return true;
}

static void
save_param_set(uint8_t **dst, size_t *dst_len, const uint8_t *nal, size_t len)
{
	uint8_t *copy;

	if (len == 0 || len > 4096) {
		return;
	}
	copy = malloc(len);
	if (copy == NULL) {
		return;
	}
	memcpy(copy, nal, len);
	free(*dst);
	*dst = copy;
	*dst_len = len;
}

static OSStatus
build_format_desc_if_ready(HakiosH264Encoder *e)
{
	CFDataRef avcc_data = NULL;
	CFDictionaryRef atoms = NULL;
	CFMutableDictionaryRef exts = NULL;
	uint8_t *rec;
	size_t rec_len, pos = 0;
	OSStatus st;

	if (e->format_desc != NULL || e->sps == NULL || e->pps == NULL || e->sps_len < 4) {
		return 0;
	}
	rec_len = 11 + e->sps_len + e->pps_len;
	rec = malloc(rec_len);
	if (rec == NULL) {
		return kVTEncoderMalformedErr;
	}
	rec[pos++] = 1;                 /* configurationVersion */
	rec[pos++] = e->sps[1];         /* AVCProfileIndication */
	rec[pos++] = e->sps[2];         /* profile_compatibility */
	rec[pos++] = e->sps[3];         /* AVCLevelIndication */
	rec[pos++] = 0xFF;              /* lengthSizeMinusOne = 3 (4-byte lengths) */
	rec[pos++] = 0xE1;              /* numOfSequenceParameterSets = 1 */
	rec[pos++] = (uint8_t)((e->sps_len >> 8) & 0xFF);
	rec[pos++] = (uint8_t)(e->sps_len & 0xFF);
	memcpy(rec + pos, e->sps, e->sps_len);
	pos += e->sps_len;
	rec[pos++] = 1;                 /* numOfPictureParameterSets = 1 */
	rec[pos++] = (uint8_t)((e->pps_len >> 8) & 0xFF);
	rec[pos++] = (uint8_t)(e->pps_len & 0xFF);
	memcpy(rec + pos, e->pps, e->pps_len);
	pos += e->pps_len;

	avcc_data = CFDataCreate(NULL, rec, (CFIndex)pos);
	free(rec);
	if (avcc_data == NULL) {
		return kVTEncoderMalformedErr;
	}
	{
		const void *ak[] = { CFSTR("avcC") };
		const void *av[] = { avcc_data };
		atoms = CFDictionaryCreate(NULL, ak, av, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	}
	exts = CFDictionaryCreateMutable(NULL, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (sym_ext_atoms && atoms) {
		CFDictionarySetValue(exts, *sym_ext_atoms, atoms);
	}
	if (sym_color_709 && sym_ext_primaries) {
		CFDictionarySetValue(exts, *sym_ext_primaries, *sym_color_709);
	}
	if (sym_color_709 && sym_ext_transfer) {
		CFDictionarySetValue(exts, *sym_ext_transfer, *sym_color_709);
	}
	if (sym_color_709 && sym_ext_matrix) {
		CFDictionarySetValue(exts, *sym_ext_matrix, *sym_color_709);
	}
	st = fn_create_fmt_desc(e->session, 'avc1', e->width, e->height, exts, &e->format_desc);
	if (atoms) CFRelease(atoms);
	if (exts) CFRelease(exts);
	CFRelease(avcc_data);
	{
		char spsh[96] = {0}, ppsh[48] = {0};
		for (size_t i = 0; i < e->sps_len && i < 24; i++) snprintf(spsh + i*2, 3, "%02x", e->sps[i]);
		for (size_t i = 0; i < e->pps_len && i < 12; i++) snprintf(ppsh + i*2, 3, "%02x", e->pps[i]);
		hsay("hakios: h264enc: formatDesc st=%d %dx%d sps(%zu)=%s pps(%zu)=%s\n",
		    (int)st, e->width, e->height, e->sps_len, spsh, e->pps_len, ppsh);
	}
	return st;
}

static bool
init_openh264(HakiosH264Encoder *e)
{
	SEncParamExt p;
	int rc;
	int trace_level = WELS_LOG_QUIET;

	if (e->initialized) {
		return true;
	}
	if (e->width < 16 || e->height < 16) {
		return false;
	}
	if (e->bitrate <= 0) {
		int64_t pixels = (int64_t)e->width * e->height;
		e->bitrate = pixels >= 1920 * 1000 ? 4500000 : pixels >= 1280 * 700 ? 2800000 : 1500000;
	}
	if (e->fps < 1.0f || e->fps > 120.0f) {
		e->fps = 30.0f;
	}
	if (e->gop == 0) {
		e->gop = (uint32_t)(e->fps + 0.5f);
	}
	hsay("hakios: h264enc: calling WelsCreateSVCEncoder\n");
	rc = WelsCreateSVCEncoder(&e->wels);
	hsay("hakios: h264enc: WelsCreateSVCEncoder rc=%d\n", rc);
	if (rc != 0 || e->wels == NULL) {
		hsay("hakios: h264enc: WelsCreateSVCEncoder failed rc=%d\n", rc);
		return false;
	}
	(*e->wels)->SetOption(e->wels, ENCODER_OPTION_TRACE_LEVEL, &trace_level);

	memset(&p, 0, sizeof(p));
	(*e->wels)->GetDefaultParams(e->wels, &p);
	p.iUsageType = CAMERA_VIDEO_REAL_TIME;
	p.iPicWidth = e->width;
	p.iPicHeight = e->height;
	p.fMaxFrameRate = e->fps;
	p.iTargetBitrate = e->bitrate;
	p.iMaxBitrate = e->bitrate + (e->bitrate >> 1);
	p.iRCMode = RC_BITRATE_MODE;
	p.iComplexityMode = LOW_COMPLEXITY;
	p.iMultipleThreadIdc = 1;
	p.uiIntraPeriod = e->gop;
	p.iEntropyCodingModeFlag = 0; /* CAVLC / Baseline */
	p.bEnableFrameSkip = false;
	p.bEnableDenoise = false;
	p.bEnableAdaptiveQuant = false;
	p.bEnableBackgroundDetection = false;
	p.bEnableSceneChangeDetect = false;
	p.iLoopFilterDisableIdc = 0;
	p.iSpatialLayerNum = 1;
	p.sSpatialLayers[0].iVideoWidth = e->width;
	p.sSpatialLayers[0].iVideoHeight = e->height;
	p.sSpatialLayers[0].fFrameRate = e->fps;
	p.sSpatialLayers[0].iSpatialBitrate = e->bitrate;
	p.sSpatialLayers[0].iMaxSpatialBitrate = p.iMaxBitrate;
	p.sSpatialLayers[0].uiProfileIdc = PRO_BASELINE;
	p.sSpatialLayers[0].uiLevelIdc = LEVEL_4_0;
	p.sSpatialLayers[0].sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;

	hsay("hakios: h264enc: calling InitializeExt\n");
	rc = (*e->wels)->InitializeExt(e->wels, &p);
	hsay("hakios: h264enc: InitializeExt rc=%d\n", rc);
	if (rc != 0) {
		hsay("hakios: h264enc: InitializeExt(%dx%d, %d bps, %.1f fps) failed rc=%d\n",
		    e->width, e->height, e->bitrate, e->fps, rc);
		WelsDestroySVCEncoder(e->wels);
		e->wels = NULL;
		return false;
	}
	/* Also pre-fetch SPS/PPS right away */
	{
		SFrameBSInfo bs;
		memset(&bs, 0, sizeof(bs));
		if ((*e->wels)->EncodeParameterSets(e->wels, &bs) == 0) {
			for (int l = 0; l < bs.iLayerNum; l++) {
				SLayerBSInfo *li = &bs.sLayerInfo[l];
				const uint8_t *ptr = li->pBsBuf;
				for (int n = 0; n < li->iNalCount; n++) {
					size_t nlen = (size_t)li->pNalLengthInByte[n];
					size_t sc = start_code_len(ptr, nlen);
					if (nlen > sc) {
						uint8_t ntype = ptr[sc] & 0x1F;
						if (ntype == 7) save_param_set(&e->sps, &e->sps_len, ptr + sc, nlen - sc);
						else if (ntype == 8) save_param_set(&e->pps, &e->pps_len, ptr + sc, nlen - sc);
					}
					ptr += nlen;
				}
			}
		}
	}
	e->initialized = true;
	if (e->tb.denom == 0) {
		mach_timebase_info(&e->tb);
	}
	hsay("hakios: h264enc: OpenH264 ready %dx%d bitrate=%d fps=%.1f gop=%u sps=%zu pps=%zu\n",
	    e->width, e->height, e->bitrate, e->fps, e->gop, e->sps_len, e->pps_len);
	return true;
}

static bool
ensure_i420_bufs(HakiosH264Encoder *e)
{
	size_t y_need = (size_t)e->width * (size_t)e->height;
	size_t uv_need = ((size_t)e->width / 2) * ((size_t)e->height / 2);

	if (y_need > e->y_cap) {
		uint8_t *p = realloc(e->y_buf, y_need);
		if (!p) return false;
		e->y_buf = p;
		e->y_cap = y_need;
	}
	if (uv_need > e->uv_cap) {
		uint8_t *u = realloc(e->u_buf, uv_need);
		uint8_t *v = realloc(e->v_buf, uv_need);
		if (!u || !v) {
			free(u);
			free(v);
			e->u_buf = e->v_buf = NULL;
			e->uv_cap = 0;
			return false;
		}
		e->u_buf = u;
		e->v_buf = v;
		e->uv_cap = uv_need;
	}
	return true;
}

/* ---- Base class slots ---- */

static void
enc_invalidate(VTCMBaseObjectRef obj)
{
	HakiosH264Encoder *e = get_enc(obj);
	hsay("hakios: h264enc: invalidate frames=%u\n", e->frame_count);

	if (e->wels != NULL) {
		(*e->wels)->Uninitialize(e->wels);
		WelsDestroySVCEncoder(e->wels);
		e->wels = NULL;
	}
	e->initialized = false;
	e->session = NULL;
}

static void
enc_finalize(VTCMBaseObjectRef obj)
{
	HakiosH264Encoder *e = get_enc(obj);

	enc_invalidate(obj);
	if (e->format_desc != NULL) {
		CFRelease(e->format_desc);
		e->format_desc = NULL;
	}
	free(e->sps); e->sps = NULL;
	free(e->pps); e->pps = NULL;
	free(e->y_buf); e->y_buf = NULL;
	free(e->u_buf); e->u_buf = NULL;
	free(e->v_buf); e->v_buf = NULL;
	free(e->avcc_buf); e->avcc_buf = NULL;
}

static CFStringRef
enc_copy_debug_desc(VTCMBaseObjectRef obj)
{
	HakiosH264Encoder *e = get_enc(obj);
	hsay("hakios: h264enc: copy_debug_desc\n");

	return CFStringCreateWithFormat(NULL, NULL, CFSTR("<HakiosH264Encoder %p %dx%d frames=%u>"),
	    obj, e->width, e->height, e->frame_count);
}

static OSStatus
enc_copy_property(VTCMBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *value_out)
{
	HakiosH264Encoder *e = get_enc(obj);
	static unsigned cp_n; if (cp_n < 40 && key) { char kb[96] = {0}; CFStringGetCString(key, kb, sizeof(kb), kCFStringEncodingUTF8); hsay("hakios: h264enc: copy_prop %s\n", kb); cp_n++; }

	if (key == NULL || value_out == NULL) {
		return kVTParameterErr;
	}
	if (sym_prop_using_hw && CFEqual(key, *sym_prop_using_hw)) {
		*(CFTypeRef *)value_out = kCFBooleanFalse;
		return 0;
	}
	if (sym_prop_realtime && CFEqual(key, *sym_prop_realtime)) {
		*(CFTypeRef *)value_out = e->realtime ? kCFBooleanTrue : kCFBooleanFalse;
		return 0;
	}
	if (sym_prop_allow_reorder && CFEqual(key, *sym_prop_allow_reorder)) {
		*(CFTypeRef *)value_out = kCFBooleanFalse;
		return 0;
	}
	if (sym_prop_bitrate && CFEqual(key, *sym_prop_bitrate)) {
		*(CFTypeRef *)value_out = CFNumberCreate(alloc, kCFNumberSInt32Type, &e->bitrate);
		return 0;
	}
	if (sym_prop_expected_fps && CFEqual(key, *sym_prop_expected_fps)) {
		*(CFTypeRef *)value_out = CFNumberCreate(alloc, kCFNumberFloat32Type, &e->fps);
		return 0;
	}
	if (sym_prop_max_gop && CFEqual(key, *sym_prop_max_gop)) {
		int32_t g = (int32_t)e->gop;
		*(CFTypeRef *)value_out = CFNumberCreate(alloc, kCFNumberSInt32Type, &g);
		return 0;
	}
	return kVTPropertyNotSupportedErr;
}

static OSStatus
enc_set_property(VTCMBaseObjectRef obj, CFStringRef key, CFTypeRef value)
{
	HakiosH264Encoder *e = get_enc(obj);
	static unsigned sp_n; if (sp_n < 40 && key) { char kb[96] = {0}; CFStringGetCString(key, kb, sizeof(kb), kCFStringEncodingUTF8); hsay("hakios: h264enc: set_prop %s val=%p tid=%lu\n", kb, value, value ? (unsigned long)CFGetTypeID(value) : 0UL); sp_n++; }

	if (key == NULL) {
		return kVTParameterErr;
	}
	if (sym_prop_bitrate && CFEqual(key, *sym_prop_bitrate) && value && CFGetTypeID(value) == CFNumberGetTypeID()) {
		int32_t br = 0;
		if (CFNumberGetValue(value, kCFNumberSInt32Type, &br) && br > 100000) {
			e->bitrate = br;
			if (e->wels != NULL) {
				SBitrateInfo bi = { SPATIAL_LAYER_ALL, br };
				(*e->wels)->SetOption(e->wels, ENCODER_OPTION_BITRATE, &bi);
			}
		}
		return 0;
	}
	if (sym_prop_expected_fps && CFEqual(key, *sym_prop_expected_fps) && value && CFGetTypeID(value) == CFNumberGetTypeID()) {
		float fps = 30.0f;
		if (CFNumberGetValue(value, kCFNumberFloat32Type, &fps) && fps >= 1.0f && fps <= 120.0f) {
			e->fps = fps;
			if (e->wels != NULL) {
				(*e->wels)->SetOption(e->wels, ENCODER_OPTION_FRAME_RATE, &fps);
			}
		}
		return 0;
	}
	if (sym_prop_max_gop && CFEqual(key, *sym_prop_max_gop) && value && CFGetTypeID(value) == CFNumberGetTypeID()) {
		int32_t g = 30;
		if (CFNumberGetValue(value, kCFNumberSInt32Type, &g) && g >= 1) {
			e->gop = (uint32_t)g;
			if (e->wels != NULL) {
				(*e->wels)->SetOption(e->wels, ENCODER_OPTION_IDR_INTERVAL, &e->gop);
			}
		}
		return 0;
	}
	if (sym_prop_realtime && CFEqual(key, *sym_prop_realtime) && value && CFGetTypeID(value) == CFBooleanGetTypeID()) {
		e->realtime = CFBooleanGetValue(value);
		return 0;
	}
	if (sym_prop_allow_reorder && CFEqual(key, *sym_prop_allow_reorder)) {
		e->allow_reorder = false;
		return 0;
	}
	if (sym_prop_profile && CFEqual(key, *sym_prop_profile)) {
		return 0;
	}
	if (sym_prop_data_rate_limits && CFEqual(key, *sym_prop_data_rate_limits)) {
		return 0;
	}
	return 0; /* accept optional compression hints silently */
}

/* ---- Derived VTVideoEncoder slots ---- */

static OSStatus
enc_begin_session(VTVideoEncoderRef obj, VTEncoderSessionRef session,
    CMVideoDimensions dimensions, CFDictionaryRef source_attrs)
{
	HakiosH264Encoder *e = get_enc((VTCMBaseObjectRef)obj);
	int32_t pf_full = kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
	int32_t pf_vid = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
	CFNumberRef n_full, n_vid, n_w, n_h;
	CFArrayRef pf_arr;
	CFDictionaryRef attrs;
	OSStatus st;

	(void)source_attrs;
	e->session = session;
	e->width = dimensions.width & ~1;
	e->height = dimensions.height & ~1;
	e->realtime = true;
	if (e->fps < 1.0f) e->fps = 30.0f;

	n_full = CFNumberCreate(NULL, kCFNumberSInt32Type, &pf_full);
	n_vid = CFNumberCreate(NULL, kCFNumberSInt32Type, &pf_vid);
	const void *pfs[] = { n_full, n_vid };
	pf_arr = CFArrayCreate(NULL, pfs, 2, &kCFTypeArrayCallBacks);
	n_w = CFNumberCreate(NULL, kCFNumberSInt32Type, &e->width);
	n_h = CFNumberCreate(NULL, kCFNumberSInt32Type, &e->height);
	const void *keys[] = { kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey };
	const void *vals[] = { pf_arr, n_w, n_h };
	attrs = CFDictionaryCreate(NULL, keys, vals, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

	st = fn_set_pb_attrs(session, attrs);
	CFRelease(attrs);
	CFRelease(n_h);
	CFRelease(n_w);
	CFRelease(pf_arr);
	CFRelease(n_vid);
	CFRelease(n_full);

	hsay("hakios: h264enc: begin_session %dx%d set_pb_attrs=%d\n", e->width, e->height, (int)st);
	return st;
}

static OSStatus
enc_encode_frame(VTVideoEncoderRef obj, void *source_frame_refcon,
    CVPixelBufferRef image_buffer, CMTime pts, CMTime duration,
    CFDictionaryRef frame_properties, uint32_t *info_flags_out)
{
	HakiosH264Encoder *e = get_enc((VTCMBaseObjectRef)obj);
	SSourcePicture pic;
	SFrameBSInfo bs;
	CMTime dts;
	uint64_t t0, t1;
	bool force_idr = false;
	bool is_idr = false;
	size_t avcc_len = 0;
	int rc;
	OSStatus st = 0;
	CMBlockBufferRef block_buf = NULL;
	CMSampleBufferRef sample_buf = NULL;
	void *block_mem = NULL;

	if (info_flags_out) {
		*info_flags_out = 0;
	}
	if (e->frame_count == 0) hsay("hakios: h264enc: encode_frame ENTER refcon=%p pb=%p\n", source_frame_refcon, image_buffer);
	if (e->session == NULL || image_buffer == NULL) {
		return kVTParameterErr;
	}
	if (!e->initialized && !init_openh264(e)) {
		return fn_emit_frame(e->session, source_frame_refcon, kVTEncoderMalformedErr, kVTEncodeInfo_FrameDropped, NULL);
	}
	if (fn_enqueue_pts) {
		fn_enqueue_pts(e->session, pts);
	}
	if (!ensure_i420_bufs(e)) {
		return fn_emit_frame(e->session, source_frame_refcon, kVTEncoderMalformedErr, kVTEncodeInfo_FrameDropped, NULL);
	}

	if (frame_properties && sym_prop_force_keyframe) {
		CFTypeRef fk = CFDictionaryGetValue(frame_properties, *sym_prop_force_keyframe);
		if (fk && CFGetTypeID(fk) == CFBooleanGetTypeID() && CFBooleanGetValue(fk)) {
			force_idr = true;
		}
	}
	if (force_idr || e->frame_count == 0) {
		(*e->wels)->ForceIntraFrame(e->wels, true);
	}

	if (CVPixelBufferLockBaseAddress(image_buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
		return fn_emit_frame(e->session, source_frame_refcon, kVTEncoderMalformedErr, kVTEncodeInfo_FrameDropped, NULL);
	}
	OSType fmt = CVPixelBufferGetPixelFormatType(image_buffer);
	size_t planes = CVPixelBufferGetPlaneCount(image_buffer);
	if (planes < 2 || (fmt != kCVPixelFormatType_420YpCbCr8BiPlanarFullRange &&
	    fmt != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)) {
		if (!e->logged_bad_fmt) {
			e->logged_bad_fmt = true;
			hsay("hakios: h264enc: unexpected pixel format 0x%08x planes=%zu\n", (unsigned)fmt, planes);
		}
		CVPixelBufferUnlockBaseAddress(image_buffer, kCVPixelBufferLock_ReadOnly);
		return fn_emit_frame(e->session, source_frame_refcon, kVTEncoderMalformedErr, kVTEncodeInfo_FrameDropped, NULL);
	}

	const uint8_t *src_y = CVPixelBufferGetBaseAddressOfPlane(image_buffer, 0);
	size_t src_y_stride = CVPixelBufferGetBytesPerRowOfPlane(image_buffer, 0);
	const uint8_t *src_uv = CVPixelBufferGetBaseAddressOfPlane(image_buffer, 1);
	size_t src_uv_stride = CVPixelBufferGetBytesPerRowOfPlane(image_buffer, 1);
	size_t pw = CVPixelBufferGetWidthOfPlane(image_buffer, 0);
	size_t ph = CVPixelBufferGetHeightOfPlane(image_buffer, 0);
	size_t cw = (size_t)e->width < pw ? (size_t)e->width : pw;
	size_t ch = (size_t)e->height < ph ? (size_t)e->height : ph;

	/* Convert biplanar NV12 -> planar I420 */
	for (size_t y = 0; y < ch; y++) {
		memcpy(e->y_buf + y * (size_t)e->width, src_y + y * src_y_stride, cw);
	}
	size_t uv_w = cw / 2;
	size_t uv_h = ch / 2;
	size_t dst_uv_stride = (size_t)e->width / 2;
	for (size_t y = 0; y < uv_h; y++) {
		const uint8_t *row = src_uv + y * src_uv_stride;
		uint8_t *du = e->u_buf + y * dst_uv_stride;
		uint8_t *dv = e->v_buf + y * dst_uv_stride;
		for (size_t x = 0; x < uv_w; x++) {
			du[x] = row[x * 2];
			dv[x] = row[x * 2 + 1];
		}
	}
	CVPixelBufferUnlockBaseAddress(image_buffer, kCVPixelBufferLock_ReadOnly);

	memset(&pic, 0, sizeof(pic));
	pic.iPicWidth = e->width;
	pic.iPicHeight = e->height;
	pic.iColorFormat = videoFormatI420;
	pic.iStride[0] = e->width;
	pic.iStride[1] = e->width / 2;
	pic.iStride[2] = e->width / 2;
	pic.pData[0] = e->y_buf;
	pic.pData[1] = e->u_buf;
	pic.pData[2] = e->v_buf;
	pic.uiTimeStamp = (long long)(CMTimeGetSeconds(pts) * 1000.0);

	memset(&bs, 0, sizeof(bs));
	t0 = mach_absolute_time();
	rc = (*e->wels)->EncodeFrame(e->wels, &pic, &bs);
	t1 = mach_absolute_time();
	e->total_enc_ns += (t1 - t0) * e->tb.numer / e->tb.denom;

	if (rc != 0 || bs.eFrameType == videoFrameTypeSkip) {
		dts = pts;
		if (fn_dequeue_dts) {
			fn_dequeue_dts(e->session, &dts);
		}
		if (info_flags_out) {
			*info_flags_out = kVTEncodeInfo_FrameDropped;
		}
		if (e->frame_count < 5) {
			hsay("hakios: h264enc: frame #%u skipped/err rc=%d type=%d\n", e->frame_count + 1, rc, (int)bs.eFrameType);
		}
		return fn_emit_frame(e->session, source_frame_refcon, rc == 0 ? 0 : kVTEncoderMalformedErr,
		    kVTEncodeInfo_FrameDropped, NULL);
	}

	is_idr = (bs.eFrameType == videoFrameTypeIDR);
	for (int l = 0; l < bs.iLayerNum; l++) {
		SLayerBSInfo *li = &bs.sLayerInfo[l];
		const uint8_t *ptr = li->pBsBuf;
		for (int n = 0; n < li->iNalCount; n++) {
			size_t nlen = (size_t)li->pNalLengthInByte[n];
			size_t sc = start_code_len(ptr, nlen);
			if (nlen > sc) {
				const uint8_t *nal = ptr + sc;
				size_t len = nlen - sc;
				uint8_t ntype = nal[0] & 0x1F;
				if (ntype == 7) {
					save_param_set(&e->sps, &e->sps_len, nal, len);
				} else if (ntype == 8) {
					save_param_set(&e->pps, &e->pps_len, nal, len);
				} else if (ntype != 9) { /* skip AUD */
					if (ntype == 5) is_idr = true;
					if (!ensure_avcc_cap(e, avcc_len + 4 + len)) {
						return fn_emit_frame(e->session, source_frame_refcon, kVTEncoderMalformedErr,
						    kVTEncodeInfo_FrameDropped, NULL);
					}
					e->avcc_buf[avcc_len + 0] = (uint8_t)((len >> 24) & 0xFF);
					e->avcc_buf[avcc_len + 1] = (uint8_t)((len >> 16) & 0xFF);
					e->avcc_buf[avcc_len + 2] = (uint8_t)((len >> 8) & 0xFF);
					e->avcc_buf[avcc_len + 3] = (uint8_t)(len & 0xFF);
					memcpy(e->avcc_buf + avcc_len + 4, nal, len);
					avcc_len += 4 + len;
				}
			}
			ptr += nlen;
		}
	}

	st = build_format_desc_if_ready(e);
	if (st != 0 || e->format_desc == NULL || avcc_len == 0) {
		dts = pts;
		if (fn_dequeue_dts) {
			fn_dequeue_dts(e->session, &dts);
		}
		return fn_emit_frame(e->session, source_frame_refcon, st ? st : kVTEncoderMalformedErr,
		    kVTEncodeInfo_FrameDropped, NULL);
	}

	block_mem = malloc(avcc_len);
	if (block_mem == NULL) {
		return fn_emit_frame(e->session, source_frame_refcon, kVTEncoderMalformedErr,
		    kVTEncodeInfo_FrameDropped, NULL);
	}
	memcpy(block_mem, e->avcc_buf, avcc_len);
	st = CMBlockBufferCreateWithMemoryBlock(NULL, block_mem, avcc_len, kCFAllocatorMalloc,
	    NULL, 0, avcc_len, 0, &block_buf);
	if (st != 0) {
		free(block_mem);
		return fn_emit_frame(e->session, source_frame_refcon, st, kVTEncodeInfo_FrameDropped, NULL);
	}

	dts = pts;
	if (fn_dequeue_dts) {
		CMTime qdts;
		if (fn_dequeue_dts(e->session, &qdts) == 0 && CMTIME_IS_NUMERIC(qdts)) {
			dts = qdts;
		}
	}
	CMSampleTimingInfo timing;
	timing.duration = duration;
	timing.presentationTimeStamp = pts;
	timing.decodeTimeStamp = dts;
	size_t sample_size = avcc_len;
	st = CMSampleBufferCreate(NULL, block_buf, true, NULL, NULL, e->format_desc,
	    1, 1, &timing, 1, &sample_size, &sample_buf);
	CFRelease(block_buf);
	if (st != 0 || sample_buf == NULL) {
		return fn_emit_frame(e->session, source_frame_refcon, st ? st : kVTEncoderMalformedErr,
		    kVTEncodeInfo_FrameDropped, NULL);
	}

	CFArrayRef attach_arr = CMSampleBufferGetSampleAttachmentsArray(sample_buf, true);
	if (attach_arr && CFArrayGetCount(attach_arr) > 0) {
		CFMutableDictionaryRef dict = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attach_arr, 0);
		if (sym_att_not_sync) {
			CFDictionarySetValue(dict, *sym_att_not_sync, is_idr ? kCFBooleanFalse : kCFBooleanTrue);
		}
		if (sym_att_depends) {
			CFDictionarySetValue(dict, *sym_att_depends, is_idr ? kCFBooleanFalse : kCFBooleanTrue);
		}
		if (sym_att_is_depended) {
			CFDictionarySetValue(dict, *sym_att_is_depended, kCFBooleanTrue);
		}
		if (sym_att_earlier_display) {
			CFDictionarySetValue(dict, *sym_att_earlier_display, kCFBooleanFalse);
		}
	}

	e->frame_count++;
	if (e->frame_count <= 5 || (e->frame_count % 30) == 0) {
		double enc_ms = (double)((t1 - t0) * e->tb.numer / e->tb.denom) / 1e6;
		double avg_ms = (double)e->total_enc_ns / e->frame_count / 1e6;
		hsay("hakios: h264enc: emitted #%u %s %zuB (%.1f ms, avg %.1f ms)\n",
		    e->frame_count, is_idr ? "IDR" : "P", avcc_len, enc_ms, avg_ms);
	}

	st = fn_emit_frame(e->session, source_frame_refcon, 0, 0, sample_buf);
	CFRelease(sample_buf);
	return st;
}

static OSStatus
enc_complete_frames(VTVideoEncoderRef obj, CMTime complete_until_pts)
{
	HakiosH264Encoder *e = get_enc((VTCMBaseObjectRef)obj);

	(void)complete_until_pts;
	hsay("hakios: h264enc: complete_frames (total=%u)\n", e->frame_count);
	return 0;
}

static OSStatus
enc_copy_supported_properties(VTVideoEncoderRef obj, CFDictionaryRef *out_dict)
{
	CFMutableDictionaryRef d;

	(void)obj;
	if (out_dict == NULL) {
		return kVTParameterErr;
	}
	d = CFDictionaryCreateMutable(NULL, 8, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (d == NULL) {
		return kVTEncoderMalformedErr;
	}
	CFStringRef *k_rw = dlsym(RTLD_DEFAULT, "kVTPropertyReadWriteStatusKey");
	CFStringRef *v_rw = dlsym(RTLD_DEFAULT, "kVTPropertyReadWriteStatus_ReadWrite");
	CFDictionaryRef empty;
	if (k_rw && v_rw && *k_rw && *v_rw) {
		const void *pk[] = { *k_rw };
		const void *pv[] = { *v_rw };
		empty = CFDictionaryCreate(NULL, pk, pv, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	} else {
		empty = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	}
	if (sym_prop_bitrate) CFDictionarySetValue(d, *sym_prop_bitrate, empty);
	if (sym_prop_realtime) CFDictionarySetValue(d, *sym_prop_realtime, empty);
	if (sym_prop_profile) CFDictionarySetValue(d, *sym_prop_profile, empty);
	if (sym_prop_allow_reorder) CFDictionarySetValue(d, *sym_prop_allow_reorder, empty);
	if (sym_prop_expected_fps) CFDictionarySetValue(d, *sym_prop_expected_fps, empty);
	if (sym_prop_max_gop) CFDictionarySetValue(d, *sym_prop_max_gop, empty);
	if (sym_prop_using_hw) CFDictionarySetValue(d, *sym_prop_using_hw, empty);
	if (sym_prop_data_rate_limits) CFDictionarySetValue(d, *sym_prop_data_rate_limits, empty);
	CFRelease(empty);
	*out_dict = d;
	return 0;
}

static const VTBaseClassVTable g_base_vtab = {
	.version = 1,
	.derived_storage_size = sizeof(HakiosH264Encoder),
	.reserved = NULL,
	.invalidate = enc_invalidate,
	.finalize = enc_finalize,
	.copy_debug_description = enc_copy_debug_desc,
	.copy_property = enc_copy_property,
	.set_property = enc_set_property,
	.reserved_a = NULL,
	.reserved_b = NULL,
	.reserved_c = NULL,
};

static const VTEncoderDerivedVTable g_derived_vtab = {
	.version = 3,
	.begin_session = enc_begin_session,
	.encode_frame = enc_encode_frame,
	.complete_frames = enc_complete_frames,
	.copy_supported_properties = enc_copy_supported_properties,
};

static const VTVideoEncoderVTable g_enc_vtab = {
	.reserved = NULL,
	.base = &g_base_vtab,
	.derived = &g_derived_vtab,
};

/*
 * Verified iOS 16.5 VideoToolbox factory ABI (matches _HEVCVideoEncoder_CreateInstance):
 *   x0 = encoderSpecification / codecInfo (unused)
 *   x1 = CFAllocatorRef allocator
 *   x2 = VTVideoEncoderRef *out
 */
static OSStatus
h264_encoder_create_instance(__unused CFTypeRef spec, CFAllocatorRef allocator, void **out)
{
	OSStatus st;

	if (!resolve_vt_symbols() || out == NULL) {
		return kVTParameterErr;
	}
	*out = NULL;
	st = fn_derived_create(allocator, &g_enc_vtab, fn_enc_class_id(), out);
	hsay("hakios: h264enc: create_instance st=%d obj=%p\n", (int)st, *out);
	return st;
}

void
hakios_register_h264_encoder(void)
{
	CFMutableDictionaryRef info;
	int status;

	if (!resolve_vt_symbols()) {
		return;
	}
	info = CFDictionaryCreateMutable(NULL, 6, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	if (info == NULL) {
		return;
	}
	CFDictionarySetValue(info, *sym_enc_id_key, CFSTR("com.hakios.videoencoder.h264.openh264"));
	CFDictionarySetValue(info, *sym_enc_name_key, CFSTR("H.264 (OpenH264, software)"));
	CFDictionarySetValue(info, *sym_enc_hw_key, kCFBooleanFalse);
	if (sym_enc_reorder_key) {
		CFDictionarySetValue(info, *sym_enc_reorder_key, kCFBooleanFalse);
	}
	if (sym_enc_codec_name_key) {
		CFDictionarySetValue(info, *sym_enc_codec_name_key, CFSTR("H.264"));
	}
	status = fn_register_encoder('avc1', info, (void *)h264_encoder_create_instance);
	CFRelease(info);
	hsay("hakios: mediaserverd: software H.264 encoder (OpenH264) registered for 'avc1' (%d)\n", status);
}
