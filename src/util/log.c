/*
 * Copyright © 2017 Google, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "c11/threads.h"
#include "util/detect_os.h"
#include "util/log.h"
#include "util/ralloc.h"
#include "util/u_debug.h"

#if DETECT_OS_POSIX
#include <syslog.h>
#include "util/u_process.h"
#endif

#if DETECT_OS_ANDROID
#include <android/log.h>
#endif

#if DETECT_OS_WINDOWS
#include <windows.h>
#endif

#if DETECT_OS_VALI
#include <os/syslog.h>
#endif

enum mesa_log_control {
   MESA_LOG_CONTROL_NULL = 1 << 0,
   MESA_LOG_CONTROL_FILE = 1 << 1,
   MESA_LOG_CONTROL_SYSLOG = 1 << 2,
   MESA_LOG_CONTROL_ANDROID = 1 << 3,
   MESA_LOG_CONTROL_WINDBG = 1 << 4,
   MESA_LOG_CONTROL_LOGGER_MASK = 0xff,

   MESA_LOG_CONTROL_WAIT = 1 << 8,
};

enum logger_vasnprintf_affix {
   LOGGER_VASNPRINTF_AFFIX_TAG = 1 << 0,
   LOGGER_VASNPRINTF_AFFIX_LEVEL = 1 << 1,
   LOGGER_VASNPRINTF_AFFIX_NEWLINE = 1 << 2,
};

static const struct debug_control mesa_log_control_options[] = {
   /* loggers */
   { "null", MESA_LOG_CONTROL_NULL },
   { "file", MESA_LOG_CONTROL_FILE },
   { "syslog", MESA_LOG_CONTROL_SYSLOG },
   { "android", MESA_LOG_CONTROL_ANDROID },
   { "windbg", MESA_LOG_CONTROL_WINDBG },
   /* flags */
   { "wait", MESA_LOG_CONTROL_WAIT },
   { NULL, 0 },
};

static inline const char *
level_to_str(enum mesa_log_level l)
{
   switch (l) {
   case MESA_LOG_ERROR: return "error";
   case MESA_LOG_WARN: return "warning";
   case MESA_LOG_INFO: return "info";
   case MESA_LOG_DEBUG: return "debug";
   case MESA_NUM_LOG_LEVELS:
      break;
   }

   UNREACHABLE("bad mesa_log_level");
}

static enum mesa_log_level
level_from_str(const char *str)
{
   for (unsigned l = 0; l < MESA_NUM_LOG_LEVELS; l++) {
      if (strcmp(level_to_str(l), str) == 0)
         return l;
   }

   return MESA_NUM_LOG_LEVELS;
}

static uint32_t mesa_log_control;
static FILE *mesa_log_file;
static enum mesa_log_level mesa_max_log_level;
static int mesa_log_file_affixes;

static const struct debug_named_value log_prefix_options[] = {
   {"tag",     LOGGER_VASNPRINTF_AFFIX_TAG,     "include log tag"},
   {"level",   LOGGER_VASNPRINTF_AFFIX_LEVEL,   "include log level"},
   DEBUG_NAMED_VALUE_END
};

static void
mesa_log_init_once(void)
{
   mesa_log_control = parse_debug_string(os_get_option("MESA_LOG"),
         mesa_log_control_options);

   if (!(mesa_log_control & MESA_LOG_CONTROL_LOGGER_MASK)) {
      /* pick the default loggers */
#if DETECT_OS_ANDROID
      mesa_log_control |= MESA_LOG_CONTROL_ANDROID;
#elif DETECT_OS_VALI
      /* stderr of a Vali service goes nowhere. The system log reaches the
       * serial console through syslogd.
       */
      mesa_log_control |= MESA_LOG_CONTROL_SYSLOG;
#else
      mesa_log_control |= MESA_LOG_CONTROL_FILE;
#endif

#if DETECT_OS_WINDOWS
      /* stderr from windows applications without console is not usually
       * visible, so communicate with the debugger instead */
      mesa_log_control |= MESA_LOG_CONTROL_WINDBG;
#endif
   }

   mesa_max_log_level = MESA_DEFAULT_LOG_LEVEL;
   const char *log_level = os_get_option("MESA_LOG_LEVEL");
   if (log_level != NULL)
      mesa_max_log_level = level_from_str(log_level);

   mesa_log_file_affixes =
      debug_get_flags_option("MESA_LOG_PREFIX", log_prefix_options,
                             LOGGER_VASNPRINTF_AFFIX_TAG | LOGGER_VASNPRINTF_AFFIX_LEVEL);

   mesa_log_file = stderr;

#if !DETECT_OS_WINDOWS
   if (__normal_user()) {
      FILE *fp = NULL;

#if DETECT_OS_VALI
      /* Vali has no mkstemps, so only a log file named by the user works. */
      const char *log_file = os_get_option("MESA_LOG_FILE");
      if (log_file)
         fp = fopen(log_file, "w");
#else
      if (os_get_option("MESA_LOG_FILE_AUTO")) {
         char log_file[512];
         int fd;

         snprintf(log_file, sizeof(log_file), "/tmp/mesa_%s_%d_XXXXXX.log", util_get_process_name(),
                  getpid());
         fd = mkstemps(log_file, 4);
         if (fd >= 0)
            fp = fdopen(fd, "w");
      } else {
         const char *log_file = os_get_option("MESA_LOG_FILE");
         if (log_file)
            fp = fopen(log_file, "w");
      }
#endif

      if (fp) {
         mesa_log_file = fp;
         mesa_log_control |= MESA_LOG_CONTROL_FILE;
      }
   }
#endif

#if DETECT_OS_POSIX
   if (mesa_log_control & MESA_LOG_CONTROL_SYSLOG)
      openlog(util_get_process_name(), LOG_NDELAY | LOG_PID, LOG_USER);
#endif
}

