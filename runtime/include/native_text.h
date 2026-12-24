#ifndef NATIVE_TEXT_H
#define NATIVE_TEXT_H
#include <stdint.h>
/* The comment state machine's state after the bytes [p, end), from state 0 (native_text.c). */
uint32_t pun_comment_state(const uint8_t *p, const uint8_t *end);
const char *pun_strstr(const char *h, const char *n);
#endif
