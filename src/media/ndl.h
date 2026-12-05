/* media/ndl.h - hardware video/audio output through LG's NDL DirectMedia.
 *
 * On the TV (HOTARU_HAVE_NDL, set by CMakeLists.txt when the NDL headers are found in
 * the SDK sysroot; the library itself is opened at runtime) this feeds the stream's H.264/H.265 NAL units and
 * decoded PCM straight into the hardware decoder: NDL_DirectMediaInit, the v2 load and play calls (or the v1
 * separate video/audio ones), NDL_DirectMediaUnload/Quit. The library is
 * opened at runtime (dlopen) and its entry points resolved by name: a webOS 4 TV
 * has only the v1 API, where a plain call to NDL_DirectMediaLoad() would abort the
 * process. ndl_available() is the runtime answer and ndl_unavailable_detail() the
 * reason. Elsewhere (host tests, simulator) every call is an honest stub and
 * ndl_available() returns false.
 *
 * The session drives this from libchiaki's threads: ndl_open() once before the
 * session starts, ndl_push_video()/ndl_push_audio() per frame, ndl_close() when
 * it ends. NDL draws on a hardware video plane, not into the LVGL framebuffer:
 * how that plane composes with the SDL app surface is unverified on this TV
 * (see docs/STATUS.md).
 */
#ifndef HOTARU_NDL_H
#define HOTARU_NDL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../config/config.h"

bool ndl_available(void); /* true when the TV's libNDL_directmedia has the v2 API (webOS 5+) or the v1 one */
const char *ndl_unavailable_detail(void); /* why not, for the log: the missing symbol or library */

/* true on a TV with only the v1 API (webOS 4 and older): H.264 SDR is all it can decode through NDL */
bool ndl_h264_only(void);

/* what ndl_open() got. A refusal is final for this attempt: on a v1 TV, DirectMediaInit or DirectVideoOpen said
 * no (the video open is tried twice, with a DirectMediaQuit and a fresh init between), so no picture can show and
 * nothing is left open. A failure is the old best effort: no NDL in this build, or a v2 init or load that failed,
 * after which the session runs without a picture as before. On v1 a refused audio open is neither: the picture
 * plays without sound, and the log says "No sound". */
typedef enum { NDL_OPEN_OK, NDL_OPEN_FAILED, NDL_OPEN_REFUSED } ndl_result_t;

ndl_result_t ndl_open(const stream_settings_t *stream); /* init + load (v2) or video/audio open (v1): codec, size,
                                                           PCM 48 kHz stereo */
void ndl_close(void);                                   /* unload + quit; safe after any ndl_open() result */

bool ndl_push_video(const uint8_t *nal, size_t len, int64_t pts_us);
bool ndl_push_audio(const uint8_t *pcm, size_t len, int64_t pts_us); /* S16LE stereo; false while there is no sound */

/* diagnostics, -1 when unknown: decoded frames waiting in NDL's render queue, and the PCM
 * NDL holds that is not played yet (call from the thread that feeds that stream) */
int ndl_video_buffered(void);
int ndl_audio_buffered_ms(void);

#endif