static void
mesa_log_init(void)
{
   static once_flag once = ONCE_FLAG_INIT;
   call_once(&once, mesa_log_init_once);
}

static void
mesa_warn_invalid_level_once(void)
{
   const char *log_level = os_get_option("MESA_LOG_LEVEL");
   mesa_logw("Invalid log level: \"%s\"", log_level);
}

static void
mesa_warn_invalid_level(void)
{
   static once_flag once = ONCE_FLAG_INIT;
   call_once(&once, mesa_warn_invalid_level_once);
}

void
mesa_log_if_debug(enum mesa_log_level level, const char *outputString)
{
   static int debug = -1;

   /* Init the local 'debug' var once. */
   if (debug == -1) {
      const char *env = os_get_option("MESA_DEBUG");
      bool silent = env && strstr(env, "silent") != NULL;
#ifndef NDEBUG
      /* in debug builds, print messages unless MESA_DEBUG="silent" */
      if (silent)
         debug = 0;
      else
         debug = 1;
#else
      /* in release builds, print messages if any MESA_DEBUG value other than
       * MESA_DEBUG="silent" is set
       */
      debug = env && !silent;
#endif
   }

   /* Now only print the string if we're required to do so. */
   if (debug)
      mesa_log(level, "Mesa", "%s", outputString);
}

/* Try vsnprintf first and fall back to vasprintf if buf is too small.  This
 * function handles all errors and never fails.
 */
static char *
logger_vasnprintf(char *buf,
                  int size,
                  int affixes,
                  enum mesa_log_level level,
                  const char *tag,
                  const char *format,
                  va_list in_va)
{
   struct {
      char *cur;
      int rem;
      int total;
      bool invalid;
   } state = {
      .cur = buf,
      .rem = size,
   };

   va_list va;
   va_copy(va, in_va);

#define APPEND(state, func, ...)                                     \
   do {                                                              \
      int ret = func(state.cur, state.rem, __VA_ARGS__);             \
      if (ret < 0) {                                                 \
         state.invalid = true;                                       \
      }  else {                                                      \
         state.total += ret;                                         \
         if (ret >= state.rem)                                       \
            ret = state.rem;                                         \
         state.cur += ret;                                           \
         state.rem -= ret;                                           \
      }                                                              \
   } while (false)

   if (affixes & LOGGER_VASNPRINTF_AFFIX_TAG)
      APPEND(state, snprintf, "%s: ", tag);
   if (affixes & LOGGER_VASNPRINTF_AFFIX_LEVEL)
      APPEND(state, snprintf, "%s: ", level_to_str(level));

   APPEND(state, vsnprintf, format, va);

   if (affixes & LOGGER_VASNPRINTF_AFFIX_NEWLINE) {
      if (state.cur == buf || state.cur[-1] != '\n')
         APPEND(state, snprintf, "\n");
   }
#undef APPEND

   assert(size >= 64);
   if (state.invalid) {
      strncpy(buf, "invalid message format", size);
   } else if (state.total >= size) {
      /* print again into alloc to avoid truncation */
      void *alloc = malloc(state.total + 1);
      if (alloc) {
         buf = logger_vasnprintf(alloc, state.total + 1, affixes, level, tag,
               format, in_va);
         assert(buf == alloc);
      } else {
         /* pretty-truncate the message */
         strncpy(buf + size - 4, "...", 4);
      }
   }

   va_end(va);

   return buf;
}

