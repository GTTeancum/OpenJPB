/* Wide-character classification and case mapping for the Xbox build.

   nxdk declares these (pdclib <wctype.h>) but its xboxrt implementation,
   lib/xboxrt/libc_extensions/wctype_ext_.c, is a set of stubs that each call
   assert(0). Its assert disables interrupts and halts, so the first call
   locked the console: shared text code (portable_text.c's button tags, first
   reached by the end-of-level award details) uses iswlower and towupper.

   All twelve are defined here so the library member is never linked (a
   partial set would pull it in and clash). They cover what the game's text
   uses: ASCII, Latin-1, Latin Extended-A (Western and Central European
   languages), and basic Greek and Cyrillic. Other code points are treated as
   caseless letters-or-symbols, as a C locale without tables would. */
#include <wctype.h>

/* Latin Extended-A, U+0100..U+017F: case pairs alternate even/odd except
   in U+0139..U+0148 and U+0179..U+017E, where they alternate odd/even. */
static int latin_ext_a_upper(wint_t wc)
{
    if (wc >= 0x100 && wc <= 0x137) return (wc & 1) == 0;
    if (wc >= 0x139 && wc <= 0x148) return (wc & 1) == 1;
    if (wc >= 0x14A && wc <= 0x177) return (wc & 1) == 0;
    if (wc == 0x178) return 1;                       /* Y with diaeresis */
    if (wc >= 0x179 && wc <= 0x17E) return (wc & 1) == 1;
    return 0;
}

static int latin_ext_a_lower(wint_t wc)
{
    if (wc >= 0x100 && wc <= 0x137) return (wc & 1) == 1;
    if (wc == 0x138) return 1;                       /* kra */
    if (wc >= 0x139 && wc <= 0x148) return (wc & 1) == 0;
    if (wc == 0x149) return 1;                       /* n preceded by apostrophe */
    if (wc >= 0x14A && wc <= 0x177) return (wc & 1) == 1;
    if (wc >= 0x179 && wc <= 0x17E) return (wc & 1) == 0;
    if (wc == 0x17F) return 1;                       /* long s */
    return 0;
}

int iswupper(wint_t wc)
{
    if (wc >= L'A' && wc <= L'Z') return 1;
    if (wc >= 0xC0 && wc <= 0xDE && wc != 0xD7) return 1;
    if (latin_ext_a_upper(wc)) return 1;
    if (wc >= 0x391 && wc <= 0x3A9 && wc != 0x3A2) return 1; /* Greek */
    if (wc >= 0x400 && wc <= 0x42F) return 1;                /* Cyrillic */
    return 0;
}

int iswlower(wint_t wc)
{
    if (wc >= L'a' && wc <= L'z') return 1;
    if (wc >= 0xDF && wc <= 0xFF && wc != 0xF7) return 1;
    if (latin_ext_a_lower(wc)) return 1;
    if (wc >= 0x3AC && wc <= 0x3CE) return 1;                /* Greek */
    if (wc >= 0x430 && wc <= 0x45F) return 1;                /* Cyrillic */
    return 0;
}

wint_t towupper(wint_t wc)
{
    if (wc >= L'a' && wc <= L'z') return wc - 0x20;
    if (wc >= 0xE0 && wc <= 0xFE && wc != 0xF7) return wc - 0x20;
    if (wc == 0xFF) return 0x178;
    if (wc >= 0x100 && wc <= 0x17E && latin_ext_a_lower(wc) &&
        wc != 0x138 && wc != 0x149) return wc - 1;
    if (wc == 0x17F) return L'S';
    if (wc >= 0x3B1 && wc <= 0x3C9 && wc != 0x3C2) return wc - 0x20;
    if (wc == 0x3C2) return 0x3A3;                           /* final sigma */
    if (wc >= 0x430 && wc <= 0x44F) return wc - 0x20;
    if (wc >= 0x450 && wc <= 0x45F) return wc - 0x50;
    return wc;
}

wint_t towlower(wint_t wc)
{
    if (wc >= L'A' && wc <= L'Z') return wc + 0x20;
    if (wc >= 0xC0 && wc <= 0xDE && wc != 0xD7) return wc + 0x20;
    if (wc == 0x178) return 0xFF;
    if (wc >= 0x100 && wc <= 0x17E && latin_ext_a_upper(wc)) return wc + 1;
    if (wc >= 0x391 && wc <= 0x3A9 && wc != 0x3A2) return wc + 0x20;
    if (wc >= 0x410 && wc <= 0x42F) return wc + 0x20;
    if (wc >= 0x400 && wc <= 0x40F) return wc + 0x50;
    return wc;
}

int iswdigit(wint_t wc)
{
    return wc >= L'0' && wc <= L'9';
}

int iswxdigit(wint_t wc)
{
    return iswdigit(wc) || (wc >= L'a' && wc <= L'f') ||
        (wc >= L'A' && wc <= L'F');
}

int iswspace(wint_t wc)
{
    return wc == L' ' || (wc >= 0x09 && wc <= 0x0D) || wc == 0x85 ||
        wc == 0xA0 || wc == 0x1680 || (wc >= 0x2000 && wc <= 0x200A) ||
        wc == 0x2028 || wc == 0x2029 || wc == 0x202F || wc == 0x205F ||
        wc == 0x3000;
}

int iswblank(wint_t wc)
{
    return wc == L' ' || wc == L'\t' || wc == 0xA0 || wc == 0x1680 ||
        (wc >= 0x2000 && wc <= 0x200A) || wc == 0x202F || wc == 0x205F ||
        wc == 0x3000;
}

int iswcntrl(wint_t wc)
{
    return wc < 0x20 || (wc >= 0x7F && wc <= 0x9F) || wc == 0x2028 ||
        wc == 0x2029;
}

int iswalpha(wint_t wc)
{
    if (iswupper(wc) || iswlower(wc)) return 1;
    if (wc == 0xAA || wc == 0xBA) return 1;          /* ordinal indicators */
    /* Caseless letters beyond the tables above (e.g. CJK) are treated as
       alphabetic so text is never misclassified as punctuation. */
    return wc >= 0x0180 && !iswspace(wc) && !iswcntrl(wc) &&
        !(wc >= 0x2000 && wc <= 0x2BFF) && !(wc >= 0x3000 && wc <= 0x303F);
}

int iswprint(wint_t wc)
{
    return wc != WEOF && !iswcntrl(wc) && wc <= 0x10FFFF &&
        !(wc >= 0xD800 && wc <= 0xDFFF);
}

int iswpunct(wint_t wc)
{
    return iswprint(wc) && !iswspace(wc) && !iswalpha(wc) && !iswdigit(wc);
}
