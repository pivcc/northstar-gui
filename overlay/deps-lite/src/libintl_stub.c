/* libintl-8.dll — GNU gettext, minus the translation catalogue.
 *
 * glib and fontconfig both link against libintl for exactly one thing: looking
 * up a translated string for the current locale. This build ships no message
 * catalogues (there is no etc/locale in the package), and GNU gettext's
 * documented behaviour with an empty catalogue is to return the msgid
 * unchanged. So does this implementation -- identical observable behaviour,
 * without the 290 KB DLL and the 1.08 MB libiconv it drags along.
 *
 * 1 MB of libiconv for nothing is the real prize: libintl is the only thing in
 * the whole dependency closure that links it. glib has its own win_iconv.c
 * compiled in, so nothing loses character-set support.
 *
 * The printf family is forwarded to the C runtime rather than reimplemented:
 * gettext overrides those to translate the format string, but with no
 * catalogue the correct behaviour is the plain CRT call.
 *
 * Build (see build-lite-deps.sh):
 *   gcc -shared -O2 -static-libgcc -o libintl-8.dll libintl_stub.c
 *
 * Copyright 2026 Andreas Røsdal
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <locale.h>

#ifdef _WIN32
#  define NS_EXPORT __declspec(dllexport)
#else
#  define NS_EXPORT
#endif

/* ---------------------------------------------------------------- */
/* Lookup: no catalogue, so the msgid is the answer                  */
/* ---------------------------------------------------------------- */

NS_EXPORT char *
libintl_gettext(const char *msgid)
{
    return (char *)msgid;
}

NS_EXPORT char *
libintl_dgettext(const char *domainname, const char *msgid)
{
    (void)domainname;
    return (char *)msgid;
}

NS_EXPORT char *
libintl_dcgettext(const char *domainname, const char *msgid, int category)
{
    (void)domainname;
    (void)category;
    return (char *)msgid;
}

/* English plural rule is the fallback every catalogue defaults to when it has
 * no Plural-Forms header -- and with no catalogue at all, n == 1 is all we
 * have to go on. */
NS_EXPORT char *
libintl_dngettext(const char *domainname, const char *msgid,
                  const char *msgid_plural, unsigned long int n)
{
    (void)domainname;
    return (char *)(n == 1 ? msgid : msgid_plural);
}

NS_EXPORT char *
libintl_textdomain(const char *domainname)
{
    return (char *)(domainname ? domainname : "");
}

NS_EXPORT char *
libintl_bindtextdomain(const char *domainname, const char *dirname)
{
    (void)domainname;
    return (char *)dirname;
}

NS_EXPORT char *
libintl_bind_textdomain_codeset(const char *domainname, const char *codeset)
{
    (void)domainname;
    return (char *)codeset;
}

/* Forwarded, not stubbed: glib calls this during startup to switch the CRT
 * into the user's locale, and g_get_charset() derives the filesystem encoding
 * from whatever the CRT then reports. A no-op here would leave the process in
 * the "C" locale and make non-ASCII paths look like ANSI rather than UTF-8.
 *
 * GNU's implementation never returns NULL; the CRT does whenever the requested
 * locale is not installed (glib asks for "" then falls back to a series of
 * guesses). Returning NULL makes glib dereference it, so substitute "C". */
NS_EXPORT char *
libintl_setlocale(int category, const char *locale)
{
    char *result = setlocale(category, locale);
    return result ? result : (char *)"C";
}

/* ---------------------------------------------------------------- */
/* printf family: hand straight to the CRT                           */
/* ---------------------------------------------------------------- */

NS_EXPORT int
libintl_sprintf(char *str, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int r = vsprintf(str, format, ap);
    va_end(ap);
    return r;
}

NS_EXPORT int
libintl_snprintf(char *str, size_t size, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int r = vsnprintf(str, size, format, ap);
    va_end(ap);
    return r;
}

NS_EXPORT int
libintl_vsnprintf(char *str, size_t size, const char *format, va_list ap)
{
    return vsnprintf(str, size, format, ap);
}

NS_EXPORT int
libintl_fprintf(FILE *stream, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int r = vfprintf(stream, format, ap);
    va_end(ap);
    return r;
}

NS_EXPORT int
libintl_vfprintf(FILE *stream, const char *format, va_list ap)
{
    return vfprintf(stream, format, ap);
}

/* GNU gettext exports the bare printf family under dunder names as well as
 * under libintl_*. The reason is the replacement macro in libintl.h: code that
 * calls printf() compiles to a call to __printf__ so that gettext can swap the
 * format string, while code that wants the real CRT function can still say
 * printf(). libfontconfig in this toolchain was built against that header and
 * imports libintl-8.dll!__printf__ directly.
 *
 * Miss these and the loader fails with STATUS_ENTRYPOINT_NOT_FOUND (0xC0000139)
 * before main() runs -- a blank screen rather than a missing-DLL dialog. */
NS_EXPORT int
__printf__(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int r = vprintf(format, ap);
    va_end(ap);
    return r;
}

NS_EXPORT int
__fprintf__(FILE *stream, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int r = vfprintf(stream, format, ap);
    va_end(ap);
    return r;
}

NS_EXPORT int
__sprintf__(char *str, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int r = vsprintf(str, format, ap);
    va_end(ap);
    return r;
}

NS_EXPORT int
__snprintf__(char *str, size_t size, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int r = vsnprintf(str, size, format, ap);
    va_end(ap);
    return r;
}

NS_EXPORT int
__vfprintf__(FILE *stream, const char *format, va_list ap)
{
    return vfprintf(stream, format, ap);
}

NS_EXPORT int
__vsnprintf__(char *str, size_t size, const char *format, va_list ap)
{
    return vsnprintf(str, size, format, ap);
}