static void
logger_file(enum mesa_log_level level,
            const char *tag,
            const char *format,
            va_list va)
{
   FILE *fp = mesa_log_file;
   char local_msg[1024];
   char *msg = logger_vasnprintf(local_msg, sizeof(local_msg),
         mesa_log_file_affixes |
         LOGGER_VASNPRINTF_AFFIX_NEWLINE,
         level, tag, format, va);

   fprintf(fp, "%s", msg);
   fflush(fp);

   if (msg != local_msg)
      free(msg);
}

#if DETECT_OS_POSIX

static inline int
level_to_syslog(enum mesa_log_level l)
{
   switch (l) {
   case MESA_LOG_ERROR: return LOG_ERR;
   case MESA_LOG_WARN: return LOG_WARNING;
   case MESA_LOG_INFO: return LOG_INFO;
   case MESA_LOG_DEBUG: return LOG_DEBUG;
   case MESA_NUM_LOG_LEVELS:
      break;
   }

   UNREACHABLE("bad mesa_log_level");
}

static void
logger_syslog(enum mesa_log_level level,
              const char *tag,
              const char *format,
              va_list va)
{
   char local_msg[1024];
   char *msg = logger_vasnprintf(local_msg, sizeof(local_msg),
         LOGGER_VASNPRINTF_AFFIX_TAG, level, tag, format, va);

   syslog(level_to_syslog(level), "%s", msg);

   if (msg != local_msg)
      free(msg);
}

#endif /* DETECT_OS_POSIX */

#if DETECT_OS_VALI

/*
 * The "syslog" logger on Vali writes to the Vali system log (OSSysLogWrite).
 * It is the default logger there. syslogd prints each message of the system
 * log as one line on the serial console.
 *
 * The system log keeps at most OSKERNELLOG_MESSAGE_MAX (255) bytes of a
 * message and drops the rest. A Mesa message that does not fit is therefore
 * split into several messages, so the end of a long message, which often
 * holds the reason for a failure, is not lost. A line break inside a Mesa
 * message also starts a new message.
 *
 * A message that fits is written as "<tag>: <text>". The parts of a split
 * message are written as "<tag> (<part>/<parts>): <text>". One Mesa message
 * gives at most VALI_LOG_MAX_PARTS parts. Every byte costs time on the
 * serial console (about 0.09 ms on a Raspberry Pi 4), so a message that
 * needs more parts is cut after the last part, and that part ends with the
 * number of bytes that were left out.
 */

/* Most parts that one Mesa message is split into. One digit each, so the
 * prefix " (n/m): " of a part is always 8 bytes long.
 */
#define VALI_LOG_MAX_PARTS 8
#define VALI_LOG_PART_PREFIX_BYTES 8

/* A tag longer than this is cut, so the text keeps most of each message. */
#define VALI_LOG_TAG_MAX_BYTES 32

/* Room kept at the end of the last part of a cut message for the note
 * " [cut, <n> more bytes]".
 */
#define VALI_LOG_CUT_NOTE_BYTES 40

static inline enum OSSysLogLevel
level_to_vali(enum mesa_log_level l)
{
   switch (l) {
   case MESA_LOG_ERROR: return OSSYSLOGLEVEL_ERROR;
   case MESA_LOG_WARN: return OSSYSLOGLEVEL_WARNING;
   case MESA_LOG_INFO: return OSSYSLOGLEVEL_TRACE;
   case MESA_LOG_DEBUG: return OSSYSLOGLEVEL_DEBUG;
   case MESA_NUM_LOG_LEVELS:
      break;
   }

   UNREACHABLE("bad mesa_log_level");
}

/*
 * Finds the next part of a message, starting at *pos. A part ends at a line
 * break or after width bytes, whichever comes first, and never inside a
 * UTF-8 character. Line breaks before the part are skipped, so empty lines
 * give no part. Moves *pos to the end of the part and returns its length,
 * which is 0 at the end of the message.
 */
static size_t
vali_log_next_part(const char *msg, size_t *pos, size_t width)
{
   size_t start;
   size_t length;

   while (msg[*pos] == '\n')
      (*pos)++;

   start = *pos;
   length = strcspn(msg + start, "\n");
   if (length > width) {
      length = width;

      /* Bytes 10xxxxxx continue a UTF-8 character. Move the end back to
       * the first byte of that character. Text that is not UTF-8 is cut at
       * the width.
       */
      while (length > 0 && ((unsigned char)msg[start + length] & 0xC0) == 0x80)
         length--;
      if (length == 0)
         length = width;
   }

   *pos = start + length;
   return length;
}

