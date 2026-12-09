---
title: "结合 C 语言实例理解 UTF-8 与宽字符转换"
slug: "utf8-wide-char-c"
date: 2026-12-09T00:00:00+08:00
draft: false
tags: ["杂项", "C语言", "字符编码", "基础概念", "实践记录"]
categories: ["编程基础"]
weight: 10
image: "https://t.alcy.cc/ycy?random=20"
description: "以 CineDeck 的 MediaInfo C 封装为例，用中字逐位推导 UTF-8 与 wchar_t 的双向转换，理解码点、代理对、位掩码、移位、内存分配和 Rust FFI 的字符串边界。"
math: false
---

在 [CineDeck](https://github.com/huanglian666/CineDeck) 中，Rust 负责业务逻辑，C 封装负责调用 MediaInfo 并生成文本报告。接口接收视频路径和输出路径，约定它们都是 UTF-8 字符串；MediaInfo 的这组接口却使用宽字符串，因此需要在两种表示之间转换。

真正让我停下来研究的，是 `utf8_to_wide` 和 `wide_to_utf8` 里的几行位运算：为什么要与 `0xF0` 做按位与，为什么结果要等于 `0xE0`，为什么每次左移六位，以及为什么分配内存时要多加一个元素。

下面使用项目中现有的 C 实现作为样例，围绕同一个“中”字，把编码和解码的过程各走一遍。重点分析 macOS 分支，再说明 Windows 为什么需要另一条路径。

## 1 先区分字符 码点与编码

“中”是我们看到的文字；`U+4E2D` 是 Unicode 为它分配的码点；`E4 B8 AD` 则是这个码点的 UTF-8 编码。

| 概念 | 含义 | 中字的例子 |
| --- | --- | --- |
| 字符 | 这里讨论的文字本身 | 中 |
| Unicode 码点 | Unicode 编码空间中的编号 | `U+4E2D` |
| Unicode 标量值 | 排除代理区后的合法码点值 | `0x4E2D` 属于这一类 |
| UTF-8 字节序列 | 按 UTF-8 规则存储这个值 | `E4 B8 AD` |
| C 字符串终止符 | 标记字符串在这里结束 | `00` |

所以，“中”的 UTF-8 C 字符串在内存中是：

```text
E4 B8 AD 00
└──┬───┘ ↑
   中    终止符
```

`E4` 表示一个数值为十六进制 `E4` 的字节，不是字符 `E` 和字符 `4`。十六进制只是为了方便我们阅读二进制数据。

转换前后，码点都还是 `U+4E2D`。准确的说法是“把码点编码成 UTF-8 字节”或“从 UTF-8 字节解码出码点”，而不是“生成 UTF-8 的另一个码点”。

本文的“一个字符”在计算中主要指一个 Unicode 标量值。用户看到的一个完整符号有时由多个标量值组成，例如带组合附加符号的文字；因此码点数也不一定等于屏幕上的字符数。

## 2 宽字符在不同平台上的含义

`char *` 和 `wchar_t *` 是指针类型。它们本身不会自动检查指向的数据采用什么编码。

对于本文使用的常见平台环境：

| 平台 | `sizeof(wchar_t)` | 本项目使用的宽字符表示 |
| --- | --- | --- |
| macOS | 4 字节 | 一个元素存放一个 Unicode 标量值 |
| 常见 Linux 环境 | 4 字节 | 一个元素存放一个 Unicode 标量值 |
| Windows 常见工具链 | 2 字节 | UTF-16 编码单元 |

C 语言没有规定 `wchar_t` 必须是 32 bit，也没有规定所有平台都使用同一种宽字符编码。下面的手工转换分支依赖 macOS 这类“一个元素可以直接存放完整标量值”的环境。

在当前 macOS 环境中，“中”的宽字符串可以按元素值表示为：

```text
wide_str[0] = 0x00004E2D
wide_str[1] = 0x00000000
```

每个元素占四字节。这里列的是整数值，不是从低地址到高地址排列的内存字节；实际字节排列还涉及字节序。

### 2.1 UTF-16 为什么需要代理对

一个 16 位单元最多存到 `0xFFFF`，而 Unicode 的码点范围到 `0x10FFFF`。UTF-16 因此保留了两段范围：

| 用途 | 范围 |
| --- | --- |
| 高位代理单元 | `0xD800` 到 `0xDBFF` |
| 低位代理单元 | `0xDC00` 到 `0xDFFF` |

对于 `U+10000` 及以上的标量值，UTF-16 用一个高位代理单元和一个低位代理单元共同表示。例如 😀 的码点为 `U+1F600`，UTF-16 表示为 `D83D DE00`。

`D83D` 和 `DE00` 各自是编码组件，不能单独当作 Unicode 标量值。`0xD800` 到 `0xDFFF` 因而被排除在标量值集合之外。这解释了代码为什么拒绝把代理区数值独立编码成 UTF-8。相关定义见 [Unicode 官方 UTF 编码说明](https://www.unicode.org/faq/utf_bom.html)。

### 2.2 类型转换不会移动指针

项目中有这样一句：

```c
uint32_t code_point = (uint32_t)wide_str[i];
```

它先读取第 `i` 个 `wchar_t` 元素，再把读到的数值转换成 `uint32_t`。强制转换不会让指针移动，也不会凭空把 UTF-8 解码成码点。

数组寻址遵循：

```text
第 i 个元素的地址 = 起始地址 + i × sizeof(wchar_t)
```

所以，在当前 macOS 环境中，`i` 增加一，相邻元素地址相差四字节；这取决于被访问元素的类型 `wchar_t`，与接收结果的变量是否为 `uint32_t` 无关。

## 3 UTF-8 的字节布局与长度范围

UTF-8 使用固定前缀识别字节的角色，用其余位置存放码点的数据位。下面的 `x` 就是数据位：

| 一个标量值的编码长度 | 第一个字节 | 第二个字节 | 第三个字节 | 第四个字节 | 数据位数量 |
| --- | --- | --- | --- | --- | --- |
| 1 字节 | `0xxxxxxx` | — | — | — | 7 |
| 2 字节 | `110xxxxx` | `10xxxxxx` | — | — | 5 + 6 = 11 |
| 3 字节 | `1110xxxx` | `10xxxxxx` | `10xxxxxx` | — | 4 + 6 + 6 = 16 |
| 4 字节 | `11110xxx` | `10xxxxxx` | `10xxxxxx` | `10xxxxxx` | 3 + 6 + 6 + 6 = 21 |

这个布局和有效序列范围由 [UTF-8 标准 RFC 3629](https://www.rfc-editor.org/rfc/rfc3629.html#section-3) 定义。首字节用于判断长度，后续字节统一提供六个数据位。

单字节形式的最高位固定为零，只剩七位数据，因此最大值是 `01111111`，即 `0x7F`，不是 `0xFF`。同样，十一位数据最大为 `0x7FF`，十六位数据最大为 `0xFFFF`。

UTF-8 还要求使用最短编码，因此合法范围划分为：

| 码点值范围 | UTF-8 长度 |
| --- | --- |
| `0x0000` 到 `0x007F` | 1 字节 |
| `0x0080` 到 `0x07FF` | 2 字节 |
| `0x0800` 到 `0xFFFF`，排除代理区 | 3 字节 |
| `0x10000` 到 `0x10FFFF` | 4 字节 |

四字节布局有二十一个数据位，结构上能容纳到 `0x1FFFFF`，但合法码点上限仍然是 `0x10FFFF`。

`U+0000` 也能用 UTF-8 编码，结果为 `00`。不过本文的函数使用以零结尾的 C 字符串，因此它会被当作结束标记，不能在字符串中间继续携带内容。

## 4 先读懂位运算与掩码

编码和解码都围绕三种操作：按位与 `&`、按位或 `|`、移位 `<<` 与 `>>`。

### 4.1 按位与保留指定位置

对于每一位，`原位 & 1` 保留原值，`原位 & 0` 得到零。因此，一个二进制数可以作为“保留哪些位置”的掩码。

例如，`0x3F` 的二进制是 `00111111`，与它做按位与，就只保留低六位：

```text
10111000    B8
00111111    3F
-------- &
00111000    38
```

在 UTF-8 中，这正好去掉后续字节的 `10` 前缀。

### 4.2 比较目标用于识别前缀

这句代码包含两个连续动作：

```c
(first & 0xE0U) == 0xC0U
```

先使用 `0xE0 = 11100000` 保留最高三位，再判断结果是否等于 `0xC0 = 11000000`。这里的 `==` 就是整数相等比较。

假设输入首字节为 `11000101`：

```text
11000101    首字节
11100000    E0，只保留最高三位
-------- &
11000000    计算结果

11000000 == 0xC0，成立
```

低五位清零后，只要高三位是 `110`，计算结果就一定是 `11000000`。所以 `0xC0` 是根据目标前缀选定的比较值。

其他前缀检查也是相同思路：

| 表达式 | 掩码二进制 | 比较目标二进制 | 识别的前缀 |
| --- | --- | --- | --- |
| `(first & 0xE0U) == 0xC0U` | `11100000` | `11000000` | `110` |
| `(first & 0xF0U) == 0xE0U` | `11110000` | `11100000` | `1110` |
| `(first & 0xF8U) == 0xF0U` | `11111000` | `11110000` | `11110` |
| `(next & 0xC0U) == 0x80U` | `11000000` | `10000000` | `10` |

其中 `U` 表示无符号整数常量，不是 Unicode 标记。

### 4.3 左移六位为新数据腾出位置

假设已经取出 `0100`，下一段数据是六位的 `111000`，目标是把它们拼成 `0100 111000`。

先左移六位，右边补零，再用按位或填入新数据：

```text
原数据：       0100
左移六位：     0100 000000
新数据：       0000 111000
---------------------- |
结果：         0100 111000
```

对于这里的合法码点计算，没有数据被移出容器；左移六位也可以理解为乘以 `2^6 = 64`。

这和十进制拼接类似：要在 `12` 后接上两位的 `34`，先算 `12 × 100`，再加上 `34`。在二进制中接六位，就先乘以六十四。新旧数据位不重叠时，按位或与加法得到相同结果。

`code_point << 6` 本身只是一个表达式，不修改变量；完整语句中的赋值才把新值存回 `code_point`。

## 5 宽字符串如何编码成 UTF-8

下面是项目中的 `wide_to_utf8` 原实现。Windows 分支使用系统 API，后面的讲解集中在 `#else` 的手工实现。

```c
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
```

### 5.1 第一遍计算需要多少输出字节

当前 macOS 分支中，“中”的宽字符串是：

```text
wide_str[0] = 0x4E2D
wide_str[1] = 0

wide_len = 1
```

第一遍循环读取 `0x4E2D`，先排除代理区和超出上限的值，再依据数值判断长度。它大于 `0x7FF`、不大于 `0xFFFF`，因此累计三个输出字节。

```text
byte_len = 3
malloc(byte_len + 1U) → 申请四字节
```

多出的一个字节用于 UTF-8 C 字符串的 `\0`。`malloc` 只分配空间，不会自动填入这个零；终止符由后面的赋值语句写入。

这里的第一遍是“校验并计数”，第二遍才是“编码并写入”。在两遍核心处理之前，`wcslen` 还会先扫描一次以确定元素数量。

### 5.2 把中字的码点拆成三组数据位

`0x4E2D` 的二进制是：

```text
0100 1110 0010 1101
```

三字节 UTF-8 提供四位、六位、六位数据位置，因此重新分组：

```text
0100 | 111000 | 101101
 4位     6位      6位
```

对应的代码是：

```c
utf8_buf[pos++] = (char)(0xE0U | (code_point >> 12));
utf8_buf[pos++] = (char)(0x80U | ((code_point >> 6) & 0x3FU));
utf8_buf[pos++] = (char)(0x80U | (code_point & 0x3FU));
```

逐行代入：

| 输出字节 | 数据提取 | 加上前缀 | 结果 |
| --- | --- | --- | --- |
| 第一个 | `0x4E2D >> 12 = 0x04` | `0xE0 \| 0x04` | `0xE4` |
| 第二个 | `(0x4E2D >> 6) & 0x3F = 0x38` | `0x80 \| 0x38` | `0xB8` |
| 第三个 | `0x4E2D & 0x3F = 0x2D` | `0x80 \| 0x2D` | `0xAD` |

用二进制对照更直接：

```text
数据位：       0100       111000       101101
UTF-8 前缀：1110         10           10
结果：      11100100     10111000     10101101
十六进制：     E4           B8           AD
```

这里的 `(char)` 只是把计算结果转换成缓冲区的元素类型，实际的编码规则由移位、掩码和前缀组合实现。

### 5.3 输出下标与终止符

`pos++` 先使用当前位置，再把下标加一。所以三行依次写入下标零、一、二，结束后 `pos = 3`。

最后写入：

```c
utf8_buf[pos] = '\0';
*out_len = pos;
```

得到 `E4 B8 AD 00`。`out_len` 为三，只统计正文的 UTF-8 字节数，不含终止符。后面写文件时正好可以只写这三个有效字节。

## 6 UTF-8 如何还原成宽字符串

反向转换使用项目中的 `utf8_to_wide`：

```c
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
```

### 6.1 从首字节识别长度并提取第一段数据

“中”的输入为 `E4 B8 AD 00`，因此 `strlen` 返回三，初始下标 `i = 0`。

代码先把当前字节转为 `unsigned char`，以零到二百五十五的数值处理它，避免普通 `char` 可能带符号造成干扰。

首字节 `E4 = 11100100`。它的最高四位是 `1110`，所以命中三字节分支：

```c
else if ((first & 0xF0U) == 0xE0U)
{
    code_point = first & 0x0FU;
    extra_bytes = 2;
}
```

这里两次按位与承担不同任务：

```text
检查前缀：11100100 & 11110000 = 11100000
提取数据：11100100 & 00001111 = 00000100
```

结果为 `code_point = 0x04`。`extra_bytes = 2` 表示首字节之外还要读取两个字节。

### 6.2 确认输入中还有足够的字节

```c
if (i + extra_bytes >= byte_len)
```

`i + extra_bytes` 是本次序列最后一个字节的下标。“中”的最后一个字节下标为二，小于 `byte_len = 3`，检查通过。

如果输入只有 `E4 B8`，最后需要的下标二已经超出有效范围，这里就会释放临时缓冲区并失败返回。首字节告诉我们的是预期长度，输入不一定真的包含完整序列。

### 6.3 检查后续字节并逐段拼接

核心循环如下：

```c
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
```

`k` 从一开始，因为首字节已经处理过。`i + k` 依次定位第二、第三个字节。

先用 `(next & 0xC0U) != 0x80U` 拒绝不以 `10` 开头的字节。`!=` 是“不等于”：最高两位不是 `10` 时，条件成立，进入失败分支。

对于 `B8`：

```text
10111000 & 11000000 = 10000000
```

结果等于 `0x80`，所以失败条件不成立，继续拼接。

第一次循环提取 `B8` 的低六位，得到 `0x38`：

```text
code_point 原值：              0100
左移六位：                    0100 000000
B8 的低六位：                      111000
拼接结果：                    0100 111000

(0x04 << 6) | 0x38 = 0x0138
```

第二次循环提取 `AD` 的低六位，得到 `0x2D`：

```text
code_point 原值：              0100 111000
左移六位：                    0100 111000 000000
AD 的低六位：                             101101
拼接结果：                    0100 111000 101101

(0x0138 << 6) | 0x2D = 0x4E2D
```

码点经过三次收集逐渐完整：

| 处理阶段 | 收集到的数据位 | 数值 |
| --- | --- | --- |
| 首字节 `E4` | `0100` | `0x04` |
| 后续字节 `B8` | `0100 111000` | `0x0138` |
| 后续字节 `AD` | `0100 111000 101101` | `0x4E2D` |

### 6.4 检查是否为合法的最短编码

即使字节数量和 `10` 前缀都符合要求，也不能直接接受结果。后面的判断继续检查过长编码、代理区和码点上限。

例如，`C0 AF` 的形状符合两个字节的结构，但拼出来只有 `0x2F`，本来一个字节就能表示。因此它不是合法的 UTF-8 编码。

| 输入情况 | 拒绝它的原因 |
| --- | --- |
| `E4 B8` | 三字节序列缺少最后一个字节 |
| `E4 41 AD` | 第二个字节没有 `10` 前缀 |
| `C0 AF` | 两字节表示了本应单字节表示的 `0x2F` |
| `ED A0 80` | 解码为代理区中的 `0xD800` |
| `F4 90 80 80` | 解码为 `0x110000`，超过合法上限 |

对于三字节的“中”，结果为 `0x4E2D`，通过这些检查。

### 6.5 写入宽字符元素并前进

```c
wide_buf[out_len++] = (wchar_t)code_point;
i += extra_bytes + 1U;
```

第一句存入一个完整码点，第二句跳过本次消耗的全部三个输入字节。

```text
wide_buf[0] = 0x4E2D
out_len = 1
i = 3
```

这里输入下标前进三字节，输出下标只前进一个宽字符元素。循环结束后，函数再补上一个宽字符终止符 `L'\0'`。

## 7 内存分配为什么这样计算

### 7.1 UTF-8 输出缓冲区加一字节

```c
char *utf8_buf = (char *)malloc(byte_len + 1U);
```

这里已经算出了编码后的有效字节数，多出的一个字节用于 `\0`。“中”需要三个数据字节，再加一字节的终止符，共四字节。

### 7.2 宽字符缓冲区加一个元素

```c
wchar_t *wide_buf = (wchar_t *)malloc((byte_len + 1U) * sizeof(wchar_t));
```

这里尚未解码，不知道最终会生成多少个码点。因为每个标量值的 UTF-8 编码至少占一个字节，所以码点数不会超过输入字节数。

代码先按这个上限分配元素数量，再乘以每个元素的大小。对于“中”，当前 macOS 环境中的计算为：

```text
输入字节数：3
分配元素数：3 + 1 = 4
请求字节数：4 × 4 = 16

实际使用：中字一个元素 + 终止符一个元素
         2 × 4 = 8 字节
```

因此确实多分配了八字节。这是请求大小与有效内容大小的比较，不包含分配器自身的管理开销。

### 7.3 为什么不能把字节数除以四

“UTF-8 最多占四字节”不代表输入中的每个码点都占四字节。如果全部都是 ASCII，每个输入字节都会生成一个宽字符元素。

| 输入 | UTF-8 字节数 | 实际宽字符元素数，含终止符 | 原分配公式得到的元素数 |
| --- | --- | --- | --- |
| 中 | 3 | 2 | 4 |
| ABC | 3 | 4 | 4 |
| ABCD | 4 | 5 | 5 |

假如改成 `(byte_len / 4 + 1)`，`ABCD` 就只分配两个元素，实际上却要写入五个，导致越界。这个除法估计的是偏小的码点数量，无法保证空间足够。

### 7.4 精确分配需要先计数

首字节能告诉我们每个序列的预期长度，因此可以先扫描并校验输入，统计序列数量，再按 `(码点数量 + 1) × sizeof(wchar_t)` 分配，最后重新遍历并解码。

例如 `A中B`：

```text
41 | E4 B8 AD | 42
 A |    中    | B

读入位置：0 → 1 → 4 → 5
统计结果：三个码点
```

第一遍也需要验证序列合法，不能只看首字节就认为输入正确。原实现选择按上限分配，减少一次计数流程；对于通常不长的路径字符串，这是以一些额外空间换取较简单的实现。

多分配不等于内存泄漏。只要最后对分配得到的指针执行 `free`，整块内存都会释放，包含没有用到的部分。

## 8 Windows 分支为何调用系统 API

Windows 的宽字符串采用 UTF-16。对于“中”，一个宽字符单元就够；对于 😀，则需要两个单元组成代理对。因此不能把 macOS 分支“每个元素直接当作完整码点”的逻辑原样搬过去。

原实现用 `MultiByteToWideChar` 解码 UTF-8，用 `WideCharToMultiByte` 编码 UTF-8。两者都采用“先查询大小，再分配，再转换”的模式。

在 `MultiByteToWideChar` 调用中：

- `CP_UTF8` 明确输入编码是 UTF-8。
- `MB_ERR_INVALID_CHARS` 要求非法输入转换失败。
- 输入长度 `-1` 表示处理到终止符，返回的所需单元数包含终止符。
- 第一次调用输出缓冲区传 `NULL`、容量传零，用来查询大小。

这些参数的精确定义见 [微软 MultiByteToWideChar 文档](https://learn.microsoft.com/en-us/windows/win32/api/stringapiset/nf-stringapiset-multibytetowidechar)。注意返回大小的单位是宽字符单元，因此分配时还需要乘以 `sizeof(wchar_t)`。

反向调用 `WideCharToMultiByte` 时，查询到的是目标字节数；原代码减去一个终止符字节，作为有效报告长度。参数与长度单位见 [微软 WideCharToMultiByte 文档](https://learn.microsoft.com/en-us/windows/win32/api/stringapiset/nf-stringapiset-widechartomultibyte)。

原函数的 Windows 分支会把空报告作为失败处理；它服务于 MediaInfo 报告输出，并非一个承诺支持所有输入情况的通用字符串库。

## 9 放回 Rust 与 MediaInfo 的调用场景

项目里的数据路径可以分为三条：

```text
视频路径：Rust 约定的 UTF-8 → C 解码为宽字符串 → MediaInfo_Open

报告内容：MediaInfo_Inform 返回宽字符串 → C 编码为 UTF-8 → fwrite

输出路径：Windows 转成宽字符串后用 _wfopen；macOS 分支使用 fopen
```

输出路径的表示方式，与输出文件内部的编码，是两件独立的事。Windows 使用 `_wfopen` 接收宽路径，并不意味着文件内容也必须写成 UTF-16。原实现仍然把报告转换成 UTF-8，再按字节写入，因此报告是无 BOM 的 UTF-8 文本。

Rust 的 `String` 保证内容是有效 UTF-8；跨 FFI 时，还需要符合 C 字符串的终止符和生命周期约定。`CString` 可以处理终止符约定、拒绝内部零字节，但它本身并不保证任意输入字节都是有效 UTF-8。操作系统路径也不等同于 Rust 的 `String`，如果接口只接受 UTF-8，调用方就需要明确路径转换失败时的行为。

### 9.1 locale 不会替我们完成这些位运算

这两个函数显式规定 UTF-8 转换规则，手工分支不依赖进程 locale。项目另外设置线程 UTF-8 locale，是为了照顾 MediaInfo 内部可能依赖 locale 的转换逻辑，而不是让 `char *` 自动变成 `wchar_t *`。

`locale` 可以理解为一组区域规则，其中字符分类与转换规则会影响某些库函数如何解释字节。显式的 UTF-8 解码与库内部采用的转换环境，是两个不同层次的问题。

### 9.2 FFI 不会自动创建线程

Rust 直接调用 C 函数时，外层 C 函数在调用它的同一线程上执行，调用返回后才继续后面的 Rust 代码。`extern "C"` 规定调用约定，不负责安排后台执行。

如果从工作线程调用封装，转换与报告生成就在该工作线程中进行；如果从 UI 主线程直接调用，耗时操作也会占用主线程。第三方库内部是否另外启动线程，是该库自己的行为。

## 10 用同一组数据检查自己的理解

可以用 `A中😀` 检查字节数、元素数与缓冲区容量是否已经分清。以下按当前 macOS 分支计算：

| 项目 | 结果 |
| --- | --- |
| UTF-8 字节序列，不含终止符 | `41 E4 B8 AD F0 9F 98 80` |
| UTF-8 有效字节数 | 1 + 3 + 4 = 8 |
| 宽字符串有效元素值 | `0x41`、`0x4E2D`、`0x1F600` |
| 宽字符串有效元素数 | 3 |
| 宽字符串恰好需要的空间，含终止符 | (3 + 1) × 4 = 16 字节 |
| 原上限分配公式请求的空间 | (8 + 1) × 4 = 36 字节 |
| 重新编码后的 UTF-8 C 字符串空间 | 8 + 1 = 9 字节 |

在 Windows UTF-16 表示中，这三个标量值会占四个有效宽字符单元，因为 😀 需要两个单元。再加终止符，共五个单元，而不是四个。

理解这些数字后，可以再分别跟踪两个循环中的下标：`i` 在 UTF-8 输入里按一到四字节前进，`out_len` 在当前 macOS 宽字符输出里每次增加一；反向编码时，宽字符下标每次增加一，UTF-8 输出位置 `pos` 则增加一到四。

## 11 样例代码与参考资料

项目地址：[CineDeck（GitHub）](https://github.com/huanglian666/CineDeck)。

[下载两个转换函数的 C 样例](mediainfo-encoding-demo.c)。其中两个函数直接摘自 CineDeck 的 `c_core/src/mediainfo_export.c`，保留原逻辑；文件只补齐独立阅读所需的头文件，不包含 `main`，也不包含 MediaInfo 动态库加载和文件写入部分。

可以对照标准和 API 文档阅读：

- [Unicode 关于 UTF-8 UTF-16 UTF-32 和 BOM 的说明](https://www.unicode.org/faq/utf_bom.html)
- [RFC 3629 的 UTF-8 定义](https://www.rfc-editor.org/rfc/rfc3629.html#section-3)
- [MultiByteToWideChar 参数与长度单位](https://learn.microsoft.com/en-us/windows/win32/api/stringapiset/nf-stringapiset-multibytetowidechar)
- [WideCharToMultiByte 参数与长度单位](https://learn.microsoft.com/en-us/windows/win32/api/stringapiset/nf-stringapiset-widechartomultibyte)
