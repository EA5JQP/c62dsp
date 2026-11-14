/*
 * Wire contract between the OpenRTX audio client (ListenAI's "af" library,
 * ~/.cache/openrtx-c62-ws/modules/lib/af/) and this DSP firmware.
 *
 * Every RPC is an lsf_set() on one property of group 0 with a type_membuf
 * variant holding one of the _ARGS structs below (setParameters and
 * getParameters append the string bytes). The handler returns a pointer to
 * the matching _RETS struct, allocated from g_pAllocator in shared memory;
 * the client reads it and frees it. Field order and types are copied from
 * IServiceManager.c, IAudioFlinger.c, IAudioPolicyService.c, IAudioTrack.c,
 * IAudioRecord.c, base.h and AudioTrackShared.h: do not change them.
 * Both cores are 32-bit little endian (int, size_t, pointers and float are
 * 4 bytes, bool is 1).
 */
#ifndef AF_PROTO_H
#define AF_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ic_common.h"	/* IC_MAX_DCACHE_LINESIZE */

/* ---- properties (audioflinger_property_def.h) --------------------------- */

#define PROPERTY_GROUP_ID_AUDIOFLINGER 0

enum {
	ISERVICEMANAGER_PROPERTY,
	IAUDIOFLINGER_PROPERTY,
	IAUDIOTRACK_PROPERTY,
	IAUDIORECORD_PROPERTY,
	IAUDIOPOLICYSERVICE_PROPERTY,
	AF_PROPERTY_COUNT
};

/* ---- binders (base.h) ---------------------------------------------------- */

#define GROUP_ID(b)     (((uint32_t)(b) >> 20) & 0x3FF)
#define PROPERTY_ID(b)  (((uint32_t)(b) >> 10) & 0x3FF)
#define INTERFACE_ID(b) ((uint32_t)(b) & 0x3FF)
#define BINDER_U32(g, p, i) (((((uint32_t)(g) & 0x3FF) << 20) | \
			      (((uint32_t)(p) & 0x3FF) << 10) | \
			      ((uint32_t)(i) & 0x3FF)) & 0x3FFFFFFF)
#define BINDER_INVALID_PORT 0xFFFFFFFFu

#define IBINDER_FUNCID_UNREF (-1)

/* ServiceNames.h */
#define AUDIOFLINGER_SERVICENAME       123
#define AUDIOPOLICYSERVICE_SERVICENAME 234

/* ---- status codes (Errors.h, newlib/Zephyr errno values) ----------------- */

#define AF_NO_ERROR          0
#define AF_BAD_VALUE         (-22)	/* -EINVAL */
#define AF_NAME_NOT_FOUND    (-2)	/* -ENOENT */
#define AF_INVALID_OPERATION (-88)	/* -ENOSYS */
#define AF_NO_INIT           (-19)	/* -ENODEV */

/* Every call starts with these two fields. */
struct af_call_hdr {
	uint32_t target_binder;
	int funcID;
};

struct af_status_rets {
	int status;
};

/* ---- IServiceManager ----------------------------------------------------- */

enum { ISERVICEMANAGER_GETSERVICE };

struct sm_getService_args {
	uint32_t target_binder;
	int funcID;
	uint32_t name;
};
struct sm_getService_rets {
	int status;
	uint32_t binder;
};

/* ---- IAudioFlinger ------------------------------------------------------- */

enum {
	IAUDIOFLINGER_CREATE_TRACK,
	IAUDIOFLINGER_OPEN_RECORD,
	IAUDIOFLINGER_SAMPLE_RATE,
	IAUDIOFLINGER_CHANNEL_COUNT,
	IAUDIOFLINGER_FORMAT,
	IAUDIOFLINGER_FRAME_COUNT,
	IAUDIOFLINGER_LATENCY,
	IAUDIOFLINGER_SET_MASTER_VOLUME,
	IAUDIOFLINGER_SET_MASTER_MUTE,
	IAUDIOFLINGER_MASTER_VOLUME,
	IAUDIOFLINGER_MASTER_MUTE,
	IAUDIOFLINGER_SET_STREAM_VOLUME,
	IAUDIOFLINGER_SET_STREAM_MUTE,
	IAUDIOFLINGER_STREAM_VOLUME,
	IAUDIOFLINGER_STREAM_MUTE,
	IAUDIOFLINGER_SET_MODE,
	IAUDIOFLINGER_SET_MIC_MUTE,
	IAUDIOFLINGER_GET_MIC_MUTE,
	IAUDIOFLINGER_IS_MUSIC_ACTIVE,
	IAUDIOFLINGER_SET_PARAMETERS,
	IAUDIOFLINGER_GET_PARAMETERS,
	IAUDIOFLINGER_REGISTER_CLIENT,
	IAUDIOFLINGER_GET_INPUTBUFFERSIZE,
	IAUDIOFLINGER_OPEN_OUTPUT,
	IAUDIOFLINGER_OPEN_DUPLICATE_OUTPUT,
	IAUDIOFLINGER_CLOSE_OUTPUT,
	IAUDIOFLINGER_SUSPEND_OUTPUT,
	IAUDIOFLINGER_RESTORE_OUTPUT,
	IAUDIOFLINGER_OPEN_INPUT,
	IAUDIOFLINGER_CLOSE_INPUT,
	IAUDIOFLINGER_SET_STREAM_OUTPUT,
	IAUDIOFLINGER_SET_VOICE_VOLUME,
};