/* Counts the parts of a message with at most width bytes of text each. */
static unsigned
vali_log_count_parts(const char *msg, size_t width)
{
   unsigned parts = 0;
   size_t pos = 0;

   while (vali_log_next_part(msg, &pos, width) > 0)
      parts++;
   return parts;
}

static void
logger_syslog(enum mesa_log_level level,
              const char *tag,
              const char *format,
              va_list va)
{
   char local_msg[1024];
   char *msg = logger_vasnprintf(local_msg, sizeof(local_msg), 0, level, tag,
         format, va);
   enum OSSysLogLevel vali_level = level_to_vali(level);
   int tag_length = (int)strnlen(tag, VALI_LOG_TAG_MAX_BYTES);
   size_t single_width = OSKERNELLOG_MESSAGE_MAX - tag_length - 2;
   size_t part_width = OSKERNELLOG_MESSAGE_MAX - tag_length -
                       VALI_LOG_PART_PREFIX_BYTES;
   unsigned parts;
   unsigned shown;
   size_t pos = 0;
   size_t length;

   /* A message that fits one entry of the system log, the usual case. An
    * empty message still gives one line with the tag.
    */
   if (vali_log_count_parts(msg, single_width) <= 1) {
      length = vali_log_next_part(msg, &pos, single_width);
      OSSysLogWrite(vali_level, "%.*s: %.*s", tag_length, tag, (int)length,
                    msg + pos - length);
      goto done;
   }

   parts = vali_log_count_parts(msg, part_width);
   shown = MIN2(parts, VALI_LOG_MAX_PARTS);
   for (unsigned part = 1; part <= shown; part++) {
      bool cut = part == VALI_LOG_MAX_PARTS && parts > VALI_LOG_MAX_PARTS;
      size_t width = cut ? part_width - VALI_LOG_CUT_NOTE_BYTES : part_width;

      length = vali_log_next_part(msg, &pos, width);
      if (cut) {
         OSSysLogWrite(vali_level, "%.*s (%u/%u): %.*s [cut, %u more bytes]",
                       tag_length, tag, part, shown, (int)length,
                       msg + pos - length, (unsigned)strlen(msg + pos));
      } else {
         OSSysLogWrite(vali_level, "%.*s (%u/%u): %.*s", tag_length, tag,
                       part, shown, (int)length, msg + pos - length);
      }
   }

done:
   if (msg != local_msg)
      free(msg);
}

#endif /* DETECT_OS_VALI */

#if DETECT_OS_ANDROID

static inline android_LogPriority
level_to_android(enum mesa_log_level l)
{
   switch (l) {
   case MESA_LOG_ERROR: return ANDROID_LOG_ERROR;
   case MESA_LOG_WARN: return ANDROID_LOG_WARN;
   case MESA_LOG_INFO: return ANDROID_LOG_INFO;
   case MESA_LOG_DEBUG: return ANDROID_LOG_DEBUG;
   case MESA_NUM_LOG_LEVELS:
      break;
   }

   UNREACHABLE("bad mesa_log_level");
}

static void
logger_android(enum mesa_log_level level,
               const char *tag,
               const char *format,
               va_list va)
{
   /* Android can truncate/drop messages
    *
    *  - the internal buffer for vsnprintf has a fixed size (usually 1024)
    *  - the socket to logd is non-blocking
    *
    * and provides no way to detect.  Try our best.
    */
   char local_msg[1024];
   char *msg = logger_vasnprintf(local_msg, sizeof(local_msg), 0, level, tag,
         format, va);

   __android_log_write(level_to_android(level), tag, msg);

   if (msg != local_msg)
      free(msg);

   /* increase the chance of logd doing its part */
   if (mesa_log_control & MESA_LOG_CONTROL_WAIT)
      thrd_yield();
}

#endif /* DETECT_OS_ANDROID */

#if DETECT_OS_WINDOWS

static void
logger_windbg(enum mesa_log_level level,
              const char *tag,
              const char *format,
              va_list va)
{
   char local_msg[1024];
   char *msg = logger_vasnprintf(local_msg, sizeof(local_msg),
         LOGGER_VASNPRINTF_AFFIX_TAG |
         LOGGER_VASNPRINTF_AFFIX_LEVEL |
         LOGGER_VASNPRINTF_AFFIX_NEWLINE,
         level, tag, format, va);

   OutputDebugStringA(msg);

   if (msg != local_msg)
      free(msg);
}

