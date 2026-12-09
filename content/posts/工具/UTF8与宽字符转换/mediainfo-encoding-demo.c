/*
 * Extracted from CineDeck c_core/src/mediainfo_export.c.
 * The two conversion functions below preserve the original implementation.
 * This reading sample has no main function and does not load MediaInfo.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#if defined(_WIN32)
#include <windows.h>
#endif

static wchar_t *utf8_to_wide(const char *utf8_str)
{
    if (!utf8_str)
    {
        return NULL;
    }

#if defined(_WIN32)
    int wide_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8_str, -1, NULL, 0);
    if (wide_len <= 0)
    {
        return NULL;
    }

    wchar_t *wide_buf = (wchar_t *)malloc((size_t)wide_len * sizeof(wchar_t));
    if (!wide_buf)
    {
        return NULL;
    }

    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, utf8_str, -1, wide_buf, wide_len) <= 0)
    {
        free(wide_buf);
        return NULL;
    }
    return wide_buf;
#else
    size_t byte_len = strlen(utf8_str);
    /* 每个 UTF-8 码点至少占 1 字节，因此码点数不会超过字节数 */
    wchar_t *wide_buf = (wchar_t *)malloc((byte_len + 1U) * sizeof(wchar_t));
    if (!wide_buf)
    {
        return NULL;
    }

    size_t i = 0;
    size_t out_len = 0;
    while (i < byte_len)
    {
        unsigned char first = (unsigned char)utf8_str[i];
        uint32_t code_point = 0;
        size_t extra_bytes = 0;

        if (first < 0x80U)
        {
            code_point = first;
        }
        else if ((first & 0xE0U) == 0xC0U)
        {
            code_point = first & 0x1FU;
            extra_bytes = 1;
        }
        else if ((first & 0xF0U) == 0xE0U)
        {
            code_point = first & 0x0FU;
            extra_bytes = 2;
        }
        else if ((first & 0xF8U) == 0xF0U)
        {
            code_point = first & 0x07U;
            extra_bytes = 3;
        }
        else
        {
            free(wide_buf);
            return NULL;
        }

        if (i + extra_bytes >= byte_len)
        {
            free(wide_buf);
            return NULL;
        }

        for (size_t k = 1; k <= extra_bytes; ++k)
        {
            unsigned char next = (unsigned char)utf8_str[i + k];
            if ((next & 0xC0U) != 0x80U)
            {
                free(wide_buf);
                return NULL;
            }
            code_point = (code_point << 6) | (uint32_t)(next & 0x3FU);
        }

        /* 拒绝过长编码、UTF-16 代理区与非法码点 */
        if ((extra_bytes == 1 && code_point < 0x80U) ||
            (extra_bytes == 2 && code_point < 0x800U) ||
            (extra_bytes == 3 && code_point < 0x10000U) ||
            (code_point >= 0xD800U && code_point <= 0xDFFFU) ||
            code_point > 0x10FFFFU)
        {
            free(wide_buf);
            return NULL;
        }

        wide_buf[out_len++] = (wchar_t)code_point;
        i += extra_bytes + 1U;
    }

    wide_buf[out_len] = L'\0';
    return wide_buf;
#endif
}

static char *wide_to_utf8(const wchar_t *wide_str, size_t *out_len)
{
    if (!wide_str || !out_len)
    {
        return NULL;
    }

#if defined(_WIN32)
    int utf8_len = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide_str, -1, NULL, 0, NULL, NULL);
    if (utf8_len <= 1)
    {
        return NULL;
    }

    char *utf8_buf = (char *)malloc((size_t)utf8_len);
    if (!utf8_buf)
    {
        return NULL;
    }

    int converted = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide_str, -1, utf8_buf, utf8_len, NULL, NULL);
    if (converted <= 1)
    {
        free(utf8_buf);
        return NULL;
    }

    *out_len = (size_t)(converted - 1);
    return utf8_buf;
#else
    size_t wide_len = wcslen(wide_str);
    size_t byte_len = 0;

    /* 第一遍：校验码点并计算 UTF-8 字节数 */
    for (size_t i = 0; i < wide_len; ++i)
    {
        uint32_t code_point = (uint32_t)wide_str[i];
        if (code_point > 0x10FFFFU ||
            (code_point >= 0xD800U && code_point <= 0xDFFFU))
        {
            return NULL;
        }

        if (code_point <= 0x7FU)
        {
            byte_len += 1U;
        }
        else if (code_point <= 0x7FFU)
        {
            byte_len += 2U;
        }
        else if (code_point <= 0xFFFFU)
        {
            byte_len += 3U;
        }
        else
        {
            byte_len += 4U;
        }
    }

    char *utf8_buf = (char *)malloc(byte_len + 1U);
    if (!utf8_buf)
    {
        return NULL;
    }

    /* 第二遍：编码为 UTF-8 */
    size_t pos = 0;
    for (size_t i = 0; i < wide_len; ++i)
    {
        uint32_t code_point = (uint32_t)wide_str[i];
        if (code_point <= 0x7FU)
        {
            utf8_buf[pos++] = (char)code_point;
        }
        else if (code_point <= 0x7FFU)
        {
            utf8_buf[pos++] = (char)(0xC0U | (code_point >> 6));
            utf8_buf[pos++] = (char)(0x80U | (code_point & 0x3FU));
        }
        else if (code_point <= 0xFFFFU)
        {
            utf8_buf[pos++] = (char)(0xE0U | (code_point >> 12));
            utf8_buf[pos++] = (char)(0x80U | ((code_point >> 6) & 0x3FU));
            utf8_buf[pos++] = (char)(0x80U | (code_point & 0x3FU));
        }
        else
        {
            utf8_buf[pos++] = (char)(0xF0U | (code_point >> 18));
            utf8_buf[pos++] = (char)(0x80U | ((code_point >> 12) & 0x3FU));
            utf8_buf[pos++] = (char)(0x80U | ((code_point >> 6) & 0x3FU));
            utf8_buf[pos++] = (char)(0x80U | (code_point & 0x3FU));
        }
    }

    utf8_buf[pos] = '\0';
    *out_len = pos;
    return utf8_buf;
#endif
}