struct af_createTrack_args {
	uint32_t target_binder;
	int funcID;
	uint32_t pid;
	int streamType;
	uint32_t sampleRate;
	int format;
	int channelCount;
	int frameCount;
	uint32_t flags;
	void *sharedBuffer;
	int output;
};
struct af_createTrack_rets {
	int status;
	uint32_t trackBinder;
};

struct af_openRecord_args {
	uint32_t target_binder;
	int funcID;
	uint32_t pid;
	int input;
	uint32_t sampleRate;
	int format;
	int channelCount;
	int frameCount;
	uint32_t flags;
};
struct af_openRecord_rets {
	int status;
	uint32_t recordBinder;
};

struct af_setMasterVolume_args {
	uint32_t target_binder;
	int funcID;
	float volume;
};
struct af_masterVolume_rets {
	int status;
	float volume;
};
struct af_setMasterMute_args {
	uint32_t target_binder;
	int funcID;
	bool mute;
};
struct af_masterMute_rets {
	int status;
	bool mute;
};

/* Followed by keyValuePairs_bytes bytes of "key=value;..." (no NUL). */
struct af_setParameters_args {
	uint32_t target_binder;
	int funcID;
	int ioHandle;
	size_t keyValuePairs_bytes;
};
/* Followed by keys_bytes bytes of "key;key;...". */
struct af_getParameters_args {
	uint32_t target_binder;
	int funcID;
	int ioHandle;
	size_t keys_bytes;
};
/* Followed by keyValuePairs_bytes bytes of the reply string. */
struct af_getParameters_rets {
	size_t keyValuePairs_bytes;
};

/* ---- IAudioPolicyService ------------------------------------------------- */

enum {
	IAUDIOPOLICYSERVICE_GETOUTPUT,
	IAUDIOPOLICYSERVICE_STARTOUTPUT,
	IAUDIOPOLICYSERVICE_STOPOUTPUT,
	IAUDIOPOLICYSERVICE_RELEASEOUTPUT,
	IAUDIOPOLICYSERVICE_GETINPUT,
	IAUDIOPOLICYSERVICE_STARTINPUT,
	IAUDIOPOLICYSERVICE_STOPINPUT,
	IAUDIOPOLICYSERVICE_RELEASEINPUT,
};

struct aps_getOutput_args {
	uint32_t target_binder;
	int funcID;
	int stream;
	uint32_t samplingRate;
	uint32_t format;
	uint32_t channels;
	uint32_t flags;
};
struct aps_getOutput_rets {
	int output;
};
struct aps_getInput_args {
	uint32_t target_binder;
	int funcID;
	int inputSource;
	uint32_t samplingRate;
	uint32_t format;
	uint32_t channels;
	uint32_t acoustics;
};
struct aps_getInput_rets {
	int input;
};

/* ---- IAudioTrack / IAudioRecord ------------------------------------------ */

enum {
	IAUDIOTRACK_GET_CBLK,
	IAUDIOTRACK_START,
	IAUDIOTRACK_STOP,
	IAUDIOTRACK_FLUSH,
	IAUDIOTRACK_MUTE,
	IAUDIOTRACK_PAUSE,
};

struct track_mute_args {
	uint32_t target_binder;
	int funcID;
	int bMute;
};

enum {
	IAUDIORECORD_GET_CBLK,
	IAUDIORECORD_START,
	IAUDIORECORD_STOP,
};

struct getCblk_rets {
	void *cblk;
};

/* ---- shared control block (AudioTrackShared.h) --------------------------- */

#define CBLK_ALIGNED __attribute__((aligned(IC_MAX_DCACHE_LINESIZE)))

/* Every field on its own cache line: each core writes back only its own. */
typedef struct audio_track_cblk {
	uint32_t CBLK_ALIGNED frameCount;
	int      CBLK_ALIGNED streamID;
	uint32_t CBLK_ALIGNED loopStart;
	uint32_t CBLK_ALIGNED loopEnd;
	int      CBLK_ALIGNED loopCount;
	volatile union {
		uint16_t CBLK_ALIGNED volume[2];
		uint32_t CBLK_ALIGNED volumeLR;
	};
	uint32_t CBLK_ALIGNED sampleRate;
	uint32_t CBLK_ALIGNED frameSize;
	uint8_t  CBLK_ALIGNED channels;
	uint8_t  CBLK_ALIGNED flowControlFlag;
	uint8_t  CBLK_ALIGNED out;
	uint8_t  CBLK_ALIGNED forceReady;
	uint16_t CBLK_ALIGNED bufferTimeoutMs;
	uint16_t CBLK_ALIGNED waitTimeMs;
} audio_track_cblk_t;

/* AudioTrackShared.h */
#define MAX_STARTUP_TIMEOUT_MS 3000
#define MAX_RUN_TIMEOUT_MS     1000

#endif /* AF_PROTO_H */