#endif /* DETECT_OS_WINDOWS */

/* This is for use with debug functions that take a FILE, such as
 * nir_print_shader, although switching to nir_log_shader* is preferred.
 */
FILE *
mesa_log_get_file(void)
{
   mesa_log_init();
   return mesa_log_file;
}

void
mesa_log(enum mesa_log_level level, const char *tag, const char *format, ...)
{
   va_list va;

   va_start(va, format);
   mesa_log_v(level, tag, format, va);
   va_end(va);
}

void
mesa_log_v(enum mesa_log_level level, const char *tag, const char *format,
            va_list va)
{
   static const struct {
      enum mesa_log_control bit;
      void (*log)(enum mesa_log_level level,
                  const char *tag,
                  const char *format,
                  va_list va);
   } loggers[] = {
      { MESA_LOG_CONTROL_FILE, logger_file },
#if DETECT_OS_POSIX || DETECT_OS_VALI
      { MESA_LOG_CONTROL_SYSLOG, logger_syslog },
#endif
#if DETECT_OS_ANDROID
      { MESA_LOG_CONTROL_ANDROID, logger_android },
#endif
#if DETECT_OS_WINDOWS
      { MESA_LOG_CONTROL_WINDBG, logger_windbg },
#endif
   };

   mesa_log_init();

   if (unlikely(mesa_max_log_level >= MESA_NUM_LOG_LEVELS)) {
      /* Set to the default since this function will call back into mesa_log()
       * and we don't want to recurse back into the once.
       */
      mesa_max_log_level = MESA_DEFAULT_LOG_LEVEL;
      mesa_warn_invalid_level();
   }

   if (level > mesa_max_log_level)
      return;

   for (uint32_t i = 0; i < ARRAY_SIZE(loggers); i++) {
      if (mesa_log_control & loggers[i].bit) {
         va_list copy;
         va_copy(copy, va);
         loggers[i].log(level, tag, format, copy);
         va_end(copy);
      }
   }
}

void
_mesa_log(const char *fmtString, ...)
{
   char s[MAX_LOG_MESSAGE_LENGTH];
   va_list args;
   va_start(args, fmtString);
   vsnprintf(s, MAX_LOG_MESSAGE_LENGTH, fmtString, args);
   va_end(args);
   mesa_log_if_debug(MESA_LOG_INFO, s);
}

void
_mesa_log_direct(const char *string)
{
   mesa_log_if_debug(MESA_LOG_INFO, string);
}

struct log_stream *
_mesa_log_stream_create(enum mesa_log_level level, const char *tag)
{
   struct log_stream *stream = ralloc(NULL, struct log_stream);
   stream->level = level;
   stream->tag = tag;
   stream->msg = ralloc_strdup(stream, "");
   stream->pos = 0;
   return stream;
}

void
mesa_log_stream_destroy(struct log_stream *stream)
{
   /* If you left trailing stuff in the log stream, flush it out as a line. */
   if (stream->pos != 0)
      mesa_log(stream->level, stream->tag, "%s", stream->msg);

   ralloc_free(stream);
}

static void
mesa_log_stream_flush(struct log_stream *stream, size_t scan_offset)
{
   char *end;
   char *next = stream->msg;
   while ((end = strchr(stream->msg + scan_offset, '\n'))) {
      *end = 0;
      mesa_log(stream->level, stream->tag, "%s", next);
      next = end + 1;
      scan_offset = next - stream->msg;
   }
   if (next != stream->msg) {
      /* Clear out the lines we printed and move any trailing chars to the start. */
      size_t remaining = stream->msg + stream->pos - next;
      memmove(stream->msg, next, remaining);
      stream->pos = remaining;
   }
}

void mesa_log_stream_printf(struct log_stream *stream, const char *format, ...)
{
   size_t old_pos = stream->pos;

   va_list va;
   va_start(va, format);
   ralloc_vasprintf_rewrite_tail(&stream->msg, &stream->pos, format, va);
   va_end(va);

   mesa_log_stream_flush(stream, old_pos);
}

void
_mesa_log_multiline(enum mesa_log_level level, const char *tag, const char *lines)
{
   struct log_stream tmp = {
      .level = level,
      .tag = tag,
      .msg = strdup(lines),
      .pos = strlen(lines),
   };
   mesa_log_stream_flush(&tmp, 0);
   free(tmp.msg);
}
